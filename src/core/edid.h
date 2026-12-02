// Разбор EDID монитора (128 байт базового блока; читается из реестра Enum\DISPLAY\…\Device Parameters\EDID).
// Платформонезависимо, покрыто тестами tests/test_core.cpp.
#pragma once
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include "textutil.h"

namespace wr {

struct EdidInfo {
    bool ok = false;
    std::string mfr;          // трёхбуквенный код производителя (DEL, SAM, LGD…)
    unsigned product = 0;     // код модели
    std::string name;         // имя модели из дескриптора 0xFC
    std::string serial;       // серийный номер из дескриптора 0xFF (или числовой)
    unsigned year = 0, week = 0;
    unsigned widthCm = 0, heightCm = 0;
    unsigned hRes = 0, vRes = 0;   // предпочтительный режим
    double diagonalIn = 0;
};

inline EdidInfo parseEdid(const std::vector<uint8_t>& e) {
    EdidInfo r;
    static const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    if (e.size() < 128) return r;
    for (int i = 0; i < 8; ++i) if (e[i] != hdr[i]) return r;
    unsigned m = ((unsigned)e[8] << 8) | e[9];
    char c1 = (char)('A' - 1 + ((m >> 10) & 0x1F)), c2 = (char)('A' - 1 + ((m >> 5) & 0x1F)), c3 = (char)('A' - 1 + (m & 0x1F));
    r.mfr = std::string() + c1 + c2 + c3;
    r.product = (unsigned)e[10] | ((unsigned)e[11] << 8);
    uint32_t sn = (uint32_t)e[12] | ((uint32_t)e[13] << 8) | ((uint32_t)e[14] << 16) | ((uint32_t)e[15] << 24);
    r.week = e[16];
    r.year = e[17] ? 1990u + e[17] : 0;
    r.widthCm = e[21];
    r.heightCm = e[22];
    for (int d = 0; d < 4; ++d) {
        const uint8_t* p = e.data() + 54 + 18 * d;
        if (p[0] || p[1]) {   // описание режима
            if (!r.hRes) { r.hRes = p[2] | ((p[4] & 0xF0) << 4); r.vRes = p[5] | ((p[7] & 0xF0) << 4); }
            continue;
        }
        if (p[3] != 0xFC && p[3] != 0xFF) continue;
        std::string t;
        for (int i = 5; i < 18 && p[i] != 0x0A && p[i] != 0; ++i) t += (char)(p[i] >= 0x20 && p[i] < 0x7F ? p[i] : ' ');
        t = trim(t);
        if (p[3] == 0xFC) r.name = t; else r.serial = t;
    }
    if (r.serial.empty() && sn) r.serial = std::to_string(sn);
    if (r.widthCm && r.heightCm) r.diagonalIn = std::sqrt((double)(r.widthCm * r.widthCm + r.heightCm * r.heightCm)) / 2.54;
    r.ok = true;
    return r;
}

}  // namespace wr
