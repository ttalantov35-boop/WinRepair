// Tests for src/core/kdump.h and src/core/bootlog.h. Build: g++ -std=c++17 -Wall -Wextra tests/test_kdump.cpp -o t && ./t
#include <cstdio>
#include <cstring>
#include "../src/core/kdump.h"
#include "../src/core/bootlog.h"
using namespace wr;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static void p32(std::vector<uint8_t>& b, size_t o, uint32_t v) { for (int i = 0; i < 4; ++i) b[o + i] = (uint8_t)(v >> (8 * i)); }
static void p64(std::vector<uint8_t>& b, size_t o, uint64_t v) { p32(b, o, (uint32_t)v); p32(b, o + 4, (uint32_t)(v >> 32)); }
static void pstr(std::vector<uint8_t>& b, size_t o, const char* s) {
    size_t n = strlen(s);
    p32(b, o, (uint32_t)n);
    for (size_t i = 0; i < n; ++i) { b[o + 4 + 2 * i] = (uint8_t)s[i]; b[o + 5 + 2 * i] = 0; }
}

struct M { const char* name; uint64_t base; uint32_t size; };

// Синтетический малый дамп x64: заголовок PAGEDU64, TRIAGE_DUMP64 по 0x2000, список драйверов, строки, контекст, стек.
static std::vector<uint8_t> MakeDump(uint32_t code, const uint64_t prm[4], const std::vector<M>& mods, uint64_t rip, const std::vector<uint64_t>& stack) {
    std::vector<uint8_t> b(0x10000, 0);
    memcpy(b.data(), "PAGEDU64", 8);
    p32(b, 8, 15); p32(b, 12, 19041);
    p32(b, 0x38, code);
    for (int i = 0; i < 4; ++i) p64(b, 0x40 + 8 * i, prm[i]);
    p32(b, 0xF98, 4);
    const size_t T = 0x2000, drv = 0x3000, str = 0x6000, ctx = 0x8000, stk = 0x9000;
    p32(b, T + 0x04, (uint32_t)b.size());
    p32(b, T + 0x0C, ctx);
    p32(b, T + 0x28, stk);
    p32(b, T + 0x2C, (uint32_t)(stack.size() * 8));
    p32(b, T + 0x30, drv);
    p32(b, T + 0x34, (uint32_t)mods.size());
    p32(b, T + 0x38, str);
    size_t so = str;
    for (size_t i = 0; i < mods.size(); ++i) {
        size_t e = drv + i * 0x90;
        p32(b, e, (uint32_t)so);
        pstr(b, so, mods[i].name);
        so += 4 + 2 * strlen(mods[i].name) + 4;
        p64(b, e + 8 + 0x30, mods[i].base);
        p32(b, e + 8 + 0x40, mods[i].size);
        p32(b, e + 8 + 0x80, 0x5F000000u + (uint32_t)i);
    }
    p64(b, ctx + 0xF8, rip);
    for (size_t i = 0; i < stack.size(); ++i) p64(b, stk + 8 * i, stack[i]);
    return b;
}

