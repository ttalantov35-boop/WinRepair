// Службы и драйверы текущей и офлайн-Windows (см. services.h).
#include "services.h"
#include "autoruns.h"   // ResolveOfflinePath
#include "../core/kdump.h"
#include "../core/infparse.h"
#include "../core/event_explain.h"

#include <algorithm>
#include <map>

#pragma comment(lib, "version.lib")

namespace wr {

namespace {

DWORD Dw(const RegVal& v, DWORD def) { return v.data.size() >= 4 ? *(const DWORD*)v.data.data() : def; }
std::vector<uint8_t> DwBytes(DWORD v) { return std::vector<uint8_t>((uint8_t*)&v, (uint8_t*)&v + 4); }

std::vector<std::string> MultiSz(const RegVal& v) {
    std::vector<std::string> o;
    if (v.data.size() < 2) return o;
    if (v.type == REG_SZ || v.type == REG_EXPAND_SZ) { std::string s = RegText(v); if (!s.empty()) o.push_back(s); return o; }
    const wchar_t* p = (const wchar_t*)v.data.data();
    size_t n = v.data.size() / 2;
    std::wstring cur;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] == 0) { if (!cur.empty()) o.push_back(U(cur)); cur.clear(); }
        else cur += p[i];
    }
    if (!cur.empty()) o.push_back(U(cur));
    return o;
}
std::vector<uint8_t> MultiSzBytes(const std::vector<std::string>& v) {
    std::wstring w;
    for (const auto& s : v) { w += WRaw(s); w.push_back(0); }
    w.push_back(0);
    const uint8_t* b = (const uint8_t*)w.data();
    return std::vector<uint8_t>(b, b + w.size() * sizeof(wchar_t));
}
bool HasName(const std::vector<std::string>& v, const std::string& n) {
    std::string l = svc::Lower(n);
    for (const auto& s : v) if (svc::Lower(s) == l) return true;
    return false;
}
std::string Join(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : ", ") + x;
    return s.empty() ? "—" : s;
}

// Куст SYSTEM выбранной Windows: HKLM\SYSTEM (работающая) или загруженный файл (офлайн). Ключ закрывает вызывающий.
bool OpenSystem(const Target& t, HKEY& root, std::string& cs, std::string& err) {
    root = nullptr;
    if (t.online) {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM", 0, KEY_READ | KEY_WRITE, &root) != ERROR_SUCCESS &&
            RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM", 0, KEY_READ, &root) != ERROR_SUCCESS) { err = "Не удалось открыть HKLM\\SYSTEM"; return false; }
        cs = "CurrentControlSet";
        return true;
    }
    for (const auto& h : ListHives(t, false)) {
        if (h.label != "SYSTEM") continue;
        if (!Hives().load(h, err)) return false;
        root = Hives().open(h.mount);
        if (!root) { err = "Куст SYSTEM не открывается: " + h.file; return false; }
        RegVal v;
        cs = "ControlSet001";
        if (QueryVal(root, "Select", "Current", v) && v.data.size() >= 4) cs = fmt("ControlSet%03lu", (unsigned long)Dw(v, 1));
        return true;
    }
    err = "Куст SYSTEM не найден: " + t.winDir + "\\System32\\config\\SYSTEM";
    return false;
}

std::string ExePart(const std::string& cmd) {
    std::string c = trim(cmd);
    if (c.empty()) return "";
    if (c[0] == '"') { size_t e = c.find('"', 1); return e == std::string::npos ? c.substr(1) : c.substr(1, e - 1); }
    std::string l = toLowerUtf8(c);
    for (const char* ext : {".exe", ".sys", ".dll"}) {
        size_t p = l.find(ext);
        if (p != std::string::npos) return c.substr(0, p + 4);
    }
    size_t sp = c.find(' ');
    return sp == std::string::npos ? c : c.substr(0, sp);
}

std::string CompanyOf(const std::string& file) {
    std::wstring f = WRaw(file);
    DWORD h = 0, sz = GetFileVersionInfoSizeW(f.c_str(), &h);
    if (!sz) return "";
    std::vector<uint8_t> b(sz);
    if (!GetFileVersionInfoW(f.c_str(), 0, sz, b.data())) return "";
    std::vector<std::wstring> keys;
    struct LangCp { WORD lang, cp; };
    LangCp* tr = nullptr;
    UINT n = 0;
    if (VerQueryValueW(b.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &n) && tr)
        for (UINT i = 0; i < n / sizeof(LangCp) && i < 4; ++i) {
            wchar_t k[64];
            swprintf(k, 64, L"\\StringFileInfo\\%04x%04x\\CompanyName", tr[i].lang, tr[i].cp);
            keys.push_back(k);
        }
    for (const wchar_t* k : {L"\\StringFileInfo\\040904b0\\CompanyName", L"\\StringFileInfo\\040904e4\\CompanyName", L"\\StringFileInfo\\041904b0\\CompanyName"}) keys.push_back(k);
    for (const auto& k : keys) {
        wchar_t* v = nullptr;
        UINT len = 0;
        if (VerQueryValueW(b.data(), k.c_str(), (void**)&v, &len) && v && len > 1) {
            std::string s = trim(U(std::wstring(v, wcsnlen(v, len))));
            if (!s.empty()) return s;
        }
    }
    return "";
}

