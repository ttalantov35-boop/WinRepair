// Спасение данных, модуль B: посекторный образ тома или диска с пропуском ошибок, картой и продолжением.
// Без зависимостей от Windows (чтение и запись — функции вызывающего), проверяется в tests/test_image.cpp.
//
// Как у GNU ddrescue — больной диск читается так, чтобы сначала спасти всё, что читается легко:
//   проход 1 — крупными блоками подряд; после ошибки зона впереди пропускается (шаг растёт вдвое),
//              чтобы не застревать в плохой области; пропущенное остаётся «не читалось»;
//   проход 2 — пропущенное в проходе 1, крупными блоками, без пропусков, С КОНЦА К НАЧАЛУ: к плохой зоне
//              подходим с другой стороны, и её дальний край находится чтением хороших мест, а не плохих;
//   проход 3 — края плохих мест: в каждом блоке с ошибкой сектора читаются от начала вперёд и от конца назад
//              до первой ошибки (по одному разу) — сначала спасается всё, что читается рядом с ошибками;
//   проход 4 — середины плохих мест дочитываются по секторам (с повторами): что прочиталось — в образ,
//              остальное — «плохой сектор».
// Нечитаемое в образе — нули. Карта (файл .map) — в формате mapfile GNU ddrescue: её понимают
// ddrescue / ddrescueview, а работа продолжается с того же места после «Стоп», сбоя или отключения диска.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "rescue_copy.h"

namespace wr {
namespace dimg {

// Состояния областей (символы ddrescue).
const char kUntried = '?';      // ещё не читалась
const char kNonScraped = '/';   // ошибка при чтении крупным блоком — дочитать по секторам
const char kBad = '-';          // плохой сектор (не прочитан и по секторам)
const char kDone = '+';         // прочитано и записано в образ
const char kTrimming = '*';     // состояние работы (не области): проход 3 — края плохих мест (как у ddrescue)

inline bool ValidSt(char c) { return c == kUntried || c == '*' || c == kNonScraped || c == kBad || c == kDone; }

// Карта: непрерывное покрытие [0, size) областями с состоянием.
class Map {
public:
    void init(uint64_t size) {
        a_.clear();
        for (auto& t : tot_) t = 0;
        size_ = size;
        if (size) put(0, size, kUntried);
        pos = 0;
        status = kUntried;
        pass = 1;
    }
    uint64_t size() const { return size_; }
    uint64_t total(char st) const { return tot_[Idx(st)]; }
    size_t areas() const { return a_.size(); }
    char at(uint64_t p) const {
        auto it = a_.upper_bound(p);
        if (it == a_.begin()) return kUntried;
        --it;
        return p < it->first + it->second.len ? it->second.st : kUntried;
    }
    // Поставить состояние на [p, p+len) (обрезается по размеру), соседние одинаковые области склеиваются.
    void set(uint64_t p, uint64_t len, char st) {
        if (p >= size_ || !len) return;
        if (len > size_ - p) len = size_ - p;
        uint64_t e = p + len;
        split(p);
        split(e);
        for (auto it = a_.lower_bound(p); it != a_.end() && it->first < e;) {
            tot_[Idx(it->second.st)] -= it->second.len;
            it = a_.erase(it);
        }
        put(p, len, st);
        auto it = a_.find(p);
        if (it != a_.begin()) {   // склеить с левым
            auto l = std::prev(it);
            if (l->second.st == st && l->first + l->second.len == p) { l->second.len += it->second.len; a_.erase(it); it = l; }
        }
        auto r = std::next(it);   // склеить с правым
        if (r != a_.end() && r->second.st == st && it->first + it->second.len == r->first) { it->second.len += r->second.len; a_.erase(r); }
    }
    // Первая область с состоянием st, пересекающая [from, size): начало (не раньше from) и длина. false — нет.
    bool find(char st, uint64_t from, uint64_t& start, uint64_t& len) const {
        auto it = a_.upper_bound(from);
        if (it != a_.begin()) --it;
        for (; it != a_.end(); ++it) {
            if (it->second.st != st) continue;
            uint64_t s = it->first, e = s + it->second.len;
            if (e <= from) continue;
            start = s < from ? from : s;
            len = e - start;
            return true;
        }
        return false;
    }
    struct Area { uint64_t pos, len; char st; };
    std::vector<Area> list() const {
        std::vector<Area> v;
        for (auto& kv : a_) v.push_back({kv.first, kv.second.len, kv.second.st});
        return v;
    }

