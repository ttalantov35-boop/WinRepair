// Общие элементы окон инструментов (профили, обновления, учётные записи, сведения о системе):
//  * панель «Целевая ОС» как в главном окне — подсвеченная рамка, крупная подпись, цветные пункты списка систем
//    (зелёный — работающая Windows, оранжевый — офлайн-Windows с диска) и цветная плашка режима справа;
//  * подсветка поля описания цветом выбранной строки;
//  * меню правой кнопки мыши для таблицы: действия окна (те же кнопки, с их доступностью) + копирование.
#pragma once
#include "ui_tools_common.h"

namespace wr {
namespace ui {

// ---- панель выбора целевой ОС ----------------------------------------------------------------------------
struct TargetBar {
    HWND label = nullptr, combo = nullptr, chip = nullptr;
    RECT band{};
    const std::vector<Target>* list = nullptr;   // системы в том же порядке, что пункты списка
    const wchar_t* onlineChip = L"Работающая Windows — изменения сразу";
    const wchar_t* offlineChip = L"Офлайн-Windows (с диска)";
};

inline Tone TargetTone(const Target* t) { return !t ? Tone::Red : t->online ? Tone::Green : Tone::Orange; }

inline const Target* TbCur(const TargetBar& tb) {
    if (!tb.list || !tb.combo) return nullptr;
    int i = (int)SendMessageW(tb.combo, CB_GETCURSEL, 0, 0);
    return i >= 0 && i < (int)tb.list->size() ? &(*tb.list)[(size_t)i] : nullptr;
}

inline void MkTargetBar(HWND parent, TargetBar& tb, int idLabel, int idCombo, int idChip, const wchar_t* caption = L"Целевая ОС:") {
    tb.label = Mk(parent, L"STATIC", caption, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, idLabel);
    SendMessageW(tb.label, WM_SETFONT, (WPARAM)theme::Big(), TRUE);
    tb.combo = Mk(parent, L"COMBOBOX", L"", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, idCombo);
    SendMessageW(tb.combo, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    tb.chip = Mk(parent, L"STATIC", L"", SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX, idChip);
    SendMessageW(tb.chip, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
}

// Размещает панель во всю ширину w; labelW — ширина подписи (0 — по умолчанию). Возвращает нижнюю границу.
inline int PlaceTargetBar(TargetBar& tb, int x, int y, int w, int labelW = 0) {
    int h = S(52);
    tb.band = {x, y, x + w, y + h};
    int lw = labelW ? labelW : S(132), chipW = S(320);
    Place(tb.label, x + S(14), y + S(11), lw, S(30));
    int cx = x + S(14) + lw + S(6);
    Place(tb.combo, cx, y + S(10), x + w - chipW - S(14) - cx - S(10), S(420));
    Place(tb.chip, x + w - chipW - S(12), y + S(11), chipW, S(30));
    if (tb.combo) InvalidateRect(GetParent(tb.combo), &tb.band, TRUE);
    return y + h;
}

inline void UpdateTargetChip(TargetBar& tb) {
    const Target* t = TbCur(tb);
    SetWindowTextW(tb.chip, !t ? L"Windows не выбрана" : t->online ? tb.onlineChip : tb.offlineChip);
    InvalidateRect(tb.chip, nullptr, TRUE);
}

inline HBRUSH ToneBrush(Tone t, int pct) {   // кэш кистей: светлый фон цвета t (pct % цвета поверх белого)
    static std::map<int, HBRUSH> cache;
    int key = (int)t * 1000 + pct;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    HBRUSH b = CreateSolidBrush(t == Tone::None ? GetSysColor(COLOR_WINDOW) : theme::Mix(RGB(255, 255, 255), ToneColor(t), pct));
    cache[key] = b;
    return b;
}
inline COLORREF ToneFill(Tone t, int pct) { return t == Tone::None ? GetSysColor(COLOR_WINDOW) : theme::Mix(RGB(255, 255, 255), ToneColor(t), pct); }

// WM_CTLCOLORSTATIC для подписи и плашки панели; nullptr — не наш элемент.
inline HBRUSH TargetBarColor(TargetBar& tb, HDC dc, HWND ctl) {
    if (ctl == tb.label) {
        SetBkColor(dc, theme::TintColor());
        SetTextColor(dc, RGB(18, 64, 140));
        return theme::TintBrush();
    }
    if (ctl == tb.chip) {
        Tone t = TargetTone(TbCur(tb));
        SetBkColor(dc, ToneFill(t, 24));
        SetTextColor(dc, theme::Mix(ToneColor(t), RGB(0, 0, 0), 25));
        return ToneBrush(t, 24);
    }
    return nullptr;
}

// WM_PAINT окна: рамка-подсветка панели (элементы рисуются поверх — у окна WS_CLIPCHILDREN).
inline void PaintTargetBar(HWND wnd, const TargetBar& tb) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(wnd, &ps);
    theme::PaintTargetPanel(dc, tb.band);
    EndPaint(wnd, &ps);
}

inline bool TargetBarMeasure(LPARAM lp) {
    auto* mi = (MEASUREITEMSTRUCT*)lp;
    if (!mi || mi->CtlType != ODT_COMBOBOX) return false;
    mi->itemHeight = S(26);
    return true;
}

// WM_DRAWITEM пунктов списка систем: цветная полоса, имя системы, справа — «работает сейчас» / «офлайн».
inline bool TargetBarDraw(const TargetBar& tb, LPARAM lp) {
    auto* d = (DRAWITEMSTRUCT*)lp;
    if (!d || d->CtlType != ODT_COMBOBOX || d->hwndItem != tb.combo) return false;
    HDC dc = d->hDC;
    RECT r = d->rcItem;
    const Target* t = (tb.list && d->itemID != (UINT)-1 && d->itemID < tb.list->size()) ? &(*tb.list)[d->itemID] : nullptr;
    Tone tone = TargetTone(t);
    bool sel = (d->itemState & ODS_SELECTED) && !(d->itemState & ODS_COMBOBOXEDIT);
    HBRUSH bg = CreateSolidBrush(sel ? ToneFill(tone, 30) : GetSysColor(COLOR_WINDOW));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    if (!t) return true;
    RECT bar{r.left + S(4), r.top + S(4), r.left + S(10), r.bottom - S(4)};
    HBRUSH bb = CreateSolidBrush(ToneColor(tone));
    FillRect(dc, &bar, bb);
    DeleteObject(bb);
    wchar_t text[512] = L"";
    SendMessageW(tb.combo, CB_GETLBTEXT, d->itemID, (LPARAM)text);
    SetBkMode(dc, TRANSPARENT);
    std::wstring tag = TrW(t->online ? L"работает сейчас" : L"офлайн, с диска");
    HGDIOBJ of = SelectObject(dc, theme::Small());
    SIZE ts{};
    GetTextExtentPoint32W(dc, tag.c_str(), (int)tag.size(), &ts);
    RECT tr{r.right - ts.cx - S(10), r.top, r.right - S(6), r.bottom};
    SetTextColor(dc, ToneColor(tone));
    DrawTextW(dc, tag.c_str(), (int)tag.size(), &tr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
    SelectObject(dc, theme::Semi());
    RECT xr{r.left + S(16), r.top, tr.left - S(8), r.bottom};
    SetTextColor(dc, theme::Text());
    DrawTextW(dc, text, -1, &xr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, of);
    return true;
}

// ---- подсветка поля описания ---------------------------------------------------------------------------
inline HBRUSH DescColor(HDC dc, Tone t) {
    SetBkColor(dc, ToneFill(t, 9));
    SetTextColor(dc, theme::Text());
    return ToneBrush(t, 9);
}

// ---- меню правой кнопки мыши для таблицы -------------------------------------------------------------------
// buttons — id кнопок окна (0 — разделитель): текст и доступность берутся у самих кнопок. Возвращает 1 (обработано).
inline LRESULT ListContextMenu(HWND wnd, HWND list, LPARAM lp, std::initializer_list<int> buttons) {
    POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
    int cell = 0;
    if (lp == (LPARAM)-1) {
        RECT r;
        GetWindowRect(list, &r);
        pt = {r.left + S(12), r.top + S(12)};
        int s = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        if (s >= 0) { RECT ir{}; ListView_GetItemRect(list, s, &ir, LVIR_BOUNDS); POINT p{ir.left + S(12), ir.bottom}; ClientToScreen(list, &p); pt = p; }
    } else {
        POINT c = pt;
        ScreenToClient(list, &c);
        LVHITTESTINFO hi{};
        hi.pt = c;
        int i = ListView_SubItemHitTest(list, &hi);
        if (i >= 0) { ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); cell = hi.iSubItem; }
    }
    int sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    enum { C_CELL = 0xFF01, C_ROW, C_ALL };
    HMENU m = CreatePopupMenu();
    bool any = false, pendingSep = false;
    for (int id : buttons) {
        if (!id) { pendingSep = any; continue; }
        HWND b = GetDlgItem(wnd, id);
        if (!b) continue;
        wchar_t t[256] = L"";
        GetWindowTextW(b, t, 256);
        if (pendingSep) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); pendingSep = false; }
        AppendMenuW(m, MF_STRING | (IsWindowEnabled(b) ? 0 : MF_GRAYED), (UINT_PTR)id, t);
        any = true;
    }
    if (any) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (sel < 0 ? MF_GRAYED : 0), C_CELL, TrW(L"Копировать ячейку").c_str());
    AppendMenuW(m, MF_STRING | (sel < 0 ? MF_GRAYED : 0), C_ROW, TrW(L"Копировать выбранную строку").c_str());
    AppendMenuW(m, MF_STRING | (ListView_GetItemCount(list) == 0 ? MF_GRAYED : 0), C_ALL, TrW(L"Копировать всю таблицу").c_str());
    SetForegroundWindow(wnd);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, wnd, nullptr);
    DestroyMenu(m);
    if (c == C_CELL && sel >= 0) {
        wchar_t buf[2048] = L"";
        ListView_GetItemText(list, sel, cell, buf, 2048);
        ClipText(wnd, buf);
    } else if (c == C_ROW && sel >= 0) ClipText(wnd, ListRowText(list, sel));
    else if (c == C_ALL) {
        std::wstring all;
        for (int i = 0, n = ListView_GetItemCount(list); i < n; ++i) all += ListRowText(list, i) + L"\r\n";
        ClipText(wnd, all);
    } else if (c > 0) SendMessageW(wnd, WM_COMMAND, MAKEWPARAM(c, BN_CLICKED), (LPARAM)GetDlgItem(wnd, c));
    return 1;
}

}  // namespace ui
}  // namespace wr
