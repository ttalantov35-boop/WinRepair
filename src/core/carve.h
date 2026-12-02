// Спасение данных, модуль C, уровень 2: поиск удалённых файлов по сигнатурам (любая файловая система).
// Без зависимостей от Windows: том читается функцией Read, всё поведение проверяется в tests/test_carve.cpp.
//
// Модель (как у PhotoRec, план «WinRepair: спасение данных», модуль C):
//   * файл начинается с начала кластера — проверяем заголовок в начале каждого кластера (или сектора);
//   * для каждого формата не «до следующего заголовка», а по СТРУКТУРЕ: размер из заголовка или
//     проход по блокам до маркера конца — так меньше мусора и точный размер;
//   * найденный файл считается непрерывным (без метаданных фрагментированный файл не собрать — честно
//     пишем об этом в справке); кластеры внутри найденного файла дальше не проверяются;
//   * по умолчанию читаем только СВОБОДНОЕ место (NTFS — $Bitmap, FAT12/16/32 — таблица FAT,
//     exFAT — битовая карта): существующие файлы не попадают в список, и читать меньше.
// Форматы: JPEG, PNG, GIF, BMP, PDF, ZIP (DOCX/XLSX/PPTX/ODT/ODS/JAR/APK, в том числе ZIP64), 7z, RAR 4/5,
// OLE (DOC/XLS/PPT/MSG), MP4/MOV/M4A/3GP/HEIC, SQLite, RIFF (WAV/AVI/WEBP), EXE/DLL/SYS, MP3,
// TIFF и RAW-фото на его основе (CR2, NEF, ARW, DNG, PEF, SR2, ORF, RW2), почта Outlook PST/OST, MKV/WebM, RTF.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "ntfs_mft.h"