    // Текст файла карты (формат mapfile GNU ddrescue). comment — строки «# …» в начале (источник, программа).
    std::string text(const std::string& comment) const {
        std::string s = comment;
        if (!s.empty() && s.back() != '\n') s += '\n';
        char b[96];
        s += "# current_pos  current_status  current_pass\n";
        snprintf(b, sizeof b, "0x%08llX     %c               %d\n", (unsigned long long)pos, status, pass);
        s += b;
        s += "#      pos        size  status\n";
        for (auto& kv : a_) {
            snprintf(b, sizeof b, "0x%08llX  0x%08llX  %c\n", (unsigned long long)kv.first, (unsigned long long)kv.second.len, kv.second.st);
            s += b;
        }
        return s;
    }
    // Последняя область с состоянием st, начинающаяся раньше before: начало и длина (конец не дальше before). false — нет.
    bool findBack(char st, uint64_t before, uint64_t& start, uint64_t& len) const {
        auto it = a_.lower_bound(before);   // первая область, начинающаяся не раньше before
        while (it != a_.begin()) {
            --it;
            if (it->second.st != st) continue;
            uint64_t s = it->first, e = std::min(s + it->second.len, before);
            start = s;
            len = e - s;
            return true;
        }
        return false;
    }
    // Разбор файла карты. Комментарии («#…») возвращаются в comments. Покрытие должно быть непрерывным с 0.
    bool parse(const std::string& txt, std::string& err, std::vector<std::string>* comments = nullptr) {
        init(0);
        bool head = false;
        uint64_t next = 0;
        size_t p = 0;
        while (p < txt.size()) {
            size_t e = txt.find('\n', p);
            if (e == std::string::npos) e = txt.size();
            std::string line = txt.substr(p, e - p);
            p = e + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            size_t q = 0;
            while (q < line.size() && (line[q] == ' ' || line[q] == '\t')) ++q;
            if (q == line.size()) continue;
            if (line[q] == '#') { if (comments) comments->push_back(line); continue; }
            unsigned long long a = 0, b = 0;
            char st = 0;
            int pss = 1;
            if (!head) {
                int n = sscanf(line.c_str() + q, "%llx %c %d", &a, &st, &pss);
                if (n < 2) { err = "Неверная строка состояния в файле карты."; return false; }
                pos = a;
                status = st;
                pass = n >= 3 ? pss : 1;
                head = true;
                continue;
            }
            if (sscanf(line.c_str() + q, "%llx %llx %c", &a, &b, &st) != 3 || !ValidSt(st) || !b) { err = "Неверная строка области в файле карты: " + line; return false; }
            if (a != next) { err = "Области в файле карты идут не подряд."; return false; }
            if (st == '*') st = kNonScraped;   // «не обрезано» ddrescue — у нас то же, что «дочитать по секторам»
            size_ = a + b;
            put(a, b, kUntried);
            next = a + b;
            set(a, b, st);
        }
        if (!head || !size_) { err = "Файл карты пуст."; return false; }
        if (pos > size_) pos = 0;
        return true;
    }

