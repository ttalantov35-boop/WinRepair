// Tests for watching a failing disk while imaging (src/core/health_watch.h).
// Build: g++ -std=c++17 -Wall -Wextra tests/test_health.cpp -o t && ./t
#include <cstdio>
#include "../src/core/health_watch.h"
using namespace wr;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static hw::Sample T(int t) { hw::Sample s; s.temp = t; s.realloc = 10; s.pending = 2; s.uncorr = 0; return s; }
static bool Has(const std::vector<hw::Event>& v, const char* part) {
    for (auto& e : v) if (e.text.find(part) != std::string::npos) return true;
    return false;
}

int main() {
    // ===== limits =====
    {
        hw::Sample s;
        CHECK(hw::LimitsFor(s).pause == 60 && hw::LimitsFor(s).resume == 50 && hw::LimitsFor(s).warn == 55);
        s.ssd = true;
        CHECK(hw::LimitsFor(s).pause == 75);
        s.devWarn = 68;
        CHECK(hw::LimitsFor(s).pause == 68 && hw::LimitsFor(s).resume == 58 && hw::LimitsFor(s).warn == 63);
        s.devWarn = 200;   // nonsense from the device — ignored
        CHECK(hw::LimitsFor(s).pause == 75);
    }
    // ===== heating: warn once, pause, resume only after cooling, warn again after a new heat-up =====
    {
        hw::Watch w;
        w.start(T(40));
        CHECK(!w.paused() && w.feed(T(45)).empty());
        auto e = w.feed(T(56));
        CHECK(e.size() == 1 && e[0].warn && Has(e, "нагрелся до 56"));
        CHECK(w.feed(T(57)).empty());                 // no repeats
        e = w.feed(T(61));
        CHECK(w.paused() && Has(e, "перегрет: 61") && w.pauses() == 1);
        CHECK(w.feed(T(55)).empty() && w.paused());   // still too hot to resume
        e = w.feed(T(50));
        CHECK(!w.paused() && Has(e, "остыл до 50"));
        e = w.feed(T(56));
        CHECK(Has(e, "нагрелся до 56"));              // warned again after cooling
        w.feed(T(60));
        CHECK(w.paused() && w.pauses() == 2);
        CHECK(w.tmin() == 40 && w.tmax() == 61);
        auto sm = w.summary();
        CHECK(sm.size() >= 2 && sm[0].find("от 40 до 61") != std::string::npos && sm[1].find("Пауз из-за перегрева: 2") != std::string::npos);
    }
    // ===== already hot at the start =====
    {
        hw::Watch w;
        w.start(T(62));
        CHECK(w.paused() && w.pauses() == 1);
    }
    // ===== unknown temperature changes nothing; counters growth is reported =====
    {
        hw::Watch w;
        w.start(T(40));
        hw::Sample s = T(-1);
        CHECK(w.feed(s).empty() && !w.paused() && w.last().temp == 40);
        s.realloc = 12;
        auto e = w.feed(s);
        CHECK(e.size() == 1 && Has(e, "деградирует") && Has(e, "было: переназначено 10, ожидают 2, неисправимых 0; сейчас: переназначено 12, ожидают 2, неисправимых 0"));
        CHECK(w.feed(s).empty());                     // no growth since the last sample
        hw::Sample miss;                              // the disk did not answer — the previous values stay
        CHECK(w.feed(miss).empty() && w.last().realloc == 12);
        // pending turning into reallocated is not counted twice
        s.realloc = 20;
        s.pending = 8;
        w.feed(s);
        CHECK(w.growth(s) == 10);
        // fast death: +100 since the start → one strong warning
        s.realloc = 120;
        e = w.feed(s);
        CHECK(Has(e, "быстро умирает"));
        s.realloc = 200;
        e = w.feed(s);
        CHECK(!Has(e, "быстро умирает") && Has(e, "деградирует"));
        auto sm = w.summary();
        bool begin = false, end = false;
        for (auto& l : sm) {
            if (l == "SMART в начале работы: переназначено 10, ожидают 2, неисправимых 0.") begin = true;
            if (l == "SMART в конце работы: переназначено 200, ожидают 8, неисправимых 0.") end = true;
        }
        CHECK(begin && end);
    }
    // ===== NVMe =====
    {
        hw::Sample s;
        s.temp = 50;
        s.media = 0;
        s.ssd = true;
        hw::Watch w;
        w.start(s);
        s.media = 3;
        s.critical = 0x04;
        auto e = w.feed(s);
        CHECK(Has(e, "ошибок носителя 0; сейчас: ошибок носителя 3") && Has(e, "критическое предупреждение (0x04)"));
        CHECK(w.feed(s).empty());                     // the same flag is not repeated
        s.predict = true;
        CHECK(Has(w.feed(s), "предсказывать свой отказ"));
        auto sm = w.summary();
        CHECK(!sm.empty() && sm.back() == "SMART в конце работы: ошибок носителя 3.");
    }
    // ===== nothing available =====
    {
        hw::Sample s;
        CHECK(!s.any());
        hw::Watch w;
        w.start(s);
        CHECK(w.summary().empty() && hw::Watch::Counters(s).empty());
        s.pending = 1;
        CHECK(hw::Watch::Counters(s) == "переназначено ?, ожидают 1, неисправимых ?");
    }
    printf(fails ? "FAILED: %d\n" : "HEALTH TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
