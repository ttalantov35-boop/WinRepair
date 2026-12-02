// Shared UI plumbing: modal form dialog, target combo, public entry points.
#include "ui_tools_common.h"
#include "modules/bcd.h"
#include "win/offreg.h"
#include "modules/rescue_image.h"   // отключить подключённые образы при выходе
#include "modules/rescue.h"         // убрать папки-ссылки на теневые копии
#include <shlobj.h>   // SHBrowseForFolderW — выбор папки (работает и в WinPE, без COM)

namespace wr {

UiHost g_ui;

namespace ui {

bool EnterClicksButton(const MSG& msg);   // ниже: управление с клавиатуры

namespace {
struct FormState {
    std::vector<FormField>* f = nullptr;
    std::vector<HWND> ctl;
    bool done = false, ok = false;
    const FormStyle* style = nullptr;   // оформленная форма (nullptr или !big — обычная)
    std::vector<HWND> labels;
    HWND note = nullptr;
};
// Шрифты оформленной формы — от шрифта программы, как в окне «Найти удалённые файлы».
HFONT FormFont(double scale, int weight) {
    LOGFONTW lf{};
    GetObjectW(g_ui.font, sizeof lf, &lf);
    lf.lfHeight = (LONG)(lf.lfHeight * scale);
    lf.lfWeight = weight;
    return CreateFontIndirectW(&lf);
}
HFONT FormLabelFont() { static HFONT f = FormFont(1.15, FW_BOLD); return f; }
HFONT FormFieldFont() { static HFONT f = FormFont(1.12, FW_SEMIBOLD); return f; }
HFONT FormMainFont() { static HFONT f = FormFont(1.20, FW_BOLD); return f; }

// «Обзор…»: стандартное окно выбора файла. Стартует с того, что уже набрано в поле (файл — выделен,
// папка — открыта); кавычки из «Копировать как путь» снимаются. Выбранный путь вписывается в поле.
void BrowseForField(HWND owner, const FormField& f, HWND ctl) {
    std::wstring cur = GetText(ctl);
    while (!cur.empty() && (cur.front() == L'"' || cur.front() == L' ')) cur.erase(cur.begin());
    while (!cur.empty() && (cur.back() == L'"' || cur.back() == L' ')) cur.pop_back();
    wchar_t file[MAX_PATH * 2] = L"";
    std::wstring dir;
    DWORD a = cur.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(cur.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) dir = cur;
    else if (a != INVALID_FILE_ATTRIBUTES && cur.size() < MAX_PATH) lstrcpynW(file, cur.c_str(), (int)(sizeof file / sizeof file[0]));
    else if (!cur.empty()) {   // набран несуществующий файл — открываем его папку, если она есть
        size_t k = cur.find_last_of(L'\\');
        if (k != std::wstring::npos) {
            std::wstring d = cur.substr(0, k + 1);
            DWORD da = GetFileAttributesW(d.c_str());
            if (da != INVALID_FILE_ATTRIBUTES && (da & FILE_ATTRIBUTE_DIRECTORY)) dir = d;
        }
    }
    // Фильтр "Описание|маска|…": описания переводятся, разделители '|' → '\0', в конце двойной '\0'.
    std::wstring src = f.browseFilter.empty() ? std::wstring(L"Все файлы (*.*)|*.*|") : f.browseFilter, filt, part;
    int n = 0;
    for (wchar_t ch : src) {
        if (ch != L'|') { part += ch; continue; }
        filt += (n % 2 == 0 ? TrW(part) : part);
        filt.push_back(L'\0');
        part.clear();
        ++n;
    }
    filt.push_back(L'\0');
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = owner;
    o.lpstrFilter = filt.c_str();
    o.lpstrFile = file;
    o.nMaxFile = (DWORD)(sizeof file / sizeof file[0]);
    o.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
    if (!GetOpenFileNameW(&o)) return;
    SetWindowTextW(ctl, file);
    SetFocus(ctl);
}

// ---- выбор пути из меню (FormField::pickMenu) ----
constexpr UINT WM_FORM_PICK = WM_APP + 77;   // от поля ввода: правый клик (wp — поле, lp — координаты)
const wchar_t kOldProcProp[] = L"WRFormOldProc";

std::wstring StripQuotes(std::wstring s) {
    while (!s.empty() && (s.front() == L'"' || s.front() == L' ')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L'"' || s.back() == L' ')) s.pop_back();
    return s;
}
bool IsDirW(const std::wstring& p) {
    DWORD a = p.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
// Путь вписывается без перевода: (SetWindowTextW) в скобках — настоящая функция, не макрос TrSetWindowText.
void PutPath(HWND ctl, const std::wstring& p) {
    (SetWindowTextW)(ctl, p.c_str());
    SetFocus(ctl);
    SendMessageW(ctl, EM_SETSEL, (WPARAM)p.size(), (LPARAM)p.size());
}

int CALLBACK PickFolderCb(HWND h, UINT m, LPARAM, LPARAM data) {
    if (m == BFFM_INITIALIZED && data) SendMessageW(h, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}
// Окно выбора папки; стартует с набранного в поле (или ближайшей существующей папки выше).
void PickFolder(HWND owner, HWND ctl) {
    std::wstring start = StripQuotes(GetText(ctl));
    while (!start.empty() && !IsDirW(start)) {
        size_t k = start.find_last_of(L'\\');
        std::wstring up = k == std::wstring::npos ? L"" : start.substr(0, k == 2 ? 3 : k);
        if (up == start) up.clear();
        start = up;
    }
    wchar_t disp[MAX_PATH] = L"";
    std::wstring title = TrW(L"Выберите папку");
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.pszDisplayName = disp;
    bi.lpszTitle = title.c_str();
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_EDITBOX;
    bi.lpfn = PickFolderCb;
    bi.lParam = start.empty() ? 0 : (LPARAM)start.c_str();
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t path[MAX_PATH] = L"";
    if (SHGetPathFromIDListW(pidl, path) && path[0]) PutPath(ctl, path);
    ILFree(pidl);
}

// Меню выбора пути: у курсора (правый клик) или под кнопкой «Выбрать…».
void ShowPickMenu(HWND dlg, const FormField& f, HWND ctl, POINT pt) {
    enum { P_FOLDER = 1, P_FILE, P_CUT, P_COPY, P_PASTE, P_ALL, P_PATH0 = 100 };
    bool en = CurrentLang() == Lang::EN;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, P_FOLDER, TrW(L"Выбрать папку…").c_str());
    if (f.pickMenu == 1) AppendMenuW(m, MF_STRING, P_FILE, TrW(L"Выбрать файл…").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    std::vector<std::wstring> paths;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26 && paths.size() < 60; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[4] = {(wchar_t)(L'A' + i), L':', L'\\', 0};
        UINT t = GetDriveTypeW(root);
        if (t == DRIVE_NO_ROOT_DIR || t == DRIVE_UNKNOWN) continue;
        if (f.pickMenu == 2 && t == DRIVE_CDROM) continue;   // на CD/DVD не записать
        std::string text = U(root);
        if (t == DRIVE_FIXED || t == DRIVE_REMOVABLE) {
            wchar_t label[MAX_PATH + 1] = L"", fs[32] = L"";
            UINT em = SetErrorMode(SEM_FAILCRITICALERRORS);   // пустой картридер — без окна «вставьте диск»
            BOOL vi = GetVolumeInformationW(root, label, MAX_PATH + 1, nullptr, nullptr, nullptr, fs, 32);
            ULARGE_INTEGER fr{}, tot{};
            BOOL sp = GetDiskFreeSpaceExW(root, &fr, &tot, nullptr);
            SetErrorMode(em);
            if (vi && label[0]) text += "  " + U(label) + " —";
            if (sp) text += " " + Tr(fmt("%s, свободно %s (%s)", fmtBytes(tot.QuadPart, en).c_str(), fmtBytes(fr.QuadPart, en).c_str(), vi ? U(fs).c_str() : "?"));
            else text += "  " + Tr("нет носителя");
        } else if (t == DRIVE_CDROM) text += "  CD/DVD";
        else if (t == DRIVE_REMOTE) text += "  " + Tr("сетевой диск");
        AppendMenuW(m, MF_STRING, (UINT)(P_PATH0 + paths.size()), WRaw(text).c_str());
        paths.push_back(root);
        std::wstring users = std::wstring(root) + L"Users";
        if (f.pickMenu == 1 && (t == DRIVE_FIXED || t == DRIVE_REMOVABLE) && IsDirW(users)) {
            AppendMenuW(m, MF_STRING, (UINT)(P_PATH0 + paths.size()), WRaw("      " + Tr(fmt("%s — профили пользователей", U(users).c_str()))).c_str());
            paths.push_back(users);
        }
    }
    if (f.pickMenu == 1) {   // открытые снимки (окно «Теневые копии»): их папки можно выбирать как обычные
        auto links = ShadowLinks();
        if (!links.empty()) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        for (auto& l : links) {
            AppendMenuW(m, MF_STRING, (UINT)(P_PATH0 + paths.size()), WRaw(l.second + "  —  " + l.first).c_str());
            paths.push_back(WRaw(l.first));
            std::wstring users = WRaw(l.first) + L"\\Users";
            if (IsDirW(users)) {
                AppendMenuW(m, MF_STRING, (UINT)(P_PATH0 + paths.size()), WRaw("      " + Tr(fmt("%s — профили пользователей", U(users).c_str()))).c_str());
                paths.push_back(users);
            }
        }
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, P_CUT, TrW(L"Вырезать").c_str());
    AppendMenuW(m, MF_STRING, P_COPY, TrW(L"Копировать").c_str());
    AppendMenuW(m, MF_STRING, P_PASTE, TrW(L"Вставить").c_str());
    AppendMenuW(m, MF_STRING, P_ALL, TrW(L"Выделить всё").c_str());
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, dlg, nullptr);
    DestroyMenu(m);
    if (c == P_FOLDER) PickFolder(dlg, ctl);
    else if (c == P_FILE) BrowseForField(dlg, f, ctl);
    else if (c == P_CUT) SendMessageW(ctl, WM_CUT, 0, 0);
    else if (c == P_COPY) SendMessageW(ctl, WM_COPY, 0, 0);
    else if (c == P_PASTE) SendMessageW(ctl, WM_PASTE, 0, 0);
    else if (c == P_ALL) { SetFocus(ctl); SendMessageW(ctl, EM_SETSEL, 0, -1); }
    else if (c >= P_PATH0 && c < P_PATH0 + (int)paths.size()) PutPath(ctl, paths[(size_t)(c - P_PATH0)]);
}

// Поле с pickMenu: правый клик вместо стандартного меню правки — меню выбора пути (правка там тоже есть).
LRESULT CALLBACK PickEditProc(HWND e, UINT m, WPARAM wp, LPARAM lp) {
    auto old = (WNDPROC)GetPropW(e, kOldProcProp);
    if (m == WM_CONTEXTMENU) { SendMessageW(GetParent(e), WM_FORM_PICK, (WPARAM)e, lp); return 0; }
    if (m == WM_NCDESTROY) {
        SetWindowLongPtrW(e, GWLP_WNDPROC, (LONG_PTR)old);
        RemovePropW(e, kOldProcProp);
    }
    return CallWindowProcW(old, e, m, wp, lp);
}

LRESULT CALLBACK FormProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    auto* st = (FormState*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (m) {
        case WM_FORM_PICK:
            if (!st) return 0;
            for (size_t i = 0; i < st->ctl.size(); ++i) {
                if (st->ctl[i] != (HWND)wp) continue;
                POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
                if (pt.x == -1 && pt.y == -1) {   // меню с клавиатуры (Shift+F10) — под полем
                    RECT r;
                    GetWindowRect(st->ctl[i], &r);
                    pt = {r.left, r.bottom};
                }
                ShowPickMenu(h, (*st->f)[i], st->ctl[i], pt);
            }
            return 0;
        case WM_COMMAND:
            if (!st) return 0;
            if (LOWORD(wp) >= 3200 && LOWORD(wp) < 3200 + st->f->size() && HIWORD(wp) == BN_CLICKED) {
                size_t i = LOWORD(wp) - 3200;
                if ((*st->f)[i].pickMenu) {   // «Выбрать…» — то же меню, под кнопкой
                    RECT r;
                    GetWindowRect((HWND)lp, &r);
                    ShowPickMenu(h, (*st->f)[i], st->ctl[i], POINT{r.left, r.bottom});
                } else BrowseForField(h, (*st->f)[i], st->ctl[i]);
                return 0;
            }
            if (LOWORD(wp) == IDOK) {
                for (size_t i = 0; i < st->f->size(); ++i) {
                    FormField& f = (*st->f)[i];
                    if (f.kind == 2) {
                        int sel = (int)SendMessageW(st->ctl[i], CB_GETCURSEL, 0, 0);
                        if (sel >= 0 && sel < (int)f.options.size()) f.value = f.options[(size_t)sel];  // original (untranslated) text
                    } else f.value = GetText(st->ctl[i]);
                }
                st->ok = true;
                st->done = true;
            } else if (LOWORD(wp) == IDCANCEL) st->done = true;
            return 0;
        case WM_CLOSE: if (st) st->done = true; return 0;
        case WM_DRAWITEM:
            if (DrawToolButton(lp)) return TRUE;   // цветные кнопки оформленной формы
            break;
        case WM_CTLCOLORSTATIC:
            if (st && st->style && st->style->big) {
                HDC dc = (HDC)wp;
                if ((HWND)lp == st->note) {
                    static HBRUSH gb = CreateSolidBrush(RGB(232, 245, 236));
                    SetBkColor(dc, RGB(232, 245, 236));
                    SetTextColor(dc, RGB(20, 100, 50));
                    return (LRESULT)gb;
                }
                for (size_t i = 0; i < st->labels.size(); ++i) {
                    if (st->labels[i] != (HWND)lp) continue;
                    int tone = (*st->f)[i].tone;
                    SetBkMode(dc, TRANSPARENT);
                    SetTextColor(dc, tone == 1 ? RGB(214, 110, 0) : tone == 2 ? RGB(30, 130, 60) : RGB(26, 103, 210));
                    return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
                }
            }
            break;
    }
    return DefWindowProcW(h, m, wp, lp);
}
}  // namespace

bool FormDialog(HWND owner, const std::wstring& title, std::vector<FormField>& fields) {
    return FormDialog(owner, title, fields, FormStyle());
}

// Оформленная форма: шире, подписи крупные и цветные, поля крупным шрифтом, плашка сверху, цветные кнопки.
bool FormDialogBig(HWND owner, const std::wstring& title, std::vector<FormField>& fields, const FormStyle& style) {
    RegisterOnce(L"WRForm", FormProc);
    const int w = S(860), pad = S(16), lblH = S(24), ctlH = S(32), gap = S(12), noteH = style.note.empty() ? 0 : S(48), btnH = S(36);
    int total = S(12) + (noteH ? noteH + S(12) : 0);
    for (auto& f : fields) total += lblH + S(2) + (f.kind == 1 ? S(110) : ctlH) + gap;
    total += btnH + S(20);
    RECT orc{0, 0, 800, 600};
    if (owner) GetWindowRect(owner, &orc);
    int x0 = orc.left + ((orc.right - orc.left) - w) / 2, y0 = orc.top + ((orc.bottom - orc.top) - total) / 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    HWND h = CreateWindowExW(WS_EX_DLGMODALFRAME, L"WRForm", title.c_str(), WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, x0, y0, w, total + S(30), owner, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    FormState st;
    st.f = &fields;
    st.style = &style;
    SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)&st);
    RECT cr;
    GetClientRect(h, &cr);
    int cw = cr.right - 2 * pad, y = S(12);
    if (noteH) {
        st.note = Mk(h, L"STATIC", style.note.c_str(), SS_LEFT | SS_NOPREFIX, 2999);
        Place(st.note, pad, y, cw, noteH);
        y += noteH + S(12);
    }
    for (size_t i = 0; i < fields.size(); ++i) {
        auto& f = fields[i];
        HWND lb = Mk(h, L"STATIC", f.label.c_str(), SS_LEFT | SS_ENDELLIPSIS, 3000 + (int)i);
        SendMessageW(lb, WM_SETFONT, (WPARAM)FormLabelFont(), TRUE);
        Place(lb, pad, y, cw, lblH);
        st.labels.push_back(lb);
        y += lblH + S(2);
        HWND c = nullptr;
        if (f.kind == 0 || f.kind == 4) c = Mk(h, L"EDIT", f.value.c_str(), ES_AUTOHSCROLL | WS_TABSTOP | (f.readonly ? ES_READONLY : 0) | (f.kind == 4 ? ES_PASSWORD : 0), 3100 + (int)i, WS_EX_CLIENTEDGE);
        else if (f.kind == 1) c = Mk(h, L"EDIT", f.value.c_str(), ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP | ES_WANTRETURN, 3100 + (int)i, WS_EX_CLIENTEDGE);
        else {
            c = Mk(h, L"COMBOBOX", L"", (f.kind == 2 ? CBS_DROPDOWNLIST : CBS_DROPDOWN) | WS_VSCROLL | WS_TABSTOP, 3100 + (int)i);
            for (auto& o : f.options) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)TrW(o).c_str());
            if (f.kind == 2) {
                int idx = -1;
                for (size_t k = 0; k < f.options.size(); ++k) if (f.options[k] == f.value) { idx = (int)k; break; }
                SendMessageW(c, CB_SETCURSEL, idx >= 0 ? idx : 0, 0);
            } else SetWindowTextW(c, f.value.c_str());
        }
        SendMessageW(c, WM_SETFONT, (WPARAM)(f.emphasis ? FormMainFont() : FormFieldFont()), TRUE);
        bool pick = f.pickMenu && f.kind == 0;
        bool browse = pick || (f.browseFile && (f.kind == 0 || f.kind == 3));
        int bw = S(130), fw = browse ? cw - bw - S(8) : cw;
        Place(c, pad, y, fw, (f.kind == 2 || f.kind == 3) ? S(320) : (f.kind == 1 ? S(110) : ctlH));
        if (pick) SetPropW(c, kOldProcProp, (HANDLE)SetWindowLongPtrW(c, GWLP_WNDPROC, (LONG_PTR)PickEditProc));
        if (browse) {
            HWND b = MkBtn(h, pick ? L"Выбрать…" : L"Обзор…", 3200 + (int)i, Tone::Teal);
            Place(b, pad + cw - bw, y - S(1), bw, ctlH + S(2));
        }
        st.ctl.push_back(c);
        y += (f.kind == 1 ? S(110) : ctlH) + gap;
    }
    std::wstring okText = style.okText.empty() ? std::wstring(L"OK") : style.okText;
    HWND ok = MkBtn(h, okText.c_str(), IDOK, Tone::Green);
    HWND cn = MkBtn(h, L"Отмена", IDCANCEL, Tone::Gray);
    int okW = S(300), cnW = S(140);
    Place(ok, cw + pad - okW - S(10) - cnW, y + S(6), okW, btnH);
    Place(cn, cw + pad - cnW, y + S(6), cnW, btnH);
    EnableWindow(owner, FALSE);
    ShowWindow(h, SW_SHOW);
    if (!st.ctl.empty()) SetFocus(st.ctl[0]);
    MSG msg;
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F1) { ShowHelp(HelpTopicForWindow(owner)); continue; }
        if (EnterClicksButton(msg)) continue;   // Enter на «Отмена» — это отмена, а не OK
        if (!IsDialogMessageW(h, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if (!st.done) PostQuitMessage(0);
    EnableWindow(owner, TRUE);
    DestroyWindow(h);
    if (owner) SetForegroundWindow(owner);
    return st.ok;
}

bool FormDialog(HWND owner, const std::wstring& title, std::vector<FormField>& fields, const FormStyle& style) {
    if (style.big) return FormDialogBig(owner, title, fields, style);
    RegisterOnce(L"WRForm", FormProc);
    int w = S(620), y = S(10), pad = S(12);
    int total = S(10);
    for (auto& f : fields) total += S(20) + (f.kind == 1 ? S(110) : S(28)) + S(8);
    total += S(56);
    RECT orc{0, 0, 800, 600};
    if (owner) GetWindowRect(owner, &orc);
    int x0 = orc.left + ((orc.right - orc.left) - w) / 2, y0 = orc.top + ((orc.bottom - orc.top) - total) / 2;
    HWND h = CreateWindowExW(WS_EX_DLGMODALFRAME, L"WRForm", title.c_str(), WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, x0, y0, w, total + S(30), owner, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    FormState st;
    st.f = &fields;
    SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)&st);
    RECT cr;
    GetClientRect(h, &cr);
    int cw = cr.right - 2 * pad;
    for (size_t i = 0; i < fields.size(); ++i) {
        auto& f = fields[i];
        HWND lb = Mk(h, L"STATIC", f.label.c_str(), SS_LEFT, 3000 + (int)i);
        Place(lb, pad, y, cw, S(18));
        y += S(20);
        HWND c = nullptr;
        if (f.kind == 0 || f.kind == 4) c = Mk(h, L"EDIT", f.value.c_str(), ES_AUTOHSCROLL | WS_TABSTOP | (f.readonly ? ES_READONLY : 0) | (f.kind == 4 ? ES_PASSWORD : 0), 3100 + (int)i, WS_EX_CLIENTEDGE);
        else if (f.kind == 1) c = Mk(h, L"EDIT", f.value.c_str(), ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP | ES_WANTRETURN, 3100 + (int)i, WS_EX_CLIENTEDGE);
        else {
            c = Mk(h, L"COMBOBOX", L"", (f.kind == 2 ? CBS_DROPDOWNLIST : CBS_DROPDOWN) | WS_VSCROLL | WS_TABSTOP, 3100 + (int)i);
            for (auto& o : f.options) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)TrW(o).c_str());
            if (f.kind == 2) {
                int idx = -1;
                for (size_t k = 0; k < f.options.size(); ++k) if (f.options[k] == f.value) { idx = (int)k; break; }
                SendMessageW(c, CB_SETCURSEL, idx >= 0 ? idx : 0, 0);
            } else SetWindowTextW(c, f.value.c_str());
        }
        int hh = f.kind == 1 ? S(110) : S(24);
        bool pick = f.pickMenu && f.kind == 0;
        bool browse = pick || (f.browseFile && (f.kind == 0 || f.kind == 3));
        int fw = browse ? cw - S(108) : cw;
        Place(c, pad, y, fw, (f.kind == 2 || f.kind == 3) ? S(240) : hh);
        if (pick) SetPropW(c, kOldProcProp, (HANDLE)SetWindowLongPtrW(c, GWLP_WNDPROC, (LONG_PTR)PickEditProc));
        if (browse) {
            HWND b = Mk(h, L"BUTTON", TrW(pick ? L"Выбрать…" : L"Обзор…").c_str(), BS_PUSHBUTTON | WS_TABSTOP, 3200 + (int)i);
            Place(b, pad + cw - S(102), y - S(1), S(102), S(26));
        }
        st.ctl.push_back(c);
        y += (f.kind == 1 ? S(110) : S(28)) + S(8);
    }
    HWND ok = Mk(h, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK);
    HWND cn = Mk(h, L"BUTTON", L"Отмена", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL);
    Place(ok, cw + pad - S(190), y + S(4), S(90), S(28));
    Place(cn, cw + pad - S(92), y + S(4), S(90), S(28));
    EnableWindow(owner, FALSE);
    ShowWindow(h, SW_SHOW);
    if (!st.ctl.empty()) SetFocus(st.ctl[0]);
    MSG msg;
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F1) { ShowHelp(HelpTopicForWindow(owner)); continue; }
        if (EnterClicksButton(msg)) continue;   // Enter на «Отмена» — это отмена, а не OK
        if (!IsDialogMessageW(h, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if (!st.done) PostQuitMessage(0);
    EnableWindow(owner, TRUE);
    DestroyWindow(h);
    if (owner) SetForegroundWindow(owner);
    return st.ok;
}

std::vector<Target> FillTargetCombo(HWND combo, bool offlineOnly) {
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    std::vector<Target> all = UiTargets(), out;
    for (auto& t : all) if (!offlineOnly || !t.online) out.push_back(t);
    for (auto& t : out) SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)W(t.label).c_str());
    // preselect the system chosen in the main window (otherwise the first one)
    size_t pick = 0;
    Target cur = UiCurrentTarget();
    if (cur.valid)
        for (size_t i = 0; i < out.size(); ++i)
            if (out[i].online == cur.online && toLowerUtf8(out[i].winDir) == toLowerUtf8(cur.winDir)) { pick = i; break; }
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)pick, 0);
    return out;
}

