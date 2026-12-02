// Tests for src/core/sysrepair_rules.h. Build: g++ -std=c++17 -Wall -Wextra tests/test_sysrepair.cpp -o t && ./t
#include <cstdio>
#include "../src/core/sysrepair_rules.h"
using namespace wr::sysrep;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

int main() {
    // раздел EFI
    CHECK(EspClassify("EFI\\Microsoft\\Boot") == EspKind::Windows);
    CHECK(EspClassify("\\EFI\\Microsoft\\Recovery") == EspKind::Windows);
    CHECK(EspClassify("EFI\\Boot") == EspKind::Windows && EspClassify("efi\\boot\\bootx64.efi") == EspKind::Windows);
    CHECK(EspClassify("EFI") == EspKind::Windows && EspClassify("System Volume Information") == EspKind::Windows);
    CHECK(EspClassify("Boot") == EspKind::Windows && EspClassify("bootmgr") == EspKind::Windows);
    CHECK(EspClassify("Recovery") == EspKind::Windows && EspClassify("Recovery\\WindowsRE") == EspKind::Windows && EspClassify("BOOTNXT") == EspKind::Windows);
    CHECK(EspClassify("EFI\\ubuntu") == EspKind::OtherOs && EspClassify("EFI\\refind\\x") == EspKind::OtherOs);
    CHECK(EspClassify("EFI\\HP") == EspKind::Vendor && EspClassify("EFI\\Dell\\BIOS") == EspKind::Vendor && EspClassify("EFI\\Lenovo") == EspKind::Vendor);
    CHECK(EspClassify("EFI\\shellx64.efi") == EspKind::Other);
    CHECK(EspClassify("$RECYCLE.BIN") == EspKind::Other && EspClassify("dump.log") == EspKind::Other);
    CHECK(EspMovable(EspKind::Vendor) && EspMovable(EspKind::Other) && !EspMovable(EspKind::Windows) && !EspMovable(EspKind::OtherOs));
    const uint64_t MB = 1024ull * 1024ull;
    CHECK(EspSpaceLevel(5 * MB) == 2 && EspSpaceLevel(10 * MB) == 2 && EspSpaceLevel(15 * MB) == 1 && EspSpaceLevel(40 * MB) == 0);
    // проверка памяти
    CHECK(MemDiagVerdict(1201) == 1 && MemDiagVerdict(1101) == 1 && MemDiagVerdict(1202) == -1 && MemDiagVerdict(1102) == -1 && MemDiagVerdict(1001) == 0);
    // имя копии
    CHECK(SafeName("EFI\\HP\\BIOS") == "EFI_HP_BIOS" && SafeName("\\x") == "x" && SafeName("") == "item");

    printf(fails ? "sysrepair: %d FAILED\n" : "sysrepair: all tests passed\n", fails);
    return fails ? 1 : 0;
}
