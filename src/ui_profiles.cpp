// Профили пользователей (вкладка «4 Windows сбоит»): вход во временный профиль, неверный путь профиля,
// повреждённый NTUSER.DAT, права папки профиля, пересоздание профиля и перенос документов в новый профиль.
// Работает для текущей и офлайн-Windows. Каждое изменение подтверждается; перед ним сохраняется копия
// (ProfileList / куст SOFTWARE, права icacls /save, переименованная папка) — откат кнопкой «Отменить изменения сеанса».
#include "ui_target.h"
#include "modules/profiles.h"
#include "win/offreg.h"

namespace wr {
namespace ui {

namespace {

enum { ID_TARGET = 7401, ID_LIST, ID_DESC, ID_CAVEAT, ID_LEGEND, ID_TLABEL, ID_CHIP,
       ID_FIX, ID_PATH, ID_ACL, ID_RECREATE, ID_MIGRATE, ID_OPEN, ID_REFRESH, ID_CLOSE };

struct State {
    HWND wnd = nullptr, combo, list, desc, caveat, legend;
    HWND bFix, bPath, bAcl, bRecreate, bMigrate, bOpen, bRefresh, bClose;
    std::vector<Target> targets;
    std::vector<ProfileRow> rows;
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
const ProfileRow* CurRow() {
    int s = ListView_GetNextItem(P.list, -1, LVNI_SELECTED);
    if (s < 0 || s >= (int)P.rows.size()) return nullptr;
    return &P.rows[(size_t)s];
}

Tone ToneOf(const ProfileRow& r) {
    if (r.orphan) return Tone::Gray;
    if (r.diag.sev >= 2) return Tone::Red;
    if (r.diag.sev == 1) return Tone::Orange;
    if (r.current) return Tone::Blue;
    return Tone::None;
}

// Короткое состояние для таблицы (подробности — в поле под списком).
std::string ShortState(const ProfileRow& r) {
    if (r.orphan) return "папка без записи в реестре";
    const ProfileEntry& e = r.eff();
    std::string s;
    if (r.main.present && r.bak.present) s = "временный профиль (две записи, .bak)";
    else if (!r.main.present && r.bak.present) s = "только запись .bak";
    else if (IsTempPath(e.imagePath)) s = "путь на временную папку TEMP";
    else if (!e.folderExists) s = "папка профиля не найдена";
    else if (HiveHdrBroken(e.ntuser)) s = "NTUSER.DAT повреждён или отсутствует";
    else if (e.ntuser == HiveHdr::Dirty) s = "NTUSER.DAT записан не полностью";
    else if (r.diag.sev > 0) s = "есть замечания";
    else s = "в норме";
    if (r.current) s += " · вы вошли";
    return s;
}

void Line(std::string& out, const std::string& ru) { out += Tr(ru) + "\r\n"; }

void ShowDesc() {
    std::string t;
    if (!P.err.empty()) { SetWindowTextW(P.desc, W(P.err).c_str()); return; }
    if (!CurTarget()) { SetWindowTextW(P.desc, L"Выберите Windows в списке «Целевая ОС»."); return; }
    const ProfileRow* r = CurRow();
    if (!r) {
        SetWindowTextW(P.desc, P.rows.empty()
            ? L"Профилей пользователей не найдено."
            : L"Выберите профиль в списке. Красным отмечены профили, с которыми вход не работает или идёт во временный профиль; под списком — что именно не так и что сделать.");
        return;
    }
    if (r->orphan) {
        Line(t, "Папка: " + r->folder);
        Line(t, "NTUSER.DAT: " + std::string(HiveHdrText(r->main.ntuser)));
        t += "\r\n";
        Line(t, "На эту папку не ссылается ни одна запись профиля. Обычно это старый профиль после переименования папки или пересоздания профиля.");
        Line(t, "Что можно сделать: указать её нужному профилю («Изменить путь…» у этого профиля) или перенести из неё документы в рабочий профиль («Перенести данные…»).");
        SetWindowTextW(P.desc, WRaw(t).c_str());
        return;
    }
    const ProfileEntry& e = r->eff();
    Line(t, r->name + "   (" + r->sid + ")" + (r->current ? Tr(" — вы вошли под этим профилем") : std::string()));
    for (const ProfileEntry* x : {&r->main, &r->bak}) {
        if (!x->present) continue;
        std::string l = Tr("Запись «" + x->key + "»: ") + x->imagePath;
        if (x->localPath != x->imagePath) l += Tr("  (сейчас: " + x->localPath + ")");
        if (x->haveState || x->haveRef) l += fmt("  State=0x%X RefCount=%u", x->state, x->refCount);
        t += l + "\r\n";
    }
    if (e.lastLoad) Line(t, "Последний вход: " + FileTimeStr(e.lastLoad));
    Line(t, "NTUSER.DAT: " + std::string(HiveHdrText(e.ntuser)) + (e.ntuserSize ? ", " + fmtBytes(e.ntuserSize, CurrentLang() == Lang::EN) : std::string()));
    t += "\r\n";
    if (r->diag.problems.empty()) Line(t, "Проблем не найдено.");
    else {
        Line(t, "Что не так:");
        for (const auto& p : r->diag.problems) t += "  • " + Tr(p) + "\r\n";
    }
    if (r->diag.fix != ProfFix::None) { t += "\r\n"; Line(t, "«Исправить запись профиля»: " + r->diag.fixPlan); }
    if (!r->diag.advice.empty()) { t += "\r\n"; Line(t, "Рекомендация: " + r->diag.advice); }
    if (r->diag.sev == 0 && r->diag.fix == ProfFix::None) {
        t += "\r\n";
        Line(t, "Если профиль всё равно не входит (ошибка «Служба профилей пользователей препятствует входу»): «Исправить права папки…», затем — «Пересоздать профиль…» с переносом данных.");
    }
    SetWindowTextW(P.desc, WRaw(t).c_str());
}

void UpdateButtons() {
    const ProfileRow* r = CurRow();
    bool rec = r && !r->orphan;
    EnableWindow(P.bFix, rec);
    EnableWindow(P.bPath, rec);
    EnableWindow(P.bAcl, rec && !r->folder.empty());
    EnableWindow(P.bRecreate, rec && !r->current);
    EnableWindow(P.bOpen, r && !r->folder.empty());
}

void Scan() {
    int keepSel = ListView_GetNextItem(P.list, -1, LVNI_SELECTED);
    std::string keepSid = (keepSel >= 0 && keepSel < (int)P.rows.size()) ? P.rows[(size_t)keepSel].sid + "|" + P.rows[(size_t)keepSel].folder : "";
    ListView_DeleteAllItems(P.list);
    P.rows.clear();
    P.err.clear();
    Target* t = CurTarget();
    if (t) {
        std::string err;
        if (!ProfilesScan(*t, P.rows, err)) P.err = err;
    }
    int sel = -1;
    for (size_t i = 0; i < P.rows.size(); ++i) {
        const ProfileRow& r = P.rows[i];
        const ProfileEntry& e = r.eff();
        std::wstring nm = WRaw(r.name);
        LVITEMW li{};
        li.mask = LVIF_TEXT;
        li.iItem = (int)i;
        li.pszText = (LPWSTR)nm.c_str();
        ListView_InsertItem(P.list, &li);
        std::wstring st = W(ShortState(r));
        std::wstring path = WRaw(r.orphan ? r.folder : e.imagePath);
        std::wstring last = WRaw(e.lastLoad ? FileTimeStr(e.lastLoad) : std::string("—"));
        std::wstring nt = W(std::string(HiveHdrText(e.ntuser)));
        std::wstring sid = WRaw(r.orphan ? std::string("—") : r.sid);
        ListView_SetItemText(P.list, (int)i, 1, (LPWSTR)st.c_str());
        ListView_SetItemText(P.list, (int)i, 2, (LPWSTR)path.c_str());
        ListView_SetItemText(P.list, (int)i, 3, (LPWSTR)last.c_str());
        ListView_SetItemText(P.list, (int)i, 4, (LPWSTR)nt.c_str());
        ListView_SetItemText(P.list, (int)i, 5, (LPWSTR)sid.c_str());
        if (!keepSid.empty() && r.sid + "|" + r.folder == keepSid) sel = (int)i;
    }
    if (sel < 0 && !P.rows.empty()) sel = 0;
    if (sel >= 0) { ListView_SetItemState(P.list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(P.list, sel, FALSE); }
    ShowDesc();
    UpdateButtons();
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(P.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION);
    return true;
}
bool Ask(const std::string& ru, UINT icon = MB_ICONWARNING) {
    return MessageBoxW(P.wnd, WRaw(ru).c_str(), WRaw(Tr("Профили пользователей")).c_str(), MB_YESNO | icon | MB_DEFBUTTON2) == IDYES;
}
std::string Head(const Target& t, const ProfileRow& r) {
    return Tr("Целевая Windows: ") + t.label + "\r\n" + Tr("Профиль: ") + r.name + "  (" + r.sid + ")\r\n\r\n";
}
const char* kBackupNote =
    "Перед изменением сохраняется копия (ProfileList, у офлайн-Windows — куст SOFTWARE); вернуть — «Отменить изменения сеанса».";

void DoFix() {
    if (Busy()) return;
    Target* t = CurTarget();
    const ProfileRow* r = CurRow();
    if (!t || !r || r->orphan) return;
    if (r->diag.fix == ProfFix::None) {
        std::string m = Tr("Запись этого профиля в реестре исправлять не нужно.");
        if (!r->diag.advice.empty()) m += "\r\n\r\n" + Tr(r->diag.advice);
        MessageBoxW(P.wnd, WRaw(m).c_str(), WRaw(Tr("Профили пользователей")).c_str(), MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (r->current) { MessageBoxW(P.wnd, L"Это профиль пользователя, под которым выполнен вход. Исправьте его из WinPE/WinRE или под другой учётной записью администратора.", L"Профили пользователей", MB_OK | MB_ICONINFORMATION); return; }
    std::string m = Head(*t, *r) + Tr("Будет сделано: ") + Tr(r->diag.fixPlan) + "\r\n\r\n" + Tr(kBackupNote) + "\r\n\r\n" + Tr("Продолжить?");
    if (!Ask(m)) return;
    std::string sid = r->sid;
    Target tg = *t;
    UiStartJob("profiles", "Профиль: " + r->name, [sid](Ctx& c) { std::string e; if (!ProfileFixKey(c, sid, e)) c.error(e); }, &tg);
}

void DoPath() {
    if (Busy()) return;
    Target* t = CurTarget();
    const ProfileRow* r = CurRow();
    if (!t || !r || r->orphan) return;
    std::vector<std::string> cands = ProfileCandidateFolders(*t);
    std::vector<FormField> f(1);
    f[0].label = W(Tr("Папка профиля в ") + ProfilesUsersDir(*t) + Tr(" (в ней должен быть NTUSER.DAT):"));
    f[0].kind = 3;
    for (const auto& c : cands) f[0].options.push_back(WRaw(c));
    // папка профиля не найдена — по умолчанию папка без записи (обычно это и есть «потерянный» профиль), иначе текущая
    std::string def = LastComponent(r->eff().imagePath);
    if (r->folder.empty() || IsTempPath(r->eff().imagePath))
        for (const auto& o : P.rows) if (o.orphan) { def = o.name; break; }
    f[0].value = WRaw(def);
    if (!FormDialog(P.wnd, TrW(L"Изменить путь профиля"), f)) return;
    std::string folder = trim(U(f[0].value));
    if (folder.empty()) return;
    std::string m = Head(*t, *r) + Tr("Новый путь профиля: ") + ParentPath(r->eff().imagePath) + "\\" + folder + "\r\n\r\n" + Tr(kBackupNote) + "\r\n\r\n" + Tr("Продолжить?");
    if (!Ask(m)) return;
    std::string sid = r->sid;
    Target tg = *t;
    UiStartJob("profiles", "Путь профиля: " + r->name, [sid, folder](Ctx& c) { std::string e; if (!ProfileSetPath(c, sid, folder, e)) c.error(e); }, &tg);
}

void DoAcl() {
    if (Busy()) return;
    Target* t = CurTarget();
    const ProfileRow* r = CurRow();
    if (!t || !r || r->orphan || r->folder.empty()) return;
    std::string m = Head(*t, *r) + Tr("Папка: ") + r->folder + "\r\n\r\n" +
                    Tr("Для всей папки профиля будут назначены полный доступ пользователя, SYSTEM и Администраторов, владелец — пользователь. "
                       "Это лечит «Служба профилей пользователей препятствует входу» и «Отказано в доступе» к своим файлам после переноса диска.") + "\r\n\r\n" +
                    Tr("Текущие права сохраняются (icacls /save) и возвращаются кнопкой «Отменить изменения сеанса». На больших профилях это займёт несколько минут.") +
                    "\r\n\r\n" + Tr("Продолжить?");
    if (!Ask(m)) return;
    std::string sid = r->sid;
    Target tg = *t;
    UiStartJob("profiles", "Права профиля: " + r->name, [sid](Ctx& c) { std::string e; if (!ProfileFixAcl(c, sid, e)) c.error(e); }, &tg);
}

void DoRecreate() {
    if (Busy()) return;
    Target* t = CurTarget();
    const ProfileRow* r = CurRow();
    if (!t || !r || r->orphan) return;
    if (r->current) { MessageBoxW(P.wnd, L"Нельзя пересоздать профиль пользователя, под которым выполнен вход.", L"Профили пользователей", MB_OK | MB_ICONINFORMATION); return; }
    std::string m = Head(*t, *r);
    if (!r->folder.empty()) m += Tr("1. Папка профиля будет переименована: ") + r->folder + " → " + r->folder + ".old_<" + Tr("время") + ">" + Tr(" (ничего не удаляется).") + "\r\n";
    m += Tr("2. Запись профиля будет удалена из реестра.") + "\r\n";
    m += Tr("3. При следующем входе Windows создаст новый чистый профиль: рабочий стол, настройки программ и почты — по умолчанию.") + "\r\n";
    m += Tr("4. Затем перенесите документы кнопкой «Перенести данные…» (из старой папки в новый профиль).") + "\r\n\r\n";
    m += Tr("Учётная запись и пароль не меняются. Зашифрованные EFS-файлы и сохранённые пароли старого профиля в новом не откроются.") + "\r\n";
    m += Tr(kBackupNote) + "\r\n\r\n" + Tr("Пересоздать профиль?");
    if (!Ask(m, MB_ICONSTOP)) return;
    std::string sid = r->sid;
    Target tg = *t;
    UiStartJob("profiles", "Пересоздание профиля: " + r->name, [sid](Ctx& c) { std::string e; if (!ProfileRecreate(c, sid, e)) c.error(e); }, &tg);
}

std::string ResolveFolder(const Target& t, const std::string& v) {
    if (v.size() >= 2 && v[1] == ':') return v;   // полный путь
    return ProfilesUsersDir(t) + v;
}

void DoMigrate() {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    const ProfileRow* r = CurRow();
    std::vector<std::wstring> srcOpts, dstOpts;
    std::string src, dst;
    for (const auto& c : ProfileCandidateFolders(*t)) srcOpts.push_back(WRaw(c));
    for (const auto& o : P.rows) if (!o.orphan && !o.folder.empty()) dstOpts.push_back(WRaw(LastComponent(o.folder)));
    if (r && r->orphan) src = r->name;
    else if (r && !r->folder.empty()) dst = LastComponent(r->folder);
    if (src.empty()) for (const auto& o : P.rows) if (o.orphan) { src = o.name; break; }
    if (dst.empty()) for (const auto& o : P.rows) if (!o.orphan && !o.folder.empty() && o.name != src) { dst = LastComponent(o.folder); break; }
    std::vector<FormField> f(2);
    f[0].label = W(Tr("Откуда (старая папка профиля в ") + ProfilesUsersDir(*t) + Tr(" или полный путь):"));
    f[0].kind = 3; f[0].options = srcOpts; f[0].value = WRaw(src);
    f[1].label = W(Tr("Куда (папка рабочего профиля):"));
    f[1].kind = 3; f[1].options = dstOpts; f[1].value = WRaw(dst);
    if (!FormDialog(P.wnd, TrW(L"Перенести данные в другой профиль"), f)) return;
    std::string s = ResolveFolder(*t, trim(U(f[0].value))), d = ResolveFolder(*t, trim(U(f[1].value)));
    if (trim(U(f[0].value)).empty() || trim(U(f[1].value)).empty()) return;
    std::string list;
    for (const char* x : ProfileDataFolders()) list += (list.empty() ? "" : ", ") + std::string(x);
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + Tr("Откуда: ") + s + "\r\n" + Tr("Куда: ") + d + "\r\n\r\n" +
                    Tr("Копируются папки: ") + list + ".\r\n" +
                    Tr("Существующие файлы в новом профиле не перезаписываются, старая папка не изменяется. Настройки программ и почты не переносятся.") +
                    "\r\n\r\n" + Tr("Продолжить?");
    if (!Ask(m, MB_ICONQUESTION)) return;
    Target tg = *t;
    UiStartJob("profiles", "Перенос данных профиля", [s, d](Ctx& c) { std::string e; if (!ProfileMigrate(c, s, d, e)) c.error(e); }, &tg);
}

void Layout() {
    RECT rc;
    GetClientRect(P.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    Place(P.caveat, m, y, W_ - 2 * m, S(40));
    y += S(46);
    y = PlaceTargetBar(P.tb, m, y, W_ - 2 * m) + S(8);
    int descH = S(170);
    int listBottom = H - m - 2 * bh - S(14) - S(22) - descH - S(8);
    Place(P.list, m, y, W_ - 2 * m, listBottom - y);
    y = listBottom + S(4);
    Place(P.legend, m, y, W_ - 2 * m, S(18));
    y += S(22);
    Place(P.desc, m, y, W_ - 2 * m, descH);
    y = H - m - 2 * bh - S(6);
    int x = m;
    Place(P.bFix, x, y, S(230), bh); x += S(236);
    Place(P.bPath, x, y, S(170), bh); x += S(176);
    Place(P.bAcl, x, y, S(210), bh); x += S(216);
    Place(P.bRecreate, x, y, S(210), bh); x += S(216);
    Place(P.bMigrate, x, y, S(190), bh);
    y = H - m - bh;
    Place(P.bOpen, m, y, S(170), bh);
    Place(P.bRefresh, W_ - m - S(200), y, S(96), bh);
    Place(P.bClose, W_ - m - S(98), y, S(98), bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (P.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1080); mm->ptMinTrackSize.y = S(640); return 0; }
        case WM_PAINT: PaintTargetBar(h, P.tb); return 0;
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(P.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            if ((HWND)wp == P.list) return ListContextMenu(h, P.list, lp, {ID_FIX, ID_PATH, ID_ACL, 0, ID_RECREATE, ID_MIGRATE, 0, ID_OPEN, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(P.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            if ((HWND)lp == P.desc) { const ProfileRow* r = CurRow(); return (LRESULT)DescColor((HDC)wp, r ? ToneOf(*r) : Tone::None); }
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
            else if (id == ID_FIX) DoFix();
            else if (id == ID_PATH) DoPath();
            else if (id == ID_ACL) DoAcl();
            else if (id == ID_RECREATE) DoRecreate();
            else if (id == ID_MIGRATE) DoMigrate();
            else if (id == ID_OPEN) { const ProfileRow* r = CurRow(); if (r && !r->folder.empty()) OpenOfflineExplorerAt(r->folder); }
            else if (id == ID_REFRESH) { P.targets = FillTargetCombo(P.combo, false); UpdateTargetChip(P.tb); Scan(); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == P.list) {
                if (nh->code == LVN_ITEMCHANGED) { ShowDesc(); UpdateButtons(); InvalidateRect(P.desc, nullptr, TRUE); }
                else if (nh->code == NM_DBLCLK) DoFix();
                else if (nh->code == NM_CUSTOMDRAW)
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)P.rows.size() ? ToneOf(P.rows[(size_t)i]) : Tone::None; }, 1, true);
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

void OpenProfilesToolImpl() {
    if (P.wnd) { ShowWindow(P.wnd, SW_RESTORE); SetForegroundWindow(P.wnd); return; }
    RegisterOnce(L"WRProf", Proc);
    P = State();
    Hives().pin();   // куст SOFTWARE офлайн-Windows остаётся загруженным, пока окно открыто
    P.pinned = true;
    P.wnd = CreateWindowExW(0, L"WRProf", L"Профили пользователей: временный профиль, путь, права, пересоздание (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1160), S(780), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = P.wnd;
    P.caveat = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_CAVEAT);
    SetWindowTextW(P.caveat, L"  Для текущей и офлайн-Windows. Перед каждым изменением сохраняется копия (ProfileList, права папки), папки профилей не удаляются — только переименовываются. Вернуть всё — «Отменить изменения сеанса».");
    MkTargetBar(h, P.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    P.tb.list = &P.targets;
    P.tb.onlineChip = L"Работающая Windows — свой профиль не меняется";
    P.combo = P.tb.combo;
    P.targets = FillTargetCombo(P.combo, false);
    UpdateTargetChip(P.tb);
    P.list = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(P.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Пользователь", L"Состояние", L"Папка профиля", L"Последний вход", L"NTUSER.DAT", L"SID"};
    int cw[] = {S(160), S(270), S(230), S(140), S(200), S(330)};
    for (int i = 0; i < 6; ++i) { LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)cols[i]; c.cx = cw[i]; ListView_InsertColumn(P.list, i, &c); }
    P.legend = MkLegend(h, ID_LEGEND, {{Tone::Red, L"проблема — вход не работает или временный профиль"}, {Tone::Orange, L"замечание"},
                                       {Tone::Gray, L"папка без записи в реестре"}, {Tone::Blue, L"вы вошли под этим профилем"}});
    P.desc = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, ID_DESC, WS_EX_CLIENTEDGE);
    P.bFix = MkBtn(h, L"Исправить запись профиля", ID_FIX, Tone::Orange);
    P.bPath = MkBtn(h, L"Изменить путь…", ID_PATH, Tone::Orange);
    P.bAcl = MkBtn(h, L"Исправить права папки…", ID_ACL, Tone::Orange);
    P.bRecreate = MkBtn(h, L"Пересоздать профиль…", ID_RECREATE, Tone::Red);
    P.bMigrate = MkBtn(h, L"Перенести данные…", ID_MIGRATE, Tone::Orange);
    P.bOpen = MkBtn(h, L"Открыть папку", ID_OPEN, Tone::Teal);
    P.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    P.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    Layout();
    Scan();
    ShowWindow(h, SW_SHOW);
}

void ProfilesJobDone() { if (P.wnd) Scan(); }

}  // namespace ui

void OpenProfilesTool() { ui::OpenProfilesToolImpl(); }

}  // namespace wr
