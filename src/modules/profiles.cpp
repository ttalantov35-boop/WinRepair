// Профили пользователей: чтение ProfileList, проверка папок и NTUSER.DAT, исправление записей, путь, права,
// пересоздание профиля и перенос данных. Логика анализа — core/profilecheck.h (покрыта тестами).
#include "profiles.h"
#include "../win/offreg.h"
#include "../win/backups.h"

#include <sddl.h>
#include <set>

namespace wr {

namespace {

const char* kPL = "Microsoft\\Windows NT\\CurrentVersion\\ProfileList";

std::string NormPath(std::string p) {
    while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    return toLowerUtf8(p);
}

// Корень SOFTWARE цели: живой HKLM\SOFTWARE или загруженный куст офлайн-Windows (копия куста — при первой загрузке).
struct SoftKey {
    HKEY soft = nullptr;
    ~SoftKey() { if (soft) { RegFlushKey(soft); RegCloseKey(soft); } }
};
bool OpenSoftware(const Target& t, bool write, SoftKey& k, std::string& err) {
    REGSAM acc = write ? KEY_READ | KEY_WRITE : KEY_READ;
    if (t.online) {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, acc, &k.soft) != ERROR_SUCCESS) { k.soft = nullptr; err = "Не удалось открыть HKLM\\SOFTWARE"; return false; }
        return true;
    }
    for (const auto& h : ListHives(t, false)) {
        if (h.label != "SOFTWARE") continue;
        if (!Hives().load(h, err)) return false;
        k.soft = Hives().open(h.mount, acc);
        if (!k.soft) { err = "Не удалось открыть загруженный куст SOFTWARE."; return false; }
        return true;
    }
    err = "Куст SOFTWARE не найден в " + t.winDir;
    return false;
}

bool ReadDword(HKEY k, const char* name, uint32_t& out) {
    RegVal v;
    if (!QueryVal(k, "", name, v) || v.type != REG_DWORD || v.data.size() < 4) return false;
    out = (uint32_t)v.data[0] | ((uint32_t)v.data[1] << 8) | ((uint32_t)v.data[2] << 16) | ((uint32_t)v.data[3] << 24);
    return true;
}

