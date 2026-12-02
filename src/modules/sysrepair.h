// Раздел EFI, Пуск и панель задач, печать, проверка памяти: раздел EFI (место, перенос сторонних файлов в копию, EspPaddingPercent), Пуск и панель задач
// (перезапуск Проводника, перерегистрация оболочки, кэш Магазина), печать (очередь, сторонние мониторы портов и
// обработчики печати с отключением и возвратом), проверка памяти Windows (запланировать, результат из журнала).
#pragma once
#include "../win/offreg.h"
#include "../core/sysrepair_rules.h"

namespace wr {

// ---- раздел EFI ----
struct EspVolume {
    std::string root;    // «S:\»
    std::string store;   // «S:\EFI\Microsoft\Boot\BCD»
    std::string guid;    // «\\?\Volume{…}\» — чтобы узнать раздел, когда буква другая
    std::string label;
    unsigned long long total = 0, free = 0;
    int disk = -1;
    bool mine = false;   // на диске выбранной Windows
    bool bios = false;   // не ESP, а системный раздел BIOS/MBR («Зарезервировано системой», Boot\BCD)
};
// Режим загрузки компьютера: 2 — UEFI, 1 — BIOS (Legacy), 0 — неизвестно.
int FirmwareMode();
struct EspItem {
    std::string rel;     // путь от корня раздела: «EFI\HP»
    unsigned long long size = 0;
    bool dir = false;
    sysrep::EspKind kind = sysrep::EspKind::Other;
    bool moved = false;  // перенесён WinRepair, есть копия
    std::string backupDir;
    unsigned long long movedAt = 0;
};
std::vector<EspVolume> EspFind(const Target& t);
void EspScan(const Target& t, const EspVolume& v, std::vector<EspItem>& items);
std::string EspBackupRoot(const Target& t);
bool EspMove(const Target& t, const EspVolume& v, const EspItem& it, std::string& err);
bool EspRestore(const EspVolume& v, const EspItem& it, std::string& err);
// Обход Microsoft для 0x800f0922 при малом месте на ESP: HKLM\SYSTEM\…\Control\Bfsvc\EspPaddingPercent = 0.
// value: -1 — значения нет; ours — его поставил WinRepair (есть копия прежнего).
bool EspPaddingRead(const Target& t, long& value, bool& ours, std::string& err);
bool EspPaddingSet(const Target& t, bool enable, std::string& err);

// ---- Пуск и панель задач (только работающая Windows) ----
struct ShellInfo {
    bool usable = false;   // работающая Windows, не WinPE
    long autoRestart = -1; // Winlogon\AutoRestartShell (-1 — нет значения, по умолчанию 1)
    std::string shell;     // Winlogon\Shell
    bool explorer = false; // explorer.exe запущен
};
ShellInfo ShellScan(const Target& t);
void ShellRestartExplorer(Ctx& c);
void ShellReregister(Ctx& c, bool allApps);
void ShellStoreReset(Ctx& c);
bool ShellFixAutoRestart(std::string& err);

// ---- печать ----
struct PrintMod {
    std::string kind;      // "monitor" — монитор порта, "processor" — обработчик печати
    std::string env;       // для обработчика: «Windows x64»
    std::string name, dll, file, company;
    bool microsoft = false, missing = false, disabled = false;
    std::vector<std::string> printers;   // принтеры, которые пользуются обработчиком
};
struct PrintPrinter { std::string name, driver, processor, port; };
struct PrintInfo {
    std::string spoolDir;
    size_t jobs = 0;
    unsigned long long jobBytes = 0;
    unsigned long spoolerStart = 2;
    int spoolerState = -1;   // работающая Windows: 1 остановлена, 4 работает (SERVICE_*), -1 неизвестно
    std::vector<PrintMod> mods;
    std::vector<PrintPrinter> printers;
};
bool PrintScan(const Target& t, PrintInfo& p, std::string& err);
bool PrintClearQueue(Ctx& c, std::string& err);
bool PrintRestartSpooler(Ctx& c, std::string& err);
// Отключить (перенести ключ в Control\Print\WRDisabled; принтеры обработчика — на winprint) или вернуть.
bool PrintModToggle(Ctx& c, const PrintMod& m, bool disable, std::string& err);

// ---- проверка памяти Windows ----
struct MemDiagRow { std::string time, message; unsigned id = 0; int verdict = 0; };
struct MemDiagInfo {
    bool memtest = false;      // memtest.efi на разделе EFI
    std::string memtestPath;
    std::vector<MemDiagRow> rows;
    std::string err;
};
MemDiagInfo MemDiagScan(const Target& t, const EspVolume* esp);
bool MemDiagSchedule(const Target& t, const EspVolume* esp, std::string& err);
bool MemDiagCancel(const Target& t, const EspVolume* esp, std::string& err);

}  // namespace wr
