// Службы и драйверы (вкладка «3 Синий экран и сбои»): все службы и драйверы текущей или офлайн-Windows, производитель и дата
// установки, недавно добавленные, отключение и тип запуска с возвратом «как было», защита компонентов, без которых
// Windows не загрузится, фильтр-драйверы классов устройств (UpperFilters/LowerFilters) — частая причина 0x7B.
#include "ui_target.h"
#include "modules/services.h"
#include "core/bsod_catalog.h"

#include <algorithm>
#include <commdlg.h>

namespace wr {
namespace ui {

namespace {

enum { ID_TARGET = 7701, ID_TLABEL, ID_CHIP, ID_CAVEAT, ID_CAT, ID_KINDLBL, ID_KIND, ID_DAYSLBL, ID_DAYS, ID_QFLBL, ID_QF, ID_LIST, ID_FLIST,
       ID_LEGEND, ID_FLEGEND, ID_DLEGEND, ID_GLEGEND, ID_PLEGEND, ID_PLIST, ID_INFO, ID_DESC,
       ID_DISABLE, ID_ENABLE, ID_START, ID_RECENT, ID_REVERTALL, ID_FREMOVE, ID_FRESTORE, ID_SHOWFILE, ID_CSV, ID_REFRESH, ID_CLOSE };

constexpr int kFilterView = 6, kDumpView = 7, kDefView = 8, kPkgView = 9;
const wchar_t* kCats[] = {L"Все", L"Сторонние", L"Недавно добавленные", L"Отключённые", L"Файл не найден", L"Изменено WinRepair", L"Фильтры классов устройств",
                          L"Синие экраны и журнал загрузки", L"Не как в Windows по умолчанию", L"Пакеты драйверов"};
constexpr int kCatCount = (int)(sizeof(kCats) / sizeof(kCats[0]));
const int kDays[] = {7, 30, 90};

struct State {
    HWND wnd = nullptr, combo = nullptr, cat = nullptr, kind = nullptr, days = nullptr, qf = nullptr, list = nullptr, flist = nullptr, plist = nullptr;
    HWND legend = nullptr, flegend = nullptr, dlegend = nullptr, glegend = nullptr, plegend = nullptr, info = nullptr, desc = nullptr, caveat = nullptr;
    HWND bDisable = nullptr, bEnable = nullptr, bStart = nullptr, bRecent = nullptr, bRevertAll = nullptr, bFRemove = nullptr, bFRestore = nullptr,
         bShowFile = nullptr, bCsv = nullptr, bRefresh = nullptr, bClose = nullptr;
    std::vector<Target> targets;
    SvcScanResult res;
    std::vector<int> rows, frows, prows;   // индексы показанных строк
    std::string err;
    Tone infoTone = Tone::None;
    bool pinned = false;
    TargetBar tb;
};
State S_;

bool FilterView() { return S_.cat && TabCtrl_GetCurSel(S_.cat) == kFilterView; }
bool PkgView() { return S_.cat && TabCtrl_GetCurSel(S_.cat) == kPkgView; }
bool OtherView() { return FilterView() || PkgView(); }   // вкладки со своим списком (не службы)
bool g_svcJob = false;   // идёт фоновая задача этого окна — по её завершении список перечитывается
bool DumpView() { return S_.cat && TabCtrl_GetCurSel(S_.cat) == kDumpView; }
bool DefView() { return S_.cat && TabCtrl_GetCurSel(S_.cat) == kDefView; }
// Стандартный тип запуска Windows 10/11 для службы Microsoft (-1 — неизвестен или не служба Windows).
int DefStart(const SvcItem& it, bool* delayed = nullptr) { return it.microsoft && !it.driver() ? svc::DefaultStartOf(it.name, delayed) : -1; }
bool NotDefault(const SvcItem& it) { int d = DefStart(it); return d >= 0 && (DWORD)d != it.start; }
std::string DefText(const SvcItem& it) { bool dl = false; int d = DefStart(it, &dl); return d < 0 ? std::string() : svc::StartText((DWORD)d, dl, false); }
int Days() { int i = (int)SendMessageW(S_.days, CB_GETCURSEL, 0, 0); return kDays[i >= 0 && i < 3 ? i : 1]; }
bool Recent(const SvcItem& it) { return !it.microsoft && svc::IsRecent(it.installed, S_.res.now, Days()); }
bool FileMissing(const SvcItem& it) { return !it.fileExists && it.start < 4; }

Target* CurTarget() {
    int t = (int)SendMessageW(S_.combo, CB_GETCURSEL, 0, 0);
    return t >= 0 && t < (int)S_.targets.size() ? &S_.targets[(size_t)t] : nullptr;
}
const SvcItem* CurItem() {
    if (OtherView()) return nullptr;
    int s = ListView_GetNextItem(S_.list, -1, LVNI_SELECTED);
    return s >= 0 && s < (int)S_.rows.size() ? &S_.res.items[(size_t)S_.rows[(size_t)s]] : nullptr;
}
const SvcFilter* CurFilter() {
    if (!FilterView()) return nullptr;
    int s = ListView_GetNextItem(S_.flist, -1, LVNI_SELECTED);
    return s >= 0 && s < (int)S_.frows.size() ? &S_.res.filters[(size_t)S_.frows[(size_t)s]] : nullptr;
}
const SvcItem* ItemByName(const std::string& n) {
    for (const auto& i : S_.res.items) if (svc::Lower(i.name) == svc::Lower(n)) return &i;
    return nullptr;
}
const SvcPackage* CurPkg() {
    if (!PkgView()) return nullptr;
    int s = ListView_GetNextItem(S_.plist, -1, LVNI_SELECTED);
    return s >= 0 && s < (int)S_.prows.size() ? &S_.res.packages[(size_t)S_.prows[(size_t)s]] : nullptr;
}
bool PkgInDump(const SvcPackage& p) {
    for (const auto& sv : p.services) if (const SvcItem* it = ItemByName(sv)) if (it->dumpNamed) return true;
    return false;
}
bool PkgRecent(const SvcPackage& p) { return !p.removed && !p.microsoft && svc::IsRecent(p.added, S_.res.now, Days()); }
Tone ToneOf(const SvcPackage& p) {
    if (p.removed) return Tone::Teal;
    if (p.microsoft) return Tone::Gray;
    if (PkgInDump(p)) return Tone::Red;
    if (PkgRecent(p)) return Tone::Orange;
    return Tone::Blue;
}
std::string PkgClass(const SvcPackage& p) {
    const svc::ClassInfo* ci = svc::FindClass(p.classGuid);
    return ci ? Tr(ci->name) : p.cls;
}
std::string PkgState(const SvcPackage& p) {
    if (p.removed) return Tr("удалён WinRepair ") + (p.removedAt ? FileTimeStr(p.removedAt) : std::string()) + Tr(" — можно вернуть");
    if (p.microsoft) return Tr("пакет Microsoft — входит в Windows, не удаляется");
    std::string s;
    auto add = [&](const std::string& x) { s += (s.empty() ? "" : "; ") + x; };
    if (PkgInDump(p)) add(Tr("драйвер назван в дампе синего экрана"));
    if (PkgRecent(p)) add(Tr("добавлен недавно"));
    if (p.critical) add(Tr("диски, контроллеры или ввод — осторожно"));
    if (p.folder.empty()) add(Tr("папка в хранилище не найдена"));
    return s.empty() ? "—" : s;
}

Tone ToneOf(const SvcItem& it) {
    if (FileMissing(it)) return Tone::Red;
    if (it.hasBackup) return Tone::Teal;
    if (DefView() && NotDefault(it)) return it.start == 4 ? Tone::Orange : Tone::Blue;
    if (it.start == 4) return Tone::Gray;
    if (it.dumpNamed && !it.microsoft) return Tone::Red;    // сторонний драйвер назван в дампе синего экрана
    if (it.dumpNamed || it.bootLast) return Tone::Orange;
    if (Recent(it)) return Tone::Orange;
    if (!it.microsoft) return Tone::Blue;
    return Tone::None;
}
Tone ToneOf(const SvcFilter& f) {
    if (f.removed) return Tone::Teal;
    if (f.missing) return f.critical ? Tone::Red : Tone::Orange;
    if (!f.standard) return f.critical ? Tone::Orange : Tone::Blue;
    return Tone::None;
}
std::string FilterState(const SvcFilter& f) {
    if (f.removed) return "убран WinRepair — можно вернуть";
    if (f.missing) return f.critical ? "ДРАЙВЕРА НЕТ — Windows может не загрузиться (0x7B) или не работает ввод" : "драйвера нет — устройство этого класса не работает";
    if (!f.standard) return f.critical ? "сторонний фильтр дисков, томов или ввода — проверить" : "сторонний фильтр";
    return "стандартный фильтр Windows";
}
std::string WhichText(const std::string& w) { return w == "UpperFilters" ? "верхний" : "нижний"; }

bool Pass(const SvcItem& it, int cat) {
    int k = (int)SendMessageW(S_.kind, CB_GETCURSEL, 0, 0);
    if (k == 1 && !it.driver()) return false;
    if (k == 2 && it.driver()) return false;
    switch (cat) {
        case 1: if (it.microsoft) return false; break;
        case 2: if (!Recent(it)) return false; break;
        case 3: if (it.start != 4) return false; break;
        case 4: if (!FileMissing(it)) return false; break;
        case 5: if (!it.hasBackup) return false; break;
        case kDumpView: if (!it.dumpNamed && !it.dumpSeen && !it.bootLast) return false; break;
        case kDefView: if (!NotDefault(it)) return false; break;
    }
    std::string q = toLowerUtf8(trim(U(GetText(S_.qf))));
    if (q.empty()) return true;
    for (const std::string* s : {&it.name, &it.display, &it.company, &it.file, &it.group})
        if (toLowerUtf8(*s).find(q) != std::string::npos) return true;
    return false;
}

void SetCell(HWND l, int row, int col, const std::string& s, bool translate = false) {
    std::wstring w = translate ? W(s) : WRaw(s);
    if (col == 0) {
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = row; li.pszText = (LPWSTR)w.c_str();
        ListView_InsertItem(l, &li);
    } else ListView_SetItemText(l, row, col, (LPWSTR)w.c_str());
}

void ShowDesc();
void UpdateButtons();
void StartMenu(const SvcItem& it);

void FillInfo() {
    size_t third = 0, recent = 0, off = 0, miss = 0, mine = 0, fbad = 0, fmiss = 0;
    for (const auto& i : S_.res.items) {
        if (!i.microsoft) ++third;
        if (Recent(i)) ++recent;
        if (i.start == 4) ++off;
        if (FileMissing(i)) ++miss;
        if (i.hasBackup) ++mine;
    }
    for (const auto& f : S_.res.filters) {
        if (f.removed) continue;
        if (f.missing && f.critical) ++fmiss;
        else if (!f.standard) ++fbad;
    }
    std::string s;
    if (!S_.err.empty()) s = S_.err;
    else {
        s = fmt(Tr("Всего: %zu, показано: %zu · сторонних: %zu · добавлено за %d дн.: %zu · отключено: %zu · файл не найден: %zu · изменено WinRepair: %zu").c_str(),
                S_.res.items.size(), FilterView() ? S_.frows.size() : PkgView() ? S_.prows.size() : S_.rows.size(), third, Days(), recent, off, miss, mine);
        if (fmiss) s += fmt(Tr(" · ФИЛЬТР БЕЗ ДРАЙВЕРА в классе дисков/томов/ввода: %zu").c_str(), fmiss);
        else if (fbad) s += fmt(Tr(" · сторонних фильтров дисков/томов/ввода: %zu").c_str(), fbad);
    }
    S_.infoTone = !S_.err.empty() || fmiss || miss ? Tone::Red : (recent || fbad) ? Tone::Orange : Tone::Green;
    if (S_.err.empty() && DumpView()) {
        const auto& d = S_.res.dumps;
        bool third = false;
        for (const auto& x : d) if (!x.culprit.empty() && !x.culpritCore && !x.culpritMicrosoft) third = true;
        if (d.empty()) s = Tr("Дампов синего экрана нет (папка Minidump пуста)");
        else {
            const BsodEntry* be = bsodByCode(d[0].code);
            s = fmt(Tr("Дампов синего экрана: %zu · последний: %s, 0x%X %s → %s").c_str(), d.size(), FileTimeStr(d[0].time).c_str(), d[0].code,
                    be ? be->name : "", d[0].culprit.empty() ? "?" : d[0].culprit.c_str());
        }
        if (S_.res.bootlog.present) s += fmt(Tr(" · журнал загрузки %s: последний загружен %s").c_str(), FileTimeStr(S_.res.bootlogTime).c_str(), S_.res.bootlog.last.c_str());
        else s += Tr(" · журнала загрузки нет");
        S_.infoTone = third ? Tone::Red : !d.empty() ? Tone::Orange : Tone::Green;
    }
    if (S_.err.empty() && PkgView()) {
        size_t n = 0, rec = 0, rem = 0, dmp = 0;
        for (const auto& p : S_.res.packages) {
            if (p.removed) { ++rem; continue; }
            if (p.microsoft) continue;
            ++n;
            if (PkgRecent(p)) ++rec;
            if (PkgInDump(p)) ++dmp;
        }
        s = fmt(Tr("Пакетов сторонних драйверов: %zu · добавлено за %d дн.: %zu · с драйвером из дампа синего экрана: %zu · удалено WinRepair: %zu").c_str(), n, Days(), rec, dmp, rem);
        S_.infoTone = dmp ? Tone::Red : rec ? Tone::Orange : Tone::Green;
    }
    if (S_.err.empty() && DefView()) {
        size_t diff = 0, dis = 0, known = 0;
        for (const auto& i : S_.res.items) {
            if (DefStart(i) >= 0) ++known;
            if (!NotDefault(i)) continue;
            ++diff;
            if (i.start == 4) ++dis;
        }
        s = fmt(Tr("Служб Windows с типом запуска не как по умолчанию: %zu, из них отключено: %zu (стандарт известен для %zu служб этой Windows)").c_str(), diff, dis, known);
        S_.infoTone = dis ? Tone::Orange : diff ? Tone::Blue : Tone::Green;
    }
    SetWindowTextW(S_.info, WRaw(s).c_str());
    InvalidateRect(S_.info, nullptr, TRUE);
}

void Fill(const std::string& keep = std::string()) {
    bool fv = FilterView(), pv = PkgView();
    ShowWindow(S_.list, fv || pv ? SW_HIDE : SW_SHOW);
    ShowWindow(S_.legend, fv || pv || DumpView() || DefView() ? SW_HIDE : SW_SHOW);
    ShowWindow(S_.plist, pv ? SW_SHOW : SW_HIDE);
    ShowWindow(S_.plegend, pv ? SW_SHOW : SW_HIDE);
    {   // на вкладке «Пакеты драйверов» кнопки фильтров работают с пакетами
        SetWindowTextW(S_.bFRemove, TrW(pv ? L"Удалить пакет драйвера…" : L"Убрать фильтр из класса…").c_str());
        SetWindowTextW(S_.bFRestore, TrW(pv ? L"Вернуть пакет драйвера…" : L"Вернуть фильтр…").c_str());
        SetWindowTextW(S_.bShowFile, TrW(pv ? L"Показать папку пакета" : L"Показать файл").c_str());
    }
    ShowWindow(S_.dlegend, DumpView() ? SW_SHOW : SW_HIDE);
    ShowWindow(S_.glegend, DefView() ? SW_SHOW : SW_HIDE);
    {   // на вкладке «Не как в Windows по умолчанию» третья кнопка первого ряда — «Вернуть стандартные типы запуска…»
        bool dv = DefView();
        SetWindowTextW(S_.bRecent, TrW(dv ? L"Вернуть стандартные типы запуска…" : L"Отключить недавно добавленные…").c_str());
        SetPropW(S_.bRecent, L"WRTone", (HANDLE)(INT_PTR)((int)(dv ? Tone::Green : Tone::Red) + 1));
        InvalidateRect(S_.bRecent, nullptr, TRUE);
    }
    ShowWindow(S_.flist, fv ? SW_SHOW : SW_HIDE);
    ShowWindow(S_.flegend, fv ? SW_SHOW : SW_HIDE);
    int cat = TabCtrl_GetCurSel(S_.cat);
    SendMessageW(S_.list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(S_.list);
    S_.rows.clear();
    int keepRow = -1;
    if (!fv && !pv) {
        std::vector<size_t> order;
        for (size_t i = 0; i < S_.res.items.size(); ++i) order.push_back(i);
        if (cat == kDumpView)   // названные в дампах — первыми, затем найденные в стеке, затем последний в журнале загрузки
            std::stable_sort(order.begin(), order.end(), [](size_t a, size_t b) {
                const SvcItem &x = S_.res.items[a], &y = S_.res.items[b];
                if (x.dumpNamed != y.dumpNamed) return x.dumpNamed > y.dumpNamed;
                return x.dumpSeen > y.dumpSeen;
            });
        for (size_t i : order) {
            const SvcItem& it = S_.res.items[i];
            if (!Pass(it, cat)) continue;
            int r = (int)S_.rows.size();
            S_.rows.push_back((int)i);
            SetCell(S_.list, r, 0, it.name);
            SetCell(S_.list, r, 1, it.display);
            SetCell(S_.list, r, 2, svc::TypeText(it.type), true);
            SetCell(S_.list, r, 3, Tr(svc::StartText(it.start, it.delayed, it.trigger)) + (it.hasBackup ? Tr(" (было: ") + Tr(svc::StartText(it.backupStart, false, false)) + ")" : ""));
            SetCell(S_.list, r, 4, it.company.empty() ? (it.fileExists ? "—" : Tr("— (файла нет)")) : it.company);
            SetCell(S_.list, r, 5, it.installed ? FileTimeStr(it.installed) : "—");
            SetCell(S_.list, r, 6, it.file.empty() ? "—" : it.file + (it.fileExists ? "" : Tr("  [НЕ НАЙДЕН]")));
            if (!keep.empty() && svc::Lower(keep) == svc::Lower(it.name)) keepRow = r;
        }
    }
    SendMessageW(S_.list, WM_SETREDRAW, TRUE, 0);
    SendMessageW(S_.flist, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(S_.flist);
    S_.frows.clear();
    if (fv) {
        std::vector<int> idx;
        for (size_t i = 0; i < S_.res.filters.size(); ++i) idx.push_back((int)i);
        auto rank = [](const SvcFilter& f) { return f.removed ? 1 : f.missing ? (f.critical ? 0 : 2) : !f.standard ? (f.critical ? 3 : 4) : 5; };
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return rank(S_.res.filters[(size_t)a]) < rank(S_.res.filters[(size_t)b]); });
        std::string q = toLowerUtf8(trim(U(GetText(S_.qf))));
        for (int i : idx) {
            const SvcFilter& f = S_.res.filters[(size_t)i];
            if (!q.empty() && toLowerUtf8(f.driver + " " + f.className + " " + f.company).find(q) == std::string::npos) continue;
            int r = (int)S_.frows.size();
            S_.frows.push_back(i);
            SetCell(S_.flist, r, 0, Tr(f.className));
            SetCell(S_.flist, r, 1, Tr(WhichText(f.which)));
            SetCell(S_.flist, r, 2, f.driver);
            SetCell(S_.flist, r, 3, f.company.empty() ? "—" : f.company);
            SetCell(S_.flist, r, 4, Tr(FilterState(f)));
        }
    }
    SendMessageW(S_.flist, WM_SETREDRAW, TRUE, 0);
    SendMessageW(S_.plist, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(S_.plist);
    S_.prows.clear();
    if (pv) {
        std::vector<int> idx;
        for (size_t i = 0; i < S_.res.packages.size(); ++i) idx.push_back((int)i);
        auto rank = [](const SvcPackage& p) { return p.removed ? 1 : p.microsoft ? 4 : PkgInDump(p) ? 0 : PkgRecent(p) ? 2 : 3; };
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return rank(S_.res.packages[(size_t)a]) < rank(S_.res.packages[(size_t)b]); });
        std::string q = toLowerUtf8(trim(U(GetText(S_.qf))));
        for (int i : idx) {
            const SvcPackage& p = S_.res.packages[(size_t)i];
            std::string drv;
            for (const auto& x : p.services) drv += (drv.empty() ? "" : ", ") + x;
            if (!q.empty() && toLowerUtf8(p.oem + " " + p.origInf + " " + p.provider + " " + p.cls + " " + drv).find(q) == std::string::npos) continue;
            int r = (int)S_.prows.size();
            S_.prows.push_back(i);
            SetCell(S_.plist, r, 0, p.oem.empty() ? "—" : p.oem);
            SetCell(S_.plist, r, 1, p.origInf.empty() ? "?" : p.origInf);
            SetCell(S_.plist, r, 2, p.provider.empty() ? "—" : p.provider);
            SetCell(S_.plist, r, 3, PkgClass(p));
            SetCell(S_.plist, r, 4, p.driverVer.empty() ? "—" : p.driverVer);
            SetCell(S_.plist, r, 5, p.added ? FileTimeStr(p.added) : "—");
            SetCell(S_.plist, r, 6, drv.empty() ? "—" : drv);
            SetCell(S_.plist, r, 7, PkgState(p));
        }
    }
    SendMessageW(S_.plist, WM_SETREDRAW, TRUE, 0);
    HWND l = fv ? S_.flist : pv ? S_.plist : S_.list;
    int n = ListView_GetItemCount(l), sel = keepRow >= 0 ? keepRow : (n > 0 ? 0 : -1);
    if (sel >= 0) { ListView_SetItemState(l, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(l, sel, FALSE); }
    InvalidateRect(l, nullptr, TRUE);
    FillInfo();
    ShowDesc();
}

void Scan(const std::string& keep = std::string()) {
    S_.err.clear();
    S_.res = SvcScanResult();
    Target* t = CurTarget();
    if (!t) S_.err = Tr("Windows не выбрана. Подключите диск с Windows и нажмите «Обновить».");
    else {
        SetCursor(LoadCursor(nullptr, IDC_WAIT));
        std::string e;
        try {
            CrashStep("Службы и драйверы: чтение куста SYSTEM");
            if (!SvcScan(*t, S_.res, e)) S_.err = e;
        } catch (const std::exception& x) { S_.err = std::string("Ошибка чтения служб: ") + x.what(); }
        CrashStep(nullptr);
        SetCursor(LoadCursor(nullptr, IDC_ARROW));
    }
    Fill(keep);
}

std::string ItemHead(const SvcItem& it) {
    Target* t = CurTarget();
    std::string s = Tr("Целевая Windows: ") + (t ? t->label : std::string("—")) + "\r\n";
    s += it.name + (it.display != it.name ? "  —  " + it.display : "") + "\r\n";
    s += Tr(svc::TypeText(it.type)) + " · " + Tr("тип запуска: ") + Tr(svc::StartText(it.start, it.delayed, it.trigger)) + "\r\n";
    s += Tr("Файл: ") + (it.file.empty() ? "—" : it.file) + (it.fileExists ? "" : Tr("  (не найден)")) + "\r\n";
    if (!it.company.empty()) s += Tr("Производитель: ") + it.company + "\r\n";
    return s;
}

// Все дампы и журнал загрузки — на вкладке «Синие экраны и журнал загрузки» под описанием записи.
std::string DumpsText() {
    std::string t;
    const auto& d = S_.res.dumps;
    if (d.empty()) t = Tr("Дампов синего экрана нет. Если синий экран был, проверьте, что запись малых дампов включена (Свойства системы → Загрузка и восстановление) и что дампы не удалила очистка диска.") + "\r\n";
    else {
        t = fmt(Tr("Дампы синего экрана (%zu), вероятный драйвер определён по адресу сбоя и стеку вызовов без отладчика:").c_str(), d.size()) + "\r\n";
        for (const auto& x : d) {
            const BsodEntry* be = bsodByCode(x.code);
            t += "  " + FileTimeStr(x.time) + "  " + x.file.substr(x.file.find_last_of('\\') + 1) + "  " + fmt("0x%X", x.code) + (be ? std::string(" ") + be->name : std::string()) + "  →  ";
            if (!x.error.empty()) t += Tr("не разобран: ") + Tr(x.error);
            else if (x.culprit.empty()) t += Tr("драйвер не определён");
            else {
                t += x.culprit + " (" + Tr(x.how) + ")";
                if (x.culpritCore) t += Tr(" — только ядро Windows: вероятны оборудование, память или драйвер вне стека");
                else if (x.culpritMicrosoft) t += Tr(" — драйвер Microsoft");
            }
            if (!x.also.empty()) {
                t += Tr("; также: ");
                for (size_t i = 0; i < x.also.size(); ++i) t += (i ? ", " : "") + x.also[i];
            }
            t += "\r\n";
        }
        t += Tr("Точный разбор — кнопка «Разбор дампов» в справочнике кодов BSOD (с отладчиком cdb, если он есть).") + "\r\n";
    }
    t += "\r\n";
    const BootLogInfo& b = S_.res.bootlog;
    if (!b.present) t += Tr("Журнала загрузки (ntbtlog.txt) нет. Если Windows зависает при загрузке: «BCD и параметры загрузки» → «Вести журнал загрузки (ntbtlog.txt)», загрузите Windows до зависания, затем откройте это окно снова — последний загруженный драйвер будет отмечен.");
    else {
        t += fmt(Tr("Журнал загрузки (ntbtlog.txt, %s; загрузок в журнале: %d): в последней загрузке загружено драйверов — %zu, последний — %s.").c_str(),
                 FileTimeStr(S_.res.bootlogTime).c_str(), b.sessions, b.loaded, b.last.empty() ? "—" : b.last.c_str());
        if (!b.notLoaded.empty()) {
            t += "\r\n" + fmt(Tr("Не загружено: %zu (обычно это нормально — драйверы отсутствующих устройств): ").c_str(), b.notLoaded.size());
            for (size_t i = 0; i < b.notLoaded.size() && i < 12; ++i) t += (i ? ", " : "") + b.notLoaded[i];
            if (b.notLoaded.size() > 12) t += ", …";
        }
    }
    return t;
}

void ShowDesc() {
    std::string t;
    if (!S_.err.empty()) t = S_.err;
    else if (PkgView()) {
        const SvcPackage* p = CurPkg();
        if (!p) t = Tr("Пакеты сторонних драйверов в хранилище драйверов (Windows\\INF\\oem*.inf). Пока пакет в хранилище, Windows ставит этот драйвер на устройства снова — даже после удаления программы или отката драйвера. Удалите пакет плохого драйвера, чтобы он не возвращался.");
        else {
            Target* tg = CurTarget();
            t = Tr("Целевая Windows: ") + (tg ? tg->label : std::string("—")) + "\r\n";
            t += Tr("Пакет драйвера: ") + p->oem + " (" + (p->origInf.empty() ? "?" : p->origInf) + ")\r\n";
            t += Tr("Поставщик: ") + (p->provider.empty() ? "—" : p->provider) + " · " + Tr("класс: ") + PkgClass(*p) + " · " + Tr("версия: ") + (p->driverVer.empty() ? "—" : p->driverVer) + "\r\n";
            if (p->added) t += Tr("Добавлен: ") + FileTimeStr(p->added) + (PkgRecent(*p) ? Tr("  — недавно") : "") + "\r\n";
            if (!p->services.empty()) {
                t += Tr("Драйверы (службы) пакета: ");
                for (size_t i = 0; i < p->services.size(); ++i) {
                    const SvcItem* it = ItemByName(p->services[i]);
                    t += (i ? ", " : "") + p->services[i] + (it ? " (" + Tr(svc::StartText(it->start, it->delayed, it->trigger)) + ")" : "");
                }
                t += "\r\n";
            }
            if (!p->folder.empty()) t += Tr("Папка: ") + p->folder + "\r\n";
            t += "\r\n";
            if (p->removed)
                t += Tr("Удалён WinRepair. Копия пакета: ") + p->backupDir + "\r\n" + Tr("«Вернуть пакет драйвера…» добавит его обратно в хранилище драйверов. Драйверы, которые WinRepair отключил при удалении, включите на вкладке «Изменено WinRepair».");
            else if (p->microsoft)
                t += Tr("Пакет Microsoft: такие oem*.inf (например, драйверы «Microsoft Print to PDF» и XPS) входят в Windows. WinRepair их не удаляет.");
            else {
                if (PkgInDump(*p)) t += Tr("Драйвер этого пакета назван в дампе синего экрана. Если отключение драйвера помогло, удалите пакет, чтобы Windows не ставила его снова, и установите другую версию с сайта производителя устройства.") + "\r\n";
                if (p->critical) t += Tr("ОСТОРОЖНО: драйвер дисков, контроллеров или ввода. Если он нужен системному диску, после удаления Windows не загрузится (0x7B).") + "\r\n";
                if (p->folder.empty()) t += Tr("Папка пакета в хранилище драйверов не найдена — без копии WinRepair пакет не удаляет.") + "\r\n";
                t += Tr("«Удалить пакет драйвера…»: сначала копия папки пакета (офлайн-Windows — на её диск, в WinRepair_Backups; работающая — в Data\\Backups), затем пакет удаляется из хранилища драйверов (DISM /Remove-Driver или pnputil /delete-driver). Вернуть — «Вернуть пакет драйвера…».");
            }
        }
    }
    else if (FilterView()) {
        const SvcFilter* f = CurFilter();
        if (!f) t = Tr("Фильтр-драйверы встраиваются в работу всех устройств класса (дисков, томов, клавиатур). Антивирусы, программы резервного копирования и шифрования ставят свои фильтры; после их неполного удаления в списке остаётся имя драйвера, которого уже нет, — и Windows не загружается (0x7B) или не работают клавиатура и мышь.");
        else {
            t = Tr("Класс устройств: ") + Tr(f->className) + "  " + f->classGuid + "\r\n";
            t += Tr("Список: ") + Tr(WhichText(f->which)) + " (" + f->which + ") · " + Tr("фильтр-драйвер: ") + f->driver + (f->company.empty() ? "" : " · " + f->company) + "\r\n";
            t += Tr("Состояние: ") + Tr(FilterState(*f)) + "\r\n\r\n";
            if (f->removed) t += Tr("WinRepair убрал этот фильтр из списка; копия списка сохранена в реестре. «Вернуть фильтр…» поставит его на прежнее место.");
            else if (f->missing) t += Tr("Драйвер указан в списке фильтров, но его нет. Это частая причина синего экрана 0x7B (INACCESSIBLE_BOOT_DEVICE) и неработающих клавиатуры или мыши после удаления антивируса. «Убрать фильтр из класса…» удаляет только имя из списка — с копией и возвратом.");
            else if (!f->standard) t += Tr("Сторонний фильтр. Если после установки, обновления или удаления этой программы Windows перестала загружаться — уберите фильтр из списка (или отключите сам драйвер на вкладке «Сторонние»: WinRepair уберёт его из всех списков сам).");
            else t += Tr("Стандартный фильтр Windows — не трогайте его.");
        }
    } else {
        const SvcItem* it = CurItem();
        if (!it) t = S_.rows.empty() ? Tr("Нет записей для выбранного отбора.") : Tr("Выберите службу или драйвер.");
        else {
            t = ItemHead(*it);
            if (!it->group.empty()) t += Tr("Группа загрузки: ") + it->group + "\r\n";
            if (!it->package.empty()) {
                std::string orig;
                for (const auto& p : S_.res.packages) if (!p.removed && p.oem == it->package) orig = p.origInf;
                t += Tr("Пакет драйвера: ") + it->package + (orig.empty() ? "" : " (" + orig + ")") + Tr(" — вкладка «Пакеты драйверов»") + "\r\n";
            }
            if (it->installed) t += Tr("Установлен: ") + FileTimeStr(it->installed) + (Recent(*it) ? Tr("  — недавно") : "") + "\r\n";
            if (!it->description.empty()) t += Tr("Описание: ") + it->description + "\r\n";
            if (!it->filters.empty()) {
                t += Tr("Стоит фильтром в классах: ");
                for (size_t i = 0; i < it->filters.size(); ++i) {
                    const svc::ClassInfo* ci = svc::FindClass(it->filters[i].classGuid);
                    t += (i ? ", " : "") + (ci ? Tr(ci->name) : it->filters[i].classGuid) + " (" + Tr(WhichText(it->filters[i].which)) + ")";
                }
                t += "\r\n" + Tr("При отключении WinRepair уберёт его и из этих списков (иначе Windows не загрузится), при включении — вернёт.") + "\r\n";
            }
            if (DefStart(*it) >= 0) {
                t += Tr("Стандартный тип запуска в Windows 10/11: ") + Tr(DefText(*it)) + ".";
                if (NotDefault(*it))
                    t += " " + Tr(it->start == 4 ? "Сейчас служба отключена — так делают программы-«оптимизаторы» и чистильщики; из-за этого могут не работать сеть, звук, печать, поиск, обновления или магазин приложений. Вернуть: «Тип запуска…» → «Стандартный для Windows» или «Вернуть стандартные типы запуска…» на вкладке «Не как в Windows по умолчанию»."
                                                 : "Сейчас тип запуска другой. Вернуть: «Тип запуска…» → «Стандартный для Windows».");
                t += "\r\n";
            }
            if (it->hasBackup) t += Tr("Изменено WinRepair, было: «") + Tr(svc::StartText(it->backupStart, false, false)) + Tr("». «Включить / вернуть как было…» вернёт прежний тип запуска.") + "\r\n";
            if (FileMissing(*it)) t += Tr("Файл не найден: служба или драйвер не запустится. Если это остатки удалённой программы — отключите запись.") + "\r\n";
            if (it->dumpSeen && it->dumpLast >= 0 && it->dumpLast < (int)S_.res.dumps.size()) {
                const SvcDump& d = S_.res.dumps[(size_t)it->dumpLast];
                const BsodEntry* be = bsodByCode(d.code);
                if (it->dumpNamed)
                    t += fmt(Tr("НАЗВАН В ДАМПЕ СИНЕГО ЭКРАНА: %d из %zu, последний — %s, 0x%X %s.").c_str(), it->dumpNamed, S_.res.dumps.size(),
                             FileTimeStr(d.time).c_str(), d.code, be ? be->name : "") + "\r\n" +
                         (it->microsoft ? Tr("Это драйвер Microsoft: чаще виноваты оборудование (память, диск, видеокарта) или другой драйвер, который его вызвал. Проверьте память и диск, обновите драйверы устройств этого класса.")
                                        : Tr("Сторонний драйвер: отключите его (кнопка «Отключить…»), обновите или удалите программу либо драйвер устройства, которому он принадлежит. Если синий экран прекратится — виновник найден; вернуть можно кнопкой «Включить / вернуть как было…».")) + "\r\n";
                else t += fmt(Tr("Есть в стеке вызовов или по адресу сбоя в дампах синего экрана: %d (последний — %s, 0x%X). Вероятным виновником назван другой драйвер.").c_str(),
                              it->dumpSeen, FileTimeStr(d.time).c_str(), d.code) + "\r\n";
            }
            if (it->bootLast)
                t += fmt(Tr("Последний загруженный драйвер в журнале загрузки (%s). Если Windows зависает на загрузке — это первый подозреваемый: отключите его и проверьте загрузку.").c_str(),
                         FileTimeStr(S_.res.bootlogTime).c_str()) + "\r\n";
            if (it->prot.level == 2) t += Tr("ЗАЩИЩЕНО: ") + Tr(it->prot.why) + "\r\n";
            else if (it->prot.level == 1) t += Tr("ОСТОРОЖНО: ") + Tr(it->prot.why) + "\r\n";
            Target* tg = CurTarget();
            if (tg && tg->online) t += Tr("Изменение типа запуска подействует после перезагрузки.");
        }
        if (DumpView()) t += (t.empty() ? std::string() : "\r\n\r\n") + DumpsText();
    }
    SetWindowTextW(S_.desc, WRaw(t).c_str());
    InvalidateRect(S_.desc, nullptr, TRUE);
    UpdateButtons();
}

bool AnyRecentCandidate() {
    for (const auto& i : S_.res.items)
        if (Recent(i) && i.start < 4 && !i.hasBackup && (i.driver() ? i.start <= 3 : i.start <= 2)) return true;
    return false;
}

bool AnyDefaultCandidate() {
    for (const auto& i : S_.res.items) if (NotDefault(i) && !i.hasBackup) return true;
    return false;
}

void UpdateButtons() {
    bool fv = OtherView(), pv = PkgView();
    const SvcItem* it = CurItem();
    const SvcFilter* f = CurFilter();
    const SvcPackage* pk = CurPkg();
    bool anyMine = false;
    for (const auto& i : S_.res.items) if (i.hasBackup) { anyMine = true; break; }
    for (const auto& x : S_.res.filters) if (x.removed) { anyMine = true; break; }
    EnableWindow(S_.bDisable, !fv && it && it->start != 4 && it->prot.level < 2);
    EnableWindow(S_.bEnable, !fv && it && (it->hasBackup || it->start == 4));
    EnableWindow(S_.bStart, !fv && it && (it->prot.level < 2 || it->start > 2 || NotDefault(*it)));
    EnableWindow(S_.bRecent, !fv && (DefView() ? AnyDefaultCandidate() : AnyRecentCandidate()));
    EnableWindow(S_.bRevertAll, anyMine);
    EnableWindow(S_.bFRemove, pv ? pk && !pk->removed && !pk->microsoft && !pk->folder.empty() : (f && !f->removed && !f->standard));
    EnableWindow(S_.bFRestore, pv ? pk && pk->removed : (f && f->removed));
    EnableWindow(S_.bShowFile, pv ? pk && !pk->folder.empty() : (!fv && it && it->fileExists));
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(S_.wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION);
    return true;
}
bool Ask(const std::string& msg, UINT icon) {
    return MessageBoxW(S_.wnd, WRaw(msg).c_str(), WRaw(Tr("Службы и драйверы")).c_str(), MB_YESNO | icon | MB_DEFBUTTON2) == IDYES;
}
void Fail(const std::string& e) { MessageBoxW(S_.wnd, WRaw(e.empty() ? Tr("Операция не выполнена.") : e).c_str(), WRaw(Tr("Службы и драйверы")).c_str(), MB_OK | MB_ICONERROR); }

std::string RebootNote() {
    Target* t = CurTarget();
    return t && t->online ? Tr("Подействует после перезагрузки.") : Tr("Подействует при следующей загрузке этой Windows.");
}

// Новый тип запуска с подтверждением (отключение — с проверкой защиты и вторым вопросом для опасных записей).
void SetStart(const SvcItem& itIn, DWORD start) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    SvcItem it = itIn;
    if (it.prot.level == 2 && (start == 4 || start > it.start)) { MessageBoxW(S_.wnd, WRaw(Tr("Эту запись WinRepair не меняет.") + "\r\n\r\n" + Tr(it.prot.why)).c_str(), WRaw(Tr("Службы и драйверы")).c_str(), MB_OK | MB_ICONSTOP); return; }
    std::string m = ItemHead(it) + "\r\n";
    if (start == 4) {
        m += Tr("ОТКЛЮЧИТЬ (тип запуска «Отключено»)?") + "\r\n";
        if (!it.filters.empty()) m += Tr("Это фильтр-драйвер: он будет убран и из списков фильтров классов устройств (копии сохраняются).") + "\r\n";
    } else m += Tr("Новый тип запуска: ") + Tr(svc::StartText(start, false, false)) + "\r\n";
    m += Tr("Прежний тип запуска сохраняется — вернуть можно кнопкой «Включить / вернуть как было…».") + " " + RebootNote();
    if (!Ask(m, start == 4 ? MB_ICONWARNING : MB_ICONQUESTION)) return;
    if (it.prot.level == 1 && (start == 4 || start > it.start))
        if (!Ask(Tr("ОСТОРОЖНО: ") + Tr(it.prot.why) + "\r\n\r\n" + Tr("Всё равно изменить?"), MB_ICONSTOP)) return;
    if (!it.microsoft && start <= 1 && it.start > 1)
        if (!Ask(Tr("Загрузка вместе с ядром (Boot/System) для стороннего драйвера: если он неисправен, Windows не загрузится. Продолжить?"), MB_ICONSTOP)) return;
    std::string e;
    if (!SvcSetStart(*t, it, start, e)) { Fail(e); return; }
    Logger::I().log(Lvl::Ok, fmt("Службы и драйверы: %s — тип запуска «%s»", it.name.c_str(), svc::StartText(start, false, false).c_str()));
    Scan(it.name);
}

void Enable(const SvcItem& it) {
    if (it.hasBackup) {
        if (Busy()) return;
        Target* t = CurTarget();
        if (!t) return;
        if (!Ask(ItemHead(it) + "\r\n" + Tr("Вернуть тип запуска как было до WinRepair: «") + Tr(svc::StartText(it.backupStart, false, false)) + "»?" +
                     (it.start == 4 ? "\r\n" + Tr("Если драйвер был убран из списков фильтров, он будет возвращён на прежнее место.") : "") + " " + RebootNote(),
                 MB_ICONQUESTION)) return;
        std::string e;
        SvcItem cp = it;
        if (!SvcRestore(*t, cp, e)) { Fail(e); return; }
        Scan(cp.name);
        return;
    }
    // отключено не WinRepair: прежнего значения нет — выбрать тип запуска из меню
    SvcItem cp = it;
    StartMenu(cp);
}

void StartMenu(const SvcItem& it) {
    HMENU m = CreatePopupMenu();
    if (NotDefault(it)) {
        AppendMenuW(m, MF_STRING, 110, WRaw(Tr("Стандартный для Windows: ") + Tr(DefText(it))).c_str());
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    for (DWORD s = 0; s <= 4; ++s) {
        if (!svc::StartAllowed(it.type, s)) continue;
        UINT fl = MF_STRING | (s == it.start ? MF_CHECKED | MF_GRAYED : 0);
        AppendMenuW(m, fl, 100 + s, WRaw(Tr(svc::StartText(s, false, false))).c_str());
    }
    RECT r;
    GetWindowRect(S_.bStart, &r);
    SetForegroundWindow(S_.wnd);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, r.left, r.bottom, 0, S_.wnd, nullptr);
    DestroyMenu(m);
    if (c >= 100 && c <= 104) { SvcItem cp = it; SetStart(cp, (DWORD)(c - 100)); }
    else if (c == 110) { SvcItem cp = it; SetStart(cp, (DWORD)DefStart(it)); }
}

// Совет Microsoft «отключите недавно добавленные драйверы и службы» — одной кнопкой, со списком и возвратом.
void DisableRecent() {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::vector<const SvcItem*> go, skip;
    for (const auto& i : S_.res.items) {
        if (!(Recent(i) && i.start < 4 && !i.hasBackup && (i.driver() ? i.start <= 3 : i.start <= 2))) continue;
        (i.prot.level >= 1 ? skip : go).push_back(&i);
    }
    if (go.empty()) {
        MessageBoxW(S_.wnd, WRaw(Tr("Нет сторонних служб и драйверов, добавленных за выбранный срок, которые можно отключить.") +
                                 (skip.empty() ? std::string() : "\r\n" + Tr("Пропущены как опасные: ") + skip[0]->name)).c_str(),
                    WRaw(Tr("Службы и драйверы")).c_str(), MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + fmt(Tr("Отключить сторонние службы и драйверы, добавленные за %d дн. (%zu):").c_str(), Days(), go.size()) + "\r\n";
    for (size_t i = 0; i < go.size() && i < 30; ++i) m += "  • " + go[i]->name + (go[i]->display != go[i]->name ? " — " + go[i]->display : "") + "\r\n";
    if (go.size() > 30) m += fmt(Tr("  … и ещё %zu").c_str(), go.size() - 30) + "\r\n";
    if (!skip.empty()) {
        m += "\r\n" + Tr("Не отключаются (драйверы контроллеров диска и другие опасные — проверьте вручную):") + "\r\n";
        for (size_t i = 0; i < skip.size() && i < 10; ++i) m += "  • " + skip[i]->name + "\r\n";
    }
    m += "\r\n" + Tr("Прежние типы запуска сохраняются. Если после перезагрузки Windows заработает — включайте записи по одной (вкладка «Изменено WinRepair»), чтобы найти виновника.") + " " + RebootNote();
    if (!Ask(m, MB_ICONWARNING)) return;
    int ok = 0, bad = 0;
    std::string firstErr;
    for (const SvcItem* p : go) {
        std::string e;
        if (SvcSetStart(*t, *p, 4, e)) ++ok;
        else { ++bad; if (firstErr.empty()) firstErr = p->name + ": " + e; }
    }
    Logger::I().log(bad ? Lvl::Warn : Lvl::Ok, fmt("Службы и драйверы: отключено недавно добавленных %d, ошибок %d", ok, bad) + (firstErr.empty() ? "" : " (" + firstErr + ")"));
    Scan();
    TabCtrl_SetCurSel(S_.cat, 5);
    Fill();
    MessageBoxW(S_.wnd, WRaw(fmt(Tr("Отключено: %d, ошибок: %d.").c_str(), ok, bad) + (firstErr.empty() ? "" : "\r\n" + firstErr) + "\r\n\r\n" +
                             Tr("Перезагрузите и проверьте Windows. Отключённые записи — на вкладке «Изменено WinRepair».")).c_str(),
                WRaw(Tr("Службы и драйверы")).c_str(), MB_OK | (bad ? MB_ICONWARNING : MB_ICONINFORMATION));
}

// Вернуть стандартные типы запуска служб Windows (после «оптимизаторов»), с возвратом через «Изменено WinRepair».
void RestoreDefaults() {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::vector<SvcItem> go;
    for (const auto& i : S_.res.items) if (NotDefault(i) && !i.hasBackup) go.push_back(i);
    if (go.empty()) return;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + fmt(Tr("Вернуть стандартный тип запуска Windows 10/11 для служб (%zu):").c_str(), go.size()) + "\r\n";
    for (size_t i = 0; i < go.size() && i < 30; ++i)
        m += "  • " + go[i].name + ": " + Tr(svc::StartText(go[i].start, go[i].delayed, false)) + " → " + Tr(DefText(go[i])) + "\r\n";
    if (go.size() > 30) m += fmt(Tr("  … и ещё %zu").c_str(), go.size() - 30) + "\r\n";
    m += "\r\n" + Tr("Прежние типы запуска сохраняются: «Вернуть всё изменённое…» вернёт их.") + " " + RebootNote();
    if (!Ask(m, MB_ICONQUESTION)) return;
    int ok = 0, bad = 0;
    std::string firstErr;
    for (const auto& i : go) {
        std::string e;
        if (SvcSetStart(*t, i, (DWORD)DefStart(i), e)) ++ok;
        else { ++bad; if (firstErr.empty()) firstErr = i.name + ": " + e; }
    }
    Logger::I().log(bad ? Lvl::Warn : Lvl::Ok, fmt("Службы и драйверы: возвращён стандартный тип запуска %d, ошибок %d", ok, bad) + (firstErr.empty() ? "" : " (" + firstErr + ")"));
    Scan();
    MessageBoxW(S_.wnd, WRaw(fmt(Tr("Возвращено: %d, ошибок: %d.").c_str(), ok, bad) + (firstErr.empty() ? "" : "\r\n" + firstErr) + "\r\n\r\n" + RebootNote()).c_str(),
                WRaw(Tr("Службы и драйверы")).c_str(), MB_OK | (bad ? MB_ICONWARNING : MB_ICONINFORMATION));
}

void RevertAll() {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    std::vector<SvcItem> its;
    std::vector<SvcFilter> fs;
    for (const auto& i : S_.res.items) if (i.hasBackup) its.push_back(i);
    for (const auto& f : S_.res.filters) if (f.removed) fs.push_back(f);
    if (its.empty() && fs.empty()) return;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + fmt(Tr("Вернуть как было до WinRepair: типов запуска — %zu, фильтров в классах устройств — %zu?").c_str(), its.size(), fs.size()) + "\r\n";
    for (size_t i = 0; i < its.size() && i < 25; ++i) m += "  • " + its[i].name + ": «" + Tr(svc::StartText(its[i].backupStart, false, false)) + "»\r\n";
    for (size_t i = 0; i < fs.size() && i < 10; ++i) m += "  • " + Tr("фильтр ") + fs[i].driver + " → " + Tr(fs[i].className) + "\r\n";
    if (!Ask(m + "\r\n" + RebootNote(), MB_ICONQUESTION)) return;
    int ok = 0, bad = 0;
    for (const auto& i : its) { std::string e; if (SvcRestore(*t, i, e)) ++ok; else ++bad; }
    for (const auto& f : fs) { std::string e; if (SvcFilterRestore(*t, f.classGuid, f.which, f.driver, e)) ++ok; else ++bad; }
    Logger::I().log(bad ? Lvl::Warn : Lvl::Ok, fmt("Службы и драйверы: возвращено %d, ошибок %d", ok, bad));
    Scan();
}

void FilterRemove(const SvcFilter& fIn) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    SvcFilter f = fIn;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n" + Tr("Класс устройств: ") + Tr(f.className) + "\r\n" + Tr("Список: ") + Tr(WhichText(f.which)) + " (" + f.which + ")\r\n" +
                    Tr("Фильтр-драйвер: ") + f.driver + (f.company.empty() ? "" : " · " + f.company) + "\r\n\r\n" +
                    Tr("Убрать этот фильтр из списка? Сам драйвер не удаляется. Копия списка сохраняется, «Вернуть фильтр…» поставит его обратно.") + " " + RebootNote();
    if (!Ask(m, MB_ICONWARNING)) return;
    std::string e;
    if (!SvcFilterRemove(*t, f.classGuid, f.which, f.driver, e)) { Fail(e); return; }
    const SvcItem* it = ItemByName(f.driver);
    if (it && it->start < 4 && !it->microsoft && it->prot.level < 2 &&
        Ask(Tr("Отключить и сам драйвер ") + f.driver + "?\r\n" + Tr("Он мог остаться фильтром и в других классах — WinRepair уберёт его оттуда тоже."), MB_ICONQUESTION)) {
        SvcItem cp = *it;
        if (!SvcSetStart(*t, cp, 4, e)) Fail(e);
    }
    Scan();
}

void FilterRestore(const SvcFilter& f) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    if (!Ask(Tr("Вернуть фильтр ") + f.driver + Tr(" в класс «") + Tr(f.className) + "» (" + Tr(WhichText(f.which)) + ")? " + RebootNote(), MB_ICONQUESTION)) return;
    std::string e;
    SvcFilter cp = f;
    if (!SvcFilterRestore(*t, cp.classGuid, cp.which, cp.driver, e)) { Fail(e); return; }
    Scan();
}

void PkgRemove(const SvcPackage& pIn) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    SvcPackage p = pIn;
    std::string drv;
    for (const auto& x : p.services) drv += (drv.empty() ? "" : ", ") + x;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n" + Tr("Пакет драйвера: ") + p.oem + " (" + p.origInf + ")\r\n" + Tr("Поставщик: ") + p.provider + " · " +
                    Tr("класс: ") + PkgClass(p) + " · " + Tr("версия: ") + p.driverVer + "\r\n" + (drv.empty() ? "" : Tr("Драйверы (службы) пакета: ") + drv + "\r\n") + "\r\n" +
                    Tr("УДАЛИТЬ пакет из хранилища драйверов? Сначала будет сделана копия папки пакета в ") + SvcPkgBackupRoot(*t) + ". " +
                    Tr("Устройства, которые им пользуются, останутся без этого драйвера (Windows поставит стандартный, если он есть). Вернуть — «Вернуть пакет драйвера…».") + " " + RebootNote();
    if (!Ask(m, MB_ICONWARNING)) return;
    if (p.critical && !Ask(Tr("ОСТОРОЖНО: драйвер дисков, контроллеров или ввода. Если он нужен системному диску, после удаления Windows не загрузится (0x7B).") + "\r\n\r\n" + Tr("Всё равно удалить?"), MB_ICONSTOP)) return;
    std::vector<SvcItem> off;
    for (const auto& x : p.services)
        if (const SvcItem* it = ItemByName(x)) if (it->start < 4 && it->prot.level < 2 && !it->microsoft) off.push_back(*it);
    if (!off.empty()) {
        std::string names;
        for (const auto& i : off) names += (names.empty() ? "" : ", ") + i.name;
        if (Ask(Tr("Также отключить драйверы этого пакета (рекомендуется: удаление пакета не останавливает уже установленный драйвер): ") + names + "?\r\n" +
                    Tr("Прежний тип запуска сохраняется."), MB_ICONQUESTION))
            for (const auto& i : off) { std::string e; if (!SvcSetStart(*t, i, 4, e)) Logger::I().log(Lvl::Warn, i.name + ": " + e); }
    }
    g_svcJob = true;
    UiStartJob("drvpkg-remove", "Удаление пакета драйвера " + p.oem + " (" + p.origInf + ")", [p](Ctx& c) {
        std::string e;
        if (!SvcPkgRemove(c, p, e)) c.error(e);
    }, t);
}

void PkgRestore(const SvcPackage& pIn) {
    if (Busy()) return;
    Target* t = CurTarget();
    if (!t) return;
    SvcPackage p = pIn;
    if (!Ask(Tr("Целевая Windows: ") + t->label + "\r\n" + Tr("Вернуть пакет драйвера ") + p.origInf + " (" + p.provider + ", " + p.driverVer + Tr(") из копии ") + p.backupDir + "?\r\n" +
                 Tr("Драйверы, которые WinRepair отключил при удалении, включите на вкладке «Изменено WinRepair».") + " " + RebootNote(), MB_ICONQUESTION)) return;
    g_svcJob = true;
    UiStartJob("drvpkg-restore", "Возврат пакета драйвера " + p.origInf, [p](Ctx& c) {
        std::string e;
        if (!SvcPkgRestore(c, p, e)) c.error(e);
    }, t);
}

void SaveCsv() {
    wchar_t file[MAX_PATH] = L"services.csv";
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o; o.hwndOwner = S_.wnd; o.lpstrFilter = L"CSV (*.csv)\0*.csv\0"; o.lpstrFile = file; o.nMaxFile = MAX_PATH; o.Flags = OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&o)) return;
    if (WriteText(U(file), SvcCsv(S_.res))) Logger::I().log(Lvl::Ok, "Службы и драйверы сохранены: " + U(file));
}