// Строки вида «@%SystemRoot%\system32\foo.dll,-123» — из ресурсов файла офлайн-Windows (сначала файл .mui языка).
struct ResCache {
    std::map<std::string, std::vector<HMODULE>> mods;
    ~ResCache() { for (auto& m : mods) for (HMODULE h : m.second) FreeLibrary(h); }
};
std::string ResolveIndirect(const std::string& s, const Target& t, ResCache& rc) {
    if (s.empty() || s[0] != '@') return s;
    size_t semi = s.rfind(';');
    if (semi != std::string::npos) return trim(s.substr(semi + 1));   // «@oem12.inf,%Name%;Название» — после «;» готовый текст
    std::string file;
    unsigned id = 0;
    if (!svc::ParseIndirect(s, file, id)) return "";
    std::string path = ResolveOfflinePath(file, t, "");
    if (path.find('\\') == std::string::npos) path = t.winDir + "\\System32\\" + path;
    std::string key = toLowerUtf8(path);
    auto it = rc.mods.find(key);
    if (it == rc.mods.end()) {
        std::vector<HMODULE> v;
        size_t sl = path.find_last_of('\\');
        std::string dir = path.substr(0, sl), leaf = path.substr(sl + 1);
        const char* langs[] = {CurrentLang() == Lang::EN ? "en-US" : "ru-RU", CurrentLang() == Lang::EN ? "ru-RU" : "en-US", "en-GB", "uk-UA", "de-DE"};
        for (const char* lg : langs) {
            std::string mui = dir + "\\" + lg + "\\" + leaf + ".mui";
            if (!PathExists(mui)) continue;
            if (HMODULE h = LoadLibraryExW(WRaw(mui).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) v.push_back(h);
        }
        if (PathExists(path))
            if (HMODULE h = LoadLibraryExW(WRaw(path).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) v.push_back(h);
        it = rc.mods.emplace(key, v).first;
    }
    for (HMODULE h : it->second) {
        const wchar_t* p = nullptr;
        int n = LoadStringW(h, id, (LPWSTR)&p, 0);
        if (n > 0 && p) return trim(U(std::wstring(p, (size_t)n)));
    }
    return "";
}

unsigned long long FtU64(const FILETIME& f) { return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime; }

// --- фильтры классов устройств ---
std::string ClassKey(const std::string& cs, const std::string& guid) { return cs + "\\Control\\Class\\" + guid; }

bool FilterRemoveIn(HKEY root, const std::string& cs, const std::string& guid, const std::string& which, const std::string& driver, std::string& err) {
    HKEY k = nullptr;
    LONG x = RegOpenKeyExW(root, WRaw(ClassKey(cs, guid)).c_str(), 0, KEY_READ | KEY_WRITE, &k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    RegVal cur, bk;
    QueryVal(k, "", which, cur);
    std::vector<std::string> c = MultiSz(cur);
    if (!HasName(c, driver)) { RegCloseKey(k); return true; }
    if (!QueryVal(k, "", "WRBackup_" + which, bk)) RegSetRaw(k, "WRBackup_" + which, REG_MULTI_SZ, MultiSzBytes(c));   // список до WinRepair — один раз
    std::vector<std::string> n = svc::RemoveName(c, driver);
    x = n.empty() ? RegDeleteValueW(k, WRaw(which).c_str()) : RegSetRaw(k, which, REG_MULTI_SZ, MultiSzBytes(n));
    RegFlushKey(k);
    RegCloseKey(k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    AuditChange("Класс устройств " + guid + ", " + which + ": убран фильтр " + driver + " (было: " + Join(c) + ", стало: " + Join(n) + ")");
    return true;
}

// driver пустой — вернуть весь список из копии; иначе вернуть одно имя на прежнее место.
bool FilterRestoreIn(HKEY root, const std::string& cs, const std::string& guid, const std::string& which, const std::string& driver, std::string& err) {
    HKEY k = nullptr;
    LONG x = RegOpenKeyExW(root, WRaw(ClassKey(cs, guid)).c_str(), 0, KEY_READ | KEY_WRITE, &k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    RegVal cur, bk;
    if (!QueryVal(k, "", "WRBackup_" + which, bk)) { RegCloseKey(k); return true; }   // копии нет — WinRepair здесь ничего не менял
    QueryVal(k, "", which, cur);
    std::vector<std::string> b = MultiSz(bk), c = MultiSz(cur), n = c;
    if (driver.empty()) n = b;
    else if (!HasName(c, driver) && HasName(b, driver)) {
        size_t pos = 0;
        for (size_t i = 0; i < b.size(); ++i) if (svc::Lower(b[i]) == svc::Lower(driver)) { pos = std::min(i, n.size()); n.insert(n.begin() + (long)pos, b[i]); break; }
    }
    x = n.empty() ? ERROR_SUCCESS : RegSetRaw(k, which, REG_MULTI_SZ, MultiSzBytes(n));
    bool same = n.size() == b.size();
    for (size_t i = 0; same && i < n.size(); ++i) same = svc::Lower(n[i]) == svc::Lower(b[i]);
    if (x == ERROR_SUCCESS && same) RegDeleteValueW(k, WRaw("WRBackup_" + which).c_str());
    RegFlushKey(k);
    RegCloseKey(k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); return false; }
    if (Join(n) != Join(c)) AuditChange("Класс устройств " + guid + ", " + which + ": возвращён фильтр " + (driver.empty() ? Join(b) : driver) + " (было: " + Join(c) + ", стало: " + Join(n) + ")");
    return true;
}

// Вернуть драйвер во все списки фильтров, откуда его убрал WinRepair.
void ReAddFilters(HKEY root, const std::string& cs, const std::string& driver) {
    HKEY ck = nullptr;
    if (RegOpenKeyExW(root, WRaw(cs + "\\Control\\Class").c_str(), 0, KEY_READ, &ck) != ERROR_SUCCESS) return;
    std::vector<std::string> guids;
    EnumSubKeys(ck, guids);
    RegCloseKey(ck);
    for (const auto& g : guids)
        for (const char* w : {"UpperFilters", "LowerFilters"}) {
            RegVal bk;
            if (!QueryVal(root, ClassKey(cs, g), std::string("WRBackup_") + w, bk) || !HasName(MultiSz(bk), driver)) continue;
            std::string e;
            FilterRestoreIn(root, cs, g, w, driver, e);
        }
}

std::string Leaf(const std::string& p) {
    size_t b = p.find_last_of("\\/");
    return b == std::string::npos ? p : p.substr(b + 1);
}

unsigned long long WriteTime(const std::string& f) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    return GetFileAttributesExW(WRaw(f).c_str(), GetFileExInfoStandard, &fa) ? FtU64(fa.ftLastWriteTime) : 0;
}

// Малые дампы синего экрана: вероятный драйвер (сторонний — раньше драйвера Microsoft, ядро Windows — последним).
void ScanDumps(const Target& t, SvcScanResult& r) {
    std::map<std::string, size_t> byFile;   // «xyz.sys» → запись
    for (size_t i = 0; i < r.items.size(); ++i) {
        if (!r.items[i].file.empty()) byFile.emplace(svc::Lower(Leaf(r.items[i].file)), i);
        byFile.emplace(svc::Lower(r.items[i].name) + ".sys", i);
    }
    std::string dir = t.winDir + "\\Minidump\\";
    std::vector<std::pair<unsigned long long, std::string>> files;
    for (const auto& f : ListFiles(dir, "*.dmp")) files.push_back({WriteTime(dir + f), dir + f});
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (files.size() > 40) files.resize(40);
    for (const auto& f : files) {
        SvcDump d;
        d.file = f.second;
        d.time = f.first;
        std::vector<uint8_t> b;
        if (!ReadBytes(f.second, b, 64u << 20)) { d.error = "файл не читается"; r.dumps.push_back(d); continue; }
        KDumpCrash c = ParseKernelMinidump(b.data(), b.size());
        d.code = c.hdr.ok ? c.hdr.bugcheck : 0;
        if (!c.ok) d.error = c.error;
        else if (!c.addrs) d.error = "адреса драйверов в дампе не распознаны";
        int best = -1, bestRank = 9;
        for (size_t i = 0; i < c.cands.size(); ++i) {
            const KDumpCandidate& k = c.cands[i];
            auto it = byFile.find(svc::Lower(k.name));
            int rank = k.core ? 3 : it == byFile.end() ? 1 : r.items[it->second].microsoft ? 2 : 0;
            if (rank < bestRank) { bestRank = rank; best = (int)i; }
        }
        size_t di = r.dumps.size();
        for (size_t i = 0; i < c.cands.size(); ++i) {
            const KDumpCandidate& k = c.cands[i];
            auto it = byFile.find(svc::Lower(k.name));
            if ((int)i == best) {
                d.culprit = k.name;
                d.how = k.how;
                d.culpritCore = k.core;
                d.culpritMicrosoft = it != byFile.end() && r.items[it->second].microsoft;
            } else if (d.also.size() < 8) d.also.push_back(k.name);
            if (it == byFile.end() || k.core) continue;
            SvcItem& si = r.items[it->second];
            ++si.dumpSeen;
            if ((int)i == best) ++si.dumpNamed;
            if (si.dumpLast < 0) si.dumpLast = (int)di;
        }
        r.dumps.push_back(d);
    }
}

// Windows\ntbtlog.txt: UTF-16 с BOM (обычно) или ANSI.
void ReadBootLog(const Target& t, SvcScanResult& r) {
    std::string f = t.winDir + "\\ntbtlog.txt";
    std::vector<uint8_t> b;
    if (!PathExists(f) || !ReadBytes(f, b, 16u << 20) || b.empty()) return;
    std::string text;
    if (b.size() >= 2 && b[0] == 0xFF && b[1] == 0xFE) text = U(std::wstring((const wchar_t*)(b.data() + 2), (b.size() - 2) / 2));
    else if (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) text.assign((const char*)b.data() + 3, b.size() - 3);
    else {
        int n = MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), nullptr, 0);
        std::wstring w((size_t)std::max(n, 0), L'\0');
        if (n > 0) MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), &w[0], n);
        text = U(w);
    }
    r.bootlog = ParseBootLog(text);
    r.bootlogTime = WriteTime(f);
    if (!r.bootlog.last.empty())
        for (auto& i : r.items)
            if (svc::Lower(Leaf(i.file)) == svc::Lower(r.bootlog.last)) i.bootLast = true;
}

