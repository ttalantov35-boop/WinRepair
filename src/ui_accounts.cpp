// Учётные записи (вкладка «6 Доступ и откат»): локальные пользователи текущей или офлайн-Windows и управление ими.
// Текущая Windows — включить/отключить, разблокировать, администратор да/нет, «пароль не истекает», создать администратора,
// задать пароль. Офлайн-Windows — включить/отключить/разблокировать через SAM (копия куста) и переход к «Снятию пароля».
#include "ui_target.h"
#include "modules/accounts.h"
#include "win/offreg.h"

namespace wr {
namespace ui {

namespace {

enum { ID_TARGET = 7601, ID_LIST, ID_DESC, ID_CAVEAT, ID_LEGEND, ID_TLABEL,
       ID_ENABLE, ID_DISABLE, ID_UNLOCK, ID_ADMADD, ID_ADMDEL, ID_NOEXP, ID_CREATE, ID_SETPWD, ID_PWDTOOL, ID_REFRESH, ID_CLOSE, ID_DELETE, ID_CHIP };

struct State {
    HWND wnd = nullptr, combo, list, desc, caveat, legend;
    HWND bEnable, bDisable, bUnlock, bAdmAdd, bAdmDel, bNoExp, bCreate, bSetPwd, bPwdTool, bRefresh, bClose, bDelete;
    std::vector<Target> targets;
    std::vector<LocalAccount> rows;
    std::string err;
    bool pinned = false;
    TargetBar tb;
};
State P;

Target* CurTarget() {
    int t = (int)SendMessageW(P.combo, CB_GETCURSEL, 0, 0);
    if (t < 0 || t >= (int)P.targets.size()) return nullptr;
    return &P.targets[(size_t)t];
}
const LocalAccount* CurAcct() {
    int s = ListView_GetNextItem(P.list, -1, LVNI_SELECTED);
    if (s < 0 || s >= (int)P.rows.size()) return nullptr;
    return &P.rows[(size_t)s];
}

Tone ToneOf(const LocalAccount& a) {
    if (a.service || a.guest) return Tone::Gray;
    if (a.locked) return Tone::Red;
    if (a.disabled) return Tone::Orange;
    if (a.admin) return Tone::Blue;
    return Tone::None;
}
std::string TypeText(const LocalAccount& a) {
    std::string s = a.builtinAdmin ? "встроенный Администратор" : a.guest ? "Гость" : a.service ? "служебная" : a.admin ? "администратор" : "пользователь";
    if (a.microsoft) s += " · Microsoft";
    return s;
}
std::string StateText(const LocalAccount& a) {
    std::string s = a.disabled ? "отключена" : "включена";
    if (a.locked) s += ", заблокирована";
    if (a.current) s += ", вы вошли";
    return s;
}

void Line(std::string& out, const std::string& ru) { out += Tr(ru) + "\r\n"; }

void UpdateButtons() {
    Target* t = CurTarget();
    const LocalAccount* a = CurAcct();
    bool on = t && t->online, sel = a != nullptr;
    EnableWindow(P.bEnable, sel && a->disabled);
    EnableWindow(P.bDisable, sel && !a->disabled && !a->current);
    EnableWindow(P.bUnlock, sel && a->locked);
    EnableWindow(P.bAdmAdd, on && sel && !a->admin && !a->service && !a->guest);
    EnableWindow(P.bAdmDel, on && sel && a->admin && !a->current);
    EnableWindow(P.bNoExp, on && sel && !a->service);
    EnableWindow(P.bCreate, on);
    EnableWindow(P.bSetPwd, on && sel && !a->service);
    EnableWindow(P.bDelete, on && sel && !a->builtinAdmin && !a->guest && !a->service && !a->current);
    EnableWindow(P.bPwdTool, t && !t->online);
    SetWindowTextW(P.bNoExp, sel && a->noExpire ? L"Пароль не истекает: выключить" : L"Пароль не истекает: включить");
}

void ShowDesc() {
    if (!P.err.empty()) { SetWindowTextW(P.desc, W(P.err).c_str()); return; }
    Target* t = CurTarget();
    if (!t) { SetWindowTextW(P.desc, L"Выберите Windows в списке «Целевая ОС»."); return; }
    const LocalAccount* a = CurAcct();
    std::string s;
    if (!a) {
        Line(s, "Выберите учётную запись в списке.");
    } else {
        Line(s, a->name + (a->fullName.empty() ? "" : "  (" + a->fullName + ")") + fmt("   RID %u", a->rid) + (a->sid.empty() ? "" : "   " + a->sid));
        Line(s, "Тип: " + TypeText(*a));
        Line(s, "Состояние: " + StateText(*a));
        Line(s, std::string("Пароль не истекает: ") + (a->noExpire ? "да" : "нет"));
        if (a->hasPassword >= 0) Line(s, std::string("Пароль задан: ") + (a->hasPassword ? "да" : "нет"));
        if (a->lastLogon) Line(s, "Последний вход: " + FileTimeStr(a->lastLogon) + (a->logons >= 0 ? fmt(", входов: %d", a->logons) : std::string()));
        if (!a->groups.empty()) {
            std::string g;
            for (const auto& x : a->groups) g += (g.empty() ? "" : ", ") + x;
            Line(s, "Группы: " + g);
        }
        if (!a->comment.empty()) Line(s, "Описание: " + a->comment);
        if (a->microsoft) Line(s, "Похоже на учётную запись Microsoft: её пароль проверяется онлайн, сбрасывайте его на account.live.com.");
    }
    s += "\r\n";
    if (t->online) Line(s, "Удаление: «Удалить учётную запись…» (папка профиля с данными остаётся). Правая кнопка мыши по строке — все действия.");
    if (t->online) Line(s, "Текущая Windows: изменения выполняются системным API учётных записей сразу и не возвращаются кнопкой «Отменить изменения сеанса» — каждое действие подтверждается и пишется в журнал.");
    else Line(s, "Офлайн-Windows: доступны «Включить», «Отключить» и «Разблокировать» (перед изменением копируется куст SAM, откат — «Отменить изменения сеанса»). Чтобы получить доступ администратора: включите встроенного Администратора и снимите ему пароль в окне «Снятие пароля…».");
    SetWindowTextW(P.desc, WRaw(s).c_str());
}

void Scan() {
    int keep = ListView_GetNextItem(P.list, -1, LVNI_SELECTED);
    unsigned keepRid = keep >= 0 && keep < (int)P.rows.size() ? P.rows[(size_t)keep].rid : 0;
    ListView_DeleteAllItems(P.list);
    P.rows.clear();
    P.err.clear();
    Target* t = CurTarget();
    if (t) {
        std::string e;
        if (!AccountsList(*t, P.rows, e)) P.err = e;
    }
    int sel = -1;
    for (size_t i = 0; i < P.rows.size(); ++i) {
        const LocalAccount& a = P.rows[i];
        std::wstring nm = WRaw(a.name), fn = WRaw(a.fullName), ty = W(TypeText(a)), st = W(StateText(a));
        std::wstring ne = W(a.noExpire ? "да" : "нет"), ll = WRaw(a.lastLogon ? FileTimeStr(a.lastLogon) : std::string("—"));
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = (int)i; li.pszText = (LPWSTR)nm.c_str();
        ListView_InsertItem(P.list, &li);
        ListView_SetItemText(P.list, (int)i, 1, (LPWSTR)fn.c_str());
        ListView_SetItemText(P.list, (int)i, 2, (LPWSTR)ty.c_str());
        ListView_SetItemText(P.list, (int)i, 3, (LPWSTR)st.c_str());
        ListView_SetItemText(P.list, (int)i, 4, (LPWSTR)ne.c_str());
        ListView_SetItemText(P.list, (int)i, 5, (LPWSTR)ll.c_str());
        if (keepRid && a.rid == keepRid) sel = (int)i;
    }
    if (sel < 0 && !P.rows.empty()) sel = 0;
    if (sel >= 0) ListView_SetItemState(P.list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ShowDesc();
    UpdateButtons();
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(P.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION);
    return true;
}
bool Ask(const std::string& msg, UINT icon) {
    return MessageBoxW(P.wnd, WRaw(msg).c_str(), WRaw(Tr("Учётные записи")).c_str(), MB_YESNO | icon | MB_DEFBUTTON2) == IDYES;
}

void Do(AcctOp op) {
    if (Busy()) return;
    Target* t = CurTarget();
    const LocalAccount* a = CurAcct();
    if (!t || !a) return;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n" + Tr("Учётная запись: ") + a->name + fmt("  (RID %u)", a->rid) + "\r\n\r\n" +
                    Tr("Действие: ") + Tr(AcctOpText(op)) + "\r\n\r\n";
    if (t->online) m += Tr("Изменение выполняется сразу и не возвращается кнопкой «Отменить изменения сеанса».") + "\r\n\r\n";
    else m += Tr("Перед изменением сохраняется копия куста SAM (откат — «Отменить изменения сеанса»).") + "\r\n\r\n";
    m += Tr("Продолжить?");
    if (!Ask(m, op == AcctOp::Disable || op == AcctOp::AdminRemove ? MB_ICONWARNING : MB_ICONQUESTION)) return;
    std::string name = a->name;
    unsigned rid = a->rid;
    Target tg = *t;
    UiStartJob("accounts", "Учётная запись: " + name, [name, rid, op](Ctx& c) { std::string e; if (!AccountApply(c, name, rid, op, e)) c.error(e); }, &tg);
}

bool AskPassword(const std::wstring& title, std::vector<FormField>& f, std::string& pwd) {
    for (;;) {
        if (!FormDialog(P.wnd, title, f)) return false;
        size_t n = f.size();
        std::wstring p1 = f[n - 2].value, p2 = f[n - 1].value;
        if (p1 != p2) {
            MessageBoxW(P.wnd, L"Пароли не совпадают. Введите ещё раз.", L"Учётные записи", MB_OK | MB_ICONWARNING);
            f[n - 2].value.clear(); f[n - 1].value.clear();
            continue;
        }
        if (p1.empty() && MessageBoxW(P.wnd, L"Пароль пустой: вход будет без пароля. Продолжить?", L"Учётные записи", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) continue;
        pwd = U(p1);
        for (auto& ch : p1) ch = 0;
        for (auto& ch : p2) ch = 0;
        for (auto& ch : f[n - 2].value) ch = 0;
        for (auto& ch : f[n - 1].value) ch = 0;
        return true;
    }
}

void Create() {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t || !t->online) return;
    std::vector<FormField> f(5);
    f[0].label = TrW(L"Имя входа (до 20 символов):");
    f[1].label = TrW(L"Полное имя (необязательно):");
    f[2].label = TrW(L"Пароль не истекает:");
    f[2].kind = 2; f[2].options = {TrW(L"да"), TrW(L"нет")}; f[2].value = TrW(L"да");
    f[3].label = TrW(L"Пароль:"); f[3].kind = 4;
    f[4].label = TrW(L"Пароль ещё раз:"); f[4].kind = 4;
    std::string pwd;
    if (!AskPassword(TrW(L"Создать локального администратора"), f, pwd)) return;
    std::string name = trim(U(f[0].value)), full = trim(U(f[1].value));
    bool noExp = f[2].value == TrW(L"да");
    if (name.empty()) { MessageBoxW(P.wnd, L"Укажите имя входа.", L"Учётные записи", MB_OK | MB_ICONINFORMATION); return; }
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + Tr("Будет создана локальная учётная запись «") + name + Tr("» и добавлена в группу «Администраторы».") + "\r\n\r\n" + Tr("Продолжить?");
    if (!Ask(m, MB_ICONQUESTION)) { for (auto& ch : pwd) ch = 0; return; }
    Target tg = *t;
    UiStartJob("accounts", "Создание администратора: " + name, [name, full, pwd, noExp](Ctx& c) mutable {
        std::string e;
        if (!AccountCreateAdmin(c, name, full, pwd, noExp, e)) c.error(e);
        for (auto& ch : pwd) ch = 0;
    }, &tg);
    for (auto& ch : pwd) ch = 0;
}

void SetPwd() {
    if (Busy()) return;
    Target* t = CurTarget();
    const LocalAccount* a = CurAcct();
    if (!t || !t->online || !a) return;
    std::string warn = Tr("Учётная запись: ") + a->name + "\r\n\r\n" +
                       Tr("Важно: после смены пароля администратором станут недоступны зашифрованные EFS-файлы и сохранённые пароли этой учётной записи (Диспетчер учётных данных, браузеры, Wi-Fi). Если пользователь помнит пароль — пусть сменит его сам.") +
                       "\r\n\r\n" + Tr("Продолжить?");
    if (!Ask(warn, MB_ICONWARNING)) return;
    std::vector<FormField> f(2);
    f[0].label = TrW(L"Новый пароль:"); f[0].kind = 4;
    f[1].label = TrW(L"Новый пароль ещё раз:"); f[1].kind = 4;
    std::string pwd;
    if (!AskPassword(TrW(L"Задать пароль"), f, pwd)) return;
    std::string name = a->name;
    Target tg = *t;
    UiStartJob("accounts", "Пароль учётной записи: " + name, [name, pwd](Ctx& c) mutable {
        std::string e;
        if (!AccountSetPassword(c, name, pwd, e)) c.error(e);
        for (auto& ch : pwd) ch = 0;
    }, &tg);
    for (auto& ch : pwd) ch = 0;
}

void Delete() {
    if (Busy()) return;
    Target* t = CurTarget();
    const LocalAccount* a = CurAcct();
    if (!t || !t->online || !a) return;
    std::string prof = AccountProfileDir(a->sid);
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n" + Tr("Учётная запись: ") + a->name + fmt("  (RID %u)", a->rid) +
                    (a->admin ? Tr(" — администратор") : std::string()) + "\r\n\r\n" +
                    Tr("Учётная запись будет УДАЛЕНА без возможности восстановления (кнопка «Отменить изменения сеанса» её не вернёт). Новая учётная запись с тем же именем получит другой SID: права доступа и шифрование EFS старой не перейдут.") + "\r\n\r\n";
    if (!prof.empty()) m += Tr("Папка профиля НЕ удаляется и остаётся с данными: ") + prof + "\r\n\r\n";
    m += Tr("Если учётная запись может ещё понадобиться — лучше «Отключить». Удалить?");
    if (!Ask(m, MB_ICONSTOP)) return;
    std::string again = Tr("Подтвердите ещё раз: удалить учётную запись «" + a->name + "»?");
    if (MessageBoxW(P.wnd, WRaw(again).c_str(), WRaw(Tr("Удаление учётной записи")).c_str(), MB_YESNO | MB_ICONSTOP | MB_DEFBUTTON2) != IDYES) return;
    std::string name = a->name;
    unsigned rid = a->rid;
    Target tg = *t;
    UiStartJob("accounts", "Удаление учётной записи: " + name, [name, rid](Ctx& c) { std::string e; if (!AccountDelete(c, name, rid, e)) c.error(e); }, &tg);
}

void Layout() {
    RECT rc;
    GetClientRect(P.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    Place(P.caveat, m, y, W_ - 2 * m, S(40));
    y += S(46);
    y = PlaceTargetBar(P.tb, m, y, W_ - 2 * m) + S(8);
    int descH = S(190);
    int listBottom = H - m - 2 * bh - S(14) - S(22) - descH - S(8);
    Place(P.list, m, y, W_ - 2 * m, listBottom - y);
    y = listBottom + S(4);
    Place(P.legend, m, y, W_ - 2 * m, S(18));
    y += S(22);
    Place(P.desc, m, y, W_ - 2 * m, descH);
    y = H - m - 2 * bh - S(6);
    int x = m;
    Place(P.bEnable, x, y, S(120), bh); x += S(126);
    Place(P.bDisable, x, y, S(120), bh); x += S(126);
    Place(P.bUnlock, x, y, S(150), bh); x += S(156);
    Place(P.bAdmAdd, x, y, S(220), bh); x += S(226);
    Place(P.bAdmDel, x, y, S(240), bh); x += S(246);
    Place(P.bNoExp, x, y, S(270), bh);
    y = H - m - bh;
    x = m;
    Place(P.bCreate, x, y, S(250), bh); x += S(256);
    Place(P.bSetPwd, x, y, S(170), bh); x += S(176);
    Place(P.bDelete, x, y, S(190), bh); x += S(196);
    Place(P.bPwdTool, x, y, S(230), bh);
    Place(P.bRefresh, W_ - m - S(200), y, S(96), bh);
    Place(P.bClose, W_ - m - S(98), y, S(98), bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (P.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1240); mm->ptMinTrackSize.y = S(640); return 0; }
        case WM_PAINT: PaintTargetBar(h, P.tb); return 0;
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(P.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            if ((HWND)wp == P.list)
                return ListContextMenu(h, P.list, lp, {ID_ENABLE, ID_DISABLE, ID_UNLOCK, 0, ID_ADMADD, ID_ADMDEL, ID_NOEXP, 0, ID_SETPWD, ID_DELETE, 0, ID_CREATE, ID_PWDTOOL, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(P.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            if ((HWND)lp == P.desc) { const LocalAccount* a = CurAcct(); return (LRESULT)DescColor((HDC)wp, a ? ToneOf(*a) : Tone::None); }
            if ((HWND)lp == P.caveat) {
                static HBRUSH yb = CreateSolidBrush(RGB(255, 247, 214));
                SetBkColor((HDC)wp, RGB(255, 247, 214));
                SetTextColor((HDC)wp, RGB(110, 70, 0));
                return (LRESULT)yb;
            }
            break;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_TARGET && code == CBN_SELCHANGE) { UpdateTargetChip(P.tb); Scan(); }
            else if (id == ID_ENABLE) Do(AcctOp::Enable);
            else if (id == ID_DISABLE) Do(AcctOp::Disable);
            else if (id == ID_UNLOCK) Do(AcctOp::Unlock);
            else if (id == ID_ADMADD) Do(AcctOp::AdminAdd);
            else if (id == ID_ADMDEL) Do(AcctOp::AdminRemove);
            else if (id == ID_NOEXP) { const LocalAccount* a = CurAcct(); if (a) Do(a->noExpire ? AcctOp::NoExpireOff : AcctOp::NoExpireOn); }
            else if (id == ID_CREATE) Create();
            else if (id == ID_SETPWD) SetPwd();
            else if (id == ID_DELETE) Delete();
            else if (id == ID_PWDTOOL) OpenPasswordTool();
            else if (id == ID_REFRESH) { P.targets = FillTargetCombo(P.combo, false); UpdateTargetChip(P.tb); Scan(); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == P.list) {
                if (nh->code == LVN_ITEMCHANGED) { ShowDesc(); UpdateButtons(); InvalidateRect(P.desc, nullptr, TRUE); }
                else if (nh->code == NM_CUSTOMDRAW)
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)P.rows.size() ? ToneOf(P.rows[(size_t)i]) : Tone::None; }, 2, true);
            }
            return 0;
        }
        case WM_DESTROY:
            if (P.pinned) { Hives().unpin(); P.pinned = false; }
            P.wnd = nullptr;
            return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

void OpenAccountsToolImpl() {
    if (P.wnd) { ShowWindow(P.wnd, SW_RESTORE); SetForegroundWindow(P.wnd); return; }
    RegisterOnce(L"WRAcct", Proc);
    P = State();
    Hives().pin();   // куст SAM офлайн-Windows остаётся загруженным, пока окно открыто
    P.pinned = true;
    P.wnd = CreateWindowExW(0, L"WRAcct", L"Учётные записи: администраторы, включение, пароль (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1260), S(780), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = P.wnd;
    P.caveat = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_CAVEAT);
    SetWindowTextW(P.caveat, L"  Локальные учётные записи. Текущая Windows — полное управление (как «Локальные пользователи и группы»). Офлайн-Windows — включить, отключить, разблокировать. Последнего администратора отключить нельзя.");
    MkTargetBar(h, P.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    P.tb.list = &P.targets;
    P.tb.onlineChip = L"Работающая Windows — полное управление";
    P.tb.offlineChip = L"Офлайн-Windows — включить / отключить";
    P.combo = P.tb.combo;
    P.targets = FillTargetCombo(P.combo, false);
    UpdateTargetChip(P.tb);
    P.list = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(P.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Имя", L"Полное имя", L"Тип", L"Состояние", L"Пароль не истекает", L"Последний вход"};
    int cw[] = {S(190), S(200), S(240), S(250), S(150), S(160)};
    for (int i = 0; i < 6; ++i) { LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)cols[i]; c.cx = cw[i]; ListView_InsertColumn(P.list, i, &c); }
    P.legend = MkLegend(h, ID_LEGEND, {{Tone::Blue, L"администратор"}, {Tone::Orange, L"отключена"}, {Tone::Red, L"заблокирована"}, {Tone::Gray, L"Гость / служебная"}});
    P.desc = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, ID_DESC, WS_EX_CLIENTEDGE);
    P.bEnable = MkBtn(h, L"Включить", ID_ENABLE, Tone::Orange);
    P.bDisable = MkBtn(h, L"Отключить", ID_DISABLE, Tone::Orange);
    P.bUnlock = MkBtn(h, L"Разблокировать", ID_UNLOCK, Tone::Orange);
    P.bAdmAdd = MkBtn(h, L"Сделать администратором", ID_ADMADD, Tone::Orange);
    P.bAdmDel = MkBtn(h, L"Убрать из администраторов", ID_ADMDEL, Tone::Orange);
    P.bNoExp = MkBtn(h, L"Пароль не истекает: включить", ID_NOEXP, Tone::Orange);
    P.bCreate = MkBtn(h, L"Создать администратора…", ID_CREATE, Tone::Orange);
    P.bSetPwd = MkBtn(h, L"Задать пароль…", ID_SETPWD, Tone::Orange);
    P.bDelete = MkBtn(h, L"Удалить учётную запись…", ID_DELETE, Tone::Red);
    P.bPwdTool = MkBtn(h, L"Снятие пароля (офлайн)…", ID_PWDTOOL, Tone::Teal);
    P.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    P.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    Layout();
    Scan();
    ShowWindow(h, SW_SHOW);
}

void AccountsJobDone() { if (P.wnd) Scan(); }

}  // namespace ui

void OpenAccountsTool() { ui::OpenAccountsToolImpl(); }

}  // namespace wr
