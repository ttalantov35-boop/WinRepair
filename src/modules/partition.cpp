// Менеджер разделов: листинг через Windows API, изменения — скриптами diskpart. Все операции необратимы.
#include "partition.h"
#include "../win/offreg.h"   // AuditChange
#include "../core/ptable_backup.h"

#include <winioctl.h>
#include <algorithm>
#include <cstring>

namespace wr {

namespace {

// ---- типы разделов (для показа) -------------------------------------------------------------
// Сравнение GUID типа раздела GPT с известными (memcmp, без ole32/StringFromGUID2).
std::string GptTypeName(const GUID& g) {
    static const GUID kEfi  = {0xC12A7328, 0xF81F, 0x11D2, {0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B}};
    static const GUID kMsr  = {0xE3C9E316, 0x0B5C, 0x4DB8, {0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE}};
    static const GUID kData = {0xEBD0A0A2, 0xB9E5, 0x4433, {0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7}};
    static const GUID kWinRE= {0xDE94BBA4, 0x06D1, 0x4D40, {0xA1, 0x6A, 0xBF, 0xD5, 0x01, 0x79, 0xD6, 0xAC}};
    static const GUID kSpace= {0xE75CAF8F, 0xF680, 0x4CEE, {0xAF, 0xA3, 0xB0, 0x01, 0xE5, 0x6E, 0xFC, 0x2D}};
    if (!memcmp(&g, &kEfi, sizeof(GUID))) return "EFI (ESP)";
    if (!memcmp(&g, &kMsr, sizeof(GUID))) return "MSR";
    if (!memcmp(&g, &kData, sizeof(GUID))) return "Основной (данные)";
    if (!memcmp(&g, &kWinRE, sizeof(GUID))) return "Восстановление (WinRE)";
    if (!memcmp(&g, &kSpace, sizeof(GUID))) return "Storage Spaces";
    return "GPT-раздел";
}
std::string MbrTypeName(unsigned char t, bool active) {
    std::string n;
    switch (t) {
        case 0x07: n = "NTFS/exFAT"; break;
        case 0x0B: case 0x0C: n = "FAT32"; break;
        case 0x06: case 0x0E: n = "FAT16"; break;
        case 0x01: n = "FAT12"; break;
        case 0x27: n = "Восстановление"; break;
        case 0xEE: n = "GPT (защитный)"; break;
        case 0xEF: n = "EFI (ESP)"; break;
        case 0x83: n = "Linux"; break;
        case 0x82: n = "Linux swap"; break;
        case 0x17: case 0x1B: case 0x1C: n = "скрытый"; break;
        default: n = fmt("тип 0x%02X", t); break;
    }
    if (active) n += ", активный";
    return n;
}

// ---- тома (буква/ФС/метка/свободно) и их смещение на диске -----------------------------------
struct VolInfo { char letter; int disk; unsigned long long offset; std::string fs, label; unsigned long long freeBytes, total; };

bool VolExtent(char letter, int& disk, unsigned long long& offset) {
    std::wstring p = std::wstring(L"\\\\.\\") + (wchar_t)letter + L":";
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> b(1024, 0);
    DWORD ret = 0;
    bool ok = false;
    if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, b.data(), (DWORD)b.size(), &ret, nullptr)) {
        auto* e = (VOLUME_DISK_EXTENTS*)b.data();
        if (e->NumberOfDiskExtents >= 1) { disk = (int)e->Extents[0].DiskNumber; offset = (unsigned long long)e->Extents[0].StartingOffset.QuadPart; ok = true; }
    }
    CloseHandle(h);
    return ok;
}

