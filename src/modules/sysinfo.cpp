// Сведения о системе: всё на родных API (реестр, SMBIOS, SetupAPI, iphlpapi, PDH загружается динамически).
#include "sysinfo.h"
#include "../win/offreg.h"
#include "../core/smbios.h"
#include "../core/edid.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <setupapi.h>
#include <winioctl.h>
#include <pdh.h>

#include <cctype>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "setupapi.lib")

namespace wr {

namespace {

using Rows = std::vector<std::pair<std::string, std::string>>;

bool EN() { return CurrentLang() == Lang::EN; }
std::string Bytes(unsigned long long b) { return fmtBytes(b, EN()); }

std::string RegS(HKEY k, const std::string& sub, const char* name) {
    RegVal v;
    if (!QueryVal(k, sub, name, v)) return "";
    if (v.type == REG_DWORD && v.data.size() >= 4) return std::to_string(*(const uint32_t*)v.data.data());
    return trim(RegText(v));
}
bool RegD(HKEY k, const std::string& sub, const char* name, uint32_t& out) {
    RegVal v;
    if (!QueryVal(k, sub, name, v) || v.type != REG_DWORD || v.data.size() < 4) return false;
    out = *(const uint32_t*)v.data.data();
    return true;
}
void Add(Rows& r, const std::string& k, const std::string& v) { if (!trim(v).empty()) r.push_back({k, v}); }

// ---- ОС: живой реестр или кусты офлайн-Windows -----------------------------------------------------------
struct OsKeys {
    HKEY soft = nullptr, sys = nullptr;
    std::string cs = "CurrentControlSet";
    ~OsKeys() { if (soft) RegCloseKey(soft); if (sys) RegCloseKey(sys); }
};
bool OpenOs(const Target& t, OsKeys& k) {
    if (t.online) {
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_READ, &k.soft);
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM", 0, KEY_READ, &k.sys);
        return k.soft != nullptr;
    }
    std::string err;
    for (const auto& h : ListHives(t, false)) {
        if (h.label != "SOFTWARE" && h.label != "SYSTEM") continue;
        if (!Hives().load(h, err)) continue;
        HKEY x = Hives().open(h.mount, KEY_READ);
        if (h.label == "SOFTWARE") k.soft = x; else k.sys = x;
    }
    uint32_t cur = 0;
    if (k.sys && RegD(k.sys, "Select", "Current", cur)) k.cs = fmt("ControlSet%03u", cur);
    return k.soft != nullptr;
}

std::string UnixTime(uint32_t t) {
    if (!t) return "";
    return FileTimeStr(((unsigned long long)t + 11644473600ULL) * 10000000ULL);
}

Section OsSection(const Target& t) {
    Section s;
    s.title = "Операционная система";
    OsKeys k;
    if (!t.valid || !OpenOs(t, k)) { s.rows.push_back({"Состояние", "реестр выбранной Windows недоступен"}); return s; }
    const std::string cv = "Microsoft\\Windows NT\\CurrentVersion";
    std::string name = RegS(k.soft, cv, "ProductName"), build = RegS(k.soft, cv, "CurrentBuild"), ubr = RegS(k.soft, cv, "UBR");
    if (atoi(build.c_str()) >= 22000 && name.find("Windows 10") != std::string::npos) name.replace(name.find("Windows 10"), 10, "Windows 11");
    Add(s.rows, "Выбранная Windows", t.label + (t.online ? "" : (EN() ? " (offline)" : " (офлайн)")));
    Add(s.rows, "Название", name);
    Add(s.rows, "Редакция", RegS(k.soft, cv, "EditionID"));
    std::string ver = RegS(k.soft, cv, "DisplayVersion");
    if (ver.empty()) ver = RegS(k.soft, cv, "ReleaseId");
    Add(s.rows, "Версия", ver);
    Add(s.rows, "Сборка", build + (ubr.empty() ? "" : "." + ubr));
    uint32_t inst = 0;
    if (RegD(k.soft, cv, "InstallDate", inst)) Add(s.rows, "Дата установки", UnixTime(inst));
    Add(s.rows, "Владелец", RegS(k.soft, cv, "RegisteredOwner"));
    Add(s.rows, "Организация", RegS(k.soft, cv, "RegisteredOrganization"));
    Add(s.rows, "Код продукта (Product ID)", RegS(k.soft, cv, "ProductId"));
    Add(s.rows, "Папка Windows", t.winDir);
    if (k.sys) {
        Add(s.rows, "Имя компьютера", RegS(k.sys, k.cs + "\\Control\\ComputerName\\ComputerName", "ComputerName"));
        RegVal sd;
        if (QueryVal(k.sys, k.cs + "\\Control\\Windows", "ShutdownTime", sd) && sd.data.size() >= 8)
            Add(s.rows, "Последнее завершение работы", FileTimeStr(*(const unsigned long long*)sd.data.data()));
    }
    return s;
}

// ---- ключ продукта OEM в прошивке (ACPI MSDM) ---------------------------------------------------------------
std::string OemKey() {
    const DWORD acpi = 0x41435049, msdm = 0x4D44534D;   // 'ACPI', 'MSDM'
    UINT n = GetSystemFirmwareTable(acpi, msdm, nullptr, 0);
    if (n < 56 + 29) return "";
    std::vector<uint8_t> b(n);
    if (GetSystemFirmwareTable(acpi, msdm, b.data(), n) < 56 + 29) return "";
    std::string key((const char*)b.data() + 56, 29);
    for (char c : key) if (!(isalnum((unsigned char)c) || c == '-')) return "";
    return key;
}

// ---- прошивка, Secure Boot, TPM ---------------------------------------------------------------------------
int FwType() {
    typedef BOOL(WINAPI * P)(DWORD*);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    P f = k ? (P)(void*)GetProcAddress(k, "GetFirmwareType") : nullptr;
    DWORD v = 0;
    return f && f(&v) ? (int)v : 0;
}
std::string TpmText() {
    HMODULE m = LoadLibraryW(L"tbs.dll");
    if (!m) return "tbs.dll недоступна";
    struct Info { UINT32 structVersion, tpmVersion, tpmInterfaceType, tpmImpRevision; };
    typedef UINT32(WINAPI * P)(UINT32, PVOID);
    P f = (P)(void*)GetProcAddress(m, "Tbsi_GetDeviceInfo");
    std::string r = "неизвестно";
    if (f) {
        Info i{};
        UINT32 rc = f(sizeof i, &i);
        r = rc == 0 ? (i.tpmVersion == 2 ? "TPM 2.0" : i.tpmVersion == 1 ? "TPM 1.2" : "есть") : "не найден";
    }
    FreeLibrary(m);
    return r;
}

// ---- процессор -------------------------------------------------------------------------------------------
Section CpuSection(const SmbInfo& sm) {
    Section s;
    s.title = "Процессор";
    const std::string cp = "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    Add(s.rows, "Модель", RegS(HKEY_LOCAL_MACHINE, cp, "ProcessorNameString"));
    Add(s.rows, "Производитель", RegS(HKEY_LOCAL_MACHINE, cp, "VendorIdentifier"));
    Add(s.rows, "Идентификатор", RegS(HKEY_LOCAL_MACHINE, cp, "Identifier"));
    DWORD sz = 0;
    GetLogicalProcessorInformation(nullptr, &sz);
    std::vector<uint8_t> buf(sz ? sz : 1);
    int cores = 0, logical = 0;
    unsigned long long l1 = 0, l2 = 0, l3 = 0;
    if (sz && GetLogicalProcessorInformation((SYSTEM_LOGICAL_PROCESSOR_INFORMATION*)buf.data(), &sz)) {
        auto* p = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION*)buf.data();
        size_t n = sz / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
        for (size_t i = 0; i < n; ++i) {
            if (p[i].Relationship == RelationProcessorCore) {
                ++cores;
                for (ULONG_PTR m = p[i].ProcessorMask; m; m &= m - 1) ++logical;
            } else if (p[i].Relationship == RelationCache) {
                if (p[i].Cache.Level == 1) l1 += p[i].Cache.Size;
                else if (p[i].Cache.Level == 2) l2 += p[i].Cache.Size;
                else if (p[i].Cache.Level == 3) l3 += p[i].Cache.Size;
            }
        }
    }
    if (cores) Add(s.rows, "Ядра / потоки", fmt("%d / %d", cores, logical));
    uint32_t mhz = 0;
    if (RegD(HKEY_LOCAL_MACHINE, cp, "~MHz", mhz)) Add(s.rows, "Частота (по данным Windows)", fmt(EN() ? "%u MHz" : "%u МГц", mhz));
    if (sm.cpuMaxMHz) Add(s.rows, "Максимальная частота (SMBIOS)", fmt(EN() ? "%u MHz" : "%u МГц", sm.cpuMaxMHz));
    Add(s.rows, "Гнездо (сокет)", sm.cpuSocket);
    if (l1 || l2 || l3) Add(s.rows, "Кэш L1 / L2 / L3", Bytes(l1) + " / " + Bytes(l2) + " / " + Bytes(l3));
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    const char* arch = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x64" : si.wProcessorArchitecture == 12 ? "ARM64" : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "x86" : "?";
    Add(s.rows, "Архитектура", arch);
    return s;
}

