// Tests for src/core/svc_rules.h. Build: g++ -std=c++17 -Wall -Wextra tests/test_services.cpp -o t && ./t
#include <cstdio>
#include "../src/core/svc_rules.h"
#include "../src/core/infparse.h"
using namespace wr::svc;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

int main() {
    // типы
    CHECK(IsDriverType(1) && IsDriverType(2) && !IsDriverType(0x10) && !IsDriverType(0x20) && !IsDriverType(0x110));
    CHECK(std::string(TypeText(1)) == "Драйвер");
    CHECK(std::string(TypeText(2)) == "Драйвер файловой системы");
    CHECK(std::string(TypeText(0x20)) == "Служба (общий процесс)");
    // тип запуска
    CHECK(StartText(0, false, false) == "Загрузка (Boot)");
    CHECK(StartText(2, true, false) == "Авто (отложенно)");
    CHECK(StartText(3, false, true) == "Вручную, по событию");
    CHECK(StartText(4, false, true) == "Отключено");
    CHECK(StartAllowed(1, 0) && StartAllowed(1, 4) && !StartAllowed(0x10, 0) && !StartAllowed(0x10, 1) && StartAllowed(0x10, 2) && !StartAllowed(1, 5));
    // производитель
    CHECK(IsMicrosoftCompany("Microsoft Corporation") && !IsMicrosoftCompany("Intel Corporation") && !IsMicrosoftCompany(""));
    // защита
    CHECK(ProtectOf("disk", 0, 1, "SCSI Class", true).level == 2);
    CHECK(ProtectOf("Disk", 0, 1, "SCSI Class", true).level == 2);
    CHECK(ProtectOf("ProfSvc", 2, 0x20, "", true).level == 2);
    CHECK(ProtectOf("someMsBoot", 0, 1, "", true).level == 2);              // любой драйвер Microsoft с Boot
    CHECK(ProtectOf("iaStorAC", 0, 1, "SCSI miniport", false).level == 1);  // сторонний драйвер контроллера
    CHECK(ProtectOf("wuauserv", 3, 0x20, "", true).level == 1);
    CHECK(ProtectOf("XblGameSave", 3, 0x10, "", true).level == 0);
    CHECK(ProtectOf("vendorupd", 2, 0x10, "", false).level == 0);
    CHECK(ProtectOf("klif", 1, 2, "FSFilter Anti-Virus", false).level == 0);   // антивирус — можно (обычный случай после удаления)
    // фильтры
    CHECK(IsStandardFilter("PartMgr") && IsStandardFilter("volsnap") && IsStandardFilter("fvevol") && !IsStandardFilter("klbackupflt") && !IsStandardFilter("Vtrack"));
    CHECK(FindClass("{4D36E967-E325-11CE-BFC1-08002BE10318}") && FindClass("{4D36E967-E325-11CE-BFC1-08002BE10318}")->critical);
    CHECK(FindClass("{4d36e965-e325-11ce-bfc1-08002be10318}") && !FindClass("{4d36e965-e325-11ce-bfc1-08002be10318}")->critical);
    CHECK(!FindClass("{00000000-0000-0000-0000-000000000000}"));
    {
        std::vector<std::string> v = {"volsnap", "Vtrack", "", "fvevol"};
        auto r = RemoveName(v, "vtrack");
        CHECK(r.size() == 2 && r[0] == "volsnap" && r[1] == "fvevol");
    }
    // ссылки на ресурсы
    {
        std::string f;
        unsigned id = 0;
        CHECK(ParseIndirect("@%SystemRoot%\\system32\\wuaueng.dll,-105", f, id) && f == "%SystemRoot%\\system32\\wuaueng.dll" && id == 105);
        CHECK(ParseIndirect("@oem12.inf,%Svc%;Vendor Service", f, id) == false);
        CHECK(ParseIndirect("Plain name", f, id) == false);
        CHECK(ParseIndirect("@x.dll,", f, id) == false);
    }
    // недавно
    const uint64_t day = 864000000000ULL, now = 133800000000000000ULL;
    CHECK(IsRecent(now - 3 * day, now, 7) && !IsRecent(now - 8 * day, now, 7) && !IsRecent(0, now, 7) && !IsRecent(now + 30 * day, now, 7));
    CHECK(IsRecent(now + day / 2, now, 7));   // небольшая разница часов — допустимо

    // стандартные типы запуска Windows
    {
        bool dl = false;
        CHECK(DefaultStartOf("audiosrv", &dl) == 2 && !dl);
        CHECK(DefaultStartOf("WSearch", &dl) == 2 && dl);
        CHECK(DefaultStartOf("wuauserv") == 3 && DefaultStartOf("RemoteRegistry") == 4 && DefaultStartOf("BITS") == -1 && DefaultStartOf("nosuch") == -1);
        std::vector<std::string> seen;
        for (const auto& d : DefaultStarts()) {
            CHECK(d.start >= 2 && d.start <= 4);
            for (const auto& x : seen) CHECK(x != Lower(d.name));
            seen.push_back(Lower(d.name));
        }
    }

    // INF пакета драйвера
    {
        std::string inf =
            "; comment\r\n"
            "[Version]\r\n"
            "Signature   = \"$WINDOWS NT$\"\r\n"
            "Class       = SCSIAdapter\r\n"
            "ClassGUID   = {4D36E97B-E325-11CE-BFC1-08002BE10318}\r\n"
            "Provider    = %ProvName% ; vendor\r\n"
            "DriverVer   = 05/10/2024,19.5.0.1037\r\n"
            "CatalogFile = iaStorVD.cat\r\n"
            "\r\n"
            "[iaStorVD_Inst.NT.Services]\r\n"
            "AddService = %SvcName%, 0x00000002, iaStorVD_Service ; boot\r\n"
            "addservice=iaStorAfs,,afs_service\r\n"
            "AddService = iaStorVD, 0x2, x\r\n"
            "[Strings]\r\n"
            "ProvName = \"Intel Corporation\"\r\n"
            "svcname = \"iaStorVD\"\r\n"
            "[Strings.0419]\r\n"
            "ProvName = \"Интел\"\r\n";
        wr::InfInfo r = wr::ParseInf(inf);
        CHECK(r.provider == "Intel Corporation");
        CHECK(r.cls == "SCSIAdapter" && r.classGuid == "{4d36e97b-e325-11ce-bfc1-08002be10318}");
        CHECK(r.driverVer == "05/10/2024,19.5.0.1037" && r.catalog == "iaStorVD.cat");
        CHECK(r.services.size() == 2 && r.services[0] == "iaStorVD" && r.services[1] == "iaStorAfs");
        CHECK(FindClass(r.classGuid) && FindClass(r.classGuid)->critical);
        CHECK(wr::ParseInf("").services.empty() && wr::ParseInf("[Version]\nProvider=\n").provider.empty());
    }

    CHECK(SetupCodeText(0xE000023D).find("ERROR_INF_IN_USE_BY_DEVICES") != std::string::npos && SetupCodeText(12345).empty());
    CHECK(IsMicrosoftPackage("Microsoft") && !IsMicrosoftPackage("NVIDIA"));

    printf(fails ? "services: %d FAILED\n" : "services: all tests passed\n", fails);
    return fails ? 1 : 0;
}