// The main window may have re-scanned the disks since this tool window was opened: refill the list, keep the user's choice.
bool RefreshTargetCombo(HWND combo, std::vector<Target>& list, bool offlineOnly) {
    size_t n = 0;
    for (auto& t : UiTargets()) if (!offlineOnly || !t.online) ++n;
    if (n == list.size()) return false;
    int sel = (int)SendMessageW(combo, CB_GETCURSEL, 0, 0);
    std::string keep = (sel >= 0 && sel < (int)list.size()) ? list[(size_t)sel].winDir : "";
    list = FillTargetCombo(combo, offlineOnly);
    for (size_t i = 0; i < list.size(); ++i)
        if (!keep.empty() && list[i].winDir == keep) { SendMessageW(combo, CB_SETCURSEL, (WPARAM)i, 0); break; }
    return true;
}

// ---------- Управление с клавиатуры (WinRE/WinPE без мыши и тачпада) ----------
namespace {
bool ClassIs(HWND h, const wchar_t* cls) {
    wchar_t c[64] = {0};
    return h && GetClassNameW(h, c, 64) && !_wcsicmp(c, cls);
}
// Показать рамку фокуса: Windows прячет её, пока окно не узнает, что работают с клавиатуры.
void ShowFocusCues(HWND root) { SendMessageW(root, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0); }
// Наш инструмент: класс окна «WR…», кроме модальных окон со своим циклом сообщений.
bool IsToolWindow(HWND root) {
    if (!root || root == g_ui.main) return false;
    wchar_t c[64] = {0};
    if (!GetClassNameW(root, c, 64) || c[0] != L'W' || c[1] != L'R') return false;
    return wcscmp(c, L"WRForm") != 0 && wcscmp(c, L"WRWinPeBuild") != 0;
}
// Элемент окна верхнего уровня, внутри которого стоит фокус (поле внутри комбо — сам комбо).
HWND TopControl(HWND root, HWND f) {
    while (f && GetParent(f) && GetParent(f) != root) f = GetParent(f);
    return f;
}
}  // namespace