std::vector<VolInfo> CollectVolumes() {
    std::vector<VolInfo> v;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        char L = (char)('A' + i);
        std::wstring root = std::wstring(1, (wchar_t)L) + L":\\";
        UINT dt = GetDriveTypeW(root.c_str());
        if (dt != DRIVE_FIXED && dt != DRIVE_REMOVABLE) continue;
        int disk = -1;
        unsigned long long off = 0;
        if (!VolExtent(L, disk, off)) continue;
        wchar_t label[128] = {0}, fsn[64] = {0};
        DWORD ser = 0, maxc = 0, fl = 0;
        GetVolumeInformationW(root.c_str(), label, 128, &ser, &maxc, &fl, fsn, 64);
        ULARGE_INTEGER fb{}, tb{}, tf{};
        GetDiskFreeSpaceExW(root.c_str(), &fb, &tb, &tf);
        v.push_back({L, disk, off, U(fsn), U(label), (unsigned long long)fb.QuadPart, (unsigned long long)tb.QuadPart});
    }
    return v;
}

// ---- запуск скрипта diskpart ----------------------------------------------------------------
// timeoutSec = 0 — без ограничения (полное форматирование большого диска идёт часами; прерывать его нельзя).
void RunDiskpart(Ctx& c, const std::string& title, const std::vector<std::string>& lines, int timeoutSec = 600) {
    std::string dir = c.sub("diskpart");  // с завершающим "\"
    std::string path = dir + "dp_script.txt";
    std::string script;
    for (const auto& l : lines) script += l + "\r\n";
    if (!WriteText(path, script, false)) { c.error("Не удалось записать скрипт diskpart."); return; }
    std::string cmd = "\"" + SysTool("diskpart.exe") + "\" /s \"" + path + "\"";
    ProcResult r = c.run(title, cmd, timeoutSec);
    DeleteFileW(W(path).c_str());
    std::string low = toLowerUtf8(r.output);
    bool bad = !r.started || r.exitCode != 0 || low.find("error") != std::string::npos || low.find("ошибк") != std::string::npos ||
               low.find("fail") != std::string::npos || low.find("не удал") != std::string::npos || low.find("отказ") != std::string::npos;
    if (bad) c.error(title + ": diskpart сообщил об ошибке (подробности в лог-файле, код " + std::to_string(r.exitCode) + ").");
    else c.ok(title + ": готово.");
}

std::string QuoteLabel(const std::string& s) {
    std::string t;
    for (char ch : s) if (ch != '"') t += ch;  // кавычки убираем
    return t;
}

}  // namespace

bool PartScan(std::vector<PartDisk>& out, std::string& err) {
    out.clear();
    std::vector<DiskInfo> disks = CollectDisks();
    if (disks.empty()) { err = "Физические диски не обнаружены (нет драйвера хранилища?)."; return false; }
    std::vector<VolInfo> vols = CollectVolumes();

    for (const auto& d : disks) {
        PartDisk pd;
        pd.number = d.number;
        pd.model = d.model;
        pd.serial = d.serial;
        pd.bus = d.bus;
        pd.media = d.media;
        pd.style = d.partStyle;
        pd.size = d.size;

        std::vector<uint8_t> lay;
        std::vector<PartItem> parts;
        if (GetDiskLayout(d.number, lay) && lay.size() >= sizeof(DRIVE_LAYOUT_INFORMATION_EX)) {
            auto* L = (DRIVE_LAYOUT_INFORMATION_EX*)lay.data();
            DWORD cnt = L->PartitionCount;
            size_t maxCnt = (lay.size() - offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry)) / sizeof(PARTITION_INFORMATION_EX);
            if (cnt > maxCnt) cnt = (DWORD)maxCnt;
            for (DWORD i = 0; i < cnt; ++i) {
                const PARTITION_INFORMATION_EX& p = L->PartitionEntry[i];
                if (p.PartitionLength.QuadPart <= 0) continue;
                if (p.PartitionStyle == PARTITION_STYLE_MBR && p.PartitionNumber == 0) continue;
                PartItem it;
                it.number = p.PartitionNumber;
                it.offset = (unsigned long long)p.StartingOffset.QuadPart;
                it.size = (unsigned long long)p.PartitionLength.QuadPart;
                if (p.PartitionStyle == PARTITION_STYLE_GPT) it.type = GptTypeName(p.Gpt.PartitionType);
                else if (p.PartitionStyle == PARTITION_STYLE_MBR) { it.active = p.Mbr.BootIndicator != 0; it.type = MbrTypeName(p.Mbr.PartitionType, it.active); }
                else it.type = "RAW";
                parts.push_back(it);
            }
        }

        // привязать буквы/ФС/метки/свободно по совпадению смещения
        for (auto& it : parts)
            for (const auto& v : vols)
                if (v.disk == d.number && v.offset == it.offset) { it.letter = v.letter; it.fs = v.fs; it.label = v.label; it.freeBytes = v.freeBytes; it.hasVol = true; break; }

        // вычислить свободные области (пробелы между разделами и в конце), порог 1 МиБ
        std::sort(parts.begin(), parts.end(), [](const PartItem& a, const PartItem& b) { return a.offset < b.offset; });
        const unsigned long long MiB = 1024ull * 1024;
        unsigned long long cursor = MiB;  // первый мегабайт — служебный
        std::vector<PartItem> items;
        for (const auto& it : parts) {
            if (it.offset > cursor && it.offset - cursor >= MiB) {
                PartItem f;
                f.free = true;
                f.offset = cursor;
                f.size = it.offset - cursor;
                f.type = "— свободно —";
                items.push_back(f);
                pd.freeMax = std::max(pd.freeMax, f.size);
            }
            items.push_back(it);
            cursor = std::max(cursor, it.offset + it.size);
        }
        if (pd.size > cursor && pd.size - cursor >= MiB) {
            PartItem f;
            f.free = true;
            f.offset = cursor;
            f.size = pd.size - cursor;
            f.type = "— свободно —";
            items.push_back(f);
            pd.freeMax = std::max(pd.freeMax, f.size);
        }
        pd.items = items;
        out.push_back(pd);
    }
    return true;
}