// Заголовок NTUSER.DAT: читаются только первые 4 КБ (файл не изменяется).
HiveHdr ReadHiveHdr(const std::string& file, unsigned long long& size) {
    size = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(W(file).c_str(), GetFileExInfoStandard, &fa)) {
        DWORD e = GetLastError();
        return (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? HiveHdr::Missing : HiveHdr::Unreadable;
    }
    size = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    if (size == 0) return HiveHdr::Empty;
    HANDLE h = CreateFileW(W(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION ? HiveHdr::Locked : HiveHdr::Unreadable;
    std::vector<uint8_t> buf(4096);
    DWORD rd = 0;
    BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &rd, nullptr);
    CloseHandle(h);
    if (!ok) return HiveHdr::Unreadable;
    return CheckRegfHeader(buf.data(), rd);
}

ProfileEntry ReadEntry(HKEY pl, const std::string& key, const Target& t) {
    ProfileEntry e;
    HKEY k = nullptr;
    if (RegOpenKeyExW(pl, W(key).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return e;
    e.present = true;
    e.key = key;
    RegVal v;
    if (QueryVal(k, "", "ProfileImagePath", v)) e.imagePath = RegText(v);
    e.haveState = ReadDword(k, "State", e.state);
    e.haveRef = ReadDword(k, "RefCount", e.refCount);
    uint32_t hi = 0, lo = 0;
    if (ReadDword(k, "LocalProfileLoadTimeHigh", hi) && ReadDword(k, "LocalProfileLoadTimeLow", lo)) e.lastLoad = ((unsigned long long)hi << 32) | lo;
    RegCloseKey(k);
    e.localPath = MapProfilePath(e.imagePath, t.letter(), t.online);
    e.folderExists = !e.localPath.empty() && IsDir(e.localPath);
    e.ntuser = e.folderExists ? ReadHiveHdr(e.localPath + "\\NTUSER.DAT", e.ntuserSize) : HiveHdr::Missing;
    return e;
}

// SID пользователя, под которым запущена программа (онлайн это вошедший пользователь; в WinPE — SYSTEM).
std::string CurrentUserSid() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return "";
    DWORD n = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &n);
    std::string s;
    if (n) {
        std::vector<uint8_t> b(n);
        if (GetTokenInformation(tok, TokenUser, b.data(), n, &n)) {
            LPWSTR str = nullptr;
            if (ConvertSidToStringSidW(((TOKEN_USER*)b.data())->User.Sid, &str)) { s = U(str); LocalFree(str); }
        }
    }
    CloseHandle(tok);
    return s;
}

bool SkipFolder(const std::string& name) {
    std::string l = toLowerUtf8(name);
    return l == "default" || l == "public" || l == "all users" || l == "default user" || l == "defaultapppool" || IsTempPath(name);
}

const ProfileRow* FindRow(const std::vector<ProfileRow>& rows, const std::string& sid) {
    for (const auto& r : rows) if (!r.orphan && toLowerUtf8(r.sid) == toLowerUtf8(sid)) return &r;
    return nullptr;
}

// Свежий снимок и строка профиля для операции (состояние могло измениться с момента показа в окне).
bool RowFor(Ctx& c, const std::string& sid, std::vector<ProfileRow>& rows, const ProfileRow*& r, std::string& err) {
    if (!c.needTarget()) { err = "Целевая Windows не выбрана."; return false; }
    if (!ProfilesScan(c.target, rows, err)) return false;
    r = FindRow(rows, sid);
    if (!r) { err = "Профиль " + sid + " не найден в ProfileList."; return false; }
    return true;
}

// Резервная копия ProfileList перед первым изменением в сеансе.
void BackupProfileList(Ctx& c, HKEY soft) {
    if (!c.target.online) {
        c.info("Копия куста SOFTWARE этой Windows сохранена при его загрузке — возврат кнопкой «Отменить изменения сеанса».");
        return;
    }
    HKEY pl = nullptr;
    if (RegOpenKeyExW(soft, W(kPL).c_str(), 0, KEY_READ, &pl) != ERROR_SUCCESS) return;
    std::string reg;
    ExportRegKey(pl, std::string("HKEY_LOCAL_MACHINE\\SOFTWARE\\") + kPL, reg);
    RegCloseKey(pl);
    std::string f;
    if (BackupRegText(c.target.root, "profilelist", reg, f)) c.info("Резервная копия ветки ProfileList: " + f);
    else c.info("Копия ветки ProfileList уже сохранена в этом сеансе (до первого изменения): " + f);
}

// Переименование ключа: копия дерева под новым именем, затем удаление старого.
LONG RenameKey(HKEY parent, const std::string& from, const std::string& to) {
    HKEY src = nullptr, dst = nullptr;
    LONG r = RegOpenKeyExW(parent, W(from).c_str(), 0, KEY_READ, &src);
    if (r != ERROR_SUCCESS) return r;
    DWORD disp = 0;
    r = RegCreateKeyExW(parent, W(to).c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &dst, &disp);
    if (r != ERROR_SUCCESS) { RegCloseKey(src); return r; }
    if (disp == REG_OPENED_EXISTING_KEY) { RegCloseKey(src); RegCloseKey(dst); return ERROR_ALREADY_EXISTS; }
    r = RegCopyTreeW(src, nullptr, dst);
    RegCloseKey(src);
    RegCloseKey(dst);
    if (r != ERROR_SUCCESS) { RegDelTree(parent, to); return r; }
    return RegDelTree(parent, from);
}

void ResetCounters(Ctx& c, HKEY pl, const std::string& key) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(pl, W(key).c_str(), 0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS) return;
    for (const char* n : {"State", "RefCount"}) {
        uint32_t v = 0;
        if (!ReadDword(k, n, v) || v == 0) continue;
        if (RegSetDword(k, "", n, 0) == ERROR_SUCCESS) AuditChange(fmt("ProfileList\\%s\\%s: %u -> 0", key.c_str(), n, v));
        else c.warn(fmt("Не удалось сбросить %s у %s", n, key.c_str()));
    }
    RegCloseKey(k);
}

std::string Quote(const std::string& s) { return "\"" + s + "\""; }

}  // namespace

std::string ProfilesUsersDir(const Target& t) { return t.root + "Users\\"; }