// Сосед по стрелке: ближайшая видимая доступная кнопка в направлении vk (вверх/вниз/влево/вправо).
// accept — какие кнопки годятся (nullptr — любые, кроме рамок групп). Сначала — в том же ряду/столбце.
namespace {
struct NeighborSearch { HWND root, from; UINT vk; bool (*accept)(HWND); RECT fr; HWND best; long long score; };
BOOL CALLBACK NeighborProc(HWND h, LPARAM lp) {
    auto& c = *(NeighborSearch*)lp;
    if (h == c.from || !IsWindowVisible(h) || !IsWindowEnabled(h) || !ClassIs(h, L"Button")) return TRUE;
    LONG st = GetWindowLongW(h, GWL_STYLE);
    if ((st & BS_TYPEMASK) == BS_GROUPBOX || !(st & WS_TABSTOP)) return TRUE;
    if (c.accept && !c.accept(h)) return TRUE;
    if (GetAncestor(h, GA_ROOT) != c.root) return TRUE;
    RECT r;
    GetWindowRect(h, &r);
    long cx = (c.fr.left + c.fr.right) / 2, cy = (c.fr.top + c.fr.bottom) / 2;
    long px = (r.left + r.right) / 2, py = (r.top + r.bottom) / 2;
    long prim = 0, gap = 0;
    bool horiz = c.vk == VK_LEFT || c.vk == VK_RIGHT;
    if (c.vk == VK_RIGHT) prim = px - cx;
    else if (c.vk == VK_LEFT) prim = cx - px;
    else if (c.vk == VK_DOWN) prim = py - cy;
    else prim = cy - py;
    if (prim <= 4) return TRUE;   // не в ту сторону
    if (horiz) gap = r.bottom < c.fr.top ? c.fr.top - r.bottom : r.top > c.fr.bottom ? r.top - c.fr.bottom : 0;
    else gap = r.right < c.fr.left ? c.fr.left - r.right : r.left > c.fr.right ? r.left - c.fr.right : 0;
    long long score = (long long)prim + 6LL * gap + (gap ? 100000LL : 0);   // свой ряд/столбец — всегда раньше
    if (!c.best || score < c.score) { c.best = h; c.score = score; }
    return TRUE;
}
}  // namespace