namespace wr {
namespace carve {

using Read = std::function<bool(uint64_t off, uint8_t* buf, size_t len)>;   // любые смещение и длина

inline uint16_t B16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline uint32_t B32(const uint8_t* p) { return ((uint32_t)B16(p) << 16) | B16(p + 2); }
inline uint64_t B64(const uint8_t* p) { return ((uint64_t)B32(p) << 32) | B32(p + 4); }
using ntfs::U16;
using ntfs::U32;
using ntfs::U64;

// Чтение тома через кэш из двух блоков по 1 МБ (заголовки и структуры читаются мелко и подряд).
class Src {
public:
    Src(Read r, uint64_t size, size_t blk = 1u << 20) : r_(std::move(r)), size_(size), blk_(blk) {}
    uint64_t size() const { return size_; }
    int errors = 0;
    bool get(uint64_t off, void* out, size_t n) {
        if (off > size_ || n > size_ - off) return false;
        uint8_t* o = (uint8_t*)out;
        while (n) {
            uint64_t base = off / blk_ * blk_;
            Blk* b = find(base);
            size_t in = (size_t)(off - base), part = std::min(n, b ? b->len - in : n);
            if (b && !b->bad && in < b->len) memcpy(o, b->d.data() + in, part);
            else {   // блок не читается целиком — читаем ровно нужное (вокруг плохого места)
                part = std::min<size_t>(n, (size_t)(base + blk_ - off));
                if (!r_(off, o, part)) { ++errors; return false; }
            }
            o += part;
            off += part;
            n -= part;
        }
        return true;
    }

private:
    struct Blk { uint64_t base = UINT64_MAX; size_t len = 0; bool bad = false; std::vector<uint8_t> d; };
    Blk c_[2];
    int next_ = 0;
    Read r_;
    uint64_t size_;
    size_t blk_;
    Blk* find(uint64_t base) {
        for (auto& b : c_) if (b.base == base) return &b;
        Blk& b = c_[next_];
        next_ ^= 1;
        b.base = base;
        b.len = (size_t)std::min<uint64_t>(blk_, size_ - base);
        b.d.resize(b.len);
        b.bad = !r_(base, b.d.data(), b.len);
        if (b.bad) ++errors;
        return &b;
    }
};

// ---- где искать: начало области, шаг (кластер или сектор), занятые единицы --------------------------------

struct Layout {
    std::string fs;               // "NTFS", "FAT32", "FAT16", "FAT12", "exFAT" или "" (не распознана)
    uint64_t start = 0;           // смещение первого кластера (области данных)
    uint64_t unit = 512;          // шаг проверки заголовков
    uint64_t count = 0;           // сколько единиц
    bool usedKnown = false;       // есть карта занятости (иначе читается всё)
    std::vector<uint8_t> used;    // бит i = 1 — единица i занята существующим файлом
    uint64_t freeUnits = 0;
    std::string note;             // почему карта недоступна (по-русски)
    bool used_(uint64_t u) const { return usedKnown && (u >> 3) < used.size() && ((used[u >> 3] >> (u & 7)) & 1); }
};

inline void SetBit(std::vector<uint8_t>& v, uint64_t i) { v[(size_t)(i >> 3)] |= (uint8_t)(1u << (i & 7)); }

// Весь том посекторно (повреждённая или неизвестная ФС, «весь том»).
inline Layout WholeVolume(uint64_t volBytes, uint32_t sector = 512) {
    Layout l;
    l.unit = sector < 512 ? 512 : sector;
    l.count = volBytes / l.unit;
    l.freeUnits = l.count;
    return l;
}

namespace detail {

inline bool FatLayout(Src& s, const uint8_t* b, Layout& l) {
    uint32_t bps = U16(b + 0x0B), spc = b[0x0D], rsv = U16(b + 0x0E), nf = b[0x10], rootEnt = U16(b + 0x11);
    uint32_t tot = U16(b + 0x13) ? U16(b + 0x13) : U32(b + 0x20);
    uint32_t fsz = U16(b + 0x16) ? U16(b + 0x16) : U32(b + 0x24);
    if (bps < 512 || bps > 4096 || (bps & (bps - 1)) || !spc || (spc & (spc - 1)) || !rsv || !nf || nf > 4 || !fsz || !tot) return false;
    uint64_t rootSec = ((uint64_t)rootEnt * 32 + bps - 1) / bps, dataSec = rsv + (uint64_t)nf * fsz + rootSec;
    if (dataSec >= tot) return false;
    uint64_t clusters = (tot - dataSec) / spc;
    // FAT32 узнаём по BPB (16-битное «секторов на FAT» = 0, как в Linux), FAT12/16 — по числу кластеров
    int bits = U16(b + 0x16) == 0 ? 32 : clusters < 4085 ? 12 : 16;
    l.fs = bits == 12 ? "FAT12" : bits == 16 ? "FAT16" : "FAT32";
    l.start = dataSec * bps;
    l.unit = (uint64_t)bps * spc;
    l.count = clusters;
    uint64_t fatBytes = (uint64_t)fsz * bps;
    if (fatBytes > (512ull << 20)) { l.note = "Таблица FAT слишком велика — читается весь том."; return true; }
    std::vector<uint8_t> fat((size_t)fatBytes);
    if (!s.get((uint64_t)rsv * bps, fat.data(), fat.size())) { l.note = "Таблица FAT не читается — читается весь том."; return true; }
    l.used.assign((size_t)((clusters + 7) / 8), 0);
    for (uint64_t c = 2; c < clusters + 2; ++c) {
        uint32_t e;
        if (bits == 32) { if (c * 4 + 4 > fat.size()) break; e = U32(&fat[(size_t)c * 4]) & 0x0FFFFFFF; }
        else if (bits == 16) { if (c * 2 + 2 > fat.size()) break; e = U16(&fat[(size_t)c * 2]); }
        else {
            size_t o = (size_t)(c * 3 / 2);
            if (o + 2 > fat.size()) break;
            uint16_t v = U16(&fat[o]);
            e = (c & 1) ? (v >> 4) : (v & 0xFFF);
        }
        if (e) SetBit(l.used, c - 2);
        else ++l.freeUnits;
    }
    l.usedKnown = true;
    return true;
}

inline bool ExFatLayout(Src& s, const uint8_t* b, Layout& l) {
    uint32_t bpsShift = b[0x6C], spcShift = b[0x6D];
    if (bpsShift < 9 || bpsShift > 12 || spcShift > 25 - bpsShift) return false;
    uint64_t bps = 1ull << bpsShift, cs = bps << spcShift;
    uint32_t fatOff = U32(b + 0x50), heap = U32(b + 0x58), clusters = U32(b + 0x5C), rootCl = U32(b + 0x60);
    if (!clusters || rootCl < 2 || rootCl >= (uint64_t)clusters + 2) return false;
    l.fs = "exFAT";
    l.start = heap * bps;
    l.unit = cs;
    l.count = clusters;
    auto clusterOff = [&](uint64_t c) { return l.start + (c - 2) * cs; };
    auto fatNext = [&](uint64_t c, uint32_t& nx) { uint8_t e[4]; if (!s.get(fatOff * bps + c * 4, e, 4)) return false; nx = U32(e); return true; };
    // корневой каталог: запись 0x81 — битовая карта занятости кластеров
    std::vector<uint8_t> dir((size_t)cs);
    uint64_t bmCl = 0, bmLen = 0;
    uint64_t c = rootCl;
    for (int hop = 0; hop < 64 && c >= 2 && c < (uint64_t)clusters + 2 && !bmCl; ++hop) {
        if (!s.get(clusterOff(c), dir.data(), dir.size())) break;
        for (size_t e = 0; e + 32 <= dir.size(); e += 32) {
            if (dir[e] == 0x81) { bmCl = U32(&dir[e + 20]); bmLen = U64(&dir[e + 24]); break; }
            if (dir[e] == 0x00) break;
        }
        uint32_t nx = 0;
        if (!fatNext(c, nx) || nx < 2 || nx >= 0xFFFFFFF7) break;
        c = nx;
    }
    if (!bmCl || bmLen < (clusters + 7) / 8 || bmLen > (512ull << 20)) { l.note = "Битовая карта exFAT не найдена — читается весь том."; return true; }
    std::vector<uint8_t> bm((size_t)bmLen);
    uint64_t done = 0;
    c = bmCl;
    while (done < bmLen) {   // по цепочке FAT; если цепочки нет (0) — кластеры подряд
        size_t part = (size_t)std::min<uint64_t>(cs, bmLen - done);
        if (c < 2 || c >= (uint64_t)clusters + 2 || !s.get(clusterOff(c), bm.data() + done, part)) { l.note = "Битовая карта exFAT не читается — читается весь том."; return true; }
        done += part;
        uint32_t nx = 0;
        if (!fatNext(c, nx)) nx = 0;
        c = (nx >= 2 && nx < 0xFFFFFFF7) ? nx : c + 1;
    }
    l.used.assign((size_t)((clusters + 7) / 8), 0);
    for (uint64_t i = 0; i < clusters; ++i) {
        if ((bm[(size_t)(i >> 3)] >> (i & 7)) & 1) SetBit(l.used, i);
        else ++l.freeUnits;
    }
    l.usedKnown = true;
    return true;
}

inline bool NtfsLayout(Src& s, const uint8_t* b, Layout& l) {
    ntfs::Boot bt;
    std::string err;
    if (!ntfs::ParseBoot(b, 512, bt, err)) return false;
    l.fs = "NTFS";
    l.start = 0;
    l.unit = bt.clusterSize;
    l.count = bt.totalClusters;
    // $MFT → запись 6 ($Bitmap) → её данные
    ntfs::VolRead vr = [&](uint64_t off, uint8_t* buf, size_t len) { return s.get(off, buf, len); };
    uint32_t cs = bt.clusterSize, rs = bt.recordSize;
    uint64_t rc = (rs + cs - 1) / cs;
    std::vector<uint8_t> rb((size_t)(rc * cs));
    ntfs::Record mft, bmr;
    if (!vr(bt.mftLcn * cs, rb.data(), rb.size()) || !ntfs::ParseRecord(rb.data(), rs, 0, mft) || mft.runs.empty()) {
        l.note = "$MFT не читается — читается весь том.";
        return true;
    }
    uint64_t off6 = 6ull * rs;
    if (!ntfs::ReadClusters(mft.runs, bt, vr, off6 / cs, rc, rb.data()) || !ntfs::ParseRecord(rb.data() + off6 % cs, rs, 6, bmr) || !bmr.hasData || !bmr.sizesKnown) {
        l.note = "$Bitmap не читается — читается весь том.";
        return true;
    }
    uint64_t need = (bt.totalClusters + 7) / 8;
    if (need > (512ull << 20) || bmr.size < need) { l.note = "$Bitmap повреждён — читается весь том."; return true; }
    std::vector<uint8_t> bm;
    if (bmr.dataResident) bm = bmr.resident;
    else {
        uint64_t clusters = (bmr.size + cs - 1) / cs;
        bm.resize((size_t)(clusters * cs));
        if (!ntfs::ReadClusters(bmr.runs, bt, vr, 0, clusters, bm.data())) { l.note = "$Bitmap не читается — читается весь том."; return true; }
    }
    bm.resize((size_t)need);
    l.used = bm;
    for (uint64_t i = 0; i < l.count; ++i) if (!((bm[(size_t)(i >> 3)] >> (i & 7)) & 1)) ++l.freeUnits;
    l.usedKnown = true;
    return true;
}

}  // namespace detail

// Разметка тома по загрузочному сектору. Не распознана или freeOnly = false — весь том посекторно.
inline Layout DetectLayout(Src& s, bool freeOnly, uint32_t sector = 512) {
    Layout whole = WholeVolume(s.size(), sector);
    if (!freeOnly) return whole;
    uint8_t b[512];
    if (!s.get(0, b, 512)) { whole.note = "Загрузочный сектор не читается — читается весь том."; return whole; }
    Layout l;
    bool ok = false;
    switch (ntfs::DetectFs(b, 512)) {
        case ntfs::FsKind::Ntfs: ok = detail::NtfsLayout(s, b, l); break;
        case ntfs::FsKind::ExFat: ok = detail::ExFatLayout(s, b, l); break;
        case ntfs::FsKind::Fat: ok = detail::FatLayout(s, b, l); break;
        case ntfs::FsKind::BitLocker: whole.note = "Том зашифрован BitLocker: без разблокировки там только шифрованные данные."; return whole;
        default: break;
    }
    if (!ok) { whole.note = "Файловая система не распознана — читается весь том."; return whole; }
    if (!l.usedKnown) {   // ФС распознана, но карта занятости не прочиталась: весь том, но шагом кластера
        l.used.clear();
        l.freeUnits = l.count;
    }
    if (l.start + l.count * l.unit > s.size()) l.count = (s.size() - std::min(s.size(), l.start)) / l.unit;
    return l;
}

// ---- форматы ----------------------------------------------------------------------------------------------

struct Hit {
    uint64_t off = 0, len = 0;
    std::string ext;          // расширение: jpg, docx, …
    std::string kind;         // описание: «Фото JPEG», …
    uint64_t mtime = 0;       // дата из файла (EXIF, ZIP, PDF) — FILETIME местного времени; 0 — нет
    std::string name;         // f000123.jpg
};

// FILETIME из «Y-M-D h:m:s» (местное время, как записано в файле).
inline uint64_t CivilToFiletime(int y, int mo, int d, int h, int mi, int sc) {
    if (y < 1980 || y > 2100 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || sc > 60) return 0;
    y -= mo <= 2;
    int64_t era = y / 400, yoe = y - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;   // от 1970-01-01
    int64_t secs = days * 86400 + h * 3600 + mi * 60 + sc;
    return (uint64_t)(secs + 11644473600ll) * 10000000ull;
}

struct Ctx {   // во время разбора: где новые заголовки (кончился файл без маркера конца — значит, он обрезан)
    Src& s;
    const Layout& L;
    bool headerAt(uint64_t pos);
};

namespace fmt_ {

inline bool Printable4(const uint8_t* t) {
    for (int i = 0; i < 4; ++i) if (!(t[i] >= 0x20 && t[i] < 0x7F)) return false;
    return true;
}

// Найти образец pat начиная с from до lim. Если поиск пересекает начало кластера, где начинается другой файл
// известного типа, — остановиться (файл обрезан или фрагментирован). Возвращает смещение или UINT64_MAX.
// Следующая граница кластера строго после x.
inline uint64_t NextBoundary(const Layout& L, uint64_t x) {
    if (x < L.start) return L.start;
    return L.start + ((x - L.start) / L.unit + 1) * L.unit;
}
inline uint64_t Find(Ctx& c, uint64_t from, uint64_t lim, const char* pat, size_t pl) {
    std::vector<uint8_t> buf(65536 + pl);
    uint64_t pos = from, nb = NextBoundary(c.L, from);
    while (pos < lim) {
        size_t n = (size_t)std::min<uint64_t>(65536, lim - pos);
        size_t take = (size_t)std::min<uint64_t>(n + pl - 1, lim - pos);
        if (!c.s.get(pos, buf.data(), take)) return UINT64_MAX;
        for (size_t i = 0; i < n; ++i) {
            uint64_t at = pos + i;
            if (at == nb) {
                if (c.headerAt(at)) return UINT64_MAX;
                nb += c.L.unit;
            }
            if (buf[i] == (uint8_t)pat[0] && i + pl <= take && !memcmp(&buf[i], pat, pl)) return at;
        }
        pos += n;
    }
    return UINT64_MAX;
}

// ---- JPEG ----
inline uint64_t ExifDate(const uint8_t* d, size_t n) {   // d — данные сегмента APP1 после длины
    if (n < 14 || memcmp(d, "Exif\0\0", 6)) return 0;
    const uint8_t* t = d + 6;
    size_t tn = n - 6;
    bool le = t[0] == 'I' && t[1] == 'I';
    if (!le && !(t[0] == 'M' && t[1] == 'M')) return 0;
    auto r16 = [&](size_t o) -> uint32_t { return o + 2 <= tn ? (le ? U16(t + o) : B16(t + o)) : 0; };
    auto r32 = [&](size_t o) -> uint32_t { return o + 4 <= tn ? (le ? U32(t + o) : B32(t + o)) : 0; };
    auto findTag = [&](uint32_t ifd, uint16_t tag) -> uint32_t {   // смещение значения или 0
        uint32_t cnt = r16(ifd);
        for (uint32_t i = 0; i < cnt && i < 512; ++i) {
            size_t e = ifd + 2 + i * 12;
            if (e + 12 > tn) break;
            if (r16(e) == tag) return r32(e + 8);   // смещение значения (строка даты длиннее 4 байт)
        }
        return 0;
    };
    auto parse = [&](uint32_t o) -> uint64_t {
        if (!o || o + 19 > tn) return 0;
        const char* p = (const char*)t + o;
        int y, mo, dd, h, mi, sc;
        if (sscanf(p, "%4d:%2d:%2d %2d:%2d:%2d", &y, &mo, &dd, &h, &mi, &sc) != 6) return 0;
        return CivilToFiletime(y, mo, dd, h, mi, sc);
    };
    uint32_t ifd0 = r32(4);
    if (!ifd0 || ifd0 >= tn) return 0;
    uint32_t exif = findTag(ifd0, 0x8769);
    uint64_t v = exif && exif < tn ? parse(findTag(exif, 0x9003)) : 0;   // DateTimeOriginal
    return v ? v : parse(findTag(ifd0, 0x0132));                          // DateTime
}

inline uint64_t Jpeg(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint64_t pos = p + 2;
    bool sos = false, frame = false;
    for (int seg = 0; seg < 2000; ++seg) {
        uint8_t m[4];
        if (pos + 4 > lim || !c.s.get(pos, m, 4) || m[0] != 0xFF) return 0;
        if (m[1] == 0xFF) { ++pos; continue; }   // заполняющие байты
        if (m[1] == 0xD9) return sos && frame ? pos + 2 - p : 0;
        if ((m[1] >= 0xD0 && m[1] <= 0xD7) || m[1] == 0x01) { pos += 2; continue; }
        uint32_t L = B16(m + 2);
        if (L < 2) return 0;
        if (m[1] >= 0xC0 && m[1] <= 0xCF && m[1] != 0xC4 && m[1] != 0xC8 && m[1] != 0xCC) frame = true;
        if (m[1] == 0xE1 && !h.mtime && L > 16) {
            std::vector<uint8_t> d(std::min<uint32_t>(L - 2, 65536));
            if (c.s.get(pos + 4, d.data(), d.size())) h.mtime = ExifDate(d.data(), d.size());
        }
        pos += 2 + L;
        if (m[1] != 0xDA) continue;
        sos = true;
        // данные после SOS: ищем маркер — FF, за которым не 00, не RSTn и не FF (заполнение)
        std::vector<uint8_t> buf(65536 + 1);
        uint64_t nb = NextBoundary(c.L, pos);
        bool found = false;
        while (!found) {
            if (pos + 1 >= lim) return 0;
            size_t n = (size_t)std::min<uint64_t>(65536, lim - pos);
            size_t take = (size_t)std::min<uint64_t>(n + 1, lim - pos);
            if (!c.s.get(pos, buf.data(), take)) return 0;
            for (size_t i = 0; i < n; ++i) {
                uint64_t at = pos + i;
                if (at == nb) {
                    if (c.headerAt(at)) return 0;   // на границе кластера начался другой файл — этот обрезан
                    nb += c.L.unit;
                }
                if (buf[i] != 0xFF || i + 1 >= take) continue;
                uint8_t x = buf[i + 1];
                if (x != 0x00 && x != 0xFF && !(x >= 0xD0 && x <= 0xD7)) { pos = at; found = true; break; }
            }
            if (!found) pos += n;
        }
    }
    return 0;
}

// ---- PNG ----
inline uint64_t Png(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint64_t pos = p + 8;
    for (int k = 0; k < 200000; ++k) {
        uint8_t ch[8];
        if (pos + 12 > lim || !c.s.get(pos, ch, 8)) return 0;
        uint32_t len = B32(ch);
        for (int i = 4; i < 8; ++i) if (!((ch[i] | 0x20) >= 'a' && (ch[i] | 0x20) <= 'z')) return 0;
        if (k == 0 && (memcmp(ch + 4, "IHDR", 4) || len != 13)) return 0;
        if (len > 0x7FFFFFFF) return 0;
        pos += 12 + (uint64_t)len;
        if (!memcmp(ch + 4, "IEND", 4)) return pos <= lim ? pos - p : 0;
    }
    return 0;
}

// ---- GIF ----
inline bool SkipSub(Ctx& c, uint64_t& pos, uint64_t lim) {
    for (int k = 0; k < 10000000; ++k) {
        uint8_t n;
        if (pos >= lim || !c.s.get(pos, &n, 1)) return false;
        pos += 1 + (uint64_t)n;
        if (!n) return true;
    }
    return false;
}
inline uint64_t Gif(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint8_t hd[13];
    if (!c.s.get(p, hd, 13) || !U16(hd + 6) || !U16(hd + 8)) return 0;
    uint64_t pos = p + 13 + ((hd[10] & 0x80) ? 3ull * (2u << (hd[10] & 7)) : 0);
    bool image = false;
    for (int k = 0; k < 1000000; ++k) {
        uint8_t b;
        if (pos >= lim || !c.s.get(pos, &b, 1)) return 0;
        if (b == 0x3B) return image ? pos + 1 - p : 0;
        if (b == 0x21) { pos += 2; if (!SkipSub(c, pos, lim)) return 0; continue; }
        if (b != 0x2C) return 0;
        uint8_t d[10];
        if (!c.s.get(pos, d, 10)) return 0;
        pos += 10 + ((d[9] & 0x80) ? 3ull * (2u << (d[9] & 7)) : 0) + 1;   // + размер кода LZW
        if (!SkipSub(c, pos, lim)) return 0;
        image = true;
    }
    return 0;
}

// ---- BMP ----
inline uint64_t Bmp(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint8_t b[30];
    if (!c.s.get(p, b, 30)) return 0;
    uint32_t size = U32(b + 2), offBits = U32(b + 10), dib = U32(b + 14);
    if (U32(b + 6) != 0 || size < 64 || p + size > lim || offBits < 26 || offBits >= size) return 0;
    if (dib != 12 && dib != 40 && dib != 52 && dib != 56 && dib != 108 && dib != 124) return 0;
    if (dib >= 40) {
        int32_t w = (int32_t)U32(b + 18), hh = (int32_t)U32(b + 22);
        uint16_t planes = U16(b + 26), bpp = U16(b + 28);
        if (w <= 0 || w > 65535 || hh == 0 || hh > 65535 || hh < -65535 || planes != 1 || !(bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32)) return 0;
    }
    return size;
}

// ---- PDF ----
inline uint64_t Pdf(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint64_t e = Find(c, p + 5, lim, "%%EOF", 5);
    if (e == UINT64_MAX) return 0;
    for (int k = 0; k < 64; ++k) {   // дописанные обновления: ещё один %%EOF вскоре после предыдущего
        uint64_t nx = Find(c, e + 5, std::min(lim, e + 5 + (4u << 20)), "%%EOF", 5);
        if (nx == UINT64_MAX) break;
        e = nx;
    }
    uint64_t end = e + 5;
    uint8_t t[2] = {0, 0};
    if (end + 2 <= lim && c.s.get(end, t, 2)) {
        if (t[0] == '\r' && t[1] == '\n') end += 2;
        else if (t[0] == '\n' || t[0] == '\r') end += 1;
    }
    // дата создания: /CreationDate (D:YYYYMMDDHHmmSS
    std::vector<uint8_t> head((size_t)std::min<uint64_t>(16384, end - p));
    if (c.s.get(p, head.data(), head.size())) {
        std::string hs(head.begin(), head.end());
        size_t k = hs.find("/CreationDate");
        if (k != std::string::npos) {
            size_t d = hs.find("D:", k);
            int y, mo, dd, hr = 0, mi = 0, sc = 0;
            if (d != std::string::npos && d < k + 40 && sscanf(hs.c_str() + d + 2, "%4d%2d%2d%2d%2d%2d", &y, &mo, &dd, &hr, &mi, &sc) >= 3)
                h.mtime = CivilToFiletime(y, mo, dd, hr, mi, sc);
        }
    }
    return end - p;
}

// ---- ZIP и форматы на его основе ----
inline uint64_t Zip(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint64_t q = p;
    bool central = false, contentTypes = false;
    std::string kind;
    for (int k = 0; k < 2000000; ++k) {
        uint8_t b[46];
        if (q + 4 > lim || !c.s.get(q, b, 4)) return 0;
        uint32_t sig = U32(b);
        if (sig == 0x04034b50 && !central) {
            if (q + 30 > lim || !c.s.get(q, b, 30)) return 0;
            uint16_t ver = U16(b + 4), fl = U16(b + 6), nl = U16(b + 26), xl = U16(b + 28);
            uint64_t cs = U32(b + 18), us = U32(b + 22);
            if (ver > 63 || !nl || nl > 1024) return 0;
            if (cs == 0xFFFFFFFF || us == 0xFFFFFFFF) {   // ZIP64: настоящие размеры — в дополнительном поле 0x0001
                std::vector<uint8_t> x(xl);
                if (xl && !c.s.get(q + 30 + nl, x.data(), xl)) return 0;
                bool got = false;
                for (size_t i = 0; i + 4 <= x.size();) {
                    uint16_t tag = U16(&x[i]), sz = U16(&x[i + 2]);
                    if (i + 4 + sz > x.size()) break;
                    if (tag == 1) {
                        size_t o = i + 4;
                        if (us == 0xFFFFFFFF && o + 8 <= i + 4 + sz) { us = U64(&x[o]); o += 8; }
                        if (cs == 0xFFFFFFFF && o + 8 <= i + 4 + sz) { cs = U64(&x[o]); got = true; }
                    }
                    i += 4 + sz;
                }
                if (!got && cs == 0xFFFFFFFF) return 0;
            }
            std::string name(nl, '\0');
            if (!c.s.get(q + 30, &name[0], nl)) return 0;
            if (k == 0) {
                // Word/Excel/PowerPoint пишут во все записи 1980-01-01 00:00 — это не дата, а «пусто»
                if (U16(b + 12) != 0x21) h.mtime = CivilToFiletime(1980 + (U16(b + 12) >> 9), (U16(b + 12) >> 5) & 15, U16(b + 12) & 31, U16(b + 10) >> 11, (U16(b + 10) >> 5) & 63, (U16(b + 10) & 31) * 2);
                if (name == "mimetype" && U16(b + 8) == 0 && cs < 100) {
                    std::string mt(cs, '\0');
                    if (c.s.get(q + 30 + nl + xl, &mt[0], cs)) {
                        if (mt.find("opendocument.text") != std::string::npos) kind = "odt";
                        else if (mt.find("opendocument.spreadsheet") != std::string::npos) kind = "ods";
                        else if (mt.find("opendocument.presentation") != std::string::npos) kind = "odp";
                        else if (mt.find("epub") != std::string::npos) kind = "epub";
                    }
                }
            }
            if (name == "[Content_Types].xml") contentTypes = true;
            if (kind.empty()) {
                if (!name.compare(0, 5, "word/")) kind = "docx";
                else if (!name.compare(0, 3, "xl/")) kind = "xlsx";
                else if (!name.compare(0, 4, "ppt/")) kind = "pptx";
                else if (name == "AndroidManifest.xml") kind = "apk";
                else if (name == "META-INF/MANIFEST.MF") kind = "jar";
            }
            uint64_t data = q + 30 + nl + xl;
            if ((fl & 8) && cs == 0) {   // размер после данных (data descriptor): ищем следующую сигнатуру
                uint64_t nx = data;
                for (;;) {
                    nx = Find(c, nx, lim, "PK", 2);
                    if (nx == UINT64_MAX) return 0;
                    uint8_t s4[4];
                    if (!c.s.get(nx, s4, 4)) return 0;
                    uint32_t ns = U32(s4);
                    if (ns == 0x08074b50) {   // дескриптор: 16 байт, у ZIP64 — 24; дальше должна быть сигнатура
                        uint8_t a[4] = {0, 0, 0, 0}, z[4] = {0, 0, 0, 0};
                        c.s.get(nx + 16, a, 4);
                        c.s.get(nx + 24, z, 4);
                        uint32_t sa = U32(a), sz = U32(z);
                        q = (sa == 0x04034b50 || sa == 0x02014b50) ? nx + 16 : (sz == 0x04034b50 || sz == 0x02014b50) ? nx + 24 : nx + 16;
                        break;
                    }
                    if (ns == 0x04034b50 || ns == 0x02014b50) { q = nx; break; }
                    nx += 2;
                }
            } else q = data + cs;
        } else if (sig == 0x08074b50) q += 16;
        else if (sig == 0x02014b50) {
            if (q + 46 > lim || !c.s.get(q, b, 46)) return 0;
            central = true;
            q += 46 + (uint64_t)U16(b + 28) + U16(b + 30) + U16(b + 32);
        } else if (sig == 0x05054b50) {
            if (!c.s.get(q, b, 6)) return 0;
            q += 6 + (uint64_t)U16(b + 4);
        } else if (sig == 0x06064b50) {
            if (!c.s.get(q, b, 12)) return 0;
            q += 12 + U64(b + 4);
        } else if (sig == 0x07064b50) q += 20;
        else if (sig == 0x06054b50) {
            if (q + 22 > lim || !c.s.get(q, b, 22)) return 0;
            uint64_t end = q + 22 + U16(b + 20);
            if (end > lim || !central) return 0;
            h.ext = kind.empty() ? (contentTypes ? "docx" : "zip") : kind;
            return end - p;
        } else return 0;
        if (q > lim) return 0;
    }
    return 0;
}

// ---- 7z ----
inline uint64_t SevenZip(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint8_t b[32];
    if (!c.s.get(p, b, 32) || b[6] != 0) return 0;
    uint64_t off = U64(b + 12), sz = U64(b + 20);
    if (!sz || sz > (1u << 30) || off > lim - p) return 0;
    uint64_t total = 32 + off + sz;
    return p + total <= lim ? total : 0;
}

// ---- RAR ----
inline bool Vint(Ctx& c, uint64_t& pos, uint64_t& v) {
    v = 0;
    for (int i = 0; i < 10; ++i) {
        uint8_t b;
        if (!c.s.get(pos++, &b, 1)) return false;
        v |= (uint64_t)(b & 0x7F) << (7 * i);
        if (!(b & 0x80)) return true;
    }
    return false;
}
inline uint64_t Rar(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint8_t s8[8];
    if (!c.s.get(p, s8, 8)) return 0;
    if (s8[6] == 0x01 && s8[7] == 0x00) {   // RAR 5
        uint64_t pos = p + 8;
        for (int k = 0; k < 1000000; ++k) {
            if (pos + 6 > lim) return 0;
            uint64_t q = pos + 4, hsz, type, flags, extra = 0, data = 0;
            if (!Vint(c, q, hsz) || !hsz || hsz > (2u << 20)) return 0;
            uint64_t body = q;
            if (!Vint(c, q, type) || !Vint(c, q, flags)) return 0;
            if (flags & 1) { if (!Vint(c, q, extra)) return 0; }
            if (flags & 2) { if (!Vint(c, q, data)) return 0; }
            if (type < 1 || type > 5) return 0;
            pos = body + hsz + data;
            if (pos > lim) return 0;
            if (type == 5) return pos - p;
        }
        return 0;
    }
    if (s8[6] != 0x00) return 0;   // RAR 4
    uint64_t pos = p + 7;
    for (int k = 0; k < 1000000; ++k) {
        uint8_t b[11];
        if (pos + 7 > lim || !c.s.get(pos, b, 7)) return 0;
        uint8_t type = b[2];
        uint16_t fl = U16(b + 3), sz = U16(b + 5);
        if (sz < 7 || type < 0x72 || type > 0x7B) return 0;
        uint64_t add = 0;
        if (fl & 0x8000) { if (!c.s.get(pos + 7, b + 7, 4)) return 0; add = U32(b + 7); }
        if (type == 0x7B) return pos + sz <= lim ? pos + sz - p : 0;
        pos += sz + add;
    }
    return 0;
}

// ---- OLE (DOC, XLS, PPT, MSG) ----
inline uint64_t Ole(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint8_t hd[512];
    if (!c.s.get(p, hd, 512)) return 0;
    uint16_t major = U16(hd + 0x1A), shift = U16(hd + 0x1E);
    if (U16(hd + 0x1C) != 0xFFFE || !((major == 3 && shift == 9) || (major == 4 && shift == 12))) return 0;
    uint64_t ss = 1ull << shift;
    uint32_t nFat = U32(hd + 0x2C), dirStart = U32(hd + 0x30), difat = U32(hd + 0x44), nDifat = U32(hd + 0x48);
    if (!nFat || nFat > 200000) return 0;
    std::vector<uint32_t> fatSecs;
    for (int i = 0; i < 109 && fatSecs.size() < nFat; ++i) fatSecs.push_back(U32(hd + 0x4C + 4 * i));
    std::vector<uint8_t> sec((size_t)ss);
    for (uint32_t d = 0, s = difat; d < nDifat && fatSecs.size() < nFat && s < 0xFFFFFFFA; ++d) {
        if (!c.s.get(p + (s + 1ull) * ss, sec.data(), sec.size())) return 0;
        for (size_t i = 0; i + 4 < ss && fatSecs.size() < nFat; i += 4) fatSecs.push_back(U32(&sec[i]));
        s = U32(&sec[ss - 4]);
    }
    std::vector<uint32_t> fat;
    uint64_t hi = 0;
    for (uint32_t fs : fatSecs) {
        if (fs >= 0xFFFFFFFA) return 0;
        if (p + (fs + 2ull) * ss > lim || !c.s.get(p + (fs + 1ull) * ss, sec.data(), sec.size())) return 0;
        hi = std::max<uint64_t>(hi, fs);
        for (size_t i = 0; i < ss; i += 4) {
            uint32_t e = U32(&sec[i]);
            if (e != 0xFFFFFFFF) hi = std::max<uint64_t>(hi, fat.size());
            fat.push_back(e);
        }
    }
    uint64_t total = (hi + 2) * ss;
    if (p + total > lim || dirStart >= fat.size()) return 0;
    // тип — по именам потоков в каталоге
    h.ext = "ole";
    uint32_t d = dirStart;
    for (int hop = 0; hop < 32 && d < fat.size(); ++hop) {
        if (!c.s.get(p + (d + 1ull) * ss, sec.data(), sec.size())) break;
        for (size_t e = 0; e + 128 <= ss; e += 128) {
            uint16_t nl = U16(&sec[e + 0x40]);
            if (nl < 2 || nl > 64) continue;
            std::string n = ntfs::Utf16ToUtf8(&sec[e], nl / 2 - 1);
            if (n == "WordDocument") { h.ext = "doc"; return total; }
            if (n == "Workbook" || n == "Book") { h.ext = "xls"; return total; }
            if (n == "PowerPoint Document") { h.ext = "ppt"; return total; }
            if (!n.compare(0, 12, "__substg1.0_")) { h.ext = "msg"; return total; }
            if (n == "VisioDocument") { h.ext = "vsd"; return total; }
        }
        d = fat[d];
    }
    return total;
}

// ---- MP4 / MOV / HEIC ----
inline uint64_t Mp4(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint8_t b[16];
    if (!c.s.get(p, b, 12)) return 0;
    uint32_t fs = B32(b);
    if (fs < 12 || fs > 1024 || memcmp(b + 4, "ftyp", 4) || !Printable4(b + 8)) return 0;
    std::string brand((const char*)b + 8, 4);
    static const char* known[] = {"ftyp", "moov", "mdat", "free", "skip", "wide", "uuid", "meta", "pdin", "moof", "mfra", "sidx", "styp", "pnot", "PICT", "junk", "prfl", "emsg", "iinf", "iloc", "iprp", "idat", "beam"};
    bool moov = false, mdat = false, meta = false;
    uint64_t pos = p;
    for (int k = 0; k < 100000; ++k) {
        if (pos == lim) break;
        if (pos + 8 > lim || !c.s.get(pos, b, 8)) break;
        bool kn = false;
        for (auto* t : known) if (!memcmp(b + 4, t, 4)) kn = true;
        if (!kn) break;   // неизвестный блок — файл кончился раньше
        uint64_t sz = B32(b);
        if (sz == 1) { if (!c.s.get(pos + 8, b + 8, 8)) return 0; sz = B64(b + 8); if (sz < 16) return 0; }
        else if (sz < 8) return 0;   // 0 («до конца файла») — размер не узнать
        if (!memcmp(b + 4, "moov", 4)) moov = true;
        if (!memcmp(b + 4, "mdat", 4)) mdat = true;
        if (!memcmp(b + 4, "meta", 4)) meta = true;
        if (pos + sz > lim) return 0;
        pos += sz;
    }
    bool heic = brand == "heic" || brand == "heix" || brand == "mif1" || brand == "msf1" || brand == "hevc" || brand == "avif";
    if (!((moov && mdat) || (heic && meta && mdat))) return 0;
    h.ext = brand == "crx " ? "cr3" : brand == "qt  " ? "mov" : heic ? (brand == "avif" ? "avif" : "heic") : brand == "M4A " ? "m4a" : !brand.compare(0, 3, "3gp") ? "3gp" : "mp4";
    return pos - p;
}

// ---- EXE / DLL / SYS (PE) ----
// Размер: заголовки + конец последней секции + таблица сертификатов (цифровая подпись лежит за секциями).
// Данные, дописанные за подписью без описания (некоторые установщики), так не узнать — файл будет короче.
inline uint64_t Pe(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint8_t mz[64];
    if (!c.s.get(p, mz, 64)) return 0;
    uint32_t lfa = U32(mz + 0x3C);
    if (lfa < 0x40 || lfa > 0x10000) return 0;
    uint8_t hd[24 + 240];
    if (!c.s.get(p + lfa, hd, sizeof hd) || memcmp(hd, "PE\0\0", 4)) return 0;
    uint16_t nsec = U16(hd + 6), optSize = U16(hd + 20), chars = U16(hd + 22);
    if (!nsec || nsec > 96 || optSize < 96 || optSize > 240) return 0;
    const uint8_t* opt = hd + 24;
    uint16_t magic = U16(opt);
    if (magic != 0x10B && magic != 0x20B) return 0;
    bool plus = magic == 0x20B;
    uint32_t headers = U32(opt + 60), fileAlign = U32(opt + 36), sub = U16(opt + 68);
    if (fileAlign < 512 && fileAlign != U32(opt + 32)) return 0;   // выравнивание: 512…64К (или как у секций в памяти)
    uint64_t end = headers;
    uint32_t nDirs = U32(opt + (plus ? 108 : 92));
    if (nDirs > 4 && (size_t)(plus ? 112 : 96) + 5 * 8 <= optSize) {   // каталог 4 — сертификаты: смещение в файле, а не в памяти
        const uint8_t* sec = opt + (plus ? 112 : 96) + 4 * 8;
        uint32_t va = U32(sec), sz = U32(sec + 4);
        if (va && sz && va < lim - p) end = std::max<uint64_t>(end, (uint64_t)va + sz);
    }
    std::vector<uint8_t> st((size_t)nsec * 40);
    if (!c.s.get(p + lfa + 24 + optSize, st.data(), st.size())) return 0;
    for (uint16_t i = 0; i < nsec; ++i) {
        uint32_t raw = U32(&st[i * 40 + 16]), ptr = U32(&st[i * 40 + 20]);
        if (raw && ptr) end = std::max<uint64_t>(end, (uint64_t)ptr + raw);
    }
    uint32_t symPtr = U32(hd + 12), nSym = U32(hd + 16);   // таблица символов COFF (Go, MinGW) и за ней таблица строк
    if (symPtr && nSym && nSym < (1u << 24) && symPtr < lim - p) {
        uint64_t strTab = (uint64_t)symPtr + (uint64_t)nSym * 18;
        uint8_t z[4];
        if (strTab + 4 <= lim - p && c.s.get(p + strTab, z, 4) && U32(z) >= 4 && U32(z) < (256u << 20)) end = std::max<uint64_t>(end, strTab + U32(z));
    }
    if (end < 512 || p + end > lim) return 0;
    h.ext = (chars & 0x2000) ? "dll" : sub == 1 ? "sys" : "exe";
    return end;
}

// ---- MP3 ----
inline uint32_t Mp3Frame(const uint8_t* b, uint32_t& key) {   // длина кадра MPEG audio или 0
    if (b[0] != 0xFF || (b[1] & 0xE0) != 0xE0) return 0;
    int ver = (b[1] >> 3) & 3, layer = (b[1] >> 1) & 3, bi = b[2] >> 4, si = (b[2] >> 2) & 3, pad = (b[2] >> 1) & 1;
    if (ver == 1 || layer == 0 || bi == 0 || bi == 15 || si == 3) return 0;
    static const uint16_t br[2][3][15] = {
        {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448}, {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384}, {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}},
        {{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}}};
    static const uint32_t sr[3][3] = {{11025, 12000, 8000}, {22050, 24000, 16000}, {44100, 48000, 32000}};
    bool v1 = ver == 3;
    int li = 3 - layer;   // 0 — Layer I, 1 — II, 2 — III
    uint32_t rate = br[v1 ? 0 : 1][li][bi] * 1000u, hz = sr[ver == 0 ? 0 : ver == 2 ? 1 : 2][si];
    key = (uint32_t)(b[1] & 0xFE) << 8 | (uint32_t)si;   // версия, слой, частота — одинаковы во всём файле
    if (li == 0) return (12 * rate / hz + pad) * 4;
    return (li == 2 && !v1 ? 72 : 144) * rate / hz + pad;
}
inline uint64_t Mp3(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint64_t pos = p;
    uint8_t b[10];
    bool id3 = false;
    if (!c.s.get(p, b, 10)) return 0;
    if (!memcmp(b, "ID3", 3)) {
        if (b[3] < 2 || b[3] > 4 || ((b[6] | b[7] | b[8] | b[9]) & 0x80)) return 0;
        uint32_t sz = (uint32_t)b[6] << 21 | (uint32_t)b[7] << 14 | (uint32_t)b[8] << 7 | b[9];
        pos += 10 + sz + ((b[5] & 0x10) ? 10 : 0);
        id3 = true;
        // иногда перед первым кадром — нули
        for (int k = 0; k < 4096 && pos + 4 <= lim; ++k) { uint8_t z; if (!c.s.get(pos, &z, 1) || z) break; ++pos; }
    }
    uint32_t key0 = 0;
    int frames = 0;
    for (; frames < 2000000; ++frames) {
        uint8_t f[4];
        if (pos + 4 > lim || !c.s.get(pos, f, 4)) break;
        uint32_t key = 0, len = Mp3Frame(f, key);
        if (!len || (frames && key != key0)) break;
        if (!frames) key0 = key;
        if (pos + len > lim) break;
        pos += len;
    }
    if (frames < (id3 ? 3 : 8)) return 0;   // без тега — нужна длинная цепочка, чтобы не путать со случайными байтами
    uint8_t t[3];
    if (pos + 128 <= lim && c.s.get(pos, t, 3) && !memcmp(t, "TAG", 3)) pos += 128;   // ID3v1 в конце
    return pos - p;
}

// ---- SQLite ----
inline uint64_t Sqlite(Ctx& c, uint64_t p, uint64_t lim, Hit&) {
    uint8_t b[100];
    if (!c.s.get(p, b, 100)) return 0;
    uint32_t ps = B16(b + 16);
    if (ps == 1) ps = 65536;
    if (ps < 512 || (ps & (ps - 1)) || b[18] < 1 || b[18] > 2 || b[19] < 1 || b[19] > 2 || b[21] != 64 || b[22] != 32 || b[23] != 32) return 0;
    uint32_t pages = B32(b + 28);
    if (!pages || B32(b + 24) != B32(b + 92)) return 0;   // счётчик страниц достоверен только при совпадении
    uint64_t total = (uint64_t)ps * pages;
    return p + total <= lim ? total : 0;
}

// ---- RIFF (WAV, AVI, WEBP) ----
inline uint64_t Riff(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint8_t b[12];
    if (!c.s.get(p, b, 12)) return 0;
    uint64_t total = (uint64_t)U32(b + 4) + 8;
    if (!memcmp(b + 8, "WAVE", 4)) h.ext = "wav";
    else if (!memcmp(b + 8, "AVI ", 4)) h.ext = "avi";
    else if (!memcmp(b + 8, "WEBP", 4)) h.ext = "webp";
    else return 0;
    if (total < 20 || p + total > lim) return 0;
    return total;
}

// ---- TIFF и RAW-фото (CR2, NEF, ARW, DNG, PEF, SR2, ORF, RW2) ----
// Общего размера в TIFF нет: конец файла — самый дальний байт, на который ссылаются каталоги (IFD):
// значения тегов, полосы и плитки изображения, встроенные JPEG-превью, вложенные каталоги (SubIFD, EXIF).
inline uint64_t Tiff(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint8_t hd[16];
    if (!c.s.get(p, hd, 16)) return 0;
    bool le = hd[0] == 'I';
    uint16_t magic = le ? U16(hd + 2) : B16(hd + 2);
    if (!(magic == 42 || (le && (magic == 0x4F52 || magic == 0x5352 || magic == 0x55)))) return 0;   // 42 — TIFF, ORF, RW2
    uint64_t room = lim - p;
    auto r16 = [&](uint64_t o, uint32_t& v) { uint8_t b[2]; if (o + 2 > room || !c.s.get(p + o, b, 2)) return false; v = le ? U16(b) : B16(b); return true; };
    auto r32 = [&](uint64_t o, uint32_t& v) { uint8_t b[4]; if (o + 4 > room || !c.s.get(p + o, b, 4)) return false; v = le ? U32(b) : B32(b); return true; };
    uint32_t ifd0 = 0;
    if (!r32(4, ifd0) || ifd0 < 8 || ifd0 >= room) return 0;
    static const int tsz[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4};   // размер элемента по типу 1…13
    uint64_t end = 8;
    std::vector<uint32_t> queue = {ifd0}, seen;
    std::string make;
    bool dng = false, sr2 = false;
    uint64_t date = 0;
    int ifds = 0, entriesTotal = 0;
    while (!queue.empty() && ifds < 64) {
        uint32_t ifd = queue.back();
        queue.pop_back();
        if (std::find(seen.begin(), seen.end(), ifd) != seen.end()) continue;
        seen.push_back(ifd);
        uint32_t n = 0;
        if (!r16(ifd, n) || n == 0 || n > 1000) { if (ifds == 0) return 0; continue; }
        ++ifds;
        std::vector<uint8_t> e((size_t)n * 12);
        if (ifd + 2 + e.size() + 4 > room || !c.s.get(p + ifd + 2, e.data(), e.size())) { if (ifds == 1) return 0; continue; }
        end = std::max<uint64_t>(end, ifd + 2 + e.size() + 4);
        uint32_t stripOff = 0, stripCnt = 0, tileOff = 0, tileCnt = 0, jpgOff = 0, jpgLen = 0, nOffs = 0, nCnts = 0, nTOffs = 0, nTCnts = 0;
        uint32_t tyOffs = 4, tyCnts = 4, tyTOffs = 4, tyTCnts = 4;   // тип массивов: 3 — SHORT, 4 — LONG
        int bad = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* x = &e[(size_t)i * 12];
            uint32_t tag = le ? U16(x) : B16(x), type = le ? U16(x + 2) : B16(x + 2), cnt = le ? U32(x + 4) : B32(x + 4), val = le ? U32(x + 8) : B32(x + 8);
            if (type < 1 || type > 13) { ++bad; continue; }
            uint64_t bytes = (uint64_t)tsz[type] * cnt;
            if (bytes > 4) {
                if (val + bytes > room) { ++bad; continue; }
                end = std::max<uint64_t>(end, val + bytes);
            }
            auto one = [&]() -> uint32_t { if (bytes <= 4) return type == 3 && cnt == 1 ? (le ? U16(x + 8) : B16(x + 8)) : val; uint32_t v = 0; if (type == 3) r16(val, v); else r32(val, v); return v; };
            switch (tag) {
                case 273: stripOff = val; nOffs = cnt; tyOffs = type; if (cnt == 1) stripOff = one(); break;      // StripOffsets
                case 279: stripCnt = val; nCnts = cnt; tyCnts = type; if (cnt == 1) stripCnt = one(); break;      // StripByteCounts
                case 324: tileOff = val; nTOffs = cnt; tyTOffs = type; if (cnt == 1) tileOff = one(); break;      // TileOffsets
                case 325: tileCnt = val; nTCnts = cnt; tyTCnts = type; if (cnt == 1) tileCnt = one(); break;      // TileByteCounts
                case 513: jpgOff = one(); break;                                                          // JPEGInterchangeFormat
                case 514: jpgLen = one(); break;
                case 330: case 34665: case 34853: {                                                       // SubIFDs, EXIF, GPS
                    if (cnt == 1) queue.push_back(one());
                    else for (uint32_t k = 0; k < cnt && k < 16; ++k) { uint32_t v = 0; if (r32(val + 4 * k, v)) queue.push_back(v); }
                    break;
                }
                case 271: {                                                                              // Make
                    char m[16] = {0};
                    if (bytes <= 4) memcpy(m, x + 8, 4);
                    else if (val + std::min<uint64_t>(bytes, 15) <= room) c.s.get(p + val, m, (size_t)std::min<uint64_t>(bytes, 15));
                    if (make.empty()) make = m;
                    break;
                }
                case 306: case 36867: {                                                                  // DateTime, DateTimeOriginal
                    char d[20] = {0};
                    int y, mo, dd, hh, mi, sc;
                    if (bytes >= 19 && c.s.get(p + val, d, 19) && sscanf(d, "%4d:%2d:%2d %2d:%2d:%2d", &y, &mo, &dd, &hh, &mi, &sc) == 6) {
                        uint64_t t = CivilToFiletime(y, mo, dd, hh, mi, sc);
                        if (t && (tag == 36867 || !date)) date = t;
                    }
                    break;
                }
                case 50706: dng = true; break;                                                           // DNGVersion
                case 29184: sr2 = true; break;                                                           // Sony SR2Private
            }
            ++entriesTotal;
        }
        if (bad * 2 > (int)n) { if (ifds == 1) return 0; continue; }   // не каталог TIFF
        // полосы и плитки: одна — по значению, много — массивы смещений и длин
        auto spans = [&](uint32_t offs, uint32_t nO, uint32_t tO, uint32_t cnts, uint32_t nC, uint32_t tC) {
            if (!nO || nO != nC) return;
            if (nO == 1) { if (offs && cnts && (uint64_t)offs + cnts <= room) end = std::max<uint64_t>(end, (uint64_t)offs + cnts); return; }
            if ((uint64_t)tsz[tO == 3 ? 3 : 4] * nO <= 4 || (uint64_t)tsz[tC == 3 ? 3 : 4] * nC <= 4) return;   // массив внутри записи — так не бывает у снимков
            auto at = [&](uint32_t base, uint32_t ty, uint32_t k, uint32_t& v) { return ty == 3 ? r16(base + 2ull * k, v) : r32(base + 4ull * k, v); };
            for (uint32_t k = 0; k < nO && k < 65536; ++k) {
                uint32_t o = 0, l = 0;
                if (!at(offs, tO, k, o) || !at(cnts, tC, k, l)) break;
                if ((uint64_t)o + l <= room) end = std::max<uint64_t>(end, (uint64_t)o + l);
            }
        };
        spans(stripOff, nOffs, tyOffs, stripCnt, nCnts, tyCnts);
        spans(tileOff, nTOffs, tyTOffs, tileCnt, nTCnts, tyTCnts);
        if (jpgOff && jpgLen && (uint64_t)jpgOff + jpgLen <= room) end = std::max<uint64_t>(end, (uint64_t)jpgOff + jpgLen);
        uint32_t next = 0;
        if (r32(ifd + 2 + (uint64_t)n * 12, next) && next >= 8 && next < room) queue.push_back(next);
    }
    if (entriesTotal < 4 || end < 512) return 0;
    std::string mk;
    for (char ch : make) mk += (char)toupper((unsigned char)ch);
    uint8_t b8[4] = {0};
    c.s.get(p + 8, b8, 3);
    if (magic == 0x4F52 || magic == 0x5352) h.ext = "orf";
    else if (magic == 0x55) h.ext = "rw2";
    else if (!memcmp(b8, "CR\x02", 3)) h.ext = "cr2";
    else if (dng) h.ext = "dng";
    else if (!mk.compare(0, 5, "NIKON")) h.ext = "nef";
    else if (!mk.compare(0, 4, "SONY")) h.ext = sr2 ? "sr2" : "arw";
    else if (!mk.compare(0, 6, "PENTAX") || !mk.compare(0, 5, "RICOH")) h.ext = "pef";
    else if (!mk.compare(0, 8, "OLYMPUS")) h.ext = "orf";
    else h.ext = "tif";
    h.mtime = date;
    return end;
}

// ---- почта Outlook PST / OST ----
// Заголовок [MS-PST]: «!BDN», клиент «SM» (PST) или «SO» (OST), версия 14–15 — ANSI, 23 и выше — Unicode;
// размер файла — ibFileEof в структуре ROOT заголовка.
inline uint64_t Pst(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint8_t b[0xC0];
    if (!c.s.get(p, b, sizeof b)) return 0;
    if (!(b[8] == 'S' && (b[9] == 'M' || b[9] == 'O'))) return 0;
    uint16_t ver = U16(b + 10);
    uint64_t size = 0;
    if (ver == 14 || ver == 15) size = U32(b + 0xA8);
    else if (ver >= 23 && ver <= 40) size = U64(b + 0xB8);
    else return 0;
    if (size < 8192 || size % 512 || size > lim - p) return 0;
    h.ext = b[9] == 'M' ? "pst" : "ost";
    return size;
}

// ---- MKV / WebM (EBML) ----
namespace ebml {
inline bool Id(Ctx& c, uint64_t& pos, uint64_t lim, uint32_t& id) {   // ID с маркером длины
    uint8_t b[4];
    if (pos >= lim || !c.s.get(pos, b, 1)) return false;
    int n = b[0] & 0x80 ? 1 : b[0] & 0x40 ? 2 : b[0] & 0x20 ? 3 : b[0] & 0x10 ? 4 : 0;
    if (!n || pos + n > lim || !c.s.get(pos, b, (size_t)n)) return false;
    id = 0;
    for (int i = 0; i < n; ++i) id = id << 8 | b[i];
    pos += (uint64_t)n;
    return true;
}
inline bool Size(Ctx& c, uint64_t& pos, uint64_t lim, uint64_t& v, bool& unknown) {
    uint8_t b[8];
    if (pos >= lim || !c.s.get(pos, b, 1)) return false;
    int n = 0;
    for (int i = 0; i < 8; ++i) if (b[0] & (0x80 >> i)) { n = i + 1; break; }
    if (!n || pos + n > lim || !c.s.get(pos, b, (size_t)n)) return false;
    v = b[0] & (0xFF >> n);
    bool ones = v == (uint64_t)(0xFF >> n);
    for (int i = 1; i < n; ++i) { v = v << 8 | b[i]; ones = ones && b[i] == 0xFF; }
    unknown = ones;
    pos += (uint64_t)n;
    return true;
}
inline bool TopLevel(uint32_t id) {   // элементы верхнего уровня внутри Segment
    switch (id) {
        case 0x114D9B74: case 0x1549A966: case 0x1654AE6B: case 0x1F43B675: case 0x1C53BB6B: case 0x1941A469: case 0x1043A770:
        case 0x1254C367: case 0xEC: case 0xBF: return true;
        default: return false;
    }
}
}  // namespace ebml
inline uint64_t Mkv(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    uint64_t pos = p, sz = 0;
    uint32_t id = 0;
    bool unk = false;
    if (!ebml::Id(c, pos, lim, id) || id != 0x1A45DFA3 || !ebml::Size(c, pos, lim, sz, unk) || unk || sz > 4096 || pos + sz > lim) return 0;
    std::vector<uint8_t> hd((size_t)sz);
    if (!c.s.get(pos, hd.data(), hd.size())) return 0;
    std::string doc;
    for (size_t i = 0; i + 3 < hd.size(); ++i)
        if (hd[i] == 0x42 && hd[i + 1] == 0x82) {   // DocType
            size_t n = hd[i + 2] & 0x7F;
            if ((hd[i + 2] & 0x80) && i + 3 + n <= hd.size()) doc.assign((const char*)&hd[i + 3], n);
            break;
        }
    while (!doc.empty() && !doc.back()) doc.pop_back();
    if (doc == "webm") h.ext = "webm";
    else if (doc == "matroska") h.ext = "mkv";
    else return 0;
    pos += sz;
    if (!ebml::Id(c, pos, lim, id) || id != 0x18538067 || !ebml::Size(c, pos, lim, sz, unk)) return 0;   // Segment
    if (!unk) return pos + sz <= lim && sz > 0 ? pos + sz - p : 0;
    // размер Segment не записан (запись прервалась) — идём по элементам верхнего уровня, пока они узнаются
    uint64_t end = pos;
    for (int guard = 0; guard < 10000000; ++guard) {
        uint64_t q = end, esz = 0;
        if (!ebml::Id(c, q, lim, id) || !ebml::TopLevel(id) || !ebml::Size(c, q, lim, esz, unk) || unk || q + esz > lim) break;
        end = q + esz;
    }
    return end > pos ? end - p : 0;
}

// ---- RTF ----
// Текстовый документ «{\rtf1 …}»: конец — закрывающая скобка верхнего уровня. Экранированные «\{ \}» и
// двоичные вставки «\binN» скобками не считаются. RTF — текст: управляющий байт (кроме перевода строки и
// табуляции) или граница кластера с новым файлом — не RTF или документ обрезан; байтов выше 0x7F — не больше 5 %.
inline uint64_t Rtf(Ctx& c, uint64_t p, uint64_t lim, Hit& h) {
    (void)h;
    std::vector<uint8_t> buf(65536);
    uint64_t pos = p, nb = NextBoundary(c.L, p);
    int depth = 0;
    bool esc = false;
    uint64_t high = 0, text = 0;
    uint8_t after = 0;
    if (!c.s.get(p + 6, &after, 1) || !(after == '\\' || after == ' ' || after == '\r' || after == '\n' || after == '{' || after == '}')) return 0;
    while (pos < lim) {
        size_t n = (size_t)std::min<uint64_t>(buf.size(), lim - pos);
        if (!c.s.get(pos, buf.data(), n)) return 0;
        for (size_t i = 0; i < n; ++i) {
            uint64_t at = pos + i;
            if (at == nb) {
                if (at != p && c.headerAt(at)) return 0;
                nb += c.L.unit;
            }
            uint8_t ch = buf[i];
            if (ch < 0x20 && ch != '\r' && ch != '\n' && ch != '\t') return 0;
            ++text;
            if (ch >= 0x80) ++high;
            if (esc) {
                esc = false;
                if (ch == 'b' && i + 3 < n && !memcmp(&buf[i], "bin", 3)) {   // \binN — N байт двоичных данных
                    size_t k = i + 3;
                    uint64_t len = 0;
                    while (k < n && buf[k] >= '0' && buf[k] <= '9' && len < (1ull << 40)) len = len * 10 + (buf[k++] - '0');
                    if (k < n && buf[k] == ' ') ++k;
                    uint64_t skipTo = pos + k + len;
                    if (len && skipTo < lim) { pos = skipTo; goto next; }
                }
                continue;
            }
            if (ch == '\\') esc = true;
            else if (ch == '{') ++depth;
            else if (ch == '}' && --depth == 0) return high * 20 <= text && at + 1 - p >= 32 ? at + 1 - p : 0;
        }
        pos += n;
        continue;
    next:;
        nb = NextBoundary(c.L, pos - 1);
    }
    return 0;
}

}  // namespace fmt_