std::vector<std::string> ProfileCandidateFolders(const Target& t) {
    std::vector<std::string> v;
    std::string users = ProfilesUsersDir(t);
    for (const auto& d : ListDirs(users))
        if (!SkipFolder(d) && PathExists(users + d + "\\NTUSER.DAT")) v.push_back(d);
    std::sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) { return toLowerUtf8(a) < toLowerUtf8(b); });
    return v;
}

bool ProfilesScan(const Target& t, std::vector<ProfileRow>& out, std::string& err) {
    out.clear();
    if (!t.valid) { err = "Целевая Windows не выбрана."; return false; }
    SoftKey sk;
    if (!OpenSoftware(t, false, sk, err)) return false;
    HKEY pl = nullptr;
    if (RegOpenKeyExW(sk.soft, W(kPL).c_str(), 0, KEY_READ, &pl) != ERROR_SUCCESS) { err = "В реестре этой Windows нет раздела ProfileList."; return false; }
    std::vector<std::string> subs;
    EnumSubKeys(pl, subs);
    std::map<std::string, ProfileRow> rows;   // ключ — SID в нижнем регистре
    for (const auto& s : subs) {
        std::string base = BaseSid(s);
        if (!IsUserSid(base)) continue;
        ProfileRow& r = rows[toLowerUtf8(base)];
        if (r.sid.empty() || !IsBakKey(s)) r.sid = base;
        ProfileEntry e = ReadEntry(pl, s, t);
        if (IsBakKey(s)) r.bak = e; else r.main = e;
    }
    RegCloseKey(pl);

    std::string cur = t.online ? toLowerUtf8(CurrentUserSid()) : "";
    std::set<std::string> used;
    for (auto& kv : rows) {
        ProfileRow& r = kv.second;
        r.diag = AnalyzeProfile(r.main, r.bak, t.online);
        const ProfileEntry& e = r.eff();
        r.name = LastComponent(e.imagePath);
        if (r.name.empty()) r.name = r.sid;
        r.folder = e.folderExists ? e.localPath : "";
        r.current = !cur.empty() && kv.first == cur;
        for (const ProfileEntry* x : {&r.main, &r.bak})
            if (x->present && !x->localPath.empty()) used.insert(NormPath(x->localPath));
        out.push_back(r);
    }
    // папки с NTUSER.DAT без записи в реестре: источник данных для переноса или кандидат для «Изменить путь…»
    std::string users = ProfilesUsersDir(t);
    for (const auto& d : ListDirs(users)) {
        if (SkipFolder(d)) continue;
        std::string p = users + d;
        if (!PathExists(p + "\\NTUSER.DAT") || used.count(NormPath(p))) continue;
        ProfileRow r;
        r.orphan = true;
        r.name = d;
        r.folder = p;
        r.main.localPath = p;
        r.main.imagePath = p;
        r.main.folderExists = true;
        r.main.ntuser = ReadHiveHdr(p + "\\NTUSER.DAT", r.main.ntuserSize);
        out.push_back(r);
    }
    std::stable_sort(out.begin(), out.end(), [](const ProfileRow& a, const ProfileRow& b) {
        if (a.orphan != b.orphan) return !a.orphan;
        if (a.diag.sev != b.diag.sev) return a.diag.sev > b.diag.sev;
        return toLowerUtf8(a.name) < toLowerUtf8(b.name);
    });
    return true;
}

