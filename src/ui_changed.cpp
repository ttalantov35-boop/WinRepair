// «Изменено WinRepair» (вкладка «6 Доступ и откат»): всё, что программа поменяла в выбранной Windows и что можно вернуть,
// в одном списке — типы запуска служб и драйверов, фильтры классов устройств, удалённые пакеты драйверов, файлы раздела EFI,
// EspPaddingPercent, отключённые модули печати, карантин WinRepair_Removed и журнал текущего сеанса.
// Возврат выполняют те же функции, что и в окнах «Службы и драйверы», «Раздел EFI» и «Печать».
#include "ui_target.h"
#include "modules/services.h"
#include "modules/sysrepair.h"
#include "win/backups.h"

#include <shellapi.h>

#include <algorithm>

namespace wr {
void OpenServicesTool();   // ui_services.cpp

namespace ui {

namespace {

enum { ID_TARGET = 7901, ID_TLABEL, ID_CHIP, ID_CAVEAT, ID_LIST, ID_LEGEND, ID_INFO, ID_DESC, ID_BACK, ID_BALL, ID_BOPEN, ID_REFRESH, ID_CLOSE };

enum Kind { kSvc, kFilter, kPkg, kEsp, kPad, kPrint, kQuar, kSession };

struct Row {
    Kind kind;
    int idx = -1;        // индекс в своём списке (службы, фильтры, пакеты, файлы EFI, модули печати)
    int vol = -1;        // раздел EFI для kEsp
    std::string where, what, state, how;
    std::string path;    // карантин: папка
};

struct EspMoved { EspVolume v; EspItem it; };

struct State {
    HWND wnd = nullptr, combo = nullptr, list = nullptr, legend = nullptr, info = nullptr, desc = nullptr, caveat = nullptr;
    HWND bBack = nullptr, bAll = nullptr, bOpen = nullptr, bRefresh = nullptr, bClose = nullptr;
    std::vector<Target> targets;
    TargetBar tb;
    bool pinned = false, job = false;
    SvcScanResult svc;
    std::vector<EspMoved> esp;
    PrintInfo print;
    long pad = -1;
    bool padOurs = false;
    size_t session = 0;
    std::vector<Row> rows;
    std::string err;
};
State C;

bool EN() { return CurrentLang() == Lang::EN; }
Target* CurTarget() {
    int t = (int)SendMessageW(C.combo, CB_GETCURSEL, 0, 0);
    return t >= 0 && t < (int)C.targets.size() ? &C.targets[(size_t)t] : nullptr;
}
int Sel() { return ListView_GetNextItem(C.list, -1, LVNI_SELECTED); }
const Row* CurRow() { int s = Sel(); return s >= 0 && s < (int)C.rows.size() ? &C.rows[(size_t)s] : nullptr; }
std::string Sz(unsigned long long b) { return fmtBytes(b, EN()); }

void SetCell(HWND l, int row, int col, const std::string& s) {
    std::wstring w = WRaw(s);
    if (col == 0) {
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = row; li.pszText = (LPWSTR)w.c_str();
        ListView_InsertItem(l, &li);
    } else ListView_SetItemText(l, row, col, (LPWSTR)w.c_str());
}

bool Restorable(Kind k) { return k != kQuar && k != kSession; }

Tone ToneOf(const Row& r) {
    switch (r.kind) {
        case kQuar: return Tone::Gray;
        case kSession: return Tone::Blue;
        case kPkg: return Tone::Orange;
        default: return Tone::Teal;
    }
}

std::vector<std::string> QuarantineDirs(const Target& t) {
    std::vector<std::string> out;
    std::string base = t.root + "WinRepair_Removed\\";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(WRaw(base + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::string n = U(fd.cFileName);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n != "." && n != "..") out.push_back(base + n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.rbegin(), out.rend());
    return out;
}

void Fill();

void Scan() {
    C.err.clear();
    C.svc = SvcScanResult();
    C.esp.clear();
    C.print = PrintInfo();
    C.pad = -1;
    C.padOurs = false;
    C.rows.clear();
    Target* t = CurTarget();
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    if (t) {
        std::string e;
        CrashStep("Изменено WinRepair: службы и драйверы");
        if (!SvcScan(*t, C.svc, e)) C.err = e;
        for (size_t i = 0; i < C.svc.items.size(); ++i) {
            const SvcItem& s = C.svc.items[i];
            if (!s.hasBackup) continue;
            Row r{kSvc, (int)i};
            r.where = Tr(s.driver() ? "Драйвер" : "Служба");
            r.what = s.name + (s.display.empty() || s.display == s.name ? "" : " — " + s.display);
            r.state = Tr("тип запуска: ") + Tr(svc::StartText(s.start, s.delayed, s.trigger)) + Tr(", было: ") + Tr(svc::StartText(s.backupStart, false, false));
            r.how = Tr("вернуть тип запуска");
            C.rows.push_back(r);
        }
        for (size_t i = 0; i < C.svc.filters.size(); ++i) {
            const SvcFilter& f = C.svc.filters[i];
            if (!f.removed) continue;
            Row r{kFilter, (int)i};
            r.where = Tr("Фильтр устройств");
            r.what = f.driver + " → " + Tr(f.className) + " (" + f.which + ")";
            r.state = Tr("убран из класса, есть копия списка");
            r.how = Tr("вернуть фильтр");
            C.rows.push_back(r);
        }
        for (size_t i = 0; i < C.svc.packages.size(); ++i) {
            const SvcPackage& p = C.svc.packages[i];
            if (!p.removed) continue;
            Row r{kPkg, (int)i};
            r.where = Tr("Пакет драйвера");
            r.what = p.origInf + " (" + p.oem + ", " + p.provider + ")";
            r.state = Tr("удалён ") + (p.removedAt ? FileTimeStr(p.removedAt) : std::string()) + Tr(", копия: ") + p.backupDir;
            r.how = Tr("вернуть из копии (DISM / pnputil)");
            C.rows.push_back(r);
        }
        CrashStep("Изменено WinRepair: раздел EFI");
        for (const auto& v : EspFind(*t)) {
            std::vector<EspItem> items;
            EspScan(*t, v, items);
            for (const auto& it : items) {
                if (!it.moved) continue;
                Row r{kEsp, (int)C.esp.size()};
                C.esp.push_back({v, it});
                r.where = Tr("Раздел EFI");
                r.what = v.root + it.rel + " (" + Sz(it.size) + ")";
                r.state = Tr("перенесено в копию ") + (it.movedAt ? FileTimeStr(it.movedAt) : std::string()) + ": " + it.backupDir;
                r.how = Tr("вернуть на раздел EFI");
                C.rows.push_back(r);
            }
        }
        std::string pe;
        if (EspPaddingRead(*t, C.pad, C.padOurs, pe) && C.padOurs) {
            Row r{kPad};
            r.where = Tr("Раздел EFI");
            r.what = "EspPaddingPercent = " + std::to_string(C.pad);
            r.state = Tr("задан WinRepair (обход ошибки 0x800f0922)");
            r.how = Tr("вернуть прежнее значение");
            C.rows.push_back(r);
        }
        CrashStep("Изменено WinRepair: печать");
        if (PrintScan(*t, C.print, pe))
            for (size_t i = 0; i < C.print.mods.size(); ++i) {
                const PrintMod& m = C.print.mods[i];
                if (!m.disabled) continue;
                Row r{kPrint, (int)i};
                r.where = Tr("Печать");
                r.what = Tr(m.kind == "monitor" ? "Монитор порта " : "Обработчик печати ") + m.name + (m.dll.empty() ? "" : " (" + m.dll + ")");
                r.state = Tr("отключён WinRepair");
                r.how = Tr("включить обратно");
                C.rows.push_back(r);
            }
        for (const auto& d : QuarantineDirs(*t)) {
            Row r{kQuar};
            r.where = Tr("Карантин");
            r.what = d;
            r.path = d;
            r.state = fmt(Tr("удалённые файлы и папки программ, %s").c_str(), Sz(FsTreeSize(d)).c_str());
            r.how = Tr("открыть папку и вернуть нужное вручную");
            C.rows.push_back(r);
        }
        CrashStep(nullptr);
    }
    C.session = 0;
    for (const auto& s : SessionChanges()) if (s.kind != "hive") ++C.session;
    if (C.session) {
        Row r{kSession};
        r.where = Tr("Текущий сеанс");
        r.what = fmt(Tr("изменений в журнале сеанса: %zu").c_str(), C.session);
        r.state = Tr("кусты реестра, файлы, BCD, карантин — с копиями");
        r.how = Tr("«Отменить изменения сеанса…»");
        C.rows.push_back(r);
    }
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
    Fill();
}

void ShowDesc() {
    const Row* r = CurRow();
    std::string t;
    if (!r) t = C.rows.empty() ? Tr("Для выбранной Windows WinRepair ничего не менял (или копии уже возвращены).") : "";
    else {
        t = r->where + ": " + r->what + "\r\n" + r->state + "\r\n\r\n" + Tr("Как вернуть: ") + r->how + ".";
        switch (r->kind) {
            case kSvc: case kFilter: t += "\r\n" + Tr("Подействует после перезагрузки этой Windows."); break;
            case kPkg: t += "\r\n" + Tr("Драйверы, которые WinRepair отключил при удалении пакета, тоже есть в этом списке — верните и их."); break;
            case kQuar: t += "\r\n" + Tr("В папке сохранена исходная структура путей: верните нужное на прежнее место в офлайн-проводнике или в Проводнике Windows."); break;
            case kSession: t += "\r\n" + Tr("Откат сеанса возвращает всё, что записано в журнал с начала этого запуска программы, в безопасном порядке."); break;
            default: break;
        }
    }
    SetWindowTextW(C.desc, WRaw(t).c_str());
    InvalidateRect(C.desc, nullptr, TRUE);
    const Row* cr = CurRow();
    EnableWindow(C.bBack, cr != nullptr);
    SetWindowTextW(C.bBack, TrW(cr && cr->kind == kQuar ? L"Открыть папку карантина" : cr && cr->kind == kSession ? L"Отменить изменения сеанса…" : L"Вернуть выбранное…").c_str());
    bool any = false;
    for (const auto& x : C.rows) if (Restorable(x.kind)) any = true;
    EnableWindow(C.bAll, any && !UiRunning());
    EnableWindow(C.bOpen, cr && cr->kind != kSession);
}

void Fill() {
    int keep = std::max(0, Sel());
    SendMessageW(C.list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(C.list);
    for (size_t i = 0; i < C.rows.size(); ++i) {
        const Row& r = C.rows[i];
        int n = (int)i;
        SetCell(C.list, n, 0, r.where);
        SetCell(C.list, n, 1, r.what);
        SetCell(C.list, n, 2, r.state);
        SetCell(C.list, n, 3, r.how);
    }
    SendMessageW(C.list, WM_SETREDRAW, TRUE, 0);
    int n = ListView_GetItemCount(C.list);
    if (n > 0) { int s = std::min(keep, n - 1); ListView_SetItemState(C.list, s, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); }
    InvalidateRect(C.list, nullptr, TRUE);
    size_t back = 0, quar = 0;
    for (const auto& r : C.rows) { if (Restorable(r.kind)) ++back; else if (r.kind == kQuar) ++quar; }
    std::string s = !C.err.empty() ? Tr("Не всё прочитано: ") + C.err
                    : C.rows.empty() ? Tr("Изменений WinRepair не найдено")
                                     : fmt(Tr("Можно вернуть: %zu · папок карантина: %zu · изменений в журнале сеанса: %zu").c_str(), back, quar, C.session);
    SetWindowTextW(C.info, WRaw(s).c_str());
    InvalidateRect(C.info, nullptr, TRUE);
    ShowDesc();
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(C.wnd, TrW(L"Дождитесь завершения текущей операции.").c_str(), TrW(L"Занято").c_str(), MB_OK | MB_ICONINFORMATION);
    return true;
}
bool Ask(const std::string& m) { return MessageBoxW(C.wnd, WRaw(m).c_str(), WRaw(Tr("Изменено WinRepair")).c_str(), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES; }

// Возврат одной записи (в фоновой задаче). Записи копируются: окно может перечитаться, пока задача идёт.
struct Undo {
    Kind kind;
    SvcItem svc;
    SvcFilter filter;
    SvcPackage pkg;
    EspMoved esp;
    PrintMod mod;
    std::string label;
};

Undo Make(const Row& r) {
    Undo u;
    u.kind = r.kind;
    u.label = r.where + ": " + r.what;
    switch (r.kind) {
        case kSvc: u.svc = C.svc.items[(size_t)r.idx]; break;
        case kFilter: u.filter = C.svc.filters[(size_t)r.idx]; break;
        case kPkg: u.pkg = C.svc.packages[(size_t)r.idx]; break;
        case kEsp: u.esp = C.esp[(size_t)r.idx]; break;
        case kPrint: u.mod = C.print.mods[(size_t)r.idx]; break;
        default: break;
    }
    return u;
}

bool RunUndo(Ctx& c, const Target& t, const Undo& u) {
    std::string e;
    bool ok = true;
    switch (u.kind) {
        case kSvc: ok = SvcRestore(t, u.svc, e); break;
        case kFilter: ok = SvcFilterRestore(t, u.filter.classGuid, u.filter.which, u.filter.driver, e); break;
        case kPkg: ok = SvcPkgRestore(c, u.pkg, e); break;
        case kEsp: ok = EspRestore(u.esp.v, u.esp.it, e); break;
        case kPad: ok = EspPaddingSet(t, false, e); break;
        case kPrint: ok = PrintModToggle(c, u.mod, false, e); break;
        default: return true;
    }
    if (ok) c.ok(Tr("Возвращено: ") + u.label);
    else c.error(u.label + ": " + e);
    return ok;
}

void StartUndo(std::vector<Undo> list, const std::string& title) {
    Target* t = CurTarget();
    if (!t) return;
    Target tg = *t;
    C.job = true;
    UiStartJob("changed-undo", title, [list, tg](Ctx& c) {
        int ok = 0, bad = 0;
        // пакеты драйверов — раньше типов запуска: возврат пакета ставит драйвер, затем включается его тип запуска
        for (int pass = 0; pass < 2; ++pass)
            for (const auto& u : list) {
                if ((pass == 0) != (u.kind == kPkg)) continue;
                if (c.cancelled()) return;
                if (RunUndo(c, tg, u)) ++ok; else ++bad;
            }
        c.info(fmt(Tr("Изменено WinRepair: возвращено %d, ошибок %d. Изменения служб, драйверов и фильтров подействуют после перезагрузки.").c_str(), ok, bad));
    }, &tg);
}

void OpenQuarantine(const std::string& dir) {
    if ((INT_PTR)ShellExecuteW(C.wnd, L"open", WRaw(dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL) <= 32) OpenOfflineExplorerAt(dir);
}

void BackOne() {
    const Row* r = CurRow();
    if (!r || Busy()) return;
    if (r->kind == kQuar) { OpenQuarantine(r->path); return; }
    if (r->kind == kSession) { UiOpenUndoSession(); return; }
    Target* t = CurTarget();
    if (!t || !Ask(Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + Tr("Вернуть как было до WinRepair?") + "\r\n  • " + r->where + ": " + r->what + "\r\n  " + r->state)) return;
    StartUndo({Make(*r)}, "Изменено WinRepair: возврат");
}

void BackAll() {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::vector<Undo> list;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + Tr("Вернуть всё как было до WinRepair:") + "\r\n";
    size_t shown = 0;
    for (const auto& r : C.rows) {
        if (!Restorable(r.kind)) continue;
        list.push_back(Make(r));
        if (shown++ < 25) m += "  • " + r.where + ": " + r.what + "\r\n";
    }
    if (list.empty()) return;
    if (shown > 25) m += fmt(Tr("  … и ещё %zu").c_str(), shown - 25) + "\r\n";
    m += "\r\n" + Tr("Карантин и журнал сеанса не затрагиваются. Изменения служб, драйверов и фильтров подействуют после перезагрузки.");
    if (!Ask(m)) return;
    StartUndo(list, "Изменено WinRepair: вернуть всё");
}

void OpenSource() {
    const Row* r = CurRow();
    if (!r) return;
    switch (r->kind) {
        case kSvc: case kFilter: case kPkg: OpenServicesTool(); break;
        case kEsp: case kPad: OpenSysRepairTool(0); break;
        case kPrint: OpenSysRepairTool(2); break;
        case kQuar: OpenOfflineExplorerAt(r->path); break;
        default: break;
    }
}

void Layout() {
    RECT rc;
    GetClientRect(C.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    Place(C.caveat, m, y, W_ - 2 * m, S(40));
    y += S(46);
    y = PlaceTargetBar(C.tb, m, y, W_ - 2 * m) + S(8);
    int descH = S(110), infoH = S(22), legH = S(18);
    int listH = std::max(S(140), H - m - bh - S(8) - y - legH - S(4) - infoH - S(6) - descH - S(6));
    Place(C.list, m, y, W_ - 2 * m, listH);
    y += listH + S(4);
    Place(C.legend, m, y, W_ - 2 * m, legH);
    y += legH + S(4);
    Place(C.info, m, y, W_ - 2 * m, infoH);
    y += infoH + S(6);
    Place(C.desc, m, y, W_ - 2 * m, descH);
    y = H - m - bh;
    int bw = S(230);
    Place(C.bBack, m, y, bw, bh);
    Place(C.bAll, m + bw + S(6), y, bw, bh);
    Place(C.bOpen, m + 2 * (bw + S(6)), y, bw, bh);
    Place(C.bRefresh, W_ - m - 2 * S(120) - S(6), y, S(120), bh);
    Place(C.bClose, W_ - m - S(120), y, S(120), bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (C.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(940); mm->ptMinTrackSize.y = S(600); return 0; }
        case WM_PAINT: PaintTargetBar(h, C.tb); return 0;
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(C.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            if ((HWND)wp == C.list) return ListContextMenu(h, C.list, lp, {ID_BACK, ID_BALL, ID_BOPEN, 0, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(C.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            if ((HWND)lp == C.desc) { const Row* r = CurRow(); return (LRESULT)DescColor((HDC)wp, r ? ToneOf(*r) : Tone::None); }
            if ((HWND)lp == C.info) {
                Tone t = !C.err.empty() ? Tone::Orange : C.rows.empty() ? Tone::Green : Tone::Teal;
                SetBkColor((HDC)wp, ToneFill(t, 18));
                SetTextColor((HDC)wp, theme::Mix(ToneColor(t), RGB(0, 0, 0), 35));
                return (LRESULT)ToneBrush(t, 18);
            }
            if ((HWND)lp == C.caveat) {
                static HBRUSH yb = CreateSolidBrush(RGB(255, 247, 214));
                SetBkColor((HDC)wp, RGB(255, 247, 214));
                SetTextColor((HDC)wp, RGB(110, 70, 0));
                return (LRESULT)yb;
            }
            break;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_TARGET && code == CBN_SELCHANGE) { UpdateTargetChip(C.tb); Scan(); }
            else if (id == ID_BACK) BackOne();
            else if (id == ID_BALL) BackAll();
            else if (id == ID_BOPEN) OpenSource();
            else if (id == ID_REFRESH) { C.targets = FillTargetCombo(C.combo, false); UpdateTargetChip(C.tb); Scan(); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom != C.list) return 0;
            if (nh->code == LVN_ITEMCHANGED) ShowDesc();
            else if (nh->code == NM_DBLCLK) BackOne();
            else if (nh->code == LVN_KEYDOWN && ((NMLVKEYDOWN*)lp)->wVKey == VK_F5) SendMessageW(h, WM_COMMAND, ID_REFRESH, 0);
            else if (nh->code == NM_CUSTOMDRAW)
                return ListToneDraw(lp, [](int r) { return r >= 0 && r < (int)C.rows.size() ? ToneOf(C.rows[(size_t)r]) : Tone::None; }, 0, true);
            return 0;
        }
        case WM_DESTROY:
            if (C.pinned) { Hives().unpin(); C.pinned = false; }
            C.wnd = nullptr;
            return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

void ChangedJobDone() {
    if (!C.job || !C.wnd) return;
    C.job = false;
    Scan();
}

void OpenChangedImpl() {
    if (C.wnd) { ShowWindow(C.wnd, SW_RESTORE); SetForegroundWindow(C.wnd); Scan(); return; }
    RegisterOnce(L"WRChanged", Proc);
    C = State();
    Hives().pin();
    C.pinned = true;
    C.wnd = CreateWindowExW(0, L"WRChanged", L"Изменено WinRepair — что можно вернуть (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1180), S(760), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = C.wnd;
    C.caveat = Mk(h, L"STATIC", L"  Всё, что WinRepair поменял в выбранной Windows и сохранил для возврата: службы и драйверы, фильтры устройств, пакеты драйверов, раздел EFI, модули печати, карантин и журнал текущего сеанса. Каждый возврат подтверждается.",
                  SS_LEFT | SS_NOPREFIX, ID_CAVEAT);
    MkTargetBar(h, C.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    C.tb.list = &C.targets;
    C.tb.onlineChip = L"Работающая Windows";
    C.tb.offlineChip = L"Офлайн-Windows — при её следующей загрузке";
    C.combo = C.tb.combo;
    C.targets = FillTargetCombo(C.combo, false);
    UpdateTargetChip(C.tb);
    C.list = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(C.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    {
        const wchar_t* cols[] = {L"Где", L"Что", L"Состояние", L"Как вернуть"};
        int cw[] = {150, 380, 380, 230};
        for (int i = 0; i < 4; ++i) {
            std::wstring t = TrW(cols[i]);
            LVCOLUMNW lc{};
            lc.mask = LVCF_TEXT | LVCF_WIDTH;
            lc.pszText = (LPWSTR)t.c_str();
            lc.cx = S(cw[i]);
            ListView_InsertColumn(C.list, i, &lc);
        }
    }
    C.legend = MkLegend(h, ID_LEGEND, {{Tone::Teal, L"изменено WinRepair — можно вернуть"}, {Tone::Orange, L"удалённый пакет драйвера — вернуть из копии"},
                                       {Tone::Gray, L"карантин — вернуть вручную"}, {Tone::Blue, L"журнал текущего сеанса"}});
    C.info = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, ID_INFO);
    C.desc = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP, ID_DESC, WS_EX_CLIENTEDGE);
    C.bBack = MkBtn(h, L"Вернуть выбранное…", ID_BACK, Tone::Green);
    C.bAll = MkBtn(h, L"Вернуть всё…", ID_BALL, Tone::Green);
    C.bOpen = MkBtn(h, L"Открыть окно инструмента", ID_BOPEN, Tone::Teal);
    C.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    C.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    Layout();
    ShowWindow(h, SW_SHOW);
    UpdateWindow(h);
    Scan();
}

}  // namespace ui

void OpenChangedTool() { ui::OpenChangedImpl(); }

}  // namespace wr
