// Слежение за здоровьем больного диска во время долгой работы (образ): температура и счётчики SMART.
// Без зависимостей от Windows (замеры делает вызывающий), проверяется в tests/test_health.cpp.
//
// Перегрев — пауза чтения до остывания (больной HDD при 60 °C и выше быстрее теряет поверхность и головки);
// рост переназначенных / ожидающих / неисправимых секторов — предупреждение: диск деградирует прямо сейчас.
#pragma once
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace wr {
namespace hw {

// Один замер. -1 — значение недоступно.
struct Sample {
    int temp = -1;                // °C
    long long realloc = -1;       // SATA 5 — переназначено секторов
    long long pending = -1;       // SATA 197 — ожидают переназначения (нестабильные)
    long long uncorr = -1;        // SATA 198 — неисправимые
    long long media = -1;         // NVMe — ошибки носителя и целостности данных
    int critical = 0;             // NVMe critical warning (биты 0–4)
    bool predict = false;         // диск сам предсказывает отказ (SMART threshold exceeded)
    bool ssd = false;             // SSD / NVMe (другие пороги температуры)
    int devWarn = -1;             // порог предупреждения, сообщённый самим диском (°C), если есть
    bool any() const { return temp >= 0 || realloc >= 0 || pending >= 0 || uncorr >= 0 || media >= 0 || predict || critical; }
};

// Замер диска N (storage.cpp, Windows). false — диск не ответил или счётчики недоступны.
bool DiskHealthRead(int disk, Sample& s);

struct Limits {
    int warn = 55, pause = 60, resume = 50;
};
// Пороги: HDD — 55/60/50 °C, SSD — 70/75/65 °C; если диск сообщил свой порог — пауза на нём.
inline Limits LimitsFor(const Sample& s) {
    Limits l;
    if (s.ssd) l = Limits{70, 75, 65};
    if (s.devWarn >= 45 && s.devWarn <= 90) l = Limits{s.devWarn - 5, s.devWarn, s.devWarn - 10};
    return l;
}

struct Event {
    bool warn = false;            // false — обычное сообщение
    std::string text;             // русский текст (переводится при выводе)
};

class Watch {
public:
    void start(const Sample& s) {
        first_ = last_ = s;
        lim_ = LimitsFor(s);
        tmin_ = tmax_ = s.temp;
        started_ = true;
        paused_ = hotWarned_ = fastWarned_ = false;
        pauses_ = 0;
        if (s.temp >= lim_.pause) paused_ = true, ++pauses_;
    }
    bool started() const { return started_; }
    bool paused() const { return paused_; }
    const Limits& limits() const { return lim_; }
    const Sample& first() const { return first_; }
    const Sample& last() const { return last_; }
    int pauses() const { return pauses_; }
    int tmin() const { return tmin_; }
    int tmax() const { return tmax_; }

    // Очередной замер: что сказать. Недоступные значения (-1) не сравниваются.
    std::vector<Event> feed(const Sample& s) {
        std::vector<Event> ev;
        if (!started_) { start(s); return ev; }
        if (s.temp >= 0) {
            tmin_ = tmin_ < 0 ? s.temp : std::min(tmin_, s.temp);
            tmax_ = std::max(tmax_, s.temp);
            if (paused_) {
                if (s.temp <= lim_.resume) {
                    paused_ = false;
                    hotWarned_ = false;
                    ev.push_back({false, f("Диск остыл до %d °C — чтение продолжается.", s.temp)});
                }
            } else if (s.temp >= lim_.pause) {
                paused_ = true;
                ++pauses_;
                ev.push_back({true, f("Диск перегрет: %d °C — чтение на паузе до остывания до %d °C (карта сохранена; «Стоп» — прервать). Обеспечьте обдув диска.", s.temp, lim_.resume)});
            } else if (s.temp >= lim_.warn && !hotWarned_) {
                hotWarned_ = true;
                ev.push_back({true, f("Диск нагрелся до %d °C — обеспечьте обдув; при %d °C чтение встанет на паузу до остывания.", s.temp, lim_.pause)});
            } else if (s.temp < lim_.warn - 3) {
                hotWarned_ = false;   // остыл — при новом нагреве предупредить снова
            }
        }
        // рост счётчиков с прошлого замера
        auto up = [](long long was, long long now) { return was >= 0 && now > was; };
        Sample now = merged(s);
        if (up(last_.realloc, s.realloc) || up(last_.pending, s.pending) || up(last_.uncorr, s.uncorr) || up(last_.media, s.media))
            ev.push_back({true, "SMART: диск деградирует во время чтения — было: " + Counters(last_) + "; сейчас: " + Counters(now) + "."});
        long long g = growth(s);
        if (!fastWarned_ && g >= 100) {
            fastWarned_ = true;
            ev.push_back({true, f("SMART: с начала работы плохих секторов прибавилось на %lld — диск быстро умирает. Сначала спасите главное: остановите и запустите снова с «только занятое место» и без дочитывания (продолжится по карте), дочитать можно потом.", g)});
        }
        if ((s.critical & ~last_.critical) & 0x1F) ev.push_back({true, f("SMART NVMe: новое критическое предупреждение (0x%02X) — диск сообщает о серьёзной неисправности.", s.critical & 0x1F)});
        if (s.predict && !last_.predict) ev.push_back({true, "SMART: диск начал предсказывать свой отказ."});
        last_ = now;   // недоступное в этом замере не затирает прежнее
        return ev;
    }
    // Прирост плохих (переназначенных + неисправимых + ошибок носителя; ожидающие — по максимуму из двух) с начала.
    long long growth(const Sample& s) const {
        long long g = 0;
        auto d = [&](long long a, long long b) { if (a >= 0 && b > a) g += b - a; };
        d(first_.realloc, s.realloc);
        d(first_.uncorr, s.uncorr);
        d(first_.media, s.media);
        // ожидающие при переназначении уменьшаются, а переназначенные растут — не считать дважды
        if (first_.pending >= 0 && s.pending > first_.pending && !(first_.realloc >= 0 && s.realloc > first_.realloc)) g += s.pending - first_.pending;
        return g;
    }
    // Строки для отчёта.
    std::vector<std::string> summary() const {
        std::vector<std::string> v;
        if (!started_) return v;
        if (tmax_ >= 0) v.push_back(f("Температура источника: от %d до %d °C (пауза при %d °C, продолжение при %d °C).", tmin_, tmax_, lim_.pause, lim_.resume));
        if (pauses_) v.push_back(f("Пауз из-за перегрева: %d.", pauses_));
        std::string a = Counters(first_), b = Counters(last_);
        if (a.empty()) return v;
        if (a == b) v.push_back("SMART за время работы не изменился: " + a + ".");
        else v.push_back("SMART в начале работы: " + a + "."), v.push_back("SMART в конце работы: " + b + ".");
        return v;
    }
    // Счётчики одной строкой постоянного вида (для перевода по шаблону): NVMe — ошибки носителя, SATA — три счётчика.
    static std::string Counters(const Sample& s) {
        if (s.media >= 0) return f("ошибок носителя %lld", s.media);
        if (s.realloc < 0 && s.pending < 0 && s.uncorr < 0) return "";
        auto n = [](long long x) { return x >= 0 ? std::to_string(x) : std::string("?"); };
        return "переназначено " + n(s.realloc) + ", ожидают " + n(s.pending) + ", неисправимых " + n(s.uncorr);
    }

private:
    Sample merged(const Sample& s) const {
        Sample k = s;
        if (k.temp < 0) k.temp = last_.temp;
        if (k.realloc < 0) k.realloc = last_.realloc;
        if (k.pending < 0) k.pending = last_.pending;
        if (k.uncorr < 0) k.uncorr = last_.uncorr;
        if (k.media < 0) k.media = last_.media;
        return k;
    }
    template <class... A>
    static std::string f(const char* fm, A... a) {
        char b[512];
        snprintf(b, sizeof b, fm, a...);
        return b;
    }
    Sample first_, last_;
    Limits lim_;
    bool started_ = false, paused_ = false, hotWarned_ = false, fastWarned_ = false;
    int pauses_ = 0, tmin_ = -1, tmax_ = -1;
};

}  // namespace hw
}  // namespace wr