void Layout() {
    RECT rc;
    GetClientRect(S_.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    Place(S_.caveat, m, y, W_ - 2 * m, S(40));
    y += S(46);
    y = PlaceTargetBar(S_.tb, m, y, W_ - 2 * m) + S(8);
    Place(S_.cat, m, y, W_ - 2 * m, S(30));
    y += S(36);
    int x = m;
    Place(GetDlgItem(S_.wnd, ID_KINDLBL), x, y + S(4), S(60), S(20)); x += S(62);
    Place(S_.kind, x, y, S(210), S(200)); x += S(222);
    Place(GetDlgItem(S_.wnd, ID_DAYSLBL), x, y + S(4), S(150), S(20)); x += S(152);
    Place(S_.days, x, y, S(110), S(200)); x += S(122);
    Place(GetDlgItem(S_.wnd, ID_QFLBL), x, y + S(4), S(60), S(20)); x += S(62);
    Place(S_.qf, x, y, std::max(S(160), W_ - m - x), S(26));
    y += S(34);
    int descH = S(118), infoH = S(22), legH = S(18);
    int listH = H - m - 2 * bh - S(14) - y - legH - S(4) - infoH - S(6) - descH - S(6);
    if (listH < S(140)) listH = S(140);
    Place(S_.list, m, y, W_ - 2 * m, listH);
    Place(S_.flist, m, y, W_ - 2 * m, listH);
    Place(S_.plist, m, y, W_ - 2 * m, listH);
    y += listH + S(4);
    Place(S_.legend, m, y, W_ - 2 * m, legH);
    Place(S_.flegend, m, y, W_ - 2 * m, legH);
    Place(S_.dlegend, m, y, W_ - 2 * m, legH);
    Place(S_.glegend, m, y, W_ - 2 * m, legH);
    Place(S_.plegend, m, y, W_ - 2 * m, legH);
    y += legH + S(4);
    Place(S_.info, m, y, W_ - 2 * m, infoH);
    y += infoH + S(6);
    Place(S_.desc, m, y, W_ - 2 * m, descH);
    y = H - m - 2 * bh - S(6);
    int bw = (W_ - 2 * m - 4 * S(6)) / 5;
    HWND r1[] = {S_.bDisable, S_.bEnable, S_.bStart, S_.bRecent, S_.bRevertAll};
    for (int i = 0; i < 5; ++i) Place(r1[i], m + i * (bw + S(6)), y, bw, bh);
    y = H - m - bh;
    int bw2 = (W_ - 2 * m - 5 * S(6)) / 6;
    HWND r2[] = {S_.bFRemove, S_.bFRestore, S_.bShowFile, S_.bCsv, S_.bRefresh, S_.bClose};
    for (int i = 0; i < 6; ++i) Place(r2[i], m + i * (bw2 + S(6)), y, bw2, bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (S_.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1100); mm->ptMinTrackSize.y = S(720); return 0; }
        case WM_PAINT: PaintTargetBar(h, S_.tb); return 0;
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(S_.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            if ((HWND)wp == S_.list) return ListContextMenu(h, S_.list, lp, {ID_DISABLE, ID_ENABLE, ID_START, 0, ID_SHOWFILE, 0, ID_RECENT, ID_REVERTALL, 0, ID_CSV, ID_REFRESH});
            if ((HWND)wp == S_.plist) return ListContextMenu(h, S_.plist, lp, {ID_FREMOVE, ID_FRESTORE, 0, ID_SHOWFILE, 0, ID_CSV, ID_REFRESH});
            if ((HWND)wp == S_.flist) return ListContextMenu(h, S_.flist, lp, {ID_FREMOVE, ID_FRESTORE, 0, ID_REVERTALL, 0, ID_CSV, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(S_.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            if ((HWND)lp == S_.desc) {
                Tone t = Tone::None;
                if (const SvcItem* it = CurItem()) t = it->prot.level == 2 ? Tone::Gray : ToneOf(*it);
                else if (const SvcFilter* f = CurFilter()) t = ToneOf(*f);
                else if (const SvcPackage* p = CurPkg()) t = ToneOf(*p);
                return (LRESULT)DescColor((HDC)wp, t);
            }
            if ((HWND)lp == S_.info) {
                SetBkColor((HDC)wp, ToneFill(S_.infoTone, 18));
                SetTextColor((HDC)wp, theme::Mix(ToneColor(S_.infoTone), RGB(0, 0, 0), 35));
                return (LRESULT)ToneBrush(S_.infoTone, 18);
            }
            if ((HWND)lp == S_.caveat) {
                static HBRUSH yb = CreateSolidBrush(RGB(255, 247, 214));
                SetBkColor((HDC)wp, RGB(255, 247, 214));
                SetTextColor((HDC)wp, RGB(110, 70, 0));
                return (LRESULT)yb;
            }
            break;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_TARGET && code == CBN_SELCHANGE) { UpdateTargetChip(S_.tb); Scan(); }
            else if ((id == ID_KIND || id == ID_DAYS) && code == CBN_SELCHANGE) Fill();
            else if (id == ID_QF && code == EN_CHANGE) Fill();
            else if (id == ID_DISABLE) { if (const SvcItem* it = CurItem()) { SvcItem c = *it; SetStart(c, 4); } }
            else if (id == ID_ENABLE) { if (const SvcItem* it = CurItem()) { SvcItem c = *it; Enable(c); } }
            else if (id == ID_START) { if (const SvcItem* it = CurItem()) { SvcItem c = *it; StartMenu(c); } }
            else if (id == ID_RECENT) { if (DefView()) RestoreDefaults(); else DisableRecent(); }
            else if (id == ID_REVERTALL) RevertAll();
            else if (id == ID_FREMOVE) {
                if (const SvcPackage* p = CurPkg()) { SvcPackage c = *p; PkgRemove(c); }
                else if (const SvcFilter* f = CurFilter()) { SvcFilter c = *f; FilterRemove(c); }
            } else if (id == ID_FRESTORE) {
                if (const SvcPackage* p = CurPkg()) { SvcPackage c = *p; PkgRestore(c); }
                else if (const SvcFilter* f = CurFilter()) { SvcFilter c = *f; FilterRestore(c); }
            } else if (id == ID_SHOWFILE) {
                if (const SvcPackage* p = CurPkg()) { std::string f = p->folder + (p->origInf.empty() ? std::string() : "\\" + p->origInf); OpenOfflineExplorerAt(f); }
                else if (const SvcItem* it = CurItem()) { std::string f = it->file; OpenOfflineExplorerAt(f); }
            }
            else if (id == ID_CSV) SaveCsv();
            else if (id == ID_REFRESH) { S_.targets = FillTargetCombo(S_.combo, false); UpdateTargetChip(S_.tb); const SvcItem* it = CurItem(); Scan(it ? it->name : std::string()); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == S_.cat && nh->code == TCN_SELCHANGE) { Fill(); return 0; }
            if (nh->hwndFrom == S_.list) {
                if (nh->code == LVN_ITEMCHANGED) ShowDesc();
                else if (nh->code == NM_DBLCLK) { if (const SvcItem* it = CurItem()) { SvcItem c = *it; StartMenu(c); } }
                else if (nh->code == LVN_KEYDOWN) {
                    WORD k = ((NMLVKEYDOWN*)lp)->wVKey;
                    if (k == VK_F5) SendMessageW(h, WM_COMMAND, ID_REFRESH, 0);
                    else if (k == VK_DELETE && IsWindowEnabled(S_.bDisable)) SendMessageW(h, WM_COMMAND, ID_DISABLE, 0);
                    else if (k == 'F' && (GetKeyState(VK_CONTROL) & 0x8000)) SetFocus(S_.qf);
                } else if (nh->code == NM_CUSTOMDRAW)
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)S_.rows.size() ? ToneOf(S_.res.items[(size_t)S_.rows[(size_t)i]]) : Tone::None; }, 3, true);
            } else if (nh->hwndFrom == S_.plist) {
                if (nh->code == LVN_ITEMCHANGED) ShowDesc();
                else if (nh->code == NM_CUSTOMDRAW)
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)S_.prows.size() ? ToneOf(S_.res.packages[(size_t)S_.prows[(size_t)i]]) : Tone::None; }, 7, true);
            } else if (nh->hwndFrom == S_.flist) {
                if (nh->code == LVN_ITEMCHANGED) ShowDesc();
                else if (nh->code == NM_CUSTOMDRAW)
                    return ListToneDraw(lp, [](int i) { return i >= 0 && i < (int)S_.frows.size() ? ToneOf(S_.res.filters[(size_t)S_.frows[(size_t)i]]) : Tone::None; }, 4, true);
            }
            return 0;
        }
        case WM_DESTROY:
            if (S_.pinned) { Hives().unpin(); S_.pinned = false; }
            S_.wnd = nullptr;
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
        std::wstring t = TrW(c.first);
        lc.pszText = (LPWSTR)t.c_str();
        lc.cx = S(c.second);
        ListView_InsertColumn(l, i++, &lc);
    }
    return l;
}

}  // namespace

