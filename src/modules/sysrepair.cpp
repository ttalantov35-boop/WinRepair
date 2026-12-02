// Раздел EFI, Пуск и панель задач, печать, проверка памяти (см. sysrepair.h).
#include "sysrepair.h"
#include "services.h"   // SvcOpenSystem, SvcFileCompany, FsTreeSize, FsCopyTree
#include "bcd.h"

#include <algorithm>
#include <functional>
#include <map>
#include <shellapi.h>
#include <tlhelp32.h>

namespace wr {

namespace {

unsigned long long FtNow() {
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime;
}

std::map<std::string, std::string> ReadKv(const std::string& file) {
    std::map<std::string, std::string> m;
    std::vector<uint8_t> b;
    if (!ReadBytes(file, b, 1 << 20)) return m;
    std::string t(b.begin(), b.end());
    if (t.size() >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) t.erase(0, 3);
    size_t p = 0;
    while (p < t.size()) {
        size_t e = t.find('\n', p);
        if (e == std::string::npos) e = t.size();
        std::string l = trim(t.substr(p, e - p));
        p = e + 1;
        size_t q = l.find('=');
        if (q != std::string::npos) m[l.substr(0, q)] = l.substr(q + 1);
    }
    return m;
}
std::string ReadAll(const std::string& file) {
    std::vector<uint8_t> b;
    ReadBytes(file, b, 1 << 20);
    return std::string(b.begin(), b.end());
}

DWORD Dw(const RegVal& v, DWORD def) { return v.data.size() >= 4 ? *(const DWORD*)v.data.data() : def; }
std::vector<uint8_t> DwBytes(DWORD v) { return std::vector<uint8_t>((uint8_t*)&v, (uint8_t*)&v + 4); }
std::vector<uint8_t> SzBytes(const std::string& s) {
    std::wstring w = WRaw(s);
    const uint8_t* b = (const uint8_t*)w.c_str();
    return std::vector<uint8_t>(b, b + (w.size() + 1) * sizeof(wchar_t));
}

// Base64 для powershell -EncodedCommand (текст в UTF-16LE).
std::string Base64(const std::vector<uint8_t>& d) {
    static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    size_t i = 0;
    for (; i + 2 < d.size(); i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (uint32_t)d[i + 1] << 8 | d[i + 2];
        o += a[v >> 18]; o += a[(v >> 12) & 63]; o += a[(v >> 6) & 63]; o += a[v & 63];
    }
    if (i + 1 == d.size()) { uint32_t v = (uint32_t)d[i] << 16; o += a[v >> 18]; o += a[(v >> 12) & 63]; o += "=="; }
    else if (i + 2 == d.size()) { uint32_t v = (uint32_t)d[i] << 16 | (uint32_t)d[i + 1] << 8; o += a[v >> 18]; o += a[(v >> 12) & 63]; o += a[(v >> 6) & 63]; o += '='; }
    return o;
}
std::string PsEncoded(const std::string& script) {
    std::wstring w = WRaw(script);
    const uint8_t* b = (const uint8_t*)w.data();
    std::string exe = GetEnv().winDir + "\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
    return "\"" + exe + "\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + Base64(std::vector<uint8_t>(b, b + w.size() * 2));
}

bool ProcessRunning(const wchar_t* exe) {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    bool f = false;
    if (Process32FirstW(s, &pe))
        do { if (!_wcsicmp(pe.szExeFile, exe)) { f = true; break; } } while (Process32NextW(s, &pe));
    CloseHandle(s);
    return f;
}

int SpoolerState() {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!m) return -1;
    int st = -1;
    if (SC_HANDLE s = OpenServiceW(m, L"Spooler", SERVICE_QUERY_STATUS)) {
        SERVICE_STATUS ss{};
        if (QueryServiceStatus(s, &ss)) st = (int)ss.dwCurrentState;
        CloseServiceHandle(s);
    }
    CloseServiceHandle(m);
    return st;
}

std::string ProcDir(const std::string& env) {
    std::string e = toLowerUtf8(env);
    if (e == "windows x64") return "x64";
    if (e == "windows nt x86") return "W32X86";
    if (e == "windows arm64") return "arm64";
    return "x64";
}

}  // namespace