// ---- резервная копия таблицы разделов (src/core/ptable_backup.h) -------------------------------
namespace {

std::string Trim(std::string s) {
    while (!s.empty() && (unsigned char)s.back() <= ' ') s.pop_back();
    size_t a = 0;
    while (a < s.size() && (unsigned char)s[a] <= ' ') ++a;
    return s.substr(a);
}

struct PhysDisk {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    uint32_t sector = 512;
    std::string model, serial;
    ~PhysDisk() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

// Открыть физический диск и узнать размер, сектор, модель и серийный номер.
bool OpenPhys(int disk, bool write, PhysDisk& d, std::string& err) {
    d.h = CreateFileW(WRaw(fmt("\\\\.\\PhysicalDrive%d", disk)).c_str(), GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                      OPEN_EXISTING, 0, nullptr);
    if (d.h == INVALID_HANDLE_VALUE) { err = fmt("Не удалось открыть диск %d: ", disk) + ErrMsg(GetLastError()); return false; }
    DWORD ret = 0;
    GET_LENGTH_INFORMATION li{};
    if (!DeviceIoControl(d.h, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &li, sizeof li, &ret, nullptr) || li.Length.QuadPart <= 0) {
        err = fmt("Не удалось узнать размер диска %d: ", disk) + ErrMsg(GetLastError());
        return false;
    }
    d.size = (uint64_t)li.Length.QuadPart;
    DISK_GEOMETRY_EX g{};
    if (DeviceIoControl(d.h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &g, sizeof g, &ret, nullptr) && g.Geometry.BytesPerSector >= 512)
        d.sector = g.Geometry.BytesPerSector;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    std::vector<uint8_t> b(4096);
    if (DeviceIoControl(d.h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, b.data(), (DWORD)b.size(), &ret, nullptr) && ret >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        auto* dd = (STORAGE_DEVICE_DESCRIPTOR*)b.data();
        auto str = [&](DWORD off) { return off && off < ret ? Trim(std::string((const char*)b.data() + off, strnlen((const char*)b.data() + off, ret - off))) : std::string(); };
        d.model = Trim(str(dd->VendorIdOffset) + " " + str(dd->ProductIdOffset));
        d.serial = str(dd->SerialNumberOffset);
    }
    return true;
}

// Чтение / запись по целым секторам (диск принимает только их): буфер выровнен, лишнее отрезается.
bool PhysIo(const PhysDisk& d, uint64_t off, uint8_t* buf, size_t len, bool write) {
    uint64_t a = off / d.sector * d.sector, e = (off + len + d.sector - 1) / d.sector * d.sector;
    if (e > d.size) return false;
    size_t n = (size_t)(e - a);
    uint8_t* tmp = (uint8_t*)VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!tmp) return false;
    bool ok = true;
    LARGE_INTEGER li;
    DWORD got = 0;
    if (write && (a != off || n != len)) {   // неполные сектора — сначала прочитать (здесь не бывает: участки копии целые)
        li.QuadPart = (LONGLONG)a;
        ok = SetFilePointerEx(d.h, li, nullptr, FILE_BEGIN) && ReadFile(d.h, tmp, (DWORD)n, &got, nullptr) && got == n;
    }
    if (ok && write) memcpy(tmp + (off - a), buf, len);
    li.QuadPart = (LONGLONG)a;
    if (ok) ok = SetFilePointerEx(d.h, li, nullptr, FILE_BEGIN) != 0;
    if (ok) ok = write ? (WriteFile(d.h, tmp, (DWORD)n, &got, nullptr) && got == n) : (ReadFile(d.h, tmp, (DWORD)n, &got, nullptr) && got == n);
    if (ok && !write) memcpy(buf, tmp + (off - a), len);
    VirtualFree(tmp, 0, MEM_RELEASE);
    return ok;
}

std::string SafeName(const std::string& s) {
    std::string o;
    for (char ch : s) o += (isalnum((unsigned char)ch) || ch == '-') ? ch : '_';
    if (o.size() > 24) o.resize(24);
    return o;
}

// Диск, на котором лежит буква (−1 — не на физическом диске / не узнать).
int DiskOfLetter(char l) {
    int disk = -1;
    unsigned long long off = 0;
    return l && VolExtent(l, disk, off) ? disk : -1;
}

// Где хранить копии: папка программы (обычно флешка с WinRepair), если она не на изменяемом диске и не в памяти
// WinPE/WinRE; иначе — папка журналов этого запуска.
std::string BackupDirFor(Ctx& c, int disk, bool& inLogs) {
    const Env& e = GetEnv();
    std::string exe = ExeDir();
    char el = exe.size() > 1 && exe[1] == ':' ? (char)toupper((unsigned char)exe[0]) : 0;
    char sys = e.sysDrive.empty() ? 0 : (char)toupper((unsigned char)e.sysDrive[0]);
    inLogs = false;
    if (el && DiskOfLetter(el) != disk && !((e.isWinPE || e.isWinRE) && el == sys)) {
        std::string d = exe + "PartBackups\\";
        if (MakeDirs(d)) return d;
    }
    inLogs = true;
    return c.sub("partbackup");
}

}  // namespace