bool ProfileFixKey(Ctx& c, const std::string& sid, std::string& err) {
    std::vector<ProfileRow> rows;
    const ProfileRow* r = nullptr;
    if (!RowFor(c, sid, rows, r, err)) return false;
    if (r->current) { err = "Это профиль пользователя, под которым выполнен вход. Исправьте его из WinPE/WinRE или под другой учётной записью администратора."; return false; }
    if (r->diag.fix == ProfFix::None) {
        c.info("Профиль «" + r->name + "»: исправлять запись в реестре не требуется.");
        if (!r->diag.advice.empty()) c.info(r->diag.advice);
        return true;
    }
    SoftKey sk;
    if (!OpenSoftware(c.target, true, sk, err)) return false;
    BackupProfileList(c, sk.soft);
    HKEY pl = nullptr;
    if (RegOpenKeyExW(sk.soft, W(kPL).c_str(), 0, KEY_READ | KEY_WRITE, &pl) != ERROR_SUCCESS) { err = "Не удалось открыть ProfileList на запись."; return false; }

    c.info("План: " + r->diag.fixPlan);
    std::string keep;
    LONG e = ERROR_SUCCESS;
    const std::string mainKey = r->sid;
    switch (r->diag.fix) {
        case ProfFix::KeepBak: {
            // сначала временное имя для лишней записи — при ошибке всё возвращается как было
            std::string hold = mainKey + ".wrold";
            RegDelTree(pl, hold);
            e = RenameKey(pl, r->main.key, hold);
            if (e != ERROR_SUCCESS) { err = "Не удалось убрать лишнюю запись " + r->main.key + ": " + ErrMsg((DWORD)e); break; }
            e = RenameKey(pl, r->bak.key, mainKey);
            if (e != ERROR_SUCCESS) {
                RenameKey(pl, hold, r->main.key);
                err = "Не удалось переименовать " + r->bak.key + ": " + ErrMsg((DWORD)e);
                break;
            }
            RegDelTree(pl, hold);
            AuditChange("ProfileList: удалена запись " + r->main.key + " (" + r->main.imagePath + "), " + r->bak.key + " -> " + mainKey + " (" + r->bak.imagePath + ")");
            keep = mainKey;
            break;
        }
        case ProfFix::KeepMain:
            e = RegDelTree(pl, r->bak.key);
            if (e != ERROR_SUCCESS) { err = "Не удалось удалить запись " + r->bak.key + ": " + ErrMsg((DWORD)e); break; }
            AuditChange("ProfileList: удалена лишняя запись " + r->bak.key + " (" + r->bak.imagePath + ")");
            keep = r->main.key;
            break;
        case ProfFix::RenameBak:
            e = RenameKey(pl, r->bak.key, mainKey);
            if (e != ERROR_SUCCESS) { err = "Не удалось переименовать " + r->bak.key + ": " + ErrMsg((DWORD)e); break; }
            AuditChange("ProfileList: " + r->bak.key + " -> " + mainKey + " (" + r->bak.imagePath + ")");
            keep = mainKey;
            break;
        case ProfFix::ResetCounters:
            keep = r->main.key;
            break;
        default: break;
    }
    if (!keep.empty()) ResetCounters(c, pl, keep);
    RegFlushKey(pl);
    RegCloseKey(pl);
    if (keep.empty()) return false;
    c.ok("Профиль «" + r->name + "» исправлен. При следующем входе Windows загрузит его из " + r->eff().imagePath + ".");
    if (c.target.online) c.info("Если пользователь сейчас вошёл во временный профиль — пусть выйдет из системы (или перезагрузите компьютер) и войдёт снова.");
    return true;
}

bool ProfileSetPath(Ctx& c, const std::string& sid, const std::string& folderName, std::string& err) {
    std::vector<ProfileRow> rows;
    const ProfileRow* r = nullptr;
    if (!RowFor(c, sid, rows, r, err)) return false;
    if (r->current) { err = "Это профиль пользователя, под которым выполнен вход: путь можно менять только когда он не загружен."; return false; }
    const ProfileEntry& e = r->eff();
    if (!e.present) { err = "У профиля нет записи в реестре."; return false; }
    if (folderName.empty() || folderName.find_first_of("\\/:*?\"<>|") != std::string::npos) { err = "Некорректное имя папки: " + folderName; return false; }
    std::string parent = ParentPath(e.imagePath);
    if (parent.empty()) parent = "%SystemDrive%\\Users";
    std::string np = parent + "\\" + folderName;
    std::string local = MapProfilePath(np, c.target.letter(), c.target.online);
    if (!IsDir(local)) { err = "Папка не найдена: " + local; return false; }
    if (!PathExists(local + "\\NTUSER.DAT")) { err = "В папке " + local + " нет NTUSER.DAT — это не папка профиля."; return false; }
    for (const auto& o : rows) {
        if (o.orphan || toLowerUtf8(o.sid) == toLowerUtf8(r->sid)) continue;
        for (const ProfileEntry* x : {&o.main, &o.bak})
            if (x->present && NormPath(x->localPath) == NormPath(local)) { err = "Эта папка уже указана в профиле «" + o.name + "» (" + o.sid + ")."; return false; }
    }
    if (toLowerUtf8(np) == toLowerUtf8(e.imagePath)) { c.info("Путь профиля уже такой: " + np); return true; }

    SoftKey sk;
    if (!OpenSoftware(c.target, true, sk, err)) return false;
    BackupProfileList(c, sk.soft);
    HKEY pl = nullptr;
    if (RegOpenKeyExW(sk.soft, W(kPL).c_str(), 0, KEY_READ | KEY_WRITE, &pl) != ERROR_SUCCESS) { err = "Не удалось открыть ProfileList на запись."; return false; }
    LONG w = RegSetString(pl, e.key, "ProfileImagePath", np, REG_EXPAND_SZ);
    RegFlushKey(pl);
    RegCloseKey(pl);
    if (w != ERROR_SUCCESS) { err = "Не удалось записать ProfileImagePath: " + ErrMsg((DWORD)w); return false; }
    AuditChange("ProfileList\\" + e.key + "\\ProfileImagePath: '" + e.imagePath + "' -> '" + np + "'");
    c.ok("Путь профиля «" + r->name + "» изменён: " + np);
    if (r->main.present && r->bak.present) c.info("У профиля две записи (.bak) — после смены пути нажмите «Исправить запись профиля».");
    return true;
}

