// Локальные учётные записи: онлайн — NetUser*/NetLocalGroup* (netapi32 загружается динамически), офлайн — SAM (sampwd.*).
#include "accounts.h"
#include "sampwd.h"
#include "../win/offreg.h"

#include <lm.h>
#include <sddl.h>

namespace wr {

namespace {

// ---- netapi32: загрузка по требованию (в урезанных WinPE библиотеки может не быть — программа всё равно запустится) ----
struct NetApi {
    typedef DWORD(WINAPI* UserEnum_t)(LPCWSTR, DWORD, DWORD, LPBYTE*, DWORD, LPDWORD, LPDWORD, PDWORD);
    typedef DWORD(WINAPI* UserGetInfo_t)(LPCWSTR, LPCWSTR, DWORD, LPBYTE*);
    typedef DWORD(WINAPI* UserSetInfo_t)(LPCWSTR, LPCWSTR, DWORD, LPBYTE, LPDWORD);
    typedef DWORD(WINAPI* UserAdd_t)(LPCWSTR, DWORD, LPBYTE, LPDWORD);
    typedef DWORD(WINAPI* UserGetLocalGroups_t)(LPCWSTR, LPCWSTR, DWORD, DWORD, LPBYTE*, DWORD, LPDWORD, LPDWORD);
    typedef DWORD(WINAPI* GroupMembers_t)(LPCWSTR, LPCWSTR, DWORD, LPBYTE, DWORD);
    typedef DWORD(WINAPI* BufFree_t)(LPVOID);
    typedef DWORD(WINAPI* UserDel_t)(LPCWSTR, LPCWSTR);
    HMODULE h = nullptr;
    UserEnum_t UserEnum = nullptr;
    UserGetInfo_t UserGetInfo = nullptr;
    UserSetInfo_t UserSetInfo = nullptr;
    UserAdd_t UserAdd = nullptr;
    UserGetLocalGroups_t UserGetLocalGroups = nullptr;
    GroupMembers_t GroupAdd = nullptr, GroupDel = nullptr;
    BufFree_t BufFree = nullptr;
    UserDel_t UserDel = nullptr;
    bool ok() const { return UserEnum && UserGetInfo && UserSetInfo && UserAdd && UserGetLocalGroups && GroupAdd && GroupDel && BufFree; }
};
NetApi& Net() {
    static NetApi a;
    static bool tried = false;
    if (!tried) {
        tried = true;
        a.h = LoadLibraryW(L"netapi32.dll");
        if (a.h) {
            a.UserEnum = (NetApi::UserEnum_t)(void*)GetProcAddress(a.h, "NetUserEnum");
            a.UserGetInfo = (NetApi::UserGetInfo_t)(void*)GetProcAddress(a.h, "NetUserGetInfo");
            a.UserSetInfo = (NetApi::UserSetInfo_t)(void*)GetProcAddress(a.h, "NetUserSetInfo");
            a.UserAdd = (NetApi::UserAdd_t)(void*)GetProcAddress(a.h, "NetUserAdd");
            a.UserGetLocalGroups = (NetApi::UserGetLocalGroups_t)(void*)GetProcAddress(a.h, "NetUserGetLocalGroups");
            a.GroupAdd = (NetApi::GroupMembers_t)(void*)GetProcAddress(a.h, "NetLocalGroupAddMembers");
            a.GroupDel = (NetApi::GroupMembers_t)(void*)GetProcAddress(a.h, "NetLocalGroupDelMembers");
            a.BufFree = (NetApi::BufFree_t)(void*)GetProcAddress(a.h, "NetApiBufferFree");
            a.UserDel = (NetApi::UserDel_t)(void*)GetProcAddress(a.h, "NetUserDel");
        }
    }
    return a;
}

std::string NetErr(DWORD e) {
    switch (e) {
        case 2221: return "учётная запись не найдена";
        case 2224: return "учётная запись с таким именем уже существует";
        case 2245: return "пароль не соответствует политике паролей (длина, сложность, история)";
        case 2220: return "группа не найдена";
        case 2452: return "нельзя убрать последнего администратора";
        case 1377: return "учётная запись не состоит в этой группе";
        case 1378: return "учётная запись уже состоит в этой группе";
        case 1387: return "учётная запись не найдена";
        case 5: return "отказано в доступе (нужны права администратора)";
        default: return ErrMsg(e) + fmt(" (код %lu)", (unsigned long)e);
    }
}

// Имя группы «Администраторы» на языке этой Windows (по SID S-1-5-32-544).
std::wstring AdminGroupName() {
    PSID sid = nullptr;
    std::wstring name = L"Administrators";
    if (ConvertStringSidToSidW(L"S-1-5-32-544", &sid)) {
        wchar_t n[256], d[256];
        DWORD cn = 256, cd = 256;
        SID_NAME_USE use;
        if (LookupAccountSidW(nullptr, sid, n, &cn, d, &cd, &use)) name = n;
        LocalFree(sid);
    }
    return name;
}

// SID локальной учётной записи (двоичный) по имени.
bool UserSid(const std::string& name, std::vector<uint8_t>& sid, std::string& text) {
    DWORD cb = 0, cd = 0;
    SID_NAME_USE use;
    std::wstring w = WRaw(name);
    LookupAccountNameW(nullptr, w.c_str(), nullptr, &cb, nullptr, &cd, &use);
    if (!cb) return false;
    sid.assign(cb, 0);
    std::wstring dom(cd + 1, L'\0');
    if (!LookupAccountNameW(nullptr, w.c_str(), sid.data(), &cb, &dom[0], &cd, &use)) return false;
    LPWSTR s = nullptr;
    if (ConvertSidToStringSidW(sid.data(), &s)) { text = U(s); LocalFree(s); }
    return true;
}

std::string CurrentUserName() {
    wchar_t n[257];
    DWORD c = 257;
    return GetUserNameW(n, &c) ? U(n) : std::string();
}

bool ListOnline(std::vector<LocalAccount>& out, std::string& err) {
    NetApi& n = Net();
    if (!n.ok()) { err = "Системная библиотека учётных записей (netapi32.dll) недоступна в этой среде."; return false; }
    std::string cur = toLowerUtf8(CurrentUserName());
    std::string adm = toLowerUtf8(U(AdminGroupName()));
    DWORD resume = 0, st;
    do {
        LPBYTE buf = nullptr;
        DWORD read = 0, total = 0;
        st = n.UserEnum(nullptr, 3, FILTER_NORMAL_ACCOUNT, &buf, MAX_PREFERRED_LENGTH, &read, &total, &resume);
        if (st != NERR_Success && st != ERROR_MORE_DATA) { err = "NetUserEnum: " + NetErr(st); return false; }
        auto* u = (USER_INFO_3*)buf;
        for (DWORD i = 0; u && i < read; ++i) {
            LocalAccount a;
            a.name = U(u[i].usri3_name);
            a.fullName = u[i].usri3_full_name ? U(u[i].usri3_full_name) : "";
            a.comment = u[i].usri3_comment ? U(u[i].usri3_comment) : "";
            a.rid = u[i].usri3_user_id;
            a.disabled = (u[i].usri3_flags & UF_ACCOUNTDISABLE) != 0;
            a.locked = (u[i].usri3_flags & UF_LOCKOUT) != 0;
            a.noExpire = (u[i].usri3_flags & UF_DONT_EXPIRE_PASSWD) != 0;
            a.builtinAdmin = a.rid == 500;
            a.guest = a.rid == 501;
            a.service = a.rid == 503 || a.rid == 504;
            if (u[i].usri3_last_logon) a.lastLogon = ((unsigned long long)u[i].usri3_last_logon + 11644473600ULL) * 10000000ULL;
            a.logons = (int)u[i].usri3_num_logons;
            a.current = !cur.empty() && toLowerUtf8(a.name) == cur;
            std::vector<uint8_t> sid;
            UserSid(a.name, sid, a.sid);
            LPBYTE gb = nullptr;
            DWORD gr = 0, gt = 0;
            if (n.UserGetLocalGroups(nullptr, u[i].usri3_name, 0, LG_INCLUDE_INDIRECT, &gb, MAX_PREFERRED_LENGTH, &gr, &gt) == NERR_Success && gb) {
                auto* g = (LOCALGROUP_USERS_INFO_0*)gb;
                for (DWORD k = 0; k < gr; ++k) a.groups.push_back(U(g[k].lgrui0_name));
                n.BufFree(gb);
            }
            for (const auto& g : a.groups) if (toLowerUtf8(g) == adm) a.admin = true;
            out.push_back(a);
        }
        if (buf) n.BufFree(buf);
    } while (st == ERROR_MORE_DATA);
    return true;
}

bool ListOffline(const Target& t, std::vector<LocalAccount>& out, std::string& err) {
    std::vector<SamAccount> sa;
    if (!SamListAccounts(t, sa, err)) return false;
    std::vector<unsigned> admins;
    std::vector<std::string> others;
    std::string e2;
    bool haveAdm = SamAdminRids(t, admins, others, e2);
    for (const auto& s : sa) {
        LocalAccount a;
        a.name = s.name;
        a.fullName = s.fullName;
        a.rid = s.rid;
        a.disabled = s.disabled;
        a.locked = s.locked;
        a.noExpire = s.pwdNoExpire;
        a.builtinAdmin = s.builtinAdmin;
        a.guest = s.guest;
        a.service = s.rid == 503 || s.rid == 504;
        a.microsoft = s.microsoft;
        a.hasPassword = s.hasPassword ? 1 : 0;
        if (haveAdm) for (unsigned r : admins) if (r == s.rid) a.admin = true;
        out.push_back(a);
    }
    return true;
}

int EnabledAdmins(const std::vector<LocalAccount>& v) {
    int n = 0;
    for (const auto& a : v) if (a.admin && !a.disabled) ++n;
    return n;
}

void Wipe(std::string& s) { for (auto& ch : s) ch = 0; s.clear(); }
void Wipe(std::wstring& s) { for (auto& ch : s) ch = 0; s.clear(); }

}  // namespace

const char* AcctOpText(AcctOp op) {
    switch (op) {
        case AcctOp::Enable: return "включить";
        case AcctOp::Disable: return "отключить";
        case AcctOp::Unlock: return "разблокировать";
        case AcctOp::AdminAdd: return "добавить в группу «Администраторы»";
        case AcctOp::AdminRemove: return "убрать из группы «Администраторы»";
        case AcctOp::NoExpireOn: return "включить «пароль не истекает»";
        default: return "выключить «пароль не истекает»";
    }
}
bool AcctOpOfflineOk(AcctOp op) { return op == AcctOp::Enable || op == AcctOp::Disable || op == AcctOp::Unlock; }

bool AccountsList(const Target& t, std::vector<LocalAccount>& out, std::string& err) {
    out.clear();
    if (!t.valid) { err = "Целевая Windows не выбрана."; return false; }
    bool ok = t.online ? ListOnline(out, err) : ListOffline(t, out, err);
    std::stable_sort(out.begin(), out.end(), [](const LocalAccount& a, const LocalAccount& b) {
        if (a.service != b.service) return !a.service;
        if (a.builtinAdmin != b.builtinAdmin) return a.builtinAdmin;
        return toLowerUtf8(a.name) < toLowerUtf8(b.name);
    });
    return ok;
}

bool AccountApply(Ctx& c, const std::string& name, unsigned rid, AcctOp op, std::string& err) {
    if (!c.needTarget()) { err = "Целевая Windows не выбрана."; return false; }
    std::vector<LocalAccount> v;
    if (!AccountsList(c.target, v, err)) return false;
    const LocalAccount* a = nullptr;
    for (const auto& x : v) if (x.rid == rid && toLowerUtf8(x.name) == toLowerUtf8(name)) a = &x;
    if (!a) { err = "Учётная запись «" + name + "» не найдена."; return false; }
    bool lastAdmin = a->admin && !a->disabled && EnabledAdmins(v) <= 1;
    if ((op == AcctOp::Disable || op == AcctOp::AdminRemove) && lastAdmin) {
        err = "«" + a->name + "» — единственный включённый администратор. Сначала включите или создайте другого администратора, иначе в систему будет не войти с правами администратора.";
        return false;
    }
    if ((op == AcctOp::Disable || op == AcctOp::AdminRemove) && a->current) {
        err = "Это учётная запись, под которой выполнен вход: её нельзя отключить или лишить прав администратора отсюда.";
        return false;
    }
    std::string what = AcctOpText(op);
    if (!c.target.online) {
        if (!AcctOpOfflineOk(op)) {
            err = "Для офлайн-Windows доступны только «Включить», «Отключить» и «Разблокировать». Чтобы получить администратора: включите встроенного Администратора и снимите ему пароль в окне «Снятие пароля».";
            return false;
        }
        SamOp so = op == AcctOp::Enable ? SamOp::Enable : op == AcctOp::Disable ? SamOp::Disable : SamOp::Unlock;
        return SamApply(c, rid, so, err);
    }

    NetApi& n = Net();
    if (!n.ok()) { err = "Системная библиотека учётных записей (netapi32.dll) недоступна в этой среде."; return false; }
    std::wstring wn = WRaw(a->name);
    DWORD st = NERR_Success;
    if (op == AcctOp::AdminAdd || op == AcctOp::AdminRemove) {
        std::vector<uint8_t> sid;
        std::string sidText;
        if (!UserSid(a->name, sid, sidText)) { err = "Не удалось определить SID учётной записи «" + a->name + "»."; return false; }
        LOCALGROUP_MEMBERS_INFO_0 m{};
        m.lgrmi0_sid = sid.data();
        std::wstring g = AdminGroupName();
        st = (op == AcctOp::AdminAdd ? n.GroupAdd : n.GroupDel)(nullptr, g.c_str(), 0, (LPBYTE)&m, 1);
    } else {
        LPBYTE buf = nullptr;
        st = n.UserGetInfo(nullptr, wn.c_str(), 1, &buf);   // USER_INFO_1: текущие флаги
        if (st != NERR_Success || !buf) { err = "NetUserGetInfo: " + NetErr(st); return false; }
        DWORD flags = ((USER_INFO_1*)buf)->usri1_flags;
        n.BufFree(buf);
        DWORD nf = flags;
        if (op == AcctOp::Enable) nf &= ~(DWORD)UF_ACCOUNTDISABLE;
        if (op == AcctOp::Disable) nf |= UF_ACCOUNTDISABLE;
        if (op == AcctOp::Unlock) nf &= ~(DWORD)UF_LOCKOUT;
        if (op == AcctOp::NoExpireOn) nf |= UF_DONT_EXPIRE_PASSWD;
        if (op == AcctOp::NoExpireOff) nf &= ~(DWORD)UF_DONT_EXPIRE_PASSWD;
        if (nf == flags) { c.info("«" + a->name + "»: изменять нечего — состояние уже соответствует."); return true; }
        USER_INFO_1008 ui{};
        ui.usri1008_flags = nf;
        DWORD pe = 0;
        st = n.UserSetInfo(nullptr, wn.c_str(), 1008, (LPBYTE)&ui, &pe);
    }
    if (st != NERR_Success) { err = "Не удалось выполнить «" + what + "» для «" + a->name + "»: " + NetErr(st); return false; }
    AuditChange("Учётная запись «" + a->name + "» (" + c.target.label + "): " + what);
    c.ok("Готово: «" + a->name + "» — " + what + ".");
    if (op == AcctOp::AdminAdd || op == AcctOp::AdminRemove) c.info("Права администратора применяются при следующем входе этой учётной записи.");
    return true;
}

bool AccountCreateAdmin(Ctx& c, const std::string& name, const std::string& fullName, std::string password, bool noExpire, std::string& err) {
    struct W_ { std::string& p; ~W_() { Wipe(p); } } wipe{password};
    if (!c.target.online) { err = "Создание учётной записи доступно только для текущей (работающей) Windows."; return false; }
    if (name.empty() || name.size() > 20 || name.find_first_of("\"/\\[]:;|=,+*?<>@") != std::string::npos) {
        err = "Недопустимое имя: до 20 символов, без \" / \\ [ ] : ; | = , + * ? < > @";
        return false;
    }
    NetApi& n = Net();
    if (!n.ok()) { err = "Системная библиотека учётных записей (netapi32.dll) недоступна в этой среде."; return false; }
    std::wstring wn = WRaw(name), wp = WRaw(password), wf = WRaw(fullName);
    USER_INFO_1 ui{};
    ui.usri1_name = &wn[0];
    ui.usri1_password = &wp[0];
    ui.usri1_priv = USER_PRIV_USER;
    ui.usri1_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT | (noExpire ? UF_DONT_EXPIRE_PASSWD : 0);
    DWORD pe = 0;
    DWORD st = n.UserAdd(nullptr, 1, (LPBYTE)&ui, &pe);
    Wipe(wp);
    if (st != NERR_Success) { err = "Не удалось создать учётную запись «" + name + "»: " + NetErr(st); return false; }
    AuditChange("Создана локальная учётная запись «" + name + "» (" + c.target.label + ")");
    if (!wf.empty()) {
        USER_INFO_1011 fi{};
        fi.usri1011_full_name = &wf[0];
        n.UserSetInfo(nullptr, wn.c_str(), 1011, (LPBYTE)&fi, &pe);
    }
    std::vector<uint8_t> sid;
    std::string sidText;
    DWORD gs = ERROR_NONE_MAPPED;
    if (UserSid(name, sid, sidText)) {
        LOCALGROUP_MEMBERS_INFO_0 m{};
        m.lgrmi0_sid = sid.data();
        std::wstring g = AdminGroupName();
        gs = n.GroupAdd(nullptr, g.c_str(), 0, (LPBYTE)&m, 1);
    }
    if (gs != NERR_Success && gs != 1378) {
        err = "Учётная запись «" + name + "» создана, но не добавлена в «Администраторы»: " + NetErr(gs) + ". Добавьте её кнопкой «Сделать администратором».";
        return false;
    }
    AuditChange("Учётная запись «" + name + "» добавлена в группу «Администраторы»");
    c.ok("Создан локальный администратор «" + name + "». Пароль в журнал не записывается.");
    return true;
}

bool AccountSetPassword(Ctx& c, const std::string& name, std::string password, std::string& err) {
    struct W_ { std::string& p; ~W_() { Wipe(p); } } wipe{password};
    if (!c.target.online) { err = "Задать пароль можно только в текущей (работающей) Windows. Для офлайн-Windows — окно «Снятие пароля» (вход с пустым паролем)."; return false; }
    NetApi& n = Net();
    if (!n.ok()) { err = "Системная библиотека учётных записей (netapi32.dll) недоступна в этой среде."; return false; }
    std::wstring wn = WRaw(name), wp = WRaw(password);
    USER_INFO_1003 ui{};
    ui.usri1003_password = &wp[0];
    DWORD pe = 0;
    DWORD st = n.UserSetInfo(nullptr, wn.c_str(), 1003, (LPBYTE)&ui, &pe);
    Wipe(wp);
    if (st != NERR_Success) { err = "Не удалось задать пароль для «" + name + "»: " + NetErr(st); return false; }
    AuditChange("Задан новый пароль учётной записи «" + name + "» (" + c.target.label + "); пароль не записывается");
    c.ok("Новый пароль для «" + name + "» задан. Пароль в журнал не записывается.");
    return true;
}

std::string AccountProfileDir(const std::string& sid) {
    if (sid.empty()) return "";
    return RegStr(HKEY_LOCAL_MACHINE, ("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\" + sid).c_str(), "ProfileImagePath");
}

bool AccountDelete(Ctx& c, const std::string& name, unsigned rid, std::string& err) {
    if (!c.needTarget()) { err = "Целевая Windows не выбрана."; return false; }
    if (!c.target.online) { err = "Удаление учётной записи доступно только для текущей (работающей) Windows. Для офлайн-Windows учётную запись можно отключить."; return false; }
    std::vector<LocalAccount> v;
    if (!AccountsList(c.target, v, err)) return false;
    const LocalAccount* a = nullptr;
    for (const auto& x : v) if (x.rid == rid && toLowerUtf8(x.name) == toLowerUtf8(name)) a = &x;
    if (!a) { err = "Учётная запись «" + name + "» не найдена."; return false; }
    if (a->builtinAdmin || a->guest || a->service) { err = "Встроенные и служебные учётные записи не удаляются — их можно только отключить."; return false; }
    if (a->current) { err = "Нельзя удалить учётную запись, под которой выполнен вход."; return false; }
    if (a->admin && !a->disabled && EnabledAdmins(v) <= 1) {
        err = "«" + a->name + "» — единственный включённый администратор. Сначала включите или создайте другого администратора.";
        return false;
    }
    NetApi& n = Net();
    if (!n.ok() || !n.UserDel) { err = "Системная библиотека учётных записей (netapi32.dll) недоступна в этой среде."; return false; }
    std::string prof = AccountProfileDir(a->sid);
    DWORD st = n.UserDel(nullptr, WRaw(a->name).c_str());
    if (st != NERR_Success) { err = "Не удалось удалить учётную запись «" + a->name + "»: " + NetErr(st); return false; }
    AuditChange("Удалена локальная учётная запись «" + a->name + "» (" + c.target.label + ", SID " + a->sid + "); папка профиля не удалялась");
    c.ok("Учётная запись «" + a->name + "» удалена.");
    if (!prof.empty()) c.info("Папка профиля сохранена: " + prof + ". Если данные не нужны — удалите её вручную (например, через «Параметры системы → Профили пользователей»).");
    return true;
}

}  // namespace wr