Section BoardSection(const SmbInfo& sm) {
    Section s;
    s.title = "Плата и BIOS";
    if (!sm.ok) { s.rows.push_back({"SMBIOS", "недоступен"}); }
    Add(s.rows, "Материнская плата", trim(sm.boardMfr + " " + sm.boardProduct));
    Add(s.rows, "Серийный номер платы", sm.boardSerial);
    Add(s.rows, "BIOS / UEFI", trim(sm.biosVendor + " " + sm.biosVersion));
    Add(s.rows, "Дата BIOS", sm.biosDate);
    if (sm.ok) Add(s.rows, "Версия SMBIOS", fmt("%u.%u", sm.verMajor, sm.verMinor));
    int fw = FwType();
    Add(s.rows, "Режим загрузки", fw == 2 ? "UEFI" : fw == 1 ? "Legacy BIOS" : "?");
    DWORD sb = 0;
    Add(s.rows, "Secure Boot", RegDword(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", "UEFISecureBootEnabled", sb)
                                   ? (sb ? "включён" : "выключен") : "нет данных (Legacy или не поддерживается)");
    Add(s.rows, "TPM", TpmText());
    return s;
}

Section MemSection(const SmbInfo& sm) {
    Section s;
    s.title = "Память";
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        Add(s.rows, "Всего (видит Windows)", Bytes(ms.ullTotalPhys));
        Add(s.rows, "Свободно", Bytes(ms.ullAvailPhys) + fmt(EN() ? " (%lu%% in use)" : " (%lu%% занято)", (unsigned long)ms.dwMemoryLoad));
    }
    unsigned used = 0;
    for (const auto& m : sm.mem) if (m.present) ++used;
    if (sm.memSlots) Add(s.rows, "Слоты", fmt(EN() ? "%u, used %u, free %u" : "%u, занято %u, свободно %u", sm.memSlots, used, sm.memSlots > used ? sm.memSlots - used : 0));
    if (sm.maxCapKB) Add(s.rows, "Максимум, поддерживаемый платой", Bytes(sm.maxCapKB * 1024ULL));
    for (const auto& m : sm.mem) {
        std::string slot = m.locator.empty() ? m.bank : m.locator;
        if (!m.present) { s.rows.push_back({"Слот " + slot, "пусто"}); continue; }
        std::string v = Bytes(m.sizeMB * 1024ULL * 1024ULL) + " " + smbMemTypeName(m.type);
        unsigned sp = m.configSpeed ? m.configSpeed : m.speed;
        if (sp) v += fmt(EN() ? " %u MT/s" : " %u МТ/с", sp);
        if (!m.manufacturer.empty()) v += ", " + m.manufacturer;
        if (!m.part.empty()) v += ", " + m.part;
        if (!m.serial.empty()) v += (EN() ? ", s/n " : ", с/н ") + m.serial;
        s.rows.push_back({"Слот " + slot, v});
    }
    return s;
}

