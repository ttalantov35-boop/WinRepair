// Спасение данных: разделы в образе диска — таблица MBR (с расширенными разделами) или GPT.
// Без зависимостей от Windows (чтение — функция вызывающего), проверяется в tests/test_image.cpp.
// Нужен, чтобы в образе целого диска искать удалённые файлы на нужном разделе.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace wr {
namespace ptab {

struct Part {
    int index = 0;            // номер раздела (1…), как в «Управлении дисками»
    uint64_t offset = 0;      // смещение от начала образа, байт
    uint64_t size = 0;        // размер, байт
    std::string type;         // «Основной», «EFI», «MSR», «Восстановление», «Расширенный (логический)» …
    std::string name;         // GPT: имя раздела (UTF-8)
};
struct Table {
    std::string style;        // "GPT", "MBR" или "" (таблицы нет)
    uint32_t sector = 512;
    std::vector<Part> parts;
};

using ReadFn = std::function<bool(uint64_t off, uint8_t* buf, size_t len)>;

namespace detail {
inline uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
inline uint32_t U32(const uint8_t* p) { return (uint32_t)U16(p) | (uint32_t)U16(p + 2) << 16; }
inline uint64_t U64(const uint8_t* p) { return (uint64_t)U32(p) | (uint64_t)U32(p + 4) << 32; }
inline std::string MbrType(uint8_t t) {
    switch (t) {
        case 0x07: return "NTFS / exFAT";
        case 0x0B: case 0x0C: return "FAT32";
        case 0x01: case 0x04: case 0x06: case 0x0E: return "FAT";
        case 0x27: return "Восстановление";
        case 0xEF: return "EFI";
        case 0x83: return "Linux";
        case 0x82: return "Linux swap";
        default: { char b[16]; snprintf(b, sizeof b, "тип 0x%02X", t); return b; }
    }
}
inline bool IsExtended(uint8_t t) { return t == 0x05 || t == 0x0F || t == 0x85; }
// GUID в порядке байт на диске → текст «XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX».
inline std::string Guid(const uint8_t* g) {
    char b[40];
    snprintf(b, sizeof b, "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", U32(g), U16(g + 4), U16(g + 6), g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    return b;
}
inline std::string GptType(const std::string& g) {
    if (g == "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7") return "Основной";
    if (g == "C12A7328-F81F-11D2-BA4B-00A0C93EC93B") return "EFI";
    if (g == "E3C9E316-0B5C-4DB8-817D-F92DF00215AE") return "MSR";
    if (g == "DE94BBA4-06D1-4D40-A16A-BFD50179D6AC") return "Восстановление";
    if (g == "5808C8AA-7E8F-42E0-85D2-E1E90434CFB3" || g == "AF9B60A0-1431-4F62-BC68-3311714A69AD") return "Динамический диск";
    if (g == "0FC63DAF-8483-4772-8E79-3D69D8477DE4") return "Linux";
    return "GUID " + g;
}
inline std::string Utf16Name(const uint8_t* p, size_t chars) {
    std::string o;
    for (size_t i = 0; i < chars; ++i) {
        uint32_t c = U16(p + 2 * i);
        if (!c) break;
        if (c >= 0xD800 && c <= 0xDFFF) { o += '?'; continue; }
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 0x3F)); }
        else { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    }
    return o;
}
}  // namespace detail

// Прочитать таблицу разделов образа размером total байт.
inline Table Read(const ReadFn& rd, uint64_t total) {
    using namespace detail;
    Table t;
    std::vector<uint8_t> s0(512);
    if (!rd(0, s0.data(), 512)) return t;
    // GPT (даже если защитный MBR повреждён): заголовок «EFI PART» в секторе 1 (сектор 512 или 4096 байт)
    for (uint32_t ss : {512u, 4096u}) {
        std::vector<uint8_t> h(512);
        if (!rd(ss, h.data(), 512) || memcmp(h.data(), "EFI PART", 8)) continue;
        uint64_t entLba = U64(&h[72]);
        uint32_t n = U32(&h[80]), esz = U32(&h[84]);
        if (esz < 128 || esz > 4096 || n == 0 || n > 1024) continue;
        std::vector<uint8_t> e((size_t)n * esz);
        if (!rd(entLba * ss, e.data(), e.size())) continue;
        t.style = "GPT";
        t.sector = ss;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* p = &e[(size_t)i * esz];
            static const uint8_t zero[16] = {0};
            if (!memcmp(p, zero, 16)) continue;
            uint64_t first = U64(p + 32), last = U64(p + 40);
            if (last < first) continue;
            Part x;
            x.index = (int)t.parts.size() + 1;
            x.offset = first * ss;
            x.size = (last - first + 1) * ss;
            if (x.offset >= total) continue;
            if (x.size > total - x.offset) x.size = total - x.offset;   // образ обрезан
            x.type = GptType(Guid(p));
            x.name = Utf16Name(p + 56, 36);
            t.parts.push_back(x);
        }
        return t;
    }
    if (s0[510] != 0x55 || s0[511] != 0xAA) return t;
    // MBR: 4 основных записи; расширенный раздел — цепочка EBR (логические диски)
    std::vector<Part> parts;
    uint64_t extBase = 0;
    for (int i = 0; i < 4; ++i) {
        const uint8_t* p = &s0[446 + 16 * i];
        uint8_t type = p[4];
        uint32_t lba = U32(p + 8), cnt = U32(p + 12);
        if (p[0] & 0x7F) return t;   // флаг активности не 0x00/0x80 — это не таблица разделов
        if (!type || !cnt) continue;
        if (type == 0xEE) return t;   // защитный MBR без читаемой GPT
        if (IsExtended(type)) { if (!extBase) extBase = lba; continue; }
        Part x;
        x.offset = (uint64_t)lba * 512;
        x.size = (uint64_t)cnt * 512;
        x.type = MbrType(type);
        parts.push_back(x);
    }
    if (extBase) {
        uint64_t ebr = extBase;
        for (int guard = 0; guard < 128 && ebr; ++guard) {
            std::vector<uint8_t> b(512);
            if (!rd(ebr * 512, b.data(), 512) || b[510] != 0x55 || b[511] != 0xAA) break;
            const uint8_t* p = &b[446];
            if (p[4] && U32(p + 12)) {
                Part x;
                x.offset = (ebr + U32(p + 8)) * 512;
                x.size = (uint64_t)U32(p + 12) * 512;
                x.type = MbrType(p[4]) + " (логический)";
                parts.push_back(x);
            }
            const uint8_t* q = &b[446 + 16];
            uint64_t nx = IsExtended(q[4]) && U32(q + 8) ? extBase + U32(q + 8) : 0;
            if (nx <= ebr) break;   // защита от петли
            ebr = nx;
        }
    }
    t.style = "MBR";
    for (auto& x : parts) {
        if (x.offset >= total) continue;
        if (x.size > total - x.offset) x.size = total - x.offset;
        x.index = (int)t.parts.size() + 1;
        t.parts.push_back(x);
    }
    return t;
}

}  // namespace ptab
}  // namespace wr