struct Format {
    const char* ext;
    const char* kind;
    const char* sig;
    size_t sigLen, sigOff;
    uint64_t maxSize;
    uint64_t (*len)(Ctx&, uint64_t, uint64_t, Hit&);
    bool stopsSearch;   // начало этого формата в начале кластера означает «новый файл»
};

inline const std::vector<Format>& Formats() {
    static const std::vector<Format> f = {
        {"jpg", "Фото JPEG", "\xFF\xD8\xFF", 3, 0, 64ull << 20, fmt_::Jpeg, true},
        {"png", "Картинка PNG", "\x89PNG\r\n\x1A\n", 8, 0, 256ull << 20, fmt_::Png, true},
        {"gif", "Картинка GIF", "GIF8", 4, 0, 64ull << 20, fmt_::Gif, true},
        {"bmp", "Картинка BMP", "BM", 2, 0, 512ull << 20, fmt_::Bmp, false},
        {"pdf", "Документ PDF", "%PDF-", 5, 0, 512ull << 20, fmt_::Pdf, true},
        {"zip", "Архив ZIP / документ Office", "PK\x03\x04", 4, 0, 4ull << 30, fmt_::Zip, true},
        {"7z", "Архив 7z", "7z\xBC\xAF\x27\x1C", 6, 0, 64ull << 30, fmt_::SevenZip, true},
        {"rar", "Архив RAR", "Rar!\x1A\x07", 6, 0, 64ull << 30, fmt_::Rar, true},
        {"doc", "Документ Office 97–2003", "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8, 0, 2ull << 30, fmt_::Ole, true},
        {"mp4", "Видео MP4 / MOV / фото HEIC", "ftyp", 4, 4, 64ull << 30, fmt_::Mp4, true},
        {"sqlite", "База SQLite", "SQLite format 3\0", 16, 0, 16ull << 30, fmt_::Sqlite, true},
        {"exe", "Программа EXE / DLL", "MZ", 2, 0, 1ull << 30, fmt_::Pe, false},
        {"mp3", "Звук MP3", "ID3", 3, 0, 1ull << 30, fmt_::Mp3, true},
        {"mp3", "Звук MP3", "\xFF\xFB", 2, 0, 1ull << 30, fmt_::Mp3, false},
        {"mp3", "Звук MP3", "\xFF\xF3", 2, 0, 1ull << 30, fmt_::Mp3, false},
        {"wav", "Звук WAV / видео AVI / WEBP", "RIFF", 4, 0, 4ull << 30, fmt_::Riff, true},
        {"tif", "Фото RAW / картинка TIFF", "II*\0", 4, 0, 2ull << 30, fmt_::Tiff, true},
        {"tif", "Фото RAW / картинка TIFF", "MM\0*", 4, 0, 2ull << 30, fmt_::Tiff, true},
        {"orf", "Фото RAW Olympus", "IIRO", 4, 0, 1ull << 30, fmt_::Tiff, true},
        {"orf", "Фото RAW Olympus", "IIRS", 4, 0, 1ull << 30, fmt_::Tiff, true},
        {"rw2", "Фото RAW Panasonic", "IIU\0", 4, 0, 1ull << 30, fmt_::Tiff, true},
        {"pst", "Почта Outlook PST / OST", "!BDN", 4, 0, 100ull << 30, fmt_::Pst, true},
        {"mkv", "Видео MKV / WebM", "\x1A\x45\xDF\xA3", 4, 0, 64ull << 30, fmt_::Mkv, true},
        {"rtf", "Документ RTF", "{\\rtf1", 6, 0, 512ull << 20, fmt_::Rtf, true},
    };
    return f;
}

inline bool Ctx::headerAt(uint64_t pos) {
    uint8_t b[16];
    if (!s.get(pos, b, 16)) return false;
    for (auto& f : Formats())
        if (f.stopsSearch && !memcmp(b + f.sigOff, f.sig, f.sigLen)) return true;
    return false;
}

inline std::string KindOf(const std::string& ext) {
    static const std::map<std::string, std::string> m = {
        {"jpg", "Фото JPEG"}, {"png", "Картинка PNG"}, {"gif", "Картинка GIF"}, {"bmp", "Картинка BMP"}, {"pdf", "Документ PDF"},
        {"zip", "Архив ZIP"}, {"docx", "Документ Word"}, {"xlsx", "Таблица Excel"}, {"pptx", "Презентация PowerPoint"}, {"odt", "Документ OpenDocument"},
        {"ods", "Таблица OpenDocument"}, {"odp", "Презентация OpenDocument"}, {"epub", "Книга EPUB"}, {"jar", "Архив Java"}, {"apk", "Приложение Android"},
        {"7z", "Архив 7z"}, {"rar", "Архив RAR"}, {"doc", "Документ Word 97–2003"}, {"xls", "Таблица Excel 97–2003"}, {"ppt", "Презентация PowerPoint 97–2003"},
        {"msg", "Письмо Outlook"}, {"vsd", "Схема Visio"}, {"ole", "Файл OLE (Office 97–2003)"}, {"mp4", "Видео MP4"}, {"mov", "Видео QuickTime"},
        {"m4a", "Звук M4A"}, {"3gp", "Видео 3GP"}, {"heic", "Фото HEIC"}, {"avif", "Картинка AVIF"}, {"sqlite", "База SQLite"}, {"wav", "Звук WAV"},
        {"avi", "Видео AVI"}, {"webp", "Картинка WEBP"}, {"exe", "Программа EXE"}, {"dll", "Библиотека DLL"},
        {"sys", "Драйвер SYS"}, {"mp3", "Звук MP3"}, {"tif", "Картинка TIFF"}, {"cr2", "Фото RAW Canon (CR2)"}, {"nef", "Фото RAW Nikon (NEF)"},
        {"arw", "Фото RAW Sony (ARW)"}, {"sr2", "Фото RAW Sony (SR2)"}, {"dng", "Фото RAW (DNG)"}, {"pef", "Фото RAW Pentax (PEF)"}, {"orf", "Фото RAW Olympus (ORF)"},
        {"rw2", "Фото RAW Panasonic (RW2)"}, {"cr3", "Фото RAW Canon (CR3)"}, {"pst", "Почта Outlook (PST)"}, {"ost", "Почта Outlook (OST)"}, {"mkv", "Видео MKV"}, {"webm", "Видео WebM"},
        {"rtf", "Документ RTF"}};
    auto it = m.find(ext);
    return it == m.end() ? ext : it->second;
}

struct Stats {
    uint64_t unitsTotal = 0, unitsScanned = 0, bytesScanned = 0, headers = 0, rejected = 0;
    int readErrors = 0;
    std::map<std::string, uint64_t> byExt;
};

struct Result {
    bool ok = false;
    std::string error;
    Layout layout;
    Stats st;
    std::vector<Hit> hits;
};

// Проход по тому. progress(доля), cancel() — как у ntfs::ScanVolume. maxHits — защита от переполнения памяти.
inline Result Scan(Src& s, const Layout& L, const std::function<void(double)>& progress = nullptr, const std::function<bool()>& cancel = nullptr,
                   size_t maxHits = 2000000) {
    Result r;
    r.layout = L;
    r.st.unitsTotal = L.count;
    Ctx c{s, L};
    const auto& fm = Formats();
    uint8_t head[64];
    uint64_t n = 0, iter = 0;
    for (uint64_t u = 0; u < L.count;) {
        if ((iter++ & 4095) == 0) {
            if (cancel && cancel()) { r.error = "Остановлено пользователем."; r.st.readErrors = s.errors; return r; }
            if (progress) progress((double)u / (double)L.count);
        }
        if (L.used_(u)) {   // занято существующим файлом — пропускаем, полностью занятые байты карты — по 8
            if ((u & 7) == 0) while (u + 8 <= L.count && L.used[(size_t)(u >> 3)] == 0xFF) u += 8;
            if (u < L.count && L.used_(u)) ++u;
            continue;
        }
        uint64_t pos = L.start + u * L.unit;
        ++r.st.unitsScanned;
        r.st.bytesScanned += L.unit;
        if (pos + 16 > s.size() || !s.get(pos, head, (size_t)std::min<uint64_t>(64, s.size() - pos))) { ++u; continue; }
        uint64_t got = 0;
        for (auto& f : fm) {
            if (memcmp(head + f.sigOff, f.sig, f.sigLen)) continue;
            ++r.st.headers;
            Hit h;
            h.off = pos;
            h.ext = f.ext;
            uint64_t lim = std::min<uint64_t>(s.size(), pos + f.maxSize);
            uint64_t len = f.len(c, pos, lim, h);
            if (!len) { ++r.st.rejected; continue; }
            h.len = len;
            h.kind = KindOf(h.ext);
            char nm[32];
            snprintf(nm, sizeof nm, "f%07llu.", (unsigned long long)++n);
            h.name = nm + h.ext;
            ++r.st.byExt[h.ext];
            r.hits.push_back(std::move(h));
            got = len;
            break;
        }
        if (r.hits.size() >= maxHits) break;
        u += got ? std::max<uint64_t>(1, (got + L.unit - 1) / L.unit) : 1;   // внутрь найденного файла не заглядываем
    }
    r.st.readErrors = s.errors;
    if (progress) progress(1.0);
    r.ok = true;
    return r;
}

}  // namespace carve
}  // namespace wr
