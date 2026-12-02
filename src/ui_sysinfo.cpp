// Сведения о системе (вкладка «1 Старт»): разделы слева, «параметр — значение» справа, датчики, экспорт в HTML/TXT.
// Только чтение. Раздел «Операционная система» — для выбранной целевой Windows (в том числе офлайн).
#include "ui_target.h"
#include "modules/sysinfo.h"
#include "win/offreg.h"
#include <shellapi.h>

namespace wr {
namespace ui {

namespace {

enum { ID_TARGET = 7701, ID_SECTIONS, ID_LIST, ID_TLABEL, ID_NOTE, ID_SENSORS, ID_SAVE, ID_COPY, ID_REFRESH, ID_CLOSE, ID_CHIP };

struct State {
    HWND wnd = nullptr, combo, sections, list, note;
    HWND bSensors, bSave, bCopy, bRefresh, bClose;
    std::vector<Target> targets;
    std::vector<Section> data;
    std::vector<bool> header;   // строки-заголовки раздела в режиме «Все разделы»
    std::vector<Tone> tones;    // цвет строки (заголовок, тревожное значение)
    bool pinned = false;
    TargetBar tb;
};
State P;

Target* CurTarget() {
    int t = (int)SendMessageW(P.combo, CB_GETCURSEL, 0, 0);
    if (t < 0 || t >= (int)P.targets.size()) return nullptr;
    return &P.targets[(size_t)t];
}

// Цвет раздела в списке слева (по смыслу: система, железо, носители, связь/питание, датчики).
Tone SectionTone(const std::string& title) {
    if (title == "Сводка" || title == "Операционная система") return Tone::Blue;
    if (title == "Диски" || title == "Тома") return Tone::Orange;
    if (title == "Сеть" || title == "Батарея") return Tone::Green;
    if (title == "Датчики") return Tone::Red;
    return Tone::Teal;
}
// Тревожные значения подсвечиваются: перегрев, плохой SMART, изношенная батарея, мало места.
Tone ValueTone(const std::string& v) {
    std::string l = toLowerUtf8(v);
    if (containsAny(l, {"перегрев", "overheating", "горячо", "hot, check", "pred fail", "warning", "unhealthy", "ошибки r=", "errors r="})) return Tone::Red;
    if (containsAny(l, {"стоит заменить", "consider replacing", "не подключён", "not connected", "выключен", "не найден", "not found"})) return Tone::Orange;
    if (containsAny(l, {"healthy", "в норме"})) return Tone::Green;
    return Tone::None;
}

void AddRow(int& i, const std::string& k, const std::string& v, bool head) {
    std::wstring wk = WRaw(Tr(k)), wv = WRaw(Tr(v));
    LVITEMW li{};
    li.mask = LVIF_TEXT; li.iItem = i; li.pszText = (LPWSTR)wk.c_str();
    ListView_InsertItem(P.list, &li);
    ListView_SetItemText(P.list, i, 1, (LPWSTR)wv.c_str());
    P.header.push_back(head);
    P.tones.push_back(head ? Tone::Blue : ValueTone(v));
    ++i;
}

void ShowSection() {
    int sel = (int)SendMessageW(P.sections, LB_GETCURSEL, 0, 0);
    SendMessageW(P.list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(P.list);
    P.header.clear();
    P.tones.clear();
    int i = 0;
    std::string notes;
    auto one = [&](const Section& s, bool withHead) {
        if (withHead) AddRow(i, s.title, "", true);
        for (const auto& r : s.rows) AddRow(i, r.first, r.second, false);
        for (const auto& n : s.notes) notes += Tr(n) + "  ";
    };
    if (sel <= 0) for (const auto& s : P.data) one(s, true);
    else if (sel - 1 < (int)P.data.size()) one(P.data[(size_t)sel - 1], false);
    SendMessageW(P.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(P.list, nullptr, TRUE);
    SetWindowTextW(P.note, WRaw(notes).c_str());
}

void FillSections() {
    int keep = (int)SendMessageW(P.sections, LB_GETCURSEL, 0, 0);
    SendMessageW(P.sections, LB_RESETCONTENT, 0, 0);
    SendMessageW(P.sections, LB_ADDSTRING, 0, (LPARAM)TrW(L"Все разделы").c_str());
    for (const auto& s : P.data) SendMessageW(P.sections, LB_ADDSTRING, 0, (LPARAM)WRaw(Tr(s.title)).c_str());
    SendMessageW(P.sections, LB_SETCURSEL, keep >= 0 && keep <= (int)P.data.size() ? keep : 1, 0);
}

void Collect() {
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    Target* t = CurTarget();
    Target none;
    P.data = SysInfoCollect(t ? *t : none);
    SetCursor(old);
    FillSections();
    ShowSection();
}

void RefreshSensors() {
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    Section s = SysInfoSensors();
    SetCursor(old);
    for (size_t i = 0; i < P.data.size(); ++i)
        if (P.data[i].title == s.title) {
            P.data[i] = s;
            SendMessageW(P.sections, LB_SETCURSEL, (WPARAM)(i + 1), 0);
        }
    ShowSection();
}

std::string Subtitle() {
    Target* t = CurTarget();
    return NiceNow() + " · " + GetEnv().computer + (t ? " · " + t->label : std::string()) + " · " + kAppName + " " + kAppVersion;
}

void Save() {
    std::string dir = DataDir() + "Reports\\" + Stamp() + "_sysinfo\\";
    MakeDirs(dir);
    std::string html = dir + "sysinfo.html", txt = dir + "sysinfo.txt";
    bool ok = WriteText(html, SysInfoHtml(P.data, Subtitle()), false) && WriteText(txt, SysInfoText(P.data));
    if (!ok) { MessageBoxW(P.wnd, W("Не удалось сохранить отчёт в " + dir).c_str(), L"Сведения о системе", MB_OK | MB_ICONWARNING); return; }
    Logger::I().log(Lvl::Ok, "Сведения о системе сохранены: " + html);
    ShellExecuteW(P.wnd, L"open", W(html).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void Layout() {
    RECT rc;
    GetClientRect(P.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    y = PlaceTargetBar(P.tb, m, y, W_ - 2 * m, S(250)) + S(8);
    int sw = S(230), bottom = H - m - bh - S(8) - S(36);
    Place(P.sections, m, y, sw, bottom - y);
    Place(P.list, m + sw + S(8), y, W_ - 2 * m - sw - S(8), bottom - y);
    Place(P.note, m, bottom + S(4), W_ - 2 * m, S(32));
    y = H - m - bh;
    int x = m;
    Place(P.bSensors, x, y, S(200), bh); x += S(206);
    Place(P.bSave, x, y, S(230), bh); x += S(236);
    Place(P.bCopy, x, y, S(160), bh);
    Place(P.bRefresh, W_ - m - S(200), y, S(96), bh);
    Place(P.bClose, W_ - m - S(98), y, S(98), bh);
    ListView_SetColumnWidth(P.list, 1, W_ - 2 * m - sw - S(8) - S(300) - S(30));
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (P.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(900); mm->ptMinTrackSize.y = S(560); return 0; }
        case WM_PAINT: PaintTargetBar(h, P.tb); return 0;
        case WM_MEASUREITEM: {
            auto* mi = (MEASUREITEMSTRUCT*)lp;
            if (mi && mi->CtlType == ODT_LISTBOX) { mi->itemHeight = S(30); return TRUE; }
            if (TargetBarMeasure(lp)) return TRUE;
            break;
        }
        case WM_DRAWITEM: {
            if (TargetBarDraw(P.tb, lp)) return TRUE;
            auto* d = (DRAWITEMSTRUCT*)lp;
            if (d && d->CtlType == ODT_LISTBOX && d->hwndItem == P.sections && d->itemID != (UINT)-1) {
                Tone t = d->itemID == 0 ? Tone::Gray : d->itemID - 1 < P.data.size() ? SectionTone(P.data[d->itemID - 1].title) : Tone::None;
                bool sel = (d->itemState & ODS_SELECTED) != 0;
                RECT r = d->rcItem;
                HBRUSH bg = CreateSolidBrush(sel ? ToneFill(t, 28) : GetSysColor(COLOR_WINDOW));
                FillRect(d->hDC, &r, bg);
                DeleteObject(bg);
                RECT bar{r.left + S(4), r.top + S(5), r.left + S(9), r.bottom - S(5)};
                HBRUSH bb = CreateSolidBrush(ToneColor(t));
                FillRect(d->hDC, &bar, bb);
                DeleteObject(bb);
                wchar_t txt[256] = L"";
                SendMessageW(P.sections, LB_GETTEXT, d->itemID, (LPARAM)txt);
                SetBkMode(d->hDC, TRANSPARENT);
                SetTextColor(d->hDC, sel ? theme::Mix(ToneColor(t), RGB(0, 0, 0), 35) : theme::Text());
                HGDIOBJ of = SelectObject(d->hDC, sel ? theme::Semi() : g_ui.font);
                RECT tr{r.left + S(16), r.top, r.right - S(4), r.bottom};
                DrawTextW(d->hDC, txt, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(d->hDC, of);
                return TRUE;
            }
            break;
        }
        case WM_CONTEXTMENU:
            if ((HWND)wp == P.list) return ListContextMenu(h, P.list, lp, {ID_SENSORS, ID_SAVE, ID_COPY, 0, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(P.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            break;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_TARGET && code == CBN_SELCHANGE) { UpdateTargetChip(P.tb); Collect(); }
            else if (id == ID_SECTIONS && code == LBN_SELCHANGE) ShowSection();
            else if (id == ID_SENSORS) RefreshSensors();
            else if (id == ID_SAVE) Save();
            else if (id == ID_COPY) ClipText(P.wnd, WRaw(SysInfoText(P.data)));
            else if (id == ID_REFRESH) { P.targets = FillTargetCombo(P.combo, false); UpdateTargetChip(P.tb); Collect(); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == P.list && nh->code == NM_CUSTOMDRAW)
                return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)P.tones.size() ? P.tones[(size_t)i] : Tone::None; }, 1, true);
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

void OpenSysInfoToolImpl() {
    if (P.wnd) { ShowWindow(P.wnd, SW_RESTORE); SetForegroundWindow(P.wnd); return; }
    RegisterOnce(L"WRSysInfo", Proc);
    P = State();
    Hives().pin();   // кусты офлайн-Windows остаются загруженными, пока окно открыто
    P.pinned = true;
    P.wnd = CreateWindowExW(0, L"WRSysInfo", L"Сведения о системе (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1120), S(760), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = P.wnd;
    MkTargetBar(h, P.tb, ID_TLABEL, ID_TARGET, ID_CHIP, L"Раздел «ОС» — для Windows:");
    P.tb.list = &P.targets;
    P.tb.onlineChip = L"Работающая Windows";
    P.tb.offlineChip = L"Офлайн-Windows (ОС с диска)";
    P.combo = P.tb.combo;
    P.targets = FillTargetCombo(P.combo, false);
    UpdateTargetChip(P.tb);
    P.sections = Mk(h, L"LISTBOX", L"", LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, ID_SECTIONS, WS_EX_CLIENTEDGE);
    P.list = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(P.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Параметр", L"Значение"};
    int cw[] = {S(300), S(520)};
    for (int i = 0; i < 2; ++i) { LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)cols[i]; c.cx = cw[i]; ListView_InsertColumn(P.list, i, &c); }
    P.note = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_NOTE);
    P.bSensors = MkBtn(h, L"Обновить датчики", ID_SENSORS, Tone::Blue);
    P.bSave = MkBtn(h, L"Сохранить отчёт (HTML)…", ID_SAVE, Tone::Green);
    P.bCopy = MkBtn(h, L"Копировать всё", ID_COPY, Tone::Gray);
    P.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    P.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    Layout();
    Collect();
    ShowWindow(h, SW_SHOW);
}

}  // namespace ui

void OpenSysInfoTool() { ui::OpenSysInfoToolImpl(); }

}  // namespace wr