std::string PartBackupDefaultDir() { return ExeDir() + "PartBackups\\"; }

bool PartBackup(Ctx& c, int disk, const std::string& reason, std::string& path) {
    std::string err;
    PhysDisk d;
    if (!OpenPhys(disk, false, d, err)) { c.error("Копия таблицы разделов: " + err); return false; }
    ptbak::Backup b;
    auto rd = [&](uint64_t off, uint8_t* buf, size_t len) { return PhysIo(d, off, buf, len, false); };
    if (!ptbak::Take(rd, d.size, d.sector, b, err)) { c.error(fmt("Копия таблицы разделов диска %d: ", disk) + err); return false; }
    ptab::Table t = ptbak::Layout(b);
    b.info["disk"] = std::to_string(disk);
    b.info["model"] = d.model;
    b.info["serial"] = d.serial;
    b.info["style"] = t.style.empty() ? "RAW" : t.style;
    b.info["reason"] = reason;
    b.info["created"] = NiceNow();
    b.info["computer"] = GetEnv().computer;
    std::string lay;
    for (auto& l : ptbak::Describe(t, [](uint64_t x) { return fmtBytes(x, CurrentLang() == Lang::EN); })) lay += (lay.empty() ? "" : " | ") + l;
    b.info["layout"] = lay;
    std::vector<uint8_t> f = ptbak::Serialize(b);
    std::string bytes((const char*)f.data(), f.size());
    bool inLogs = false;
    std::string dir = BackupDirFor(c, disk, inLogs);
    std::string name = fmt("PT_disk%d_%s_%s.wrpt", disk, SafeName(d.serial.empty() ? d.model : d.serial).c_str(), Stamp().c_str());
    path = dir + name;
    if (!WriteText(path, bytes, false)) {
        c.error("Не удалось записать копию таблицы разделов: " + path + " — " + ErrMsg(GetLastError()));
        return false;
    }
    std::vector<uint8_t> back;   // проверка: файл читается и сходится
    ptbak::Backup chk;
    if (!ReadBytes(path, back, 64u << 20) || !ptbak::Parse(back, chk, err)) { c.error("Копия таблицы разделов записалась с ошибкой: " + path); return false; }
    if (!inLogs) WriteText(c.sub("partbackup") + name, bytes, false);   // вторая копия — к журналам запуска
    c.ok(fmt("Копия таблицы разделов диска %d сохранена: %s (%s).", disk, path.c_str(), b.info["style"].c_str()));
    if (inLogs) c.warn("Копия лежит в папке журналов. Если работаете из WinPE/WinRE, перепишите её на флешку: после перезагрузки диск X: очищается.");
    AuditChange(fmt("Диск %d: сохранена копия таблицы разделов %s", disk, path.c_str()));
    return true;
}