HWND ArrowNeighbor(HWND root, HWND from, UINT vk, bool (*accept)(HWND)) {
    NeighborSearch c{root, from, vk, accept, {}, nullptr, 0};
    GetWindowRect(from, &c.fr);
    EnumChildWindows(root, NeighborProc, (LPARAM)&c);
    return c.best;
}

void FocusWithCues(HWND h) {
    if (!h) return;
    SetFocus(h);
    ShowFocusCues(GetAncestor(h, GA_ROOT));
}

bool EnterClicksButton(const MSG& msg) {
    if (msg.message != WM_KEYDOWN || msg.wParam != VK_RETURN) return false;
    if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0) return false;
    HWND f = GetFocus();
    if (!f || f != msg.hwnd || !ClassIs(f, L"Button")) return false;
    LONG st = GetWindowLongW(f, GWL_STYLE) & BS_TYPEMASK;
    if (st != BS_OWNERDRAW && st != BS_PUSHBUTTON && st != BS_DEFPUSHBUTTON) return false;
    if (IsWindowEnabled(f)) SendMessageW(f, BM_CLICK, 0, 0);
    return true;
}

bool ToolWindowKeys(MSG& msg) {
    if (msg.message != WM_KEYDOWN) return false;
    if (GetKeyState(VK_MENU) < 0) return false;
    HWND root = GetAncestor(msg.hwnd, GA_ROOT);
    if (!IsToolWindow(root)) return false;
    HWND f = GetFocus();
    if (!f || (f != root && !IsChild(root, f))) return false;
    WPARAM k = msg.wParam;
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;

    if (f == root) {   // окно только что открыто, фокуса нет ни на одном элементе — ставим на первый
        if (k == VK_ESCAPE) { PostMessageW(root, WM_CLOSE, 0, 0); return true; }
        if (k != VK_TAB && k != VK_RETURN && k != VK_SPACE && k != VK_UP && k != VK_DOWN) return false;
        HWND first = GetNextDlgTabItem(root, nullptr, FALSE);
        if (first) { SetFocus(first); ShowFocusCues(root); }
        return true;
    }
    HWND ctl = TopControl(root, f);
    if (f != ctl && (ClassIs(ctl, WC_LISTVIEWW) || ClassIs(ctl, WC_TREEVIEWW))) return false;   // переименование в списке

    if (k == VK_TAB && !ctrl) {
        UINT code = (UINT)SendMessageW(f, WM_GETDLGCODE, k, (LPARAM)&msg);
        if (code & DLGC_WANTTAB) return false;
        HWND nx = GetNextDlgTabItem(root, ctl, shift ? TRUE : FALSE);
        if (nx && nx != ctl) {
            SetFocus(nx);
            if (ClassIs(nx, L"Edit") && !(GetWindowLongW(nx, GWL_STYLE) & ES_MULTILINE)) SendMessageW(nx, EM_SETSEL, 0, -1);
        }
        ShowFocusCues(root);
        return true;
    }
    if (k == VK_RETURN) return EnterClicksButton(msg);   // в полях и списках Enter остаётся у них (поиск, открыть файл)
    if ((k == VK_LEFT || k == VK_RIGHT || k == VK_UP || k == VK_DOWN) && !ctrl && ClassIs(f, L"Button")) {
        // стрелки на кнопке — к соседней кнопке по экрану (в списках, полях и деревьях стрелки работают как обычно)
        LONG st = GetWindowLongW(f, GWL_STYLE) & BS_TYPEMASK;
        if (st == BS_AUTORADIOBUTTON || st == BS_RADIOBUTTON) return false;   // переключатели — своя группа
        FocusWithCues(ArrowNeighbor(root, f, (UINT)k, nullptr));
        return true;
    }
    if (k == VK_ESCAPE && !ctrl) {
        if (ClassIs(ctl, L"ComboBox") && SendMessageW(ctl, CB_GETDROPPEDSTATE, 0, 0)) return false;   // сначала закрыть список
        PostMessageW(root, WM_CLOSE, 0, 0);
        return true;
    }
    return false;
}

}  // namespace ui

