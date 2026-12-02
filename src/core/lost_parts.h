// Спасение данных: поиск потерянных разделов на диске или в образе диска — таблица разделов стёрта или испорчена,
// диск «пустой» или RAW, а файловые системы на нём целы.
//   1) резервная таблица GPT в конце диска (если стёрта только основная — список разделов целиком);
//   2) загрузочные секторы NTFS, FAT12/16/32 и exFAT на типичных границах разделов: каждый 1 МБ (Windows Vista+)
//      и границы цилиндров + 63 сектора (XP и старые разметки). Проверяются и резервные копии загрузочного сектора:
//      NTFS — последний сектор тома, FAT32 — сектор 6, exFAT — сектор 12: раздел находится, даже если начало затёрто.
//   Внутрь найденного тома поиск не заглядывает (прыжок к его концу) — диск с целыми разделами проверяется за секунды.
// Без зависимостей от Windows, проверяется в tests/test_verify.cpp.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "part_table.h"

namespace wr {
namespace lost {

struct Part {
    uint64_t offset = 0, size = 0;
    std::string fs;     // NTFS, FAT12/16/32 (как "FAT" / "FAT32"), exFAT
    std::string how;    // как найден (по-русски)
    bool truncated = false;   // том выходит за конец диска / образа
};
using ReadFn = std::function<bool(uint64_t off, uint8_t* buf, size_t len)>;

namespace detail {
inline uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
inline uint32_t U32(const uint8_t* p) { return (uint32_t)U16(p) | (uint32_t)U16(p + 2) << 16; }
inline uint64_t U64(const uint8_t* p) { return (uint64_t)U32(p) | (uint64_t)U32(p + 4) << 32; }
inline bool Pow2(uint64_t v) { return v && !(v & (v - 1)); }

// Загрузочный сектор файловой системы: тип и размер тома (байт). false — не он.
inline bool Boot(const uint8_t* b, std::string& fs, uint64_t& size) {
    if (b[510] != 0x55 || b[511] != 0xAA) return false;
    if (!memcmp(b + 3, "NTFS    ", 8)) {
        uint32_t bps = U16(b + 0x0B);
        uint8_t spc = b[0x0D];
        uint64_t total = U64(b + 0x28), mft = U64(b + 0x30);
        uint64_t cl = spc <= 0x80 ? spc : (spc >= 0xF4 ? (1ull << (256 - spc)) : 0);
        if (!Pow2(bps) || bps < 512 || bps > 4096 || !Pow2(cl) || !total || !cl || mft * cl >= total) return false;
        fs = "NTFS";
        size = (total + 1) * bps;   // поле — без последнего сектора (там резервная копия загрузочного)
        return true;
    }
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        uint8_t bs = b[0x6C], cs = b[0x6D];
        uint64_t len = U64(b + 0x48);
        if (bs < 9 || bs > 12 || bs + cs > 25 || !len) return false;
        fs = "exFAT";
        size = len << bs;
        return true;
    }
    // FAT12/16/32: проверяем поля BPB, а не только метку (метку «FAT» пишут не все)
    uint32_t bps = U16(b + 0x0B), spc = b[0x0D], rsv = U16(b + 0x0E), nf = b[0x10];
    uint64_t total = U16(b + 0x13) ? U16(b + 0x13) : U32(b + 0x20);
    uint8_t media = b[0x15];
    if (!Pow2(bps) || bps < 512 || bps > 4096 || !Pow2(spc) || spc > 128 || !rsv || nf < 1 || nf > 2 || !total || media < 0xF0) return false;
    if (b[0] != 0xEB && b[0] != 0xE9) return false;
    bool fat32 = U16(b + 0x16) == 0;
    if (fat32 && (memcmp(b + 0x52, "FAT", 3) || !U32(b + 0x24))) return false;
    if (!fat32 && memcmp(b + 0x36, "FAT", 3)) return false;
    fs = fat32 ? "FAT32" : "FAT";
    size = total * bps;
    return true;
}

// Разделы из резервной GPT (последний сектор диска).
inline std::vector<Part> BackupGpt(const ReadFn& rd, uint64_t disk) {
    std::vector<Part> out;
    for (uint32_t ss : {512u, 4096u}) {
        if (disk < (uint64_t)ss * 34) continue;
        uint8_t h[512];
        if (!rd(disk - ss, h, 512) || memcmp(h, "EFI PART", 8)) continue;
        uint64_t entLba = U64(h + 72);
        uint32_t n = U32(h + 80), esz = U32(h + 84);
        if (esz < 128 || esz > 4096 || !n || n > 1024 || entLba * ss >= disk) continue;
        std::vector<uint8_t> e((size_t)n * esz);
        if (!rd(entLba * ss, e.data(), e.size())) continue;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* p = &e[(size_t)i * esz];
            static const uint8_t zero[16] = {0};
            if (!memcmp(p, zero, 16)) continue;
            uint64_t first = U64(p + 32), last = U64(p + 40);
            if (last < first || first * ss >= disk) continue;
            Part x;
            x.offset = first * ss;
            x.size = (last - first + 1) * ss;
            x.how = "резервная таблица GPT в конце диска";
            out.push_back(x);
        }
        if (!out.empty()) return out;
    }
    return out;
}
}  // namespace detail