bool PartBackupInfo(const std::string& file, int disk, std::string& text, bool& canRestore, std::string& err) {
    canRestore = false;
    std::vector<uint8_t> f;
    if (!ReadBytes(file, f, 64u << 20)) { err = "Не удалось прочитать файл: " + file; return false; }
    ptbak::Backup b;
    if (!ptbak::Parse(f, b, err)) return false;
    PhysDisk d;
    if (!OpenPhys(disk, false, d, err)) return false;
    ptbak::Check ck = ptbak::CheckTarget(b, d.size, d.sector, d.model, d.serial);
    auto fb = [](uint64_t x) { return fmtBytes(x, CurrentLang() == Lang::EN); };
    text = Tr("Копия:") + " " + file + "\n" + Tr(fmt("Создана: %s, компьютер %s", b.get("created", "?").c_str(), b.get("computer", "?").c_str())) + "\n" +
           Tr("Причина:") + " " + Tr(b.get("reason", "?")) + "\n" +
           Tr(fmt("Диск в копии: %s, серийный номер %s, %s, %s", b.get("model", "?").c_str(), b.get("serial", "?").c_str(), fb(b.size()).c_str(), b.get("style", "?").c_str())) + "\n" +
           Tr(fmt("Выбранный диск %d: %s, серийный номер %s, %s", disk, d.model.c_str(), d.serial.empty() ? "?" : d.serial.c_str(), fb(d.size).c_str())) + "\n\n" + Tr("Разделы в копии:") + "\n";
    for (auto& l : ptbak::Describe(ptbak::Layout(b), fb)) text += "   " + Tr(l) + "\n";
    // сейчас на диске
    auto rd = [&](uint64_t off, uint8_t* buf, size_t len) { return PhysIo(d, off, buf, len, false); };
    text += "\n" + Tr("Разделы на диске сейчас:") + "\n";
    for (auto& l : ptbak::Describe(ptab::Read(rd, d.size), fb)) text += "   " + Tr(l) + "\n";
    for (auto& s : ck.stop) text += "\n" + Tr("НЕЛЬЗЯ:") + " " + Tr(s);
    for (auto& s : ck.warn) text += "\n" + Tr("Внимание:") + " " + Tr(s);
    canRestore = ck.ok;
    return true;
}