// ============================== раздел EFI ==============================

int FirmwareMode() {
    typedef BOOL(WINAPI * PGetFirmwareType)(DWORD*);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    PGetFirmwareType f = k ? (PGetFirmwareType)(void*)GetProcAddress(k, "GetFirmwareType") : nullptr;
    DWORD t = 0;
    return f && f(&t) && (t == 1 || t == 2) ? (int)t : 0;
}

std::vector<EspVolume> EspFind(const Target& t) {
    std::vector<EspVolume> v;
    int tdisk = t.valid ? VolumeDiskNumber(t.letter()) : -1;
    for (const auto& s : FindBcdStores()) {
        if (s.path.size() < 4) continue;
        std::string lp = toLowerUtf8(s.path);
        bool efi = lp.find("\\efi\\microsoft\\boot\\bcd") != std::string::npos;
        bool bios = !efi && lp.size() > 3 && lp.substr(3) == "boot\\bcd";
        if (!efi && !bios) continue;
        if (bios) {   // системный раздел BIOS — только маленький служебный (не диск C: с Windows)
            ULARGE_INTEGER fb{}, tb{}, tf{};
            if (!GetDiskFreeSpaceExW(WRaw(s.path.substr(0, 3)).c_str(), &fb, &tb, &tf) || tb.QuadPart > 3ull * 1024 * 1024 * 1024) continue;
            if (PathExists(s.path.substr(0, 3) + "Windows\\System32")) continue;
        }
        EspVolume e;
        e.root = s.path.substr(0, 3);
        bool dup = false;
        for (const auto& x : v) if (toLowerUtf8(x.root) == toLowerUtf8(e.root)) dup = true;
        if (dup) continue;
        e.store = s.path;
        e.label = s.label;
        e.bios = bios;
        ULARGE_INTEGER fb{}, tb{}, tf{};
        if (GetDiskFreeSpaceExW(WRaw(e.root).c_str(), &fb, &tb, &tf)) { e.total = tb.QuadPart; e.free = tf.QuadPart; }
        e.disk = VolumeDiskNumber(e.root[0]);
        e.mine = tdisk >= 0 && e.disk == tdisk;
        wchar_t g[80] = {0};
        if (GetVolumeNameForVolumeMountPointW(WRaw(e.root).c_str(), g, 80)) e.guid = U(g);
        v.push_back(e);
    }
    std::stable_sort(v.begin(), v.end(), [](const EspVolume& a, const EspVolume& b) { return a.mine && !b.mine; });
    return v;
}

std::string EspBackupRoot(const Target& t) {
    return t.online || !t.valid ? DataDir() + "Backups\\ESP\\" : t.root + (t.root.back() == '\\' ? "" : "\\") + "WinRepair_Backups\\ESP\\";
}