void OpenRegistryEditor() { ui::OpenRegistryEditorImpl(); }
void OpenBcdManager() { ui::OpenBcdManagerImpl(); }
void OpenAutoruns() { ui::OpenAutorunsImpl(); }
void OpenInstalledApps() { ui::OpenAppsImpl(); }
void OpenOfflineExplorer() { ui::OpenOfflineExplorerImpl(); }
void OpenFixWizard() { ui::OpenFixWizardImpl(); }
void OpenFixWizardWith(const std::vector<int>& ids) { ui::OpenFixWizardImpl(); ui::FixWizardCheck(ids); }
void OpenWinReManager() { ui::OpenWinReImpl(); }
void OpenWinPeBuilder() { ui::OpenWinPeBuilderImpl(); }
void OpenTriage() { ui::OpenTriageImpl(); }
void OpenTriageWith(int symptom) { ui::OpenTriageWithImpl(symptom); }
void OpenPlaybooks() { ui::OpenPlaybooksImpl(); }
void OpenStorageAccess() { ui::OpenStorageAccessImpl(); }
void OpenSaveData() { ui::OpenSaveDataImpl(); }
void UiJobDone() { ui::BcdJobDone(); ui::AutorunsJobDone(); ui::WinReJobDone(); ui::StorageJobDone(); ui::TriageJobDone(); ui::PlaybooksJobDone(); ui::AppsJobDone(); ui::PasswordJobDone(); ui::PartitionJobDone(); ui::UndeleteJobDone(); ui::ProfilesJobDone(); ui::UpdatesJobDone(); ui::AccountsJobDone(); ui::ServicesJobDone(); ui::SysRepairJobDone(); ui::ChangedJobDone(); }
void UiShutdown() {
    ImageDetachAll(nullptr);   // образы, подключённые как диски: отключить и вернуть файлы в исходный вид
    ShadowUnlinkAll();         // папки-ссылки на теневые копии (для проводника)
    Hives().unloadAll();
    UnmountTempBcdVolumes();
}

}  // namespace wr