// ---- видео: класс драйверов дисплея (работает и без запущенного рабочего стола) --------------------------------
Section VideoSection() {
    Section s;
    s.title = "Видео";
    const std::string cls = "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, W(cls).c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        std::vector<std::string> subs;
        EnumSubKeys(k, subs);
        int n = 0;
        for (const auto& sk : subs) {
            if (sk.size() != 4 || !isdigit((unsigned char)sk[0])) continue;
            std::string desc = RegS(k, sk, "DriverDesc");
            if (desc.empty()) continue;
            ++n;
            std::string v = desc;
            RegVal mem;
            unsigned long long vram = 0;
            if (QueryVal(k, sk, "HardwareInformation.qwMemorySize", mem) && mem.data.size() >= 8) vram = *(const unsigned long long*)mem.data.data();
            else if (QueryVal(k, sk, "HardwareInformation.MemorySize", mem) && mem.data.size() >= 4) vram = *(const uint32_t*)mem.data.data();
            if (vram) v += ", " + Bytes(vram);
            s.rows.push_back({fmt(EN() ? "Adapter %d" : "Адаптер %d", n), v});
            std::string drv = RegS(k, sk, "DriverVersion"), date = RegS(k, sk, "DriverDate"), prov = RegS(k, sk, "ProviderName");
            if (!drv.empty()) s.rows.push_back({"   драйвер", trim(prov + " " + drv + (date.empty() ? "" : " (" + date + ")"))});
        }
        RegCloseKey(k);
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm))
        Add(s.rows, "Текущий режим экрана", fmt(EN() ? "%lu × %lu, %lu Hz, %lu bit" : "%lu × %lu, %lu Гц, %lu бит", (unsigned long)dm.dmPelsWidth,
                                                (unsigned long)dm.dmPelsHeight, (unsigned long)dm.dmDisplayFrequency, (unsigned long)dm.dmBitsPerPel));
    if (s.rows.empty()) s.rows.push_back({"Видео", "сведения недоступны"});
    return s;
}