    uint64_t pos = 0;     // где остановились (продолжение текущего прохода)
    char status = kUntried;   // '?' — проход 1–2, '/' — дочитывание, '+' — готово
    int pass = 1;         // проход 1–2 при status '?'; дальше — по status: '*' — проход 3, '/' — проход 4

private:
    struct Node { uint64_t len; char st; };
    static int Idx(char st) { return st == kDone ? 0 : st == kBad ? 1 : st == kNonScraped ? 2 : 3; }
    void put(uint64_t p, uint64_t len, char st) { a_[p] = Node{len, st}; tot_[Idx(st)] += len; }
    void split(uint64_t p) {
        auto it = a_.upper_bound(p);
        if (it == a_.begin()) return;
        --it;
        uint64_t s = it->first, e = s + it->second.len;
        if (p <= s || p >= e) return;
        it->second.len = p - s;
        a_[p] = Node{e - p, it->second.st};
    }
    std::map<uint64_t, Node> a_;
    uint64_t size_ = 0;
    uint64_t tot_[4] = {0, 0, 0, 0};
};

struct Params {
    size_t block = 1u << 20;        // крупный блок (проходы 1–2)
    uint32_t sector = 4096;         // единица дочитывания (проход 3)
    int retries = 1;                // повторы сектора в проходе 3 после первой неудачи
    bool scrape = true;             // делать проход 4 (середины плохих мест)
    bool reverse = true;            // проход 2 — с конца к началу
    bool trim = true;               // проход 3 — края плохих мест
    uint64_t maxSkip = 1ull << 30;  // наибольший пропуск после ошибки в проходе 1
    // Ошибка означает «диск пропал» (отключён, не готов)? Тогда работа останавливается без пометок в карте —
    // иначе весь остаток диска стал бы «плохим». Продолжить можно позже по карте.
    std::function<bool(uint32_t err)> fatal;
    // Область чтения («только занятое место»): упорядоченные непересекающиеся [начало, конец). Пусто — весь источник.
    // Вне области ничего не читается и не пишется; в карте там остаётся «не читалась».
    std::vector<std::pair<uint64_t, uint64_t>> domain;
};

// Сколько байт в области (пустая область — весь размер).
inline uint64_t DomainBytes(const Params& p, uint64_t size) {
    if (p.domain.empty()) return size;
    uint64_t n = 0;
    for (auto& d : p.domain) n += std::min(d.second, size) > d.first ? std::min(d.second, size) - d.first : 0;
    return n;
}
// Первая область st в карте, начиная с from, обрезанная по области чтения. false — нет.
inline bool FindIn(const Map& m, const Params& p, char st, uint64_t from, uint64_t& start, uint64_t& len) {
    if (p.domain.empty()) return m.find(st, from, start, len);
    for (;;) {
        uint64_t s, l;
        if (!m.find(st, from, s, l)) return false;
        uint64_t e = s + l;
        // первая непустая область чтения, кончающаяся после s (области упорядочены и не пересекаются)
        auto it = std::partition_point(p.domain.begin(), p.domain.end(), [&](const std::pair<uint64_t, uint64_t>& d) { return d.second <= s; });
        while (it != p.domain.end() && it->first >= it->second) ++it;
        if (it == p.domain.end()) return false;
        if (it->first >= e) { from = it->first; continue; }   // до этой области нужного состояния нет — искать с её начала
        start = std::max(s, it->first);
        len = std::min(e, it->second) - start;
        return true;
    }
}

// То же с конца: последняя область st, начинающаяся раньше before, обрезанная по области чтения. false — нет.
inline bool FindInBack(const Map& m, const Params& p, char st, uint64_t before, uint64_t& start, uint64_t& len) {
    if (p.domain.empty()) return m.findBack(st, before, start, len);
    for (;;) {
        uint64_t s, l;
        if (!m.findBack(st, before, s, l)) return false;
        uint64_t e = s + l;
        // последняя непустая область чтения, начинающаяся раньше e
        auto it = std::partition_point(p.domain.begin(), p.domain.end(), [&](const std::pair<uint64_t, uint64_t>& d) { return d.first < e; });
        while (it != p.domain.begin() && std::prev(it)->first >= std::prev(it)->second) --it;
        if (it == p.domain.begin()) return false;
        --it;
        if (it->second <= s) { before = it->second; continue; }   // после этой области нужного состояния нет — искать до её конца
        start = std::max(s, it->first);
        len = std::min(e, it->second) - start;
        return true;
    }
}

struct Result {
    bool cancelled = false, writeFailed = false, deviceLost = false;
    uint32_t lostErr = 0;
    uint32_t writeErr = 0;
    int readErrors = 0, timeouts = 0;
};

// Записать len байт по смещению off образа. false — ошибка записи (err — код).
using WriteAtFn = std::function<bool(uint64_t off, const uint8_t* buf, size_t len, uint32_t& err)>;
// Ход: вызывается после каждого блока (вызывающий сам решает, как часто показывать и сохранять карту).
using StepFn = std::function<void(const Map&)>;

// Снять образ по карте m (новая — m.init(size); продолжение — m.parse(…)). buf — не меньше p.block байт.
inline Result Run(const rescue::ReadFn& rd, const WriteAtFn& wr, Map& m, const Params& p, uint8_t* buf, const StepFn& step = nullptr) {
    Result r;
    const uint64_t size = m.size();
    const size_t blk = p.block < p.sector ? p.sector : p.block / p.sector * p.sector;
    std::vector<uint8_t> zeros(blk, 0);
    auto writeAt = [&](uint64_t off, const uint8_t* b, size_t len) {
        uint32_t e = 0;
        if (!wr(off, b, len, e)) { r.writeFailed = true; r.writeErr = e; return false; }
        return true;
    };
    auto zeroFill = [&](uint64_t off, uint64_t len) {
        while (len) {
            size_t n = (size_t)std::min<uint64_t>(len, blk);
            if (!writeAt(off, zeros.data(), n)) return false;
            off += n;
            len -= n;
        }
        return true;
    };
    // Чтение одного куска. 1 — прочитан целиком, 0 — ошибка (прочитанное начало записано), -1 — стоп/ошибка записи.
    auto chunk = [&](uint64_t off, size_t len, char failSt) -> int {
        size_t got = 0;
        uint32_t e = 0;
        int s = rd(off, buf, len, got, e);
        if (s == rescue::kReadCancelled) { r.cancelled = true; return -1; }
        if (s == rescue::kReadError && p.fatal && p.fatal(e)) { r.deviceLost = true; r.lostErr = e; return -1; }
        if (s == rescue::kReadOk && got >= len) {
            if (!writeAt(off, buf, len)) return -1;
            m.set(off, len, kDone);
            return 1;
        }
        if (s == rescue::kReadTimeout) ++r.timeouts;
        else ++r.readErrors;
        size_t ok = s == rescue::kReadOk || got ? got / p.sector * p.sector : 0;
        if (ok > len) ok = 0;
        if (ok) {
            if (!writeAt(off, buf, ok)) return -1;
            m.set(off, ok, kDone);
        }
        if (!zeroFill(off + ok, len - ok)) return -1;
        m.set(off + ok, len - ok, failSt);
        return 0;
    };

    // Чтение одного сектора (tries попыток). 1 — прочитан и записан, 0 — не читается, -1 — стоп/диск пропал/ошибка записи.
    auto sectorRead = [&](uint64_t pos, size_t len, int tries) -> int {
        for (int t = 0; t < tries; ++t) {
            size_t got = 0;
            uint32_t e = 0;
            int st = rd(pos, buf, len, got, e);
            if (st == rescue::kReadCancelled) { r.cancelled = true; return -1; }
            if (st == rescue::kReadError && p.fatal && p.fatal(e)) { r.deviceLost = true; r.lostErr = e; return -1; }
            if (st == rescue::kReadOk && got >= len) {
                if (!writeAt(pos, buf, len)) return -1;
                m.set(pos, len, kDone);
                return 1;
            }
            if (st == rescue::kReadTimeout) ++r.timeouts;
            else ++r.readErrors;
        }
        return 0;
    };

    // продолжение с другой областью или настройками: в области осталось несчитанное — снова с прохода 1;
    // недочитанное по секторам — к проходу 3
    {
        uint64_t s0, l0;
        if (m.status != kUntried && FindIn(m, p, kUntried, 0, s0, l0)) { m.status = kUntried; m.pass = 1; m.pos = 0; }
        else if (m.status == kDone && m.total(kNonScraped)) { m.status = kNonScraped; m.pos = 0; }
        else if (m.status == kTrimming && !p.trim) { m.status = kNonScraped; m.pos = 0; }
    }
    // ---- проходы 1 и 2: крупные блоки ----
    for (; m.pass <= 2 && m.status == kUntried; ++m.pass, m.pos = 0) {
        if (m.pass == 2 && p.reverse) {   // проход 2 с конца: m.pos — граница, ниже которой ещё работа
            if (m.pos == 0 || m.pos > size) m.pos = size;
            for (;;) {
                uint64_t s, l;
                while (FindInBack(m, p, kUntried, m.pos, s, l)) {
                    uint64_t e = s + l, tail = e % blk;
                    size_t len = (size_t)std::min<uint64_t>(tail ? tail : blk, l);
                    uint64_t pos = e - len;
                    if (chunk(pos, len, kNonScraped) < 0) return r;
                    m.pos = pos;
                    if (step) step(m);
                }
                // выше прежней границы могло остаться несчитанное (продолжение карты от прямого прохода 2)
                if (!FindIn(m, p, kUntried, 0, s, l)) break;
                m.pos = size;
            }
            continue;
        }
        uint64_t skip = 0, skipLeft = 0;
        uint64_t s, l;
        while (FindIn(m, p, kUntried, m.pos, s, l)) {
            uint64_t pos = s;
            size_t len = (size_t)std::min<uint64_t>(blk - pos % blk, l);
            if (skipLeft) {   // пропуск после ошибки: область остаётся «не читалась», в образе — нули
                uint64_t z = std::min<uint64_t>(len, skipLeft);
                if (!zeroFill(pos, z)) return r;
                skipLeft -= z;
                m.pos = pos + z;
                if (step) step(m);
                continue;
            }
            int c = chunk(pos, len, kNonScraped);
            if (c < 0) return r;
            m.pos = pos + len;
            if (c == 0 && m.pass == 1) {   // ошибка: прыжок вперёд, шаг растёт вдвое
                uint64_t cap = std::max<uint64_t>(blk, std::min<uint64_t>(p.maxSkip, size / 100 / blk * blk));
                skip = skip ? std::min<uint64_t>(skip * 2, cap) : std::min<uint64_t>(blk, cap);
                skipLeft = skip;
            } else if (c == 1) {
                skip = 0;
            }
            if (step) step(m);
        }
    }
    if (m.status == kUntried) {
        m.status = p.trim ? kTrimming : kNonScraped;
        m.pos = 0;
    }
    // ---- проход 3: края плохих мест — от начала вперёд и от конца назад до первой ошибки ----
    // Неудачный сектор не помечается: его с повторами прочитает проход 4. m.pos — начало ещё не обработанных мест.
    if (m.status == kTrimming) {
        uint64_t s, l;
        while (m.find(kNonScraped, m.pos, s, l)) {
            uint64_t a = s, b = s + l;
            while (a < b) {
                size_t len = (size_t)std::min<uint64_t>(p.sector - a % p.sector, b - a);
                int c = sectorRead(a, len, 1);
                if (c < 0) return r;
                if (!c) break;
                a += len;
                if (step) step(m);
            }
            while (b > a) {
                uint64_t tail = b % p.sector;
                size_t len = (size_t)std::min<uint64_t>(tail ? tail : p.sector, b - a);
                int c = sectorRead(b - len, len, 1);
                if (c < 0) return r;
                if (!c) break;
                b -= len;
                if (step) step(m);
            }
            m.pos = s + l;
            if (step) step(m);
        }
        m.status = kNonScraped;
        m.pos = 0;
    }
    // ---- проход 4: середины плохих мест — по секторам, с повторами ----
    if (m.status == kNonScraped && p.scrape) {
        uint64_t s, l;
        while (m.find(kNonScraped, m.pos, s, l)) {
            uint64_t pos = s;
            size_t len = (size_t)std::min<uint64_t>(p.sector - pos % p.sector, l);
            int c = sectorRead(pos, len, p.retries + 1);
            if (c < 0) return r;
            if (!c) m.set(pos, len, kBad);   // нули там уже записаны в проходе 1–2
            m.pos = pos + len;
            if (step) step(m);
        }
    }
    if (m.status == kNonScraped && p.scrape) m.status = kDone;
    if (!p.scrape && m.status == kNonScraped) m.pos = 0;   // дочитывание можно сделать позже, продолжив по карте
    if (m.total(kNonScraped) == 0) {
        uint64_t s, l;
        if (!FindIn(m, p, kUntried, 0, s, l)) m.status = kDone;   // вне области чтения «не читалась» может остаться
    }
    m.pos = m.status == kDone ? size : m.pos;
    if (step) step(m);
    return r;
}

}  // namespace dimg
}  // namespace wr