namespace {
// Тома на диске: заблокировать и отключить перед записью таблицы (иначе Windows не даст писать и
// будет держать в памяти старую разметку). Возвращает открытые тома (закрыть — снять блокировку).
bool LockVolumesOn(Ctx& c, int disk, std::vector<HANDLE>& locked) {
    wchar_t name[MAX_PATH];
    HANDLE f = FindFirstVolumeW(name, MAX_PATH);
    if (f == INVALID_HANDLE_VALUE) return true;
    bool ok = true;
    do {
        std::wstring v = name;
        if (!v.empty() && v.back() == L'\\') v.pop_back();
        HANDLE h = CreateFileW(v.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::vector<uint8_t> b(sizeof(VOLUME_DISK_EXTENTS) + 32 * sizeof(DISK_EXTENT));
        DWORD ret = 0;
        bool on = false;
        if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, b.data(), (DWORD)b.size(), &ret, nullptr)) {
            auto* x = (VOLUME_DISK_EXTENTS*)b.data();
            for (DWORD i = 0; i < x->NumberOfDiskExtents; ++i) if ((int)x->Extents[i].DiskNumber == disk) on = true;
        }
        if (!on) { CloseHandle(h); continue; }
        wchar_t paths[512] = L"";
        DWORD pl = 0;
        GetVolumePathNamesForVolumeNameW(name, paths, 512, &pl);
        std::string shown = paths[0] ? U(paths) : U(v);
        if (!DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &ret, nullptr)) {
            c.error("Том " + shown + " на этом диске занят (открыты файлы или программы): закройте всё, что его использует, и повторите. Ничего не записано.");
            CloseHandle(h);
            ok = false;
            break;
        }
        DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &ret, nullptr);
        c.detail("Том " + shown + " отключён на время записи.");
        locked.push_back(h);
    } while (FindNextVolumeW(f, name, MAX_PATH));
    FindVolumeClose(f);
    return ok;
}
}  // namespace