bool ProfileFixAcl(Ctx& c, const std::string& sid, std::string& err) {
    std::vector<ProfileRow> rows;
    const ProfileRow* r = nullptr;
    if (!RowFor(c, sid, rows, r, err)) return false;
    if (r->folder.empty()) { err = "Папка профиля не найдена — сначала исправьте путь."; return false; }
    std::string icacls = SysTool("icacls.exe");
    std::string dir = BackupDirFor(r->folder, "acl");
    std::string safe;
    for (char ch : r->name) safe += (strchr("\\/:*?\"<>| ", ch) ? '_' : ch);
    std::string save = dir + "profile_" + safe + "_" + Stamp() + ".acl";
    ProcResult s = c.run("icacls /save (копия прав)", Quote(icacls) + " " + Quote(r->folder) + " /save " + Quote(save) + " /T /C /Q", 0);
    if (c.cancelled()) { err = "Прервано пользователем."; return false; }
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(W(save).c_str(), GetFileExInfoStandard, &fa) || (fa.nFileSizeLow == 0 && fa.nFileSizeHigh == 0)) {
        err = "Не удалось сохранить текущие права (icacls /save), изменение отменено.";
        if (!s.output.empty()) c.warn(truncUtf8(s.output, 300));
        return false;
    }
    RecordSessionChange("acl", "Права папки профиля " + r->name, ParentPath(r->folder), save);
    c.info("Копия прав сохранена: " + save);

    // полный доступ пользователю, SYSTEM и Администраторам; владелец — пользователь. /L — ссылки (junction) не обходятся.
    std::string who = "*" + r->sid;
    ProcResult g = c.run("icacls /grant", Quote(icacls) + " " + Quote(r->folder) + " /grant " + who + ":(OI)(CI)F *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F /T /C /L /Q", 0);
    if (c.cancelled()) { err = "Прервано пользователем."; return false; }
    ProcResult o = c.run("icacls /setowner", Quote(icacls) + " " + Quote(r->folder) + " /setowner " + who + " /T /C /L /Q", 0);
    AuditChange("Права папки профиля " + r->folder + ": полный доступ и владелец " + r->sid + " (копия: " + save + ")");
    if (g.exitCode != 0 || o.exitCode != 0)
        c.warn("Часть файлов не обработана (заняты или повреждены) — подробности выше в журнале. Остальные права исправлены.");
    else c.ok("Права папки профиля «" + r->name + "» исправлены: полный доступ пользователя, SYSTEM и Администраторов, владелец — пользователь.");
    return true;
}

