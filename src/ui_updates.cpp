// Обновления Windows (вкладка «2 Не загружается»): установленные пакеты обслуживания, удаление выбранного или последнего обновления,
// журнал установки с расшифровкой кодов ошибок, отложенные операции, пауза обновлений и сброс Центра обновления.
// Работает для текущей и офлайн-Windows (из WinPE/WinRE удаляется обновление, из-за которого Windows не загружается).
#include "ui_target.h"
#include "modules/updates.h"
#include "modules/fixes.h"
#include "win/offreg.h"

namespace wr {
namespace ui {

namespace {

enum { ID_TARGET = 7501, ID_LIST, ID_HIST, ID_DESC, ID_CAVEAT, ID_LEGEND, ID_TLABEL, ID_CHIP, ID_LBL1, ID_LBL2, ID_STATUS, ID_ALL,
       ID_REMOVE, ID_REMOVELAST, ID_PENDING, ID_PAUSE7, ID_PAUSE35, ID_RESUME, ID_RESETWU, ID_REFRESH, ID_CLOSE };

struct State {
    HWND wnd = nullptr, combo, list, hist, desc, caveat, legend, status, all;
    HWND bRemove, bRemoveLast, bPending, bPause7, bPause35, bResume, bResetWu, bRefresh, bClose;
    std::vector<Target> targets;
    std::vector<UpdPkg> all_, rows;   // все пакеты и показанные (фильтр «только действующие»)
    std::vector<UpdEvent> events;
    UpdStatus st;
    std::string err, histErr;
    bool pinned = false;
    TargetBar tb;
};
State P;

bool EN() { return CurrentLang() == Lang::EN; }

Target* CurTarget() {
    int t = (int)SendMessageW(P.combo, CB_GETCURSEL, 0, 0);
    if (t < 0 || t >= (int)P.targets.size()) return nullptr;
    return &P.targets[(size_t)t];
}
const UpdPkg* CurPkg() {
    int s = ListView_GetNextItem(P.list, -1, LVNI_SELECTED);
    if (s < 0 || s >= (int)P.rows.size()) return nullptr;
    return &P.rows[(size_t)s];
}

Tone ToneOf(const UpdPkg& p) {
    if (p.state == 0x60 || p.state == 0x05 || p.state == 0x65) return Tone::Orange;   // ожидает перезагрузки / частично
    if (p.kind == UpdKind::Ssu || p.state == 0x80) return Tone::Gray;
    if (p.state == 0x50) return Tone::Gray;
    if (p.kind == UpdKind::Lcu) return Tone::Blue;
    return Tone::None;
}

std::string TypeText(const UpdPkg& p) {
    std::string rt = UpdReleaseTypeText(p.release);
    if (p.kind == UpdKind::Kb && !rt.empty()) return rt;
    return UpdKindText(p.kind);
}
std::string NameText(const UpdPkg& p) {
    std::string s = p.kb.empty() ? std::string() : p.kb;
    if (p.kind == UpdKind::Lcu && !p.version.empty()) {
        // 22621.4317.1.12 -> сборка 22621.4317
        std::string b = p.version;
        size_t d1 = b.find('.'), d2 = d1 == std::string::npos ? std::string::npos : b.find('.', d1 + 1);
        if (d2 != std::string::npos) b = b.substr(0, d2);
        s += (s.empty() ? "" : " · ") + Tr("сборка ") + b;
    }
    if (s.empty()) {
        s = p.name.substr(12);   // без "Package_for_"
        size_t t = s.find('~');
        if (t != std::string::npos) s = s.substr(0, t);
    }
    return s;
}

// Самое новое удаляемое обновление (то, после которого обычно «перестало загружаться»).
const UpdPkg* LatestRemovable() {
    for (const auto& p : P.all_)
        if (p.removable && (p.kind == UpdKind::Lcu || p.kind == UpdKind::Kb || p.kind == UpdKind::DotNet)) return &p;   // список отсортирован по дате
    return nullptr;
}

void ShowStatus() {
    std::string s;
    if (P.st.pendingXml || P.st.rebootPending || P.st.packagesPending)
        s += Tr("Есть незавершённые операции обслуживания (нужна перезагрузка или отмена).") + "  ";
    if (!P.st.pausedUntil.empty()) s += Tr("Обновления на паузе до ") + P.st.pausedUntil + " (UTC).";
    else s += Tr("Пауза обновлений не задана.");
    SetWindowTextW(P.status, WRaw(s).c_str());
    InvalidateRect(P.status, nullptr, TRUE);
    EnableWindow(P.bPending, P.st.pendingXml || P.st.rebootPending || P.st.packagesPending);
    EnableWindow(P.bResume, !P.st.pausedUntil.empty());
}

void ShowDesc() {
    if (!P.err.empty()) { SetWindowTextW(P.desc, W(P.err).c_str()); return; }
    const UpdPkg* p = CurPkg();
    if (!p) {
        SetWindowTextW(P.desc, P.rows.empty() ? L"Установленных обновлений не найдено."
                                              : L"Выберите обновление в списке. Если Windows перестала загружаться после обновления — «Удалить последнее обновление…» (можно из WinPE/WinRE).");
        EnableWindow(P.bRemove, FALSE);
        return;
    }
    std::string t = NameText(*p) + "  —  " + Tr(TypeText(*p)) + "\r\n";
    t += Tr("Пакет: ") + p->name + "\r\n";
    t += Tr("Состояние: ") + Tr(CbsStateText(p->state)) + fmt(" (0x%X)", p->state);
    if (p->installed) t += "   " + Tr("Установлено: ") + FileTimeStr(p->installed);
    t += "\r\n\r\n";
    if (p->removable) t += Tr("Можно удалить: DISM /Remove-Package. После удаления нужна перезагрузка; чтобы обновление не встало снова — пауза обновлений.");
    else t += Tr(p->whyNot);
    SetWindowTextW(P.desc, WRaw(t).c_str());
    EnableWindow(P.bRemove, p->removable);
}

void FillHistory() {
    ListView_DeleteAllItems(P.hist);
    if (!P.histErr.empty() && P.events.empty()) {
        std::wstring m = W(P.histErr);
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = 0; li.pszText = (LPWSTR)L"—";
        ListView_InsertItem(P.hist, &li);
        ListView_SetItemText(P.hist, 0, 2, (LPWSTR)m.c_str());
        return;
    }
    for (size_t i = 0; i < P.events.size(); ++i) {
        const UpdEvent& e = P.events[i];
        std::wstring tm = WRaw(e.time), res = W(e.ok ? "установлено" : "ОШИБКА"), ti = WRaw(e.title), cd = WRaw(e.code);
        std::wstring mean = WRaw(e.ok ? std::string() : ExplainWuCode(e.code, EN()));
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = (int)i; li.pszText = (LPWSTR)tm.c_str();
        ListView_InsertItem(P.hist, &li);
        ListView_SetItemText(P.hist, (int)i, 1, (LPWSTR)res.c_str());
        ListView_SetItemText(P.hist, (int)i, 2, (LPWSTR)ti.c_str());
        ListView_SetItemText(P.hist, (int)i, 3, (LPWSTR)cd.c_str());
        ListView_SetItemText(P.hist, (int)i, 4, (LPWSTR)mean.c_str());
    }
}

void FillList() {
    ListView_DeleteAllItems(P.list);
    bool all = SendMessageW(P.all, BM_GETCHECK, 0, 0) == BST_CHECKED;
    P.rows.clear();
    for (const auto& p : P.all_) if (all || p.state != 0x50) P.rows.push_back(p);
    for (size_t i = 0; i < P.rows.size(); ++i) {
        const UpdPkg& p = P.rows[i];
        std::wstring nm = WRaw(NameText(p)), ty = W(TypeText(p)), st = W(std::string(CbsStateText(p.state)));
        std::wstring when = WRaw(p.installed ? FileTimeStr(p.installed) : std::string("—")), pk = WRaw(p.name);
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = (int)i; li.pszText = (LPWSTR)nm.c_str();
        ListView_InsertItem(P.list, &li);
        ListView_SetItemText(P.list, (int)i, 1, (LPWSTR)ty.c_str());
        ListView_SetItemText(P.list, (int)i, 2, (LPWSTR)st.c_str());
        ListView_SetItemText(P.list, (int)i, 3, (LPWSTR)when.c_str());
        ListView_SetItemText(P.list, (int)i, 4, (LPWSTR)pk.c_str());
    }
    if (!P.rows.empty()) ListView_SetItemState(P.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    EnableWindow(P.bRemoveLast, LatestRemovable() != nullptr);
    ShowDesc();
}

void Scan() {
    P.all_.clear(); P.events.clear(); P.err.clear(); P.histErr.clear(); P.st = UpdStatus();
    Target* t = CurTarget();
    if (t) {
        std::string e;
        try {
            CrashStep("Обновления Windows: список пакетов (реестр SOFTWARE)");
            if (!UpdatesScan(*t, P.all_, e)) P.err = e;
        } catch (const std::exception& x) { P.all_.clear(); P.err = std::string("Ошибка чтения списка обновлений: ") + x.what(); }
        try {
            CrashStep("Обновления Windows: журнал установки (System.evtx)");
            if (!UpdatesHistory(*t, 120, P.events, e)) P.histErr = e;
        } catch (const std::exception& x) { P.events.clear(); P.histErr = std::string("Ошибка чтения журнала: ") + x.what(); }
        try {
            CrashStep("Обновления Windows: состояние и пауза");
            P.st = UpdatesStatus(*t);
        } catch (const std::exception&) { P.st = UpdStatus(); }
        CrashStep(nullptr);
    }
    FillList();
    FillHistory();
    ShowStatus();
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(P.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION);
    return true;
}
bool Ask(const std::string& msg, UINT icon) {
    return MessageBoxW(P.wnd, WRaw(msg).c_str(), WRaw(Tr("Обновления Windows")).c_str(), MB_YESNO | icon | MB_DEFBUTTON2) == IDYES;
}

void Remove(const UpdPkg& p) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n" + Tr("Обновление: ") + NameText(p) + "  (" + Tr(TypeText(p)) + ")\r\n" + Tr("Пакет: ") + p.name + "\r\n";
    if (p.installed) m += Tr("Установлено: ") + FileTimeStr(p.installed) + "\r\n";
    m += "\r\n" + Tr("Будет выполнено DISM /Remove-Package. Отменить удаление кнопкой «Отменить изменения сеанса» нельзя — обновление можно только установить заново через Центр обновления.") + "\r\n";
    if (t->online) m += Tr("Рекомендуется сначала создать точку восстановления (вкладка «6 Доступ и откат»).") + "\r\n";
    m += "\r\n" + Tr("Удалить обновление?");
    if (!Ask(m, MB_ICONSTOP)) return;
    std::string name = p.name;
    Target tg = *t;
    UiStartJob("updates", "Удаление обновления: " + NameText(p), [name](Ctx& c) { std::string e; if (!UpdateRemove(c, name, e)) c.error(e); }, &tg);
}

void Pause(int days) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" +
                    (days ? Tr(fmt("Приостановить обновления Windows на %d дн.? Значения паузы записываются в реестр этой Windows (копия сохраняется).", days))
                          : Tr("Снять паузу обновлений Windows?"));
    if (!Ask(m, MB_ICONQUESTION)) return;
    Target tg = *t;
    UiStartJob("updates", days ? fmt("Пауза обновлений на %d дн.", days) : std::string("Снятие паузы обновлений"),
               [days](Ctx& c) { std::string e; if (!UpdatesPause(c, days, e)) c.error(e); }, &tg);
}

void RunFix(int id, const char* title) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::string what;
    for (const auto& d : FixList()) if (d.id == id) what = Tr(d.title) + "\r\n" + Tr(d.desc);
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + what + "\r\n\r\n" + Tr("Перед изменениями сохраняются копии кустов и веток реестра. Продолжить?");
    if (!Ask(m, MB_ICONWARNING)) return;
    Target tg = *t;
    UiStartJob("fixes", title, [id](Ctx& c) { c.opt.fixIds = {id}; ModFixes(c); }, &tg);
}

void Layout() {
    RECT rc;
    GetClientRect(P.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    Place(P.caveat, m, y, W_ - 2 * m, S(40));
    y += S(46);
    y = PlaceTargetBar(P.tb, m, y, W_ - 2 * m) + S(8);
    Place(GetDlgItem(P.wnd, ID_LBL1), m, y + S(2), S(320), S(20));
    Place(P.all, W_ - m - S(330), y, S(330), S(22));
    y += S(24);
    int bottom = H - m - 2 * bh - S(14);            // кнопки
    int statusH = S(22), histH = S(170), descH = S(96);
    int listH = bottom - y - S(22) - S(4) - descH - S(6) - S(22) - histH - S(6) - statusH - S(4);
    if (listH < S(120)) listH = S(120);
    Place(P.list, m, y, W_ - 2 * m, listH);
    y += listH + S(4);
    Place(P.legend, m, y, W_ - 2 * m, S(18));
    y += S(22);
    Place(P.desc, m, y, W_ - 2 * m, descH);
    y += descH + S(6);
    Place(GetDlgItem(P.wnd, ID_LBL2), m, y + S(2), W_ - 2 * m, S(20));
    y += S(22);
    Place(P.hist, m, y, W_ - 2 * m, histH);
    y += histH + S(6);
    Place(P.status, m, y, W_ - 2 * m, statusH);
    y = H - m - 2 * bh - S(6);
    int x = m;
    Place(P.bRemove, x, y, S(200), bh); x += S(206);
    Place(P.bRemoveLast, x, y, S(250), bh); x += S(256);
    Place(P.bPending, x, y, S(270), bh); x += S(276);
    Place(P.bResetWu, x, y, S(250), bh);
    y = H - m - bh;
    x = m;
    Place(P.bPause7, x, y, S(150), bh); x += S(156);
    Place(P.bPause35, x, y, S(150), bh); x += S(156);
    Place(P.bResume, x, y, S(150), bh);
    Place(P.bRefresh, W_ - m - S(200), y, S(96), bh);
    Place(P.bClose, W_ - m - S(98), y, S(98), bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (P.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1100); mm->ptMinTrackSize.y = S(760); return 0; }
        case WM_PAINT: PaintTargetBar(h, P.tb); return 0;
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(P.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            if ((HWND)wp == P.list) return ListContextMenu(h, P.list, lp, {ID_REMOVE, ID_REMOVELAST, 0, ID_PENDING, ID_RESETWU, 0, ID_PAUSE7, ID_PAUSE35, ID_RESUME, 0, ID_REFRESH});
            if ((HWND)wp == P.hist) return ListContextMenu(h, P.hist, lp, {ID_RESETWU, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(P.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            if ((HWND)lp == P.desc) { const UpdPkg* p = CurPkg(); return (LRESULT)DescColor((HDC)wp, p ? (p->removable ? Tone::Blue : ToneOf(*p)) : Tone::None); }
            if ((HWND)lp == P.status) {
                bool pend = P.st.pendingXml || P.st.rebootPending || P.st.packagesPending;
                Tone t = pend ? Tone::Orange : !P.st.pausedUntil.empty() ? Tone::Teal : Tone::None;
                if (t == Tone::None) break;
                SetBkColor((HDC)wp, ToneFill(t, 18));
                SetTextColor((HDC)wp, theme::Mix(ToneColor(t), RGB(0, 0, 0), 30));
                return (LRESULT)ToneBrush(t, 18);
            }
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
            else if (id == ID_ALL) FillList();
            else if (id == ID_REMOVE) { const UpdPkg* p = CurPkg(); if (p && p->removable) { UpdPkg c = *p; Remove(c); } }
            else if (id == ID_REMOVELAST) { const UpdPkg* p = LatestRemovable(); if (p) { UpdPkg c = *p; Remove(c); } }
            else if (id == ID_PENDING) RunFix(16, "Отмена отложенных операций обновления");
            else if (id == ID_RESETWU) RunFix(10, "Сброс Центра обновления");
            else if (id == ID_PAUSE7) Pause(7);
            else if (id == ID_PAUSE35) Pause(35);
            else if (id == ID_RESUME) Pause(0);
            else if (id == ID_REFRESH) { P.targets = FillTargetCombo(P.combo, false); UpdateTargetChip(P.tb); Scan(); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == P.list) {
                if (nh->code == LVN_ITEMCHANGED) { ShowDesc(); InvalidateRect(P.desc, nullptr, TRUE); }
                else if (nh->code == NM_CUSTOMDRAW)
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)P.rows.size() ? ToneOf(P.rows[(size_t)i]) : Tone::None; }, 2, true);
            } else if (nh->hwndFrom == P.hist && nh->code == NM_CUSTOMDRAW) {
                return ListToneDraw(lp, [](int i) {
                    if (i < 0 || i >= (int)P.events.size()) return Tone::None;
                    return P.events[(size_t)i].ok ? Tone::Green : Tone::Red;
                }, 1, true);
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

HWND MkList(HWND h, int id, std::initializer_list<std::pair<const wchar_t*, int>> cols) {
    HWND l = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, id, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    int i = 0;
    for (const auto& c : cols) {
        LVCOLUMNW lc{};
        lc.mask = LVCF_TEXT | LVCF_WIDTH;
        lc.pszText = (LPWSTR)c.first;
        lc.cx = S(c.second);
        ListView_InsertColumn(l, i++, &lc);
    }
    return l;
}

}  // namespace

void OpenUpdatesToolImpl() {
    if (P.wnd) { ShowWindow(P.wnd, SW_RESTORE); SetForegroundWindow(P.wnd); return; }
    RegisterOnce(L"WRUpd", Proc);
    P = State();
    Hives().pin();   // куст SOFTWARE офлайн-Windows остаётся загруженным, пока окно открыто
    P.pinned = true;
    P.wnd = CreateWindowExW(0, L"WRUpd", L"Обновления Windows: просмотр, удаление, пауза (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1180), S(880), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = P.wnd;
    P.caveat = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_CAVEAT);
    SetWindowTextW(P.caveat, L"  Для текущей и офлайн-Windows. Если Windows не загружается после обновления — удалите последнее обновление отсюда, загрузившись с WinPE/WinRE. Удаление обновления не отменяется кнопкой «Отменить изменения сеанса».");
    MkTargetBar(h, P.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    P.tb.list = &P.targets;
    P.tb.onlineChip = L"Работающая Windows";
    P.tb.offlineChip = L"Офлайн-Windows — можно удалить обновление";
    P.combo = P.tb.combo;
    P.targets = FillTargetCombo(P.combo, false);
    UpdateTargetChip(P.tb);
    Mk(h, L"STATIC", L"Установленные обновления (новые сверху):", SS_LEFT, ID_LBL1);
    P.all = Mk(h, L"BUTTON", L"Показывать и заменённые (неактивные) пакеты", BS_AUTOCHECKBOX | WS_TABSTOP, ID_ALL);
    P.list = MkList(h, ID_LIST, {{L"Обновление", 230}, {L"Тип", 200}, {L"Состояние", 260}, {L"Установлено", 150}, {L"Пакет", 520}});
    P.legend = MkLegend(h, ID_LEGEND, {{Tone::Blue, L"накопительное обновление"}, {Tone::Orange, L"ждёт перезагрузки"}, {Tone::Gray, L"не удаляется / заменён"}});
    P.desc = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, ID_DESC, WS_EX_CLIENTEDGE);
    Mk(h, L"STATIC", L"Журнал установки за 120 дней (журнал System, источник WindowsUpdateClient):", SS_LEFT, ID_LBL2);
    P.hist = MkList(h, ID_HIST, {{L"Время", 150}, {L"Результат", 110}, {L"Обновление", 420}, {L"Код", 100}, {L"Что значит код", 560}});
    P.status = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_STATUS);
    P.bRemove = MkBtn(h, L"Удалить выбранное…", ID_REMOVE, Tone::Red);
    P.bRemoveLast = MkBtn(h, L"Удалить последнее обновление…", ID_REMOVELAST, Tone::Red);
    P.bPending = MkBtn(h, L"Отменить отложенные операции…", ID_PENDING, Tone::Red);
    P.bResetWu = MkBtn(h, L"Сброс Центра обновления…", ID_RESETWU, Tone::Orange);
    P.bPause7 = MkBtn(h, L"Пауза 7 дней", ID_PAUSE7, Tone::Orange);
    P.bPause35 = MkBtn(h, L"Пауза 35 дней", ID_PAUSE35, Tone::Orange);
    P.bResume = MkBtn(h, L"Снять паузу", ID_RESUME, Tone::Orange);
    P.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    P.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    Layout();
    Scan();
    ShowWindow(h, SW_SHOW);
}

void UpdatesJobDone() { if (P.wnd) Scan(); }

}  // namespace ui

void OpenUpdatesTool() { ui::OpenUpdatesToolImpl(); }

}  // namespace wr
