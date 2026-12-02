// Правила для окна «Службы и драйверы» (без Windows API — проверяются тестами на Linux):
// названия типов запуска, защита драйверов, без которых Windows не загрузится, стандартные фильтр-драйверы
// классов устройств, разбор строк вида «@файл,-номер» и «недавно добавлено».
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace wr {
namespace svc {

inline std::string Lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// Тип службы (значение Type): 1 — драйвер ядра, 2 — драйвер файловой системы, 0x10/0x20 — служба Win32 (своя/общая).
inline bool IsDriverType(uint32_t type) { return (type & 0x0F) != 0 && (type & 0x30) == 0; }
inline const char* TypeText(uint32_t type) {
    if (type & 0x02) return "Драйвер файловой системы";
    if (type & 0x01) return "Драйвер";
    if (type & 0x20) return "Служба (общий процесс)";
    if (type & 0x10) return "Служба";
    if (type & 0x50) return "Служба пользователя";
    return "Прочее";
}

// Тип запуска (Start): 0 Boot, 1 System, 2 Auto, 3 Manual (Demand), 4 Disabled.
inline std::string StartText(uint32_t start, bool delayed, bool trigger) {
    std::string s;
    switch (start) {
        case 0: s = "Загрузка (Boot)"; break;
        case 1: s = "Система (System)"; break;
        case 2: s = delayed ? "Авто (отложенно)" : "Авто"; break;
        case 3: s = "Вручную"; break;
        case 4: s = "Отключено"; break;
        default: s = "Неизвестно (" + std::to_string(start) + ")"; break;
    }
    if (trigger && start != 4) s += ", по событию";
    return s;
}

// Допустимые типы запуска: у служб Win32 нет Boot/System.
inline bool StartAllowed(uint32_t type, uint32_t start) {
    if (start > 4) return false;
    if (!IsDriverType(type) && start < 2) return false;
    return true;
}

inline bool IsMicrosoftCompany(const std::string& company) { return Lower(company).find("microsoft") != std::string::npos; }

// Драйверы и службы Windows, без которых система не загрузится или в неё нельзя войти (имя раздела Services, без учёта регистра).
inline bool IsCriticalName(const std::string& name) {
    static const char* k[] = {
        "acpi", "acpiex", "pci", "pcw", "pdc", "msisadrv", "vdrvroot", "intelpep", "amdpep", "intelide", "pciide", "atapi", "ataport",
        "disk", "partmgr", "volmgr", "volmgrx", "volume", "mountmgr", "classpnp", "storport", "storahci", "stornvme", "msahci",
        "nvraid", "spaceport", "storvsc", "ehstorclass", "fvevol", "volsnap", "iorate", "rdyboost", "ntfs", "refs", "fastfat", "exfat",
        "fltmgr", "fileinfo", "wof", "cng", "ksecdd", "ksecpkg", "wdf01000", "wdfldr", "clfs", "tm", "ci", "msrpc",
        "kbdclass", "mouclass", "i8042prt", "kbdhid", "mouhid", "hidclass", "hidusb", "usbxhci", "usbhub3", "usbhub", "usbccgp", "ucx01000",
        "usbehci", "usbohci", "usbuhci", "usbport", "bootvid", "basicdisplay", "basicrender", "vgasave", "dxgkrnl",
        "rpcss", "rpceptmapper", "dcomlaunch", "lsm", "brokerinfrastructure", "power", "plugplay", "samss", "eventlog", "profsvc",
        "gpsvc", "usermanager", "systemeventsbroker", "coremessagingregistrar"};
    std::string n = Lower(name);
    for (const char* x : k) if (n == x) return true;
    return false;
}

// Важные компоненты Windows: система загрузится, но перестанут работать сеть, защита, обновления или планировщик.
inline bool IsImportantName(const std::string& name) {
    static const char* k[] = {"ndis", "tcpip", "afd", "nsi", "dhcp", "dnscache", "netprofm", "nlasvc", "lanmanworkstation", "schedule",
                              "winmgmt", "cryptsvc", "keyiso", "sense", "windefend", "wdboot", "wdfilter", "wdnisdrv", "msseccore",
                              "securityhealthservice", "bfe", "mpssvc", "wuauserv", "trustedinstaller", "bits", "audiosrv",
                              "audioendpointbuilder", "spooler", "cdrom", "themes", "wscsvc"};
    std::string n = Lower(name);
    for (const char* x : k) if (n == x) return true;
    return false;
}

// Группы загрузки, в которых сидят драйверы контроллеров и шин — без них Windows не видит системный диск (0x7B).
inline bool IsBootStorageGroup(const std::string& group) {
    std::string g = Lower(group);
    return g == "boot bus extender" || g == "system bus extender" || g == "scsi miniport" || g == "primary disk" || g == "scsi class" ||
           g == "boot file system" || g == "file system" || g == "filter" || g == "fsfilter infrastructure" || g == "core" || g == "early-launch";
}

// Уровень защиты от отключения: 0 — можно; 1 — можно после второго подтверждения; 2 — программа не отключает.
struct Protect { int level = 0; std::string why; };
inline Protect ProtectOf(const std::string& name, uint32_t start, uint32_t type, const std::string& group, bool microsoft) {
    Protect p;
    if (microsoft && IsCriticalName(name)) {
        p.level = 2;
        p.why = "Компонент Windows, без которого система не загрузится или в неё нельзя будет войти (диск, тома, шины, клавиатура, вход в систему, защита).";
        return p;
    }
    if (microsoft && (start <= 1) && IsDriverType(type)) {
        p.level = 2;
        p.why = "Драйвер Windows, загружаемый вместе с ядром (Boot/System). Его отключение обычно делает Windows незагружаемой.";
        return p;
    }
    if (!microsoft && IsDriverType(type) && start == 0 && IsBootStorageGroup(group)) {
        p.level = 1;
        p.why = "Сторонний драйвер, загружаемый вместе с ядром (контроллер диска, RAID, шифрование или фильтр томов). Если это драйвер системного диска, "
                "после отключения будет синий экран 0x7B — отключайте, только если уверены.";
        return p;
    }
    if (microsoft && IsImportantName(name)) {
        p.level = 1;
        p.why = "Важный компонент Windows: система загрузится, но перестанут работать сеть, защита, обновления, звук или печать.";
        return p;
    }
    if (microsoft && start == 2) {
        p.level = 1;
        p.why = "Служба Windows с автозапуском. Отключайте, только если знаете, зачем: от неё могут зависеть другие службы.";
    }
    return p;
}

// Стандартные фильтр-драйверы классов устройств Windows (UpperFilters / LowerFilters). Всё остальное — стороннее.
inline bool IsStandardFilter(const std::string& name) {
    static const char* k[] = {"partmgr", "ehstorclass", "volsnap", "fvevol", "iorate", "rdyboost", "kbdclass", "mouclass", "ksthunk",
                              "wudfrd", "wudfsensor", "storqosflt", "bthport", "vhdmp", "umbus", "hidbatt", "cmbatt", "ndisuio",
                              "wcifs", "volume", "disk", "mssmbios", "usbvideo"};
    std::string n = Lower(name);
    for (const char* x : k) if (n == x) return true;
    return false;
}

// Классы устройств, без фильтров которых не загрузится Windows или не будет работать ввод.
struct ClassInfo { const char* guid; const char* name; bool critical; };
inline const std::vector<ClassInfo>& KnownClasses() {
    static const std::vector<ClassInfo> v = {
        {"{4d36e967-e325-11ce-bfc1-08002be10318}", "Дисковые устройства", true},
        {"{71a27cdd-812a-11d0-bec7-08002be2092f}", "Тома", true},
        {"{4d36e97b-e325-11ce-bfc1-08002be10318}", "Контроллеры запоминающих устройств", true},
        {"{4d36e96a-e325-11ce-bfc1-08002be10318}", "Контроллеры IDE ATA/ATAPI", true},
        {"{4d36e97d-e325-11ce-bfc1-08002be10318}", "Системные устройства", true},
        {"{4d36e96b-e325-11ce-bfc1-08002be10318}", "Клавиатуры", true},
        {"{4d36e96f-e325-11ce-bfc1-08002be10318}", "Мыши и указывающие устройства", true},
        {"{745a17a0-74d3-11d0-b6fe-00a0c90f57da}", "Устройства HID", true},
        {"{36fc9e60-c465-11cf-8056-444553540000}", "Контроллеры USB", true},
        {"{4d36e965-e325-11ce-bfc1-08002be10318}", "DVD и CD-ROM", false},
        {"{4d36e972-e325-11ce-bfc1-08002be10318}", "Сетевые адаптеры", false},
        {"{4d36e968-e325-11ce-bfc1-08002be10318}", "Видеоадаптеры", false},
        {"{4d36e96c-e325-11ce-bfc1-08002be10318}", "Звук, видео и игровые устройства", false},
        {"{6bdd1fc6-810f-11d0-bec7-08002be2092f}", "Устройства обработки изображений", false},
        {"{ca3e7ab9-b4c3-4ae6-8251-579ef933890f}", "Камеры", false},
        {"{eec5ad98-8080-425f-922a-dabf3de3f69a}", "Переносные устройства", false},
    };
    return v;
}
inline const ClassInfo* FindClass(const std::string& guid) {
    std::string g = Lower(guid);
    for (const auto& c : KnownClasses()) if (g == c.guid) return &c;
    return nullptr;
}

// Значение REG_MULTI_SZ (UTF-8 строки) без пустых; удалить одно имя без учёта регистра.
inline std::vector<std::string> RemoveName(const std::vector<std::string>& v, const std::string& name) {
    std::vector<std::string> o;
    std::string n = Lower(name);
    for (const auto& s : v) if (!s.empty() && Lower(s) != n) o.push_back(s);
    return o;
}

// «@%SystemRoot%\system32\foo.dll,-123» → файл и номер строки. Возвращает false, если это не ссылка на ресурс.
inline bool ParseIndirect(const std::string& s, std::string& file, unsigned& id) {
    if (s.size() < 4 || s[0] != '@') return false;
    size_t c = s.rfind(',');
    if (c == std::string::npos || c + 1 >= s.size()) return false;
    std::string num = s.substr(c + 1);
    if (!num.empty() && num[0] == '-') num = num.substr(1);
    if (num.empty() || num.size() > 9) return false;
    for (char ch : num) if (!std::isdigit((unsigned char)ch)) return false;
    file = s.substr(1, c - 1);
    if (file.empty()) return false;
    id = (unsigned)std::stoul(num);
    return true;
}

// FILETIME (100 нс с 1601 г.) — «добавлено за последние days дней» относительно now.
inline bool IsRecent(uint64_t when, uint64_t now, int days) {
    if (!when || !now || days <= 0 || when > now + 864000000000ULL) return false;   // будущее (часы ПК сбиты) — не «новое»
    if (when >= now) return true;   // часы немного впереди — это «только что»
    return now - when <= (uint64_t)days * 864000000000ULL;
}

// Стандартный тип запуска служб Windows 10/11 (чистая установка). Только службы, у которых он одинаков в Windows 10
// и 11 и не зависит от редакции; остальные (BITS, UsoSvc, DoSvc …) не указаны — для них «стандарта» нет.
// «Оптимизаторы» и чистильщики отключают их — потом не работают сеть, звук, печать, поиск, обновления, магазин.
struct DefaultStart { const char* name; int start; bool delayed; };
inline const std::vector<DefaultStart>& DefaultStarts() {
    static const std::vector<DefaultStart> v = {
        // автоматически
        {"AudioEndpointBuilder", 2, false}, {"Audiosrv", 2, false}, {"BFE", 2, false}, {"BrokerInfrastructure", 2, false},
        {"CoreMessagingRegistrar", 2, false}, {"CryptSvc", 2, false}, {"DcomLaunch", 2, false}, {"Dhcp", 2, false}, {"DiagTrack", 2, false},
        {"Dnscache", 2, false}, {"DPS", 2, false}, {"DusmSvc", 2, false}, {"EventLog", 2, false}, {"EventSystem", 2, false}, {"FontCache", 2, false},
        {"gpsvc", 2, false}, {"iphlpsvc", 2, false}, {"LanmanServer", 2, false}, {"LanmanWorkstation", 2, false}, {"LSM", 2, false},
        {"mpssvc", 2, false}, {"nsi", 2, false}, {"Power", 2, false}, {"ProfSvc", 2, false}, {"RpcEptMapper", 2, false}, {"RpcSs", 2, false},
        {"SamSs", 2, false}, {"Schedule", 2, false}, {"SENS", 2, false}, {"ShellHWDetection", 2, false}, {"Spooler", 2, false},
        {"SysMain", 2, false}, {"SystemEventsBroker", 2, false}, {"Themes", 2, false}, {"TrkWks", 2, false}, {"UserManager", 2, false},
        {"Wcmsvc", 2, false}, {"Winmgmt", 2, false}, {"WlanSvc", 2, false}, {"WpnService", 2, false},
        // автоматически, отложенно
        {"CDPSvc", 2, true}, {"MapsBroker", 2, true}, {"sppsvc", 2, true}, {"wscsvc", 2, true}, {"WSearch", 2, true},
        // вручную (многие — по событию)
        {"AppIDSvc", 3, false}, {"Appinfo", 3, false}, {"AppXSvc", 3, false}, {"bthserv", 3, false}, {"camsvc", 3, false},
        {"DeviceAssociationService", 3, false}, {"DeviceInstall", 3, false}, {"dmwappushservice", 3, false}, {"DsmSvc", 3, false},
        {"Eaphost", 3, false}, {"EFS", 3, false}, {"fdPHost", 3, false}, {"FDResPub", 3, false}, {"hidserv", 3, false},
        {"InstallService", 3, false}, {"KeyIso", 3, false}, {"lfsvc", 3, false}, {"LicenseManager", 3, false}, {"lmhosts", 3, false},
        {"msiserver", 3, false}, {"Netman", 3, false}, {"netprofm", 3, false}, {"NetSetupSvc", 3, false}, {"PlugPlay", 3, false},
        {"seclogon", 3, false}, {"SSDPSRV", 3, false}, {"StateRepository", 3, false}, {"StorSvc", 3, false}, {"swprv", 3, false},
        {"TimeBrokerSvc", 3, false}, {"TokenBroker", 3, false}, {"TrustedInstaller", 3, false}, {"upnphost", 3, false},
        {"VaultSvc", 3, false}, {"vds", 3, false}, {"VSS", 3, false}, {"W32Time", 3, false}, {"WaaSMedicSvc", 3, false},
        {"WbioSrvc", 3, false}, {"WdiServiceHost", 3, false}, {"WdiSystemHost", 3, false}, {"Wecsvc", 3, false}, {"WerSvc", 3, false},
        {"WiaRpc", 3, false}, {"wlidsvc", 3, false}, {"WPDBusEnum", 3, false}, {"wuauserv", 3, false},
        // отключено
        {"AppVClient", 4, false}, {"NetTcpPortSharing", 4, false}, {"RemoteAccess", 4, false}, {"RemoteRegistry", 4, false},
        {"shpamsvc", 4, false}, {"ssh-agent", 4, false}, {"UevAgentService", 4, false},
    };
    return v;
}
// -1 — стандарт неизвестен.
inline int DefaultStartOf(const std::string& name, bool* delayed = nullptr) {
    std::string n = Lower(name);
    for (const auto& d : DefaultStarts())
        if (Lower(d.name) == n) { if (delayed) *delayed = d.delayed; return d.start; }
    return -1;
}

// Коды pnputil/SetupAPI при удалении и добавлении пакета драйвера (0xE000xxxx). Пустая строка — код не известен.
inline std::string SetupCodeText(uint32_t code) {
    switch (code) {
        case 0xE000023D: return "пакет используется устройствами (ERROR_INF_IN_USE_BY_DEVICES): сначала удалите устройство в диспетчере устройств или удалите пакет из офлайн-Windows (WinPE/WinRE)";
        case 0xE000023C: return "это не установленный сторонний INF (ERROR_NOT_AN_INSTALLED_OEM_INF)";
        case 5: return "отказано в доступе — запустите программу от имени администратора";
        case 2: return "пакет не найден";
    }
    return "";
}
// Пакет драйвера Microsoft (oem*.inf принтеров и устройств, входящих в Windows) — удалять не нужно.
inline bool IsMicrosoftPackage(const std::string& provider) { return IsMicrosoftCompany(provider); }

}  // namespace svc
}  // namespace wr