// ---- мониторы: EDID из реестра (все, что подключались) ----------------------------------------------------
Section MonitorSection() {
    Section s;
    s.title = "Мониторы";
    HKEY d = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\DISPLAY", 0, KEY_READ, &d) != ERROR_SUCCESS) {
        s.rows.push_back({"Мониторы", "сведения недоступны"});
        return s;
    }
    std::vector<std::string> models;
    EnumSubKeys(d, models);
    std::vector<std::string> seen;
    int n = 0;
    for (const auto& m : models) {
        HKEY mk = nullptr;
        if (RegOpenKeyExW(d, W(m).c_str(), 0, KEY_READ, &mk) != ERROR_SUCCESS) continue;
        std::vector<std::string> inst;
        EnumSubKeys(mk, inst);
        for (const auto& i : inst) {
            RegVal ev;
            if (!QueryVal(mk, i + "\\Device Parameters", "EDID", ev)) continue;
            EdidInfo e = parseEdid(ev.data);
            if (!e.ok) continue;
            std::string id = e.mfr + e.name + e.serial;
            if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
            seen.push_back(id);
            if (++n > 8) break;
            std::string v = (e.name.empty() ? e.mfr + fmt(" %04X", e.product) : e.name) + " (" + e.mfr + ")";
            if (e.diagonalIn > 0) v += fmt(EN() ? ", %.1f\"" : ", %.1f″", e.diagonalIn);
            if (e.hRes) v += fmt(", %u × %u", e.hRes, e.vRes);
            if (e.year) v += fmt(EN() ? ", made %u" : ", выпуск %u", e.year);
            if (!e.serial.empty()) v += (EN() ? ", s/n " : ", с/н ") + e.serial;
            s.rows.push_back({fmt(EN() ? "Monitor %d" : "Монитор %d", n), v});
        }
        RegCloseKey(mk);
    }
    RegCloseKey(d);
    if (s.rows.empty()) s.rows.push_back({"Мониторы", "данных EDID нет"});
    else s.notes.push_back("Показаны все мониторы, которые подключались к этому компьютеру (по записям EDID в реестре).");
    return s;
}

// ---- диски и тома -----------------------------------------------------------------------------------------
Section DiskSection(const std::vector<DiskInfo>& disks) {
    Section s;
    s.title = "Диски";
    for (const auto& d : disks) {
        std::string v = d.model + " — " + Bytes(d.size);
        if (!d.bus.empty()) v += ", " + d.bus;
        if (!d.media.empty()) v += ", " + d.media;
        if (!d.partStyle.empty()) v += ", " + d.partStyle;
        s.rows.push_back({fmt(EN() ? "Disk %d" : "Диск %d", d.number), v});
        std::string h = d.health;
        if (d.temp >= 0) h += fmt(EN() ? ", %d °C" : ", %d °C", d.temp);
        if (d.wear >= 0) h += fmt(EN() ? ", wear %d%%" : ", износ %d%%", d.wear);
        if (d.powerOnHours >= 0) h += fmt(EN() ? ", %lld h powered on" : ", наработка %lld ч", d.powerOnHours);
        if (d.readErr > 0 || d.writeErr > 0) h += fmt(EN() ? ", errors R=%lld W=%lld" : ", ошибки R=%lld W=%lld", d.readErr < 0 ? 0 : d.readErr, d.writeErr < 0 ? 0 : d.writeErr);
        s.rows.push_back({"   состояние", h});
        if (!d.serial.empty()) s.rows.push_back({"   серийный номер", d.serial});
        if (!d.note.empty()) s.rows.push_back({"   примечание", d.note});
    }
    if (s.rows.empty()) s.rows.push_back({"Диски", "не найдены (нет драйвера контроллера?)"});
    return s;
}

