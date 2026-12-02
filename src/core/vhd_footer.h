// Спасение данных: подключение образа .img как диска. Фиксированный VHD — это сырой образ + 512 байт хвоста
// (footer) в конце файла; Windows подключает такой файл как диск (AttachVirtualDisk), данные не копируются.
// Здесь — сборка и разбор хвоста по спецификации Microsoft «Virtual Hard Disk Image Format Specification».
// Без зависимостей от Windows, проверяется в tests/test_image.cpp.
#pragma once
#include <cstdint>
#include <cstring>

namespace wr {
namespace vhd {

const uint64_t kMaxSize = 2040ull << 30;   // предел VHD в Windows — 2040 ГБ
const char kCreator[4] = {'w', 'r', 'p', 'r'};   // «WinRepair»: свой хвост — его можно снять при отключении

inline void Be32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
inline void Be64(uint8_t* p, uint64_t v) { Be32(p, (uint32_t)(v >> 32)); Be32(p + 4, (uint32_t)v); }
inline uint32_t Rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
inline uint64_t Rd64(const uint8_t* p) { return (uint64_t)Rd32(p) << 32 | Rd32(p + 4); }

// Геометрия CHS по алгоритму из спецификации VHD.
inline void Geometry(uint64_t size, uint16_t& cyl, uint8_t& heads, uint8_t& spt) {
    uint64_t total = size / 512;
    if (total > 65535ull * 16 * 255) total = 65535ull * 16 * 255;
    uint64_t cth, h;
    uint64_t s;
    if (total >= 65535ull * 16 * 63) {
        s = 255;
        h = 16;
        cth = total / s;
    } else {
        s = 17;
        cth = total / s;
        h = (cth + 1023) / 1024;
        if (h < 4) h = 4;
        if (cth >= h * 1024 || h > 16) {
            s = 31;
            h = 16;
            cth = total / s;
        }
        if (cth >= h * 1024) {
            s = 63;
            h = 16;
            cth = total / s;
        }
    }
    cyl = (uint16_t)(cth / h);
    heads = (uint8_t)h;
    spt = (uint8_t)s;
}

inline uint32_t Checksum(const uint8_t* f) {
    uint32_t sum = 0;
    for (int i = 0; i < 512; ++i)
        if (i < 64 || i >= 68) sum += f[i];
    return ~sum;
}

// Хвост фиксированного VHD для образа size байт (size кратен 512). id — 16 байт уникального номера, t — секунды с 2000-01-01 UTC.
inline void MakeFooter(uint8_t* f, uint64_t size, const uint8_t id[16], uint32_t t) {
    memset(f, 0, 512);
    memcpy(f, "conectix", 8);
    Be32(f + 8, 2);              // features: reserved
    Be32(f + 12, 0x00010000);    // версия формата 1.0
    Be64(f + 16, ~0ull);         // data offset: у фиксированного диска нет
    Be32(f + 24, t);
    memcpy(f + 28, kCreator, 4);
    Be32(f + 32, 0x00010000);
    memcpy(f + 36, "Wi2k", 4);
    Be64(f + 40, size);          // исходный размер
    Be64(f + 48, size);          // текущий размер
    uint16_t c;
    uint8_t h, s;
    Geometry(size, c, h, s);
    f[56] = (uint8_t)(c >> 8);
    f[57] = (uint8_t)c;
    f[58] = h;
    f[59] = s;
    Be32(f + 60, 2);             // тип: фиксированный
    memcpy(f + 68, id, 16);
    Be32(f + 64, Checksum(f));
}

struct Info {
    bool ok = false, fixed = false, ours = false;
    uint64_t size = 0;
};
// Разбор последних 512 байт файла длиной fileLen: настоящий ли это хвост фиксированного VHD.
inline Info Parse(const uint8_t* f, uint64_t fileLen) {
    Info i;
    if (memcmp(f, "conectix", 8) || Rd32(f + 64) != Checksum(f)) return i;
    i.ok = true;
    i.fixed = Rd32(f + 60) == 2;
    i.ours = !memcmp(f + 28, kCreator, 4);
    i.size = Rd64(f + 48);
    if (i.fixed && i.size + 512 != fileLen) i.ok = false;   // хвост от другого размера
    return i;
}

}  // namespace vhd
}  // namespace wr