bool ProfileRecreate(Ctx& c, const std::string& sid, std::string& err) {
    std::vector<ProfileRow> rows;
    const ProfileRow* r = nullptr;
    if (!RowFor(c, sid, rows, r, err)) return false;
    if (r->current) { err = "Нельзя пересоздать профиль пользователя, под которым выполнен вход."; return false; }
    std::string moved;
    if (!r->folder.empty()) {
        // кусты этого профиля, загруженные WinRepair (окно реестра, автозагрузка), держат файлы — выгрузить
        std::string pre = NormPath(r->folder) + "\\";
        for (const HiveInfo& h : Hives().loadedInfo())
            if (toLowerUtf8(h.file).rfind(pre, 0) == 0) Hives().unload(h.mount);
        moved = r->folder + ".old_" + Stamp();
        if (!MoveFileW(W(r->folder).c_str(), W(moved).c_str())) {
            err = "Не удалось переименовать папку профиля " + r->folder + ": " + ErrMsg(GetLastError()) +
                  ". Закройте окна, где открыты файлы этого профиля (реестр, проводник), и повторите.";
            return false;
        }
        RecordSessionChange("quarantine", "Папка профиля " + r->name, r->folder, moved);
        AuditChange("Папка профиля переименована: " + r->folder + " -> " + moved);
        c.info("Старая папка профиля сохранена: " + moved);
    }
    SoftKey sk;
    if (!OpenSoftware(c.target, true, sk, err)) return false;
    BackupProfileList(c, sk.soft);
    HKEY pl = nullptr;
    if (RegOpenKeyExW(sk.soft, W(kPL).c_str(), 0, KEY_READ | KEY_WRITE, &pl) != ERROR_SUCCESS) { err = "Не удалось открыть ProfileList на запись."; return false; }
    for (const ProfileEntry* x : {&r->main, &r->bak}) {
        if (!x->present) continue;
        LONG e = RegDelTree(pl, x->key);
        if (e == ERROR_SUCCESS) AuditChange("ProfileList: удалена запись " + x->key + " (" + x->imagePath + ")");
        else c.warn("Не удалось удалить запись " + x->key + ": " + ErrMsg((DWORD)e));
    }
    RegFlushKey(pl);
    RegCloseKey(pl);
    c.ok("Профиль «" + r->name + "» будет создан заново при следующем входе пользователя (пароль и учётная запись не меняются).");
    if (!moved.empty()) c.info("После входа перенесите документы кнопкой «Перенести данные…» из папки " + moved + ".");
    return true;
}

bool ProfileMigrate(Ctx& c, const std::string& srcDir, const std::string& dstDir, std::string& err) {
    std::string s = srcDir, d = dstDir;
    while (!s.empty() && s.back() == '\\') s.pop_back();
    while (!d.empty() && d.back() == '\\') d.pop_back();
    if (!IsDir(s)) { err = "Папка-источник не найдена: " + s; return false; }
    if (!IsDir(d)) { err = "Папка профиля назначения не найдена: " + d; return false; }
    std::string ls = toLowerUtf8(s) + "\\", ld = toLowerUtf8(d) + "\\";
    if (ls == ld || ld.rfind(ls, 0) == 0 || ls.rfind(ld, 0) == 0) { err = "Источник и назначение совпадают или вложены друг в друга."; return false; }
    std::string robo = SysTool("robocopy.exe");
    if (!PathExists(robo) && FindInPath("robocopy.exe").empty()) { err = "robocopy.exe нет в этой среде — скопируйте папки вручную в офлайн-проводнике."; return false; }
    int done = 0, failed = 0;
    for (const char* f : ProfileDataFolders()) {
        if (c.cancelled()) { err = "Прервано пользователем."; return false; }
        std::string from = s + "\\" + f;
        if (!IsDir(from)) continue;
        // без замены: существующие файлы назначения не трогаются (/XC /XN /XO); права наследуются от нового профиля
        ProcResult p = c.run(std::string("Перенос: ") + f,
                             Quote(robo) + " " + Quote(from) + " " + Quote(d + "\\" + f) + " /E /XJ /R:1 /W:1 /COPY:DAT /DCOPY:T /XC /XN /XO /NP /NJH /NFL /NDL", 0);
        if (p.started && p.exitCode < 8) ++done;
        else { ++failed; c.warn(std::string("Папка ") + f + fmt(": robocopy завершился с кодом %lu", (unsigned long)p.exitCode)); }
    }
    AuditChange("Перенос данных профиля: " + s + " -> " + d + fmt(" (папок: %d, с ошибками: %d)", done, failed));
    if (!done && !failed) { c.info("В папке-источнике нет папок с данными (Рабочий стол, Документы, Загрузки…)."); return true; }
    if (failed) c.warn(fmt("Перенесено папок: %d, с ошибками: %d. Файлы назначения не перезаписывались.", done, failed));
    else c.ok(fmt("Перенесено папок: %d. Существующие файлы в новом профиле не перезаписывались; старая папка не изменена.", done));
    return true;
}

}  // namespace wr
