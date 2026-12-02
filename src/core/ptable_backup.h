// «Разделы диска»: резервная копия таблицы разделов и восстановление из неё.
// Без зависимостей от Windows (чтение — функция вызывающего), проверяется в tests/test_ptbackup.cpp.
//
// Что сохраняется (только служебные области, данные разделов — никогда):
//   • начало диска до первого раздела, не больше 34 секторов: MBR, заголовок и записи GPT;
//   • конец диска после последнего раздела, не больше 33 секторов: резервная копия GPT;
//   • записи GPT, если они лежат не на обычном месте;
//   • сектора EBR — цепочка логических дисков MBR.
// Файл копии: «WRPTBK01», текстовый заголовок (диск, модель, серийный номер, размер, сектор, причина, дата),
// блоки «смещение + байты» и SHA-256 всего перечисленного (64 знака) — повреждённую копию восстановить не дадут.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "part_table.h"
#include "sha256.h"

namespace wr {
namespace ptbak {

struct Block {
    uint64_t off = 0;
    std::vector<uint8_t> data;
};

struct Backup {
    std::map<std::string, std::string> info;   // disk, model, serial, size, sector, style, reason, created, layout
    std::vector<Block> blocks;
    uint64_t size() const { return std::stoull(get("size", "0")); }
    uint32_t sector() const { return (uint32_t)std::stoul(get("sector", "512")); }
    std::string get(const std::string& k, const std::string& def = "") const {
        auto it = info.find(k);
        return it == info.end() || it->second.empty() ? def : it->second;
    }
};

namespace d {
inline uint32_t U32(const uint8_t* p) { return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }
inline uint64_t U64(const uint8_t* p) { return (uint64_t)U32(p) | (uint64_t)U32(p + 4) << 32; }
inline void Put32(std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back((uint8_t)(v >> (8 * i))); }
inline void Put64(std::vector<uint8_t>& o, uint64_t v) { for (int i = 0; i < 8; ++i) o.push_back((uint8_t)(v >> (8 * i))); }
inline bool IsExt(uint8_t t) { return t == 0x05 || t == 0x0F || t == 0x85; }
// Объединить пересекающиеся и смежные диапазоны [a, b).
inline std::vector<std::pair<uint64_t, uint64_t>> Merge(std::vector<std::pair<uint64_t, uint64_t>> v) {
    std::sort(v.begin(), v.end());
    std::vector<std::pair<uint64_t, uint64_t>> o;
    for (auto& r : v) {
        if (r.second <= r.first) continue;
        if (!o.empty() && r.first <= o.back().second) o.back().second = std::max(o.back().second, r.second);
        else o.push_back(r);
    }
    return o;
}
}  // namespace d

// Какие участки диска сохранять: по текущей таблице (ptab::Read) и служебным структурам.
// rd читает по секторам (смещение и длина кратны sector). false — не прочитать даже сектор 0.
inline bool Plan(const ptab::ReadFn& rd, uint64_t total, uint32_t sector, std::vector<std::pair<uint64_t, uint64_t>>& out, std::string& err) {
    out.clear();
    if (sector < 512 || sector > 65536 || total < (uint64_t)sector * 68) { err = "Диск слишком мал или неизвестен размер сектора."; return false; }
    std::vector<uint8_t> s0(sector);
    if (!rd(0, s0.data(), sector)) { err = "Не удалось прочитать начало диска (сектор 0)."; return false; }
    ptab::Table t = ptab::Read(rd, total);
    uint64_t firstPart = total, lastEnd = 0;
    for (auto& p : t.parts) { firstPart = std::min(firstPart, p.offset); lastEnd = std::max(lastEnd, p.offset + p.size); }
    std::vector<std::pair<uint64_t, uint64_t>> r;
    // начало: до первого раздела, не больше 34 секторов, но сектор 0 — всегда
    r.push_back({0, std::max<uint64_t>(sector, std::min<uint64_t>((uint64_t)sector * 34, firstPart / sector * sector))});
    // конец: после последнего раздела, не больше 33 секторов
    uint64_t endStart = std::max<uint64_t>(total - (uint64_t)sector * 33, (lastEnd + sector - 1) / sector * sector);
    if (endStart < total) r.push_back({endStart, total / sector * sector});
    // GPT: записи (основные и резервные), если лежат не на обычных местах
    std::vector<uint8_t> h(sector);
    if (rd(sector, h.data(), sector) && !memcmp(h.data(), "EFI PART", 8)) {
        uint64_t alt = d::U64(&h[32]), ent = d::U64(&h[72]);
        uint32_t n = d::U32(&h[80]), esz = d::U32(&h[84]);
        uint64_t entBytes = (uint64_t)n * esz;
        if (esz >= 128 && esz <= 4096 && n && n <= 1024) {
            entBytes = (entBytes + sector - 1) / sector * sector;
            if (ent * sector + entBytes <= total) r.push_back({ent * sector, ent * sector + entBytes});
            if (alt && (alt + 1) * sector <= total) {
                r.push_back({alt * sector, (alt + 1) * sector});
                std::vector<uint8_t> bh(sector);
                if (rd(alt * sector, bh.data(), sector) && !memcmp(bh.data(), "EFI PART", 8)) {
                    uint64_t bent = d::U64(&bh[72]);
                    if (bent * sector + entBytes <= total) r.push_back({bent * sector, bent * sector + entBytes});
                }
            }
        }
    } else if (s0.size() >= 512 && s0[510] == 0x55 && s0[511] == 0xAA) {
        // MBR: сектора EBR (единица LBA — сектор диска)
        uint64_t extBase = 0;
        for (int i = 0; i < 4; ++i) {
            const uint8_t* p = &s0[446 + 16 * i];
            if (d::IsExt(p[4]) && d::U32(p + 8)) { extBase = d::U32(p + 8); break; }
        }
        uint64_t ebr = extBase;
        for (int guard = 0; guard < 128 && ebr && (ebr + 1) * sector <= total; ++guard) {
            std::vector<uint8_t> b(sector);
            if (!rd(ebr * sector, b.data(), sector) || b[510] != 0x55 || b[511] != 0xAA) break;
            r.push_back({ebr * sector, (ebr + 1) * sector});
            const uint8_t* q = &b[446 + 16];
            uint64_t nx = d::IsExt(q[4]) && d::U32(q + 8) ? extBase + d::U32(q + 8) : 0;
            if (nx <= ebr) break;
            ebr = nx;
        }
    }
    out = d::Merge(r);
    return true;
}

// Прочитать спланированные участки в копию.
inline bool Take(const ptab::ReadFn& rd, uint64_t total, uint32_t sector, Backup& b, std::string& err) {
    std::vector<std::pair<uint64_t, uint64_t>> plan;
    if (!Plan(rd, total, sector, plan, err)) return false;
    b.blocks.clear();
    for (auto& r : plan) {
        Block x;
        x.off = r.first;
        x.data.resize((size_t)(r.second - r.first));
        if (!rd(x.off, x.data.data(), x.data.size())) { err = "Не удалось прочитать служебную область диска."; return false; }
        b.blocks.push_back(std::move(x));
    }
    b.info["size"] = std::to_string(total);
    b.info["sector"] = std::to_string(sector);
    return true;
}

// Чтение «диска» из копии: вне сохранённых участков — нули (для разбора сохранённой таблицы).
inline ptab::ReadFn Reader(const Backup& b) {
    return [&b](uint64_t off, uint8_t* buf, size_t len) {
        memset(buf, 0, len);
        for (auto& x : b.blocks) {
            uint64_t a = std::max(off, x.off), e = std::min(off + len, x.off + x.data.size());
            if (a < e) memcpy(buf + (a - off), x.data.data() + (a - x.off), (size_t)(e - a));
        }
        return off + len <= b.size();
    };
}

// Разделы по сохранённой копии.
inline ptab::Table Layout(const Backup& b) { return ptab::Read(Reader(b), b.size()); }

// ---- файл копии ----
inline std::vector<uint8_t> Serialize(const Backup& b) {
    std::vector<uint8_t> o;
    const char magic[] = "WRPTBK01";
    o.insert(o.end(), magic, magic + 8);
    std::string head;
    for (auto& kv : b.info) {
        std::string v = kv.second;
        for (char& ch : v) if (ch == '\n' || ch == '\r') ch = ' ';
        head += kv.first + "=" + v + "\n";
    }
    d::Put32(o, (uint32_t)head.size());
    o.insert(o.end(), head.begin(), head.end());
    d::Put32(o, (uint32_t)b.blocks.size());
    for (auto& x : b.blocks) {
        d::Put64(o, x.off);
        d::Put32(o, (uint32_t)x.data.size());
        o.insert(o.end(), x.data.begin(), x.data.end());
    }
    std::string dig = Sha256::of(o.data(), o.size());   // 64 шестнадцатеричных символа
    o.insert(o.end(), dig.begin(), dig.end());
    return o;
}

inline bool Parse(const std::vector<uint8_t>& f, Backup& b, std::string& err) {
    b = Backup();
    err = "Это не файл копии таблицы разделов WinRepair или он повреждён.";
    if (f.size() < 8 + 4 + 4 + 64 || memcmp(f.data(), "WRPTBK01", 8)) return false;
    size_t body = f.size() - 64;
    std::string dig = Sha256::of(f.data(), body);
    if (memcmp(dig.data(), f.data() + body, 64)) { err = "Файл копии повреждён: контрольная сумма SHA-256 не совпадает."; return false; }
    size_t p = 8;
    uint32_t hl = d::U32(&f[p]);
    p += 4;
    if (hl > body - p) return false;
    std::string head((const char*)&f[p], hl);
    p += hl;
    size_t a = 0;
    while (a < head.size()) {
        size_t e = head.find('\n', a);
        if (e == std::string::npos) e = head.size();
        std::string line = head.substr(a, e - a);
        size_t q = line.find('=');
        if (q != std::string::npos) b.info[line.substr(0, q)] = line.substr(q + 1);
        a = e + 1;
    }
    if (p + 4 > body) return false;
    uint32_t n = d::U32(&f[p]);
    p += 4;
    if (n > 4096) return false;
    for (uint32_t i = 0; i < n; ++i) {
        if (p + 12 > body) return false;
        Block x;
        x.off = d::U64(&f[p]);
        uint32_t len = d::U32(&f[p + 8]);
        p += 12;
        if (len > body - p || len > (64u << 20)) return false;
        x.data.assign(f.begin() + (long)p, f.begin() + (long)(p + len));
        p += len;
        b.blocks.push_back(std::move(x));
    }
    if (p != body) return false;
    uint64_t total = 0;
    uint32_t ss = 0;
    try { total = b.size(); ss = b.sector(); } catch (...) { return false; }
    if (!total || ss < 512 || b.blocks.empty()) return false;
    for (auto& x : b.blocks)
        if (x.off % ss || x.data.size() % ss || x.data.empty() || x.off + x.data.size() > total) { err = "Файл копии повреждён: участки не по границам секторов или за концом диска."; return false; }
    err.clear();
    return true;
}

// ---- проверка перед восстановлением ----
struct Check {
    bool ok = false;               // можно восстанавливать (возможно, с предупреждениями)
    std::vector<std::string> stop; // почему нельзя
    std::vector<std::string> warn; // на что обратить внимание
};
inline Check CheckTarget(const Backup& b, uint64_t total, uint32_t sector, const std::string& model, const std::string& serial) {
    Check c;
    if (b.size() != total) c.stop.push_back("Размер диска не совпадает с копией: копия — " + std::to_string(b.size()) + " байт, диск — " + std::to_string(total) + " байт. Это другой диск.");
    if (b.sector() != sector) c.stop.push_back("Размер сектора не совпадает: копия — " + std::to_string(b.sector()) + " байт, диск — " + std::to_string(sector) + " байт.");
    std::string bs = b.get("serial"), bm = b.get("model");
    if (!bs.empty() && !serial.empty() && bs != serial) c.stop.push_back("Серийный номер диска не совпадает с копией (копия: " + bs + ", диск: " + serial + "). Это другой диск.");
    else if (bs.empty() || serial.empty()) c.warn.push_back("Серийный номер сравнить нельзя — проверьте модель и размер диска.");
    if (!bm.empty() && !model.empty() && bm != model) c.warn.push_back("Модель диска в копии другая: " + bm + " (сейчас: " + model + ").");
    if (Layout(b).style.empty()) c.warn.push_back("В копии нет таблицы разделов (диск был пустым): восстановление сделает диск снова пустым.");
    c.ok = c.stop.empty();
    return c;
}

// Описание разделов копии для показа.
inline std::vector<std::string> Describe(const ptab::Table& t, const std::function<std::string(uint64_t)>& bytes) {
    std::vector<std::string> v;
    if (t.style.empty()) { v.push_back("таблицы разделов нет"); return v; }
    for (auto& p : t.parts) {
        std::string s = "Раздел " + std::to_string(p.index) + ": " + p.type + ", " + bytes(p.size) + ", начало " + bytes(p.offset);
        if (!p.name.empty()) s += ", «" + p.name + "»";
        v.push_back(s);
    }
    if (t.parts.empty()) v.push_back("разделов нет");
    return v;
}

}  // namespace ptbak
}  // namespace wr