// Найти разделы. progress(доля), cancel() — как у остальных поисков.
inline std::vector<Part> Search(const ReadFn& rd, uint64_t disk, const std::function<void(double)>& progress = nullptr,
                                const std::function<bool()>& cancel = nullptr) {
    using namespace detail;
    std::vector<Part> found;
    auto add = [&](Part p) {
        if (p.offset >= disk) return;
        if (p.size > disk - p.offset) { p.size = disk - p.offset; p.truncated = true; }
        for (auto& q : found)
            if (q.offset == p.offset) { if (q.fs.empty()) q.fs = p.fs; return; }   // уже есть
        found.push_back(p);
    };
    // 1) резервная GPT
    for (Part p : BackupGpt(rd, disk)) {
        uint8_t b[512];
        uint64_t sz = 0;
        if (rd(p.offset, b, 512)) Boot(b, p.fs, sz);
        add(p);
    }
    // 2) загрузочные секторы на границах: 1 МБ и цилиндр (255 × 63 × 512) + 63 сектора
    const uint64_t kMb = 1ull << 20, kCyl = 255ull * 63 * 512, kTrack = 63ull * 512;
    uint64_t nextMb = 0, nextCyl = kTrack, skipTo = 0;
    std::vector<uint8_t> b(8192);
    uint64_t iter = 0;
    while (true) {
        uint64_t pos = std::min(nextMb, nextCyl);
        if (pos >= disk) break;
        if (pos == nextMb) nextMb += kMb;
        if (pos == nextCyl) nextCyl += kCyl;
        if ((++iter & 1023) == 0) {
            if (cancel && cancel()) break;
            if (progress) progress((double)pos / (double)disk);
        }
        // резервный загрузочный сектор NTFS — последний сектор тома, т. е. перед границей следующего раздела
        if (pos >= 512 && pos > skipTo) {
            uint8_t t[512];
            std::string fs;
            uint64_t sz = 0;
            if (rd(pos - 512, t, 512) && Boot(t, fs, sz) && fs == "NTFS" && sz <= pos) {
                uint64_t start = pos - sz;   // sz = (total + 1) × bps, резервная копия — на start + total × bps = pos − bps
                bool have = false;
                for (auto& q : found) if (q.offset == start) have = true;
                if (!have) {
                    Part p;
                    p.offset = start;
                    p.size = sz;
                    p.fs = fs;
                    p.how = "резервная копия загрузочного сектора NTFS (начало тома затёрто)";
                    add(p);
                }
            }
        }
        if (pos < skipTo) continue;
        size_t n = (size_t)std::min<uint64_t>(b.size(), disk - pos);
        if (n < 512 || !rd(pos, b.data(), n)) continue;
        std::string fs;
        uint64_t sz = 0;
        Part p;
        p.offset = pos;
        if (Boot(b.data(), fs, sz)) {
            p.how = "загрузочный сектор";
        } else if (n >= 7 * 512 && Boot(b.data() + 6 * 512, fs, sz) && fs == "FAT32") {
            p.how = "резервная копия загрузочного сектора FAT32 (начало тома затёрто)";
        } else if (n >= 13 * 512 && Boot(b.data() + 12 * 512, fs, sz) && fs == "exFAT") {
            p.how = "резервная копия загрузочного сектора exFAT (начало тома затёрто)";
        } else {
            continue;
        }
        p.fs = fs;
        p.size = sz;
        add(p);
        if (sz > kMb) skipTo = pos + sz - kMb;   // внутрь тома не заглядываем (резервный сектор NTFS в его конце ещё проверится)
    }
    if (progress) progress(1.0);
    std::sort(found.begin(), found.end(), [](const Part& a, const Part& b) { return a.offset < b.offset; });
    return found;
}

}  // namespace lost
}  // namespace wr