void PartRestore(Ctx& c, int disk, const std::string& file) {
    std::string err;
    std::vector<uint8_t> f;
    ptbak::Backup b;
    if (!ReadBytes(file, f, 64u << 20)) { c.error("Не удалось прочитать файл копии: " + file); return; }
    if (!ptbak::Parse(f, b, err)) { c.error(err); return; }
    {
        PhysDisk d;
        if (!OpenPhys(disk, false, d, err)) { c.error(err); return; }
        ptbak::Check ck = ptbak::CheckTarget(b, d.size, d.sector, d.model, d.serial);
        for (auto& s : ck.warn) c.warn(s);
        if (!ck.ok) { for (auto& s : ck.stop) c.error(s); c.error("Восстановление отменено: копия не от этого диска. Ничего не записано."); return; }
    }
    const Env& e = GetEnv();
    char sys = e.sysDrive.empty() ? 0 : (char)toupper((unsigned char)e.sysDrive[0]);
    if (!e.isWinPE && !e.isWinRE && DiskOfLetter(sys) == disk) {
        c.error("На этом диске работает текущая Windows — таблицу разделов под ней менять нельзя. Загрузитесь с флешки WinPE с WinRepair и повторите. Ничего не записано.");
        return;
    }
    std::string exe = ExeDir();
    if (exe.size() > 1 && exe[1] == ':' && DiskOfLetter((char)toupper((unsigned char)exe[0])) == disk) {
        c.error("Программа запущена с этого же диска — на время записи его тома отключаются. Запустите WinRepair с другого диска (флешки). Ничего не записано.");
        return;
    }
    std::string now;
    if (!PartBackup(c, disk, "Перед восстановлением таблицы из копии", now)) { c.error("Без копии текущей разметки восстановление не выполняется. Ничего не записано."); return; }
    AuditChange(fmt("Диск %d: восстановление таблицы разделов из %s", disk, file.c_str()));
    std::vector<HANDLE> locked;
    if (!LockVolumesOn(c, disk, locked)) { for (HANDLE h : locked) CloseHandle(h); return; }
    bool ok = true;
    {
        PhysDisk d;
        if (!OpenPhys(disk, true, d, err)) { c.error(err); ok = false; }
        size_t written = 0;
        for (auto& x : b.blocks) {
            if (!ok) break;
            if (!PhysIo(d, x.off, (uint8_t*)x.data.data(), x.data.size(), true)) {
                std::string why = ErrMsg(GetLastError());
                if (written) c.error(fmt("Ошибка записи на диск (смещение %llu): %s. Часть таблицы уже записана — восстановите из копии «%s» или повторите.", (unsigned long long)x.off, why.c_str(), now.c_str()));
                else c.error(fmt("Ошибка записи на диск (смещение %llu): %s. Ничего не записано.", (unsigned long long)x.off, why.c_str()));
                ok = false;
                break;
            }
            ++written;
        }
        if (ok) FlushFileBuffers(d.h);
        for (auto& x : b.blocks) {   // проверка чтением
            if (!ok) break;
            std::vector<uint8_t> chk(x.data.size());
            if (!PhysIo(d, x.off, chk.data(), chk.size(), false) || chk != x.data) { c.error(fmt("Проверка после записи не сошлась (смещение %llu).", (unsigned long long)x.off)); ok = false; }
        }
        DWORD ret = 0;
        if (d.h != INVALID_HANDLE_VALUE) DeviceIoControl(d.h, IOCTL_DISK_UPDATE_PROPERTIES, nullptr, 0, nullptr, 0, &ret, nullptr);   // Windows перечитает разметку
    }
    for (HANDLE h : locked) CloseHandle(h);
    if (!ok) return;
    c.ok(fmt("Таблица разделов диска %d восстановлена из копии (%s, создана %s).", disk, Tr(b.get("reason", "?")).c_str(), b.get("created", "?").c_str()));
    c.info("Восстановлена только разметка: если после копии раздел форматировали, сжимали или расширяли, изменения файловой системы этим не отменяются — для файлов используйте «Найти удалённые файлы».");
    c.info("Копия разметки, которая была до восстановления: " + now);
}

// ---- операции -------------------------------------------------------------------------------
namespace {
// Перед изменением разметки — копия таблицы. Не сохранилась — операцию не выполнять: её нельзя было бы отменить.
bool BackupBefore(Ctx& c, int disk, const std::string& what) {
    std::string path;
    if (PartBackup(c, disk, what, path)) return true;
    c.error("Операция «" + what + "» не выполнена: не удалось сохранить копию таблицы разделов, без неё действие было бы не отменить.");
    return false;
}
}  // namespace

void PartCreate(Ctx& c, int disk, unsigned long long sizeMB, const std::string& fs, const std::string& label, char letter) {
    std::vector<std::string> s = {fmt("select disk %d", disk)};
    s.push_back(sizeMB > 0 ? fmt("create partition primary size=%llu", sizeMB) : "create partition primary");
    if (!fs.empty()) s.push_back(fmt("format fs=%s label=\"%s\" quick", fs.c_str(), QuoteLabel(label).c_str()));
    if (letter) s.push_back(fmt("assign letter=%c", letter));
    if (!BackupBefore(c, disk, fmt("Создание раздела на диске %d", disk))) return;
    AuditChange(fmt("Диск %d: создание раздела (size=%llu МБ, fs=%s, letter=%s)", disk, sizeMB, fs.empty() ? "нет" : fs.c_str(), letter ? std::string(1, letter).c_str() : "нет"));
    RunDiskpart(c, fmt("Создание раздела на диске %d", disk), s);
}

void PartDelete(Ctx& c, int disk, unsigned part) {
    if (!BackupBefore(c, disk, fmt("Удаление раздела %u (диск %d)", part, disk))) return;
    AuditChange(fmt("Диск %d: удаление раздела %u", disk, part));
    RunDiskpart(c, fmt("Удаление раздела %u (диск %d)", part, disk), {fmt("select disk %d", disk), fmt("select partition %u", part), "delete partition override"});
}

