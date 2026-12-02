// "Что случилось?" window: choose a symptom -> automatic probes -> ranked findings -> run the recommended action.
#include "ui_target.h"
#include "modules/triage.h"

namespace wr {
namespace ui {

namespace {

enum { ID_SYMPTOM = 10001, ID_TARGET, ID_RUN, ID_LIST, ID_DETAIL, ID_ACT, ID_FULL, ID_CLOSE, ID_SYMLABEL, ID_TLABEL, ID_CHIP, ID_BANNER, ID_HINT, ID_LEGEND, ID_AFTERUPD };

struct T {
    HWND wnd = nullptr, symptom, symLabel, list, detail, bRun, bAct, bFull, bAfterUpd, bClose, hint, banner, legend;
    TargetBar tb;
    RECT symBand{};
    Tone hintTone = Tone::Blue;
    std::vector<Target> targets;
    Target tgt;
    std::vector<Finding> shown;
};
T X;

const wchar_t* SevText(Sev s) { return s == Sev::Bad ? L"ПРОБЛЕМА" : s == Sev::Warn ? L"Внимание" : L"ок"; }

void Fill() {
    ListView_DeleteAllItems(X.list);
    X.shown = TriageFindings();
    for (size_t i = 0; i < X.shown.size(); ++i) {
        const auto& f = X.shown[i];
        LVITEMW li{};
        li.mask = LVIF_TEXT;
        li.iItem = (int)i;
        li.pszText = (LPWSTR)SevText(f.sev);
        ListView_InsertItem(X.list, &li);
        ListView_SetItemText(X.list, (int)i, 1, (LPWSTR)W(f.title).c_str());
        ListView_SetItemText(X.list, (int)i, 2, (LPWSTR)W(f.act.label).c_str());
    }
    if (!X.shown.empty()) ListView_SetItemState(X.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    int bad = 0, warn = 0;
    for (auto& f : X.shown) { if (f.sev == Sev::Bad) ++bad; else if (f.sev == Sev::Warn) ++warn; }
    X.hintTone = X.shown.empty() ? Tone::Blue : bad ? Tone::Red : warn ? Tone::Orange : Tone::Green;
    SetWindowTextW(X.hint, X.shown.empty() ? L"  Выберите симптом и целевую ОС, затем «Диагностировать». Проверки только читают данные и ничего не меняют."
                                           : W("  " + fmt("Проблем: %d, замечаний: %d. Сначала разберите находки сверху (отсортированы по важности).", bad, warn)).c_str());
    InvalidateRect(X.hint, nullptr, TRUE);
}

const Finding* Sel() {
    int s = ListView_GetNextItem(X.list, -1, LVNI_SELECTED);
    return (s >= 0 && s < (int)X.shown.size()) ? &X.shown[(size_t)s] : nullptr;
}

void ShowDetail() {
    const Finding* f = Sel();
    InvalidateRect(X.detail, nullptr, TRUE);
    if (!f) { SetWindowTextW(X.detail, L""); EnableWindow(X.bAct, FALSE); return; }
    std::string t = f->title + "\r\n\r\n" + f->detail + "\r\n\r\n";
    t += f->act.label.empty() ? "Рекомендованного действия нет (информационная находка)." : "Рекомендуемое действие: " + f->act.label;
    SetWindowTextW(X.detail, W(t).c_str());
    EnableWindow(X.bAct, f->act.k != TAct::None && !UiRunning());
}

void Diagnose() {
    if (UiRunning()) { MessageBoxW(X.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    int s = (int)SendMessageW(X.symptom, CB_GETCURSEL, 0, 0);
    if (s < 0) return;
    Target tg;
    if (const Target* t = TbCur(X.tb)) tg = *t;
    X.tgt = tg;
    UiSelectTarget(tg);
    UiStartJob("triage", std::string("Что случилось? — ") + SymptomName(s), [s](Ctx& c) { c.opt.symptom = s; ModTriage(c); }, tg.valid ? &tg : nullptr);
}

void RunAction() {
    const Finding* f = Sel();
    if (!f || f->act.k == TAct::None) return;
    TAct a = f->act;
    UiSelectTarget(X.tgt);
    switch (a.k) {
        case TAct::Catalog: UiRunCatalog(a.no); break;
        case TAct::Module: UiRunModule(a.name); break;
        case TAct::Playbook: UiRunPlaybook(a.name); break;
        case TAct::Window:
            if (a.name == "storage") OpenStorageAccess();
            else if (a.name == "bcd") OpenBcdManager();
            else if (a.name == "autoruns") OpenAutoruns();
            else if (a.name == "registry") OpenRegistryEditor();
            else if (a.name == "winre") OpenWinReManager();
            else if (a.name == "profiles") OpenProfilesTool();
            else if (a.name == "updates") OpenUpdatesTool();
            else if (a.name == "accounts") OpenAccountsTool();
            else if (a.name == "sysrepair-esp") OpenSysRepairTool(0);
            else if (a.name == "sysrepair-shell") OpenSysRepairTool(1);
            else if (a.name == "sysrepair-print") OpenSysRepairTool(2);
            else if (a.name == "sysrepair-mem") OpenSysRepairTool(3);
            else OpenFixWizard();
            break;
        case TAct::Fixes: {
            if (UiRunning()) { MessageBoxW(X.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
            std::wstring list;
            bool danger = false;
            for (int id : a.ids)
                for (const auto& d : FixList())
                    if (d.id == id) { list += L"  • " + W(d.title) + L"\n"; if (d.risk == Risk::Danger) danger = true; }
            std::wstring msg = L"Целевая ОС: " + W(X.tgt.label) + L"\n\nБудут выполнены исправления:\n" + list + L"\nПеред изменениями сохраняются копии кустов и веток реестра. Продолжить?";
            if (MessageBoxW(X.wnd, msg.c_str(), L"Подтверждение исправлений", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
            if (danger && MessageBoxW(X.wnd, L"Среди исправлений есть ОПАСНЫЕ. Убедитесь, что есть копия диска.\n\nПодтвердите повторно.", L"Повторное подтверждение", MB_YESNO | MB_ICONSTOP | MB_DEFBUTTON2) != IDYES) return;
            Target tg = X.tgt;
            std::vector<int> ids = a.ids;
            UiStartJob("fixes", "Исправления из мастера «Что случилось?»", [ids](Ctx& c) { c.opt.fixIds = ids; ModFixes(c); }, &tg);
            break;
        }
        default: break;
    }
}

Tone SevTone(Sev s) { return s == Sev::Bad ? Tone::Red : s == Sev::Warn ? Tone::Orange : Tone::Green; }

// Кнопка «Не загружается после обновления…»: встроенный сценарий из 5 шагов для выбранной целевой ОС.
void RunAfterUpdate() {
    if (UiRunning()) { MessageBoxW(X.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    Target tg;
    if (const Target* t = TbCur(X.tb)) tg = *t;
    if (!tg.valid) { MessageBoxW(X.wnd, L"Выберите целевую ОС.", L"Что случилось?", MB_OK | MB_ICONINFORMATION); return; }
    X.tgt = tg;
    UiSelectTarget(tg);
    UiRunPlaybook("repair-after-update");
}

void Layout() {
    RECT rc;
    GetClientRect(X.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m;
    Place(X.banner, m, y, W_ - 2 * m, S(30));
    y += S(38);
    X.symBand = {m, y, W_ - m, y + S(52)};
    Place(X.symLabel, m + S(14), y + S(11), S(190), S(30));
    Place(X.symptom, m + S(210), y + S(10), W_ - 2 * m - S(224), S(420));
    InvalidateRect(X.wnd, &X.symBand, TRUE);
    y += S(60);
    int runW = S(230);
    PlaceTargetBar(X.tb, m, y, W_ - 2 * m - runW - S(8));
    Place(X.bRun, W_ - m - runW, y, runW, S(52));
    y += S(60);
    Place(X.hint, m, y, W_ - 2 * m, S(30));
    y += S(36);
    int bh = S(34), detH = S(140);
    int listH = std::max(S(90), H - y - S(22) - detH - bh - 3 * m);
    Place(X.list, m, y, W_ - 2 * m, listH);
    y += listH + S(4);
    Place(X.legend, m, y, W_ - 2 * m, S(18));
    y += S(22);
    Place(X.detail, m, y, W_ - 2 * m, detH);
    y += detH + m;
    Place(X.bAct, m, y, S(330), bh);
    Place(X.bFull, m + S(338), y, S(250), bh);
    Place(X.bAfterUpd, m + S(596), y, std::max(S(200), W_ - m - S(118) - (m + S(596))), bh);
    Place(X.bClose, W_ - m - S(110), y, S(110), bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (X.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1060); mm->ptMinTrackSize.y = S(700); return 0; }
        case WM_PAINT: {   // подсвеченные панели «Что случилось?» и «Целевая ОС» (элементы рисуются поверх)
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            theme::PaintTargetPanel(dc, X.symBand);
            theme::PaintTargetPanel(dc, X.tb.band);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(X.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            if ((HWND)wp == X.list) return ListContextMenu(h, X.list, lp, {ID_ACT, 0, ID_RUN, ID_FULL, ID_AFTERUPD});
            return 0;
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)wp;
            HWND c = (HWND)lp;
            if (HBRUSH b = TargetBarColor(X.tb, dc, c)) return (LRESULT)b;
            if (c == X.symLabel) { SetBkColor(dc, theme::TintColor()); SetTextColor(dc, RGB(0, 110, 100)); return (LRESULT)theme::TintBrush(); }
            if (c == X.banner) { SetBkColor(dc, ToneFill(Tone::Green, 16)); SetTextColor(dc, RGB(20, 90, 45)); return (LRESULT)ToneBrush(Tone::Green, 16); }
            if (c == X.hint) { SetBkColor(dc, ToneFill(X.hintTone, 16)); SetTextColor(dc, theme::Mix(ToneColor(X.hintTone), RGB(0, 0, 0), 30)); return (LRESULT)ToneBrush(X.hintTone, 16); }
            if (c == X.detail) { const Finding* f = Sel(); return (LRESULT)DescColor(dc, f ? SevTone(f->sev) : Tone::None); }
            break;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_RUN: Diagnose(); break;
                case ID_ACT: RunAction(); break;
                case ID_FULL: UiRunModule("full"); break;
                case ID_AFTERUPD: RunAfterUpdate(); break;
                case ID_CLOSE: DestroyWindow(h); break;
                case ID_TARGET: if (HIWORD(wp) == CBN_SELCHANGE) UpdateTargetChip(X.tb); break;
            }
            return 0;
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == X.list) {
                if (nh->code == LVN_ITEMCHANGED) ShowDetail();
                else if (nh->code == NM_DBLCLK) RunAction();
                else if (nh->code == NM_CUSTOMDRAW)   // красный — проблема, оранжевый — внимание, зелёный — в порядке
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)X.shown.size() ? SevTone(X.shown[(size_t)i].sev) : Tone::None; }, 0, true);
            }
            return 0;
        }
        case WM_DESTROY: X.wnd = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

void OpenTriageImpl() {
    if (X.wnd) { ShowWindow(X.wnd, SW_RESTORE); SetForegroundWindow(X.wnd); return; }
    RegisterOnce(L"WRTriage", Proc);
    X = T();
    X.wnd = CreateWindowExW(0, L"WRTriage", L"Что случилось? — диагностика по симптому (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, S(1180), S(800),
                            g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = X.wnd;
    X.banner = Mk(h, L"STATIC", L"  Проверки только читают систему. Исправление — только кнопкой «Выполнить рекомендованное действие…» и после подтверждения.",
                  SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, ID_BANNER);
    SendMessageW(X.banner, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    X.symLabel = Mk(h, L"STATIC", L"Что случилось?", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, ID_SYMLABEL);
    SendMessageW(X.symLabel, WM_SETFONT, (WPARAM)theme::Big(), TRUE);
    X.symptom = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_SYMPTOM);
    SendMessageW(X.symptom, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    for (int i = 0; i < SymptomCount(); ++i) SendMessageW(X.symptom, CB_ADDSTRING, 0, (LPARAM)W(SymptomName(i)).c_str());
    SendMessageW(X.symptom, CB_SETCURSEL, 0, 0);
    MkTargetBar(h, X.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    X.tb.list = &X.targets;
    X.tb.onlineChip = L"Работающая Windows";
    X.targets = FillTargetCombo(X.tb.combo, false);
    UpdateTargetChip(X.tb);
    X.bRun = MkBtn(h, L"Диагностировать", ID_RUN, Tone::Blue);
    X.hint = Mk(h, L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, ID_HINT);
    SendMessageW(X.hint, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    X.list = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(X.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Важность", L"Находка", L"Рекомендуемое действие"};
    int cw[] = {S(110), S(590), S(360)};
    for (int i = 0; i < 3; ++i) { LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)cols[i]; c.cx = cw[i]; ListView_InsertColumn(X.list, i, &c); }
    X.legend = MkLegend(h, ID_LEGEND, {{Tone::Red, L"проблема — разберите первой"}, {Tone::Orange, L"внимание"}, {Tone::Green, L"в порядке"}});
    X.detail = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, ID_DETAIL, WS_EX_CLIENTEDGE);
    SendMessageW(X.detail, WM_SETFONT, (WPARAM)theme::Body(), TRUE);
    X.bAct = MkBtn(h, L"Выполнить рекомендованное действие…", ID_ACT, Tone::Orange);
    X.bFull = MkBtn(h, L"Полная диагностика + отчёт", ID_FULL, Tone::Blue);
    X.bAfterUpd = MkBtn(h, L"Не загружается после обновления…", ID_AFTERUPD, Tone::Orange);
    X.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    EnableWindow(X.bAct, FALSE);
    Layout();
    Fill();
    ShowWindow(h, SW_SHOW);
}

void OpenTriageWithImpl(int symptom) {
    OpenTriageImpl();
    if (!X.wnd || symptom < 0 || symptom >= SymptomCount()) return;
    SendMessageW(X.symptom, CB_SETCURSEL, (WPARAM)symptom, 0);
    X.targets = FillTargetCombo(X.tb.combo, false);   // цель — как в главном окне
    UpdateTargetChip(X.tb);
    Diagnose();
}

void TriageJobDone() { if (X.wnd) { Fill(); ShowDetail(); } }

}  // namespace ui
}  // namespace wr