int main() {
    std::vector<M> mods = {{"ntoskrnl.exe", 0xFFFFF80000000000ull, 0x1000000}, {"hal.dll", 0xFFFFF80001000000ull, 0x100000},
                           {"ndis.sys", 0xFFFFF80002000000ull, 0x100000}, {"badnet.sys", 0xFFFFF80003000000ull, 0x20000},
                           {"\\SystemRoot\\System32\\drivers\\nvlddmkm.sys", 0xFFFFF80004000000ull, 0x2000000}};
    {   // 0xD1: адрес сбоя — в P4, попадает в badnet.sys
        uint64_t prm[4] = {0x10, 2, 0, 0xFFFFF80003001234ull};
        auto b = MakeDump(0xD1, prm, mods, 0xFFFFF80000123456ull, {0x1234, 0xFFFFF80000222222ull, 0xFFFFF80002000100ull});
        KDumpCrash c = ParseKernelMinidump(b.data(), b.size());
        CHECK(c.ok && c.addrs);
        CHECK(c.hdr.bugcheck == 0xD1);
        CHECK(c.modules.size() == 5);
        CHECK(c.modules[4].name == "nvlddmkm.sys");   // путь отрезан
        CHECK(c.modules[3].timestamp == 0x5F000003u);
        CHECK(c.culprit() && c.culprit()->name == "badnet.sys");
        CHECK(c.cands.size() == 3);   // badnet (параметр), ntoskrnl (RIP), ndis (стек)
        CHECK(c.cands[0].how == "адрес сбоя в параметре кода остановки");
        CHECK(c.cands[1].name == "ntoskrnl.exe" && c.cands[1].core);
        CHECK(c.cands[2].name == "ndis.sys" && c.cands[2].how == "стек вызовов");
    }
    {   // 0x139: адреса в параметрах нет; RIP — ядро, первый не-ядро в стеке — виновник
        uint64_t prm[4] = {3, 0, 0, 0};
        auto b = MakeDump(0x139, prm, mods, 0xFFFFF80000001000ull, {0xFFFFF80001000010ull, 0xFFFFF80004100000ull, 0xFFFFF80003000010ull, 0xFFFFF80004100008ull});
        KDumpCrash c = ParseKernelMinidump(b.data(), b.size());
        CHECK(c.ok && c.addrs);
        CHECK(c.culprit() && c.culprit()->name == "nvlddmkm.sys" && c.culprit()->how == "стек вызовов");
        CHECK(c.cands.size() == 4);   // ntoskrnl, hal, nvlddmkm, badnet — без повторов
    }
    {   // всё в ядре — виновник ядро (с пометкой core)
        uint64_t prm[4] = {0, 0, 0, 0};
        auto b = MakeDump(0xEF, prm, mods, 0xFFFFF80000001000ull, {});
        KDumpCrash c = ParseKernelMinidump(b.data(), b.size());
        CHECK(c.culprit() && c.culprit()->core && c.culprit()->name == "ntoskrnl.exe");
    }
    {   // не дамп и битый дамп — без падения
        std::vector<uint8_t> z(0x3000, 0);
        CHECK(!ParseKernelMinidump(z.data(), z.size()).ok);
        uint64_t prm[4] = {0, 0, 0, 0};
        auto b = MakeDump(0xD1, prm, mods, 0, {});
        p32(b, 0x2000 + 0x34, 100000);   // нелепое число драйверов
        CHECK(!ParseKernelMinidump(b.data(), b.size()).ok);
        auto s = MakeDump(0xD1, prm, mods, 0, {});
        s.resize(0x2010);   // обрезанный
        CHECK(!ParseKernelMinidump(s.data(), s.size()).ok);
        CHECK(!ParseKernelMinidump(s.data(), 16).ok);
    }
    {   // адреса неправдоподобны — имена есть, виновника нет
        std::vector<M> bad = {{"a.sys", 0x1000, 0x100}, {"b.sys", 0x2000, 0x100}};
        uint64_t prm[4] = {0, 0, 0, 0x1010};
        auto b = MakeDump(0xD1, prm, bad, 0, {});
        KDumpCrash c = ParseKernelMinidump(b.data(), b.size());
        CHECK(c.ok && !c.addrs && c.cands.empty() && !c.culprit());
    }
    CHECK(kdump::AddressParam(0x0A) == 4 && kdump::AddressParam(0x7E) == 2 && kdump::AddressParam(0x50) == 3 && kdump::AddressParam(0x139) == 0);
    CHECK(kdump::IsCoreModule("NTOSKRNL.EXE") && !kdump::IsCoreModule("ntfs.sys"));

    // журнал загрузки
    {
        std::string t =
            "Microsoft (R) Windows (R) Version 10.0 (Build 19041)\r\n"
            "11 20 2026 10:00:01.500\r\n"
            "Loaded driver \\SystemRoot\\system32\\ntoskrnl.exe\r\n"
            "Loaded driver \\SystemRoot\\system32\\drivers\\old.sys\r\n"
            "\r\n"
            "Microsoft (R) Windows (R) Version 10.0 (Build 19041)\r\n"
            "11 28 2026 14:02:33.100\r\n"
            "Loaded driver \\SystemRoot\\system32\\ntoskrnl.exe\r\n"
            "Loaded driver \\SystemRoot\\system32\\hal.dll\r\n"
            "Did not load driver \\SystemRoot\\System32\\drivers\\sacdrv.sys\r\n"
            "Loaded driver \\SystemRoot\\System32\\drivers\\hang.sys\r\n";
        BootLogInfo b = ParseBootLog(t);
        CHECK(b.present && b.sessions == 2);
        CHECK(b.date == "11 28 2026 14:02:33.100");
        CHECK(b.loaded == 3 && b.last == "hang.sys");
        CHECK(b.notLoaded.size() == 1 && b.notLoaded[0] == "sacdrv.sys");
    }
    {   // русская Windows
        std::string t =
            "Microsoft (R) Windows (R) Версия 10.0 (Сборка 22631)\n"
            "11 28 2026 09:00:00.000\n"
            "Загружен драйвер \\SystemRoot\\system32\\ntoskrnl.exe\n"
            "Не загружен драйвер \\SystemRoot\\System32\\drivers\\x.sys\n"
            "Загружен драйвер \\SystemRoot\\System32\\drivers\\Последний.sys\n";
        BootLogInfo b = ParseBootLog(t);
        CHECK(b.present && b.sessions == 1 && b.loaded == 2 && b.last == "Последний.sys" && b.notLoaded.size() == 1);
    }
    CHECK(!ParseBootLog("").present);
    CHECK(!ParseBootLog("просто текст\r\nбез драйверов").present);

    if (fails) { printf("kdump: %d FAILED\n", fails); return 1; }
    printf("kdump: all tests passed\n");
    return 0;
}