void PartFormat(Ctx& c, int disk, unsigned part, const std::string& fs, const std::string& label, bool quick) {
    if (!BackupBefore(c, disk, fmt("Форматирование раздела %u (диск %d)", part, disk))) return;
    AuditChange(fmt("Диск %d: форматирование раздела %u (fs=%s)", disk, part, fs.c_str()));
    RunDiskpart(c, fmt("Форматирование раздела %u (диск %d)", part, disk),
                {fmt("select disk %d", disk), fmt("select partition %u", part), fmt("format fs=%s label=\"%s\"%s", fs.c_str(), QuoteLabel(label).c_str(), quick ? " quick" : "")},
                quick ? 600 : 0);
}

void PartSetLetter(Ctx& c, int disk, unsigned part, char letter) {
    std::vector<std::string> s = {fmt("select disk %d", disk), fmt("select partition %u", part)};
    if (letter) { s.push_back(fmt("assign letter=%c", letter)); AuditChange(fmt("Диск %d, раздел %u: назначить букву %c", disk, part, letter)); }
    else { s.push_back("remove"); AuditChange(fmt("Диск %d, раздел %u: убрать букву", disk, part)); }
    RunDiskpart(c, fmt("Буква раздела %u (диск %d)", part, disk), s);
}

void PartActive(Ctx& c, int disk, unsigned part, bool active) {
    if (!BackupBefore(c, disk, fmt("%s раздела %u (диск %d)", active ? "Активный" : "Неактивный", part, disk))) return;
    AuditChange(fmt("Диск %d, раздел %u: %s", disk, part, active ? "сделать активным" : "снять активность"));
    RunDiskpart(c, fmt("%s раздела %u (диск %d)", active ? "Активный" : "Неактивный", part, disk),
                {fmt("select disk %d", disk), fmt("select partition %u", part), active ? "active" : "inactive"});
}

void PartShrink(Ctx& c, int disk, unsigned part, unsigned long long mb) {
    if (!BackupBefore(c, disk, fmt("Сжатие раздела %u (диск %d)", part, disk))) return;
    AuditChange(fmt("Диск %d, раздел %u: сжать на %llu МБ", disk, part, mb));
    RunDiskpart(c, fmt("Сжатие раздела %u (диск %d)", part, disk),
                {fmt("select disk %d", disk), fmt("select partition %u", part), fmt("shrink desired=%llu", mb)});
}

void PartExtend(Ctx& c, int disk, unsigned part, unsigned long long mb) {
    if (!BackupBefore(c, disk, fmt("Расширение раздела %u (диск %d)", part, disk))) return;
    AuditChange(fmt("Диск %d, раздел %u: расширить на %s", disk, part, mb ? fmt("%llu МБ", mb).c_str() : "максимум"));
    RunDiskpart(c, fmt("Расширение раздела %u (диск %d)", part, disk),
                {fmt("select disk %d", disk), fmt("select partition %u", part), mb ? fmt("extend size=%llu", mb) : std::string("extend")});
}

void PartClean(Ctx& c, int disk) {
    if (!BackupBefore(c, disk, fmt("Очистка диска %d", disk))) return;
    AuditChange(fmt("Диск %d: ОЧИСТКА (clean) — удалена таблица разделов", disk));
    RunDiskpart(c, fmt("Очистка диска %d", disk), {fmt("select disk %d", disk), "clean"});
}

void PartConvert(Ctx& c, int disk, bool toGpt) {
    if (!BackupBefore(c, disk, fmt("Конвертация диска %d в %s", disk, toGpt ? "GPT" : "MBR"))) return;
    AuditChange(fmt("Диск %d: конвертация в %s", disk, toGpt ? "GPT" : "MBR"));
    RunDiskpart(c, fmt("Конвертация диска %d в %s", disk, toGpt ? "GPT" : "MBR"),
                {fmt("select disk %d", disk), toGpt ? "convert gpt" : "convert mbr"});
}

}  // namespace wr