Section VolumeSection() {
    Section s;
    s.title = "Тома";
    wchar_t buf[512];
    DWORD n = GetLogicalDriveStringsW(511, buf);
    for (const wchar_t* p = buf; n && *p; p += wcslen(p) + 1) {
        UINT ty = GetDriveTypeW(p);
        if (ty != DRIVE_FIXED && ty != DRIVE_REMOVABLE) continue;
        wchar_t label[MAX_PATH + 1] = L"", fs[64] = L"";
        GetVolumeInformationW(p, label, MAX_PATH, nullptr, nullptr, nullptr, fs, 63);
        ULARGE_INTEGER fr{}, tot{};
        std::string v = (U(fs).empty() ? std::string("?") : U(fs));
        if (GetDiskFreeSpaceExW(p, &fr, &tot, nullptr) && tot.QuadPart)
            v += ", " + Bytes(tot.QuadPart) + (EN() ? ", free " : ", свободно ") + Bytes(fr.QuadPart) + fmt(" (%llu%%)", fr.QuadPart * 100 / tot.QuadPart);
        if (label[0]) v += ", «" + U(label) + "»";
        if (ty == DRIVE_REMOVABLE) v += EN() ? ", removable" : ", съёмный";
        s.rows.push_back({U(p), v});
    }
    if (s.rows.empty()) s.rows.push_back({"Тома", "не найдены"});
    return s;
}

// ---- сеть ---------------------------------------------------------------------------------------------------
std::string Ip(const sockaddr* sa) {
    if (!sa) return "";
    char b[64] = "";
    if (sa->sa_family == AF_INET) InetNtopA(AF_INET, (void*)&((const sockaddr_in*)sa)->sin_addr, b, sizeof b);
    else if (sa->sa_family == AF_INET6) InetNtopA(AF_INET6, (void*)&((const sockaddr_in6*)sa)->sin6_addr, b, sizeof b);
    return b;
}
Section NetSection() {
    Section s;
    s.title = "Сеть";
    ULONG sz = 32768;
    std::vector<uint8_t> buf(sz);
    ULONG fl = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST;
    ULONG rc = GetAdaptersAddresses(AF_UNSPEC, fl, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &sz);
    if (rc == ERROR_BUFFER_OVERFLOW) { buf.resize(sz); rc = GetAdaptersAddresses(AF_UNSPEC, fl, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &sz); }
    if (rc != NO_ERROR) { s.rows.push_back({"Сеть", "GetAdaptersAddresses: " + ErrMsg(rc)}); return s; }
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) continue;
        bool up = a->OperStatus == IfOperStatusUp;
        std::string v = U(a->Description) + (up ? (EN() ? " — connected" : " — подключён") : (EN() ? " — not connected" : " — не подключён"));
        if (up && a->TransmitLinkSpeed && a->TransmitLinkSpeed != (ULONG64)-1) v += fmt(EN() ? ", %llu Mbit/s" : ", %llu Мбит/с", (unsigned long long)(a->TransmitLinkSpeed / 1000000ULL));
        s.rows.push_back({U(a->FriendlyName), v});
        if (a->PhysicalAddressLength) {
            std::string mac;
            for (ULONG i = 0; i < a->PhysicalAddressLength; ++i) mac += fmt(i ? "-%02X" : "%02X", a->PhysicalAddress[i]);
            s.rows.push_back({"   MAC", mac});
        }
        std::string ips;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) { std::string x = Ip(u->Address.lpSockaddr); if (!x.empty()) ips += (ips.empty() ? "" : ", ") + x; }
        if (!ips.empty()) s.rows.push_back({"   IP", ips});
        std::string gw;
        for (auto* g = a->FirstGatewayAddress; g; g = g->Next) { std::string x = Ip(g->Address.lpSockaddr); if (!x.empty()) gw += (gw.empty() ? "" : ", ") + x; }
        if (!gw.empty()) s.rows.push_back({"   шлюз", gw});
        std::string dns;
        for (auto* d = a->FirstDnsServerAddress; d; d = d->Next) { std::string x = Ip(d->Address.lpSockaddr); if (!x.empty()) dns += (dns.empty() ? "" : ", ") + x; }
        if (!dns.empty()) s.rows.push_back({"   DNS", dns});
        if (a->Flags & IP_ADAPTER_DHCP_ENABLED) s.rows.push_back({"   DHCP", EN() ? "yes" : "да"});
    }
    if (s.rows.empty()) s.rows.push_back({"Сеть", "адаптеры не найдены (нет драйвера или не выполнен wpeinit)"});
    return s;
}