void EspScan(const Target& t, const EspVolume& v, std::vector<EspItem>& items) {
    items.clear();
    auto add = [&](const std::string& rel, const WIN32_FIND_DATAW& fd) {
        EspItem it;
        it.rel = rel;
        it.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        it.size = it.dir ? FsTreeSize(v.root + rel) : (((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
        it.kind = sysrep::EspClassify(rel);
        items.push_back(it);
    };
    auto list = [&](const std::string& relDir, const std::function<void(const std::string&, const WIN32_FIND_DATAW&)>& fn) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(WRaw(v.root + relDir + (relDir.empty() ? "" : "\\") + "*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            std::string n = U(fd.cFileName);
            if (n == "." || n == "..") continue;
            fn((relDir.empty() ? "" : relDir + "\\") + n, fd);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    list("", [&](const std::string& rel, const WIN32_FIND_DATAW& fd) {
        std::string l = toLowerUtf8(rel);
        if (l == "efi" && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            list(rel, [&](const std::string& r2, const WIN32_FIND_DATAW& f2) {
                if (toLowerUtf8(r2) == "efi\\microsoft" && (f2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) list(r2, add);
                else add(r2, f2);
            });
        } else add(rel, fd);
    });
    std::sort(items.begin(), items.end(), [](const EspItem& a, const EspItem& b) { return a.size > b.size; });
    // перенесённые WinRepair с этого раздела
    std::string root = EspBackupRoot(t);
    for (const auto& d : ListDirs(root)) {
        auto m = ReadKv(root + d + "\\wr_esp.txt");
        if (m.empty() || !m["restored"].empty() || (!v.guid.empty() && toLowerUtf8(m["volume"]) != toLowerUtf8(v.guid))) continue;
        EspItem it;
        it.rel = m["rel"];
        it.dir = m["dir"] == "1";
        it.size = std::strtoull(m["size"].c_str(), nullptr, 10);
        it.kind = sysrep::EspClassify(it.rel);
        it.moved = true;
        it.backupDir = root + d;
        it.movedAt = std::strtoull(m["moved"].c_str(), nullptr, 10);
        items.push_back(it);
    }
}

bool EspMove(const Target& t, const EspVolume& v, const EspItem& it, std::string& err) {
    if (it.moved || !sysrep::EspMovable(it.kind)) { err = "Этот элемент WinRepair не переносит."; return false; }
    std::string src = v.root + it.rel, leaf = it.rel.substr(it.rel.find_last_of('\\') + 1);
    std::string root = EspBackupRoot(t), dir = root + Stamp() + "_" + sysrep::SafeName(it.rel);
    if (!MakeDirs(dir + "\\")) { err = "Не удалось создать папку копии: " + dir; return false; }
    std::string dst = dir + "\\" + leaf;
    bool ok = it.dir ? FsCopyTree(src, dst, err) : CopyFileW(WRaw(src).c_str(), WRaw(dst).c_str(), FALSE) != 0;
    if (!it.dir && !ok) err = src + ": " + ErrMsg(GetLastError());
    unsigned long long got = 0;
    if (ok) {
        if (it.dir) got = FsTreeSize(dst);
        else { WIN32_FILE_ATTRIBUTE_DATA fa{}; if (GetFileAttributesExW(WRaw(dst).c_str(), GetFileExInfoStandard, &fa)) got = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow; }
        if (got != it.size) { ok = false; err = fmt("Копия неполная (%llu из %llu байт)", got, it.size); }
    }
    if (!ok) { DeleteTree(dir); err = "Копия не сделана, на разделе EFI ничего не изменено. " + err; return false; }
    WriteText(dir + "\\wr_esp.txt", "rel=" + it.rel + "\r\nleaf=" + leaf + "\r\ndir=" + (it.dir ? "1" : "0") + "\r\nsize=" + std::to_string(it.size) + "\r\nvolume=" + v.guid +
                                       "\r\nroot=" + v.root + "\r\nmoved=" + std::to_string(FtNow()) + "\r\n", false);
    bool del = it.dir ? DeleteTree(src) : (SetFileAttributesW(WRaw(src).c_str(), FILE_ATTRIBUTE_NORMAL), DeleteFileW(WRaw(src).c_str()) != 0);
    AuditChange(fmt("Раздел EFI %s: перенесено %s (%llu КБ) в копию %s%s", v.root.c_str(), it.rel.c_str(), it.size >> 10, dir.c_str(), del ? "" : " — удалено не всё"));
    if (!del) { err = "Копия сделана, но часть файлов на разделе EFI не удалена (заняты или защищены). Вернуть можно кнопкой «Вернуть из копии…»."; return false; }
    return true;
}

bool EspRestore(const EspVolume& v, const EspItem& it, std::string& err) {
    if (!it.moved) { err = "Элемент не переносился WinRepair."; return false; }
    auto m = ReadKv(it.backupDir + "\\wr_esp.txt");
    std::string src = it.backupDir + "\\" + m["leaf"], dst = v.root + it.rel;
    if (!PathExists(src)) { err = "В копии нет " + src; return false; }
    size_t sl = dst.find_last_of('\\');
    if (sl != std::string::npos) MakeDirs(dst.substr(0, sl + 1));
    bool ok = it.dir ? FsCopyTree(src, dst, err) : CopyFileW(WRaw(src).c_str(), WRaw(dst).c_str(), FALSE) != 0;
    if (!ok) { if (!it.dir) err = dst + ": " + ErrMsg(GetLastError()); err = "Не удалось вернуть (мало места на разделе EFI?): " + err; return false; }
    WriteText(it.backupDir + "\\wr_esp.txt", ReadAll(it.backupDir + "\\wr_esp.txt") + "restored=" + NiceNow() + "\r\n", false);
    AuditChange("Раздел EFI " + v.root + ": возвращено " + it.rel + " из копии " + it.backupDir);
    return true;
}

bool EspPaddingRead(const Target& t, long& value, bool& ours, std::string& err) {
    value = -1;
    ours = false;
    HKEY root = nullptr;
    std::string cs;
    if (!SvcOpenSystem(t, root, cs, err)) return false;
    RegVal v;
    if (QueryVal(root, cs + "\\Control\\Bfsvc", "EspPaddingPercent", v) && v.data.size() >= 4) value = (long)Dw(v, 0);
    ours = QueryVal(root, cs + "\\Control\\Bfsvc", "WREspPaddingPercent", v);
    RegCloseKey(root);
    return true;
}

bool EspPaddingSet(const Target& t, bool enable, std::string& err) {
    HKEY root = nullptr;
    std::string cs;
    if (!SvcOpenSystem(t, root, cs, err)) return false;
    HKEY k = nullptr;
    LONG x = RegCreateKeyExW(root, WRaw(cs + "\\Control\\Bfsvc").c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, nullptr);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); RegCloseKey(root); return false; }
    RegVal cur, bk;
    bool has = QueryVal(k, "", "EspPaddingPercent", cur) && cur.data.size() >= 4;
    bool hasBk = QueryVal(k, "", "WREspPaddingPercent", bk);
    if (enable) {
        if (!hasBk) RegSetRaw(k, "WREspPaddingPercent", REG_DWORD, DwBytes(has ? Dw(cur, 0) : 0xFFFFFFFFu));   // прежнее значение (нет — FFFFFFFF)
        x = RegSetRaw(k, "EspPaddingPercent", REG_DWORD, DwBytes(0));
    } else if (hasBk) {
        DWORD old = Dw(bk, 0xFFFFFFFFu);
        x = old == 0xFFFFFFFFu ? RegDeleteValueW(k, L"EspPaddingPercent") : RegSetRaw(k, "EspPaddingPercent", REG_DWORD, DwBytes(old));
        if (x == ERROR_FILE_NOT_FOUND) x = ERROR_SUCCESS;
        if (x == ERROR_SUCCESS) RegDeleteValueW(k, L"WREspPaddingPercent");
    }
    RegFlushKey(k);
    RegCloseKey(k);
    RegCloseKey(root);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    AuditChange(std::string("Bfsvc\\EspPaddingPercent ") + (enable ? "= 0 (обход 0x800f0922 при малом месте на разделе EFI)" : "— возвращено как было") + " (" +
                (t.online ? "работающая Windows" : t.root) + ")");
    return true;
}

// ============================== Пуск и панель задач ==============================

ShellInfo ShellScan(const Target& t) {
    ShellInfo s;
    s.usable = t.valid && t.online && !GetEnv().isWinPE;
    if (!s.usable) return s;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        RegVal v;
        if (QueryVal(k, "", "AutoRestartShell", v) && v.data.size() >= 4) s.autoRestart = (long)Dw(v, 1);
        if (QueryVal(k, "", "Shell", v)) s.shell = RegText(v);
        RegCloseKey(k);
    }
    s.explorer = ProcessRunning(L"explorer.exe");
    return s;
}

void ShellRestartExplorer(Ctx& c) {
    c.run("Остановить Проводник (taskkill)", "\"" + SysTool("taskkill.exe") + "\" /f /im explorer.exe", 30);
    for (int i = 0; i < 30 && !ProcessRunning(L"explorer.exe"); ++i) Sleep(500);   // Winlogon запускает оболочку сам (AutoRestartShell)
    if (!ProcessRunning(L"explorer.exe")) {
        c.warn("Проводник не запустился сам (AutoRestartShell выключен?) — запускаю.");
        ShellExecuteW(nullptr, L"open", WRaw(GetEnv().winDir + "\\explorer.exe").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        Sleep(2000);
    }
    if (ProcessRunning(L"explorer.exe")) c.ok("Проводник перезапущен: панель задач и меню «Пуск» загружены заново.");
    else c.error("Проводник не запущен. Нажмите Ctrl+Shift+Esc → «Запустить новую задачу» → explorer.exe.");
}

void ShellReregister(Ctx& c, bool allApps) {
    if (!ShellScan(c.target).usable) { c.error("Перерегистрация оболочки — только в работающей Windows (не в WinPE и не для офлайн-Windows)."); return; }
    std::string sel = allApps
        ? "$p = Get-AppxPackage -AllUsers | Where-Object { $_.InstallLocation -and -not $_.IsFramework }\n"
        : "$n = 'Microsoft.Windows.StartMenuExperienceHost','Microsoft.Windows.ShellExperienceHost','windows.immersivecontrolpanel',"
          "'MicrosoftWindows.Client.CBS','MicrosoftWindows.Client.Core','Microsoft.Windows.Search','MicrosoftWindows.Client.FileExp',"
          "'Microsoft.Windows.Cortana','Microsoft.Windows.ContentDeliveryManager'\n"
          "$p = foreach ($x in $n) { Get-AppxPackage -AllUsers -Name $x }\n";
    std::string script = "$ErrorActionPreference = 'Continue'\n" + sel +
        "$ok = 0; $bad = 0\n"
        "foreach ($q in $p) {\n"
        "  $m = Join-Path $q.InstallLocation 'AppXManifest.xml'\n"
        "  if (-not (Test-Path $m)) { continue }\n"
        "  try { Add-AppxPackage -DisableDevelopmentMode -Register $m -ErrorAction Stop; $ok++; Write-Output ('OK   ' + $q.Name) }\n"
        "  catch { $bad++; Write-Output ('ERR  ' + $q.Name + ': ' + $_.Exception.Message) }\n"
        "}\n"
        "Write-Output ('TOTAL ' + $ok + ' ' + $bad)\n";
    ProcResult r = c.run(allApps ? "Перерегистрация всех встроенных приложений" : "Перерегистрация Пуска, панели задач и Параметров", PsEncoded(script), allApps ? 1800 : 600);
    AuditChange(std::string("Оболочка: перерегистрация ") + (allApps ? "всех встроенных приложений" : "Пуска, панели задач и Параметров") + fmt(" (код %lu)", (unsigned long)r.exitCode));
    size_t p = r.output.find("TOTAL ");
    int ok = 0, bad = 0;
    if (p != std::string::npos) sscanf(r.output.c_str() + p, "TOTAL %d %d", &ok, &bad);
    if (!r.started) c.error("PowerShell не запустился.");
    else if (ok + bad == 0) c.warn("Пакеты не найдены или PowerShell вернул ошибку — подробности выше.");
    else if (bad) c.warn(fmt("Перерегистрировано пакетов: %d, с ошибкой: %d. Ошибка «используется» обычно проходит после перезапуска Проводника.", ok, bad));
    else c.ok(fmt("Перерегистрировано пакетов: %d. Перезапустите Проводник или выйдите и войдите снова.", ok));
}

void ShellStoreReset(Ctx& c) {
    if (!ShellScan(c.target).usable) { c.error("Сброс кэша Магазина — только в работающей Windows."); return; }
    ProcResult r = c.run("Сброс кэша Microsoft Store (wsreset)", "\"" + SysTool("wsreset.exe") + "\"", 300);
    AuditChange(fmt("Оболочка: wsreset (код %lu)", (unsigned long)r.exitCode));
    if (r.started) c.ok("Кэш Магазина сброшен; Магазин откроется сам.");
}

bool ShellFixAutoRestart(std::string& err) {
    HKEY k = nullptr;
    LONG x = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0, KEY_READ | KEY_WRITE, &k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    x = RegSetRaw(k, "AutoRestartShell", REG_DWORD, DwBytes(1));
    RegCloseKey(k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    AuditChange("Winlogon\\AutoRestartShell = 1 (оболочка перезапускается после сбоя)");
    return true;
}

// ============================== печать ==============================

bool PrintScan(const Target& t, PrintInfo& p, std::string& err) {
    p = PrintInfo();
    p.spoolDir = t.winDir + "\\System32\\spool\\PRINTERS\\";
    for (const auto& f : ListFiles(p.spoolDir, "*")) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(WRaw(p.spoolDir + f).c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        ++p.jobs;
        p.jobBytes += ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    }
    if (t.online) p.spoolerState = SpoolerState();
    HKEY root = nullptr;
    std::string cs;
    if (!SvcOpenSystem(t, root, cs, err)) return false;
    RegVal v;
    if (QueryVal(root, cs + "\\Services\\Spooler", "Start", v)) p.spoolerStart = Dw(v, 2);
    std::string pr = cs + "\\Control\\Print";
    // принтеры
    if (HKEY k = nullptr; RegOpenKeyExW(root, WRaw(pr + "\\Printers").c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        std::vector<std::string> names;
        EnumSubKeys(k, names);
        RegCloseKey(k);
        for (const auto& n : names) {
            PrintPrinter x;
            x.name = n;
            std::string key = pr + "\\Printers\\" + n;
            if (QueryVal(root, key, "Printer Driver", v)) x.driver = RegText(v);
            if (QueryVal(root, key, "Print Processor", v)) x.processor = RegText(v);
            if (QueryVal(root, key, "Port", v)) x.port = RegText(v);
            p.printers.push_back(x);
        }
    }
    auto addMods = [&](const std::string& kind, const std::string& env, const std::string& key, bool disabled) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(root, WRaw(key).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return;
        std::vector<std::string> names;
        EnumSubKeys(k, names);
        RegCloseKey(k);
        for (const auto& n : names) {
            PrintMod m;
            m.kind = kind; m.env = env; m.name = n; m.disabled = disabled;
            if (QueryVal(root, key + "\\" + n, "Driver", v)) m.dll = RegText(v);
            if (!m.dll.empty()) {
                if (m.dll.find('\\') != std::string::npos) m.file = m.dll;
                else m.file = kind == "monitor" ? t.winDir + "\\System32\\" + m.dll : t.winDir + "\\System32\\spool\\prtprocs\\" + ProcDir(env) + "\\" + m.dll;
                m.missing = !PathExists(m.file);
                if (!m.missing) m.company = SvcFileCompany(m.file);
            }
            m.microsoft = svc::IsMicrosoftCompany(m.company) || (m.kind == "processor" && toLowerUtf8(n) == "winprint");
            if (kind == "processor")
                for (const auto& x : p.printers) if (toLowerUtf8(x.processor) == toLowerUtf8(n)) m.printers.push_back(x.name);
            p.mods.push_back(m);
        }
    };
    addMods("monitor", "", pr + "\\Monitors", false);
    addMods("monitor", "", pr + "\\WRDisabled\\Monitors", true);
    if (HKEY k = nullptr; RegOpenKeyExW(root, WRaw(pr + "\\Environments").c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        std::vector<std::string> envs;
        EnumSubKeys(k, envs);
        RegCloseKey(k);
        for (const auto& e : envs) addMods("processor", e, pr + "\\Environments\\" + e + "\\Print Processors", false);
    }
    if (HKEY k = nullptr; RegOpenKeyExW(root, WRaw(pr + "\\WRDisabled\\Processors").c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        std::vector<std::string> envs;
        EnumSubKeys(k, envs);
        RegCloseKey(k);
        for (const auto& e : envs) addMods("processor", e, pr + "\\WRDisabled\\Processors\\" + e, true);
    }
    // принтеры, переведённые WinRepair на winprint, — к отключённому обработчику
    for (auto& m : p.mods) {
        if (m.kind != "processor" || !m.disabled) continue;
        for (const auto& x : p.printers)
            if (QueryVal(root, pr + "\\Printers\\" + x.name, "WRPrintProcessor", v) && toLowerUtf8(RegText(v)) == toLowerUtf8(m.name)) m.printers.push_back(x.name);
    }
    RegCloseKey(root);
    return true;
}

namespace {
bool StopSpooler(Ctx& c) {
    if (!c.target.online) return true;
    c.run("Остановить службу печати", "\"" + SysTool("net.exe") + "\" stop spooler /y", 90);
    for (int i = 0; i < 20 && SpoolerState() != SERVICE_STOPPED; ++i) Sleep(500);
    if (SpoolerState() != SERVICE_STOPPED) {   // зависший spoolsv.exe
        c.run("Завершить зависшую службу печати", "\"" + SysTool("taskkill.exe") + "\" /f /im spoolsv.exe", 30);
        Sleep(1000);
    }
    return SpoolerState() == SERVICE_STOPPED || SpoolerState() == -1;
}
void StartSpooler(Ctx& c) {
    if (!c.target.online) return;
    c.run("Запустить службу печати", "\"" + SysTool("net.exe") + "\" start spooler", 90);
    if (SpoolerState() == SERVICE_RUNNING) c.ok("Служба печати работает.");
    else c.warn("Служба печати не запустилась — проверьте тип запуска (вкладка «Печать») и журнал System.");
}
}  // namespace

bool PrintClearQueue(Ctx& c, std::string& err) {
    std::string dir = c.target.winDir + "\\System32\\spool\\PRINTERS\\";
    if (!StopSpooler(c)) { err = "Служба печати не остановилась — очередь не очищена."; StartSpooler(c); return false; }
    int del = 0, bad = 0;
    for (const auto& f : ListFiles(dir, "*")) {
        std::string p = dir + f;
        if (IsDir(p)) continue;
        SetFileAttributesW(WRaw(p).c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(WRaw(p).c_str())) ++del; else ++bad;
    }
    AuditChange(fmt("Печать: очищена очередь %s — удалено файлов заданий %d, не удалено %d", dir.c_str(), del, bad));
    c.info(fmt("Удалено файлов заданий: %d%s", del, bad ? fmt(", не удалено: %d", bad).c_str() : ""));
    StartSpooler(c);
    if (bad) { err = fmt("Не удалено файлов заданий: %d (заняты).", bad); return false; }
    c.ok("Очередь печати очищена.");
    return true;
}

bool PrintRestartSpooler(Ctx& c, std::string& err) {
    if (!c.target.online) { err = "Перезапуск службы — только в работающей Windows."; return false; }
    StopSpooler(c);
    StartSpooler(c);
    return true;
}

bool PrintModToggle(Ctx& c, const PrintMod& m, bool disable, std::string& err) {
    if (disable && m.microsoft) { err = "Модуль Microsoft — WinRepair его не отключает."; return false; }
    if (disable == m.disabled) { err = disable ? "Модуль уже отключён." : "Модуль не отключался WinRepair."; return false; }
    if (!StopSpooler(c)) { err = "Служба печати не остановилась — модуль не изменён."; StartSpooler(c); return false; }
    HKEY root = nullptr;
    std::string cs;
    if (!SvcOpenSystem(c.target, root, cs, err)) { StartSpooler(c); return false; }
    std::string pr = cs + "\\Control\\Print";
    std::string live = m.kind == "monitor" ? pr + "\\Monitors" : pr + "\\Environments\\" + m.env + "\\Print Processors";
    std::string off = m.kind == "monitor" ? pr + "\\WRDisabled\\Monitors" : pr + "\\WRDisabled\\Processors\\" + m.env;
    std::string from = disable ? live : off, to = disable ? off : live;
    HKEY src = nullptr, dstParent = nullptr, dst = nullptr;
    LONG x = RegOpenKeyExW(root, WRaw(from + "\\" + m.name).c_str(), 0, KEY_READ, &src);
    if (x == ERROR_SUCCESS) x = RegCreateKeyExW(root, WRaw(to).c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &dstParent, nullptr);
    if (x == ERROR_SUCCESS) x = RegCreateKeyExW(dstParent, WRaw(m.name).c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &dst, nullptr);
    if (x == ERROR_SUCCESS) x = RegCopyTreeW(src, nullptr, dst);
    if (src) RegCloseKey(src);
    if (dst) RegCloseKey(dst);
    if (dstParent) RegCloseKey(dstParent);
    if (x == ERROR_SUCCESS) {
        HKEY fp = nullptr;
        x = RegOpenKeyExW(root, WRaw(from).c_str(), 0, KEY_READ | KEY_WRITE, &fp);
        if (x == ERROR_SUCCESS) { x = RegDeleteTreeW(fp, WRaw(m.name).c_str()); RegCloseKey(fp); }
    }
    // принтеры с этим обработчиком: при отключении — на стандартный winprint (прежний — в WRPrintProcessor), при возврате — обратно
    if (x == ERROR_SUCCESS && m.kind == "processor")
        for (const auto& n : m.printers) {
            HKEY pk = nullptr;
            if (RegOpenKeyExW(root, WRaw(pr + "\\Printers\\" + n).c_str(), 0, KEY_READ | KEY_WRITE, &pk) != ERROR_SUCCESS) continue;
            if (disable) { RegSetRaw(pk, "WRPrintProcessor", REG_SZ, SzBytes(m.name)); RegSetRaw(pk, "Print Processor", REG_SZ, SzBytes("winprint")); }
            else { RegSetRaw(pk, "Print Processor", REG_SZ, SzBytes(m.name)); RegDeleteValueW(pk, L"WRPrintProcessor"); }
            RegCloseKey(pk);
        }
    RegFlushKey(root);
    RegCloseKey(root);
    StartSpooler(c);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    std::string what = (m.kind == "monitor" ? "монитор порта " : "обработчик печати ") + m.name + (m.dll.empty() ? "" : " (" + m.dll + ")");
    AuditChange(std::string("Печать: ") + (disable ? "отключён " : "возвращён ") + what + (m.printers.empty() ? "" : fmt(", принтеров переключено: %zu", m.printers.size())) + " (" +
                (c.target.online ? "работающая Windows" : c.target.root) + ")");
    c.ok(std::string(disable ? "Отключён " : "Возвращён ") + what);
    return true;
}

// ============================== проверка памяти ==============================

MemDiagInfo MemDiagScan(const Target& t, const EspVolume* esp) {
    MemDiagInfo r;
    if (esp) {
        r.memtestPath = esp->root + (esp->bios ? "Boot\\memtest.exe" : "EFI\\Microsoft\\Boot\\memtest.efi");
        r.memtest = PathExists(r.memtestPath);
    }
    if (!t.valid) return r;
    Ctx c;
    c.target = t;
    std::vector<EvtRow> rows;
    QueryEvents(c, "System", "*[System[Provider[@Name='Microsoft-Windows-MemoryDiagnostics-Results']]]", 30, true, false, rows, r.err);
    for (const auto& e : rows) {
        MemDiagRow m;
        m.time = e.time; m.id = e.id; m.message = e.message;
        m.verdict = sysrep::MemDiagVerdict(e.id);
        r.rows.push_back(m);
    }
    return r;
}

namespace {
bool MemStore(const Target& t, const EspVolume* esp, std::string& store, std::string& err) {
    if (t.online && !GetEnv().isWinPE) { store.clear(); return true; }   // хранилище загрузки работающей Windows
    if (!esp) { err = "Раздел EFI не найден — проверку памяти не запланировать (компьютер с BIOS: запустите её из работающей Windows, mdsched)."; return false; }
    store = esp->store;
    return true;
}
}  // namespace

bool MemDiagSchedule(const Target& t, const EspVolume* esp, std::string& err) {
    std::string store, out;
    if (!MemStore(t, esp, store, err)) return false;
    DWORD code = 0;
    if (!BcdRunSync(store, "/enum {memdiag}", out, &code) || code != 0) { err = "В хранилище загрузки нет записи проверки памяти ({memdiag}).\r\n" + trim(out); return false; }
    if (!BcdRunSync(store, "/bootsequence {memdiag}", out, &code) || code != 0) { err = "bcdedit /bootsequence {memdiag}: " + trim(out); return false; }
    AuditChange("BCD" + (store.empty() ? std::string() : " (" + store + ")") + ": одна загрузка в проверку памяти Windows (bootsequence {memdiag})");
    return true;
}

bool MemDiagCancel(const Target& t, const EspVolume* esp, std::string& err) {
    std::string store, out;
    if (!MemStore(t, esp, store, err)) return false;
    DWORD code = 0;
    if (!BcdRunSync(store, "/deletevalue {bootmgr} bootsequence", out, &code) || code != 0) { err = "bcdedit /deletevalue {bootmgr} bootsequence: " + trim(out); return false; }
    AuditChange("BCD" + (store.empty() ? std::string() : " (" + store + ")") + ": разовая загрузка отменена (удалён bootsequence)");
    return true;
}

}  // namespace wr
