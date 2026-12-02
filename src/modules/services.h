// Службы и драйверы текущей и офлайн-Windows: полный список (раздел Services куста SYSTEM), производитель и дата
// установки файла, защита компонентов, без которых Windows не загрузится, фильтр-драйверы классов устройств
// (UpperFilters/LowerFilters), обратимое изменение типа запуска и «безопасное отключение» фильтр-драйвера.
// Прежнее значение Start хранится в WRStartBackup (как в «Автозагрузке»), прежний список фильтров — в WRBackup_<имя значения>.
#pragma once
#include "../win/offreg.h"
#include "../core/svc_rules.h"
#include "../core/bootlog.h"

namespace wr {

struct SvcFilterRef { std::string classGuid, which; };   // which: "UpperFilters" / "LowerFilters"

struct SvcItem {
    std::string name, display, description, group, imagePath, file, company;
    DWORD type = 0, start = 3;
    bool delayed = false, trigger = false;
    bool fileExists = false, microsoft = false;
    unsigned long long keyTime = 0, fileTime = 0, installed = 0;   // FILETIME
    bool hasBackup = false;      // тип запуска менял WinRepair (WRStartBackup) — можно вернуть как было
    DWORD backupStart = 3;
    std::vector<SvcFilterRef> filters;   // в каких классах устройств он стоит фильтром
    int dumpNamed = 0;           // в скольких малых дампах синего экрана назван вероятным виновником
    int dumpSeen = 0;            // в скольких дампах есть по адресу сбоя или в стеке вызовов
    int dumpLast = -1;           // индекс самого нового такого дампа в SvcScanResult::dumps
    bool bootLast = false;       // последний загруженный драйвер в журнале загрузки (ntbtlog.txt)
    std::string package;         // пакет драйвера (oemNN.inf), который поставил эту службу
    svc::Protect prot;
    bool driver() const { return svc::IsDriverType(type); }
};

struct SvcFilter {
    std::string classGuid, className, which, driver, company;
    bool critical = false;    // класс, без которого Windows не загрузится или не будет ввода
    bool standard = false;    // стандартный фильтр Windows
    bool missing = false;     // драйвер указан, но его нет (нет раздела службы или файла) — частая причина 0x7B
    bool removed = false;     // убран WinRepair, есть копия — можно вернуть
};

// Малый дамп синего экрана (Windows\Minidump\*.dmp), разобранный без отладчика.
struct SvcDump {
    std::string file;
    unsigned long long time = 0;     // когда записан (FILETIME)
    uint32_t code = 0;               // код остановки
    std::string culprit, how;        // вероятный драйвер и как найден
    bool culpritCore = false;        // только ядро Windows — причина в оборудовании, памяти или в драйвере, которого нет в стеке
    bool culpritMicrosoft = false;
    std::vector<std::string> also;   // другие модули по адресу сбоя и в стеке (по убыванию значимости)
    std::string error;               // дамп не разобран
};

// Сторонний пакет драйвера в хранилище драйверов (Windows\INF\oemNN.inf + DriverStore\FileRepository\<папка>)
// или пакет, удалённый WinRepair (есть копия — можно вернуть).
struct SvcPackage {
    std::string oem;                   // «oem12.inf»
    std::string origInf;               // «nvlt.inf»
    std::string folder;                // папка пакета в FileRepository (или в копии, если удалён)
    std::string provider, cls, classGuid, driverVer;
    std::vector<std::string> services; // драйверы (службы), которые ставит пакет
    unsigned long long added = 0;      // когда пакет появился (создание oemNN.inf)
    bool critical = false;             // класс дисков, томов, контроллеров, ввода — удаление может сделать Windows незагружаемой
    bool removed = false;              // удалён WinRepair, есть копия
    bool microsoft = false;            // пакет Microsoft (входит в Windows) — не удаляется
    std::string backupDir;             // копия пакета (для удалённого — откуда вернуть)
    unsigned long long removedAt = 0;
};

struct SvcScanResult {
    std::vector<SvcItem> items;
    std::vector<SvcFilter> filters;
    std::vector<SvcDump> dumps;      // самые новые сначала
    std::vector<SvcPackage> packages;
    BootLogInfo bootlog;
    unsigned long long bootlogTime = 0;
    bool online = false;
    unsigned long long now = 0;
};

bool SvcScan(const Target& t, SvcScanResult& r, std::string& err);
// Новый тип запуска (0–4). Прежнее значение сохраняется один раз; при отключении фильтр-драйвер убирается из списков
// фильтров классов (иначе Windows не загрузится), при включении — возвращается в них.
bool SvcSetStart(const Target& t, const SvcItem& it, DWORD start, std::string& err);
bool SvcRestore(const Target& t, const SvcItem& it, std::string& err);   // вернуть тип запуска и фильтры как было до WinRepair
bool SvcFilterRemove(const Target& t, const std::string& classGuid, const std::string& which, const std::string& driver, std::string& err);
bool SvcFilterRestore(const Target& t, const std::string& classGuid, const std::string& which, const std::string& driver, std::string& err);
std::string SvcCsv(const SvcScanResult& r);
// Пакеты драйверов (выполняются в фоновой задаче). Удаление: копия папки пакета (офлайн — на диск этой Windows,
// работающая — в Data\Backups), затем DISM /Remove-Driver (офлайн) или pnputil /delete-driver /uninstall /force.
// Возврат: DISM /Add-Driver или pnputil /add-driver /install из копии.
// Общие помощники (используют и другие окна): куст SYSTEM выбранной Windows (ключ закрывает вызывающий),
// производитель из свойств файла, размер и копирование дерева папок.
bool SvcOpenSystem(const Target& t, HKEY& root, std::string& controlSet, std::string& err);
std::string SvcFileCompany(const std::string& file);
unsigned long long FsTreeSize(const std::string& dir);
bool FsCopyTree(const std::string& src, const std::string& dst, std::string& err);
std::string SvcPkgBackupRoot(const Target& t);
bool SvcPkgRemove(Ctx& c, const SvcPackage& p, std::string& err);
bool SvcPkgRestore(Ctx& c, const SvcPackage& p, std::string& err);

}  // namespace wr