// Текст файла: UTF-16 с BOM, UTF-8 с BOM или ANSI.
std::string DecodeText(const std::vector<uint8_t>& b) {
    if (b.size() >= 2 && b[0] == 0xFF && b[1] == 0xFE) return U(std::wstring((const wchar_t*)(b.data() + 2), (b.size() - 2) / 2));
    if (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) return std::string((const char*)b.data() + 3, b.size() - 3);
    int n = MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), nullptr, 0);
    std::wstring w((size_t)std::max(n, 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), &w[0], n);
    return U(w);
}

unsigned long long CreateTime(const std::string& f) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    return GetFileAttributesExW(WRaw(f).c_str(), GetFileExInfoStandard, &fa) ? FtU64(fa.ftCreationTime) : 0;
}

// Копирование и удаление дерева папок (для копии пакета драйвера).
bool CopyTree(const std::string& src, const std::string& dst, std::string& err) {
    if (!CreateDirectoryW(WRaw(dst).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) { err = dst + ": " + ErrMsg(GetLastError()); return false; }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(WRaw(src + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) { err = src + ": " + ErrMsg(GetLastError()); return false; }
    bool ok = true;
    do {
        std::string n = U(fd.cFileName);
        if (n == "." || n == "..") continue;
        std::string a = src + "\\" + n, b = dst + "\\" + n;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !CopyTree(a, b, err)) { ok = false; break; }
        } else if (!CopyFileW(WRaw(a).c_str(), WRaw(b).c_str(), FALSE)) { err = a + ": " + ErrMsg(GetLastError()); ok = false; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}
unsigned long long TreeSize(const std::string& dir) {
    unsigned long long s = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(WRaw(dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        std::string n = U(fd.cFileName);
        if (n == "." || n == "..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) s += TreeSize(dir + "\\" + n); }
        else s += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return s;
}

// Описание удалённого пакета рядом с копией: строки «ключ=значение» (UTF-8).
const char* kManifest = "wr_package.txt";
std::map<std::string, std::string> ReadManifest(const std::string& file) {
    std::map<std::string, std::string> m;
    std::vector<uint8_t> b;
    if (!ReadBytes(file, b, 1 << 20)) return m;
    std::string t = DecodeText(b);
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
std::string JoinSv(const std::vector<std::string>& v, const char* sep) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : sep) + x;
    return s;
}
std::vector<std::string> SplitSv(const std::string& s) {
    std::vector<std::string> v;
    size_t p = 0;
    while (p <= s.size()) {
        size_t e = s.find(',', p);
        if (e == std::string::npos) e = s.size();
        std::string x = trim(s.substr(p, e - p));
        if (!x.empty()) v.push_back(x);
        p = e + 1;
    }
    return v;
}

// Сторонние пакеты драйверов: Windows\INF\oem*.inf, папка в FileRepository — по совпадению содержимого INF.
void ScanPackages(const Target& t, SvcScanResult& r) {
    std::string infDir = t.winDir + "\\INF\\", repo = t.winDir + "\\System32\\DriverStore\\FileRepository\\";
    struct Cand { std::string inf, folder; };
    std::map<unsigned long long, std::vector<Cand>> bySize;   // размер INF → папки репозитория (сравнение по размеру, затем по содержимому)
    for (const auto& f : ListDirs(repo)) {
        size_t u = f.find(".inf_");
        if (u == std::string::npos) continue;
        std::string inf = f.substr(0, u + 4);
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(WRaw(repo + f + "\\" + inf).c_str(), GetFileExInfoStandard, &fa)) continue;
        bySize[((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow].push_back({inf, f});
    }
    std::map<std::string, size_t> bySvc;
    for (size_t i = 0; i < r.items.size(); ++i) bySvc[svc::Lower(r.items[i].name)] = i;
    for (const auto& oem : ListFiles(infDir, "oem*.inf")) {
        std::vector<uint8_t> b;
        if (!ReadBytes(infDir + oem, b, 8u << 20) || b.empty()) continue;
        InfInfo ii = ParseInf(DecodeText(b));
        SvcPackage p;
        p.oem = oem;
        p.provider = ii.provider; p.cls = ii.cls; p.classGuid = ii.classGuid; p.driverVer = ii.driverVer; p.services = ii.services;
        p.added = CreateTime(infDir + oem);
        const svc::ClassInfo* ci = svc::FindClass(ii.classGuid);
        p.critical = ci && ci->critical;
        p.microsoft = svc::IsMicrosoftPackage(ii.provider);
        // исходный INF: та папка репозитория, в которой лежит INF с тем же содержимым
        auto sz = bySize.find((unsigned long long)b.size());
        if (sz != bySize.end())
            for (const auto& cd : sz->second) {
                std::vector<uint8_t> c;
                if (!ReadBytes(repo + cd.folder + "\\" + cd.inf, c, 8u << 20) || c != b) continue;
                p.origInf = cd.inf;
                p.folder = repo + cd.folder;
                break;
            }
        for (const auto& sv : p.services) {
            auto it = bySvc.find(svc::Lower(sv));
            if (it != bySvc.end() && r.items[it->second].package.empty()) r.items[it->second].package = oem;
        }
        r.packages.push_back(p);
    }
    std::sort(r.packages.begin(), r.packages.end(), [](const SvcPackage& a, const SvcPackage& b) { return a.added > b.added; });
    // удалённые WinRepair — из копий этой Windows
    std::string root = SvcPkgBackupRoot(t);
    for (const auto& d : ListDirs(root)) {
        auto m = ReadManifest(root + d + "\\" + kManifest);
        if (m.empty() || !m["restored"].empty() || svc::Lower(m["windir"]) != svc::Lower(t.winDir)) continue;
        SvcPackage p;
        p.removed = true;
        p.oem = m["oem"]; p.origInf = m["inf"]; p.provider = m["provider"]; p.cls = m["class"]; p.classGuid = m["classguid"]; p.driverVer = m["driverver"];
        p.services = SplitSv(m["services"]);
        p.backupDir = root + d;
        p.folder = root + d + "\\" + m["folder"];
        p.added = std::strtoull(m["added"].c_str(), nullptr, 10);
        p.removedAt = std::strtoull(m["removed"].c_str(), nullptr, 10);
        const svc::ClassInfo* ci = svc::FindClass(p.classGuid);
        p.critical = ci && ci->critical;
        r.packages.push_back(p);
    }
}

std::string Csv(std::string s) {
    if (s.find_first_of(";\"\r\n") == std::string::npos) return s;
    std::string o = "\"";
    for (char ch : s) { if (ch == '"') o += '"'; o += ch; }
    return o + "\"";
}

}  // namespace

bool SvcScan(const Target& t, SvcScanResult& r, std::string& err) {
    r = SvcScanResult();
    r.online = t.online;
    FILETIME nowFt;
    GetSystemTimeAsFileTime(&nowFt);
    r.now = FtU64(nowFt);
    HKEY root = nullptr;
    std::string cs;
    if (!OpenSystem(t, root, cs, err)) return false;
    HKEY sk = nullptr;
    if (RegOpenKeyExW(root, WRaw(cs + "\\Services").c_str(), 0, KEY_READ, &sk) != ERROR_SUCCESS) {
        err = "Раздел " + cs + "\\Services не открывается";
        RegCloseKey(root);
        return false;
    }
    std::vector<std::string> names;
    EnumSubKeys(sk, names);
    ResCache rc;
    for (const auto& n : names) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(sk, WRaw(n).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        RegVal ty, st;
        if (!QueryVal(k, "", "Type", ty) || !QueryVal(k, "", "Start", st)) { RegCloseKey(k); continue; }   // не служба (счётчики, журналы)
        SvcItem it;
        it.name = n;
        it.type = Dw(ty, 0);
        it.start = Dw(st, 3);
        RegVal v;
        if (QueryVal(k, "", "DelayedAutostart", v)) it.delayed = Dw(v, 0) != 0;
        HKEY tk = nullptr;
        if (RegOpenKeyExW(k, L"TriggerInfo", 0, KEY_READ, &tk) == ERROR_SUCCESS) { it.trigger = true; RegCloseKey(tk); }
        if (QueryVal(k, "", "ImagePath", v)) it.imagePath = RegText(v);
        if (QueryVal(k, "", "Group", v)) it.group = RegText(v);
        if (QueryVal(k, "", "DisplayName", v)) it.display = ResolveIndirect(RegText(v), t, rc);
        if (it.display.empty()) it.display = n;
        if (QueryVal(k, "", "Description", v)) it.description = ResolveIndirect(RegText(v), t, rc);
        if (QueryVal(k, "", "WRStartBackup", v) && v.data.size() >= 4) { it.hasBackup = true; it.backupStart = Dw(v, 3); }
        FILETIME kt{};
        if (RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &kt) == ERROR_SUCCESS) it.keyTime = FtU64(kt);
        std::string exe;
        if (QueryVal(k, "Parameters", "ServiceDll", v)) exe = RegText(v);   // служба в svchost: настоящий файл — её DLL
        if (exe.empty()) exe = ExePart(it.imagePath);
        if (exe.empty() && it.driver()) exe = "System32\\drivers\\" + n + ".sys";
        RegCloseKey(k);
        if (!exe.empty()) {
            it.file = ResolveOfflinePath(exe, t, "");
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (GetFileAttributesExW(WRaw(it.file).c_str(), GetFileExInfoStandard, &fa)) {
                it.fileExists = true;
                it.fileTime = FtU64(fa.ftCreationTime);   // когда файл появился на диске — установка
                it.company = CompanyOf(it.file);
            }
        }
        it.microsoft = svc::IsMicrosoftCompany(it.company);
        it.installed = it.fileTime ? it.fileTime : it.keyTime;
        it.prot = svc::ProtectOf(n, it.start, it.type, it.group, it.microsoft);
        r.items.push_back(it);
    }
    RegCloseKey(sk);
    std::sort(r.items.begin(), r.items.end(), [](const SvcItem& a, const SvcItem& b) { return svc::Lower(a.name) < svc::Lower(b.name); });
    std::map<std::string, size_t> byName;
    for (size_t i = 0; i < r.items.size(); ++i) byName[svc::Lower(r.items[i].name)] = i;

    // фильтр-драйверы классов устройств
    HKEY ck = nullptr;
    if (RegOpenKeyExW(root, WRaw(cs + "\\Control\\Class").c_str(), 0, KEY_READ, &ck) == ERROR_SUCCESS) {
        std::vector<std::string> guids;
        EnumSubKeys(ck, guids);
        RegCloseKey(ck);
        for (const auto& g : guids) {
            std::string ckey = ClassKey(cs, g);
            const svc::ClassInfo* ci = svc::FindClass(g);
            RegVal cls;
            std::string className = ci ? ci->name : (QueryVal(root, ckey, "Class", cls) ? RegText(cls) : g);
            for (const char* w : {"UpperFilters", "LowerFilters"}) {
                RegVal cur, bk;
                std::vector<std::string> c, b;
                if (QueryVal(root, ckey, w, cur)) c = MultiSz(cur);
                if (QueryVal(root, ckey, std::string("WRBackup_") + w, bk)) b = MultiSz(bk);
                auto add = [&](const std::string& d, bool removed) {
                    SvcFilter f;
                    f.classGuid = g; f.className = className; f.which = w; f.driver = d; f.removed = removed;
                    f.critical = ci && ci->critical;
                    auto s = byName.find(svc::Lower(d));
                    if (s != byName.end()) {
                        SvcItem& si = r.items[s->second];
                        f.company = si.company;
                        f.missing = !si.fileExists;
                        f.standard = svc::IsStandardFilter(d) || si.microsoft;
                        if (!removed) si.filters.push_back({g, w});
                    } else {
                        f.missing = true;
                        f.standard = svc::IsStandardFilter(d);
                    }
                    r.filters.push_back(f);
                };
                for (const auto& d : c) add(d, false);
                for (const auto& d : b) if (!HasName(c, d)) add(d, true);
            }
        }
    }
    RegCloseKey(root);
    ScanDumps(t, r);
    ReadBootLog(t, r);
    ScanPackages(t, r);
    return true;
}

bool SvcSetStart(const Target& t, const SvcItem& it, DWORD start, std::string& err) {
    if (!svc::StartAllowed(it.type, start)) { err = "Такой тип запуска для этой записи недопустим (у служб нет «Загрузка» и «Система»)."; return false; }
    HKEY root = nullptr;
    std::string cs;
    if (!OpenSystem(t, root, cs, err)) return false;
    HKEY k = nullptr;
    LONG x = RegOpenKeyExW(root, WRaw(cs + "\\Services\\" + it.name).c_str(), 0, KEY_READ | KEY_WRITE, &k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); RegCloseKey(root); return false; }
    RegVal st, bk;
    QueryVal(k, "", "Start", st);
    DWORD cur = Dw(st, 3);
    bool hasBk = QueryVal(k, "", "WRStartBackup", bk) && bk.data.size() >= 4;
    DWORD orig = hasBk ? Dw(bk, 3) : cur;
    if (!hasBk && cur != start) RegSetRaw(k, "WRStartBackup", REG_DWORD, DwBytes(cur));   // как было до WinRepair — один раз
    x = RegSetRaw(k, "Start", REG_DWORD, DwBytes(start));
    if (x == ERROR_SUCCESS && start == orig) RegDeleteValueW(k, L"WRStartBackup");      // вернулись к исходному — метка не нужна
    RegFlushKey(k);
    RegCloseKey(k);
    if (x != ERROR_SUCCESS) { err = ErrMsg((DWORD)x); RegCloseKey(root); return false; }
    AuditChange(fmt("Служба/драйвер %s: тип запуска %lu -> %lu (%s)", it.name.c_str(), (unsigned long)cur, (unsigned long)start, t.online ? "работающая Windows" : t.root.c_str()));
    if (start == 4) {
        for (const auto& f : it.filters) {   // отключённый драйвер, оставшийся в списке фильтров, = незагружаемая Windows (0x7B)
            std::string e;
            if (!FilterRemoveIn(root, cs, f.classGuid, f.which, it.name, e)) Logger::I().log(Lvl::Warn, "Фильтр " + it.name + " не убран из " + f.classGuid + ": " + e);
        }
    } else if (cur == 4) {
        ReAddFilters(root, cs, it.name);
    }
    RegFlushKey(root);
    RegCloseKey(root);
    return true;
}

bool SvcRestore(const Target& t, const SvcItem& it, std::string& err) {
    if (!it.hasBackup) { err = "WinRepair не менял тип запуска этой записи."; return false; }
    return SvcSetStart(t, it, it.backupStart, err);
}

bool SvcFilterRemove(const Target& t, const std::string& classGuid, const std::string& which, const std::string& driver, std::string& err) {
    HKEY root = nullptr;
    std::string cs;
    if (!OpenSystem(t, root, cs, err)) return false;
    bool ok = FilterRemoveIn(root, cs, classGuid, which, driver, err);
    RegFlushKey(root);
    RegCloseKey(root);
    return ok;
}

bool SvcFilterRestore(const Target& t, const std::string& classGuid, const std::string& which, const std::string& driver, std::string& err) {
    HKEY root = nullptr;
    std::string cs;
    if (!OpenSystem(t, root, cs, err)) return false;
    bool ok = FilterRestoreIn(root, cs, classGuid, which, driver, err);
    RegFlushKey(root);
    RegCloseKey(root);
    return ok;
}

// Понятный текст кода pnputil/DISM.
std::string PkgCodeText(const Target& t, DWORD code) {
    std::string s = svc::SetupCodeText((uint32_t)code);
    if (s.empty()) s = t.online ? explainExitCode("pnputil", (uint32_t)code, CurrentLang() == Lang::EN) : explainExitCode("dism", (uint32_t)code, CurrentLang() == Lang::EN);
    return fmt("%s: код %lu (0x%08lX) — ", t.online ? "pnputil" : "DISM", (unsigned long)code, (unsigned long)code) + s;
}

bool SvcOpenSystem(const Target& t, HKEY& root, std::string& controlSet, std::string& err) { return OpenSystem(t, root, controlSet, err); }
std::string SvcFileCompany(const std::string& file) { return CompanyOf(file); }
unsigned long long FsTreeSize(const std::string& dir) { return TreeSize(dir); }
bool FsCopyTree(const std::string& src, const std::string& dst, std::string& err) { return CopyTree(src, dst, err); }

std::string SvcPkgBackupRoot(const Target& t) {
    // офлайн — на диск этой Windows (в WinPE диск X: мал), работающая — рядом с программой
    return t.online ? DataDir() + "Backups\\DriverPackages\\" : t.root + (t.root.empty() || t.root.back() == '\\' ? "" : "\\") + "WinRepair_Backups\\DriverPackages\\";
}

bool SvcPkgRemove(Ctx& c, const SvcPackage& p, std::string& err) {
    const Target& t = c.target;
    if (p.removed || p.oem.empty()) { err = "Пакет уже удалён."; return false; }
    if (p.microsoft) { err = "Пакет Microsoft входит в Windows — WinRepair его не удаляет."; return false; }
    if (p.folder.empty() || !IsDir(p.folder)) { err = "Папка пакета в хранилище драйверов не найдена — копию сделать нельзя, пакет не удалён: " + p.oem; return false; }
    std::string root = SvcPkgBackupRoot(t), leaf = p.folder.substr(p.folder.find_last_of('\\') + 1);
    std::string dir = root + Stamp() + "_" + p.oem.substr(0, p.oem.size() - 4);
    unsigned long long need = TreeSize(p.folder);
    MakeDirs(root);
    ULARGE_INTEGER freeB{};
    if (GetDiskFreeSpaceExW(WRaw(root).c_str(), &freeB, nullptr, nullptr) && freeB.QuadPart < need + (64ull << 20)) {
        err = fmt("Мало места для копии пакета: нужно %llu МБ, свободно %llu МБ (%s).", need >> 20, (unsigned long long)(freeB.QuadPart >> 20), root.c_str());
        return false;
    }
    c.info(fmt("Копия пакета %s (%s, %.1f МБ) → %s", p.oem.c_str(), p.origInf.c_str(), need / 1048576.0, dir.c_str()));
    MakeDirs(dir + "\\");
    if (!CopyTree(p.folder, dir + "\\" + leaf, err)) { DeleteTree(dir); err = "Копия пакета не сделана, пакет не удалён: " + err; return false; }
    std::string cmd;
    if (t.online) cmd = "\"" + SysTool("pnputil.exe") + "\" /delete-driver " + p.oem + " /uninstall /force";
    else {
        Hives().unloadVolume(std::string(1, (char)toupper((unsigned char)t.letter())));   // DISM /Image сам загружает кусты этой Windows
        cmd = "\"" + SysTool("dism.exe") + "\" /Image:" + t.root + " /Remove-Driver /Driver:" + p.oem + " /ScratchDir:\"" + c.dismScratch() + "\"";
    }
    ProcResult r = c.run(t.online ? "pnputil /delete-driver" : "DISM /Remove-Driver", cmd, 0);
    bool done = r.started && (r.exitCode == 0 || r.exitCode == 3010);
    if (!done) {   // пакет остался на месте — копия не нужна
        DeleteTree(dir);
        if (r.started)
            AuditChange(fmt("Пакет драйвера %s (%s, %s) НЕ удалён из %s: код %lu (0x%08lX), ничего не изменено", p.oem.c_str(), p.origInf.c_str(), p.provider.c_str(),
                            t.online ? "работающей Windows" : t.root.c_str(), (unsigned long)r.exitCode, (unsigned long)r.exitCode));
        err = !r.started ? std::string("Не удалось запустить ") + (t.online ? "pnputil." : "DISM.") : "Пакет НЕ удалён, ничего не изменено. " + PkgCodeText(t, r.exitCode);
        return false;
    }
    AuditChange(fmt("Пакет драйвера %s (%s, %s) удалён из %s: код %lu, копия %s", p.oem.c_str(), p.origInf.c_str(), p.provider.c_str(), t.online ? "работающей Windows" : t.root.c_str(),
                    (unsigned long)r.exitCode, dir.c_str()));
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    std::string m = "oem=" + p.oem + "\r\ninf=" + p.origInf + "\r\nfolder=" + leaf + "\r\nprovider=" + p.provider + "\r\nclass=" + p.cls +
                    "\r\nclassguid=" + p.classGuid + "\r\ndriverver=" + p.driverVer + "\r\nservices=" + JoinSv(p.services, ",") +
                    "\r\nwindir=" + t.winDir + "\r\nadded=" + std::to_string(p.added) + "\r\nremoved=" + std::to_string(FtU64(now)) + "\r\n";
    WriteText(dir + "\\" + kManifest, m, false);
    c.ok("Пакет " + p.oem + " (" + p.origInf + ") удалён; копия: " + dir);
    return true;
}

bool SvcPkgRestore(Ctx& c, const SvcPackage& p, std::string& err) {
    const Target& t = c.target;
    if (!p.removed) { err = "Пакет не удалялся WinRepair."; return false; }
    std::string inf = p.folder + "\\" + p.origInf;
    if (!PathExists(inf)) { err = "В копии нет файла " + inf; return false; }
    std::string cmd;
    if (t.online) cmd = "\"" + SysTool("pnputil.exe") + "\" /add-driver \"" + inf + "\" /install";
    else {
        Hives().unloadVolume(std::string(1, (char)toupper((unsigned char)t.letter())));
        cmd = "\"" + SysTool("dism.exe") + "\" /Image:" + t.root + " /Add-Driver /Driver:\"" + inf + "\" /ScratchDir:\"" + c.dismScratch() + "\"";
    }
    ProcResult r = c.run(t.online ? "pnputil /add-driver" : "DISM /Add-Driver", cmd, 0);
    // pnputil /install: 3010 — нужна перезагрузка; 259 — драйвер добавлен, но подходящих устройств сейчас нет
    if (!r.started || (r.exitCode != 0 && r.exitCode != 3010 && r.exitCode != 259)) {
        err = !r.started ? std::string("Не удалось запустить ") + (t.online ? "pnputil." : "DISM.") : "Пакет не возвращён. " + PkgCodeText(t, r.exitCode);
        return false;
    }
    AuditChange(fmt("Пакет драйвера %s (%s) возвращён в %s из %s: код %lu", p.oem.c_str(), p.origInf.c_str(), t.online ? "работающую Windows" : t.root.c_str(), p.backupDir.c_str(),
                    (unsigned long)r.exitCode));
    std::vector<uint8_t> b;
    ReadBytes(p.backupDir + "\\" + kManifest, b, 1 << 20);
    WriteText(p.backupDir + "\\" + kManifest, DecodeText(b) + "restored=" + NiceNow() + "\r\n", false);
    c.ok("Пакет " + p.origInf + " возвращён в хранилище драйверов (копия оставлена: " + p.backupDir + ")");
    return true;
}

std::string SvcCsv(const SvcScanResult& r) {
    std::string o = "Имя;Отображаемое имя;Тип;Тип запуска;Производитель;Установлен;Файл;Файл есть;Группа;Изменено WinRepair (было)\r\n";
    for (const auto& i : r.items)
        o += Csv(i.name) + ";" + Csv(i.display) + ";" + svc::TypeText(i.type) + ";" + Csv(svc::StartText(i.start, i.delayed, i.trigger)) + ";" + Csv(i.company) + ";" +
             (i.installed ? FileTimeStr(i.installed) : std::string()) + ";" + Csv(i.file) + ";" + (i.fileExists ? "да" : "НЕТ") + ";" + Csv(i.group) + ";" +
             (i.hasBackup ? svc::StartText(i.backupStart, false, false) : std::string()) + "\r\n";
    o += "\r\nКласс устройств;GUID;Список;Драйвер;Производитель;Состояние\r\n";
    for (const auto& f : r.filters)
        o += Csv(f.className) + ";" + f.classGuid + ";" + f.which + ";" + Csv(f.driver) + ";" + Csv(f.company) + ";" +
             (f.removed ? "убран WinRepair" : f.missing ? "ДРАЙВЕРА НЕТ" : f.standard ? "стандартный" : "сторонний") + "\r\n";
    return o;
}

}  // namespace wr