// ---- батарея: IOCTL_BATTERY_* (структуры объявлены здесь, чтобы не зависеть от заголовка batclass.h) ---------------
const GUID kBatteryGuid = {0x72631e54, 0x78a4, 0x11d0, {0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a}};
const DWORD kIoctlBatTag = 0x00294040, kIoctlBatInfo = 0x00294044;   // CTL_CODE(FILE_DEVICE_BATTERY, 0x10/0x11, METHOD_BUFFERED, FILE_READ_ACCESS)
struct BatQuery { ULONG tag; int level; LONG atRate; };
struct BatInfo { ULONG caps; UCHAR tech; UCHAR res[3]; UCHAR chem[4]; ULONG designed, fullCharged, alert1, alert2, critBias, cycles; };

Section BatterySection() {
    Section s;
    s.title = "Батарея";
    SYSTEM_POWER_STATUS ps{};
    bool havePs = GetSystemPowerStatus(&ps) != 0;
    if (havePs && ps.BatteryFlag == 128) { s.rows.push_back({"Батарея", EN() ? "none (desktop or the battery is removed)" : "нет (настольный ПК или батарея снята)"}); return s; }
    if (havePs) {
        Add(s.rows, "Питание", ps.ACLineStatus == 1 ? (EN() ? "from mains" : "от сети") : ps.ACLineStatus == 0 ? (EN() ? "on battery" : "от батареи") : "?");
        if (ps.BatteryLifePercent <= 100) Add(s.rows, "Заряд", fmt("%u%%", (unsigned)ps.BatteryLifePercent));
    }
    HDEVINFO h = SetupDiGetClassDevsW(&kBatteryGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (h == INVALID_HANDLE_VALUE) return s;
    for (DWORD i = 0; i < 4; ++i) {
        SP_DEVICE_INTERFACE_DATA did{};
        did.cbSize = sizeof did;
        if (!SetupDiEnumDeviceInterfaces(h, nullptr, &kBatteryGuid, i, &did)) break;
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(h, &did, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::vector<uint8_t> db(need);
        auto* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)db.data();
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(h, &did, det, need, nullptr, nullptr)) continue;
        HANDLE b = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (b == INVALID_HANDLE_VALUE) continue;
        ULONG wait = 0, tag = 0;
        DWORD got = 0;
        if (DeviceIoControl(b, kIoctlBatTag, &wait, sizeof wait, &tag, sizeof tag, &got, nullptr) && tag) {
            BatQuery q{};
            q.tag = tag;
            q.level = 0;   // BatteryInformation
            BatInfo bi{};
            if (DeviceIoControl(b, kIoctlBatInfo, &q, sizeof q, &bi, sizeof bi, &got, nullptr)) {
                std::string pre = i ? fmt(EN() ? "Battery %lu: " : "Батарея %lu: ", (unsigned long)(i + 1)) : std::string();
                if (bi.designed && bi.designed != 0xFFFFFFFF) Add(s.rows, pre + "Ёмкость по паспорту", fmt(EN() ? "%lu mWh" : "%lu мВт·ч", (unsigned long)bi.designed));
                if (bi.fullCharged && bi.fullCharged != 0xFFFFFFFF) Add(s.rows, pre + "Ёмкость сейчас (полный заряд)", fmt(EN() ? "%lu mWh" : "%lu мВт·ч", (unsigned long)bi.fullCharged));
                if (bi.designed && bi.fullCharged && bi.designed != 0xFFFFFFFF && bi.fullCharged != 0xFFFFFFFF) {
                    long wear = 100 - (long)((unsigned long long)bi.fullCharged * 100 / bi.designed);
                    Add(s.rows, pre + "Износ", fmt("%ld%%", wear < 0 ? 0 : wear) + (wear >= 40 ? (EN() ? " — consider replacing" : " — стоит заменить") : ""));
                }
                if (bi.cycles) Add(s.rows, pre + "Циклов заряда", std::to_string(bi.cycles));
                std::string chem((const char*)bi.chem, 4);
                Add(s.rows, pre + "Химия", trim(chem));
            }
        }
        CloseHandle(b);
    }
    SetupDiDestroyDeviceInfoList(h);
    return s;
}

