// Разбор групп (алиасов) SAM офлайн-Windows — только чтение (покрыто тестами tests/test_core.cpp).
// SAM\Domains\Builtin\Aliases\00000220\C — группа «Администраторы»: заголовок 0x34 байта, далее данные;
// по смещению 0x28 — смещение списка участников (от начала данных), 0x2C — его длина, 0x30 — число участников.
// Участники — двоичные SID подряд. SID компьютера — в конце значения SAM\Domains\Account\V (S-1-5-21-a-b-c).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace wr {

inline uint32_t SamRd32(const std::vector<uint8_t>& b, size_t o) {
    if (o + 4 > b.size()) return 0;
    return (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8) | ((uint32_t)b[o + 2] << 16) | ((uint32_t)b[o + 3] << 24);
}

// Двоичный SID → "S-1-5-21-…"; used — длина SID в байтах (0 — не разобран).
inline std::string SidBinToString(const std::vector<uint8_t>& b, size_t o, size_t& used) {
    used = 0;
    if (o + 8 > b.size() || b[o] != 1) return "";
    unsigned n = b[o + 1];
    if (n > 15 || o + 8 + 4 * (size_t)n > b.size()) return "";
    unsigned long long auth = 0;
    for (int i = 0; i < 6; ++i) auth = (auth << 8) | b[o + 2 + i];
    std::string s = "S-1-" + std::to_string(auth);
    for (unsigned i = 0; i < n; ++i) s += "-" + std::to_string(SamRd32(b, o + 8 + 4 * (size_t)i));
    used = 8 + 4 * (size_t)n;
    return s;
}

// Участники группы из значения C (строки SID).
inline std::vector<std::string> SamAliasMembers(const std::vector<uint8_t>& c) {
    std::vector<std::string> out;
    if (c.size() < 0x34) return out;
    uint32_t ofs = SamRd32(c, 0x28), len = SamRd32(c, 0x2C), cnt = SamRd32(c, 0x30);
    size_t p = 0x34 + (size_t)ofs, end = p + len;
    if (cnt > 4096 || end > c.size() || p > end) return out;
    for (uint32_t i = 0; i < cnt && p < end; ++i) {
        size_t used = 0;
        std::string s = SidBinToString(c, p, used);
        if (!used) break;
        out.push_back(s);
        p += used;
    }
    return out;
}

// SID компьютера (домен локальных учётных записей) из значения V раздела SAM\Domains\Account.
inline std::string SamDomainSid(const std::vector<uint8_t>& v) {
    static const uint8_t pre[] = {1, 4, 0, 0, 0, 0, 0, 5, 21, 0, 0, 0};
    if (v.size() < sizeof pre + 12) return "";
    for (size_t i = v.size() - sizeof pre - 12 + 1; i-- > 0;) {
        bool m = true;
        for (size_t k = 0; k < sizeof pre && m; ++k) m = v[i + k] == pre[k];
        if (!m) continue;
        size_t used = 0;
        std::string s = SidBinToString(v, i, used);
        if (used) return s;
    }
    return "";
}

// RID локальной учётной записи из SID участника, если SID относится к этому компьютеру; иначе 0.
inline unsigned SamLocalRid(const std::string& memberSid, const std::string& domainSid) {
    if (domainSid.empty() || memberSid.size() <= domainSid.size() + 1) return 0;
    if (memberSid.compare(0, domainSid.size(), domainSid) != 0 || memberSid[domainSid.size()] != '-') return 0;
    return (unsigned)std::stoul(memberSid.substr(domainSid.size() + 1));
}

}  // namespace wr