// Фоновая задача (удаление или возврат пакета драйвера) завершилась — перечитать список.
void ServicesJobDone() {
    if (!g_svcJob || !S_.wnd) return;
    g_svcJob = false;
    Scan();
}

// Открыть вкладку «Синие экраны и журнал загрузки» (из справочника кодов BSOD).
void ServicesShowBsodTab() {
    if (!S_.wnd || !S_.cat) return;
    TabCtrl_SetCurSel(S_.cat, kDumpView);
    Fill();
}

void OpenServicesToolImpl() {
    if (S_.wnd) { ShowWindow(S_.wnd, SW_RESTORE); SetForegroundWindow(S_.wnd); return; }
    RegisterOnce(L"WRSvc", Proc);
    S_ = State();
    Hives().pin();   // куст SYSTEM офлайн-Windows остаётся загруженным, пока окно открыто
    S_.pinned = true;
    S_.wnd = CreateWindowExW(0, L"WRSvc", L"Службы и драйверы: отключение, тип запуска, фильтры устройств (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, S(1260), S(880), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = S_.wnd;
    S_.caveat = Mk(h, L"STATIC", L"  Изменения подействуют при следующей загрузке выбранной Windows. Прежний тип запуска и прежние списки фильтров сохраняются — «Включить / вернуть как было…» и «Вернуть всё изменённое…» возвращают их. Компоненты, без которых Windows не загрузится, программа не отключает.",
                   SS_LEFT | SS_NOPREFIX, ID_CAVEAT);
    MkTargetBar(h, S_.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    S_.tb.list = &S_.targets;
    S_.tb.onlineChip = L"Работающая Windows — после перезагрузки";
    S_.tb.offlineChip = L"Офлайн-Windows — при следующей загрузке";
    S_.combo = S_.tb.combo;
    S_.targets = FillTargetCombo(S_.combo, false);
    UpdateTargetChip(S_.tb);
    S_.cat = Mk(h, WC_TABCONTROLW, L"", WS_TABSTOP, ID_CAT);
    SendMessageW(S_.cat, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    for (int i = 0; i < kCatCount; ++i) {
        std::wstring t = TrW(kCats[i]);
        TCITEMW ti{};
        ti.mask = TCIF_TEXT;
        ti.pszText = (LPWSTR)t.c_str();
        TabCtrl_InsertItem(S_.cat, i, &ti);
    }
    Mk(h, L"STATIC", L"Показать:", SS_LEFT, ID_KINDLBL);
    S_.kind = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_KIND);
    for (const wchar_t* s : {L"Драйверы и службы", L"Только драйверы", L"Только службы"}) SendMessageW(S_.kind, CB_ADDSTRING, 0, (LPARAM)TrW(s).c_str());
    SendMessageW(S_.kind, CB_SETCURSEL, 0, 0);
    Mk(h, L"STATIC", L"«Недавно» — за последние:", SS_LEFT, ID_DAYSLBL);
    S_.days = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_DAYS);
    for (const wchar_t* s : {L"7 дней", L"30 дней", L"90 дней"}) SendMessageW(S_.days, CB_ADDSTRING, 0, (LPARAM)TrW(s).c_str());
    SendMessageW(S_.days, CB_SETCURSEL, 1, 0);
    Mk(h, L"STATIC", L"Поиск:", SS_LEFT, ID_QFLBL);
    S_.qf = Mk(h, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, ID_QF, WS_EX_CLIENTEDGE);
    SendMessageW(S_.qf, EM_SETCUEBANNER, TRUE, (LPARAM)TrW(L"имя, производитель, файл (Ctrl+F)").c_str());
    S_.list = MkList(h, ID_LIST, {{L"Имя", 170}, {L"Отображаемое имя", 270}, {L"Тип", 160}, {L"Тип запуска", 190}, {L"Производитель", 190}, {L"Установлен", 140}, {L"Файл", 440}});
    S_.plist = MkList(h, ID_PLIST, {{L"Пакет", 100}, {L"Исходный INF", 160}, {L"Поставщик", 170}, {L"Класс устройств", 180}, {L"Версия", 170}, {L"Добавлен", 135},
                                    {L"Драйверы", 170}, {L"Состояние", 330}});
    S_.flist = MkList(h, ID_FLIST, {{L"Класс устройств", 260}, {L"Список", 90}, {L"Фильтр-драйвер", 170}, {L"Производитель", 200}, {L"Состояние", 520}});
    S_.legend = MkLegend(h, ID_LEGEND, {{Tone::Blue, L"сторонний"}, {Tone::Orange, L"сторонний, добавлен недавно"}, {Tone::Red, L"файл не найден"},
                                        {Tone::Gray, L"отключено"}, {Tone::Teal, L"изменено WinRepair — можно вернуть"}});
    S_.flegend = MkLegend(h, ID_FLEGEND, {{Tone::Red, L"драйвера нет — диски, тома, ввод (0x7B)"}, {Tone::Orange, L"сторонний фильтр дисков, томов, ввода"},
                                          {Tone::Blue, L"сторонний фильтр"}, {Tone::Teal, L"убран WinRepair — можно вернуть"}});
    S_.dlegend = MkLegend(h, ID_DLEGEND, {{Tone::Red, L"сторонний драйвер назван в дампе синего экрана"}, {Tone::Orange, L"драйвер Microsoft в дампе · последний в журнале загрузки"},
                                          {Tone::Gray, L"отключено"}, {Tone::Teal, L"изменено WinRepair — можно вернуть"}});
    S_.glegend = MkLegend(h, ID_GLEGEND, {{Tone::Orange, L"отключено, а в Windows по умолчанию работает"}, {Tone::Blue, L"тип запуска не как по умолчанию"},
                                          {Tone::Teal, L"изменено WinRepair — можно вернуть"}});
    S_.plegend = MkLegend(h, ID_PLEGEND, {{Tone::Red, L"драйвер пакета назван в дампе синего экрана"}, {Tone::Orange, L"добавлен недавно"}, {Tone::Blue, L"сторонний пакет"},
                                          {Tone::Gray, L"пакет Microsoft"}, {Tone::Teal, L"удалён WinRepair — можно вернуть"}});
    S_.info = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, ID_INFO);
    S_.desc = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP, ID_DESC, WS_EX_CLIENTEDGE);
    S_.bDisable = MkBtn(h, L"Отключить…", ID_DISABLE, Tone::Red);
    S_.bEnable = MkBtn(h, L"Включить / вернуть как было…", ID_ENABLE, Tone::Green);
    S_.bStart = MkBtn(h, L"Тип запуска…", ID_START, Tone::Orange);
    S_.bRecent = MkBtn(h, L"Отключить недавно добавленные…", ID_RECENT, Tone::Red);
    S_.bRevertAll = MkBtn(h, L"Вернуть всё изменённое…", ID_REVERTALL, Tone::Green);
    S_.bFRemove = MkBtn(h, L"Убрать фильтр из класса…", ID_FREMOVE, Tone::Red);
    S_.bFRestore = MkBtn(h, L"Вернуть фильтр…", ID_FRESTORE, Tone::Green);
    S_.bShowFile = MkBtn(h, L"Показать файл", ID_SHOWFILE, Tone::Teal);
    S_.bCsv = MkBtn(h, L"Экспорт CSV…", ID_CSV, Tone::Gray);
    S_.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    S_.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    Layout();
    ShowWindow(h, SW_SHOW);
    UpdateWindow(h);
    Scan();
}

}  // namespace ui

void OpenServicesTool() { ui::OpenServicesToolImpl(); }
void OpenServicesToolBsod() { ui::OpenServicesToolImpl(); ui::ServicesShowBsodTab(); }

}  // namespace wr