// ---- датчики: термозоны ACPI через счётчики производительности (pdh.dll загружается динамически) --------------
std::vector<std::pair<std::string, double>> ThermalZones() {
    std::vector<std::pair<std::string, double>> out;
    HMODULE m = LoadLibraryW(L"pdh.dll");
    if (!m) return out;
    typedef LONG(WINAPI * Open_t)(LPCWSTR, DWORD_PTR, HANDLE*);
    typedef LONG(WINAPI * Add_t)(HANDLE, LPCWSTR, DWORD_PTR, HANDLE*);
    typedef LONG(WINAPI * Collect_t)(HANDLE);
    typedef LONG(WINAPI * Array_t)(HANDLE, DWORD, LPDWORD, LPDWORD, void*);
    typedef LONG(WINAPI * Close_t)(HANDLE);
    auto open = (Open_t)(void*)GetProcAddress(m, "PdhOpenQueryW");
    auto add = (Add_t)(void*)GetProcAddress(m, "PdhAddEnglishCounterW");
    auto collect = (Collect_t)(void*)GetProcAddress(m, "PdhCollectQueryData");
    auto arr = (Array_t)(void*)GetProcAddress(m, "PdhGetFormattedCounterArrayW");
    auto close = (Close_t)(void*)GetProcAddress(m, "PdhCloseQuery");
    HANDLE q = nullptr, c = nullptr;
    if (open && add && collect && arr && close && open(nullptr, 0, &q) == 0) {
        if (add(q, L"\\Thermal Zone Information(*)\\Temperature", 0, &c) == 0 && collect(q) == 0) {
            DWORD size = 0, count = 0;
            arr(c, PDH_FMT_DOUBLE, &size, &count, nullptr);
            if (size) {
                std::vector<uint8_t> b(size);
                if (arr(c, PDH_FMT_DOUBLE, &size, &count, b.data()) == 0) {
                    auto* it = (PDH_FMT_COUNTERVALUE_ITEM_W*)b.data();
                    for (DWORD i = 0; i < count; ++i) {
                        if (it[i].FmtValue.CStatus != 0) continue;
                        double cel = it[i].FmtValue.doubleValue - 273.15;   // счётчик — в кельвинах
                        if (cel > 1 && cel < 125) out.push_back({it[i].szName ? U(it[i].szName) : std::string("?"), cel});
                    }
                }
            }
        }
        close(q);
    }
    FreeLibrary(m);
    return out;
}

Section SensorsFrom(const std::vector<DiskInfo>& disks) {
    Section s;
    s.title = "Датчики";
    for (const auto& d : disks)
        if (d.temp >= 0) s.rows.push_back({(EN() ? "Disk " : "Диск ") + std::to_string(d.number) + " (" + d.model + ")",
                                           fmt("%d °C", d.temp) + (d.temp >= 70 ? (EN() ? " — hot, check cooling" : " — горячо, проверьте охлаждение") : "")});
    auto tz = ThermalZones();
    for (const auto& z : tz) {
        std::string nm = z.first;
        size_t p = nm.rfind('\\');
        if (p != std::string::npos) nm = nm.substr(p + 1);
        s.rows.push_back({(EN() ? "ACPI thermal zone " : "Термозона ACPI ") + nm, fmt("%.0f °C", z.second) + (z.second >= 90 ? (EN() ? " — overheating" : " — перегрев") : "")});
    }
    if (s.rows.empty()) s.rows.push_back({"Датчики", "температура недоступна (диски не сообщают, термозоны ACPI нет)"});
    s.notes.push_back("Температура дисков — по SMART/NVMe. Термозона ACPI — датчик платы (обычно около процессора); точную температуру ядер и видеокарты показывают программы производителя.");
    return s;
}

}  // namespace

Section SysInfoSensors() { return SensorsFrom(CollectDisks()); }

std::vector<Section> SysInfoCollect(const Target& t) {
    std::vector<Section> v;
    std::vector<uint8_t> blob;
    SmbInfo sm;
    if (GetSmbiosBlob(blob)) sm = parseSmbios(blob.data(), blob.size());
    std::vector<DiskInfo> disks = CollectDisks();
    const Env& e = GetEnv();

    Section sum;
    sum.title = "Сводка";
    Add(sum.rows, "Компьютер", trim(sm.sysMfr + " " + sm.sysProduct));
    Add(sum.rows, "Семейство / SKU", trim(sm.sysFamily + (sm.sysSku.empty() ? "" : " / " + sm.sysSku)));
    if (sm.chassis) Add(sum.rows, "Тип корпуса", smbChassisName(sm.chassis));
    Add(sum.rows, "Серийный номер", sm.sysSerial);
    Add(sum.rows, "UUID", sm.sysUuid);
    Add(sum.rows, "Процессор", RegS(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString"));
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) Add(sum.rows, "Память", Bytes(ms.ullTotalPhys));
    unsigned long long dsum = 0;
    for (const auto& d : disks) dsum += d.size;
    if (!disks.empty()) Add(sum.rows, "Диски", fmt("%zu, ", disks.size()) + Bytes(dsum));
    Add(sum.rows, "Среда запуска", e.osName + " " + e.arch + (e.isWinPE ? (e.isWinRE ? " (WinRE)" : " (WinPE)") : ""));
    std::string key = OemKey();
    if (!key.empty()) Add(sum.rows, "Ключ Windows в прошивке (OEM)", key);
    v.push_back(sum);

    v.push_back(OsSection(t));
    v.push_back(CpuSection(sm));
    v.push_back(BoardSection(sm));
    v.push_back(MemSection(sm));
    v.push_back(VideoSection());
    v.push_back(MonitorSection());
    v.push_back(DiskSection(disks));
    v.push_back(VolumeSection());
    v.push_back(NetSection());
    v.push_back(BatterySection());
    v.push_back(SensorsFrom(disks));
    return v;
}

std::string SysInfoText(const std::vector<Section>& v) {
    std::string o;
    for (const auto& s : v) {
        o += "=== " + Tr(s.title) + " ===\r\n";
        for (const auto& r : s.rows) o += Tr(r.first) + ": " + Tr(r.second) + "\r\n";
        for (const auto& n : s.notes) o += "  * " + Tr(n) + "\r\n";
        o += "\r\n";
    }
    return o;
}

std::string SysInfoHtml(const std::vector<Section>& v, const std::string& subtitle) {
    std::string h = "<!DOCTYPE html><html lang=\"" + std::string(EN() ? "en" : "ru") + "\"><head><meta charset=\"utf-8\"><title>" + htmlEscape(Tr("Сведения о системе")) +
                    "</title><style>body{font-family:Segoe UI,Arial,sans-serif;margin:24px;color:#1d2630}h1{font-size:22px;margin:0}p.m{color:#5b6672;margin:4px 0 18px}"
                    "h2{font-size:16px;margin:22px 0 6px;color:#1a67d2}table{border-collapse:collapse;width:100%;max-width:1100px}"
                    "td{border-bottom:1px solid #e3e7ec;padding:5px 8px;vertical-align:top}td.k{width:32%;color:#4a5562}p.n{color:#6b7580;font-size:12px}</style></head><body>";
    h += "<h1>" + htmlEscape(Tr("Сведения о системе")) + "</h1><p class='m'>" + htmlEscape(subtitle) + "</p>";
    for (const auto& s : v) {
        h += "<h2>" + htmlEscape(Tr(s.title)) + "</h2><table>";
        for (const auto& r : s.rows) h += "<tr><td class='k'>" + htmlEscape(Tr(r.first)) + "</td><td>" + htmlEscape(Tr(r.second)) + "</td></tr>";
        h += "</table>";
        for (const auto& n : s.notes) h += "<p class='n'>" + htmlEscape(Tr(n)) + "</p>";
    }
    h += "</body></html>";
    return h;
}

}  // namespace wr
