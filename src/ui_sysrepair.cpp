// Окно «Раздел EFI / Пуск и панель задач / Печать / Проверка памяти» (кнопки на вкладках «2 Не загружается», «3 Синий экран и сбои», «4 Windows сбоит»): раздел EFI (место, перенос сторонних файлов в копию, обход 0x800f0922),
// Пуск и панель задач (Проводник, перерегистрация оболочки, кэш Магазина), печать (очередь, сторонние мониторы портов и
// обработчики печати), проверка памяти Windows (запланировать и прочитать результат).
#include "ui_target.h"
#include "modules/sysrepair.h"
#include "core/svc_rules.h"
#include "modules/bcd.h"

#include <shellapi.h>

#include <algorithm>

namespace wr {
namespace ui {

namespace {

enum { ID_TARGET = 7801, ID_TLABEL, ID_CHIP, ID_CAVEAT, ID_TAB, ID_ESPLBL, ID_ESP, ID_L0, ID_L1, ID_L2, ID_L3, ID_G0, ID_G1, ID_G2, ID_G3,
       ID_INFO, ID_DESC, ID_B0, ID_B1, ID_B2, ID_B3, ID_REFRESH, ID_CLOSE };
enum { kEsp = 0, kShell = 1, kPrint = 2, kMem = 3, kTabs = 4 };
const wchar_t* kTabNames[kTabs] = {L"Раздел EFI", L"Пуск и панель задач", L"Печать", L"Проверка памяти"};

struct PRow { int type; int idx; };   // печать: 0 очередь, 1 служба, 2 модуль, 3 принтер

struct State {
    HWND wnd = nullptr, combo = nullptr, tab = nullptr, esp = nullptr, info = nullptr, desc = nullptr, caveat = nullptr;
    HWND list[kTabs] = {}, legend[kTabs] = {}, b[4] = {}, bRefresh = nullptr, bClose = nullptr;
    std::vector<Target> targets;
    TargetBar tb;
    bool pinned = false, job = false;
    std::vector<EspVolume> esps;
    std::vector<EspItem> items;
    long pad = -1;
    bool padOurs = false;
    ShellInfo shell;
    PrintInfo print;
    std::vector<PRow> prows;
    MemDiagInfo mem;
    std::string err, printErr;
    Tone infoTone = Tone::None;
};
State R;

bool EN() { return CurrentLang() == Lang::EN; }
int Tab() { return R.tab ? TabCtrl_GetCurSel(R.tab) : 0; }
Target* CurTarget() {
    int t = (int)SendMessageW(R.combo, CB_GETCURSEL, 0, 0);
    return t >= 0 && t < (int)R.targets.size() ? &R.targets[(size_t)t] : nullptr;
}
const EspVolume* CurEsp() {
    int i = (int)SendMessageW(R.esp, CB_GETCURSEL, 0, 0);
    return i >= 0 && i < (int)R.esps.size() ? &R.esps[(size_t)i] : nullptr;
}
int Sel(int tab) { return ListView_GetNextItem(R.list[tab], -1, LVNI_SELECTED); }
const EspItem* CurItem() { int s = Sel(kEsp); return Tab() == kEsp && s >= 0 && s < (int)R.items.size() ? &R.items[(size_t)s] : nullptr; }
const PrintMod* CurMod() {
    int s = Sel(kPrint);
    if (Tab() != kPrint || s < 0 || s >= (int)R.prows.size() || R.prows[(size_t)s].type != 2) return nullptr;
    return &R.print.mods[(size_t)R.prows[(size_t)s].idx];
}
std::string Sz(unsigned long long b) { return fmtBytes(b, EN()); }

std::string KindText(sysrep::EspKind k) {
    switch (k) {
        case sysrep::EspKind::Windows: return "Windows — не трогать";
        case sysrep::EspKind::OtherOs: return "загрузчик другой ОС — не трогать";
        case sysrep::EspKind::Vendor: return "файлы производителя — можно перенести";
        default: return "прочее — можно перенести";
    }
}
Tone ToneOf(const EspItem& it) {
    if (it.moved) return Tone::Teal;
    if (it.kind == sysrep::EspKind::OtherOs) return Tone::Blue;
    if (sysrep::EspMovable(it.kind)) return Tone::Orange;
    return Tone::None;
}
Tone ToneOfShell(int row) {
    if (!R.shell.usable) return Tone::Gray;
    if (row == 0 && !R.shell.explorer) return Tone::Red;
    if (row == 4 && R.shell.autoRestart == 0) return Tone::Red;
    if (row == 5 && toLowerUtf8(trim(R.shell.shell)) != "explorer.exe" && !R.shell.shell.empty()) return Tone::Red;
    return Tone::None;
}
Tone ToneOf(const PRow& r) {
    const PrintInfo& p = R.print;
    if (r.type == 0) return p.jobs ? Tone::Orange : Tone::None;
    if (r.type == 1) return p.spoolerStart == 4 ? Tone::Red : p.spoolerState == SERVICE_STOPPED ? Tone::Orange : Tone::None;
    if (r.type == 2) {
        const PrintMod& m = p.mods[(size_t)r.idx];
        if (m.disabled) return Tone::Teal;
        if (m.missing) return Tone::Red;
        if (!m.microsoft) return Tone::Blue;
    }
    return Tone::None;
}
Tone ToneOfMem(int i) {
    if (i < 0 || i >= (int)R.mem.rows.size()) return Tone::None;
    int v = R.mem.rows[(size_t)i].verdict;
    return v > 0 ? Tone::Green : v < 0 ? Tone::Red : Tone::None;
}

void SetCell(HWND l, int row, int col, const std::string& s) {
    std::wstring w = WRaw(s);
    if (col == 0) {
        LVITEMW li{};
        li.mask = LVIF_TEXT; li.iItem = row; li.pszText = (LPWSTR)w.c_str();
        ListView_InsertItem(l, &li);
    } else ListView_SetItemText(l, row, col, (LPWSTR)w.c_str());
}

const char* kShellRows[] = {
    "Перезапустить Проводник (панель задач и меню «Пуск»)",
    "Перерегистрировать Пуск, панель задач, центр уведомлений, поиск и Параметры",
    "Перерегистрировать все встроенные приложения (долго: 5–20 минут)",
    "Сбросить кэш Microsoft Store (wsreset)",
    "Перезапуск оболочки после сбоя (AutoRestartShell)",
    "Оболочка входа в систему (Winlogon\\Shell)",
    "Проверить и исправить системные файлы (DISM + SFC)",
};
constexpr int kShellCount = (int)(sizeof(kShellRows) / sizeof(kShellRows[0]));

std::string ShellState(int row) {
    const ShellInfo& s = R.shell;
    if (!s.usable) return Tr("только в работающей Windows");
    switch (row) {
        case 0: return s.explorer ? Tr("Проводник запущен") : Tr("ПРОВОДНИК НЕ ЗАПУЩЕН");
        case 4: return s.autoRestart == 0 ? Tr("ВЫКЛЮЧЕН — после сбоя панель задач не вернётся сама") : Tr("включён");
        case 5: return s.shell.empty() || toLowerUtf8(trim(s.shell)) == "explorer.exe" ? Tr("explorer.exe — в порядке") : Tr("ПОДМЕНЕНА: ") + s.shell;
    }
    return "";
}

void ShowDesc();
void UpdateButtons();

void FillInfo() {
    std::string s;
    Tone t = Tone::Green;
    Target* tg = CurTarget();
    if (!tg) { s = Tr("Windows не выбрана. Подключите диск с Windows и нажмите «Обновить»."); t = Tone::Red; }
    else switch (Tab()) {
        case kEsp: {
            const EspVolume* v = CurEsp();
            if (!v) {
                s = FirmwareMode() == 1 ? Tr("Компьютер загружается в режиме BIOS (Legacy): раздела EFI нет, а загрузчик лежит на диске с Windows — переполнения служебного раздела здесь не бывает.")
                                        : Tr("Раздел EFI не найден (диск с Windows не подключён или раздел повреждён — см. «2 Не загружается»).");
                t = Tone::Gray;
                break;
            }
            int lvl = sysrep::EspSpaceLevel(v->free);
            s = fmt(Tr(v->bios ? "Системный раздел BIOS %s (диск %d%s): всего %s, свободно %s — %s" : "Раздел EFI %s (диск %d%s): всего %s, свободно %s — %s").c_str(), v->root.c_str(), v->disk, v->mine ? Tr(", диск выбранной Windows").c_str() : "",
                    Sz(v->total).c_str(), Sz(v->free).c_str(),
                    Tr(lvl == 2 ? "МАЛО: обновления могут откатываться с ошибкой 0x800f0922" : lvl == 1 ? "на пределе" : "достаточно").c_str());
            s += " · EspPaddingPercent: " + (R.pad < 0 ? Tr("не задан") : std::to_string(R.pad) + (R.padOurs ? Tr(" (задан WinRepair)") : std::string()));
            t = lvl == 2 ? Tone::Red : lvl == 1 ? Tone::Orange : Tone::Green;
            break;
        }
        case kShell:
            if (!R.shell.usable) { s = Tr("Эти исправления работают только в работающей Windows: запустите WinRepair в ней (не из WinPE)."); t = Tone::Gray; }
            else {
                bool bad = ToneOfShell(0) == Tone::Red || ToneOfShell(4) == Tone::Red || ToneOfShell(5) == Tone::Red;
                s = bad ? Tr("Найдены неполадки оболочки — они отмечены красным.") : Tr("Оболочка запущена. Если не открываются Пуск, поиск или Параметры — по порядку: перезапуск Проводника, перерегистрация, DISM + SFC.");
                t = bad ? Tone::Red : Tone::Green;
            }
            break;
        case kPrint: {
            const PrintInfo& p = R.print;
            if (!R.printErr.empty()) { s = R.printErr; t = Tone::Red; break; }
            size_t third = 0, miss = 0, off = 0;
            for (const auto& m : p.mods) { if (m.disabled) ++off; else { if (!m.microsoft) ++third; if (m.missing) ++miss; } }
            s = fmt(Tr("Заданий в очереди: %zu (%s) · сторонних модулей печати: %zu, без файла: %zu, отключено WinRepair: %zu · принтеров: %zu").c_str(), p.jobs, Sz(p.jobBytes).c_str(),
                    third, miss, off, p.printers.size());
            t = miss || p.spoolerStart == 4 ? Tone::Red : p.jobs || third ? Tone::Orange : Tone::Green;
            break;
        }
        case kMem: {
            const MemDiagInfo& m = R.mem;
            int fail = 0;
            for (const auto& r : m.rows) if (r.verdict < 0) ++fail;
            const EspVolume* v = CurEsp();
            s = m.rows.empty() ? Tr("Результатов проверки памяти в журнале нет") : fmt(Tr("Результатов в журнале: %zu, с ошибками: %d, последний — %s").c_str(), m.rows.size(), fail, m.rows[0].time.c_str());
            if (v) s += " · " + (m.memtest ? Tr("memtest.efi есть на разделе EFI") : Tr("memtest.efi НЕ НАЙДЕН на разделе EFI"));
            t = fail ? Tone::Red : (v && !m.memtest) ? Tone::Orange : m.rows.empty() ? Tone::Gray : Tone::Green;
            break;
        }
    }
    R.infoTone = t;
    SetWindowTextW(R.info, WRaw(s).c_str());
    InvalidateRect(R.info, nullptr, TRUE);
}

void Fill() {
    int tab = Tab();
    for (int i = 0; i < kTabs; ++i) { ShowWindow(R.list[i], i == tab ? SW_SHOW : SW_HIDE); ShowWindow(R.legend[i], i == tab ? SW_SHOW : SW_HIDE); }
    ShowWindow(GetDlgItem(R.wnd, ID_ESPLBL), tab == kEsp || tab == kMem ? SW_SHOW : SW_HIDE);
    ShowWindow(R.esp, tab == kEsp || tab == kMem ? SW_SHOW : SW_HIDE);
    // подписи и цвета кнопок своей вкладки
    struct B { const wchar_t* text; Tone tone; };
    B bs[kTabs][4] = {
        {{L"Перенести в копию…", Tone::Orange}, {L"Вернуть из копии…", Tone::Green}, {R.padOurs ? L"Вернуть EspPaddingPercent как было…" : L"Разрешить обновление при малом месте…", R.padOurs ? Tone::Green : Tone::Orange},
         {L"Открыть раздел EFI", Tone::Teal}},
        {{L"Выполнить…", Tone::Orange}, {nullptr, Tone::None}, {nullptr, Tone::None}, {nullptr, Tone::None}},
        {{L"Очистить очередь печати…", Tone::Orange}, {L"Отключить модуль…", Tone::Red}, {L"Вернуть модуль…", Tone::Green}, {L"Перезапустить службу печати", Tone::Orange}},
        {{L"Запланировать проверку памяти…", Tone::Orange}, {L"Отменить запланированную", Tone::Gray}, {L"Перезагрузить сейчас…", Tone::Red}, {nullptr, Tone::None}},
    };
    for (int i = 0; i < 4; ++i) {
        const B& x = bs[tab][i];
        ShowWindow(R.b[i], x.text ? SW_SHOW : SW_HIDE);
        if (!x.text) continue;
        SetWindowTextW(R.b[i], TrW(x.text).c_str());
        SetPropW(R.b[i], L"WRTone", (HANDLE)(INT_PTR)((int)x.tone + 1));
        InvalidateRect(R.b[i], nullptr, TRUE);
    }
    HWND l = R.list[tab];
    int keep = std::max(0, Sel(tab));
    SendMessageW(l, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(l);
    if (tab == kEsp) {
        if (R.items.empty()) {   // пояснение прямо в списке, чтобы вкладка не выглядела пустой
            const EspVolume* v = CurEsp();
            SetCell(l, 0, 0, v ? Tr("(раздел пуст или не читается)") : FirmwareMode() == 1 ? Tr("(раздела EFI нет: загрузка в режиме BIOS)") : Tr("(раздел EFI не найден)"));
            SetCell(l, 0, 2, Tr("подробности — в описании ниже"));
        }
        for (size_t i = 0; i < R.items.size(); ++i) {
            const EspItem& it = R.items[i];
            int r = (int)i;
            SetCell(l, r, 0, it.rel + (it.dir ? "\\" : ""));
            SetCell(l, r, 1, Sz(it.size));
            SetCell(l, r, 2, Tr(KindText(it.kind)));
            SetCell(l, r, 3, it.moved ? Tr("перенесено WinRepair ") + (it.movedAt ? FileTimeStr(it.movedAt) : std::string()) + Tr(" — можно вернуть") : std::string("—"));
        }
    } else if (tab == kShell) {
        for (int i = 0; i < kShellCount; ++i) { SetCell(l, i, 0, Tr(kShellRows[i])); SetCell(l, i, 1, ShellState(i)); }
    } else if (tab == kPrint) {
        R.prows.clear();
        const PrintInfo& p = R.print;
        auto row = [&](int type, int idx, const std::string& a, const std::string& b, const std::string& c, const std::string& d, const std::string& e) {
            int r = (int)R.prows.size();
            R.prows.push_back({type, idx});
            SetCell(l, r, 0, a); SetCell(l, r, 1, b); SetCell(l, r, 2, c); SetCell(l, r, 3, d); SetCell(l, r, 4, e);
        };
        row(0, 0, Tr("Очередь печати"), p.spoolDir, "", "", p.jobs ? fmt(Tr("заданий: %zu (%s) — если печать зависла, очистите очередь").c_str(), p.jobs, Sz(p.jobBytes).c_str()) : Tr("пусто"));
        std::string st = svc::StartText(p.spoolerStart, false, false);
        std::string run = p.spoolerState == SERVICE_RUNNING ? Tr("работает") : p.spoolerState == SERVICE_STOPPED ? Tr("ОСТАНОВЛЕНА") : std::string();
        row(1, 0, Tr("Служба печати"), "Spooler", "spoolsv.exe", "", Tr(st) + (run.empty() ? "" : " · " + run) + (p.spoolerStart == 4 ? Tr(" — печать не работает; включите на «Службы и драйверы»") : ""));
        std::vector<int> idx;
        for (size_t i = 0; i < p.mods.size(); ++i) idx.push_back((int)i);
        auto rank = [&](const PrintMod& m) { return m.missing && !m.disabled ? 0 : m.disabled ? 1 : !m.microsoft ? 2 : 3; };
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return rank(p.mods[(size_t)a]) < rank(p.mods[(size_t)b]); });
        for (int i : idx) {
            const PrintMod& m = p.mods[(size_t)i];
            std::string state = m.disabled ? Tr("отключён WinRepair — можно вернуть") : m.missing ? Tr("ФАЙЛ НЕ НАЙДЕН — служба печати может падать") : m.microsoft ? Tr("Microsoft") : Tr("сторонний");
            if (!m.printers.empty()) state += fmt(Tr(" · принтеров: %zu").c_str(), m.printers.size());
            row(2, i, Tr(m.kind == "monitor" ? "Монитор порта" : "Обработчик печати") + (m.env.empty() ? "" : " (" + m.env + ")"), m.name, m.dll, m.company.empty() ? "—" : m.company, state);
        }
        for (size_t i = 0; i < p.printers.size(); ++i) {
            const PrintPrinter& x = p.printers[i];
            row(3, (int)i, Tr("Принтер"), x.name, x.driver, x.port, Tr("обработчик: ") + (x.processor.empty() ? "—" : x.processor));
        }
    } else {
        for (size_t i = 0; i < R.mem.rows.size(); ++i) {
            const MemDiagRow& m = R.mem.rows[i];
            SetCell(l, (int)i, 0, m.time);
            SetCell(l, (int)i, 1, m.verdict > 0 ? Tr("ошибок нет") : m.verdict < 0 ? Tr("НАЙДЕНЫ ОШИБКИ ПАМЯТИ") : fmt(Tr("событие %u").c_str(), m.id));
            SetCell(l, (int)i, 2, m.message);
        }
    }
    SendMessageW(l, WM_SETREDRAW, TRUE, 0);
    int n = ListView_GetItemCount(l);
    if (n > 0) { int s = std::min(keep, n - 1); ListView_SetItemState(l, s, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(l, s, FALSE); }
    InvalidateRect(l, nullptr, TRUE);
    FillInfo();
    ShowDesc();
}

void ScanEsp() {
    R.items.clear();
    R.pad = -1;
    R.padOurs = false;
    Target* t = CurTarget();
    if (!t) return;
    if (const EspVolume* v = CurEsp()) EspScan(*t, *v, R.items);
    std::string e;
    EspPaddingRead(*t, R.pad, R.padOurs, e);
    R.mem = MemDiagScan(*t, CurEsp());
}

void Scan() {
    R.err.clear();
    R.printErr.clear();
    Target* t = CurTarget();
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    R.esps.clear();
    SendMessageW(R.esp, CB_RESETCONTENT, 0, 0);
    R.shell = ShellInfo();
    R.print = PrintInfo();
    R.mem = MemDiagInfo();
    if (t) {
        CrashStep("Раздел EFI: поиск");
        R.esps = EspFind(*t);
        if (R.esps.empty()) {   // для разбора: что нашлось вместо раздела EFI
            std::string found;
            for (const auto& b : FindBcdStores()) found += (found.empty() ? "" : "; ") + (b.path.empty() ? std::string("(по умолчанию)") : b.path);
            int fw = FirmwareMode();
            Logger::I().log(Lvl::Info, std::string("Раздел EFI: служебный раздел загрузки не найден; режим загрузки ") + (fw == 2 ? "UEFI" : fw == 1 ? "BIOS" : "неизвестен") +
                                           "; хранилища BCD: " + (found.empty() ? "нет" : found));
        }
        for (const auto& v : R.esps)
            SendMessageW(R.esp, CB_ADDSTRING, 0, (LPARAM)WRaw(v.root + "  " + (v.bios ? Tr("системный раздел BIOS, ") : std::string()) + fmt(Tr("диск %d").c_str(), v.disk) + (v.mine ? Tr(" — диск выбранной Windows") : std::string()) + " · " +
                                                            Tr("свободно ") + Sz(v.free) + Tr(" из ") + Sz(v.total)).c_str());
        SendMessageW(R.esp, CB_SETCURSEL, 0, 0);
        CrashStep("Раздел EFI, Пуск, печать: чтение");
        ScanEsp();
        R.shell = ShellScan(*t);
        std::string e;
        if (!PrintScan(*t, R.print, e)) R.printErr = e;
        CrashStep(nullptr);
    }
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
    Fill();
}

void ShowDesc() {
    std::string t;
    Target* tg = CurTarget();
    int s = Sel(Tab());
    switch (Tab()) {
        case kEsp: {
            const EspItem* it = CurItem();
            t = Tr("Раздел EFI — маленький служебный раздел (обычно 100–300 МБ) с загрузчиком Windows. Когда он переполнен файлами производителя (обновления BIOS, диагностика) или старыми загрузчиками, обновление Windows откатывается с ошибкой 0x800f0922 на 35–36 % («Отмена изменений»).") + "\r\n";
            t += Tr("На компьютерах с загрузкой BIOS (Legacy) его роль играет раздел «Зарезервировано системой» (папка Boot); если его нет, загрузчик лежит на диске с Windows.") + "\r\n\r\n";
            if (!CurEsp()) t += Tr(FirmwareMode() == 1 ? "Этот компьютер загружается в режиме BIOS, и отдельного служебного раздела не найдено: загрузчик на диске с Windows. Эта вкладка здесь не нужна; при ошибке 0x800f0922 проверьте свободное место на диске C: и раздел восстановления («2 Не загружается» → WinRE)."
                                                       : "Раздел EFI не найден. Проверьте разметку диска на вкладке «2 Не загружается» (GPT/ESP и BCD).") + "\r\n\r\n";
            if (it) {
                t += it->rel + " — " + Sz(it->size) + " — " + Tr(KindText(it->kind)) + "\r\n";
                if (it->moved) t += Tr("Перенесено WinRepair. Копия: ") + it->backupDir + "\r\n" + Tr("«Вернуть из копии…» положит его на место.");
                else if (it->kind == sysrep::EspKind::Windows) t += Tr("Загрузчик и среда восстановления Windows — WinRepair их не переносит.");
                else if (it->kind == sysrep::EspKind::OtherOs) t += Tr("Загрузчик другой системы (Linux и т. п.). Если он перенесён, та система перестанет загружаться — WinRepair его не трогает.");
                else t += Tr("Можно перенести в копию на диск Windows и вернуть в любой момент. Программы производителя (обновление BIOS, диагностика) могут не найти перенесённые файлы — тогда верните их.");
            }
            t += "\r\n\r\n" + Tr("«Разрешить обновление при малом месте…» — обходной путь Microsoft: EspPaddingPercent = 0 в разделе Bfsvc реестра этой Windows. Обновления Windows с 26 мая 2026 года исправляют это сами; кнопка возвращает прежнее значение.");
            break;
        }
        case kShell: {
            static const char* d[] = {
                "Завершает explorer.exe — Windows сама запускает его снова (если включён AutoRestartShell). Помогает, когда не открывается «Пуск», пропала или зависла панель задач, не работает поиск. Открытые окна Проводника закроются.",
                "Заново регистрирует пакеты меню «Пуск» (StartMenuExperienceHost), панели задач и центра уведомлений (ShellExperienceHost, Client.CBS), поиска и «Параметров» для текущего пользователя (Add-AppxPackage -Register). Решение Microsoft, когда «Пуск» или «Параметры» не открываются после обновления. Данные не теряются.",
                "То же для всех встроенных приложений (Фотографии, Калькулятор, Магазин и др.). Нужно, если не запускаются сразу многие приложения. Занимает 5–20 минут; ошибки отдельных пакетов — обычное дело.",
                "Сбрасывает кэш Microsoft Store (wsreset). Помогает, когда Магазин не открывается, не скачивает или приложения не обновляются.",
                "Если AutoRestartShell выключен, после сбоя Проводника панель задач и рабочий стол не появятся сами. «Выполнить…» включит его.",
                "Должно быть explorer.exe. Подменённая оболочка — частый след вирусов: исправляется в «Мастере исправлений после заражений» (сброс Winlogon). «Выполнить…» откроет мастер.",
                "Если перерегистрация не помогла — повреждены системные файлы. «Выполнить…» запустит DISM /RestoreHealth и SFC (нужен интернет или источник).",
            };
            if (s >= 0 && s < kShellCount) t = Tr(kShellRows[s]) + "\r\n" + ShellState(s) + "\r\n\r\n" + Tr(d[s]);
            if (!R.shell.usable) t += "\r\n\r\n" + Tr("Эти исправления работают только в работающей Windows: запустите WinRepair в ней (не из WinPE).");
            else t += "\r\n\r\n" + Tr("Действия выполняются для пользователя, от имени которого запущен WinRepair.");
            break;
        }
        case kPrint: {
            if (s >= 0 && s < (int)R.prows.size()) {
                const PRow& r = R.prows[(size_t)s];
                const PrintInfo& p = R.print;
                if (r.type == 0) t = Tr("Очередь печати: ") + p.spoolDir + "\r\n" + fmt(Tr("Файлов заданий: %zu (%s).").c_str(), p.jobs, Sz(p.jobBytes).c_str()) + "\r\n\r\n" +
                                     Tr("Зависшее задание блокирует всю печать. «Очистить очередь печати…» останавливает службу печати, удаляет файлы заданий (они будут потеряны) и запускает службу снова.");
                else if (r.type == 1) t = Tr("Служба печати (Spooler). Тип запуска по умолчанию — «Авто». Если служба падает сразу после запуска — почти всегда виноват сторонний монитор порта или обработчик печати (ниже, синие и красные).");
                else if (r.type == 2) {
                    const PrintMod& m = p.mods[(size_t)r.idx];
                    t = Tr(m.kind == "monitor" ? "Монитор порта: " : "Обработчик печати: ") + m.name + (m.env.empty() ? "" : " (" + m.env + ")") + "\r\n" + Tr("Файл: ") + (m.file.empty() ? "—" : m.file) +
                        (m.missing ? Tr("  (НЕ НАЙДЕН)") : "") + "\r\n" + Tr("Производитель: ") + (m.company.empty() ? "—" : m.company) + "\r\n";
                    if (!m.printers.empty()) {
                        t += Tr("Принтеры: ");
                        for (size_t i = 0; i < m.printers.size(); ++i) t += (i ? ", " : "") + m.printers[i];
                        t += "\r\n";
                    }
                    t += "\r\n";
                    if (m.disabled) t += Tr("Отключён WinRepair (ключ перенесён в Control\\Print\\WRDisabled). «Вернуть модуль…» вернёт его и прежний обработчик принтеров.");
                    else if (m.microsoft) t += Tr("Модуль Microsoft — WinRepair его не отключает.");
                    else t += Tr("Сторонний модуль загружается в службу печати; если он неисправен или его файла нет, служба печати падает и печать не работает. «Отключить модуль…» перенесёт его ключ в копию, а принтеры с этим обработчиком переключит на стандартный winprint. Вернуть можно в любой момент.");
                } else {
                    const PrintPrinter& x = p.printers[(size_t)r.idx];
                    t = Tr("Принтер: ") + x.name + "\r\n" + Tr("Драйвер: ") + x.driver + "\r\n" + Tr("Порт: ") + x.port + "\r\n" + Tr("Обработчик печати: ") + x.processor;
                }
            }
            if (tg && !tg->online) t += "\r\n\r\n" + Tr("Офлайн-Windows: изменения подействуют при её следующей загрузке.");
            break;
        }
        case kMem: {
            t = Tr("Проверка памяти Windows (memtest) запускается при следующей загрузке вместо Windows, идёт 10–30 минут, затем загружается Windows и пишет результат в журнал System (события 1201 — ошибок нет, 1202 — найдены ошибки). Результат появится здесь после входа в Windows.") + "\r\n" +
                Tr("Во время проверки F1 открывает параметры: «Расширенный» набор тестов находит больше неисправностей, но идёт дольше.") + "\r\n\r\n";
            if (s >= 0 && s < (int)R.mem.rows.size()) t += R.mem.rows[(size_t)s].time + " — " + R.mem.rows[(size_t)s].message + "\r\n\r\n";
            int fail = 0;
            for (const auto& r : R.mem.rows) if (r.verdict < 0) ++fail;
            if (fail) t += Tr("НАЙДЕНЫ ОШИБКИ ПАМЯТИ: синие экраны и порча файлов — из-за неё. Проверьте модули по одному (вынимая остальные) и замените неисправный; до этого DISM, SFC и переустановка Windows не помогут.") + "\r\n";
            if (!R.mem.err.empty() && R.mem.rows.empty()) t += Tr("Журнал не прочитан: ") + R.mem.err + "\r\n";
            if (tg && !tg->online) t += Tr("Офлайн-Windows: проверка запланирована в хранилище загрузки выбранного раздела EFI; перезагрузите компьютер с диска Windows (не с флешки).");
            break;
        }
    }
    SetWindowTextW(R.desc, WRaw(t).c_str());
    InvalidateRect(R.desc, nullptr, TRUE);
    UpdateButtons();
}

void UpdateButtons() {
    Target* t = CurTarget();
    int tab = Tab();
    bool online = t && t->online && !GetEnv().isWinPE;
    if (tab == kEsp) {
        const EspItem* it = CurItem();
        EnableWindow(R.b[0], it && !it->moved && sysrep::EspMovable(it->kind));
        EnableWindow(R.b[1], it && it->moved);
        EnableWindow(R.b[2], t != nullptr);
        EnableWindow(R.b[3], CurEsp() != nullptr);
    } else if (tab == kShell) {
        int s = Sel(kShell);
        EnableWindow(R.b[0], s >= 0 && (R.shell.usable || s == 5 || s == 6));
    } else if (tab == kPrint) {
        const PrintMod* m = CurMod();
        EnableWindow(R.b[0], t != nullptr && R.printErr.empty());
        EnableWindow(R.b[1], m && !m->disabled && !m->microsoft);
        EnableWindow(R.b[2], m && m->disabled);
        EnableWindow(R.b[3], online);
    } else {
        EnableWindow(R.b[0], t != nullptr && (online || CurEsp()));
        EnableWindow(R.b[1], t != nullptr && (online || CurEsp()));
        EnableWindow(R.b[2], online || GetEnv().isWinPE);
    }
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(R.wnd, TrW(L"Дождитесь завершения текущей операции.").c_str(), TrW(L"Занято").c_str(), MB_OK | MB_ICONINFORMATION);
    return true;
}
bool Ask(const std::string& m, UINT icon) { return MessageBoxW(R.wnd, WRaw(m).c_str(), TrW(kTabNames[Tab()]).c_str(), MB_YESNO | icon | MB_DEFBUTTON2) == IDYES; }
void Info(const std::string& m, UINT icon) { MessageBoxW(R.wnd, WRaw(m).c_str(), TrW(kTabNames[Tab()]).c_str(), MB_OK | icon); }
void Job(const std::string& name, const std::string& title, std::function<void(Ctx&)> fn) {
    Target* t = CurTarget();
    if (!t) return;
    R.job = true;
    UiStartJob(name, title, fn, t);
}

// ---- действия ----
void EspMoveAct() {
    Target* t = CurTarget();
    const EspVolume* v = CurEsp();
    const EspItem* it = CurItem();
    if (!t || !v || !it || Busy()) return;
    EspItem c = *it;
    EspVolume vv = *v;
    if (!Ask(Tr("Раздел EFI ") + vv.root + "\r\n" + c.rel + " — " + Sz(c.size) + "\r\n\r\n" + Tr("Перенести в копию? Файлы будут скопированы в ") + EspBackupRoot(*t) +
                 Tr(", проверены по размеру и только потом удалены с раздела EFI. Вернуть можно кнопкой «Вернуть из копии…».") + "\r\n\r\n" +
                 Tr("Программы производителя (обновление BIOS, диагностика) могут не найти перенесённые файлы — тогда верните их."), MB_ICONWARNING)) return;
    std::string e;
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok = EspMove(*t, vv, c, e);
    if (!ok) Info(e, MB_ICONERROR);
    else Logger::I().log(Lvl::Ok, "Раздел EFI: перенесено в копию " + c.rel);
    Scan();
}

void EspRestoreAct() {
    const EspVolume* v = CurEsp();
    const EspItem* it = CurItem();
    if (!v || !it || Busy()) return;
    EspItem c = *it;
    EspVolume vv = *v;
    if (!Ask(Tr("Вернуть ") + c.rel + " (" + Sz(c.size) + Tr(") из копии ") + c.backupDir + Tr(" на раздел EFI ") + vv.root + "?", MB_ICONQUESTION)) return;
    if (vv.free < c.size + (1u << 20)) { Info(fmt(Tr("На разделе EFI свободно %s, нужно %s — сначала освободите место.").c_str(), Sz(vv.free).c_str(), Sz(c.size).c_str()), MB_ICONWARNING); return; }
    std::string e;
    if (!EspRestore(vv, c, e)) Info(e, MB_ICONERROR);
    Scan();
}

void EspPadAct() {
    Target* t = CurTarget();
    if (!t || Busy()) return;
    bool enable = !R.padOurs;
    std::string m = Tr("Целевая Windows: ") + t->label + "\r\n\r\n";
    if (enable) m += Tr("Обходной путь Microsoft для ошибки 0x800f0922 при малом месте на разделе EFI: записать EspPaddingPercent = 0 (раздел реестра SYSTEM\\…\\Control\\Bfsvc). После перезагрузки повторите установку обновления.") + "\r\n" + Tr("Прежнее значение сохраняется; этой же кнопкой его можно вернуть.");
    else m += Tr("Вернуть EspPaddingPercent как было до WinRepair?");
    if (!Ask(m, MB_ICONQUESTION)) return;
    std::string e;
    if (!EspPaddingSet(*t, enable, e)) Info(e, MB_ICONERROR);
    Scan();
}

void ShellAct() {
    int s = Sel(kShell);
    Target* t = CurTarget();
    if (s < 0 || !t || Busy()) return;
    switch (s) {
        case 0:
            if (!Ask(Tr("Перезапустить Проводник? Панель задач на несколько секунд исчезнет, открытые окна Проводника закроются."), MB_ICONQUESTION)) return;
            Job("shell-explorer", "Перезапуск Проводника", [](Ctx& c) { ShellRestartExplorer(c); });
            break;
        case 1:
        case 2:
            if (!Ask(Tr(s == 1 ? "Перерегистрировать Пуск, панель задач, центр уведомлений, поиск и «Параметры» для текущего пользователя?"
                               : "Перерегистрировать ВСЕ встроенные приложения для текущего пользователя? Это займёт 5–20 минут.") + "\r\n" +
                         Tr("Данные и настройки не теряются. После завершения перезапустите Проводник или войдите в Windows заново."), MB_ICONQUESTION)) return;
            Job("shell-reregister", s == 1 ? "Перерегистрация оболочки" : "Перерегистрация всех встроенных приложений", [s](Ctx& c) { ShellReregister(c, s == 2); });
            break;
        case 3:
            if (!Ask(Tr("Сбросить кэш Microsoft Store (wsreset)? Магазин откроется после сброса."), MB_ICONQUESTION)) return;
            Job("shell-wsreset", "Сброс кэша Магазина", [](Ctx& c) { ShellStoreReset(c); });
            break;
        case 4: {
            if (R.shell.autoRestart != 0) { Info(Tr("AutoRestartShell уже включён."), MB_ICONINFORMATION); return; }
            if (!Ask(Tr("Включить перезапуск оболочки после сбоя (AutoRestartShell = 1)?"), MB_ICONQUESTION)) return;
            std::string e;
            if (!ShellFixAutoRestart(e)) Info(e, MB_ICONERROR);
            Scan();
            break;
        }
        case 5: OpenFixWizard(); break;
        case 6: UiSelectTarget(*t); UiRunModule("repair"); break;
    }
}

void PrintClearAct() {
    Target* t = CurTarget();
    if (!t || Busy()) return;
    if (!Ask(Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + fmt(Tr("Очистить очередь печати? Файлы заданий (%zu) будут удалены — эти документы придётся отправить на печать заново.").c_str(), R.print.jobs) +
                 (t->online ? "\r\n" + Tr("Служба печати будет остановлена и запущена снова.") : std::string()), MB_ICONQUESTION)) return;
    Job("print-clear", "Очистка очереди печати", [](Ctx& c) { std::string e; if (!PrintClearQueue(c, e)) c.error(e); });
}

void PrintModAct(bool disable) {
    const PrintMod* m = CurMod();
    Target* t = CurTarget();
    if (!m || !t || Busy()) return;
    PrintMod c = *m;
    std::string what = Tr(c.kind == "monitor" ? "монитор порта " : "обработчик печати ") + c.name + (c.dll.empty() ? "" : " (" + c.dll + ")");
    std::string msg = Tr("Целевая Windows: ") + t->label + "\r\n\r\n" + (disable ? Tr("Отключить ") : Tr("Вернуть ")) + what + "?\r\n";
    if (!c.printers.empty()) {
        msg += disable ? Tr("Принтеры с этим обработчиком будут переключены на стандартный winprint: ") : Tr("Принтерам вернётся прежний обработчик: ");
        for (size_t i = 0; i < c.printers.size(); ++i) msg += (i ? ", " : "") + c.printers[i];
        msg += "\r\n";
    }
    if (disable) msg += Tr("Ключ модуля сохраняется в копии (Control\\Print\\WRDisabled) — «Вернуть модуль…» вернёт всё как было.") + "\r\n";
    if (t->online) msg += Tr("Служба печати будет перезапущена.");
    if (!Ask(msg, disable ? MB_ICONWARNING : MB_ICONQUESTION)) return;
    Job(disable ? "print-mod-off" : "print-mod-on", std::string(disable ? "Отключение " : "Возврат ") + (c.kind == "monitor" ? "монитора порта " : "обработчика печати ") + c.name,
        [c, disable](Ctx& x) { std::string e; if (!PrintModToggle(x, c, disable, e)) x.error(e); });
}

void PrintRestartAct() {
    if (Busy()) return;
    Job("print-restart", "Перезапуск службы печати", [](Ctx& c) { std::string e; if (!PrintRestartSpooler(c, e)) c.error(e); });
}

void MemScheduleAct() {
    Target* t = CurTarget();
    if (!t || Busy()) return;
    const EspVolume* v = CurEsp();
    bool online = t->online && !GetEnv().isWinPE;
    if (!online && v && !R.mem.memtest && !Ask(Tr("На выбранном разделе EFI нет memtest.efi — проверка памяти может не запуститься. Всё равно запланировать?"), MB_ICONWARNING)) return;
    std::string m = Tr("Запланировать проверку памяти Windows на ОДНУ следующую загрузку?") + "\r\n" +
                    (online ? Tr("Перезагрузите компьютер, когда будете готовы: проверка идёт 10–30 минут, затем загрузится Windows.")
                            : Tr("Хранилище загрузки: ") + (v ? v->store : std::string("—")) + "\r\n" + Tr("Перезагрузите компьютер с диска Windows (не с флешки)."));
    if (!Ask(m, MB_ICONQUESTION)) return;
    std::string e;
    if (!MemDiagSchedule(*t, online ? nullptr : v, e)) { Info(e, MB_ICONERROR); return; }
    Logger::I().log(Lvl::Ok, "Проверка памяти Windows запланирована на следующую загрузку");
    if (online && Ask(Tr("Проверка памяти запланирована. Перезагрузить компьютер сейчас?"), MB_ICONQUESTION))
        ShellExecuteW(nullptr, L"open", WRaw(SysTool("shutdown.exe")).c_str(), L"/r /t 5", nullptr, SW_HIDE);
    else Info(Tr("Проверка памяти запланирована на следующую загрузку."), MB_ICONINFORMATION);
}

void MemCancelAct() {
    Target* t = CurTarget();
    if (!t || Busy()) return;
    bool online = t->online && !GetEnv().isWinPE;
    std::string e;
    if (!MemDiagCancel(*t, online ? nullptr : CurEsp(), e)) Info(e, MB_ICONERROR);
    else Info(Tr("Разовая загрузка отменена: следующая загрузка — как обычно."), MB_ICONINFORMATION);
}

void RebootAct() {
    if (!Ask(Tr("Перезагрузить компьютер сейчас? Сохраните открытые документы."), MB_ICONWARNING)) return;
    if (GetEnv().isWinPE) ShellExecuteW(nullptr, L"open", WRaw(SysTool("wpeutil.exe")).c_str(), L"reboot", nullptr, SW_HIDE);
    else ShellExecuteW(nullptr, L"open", WRaw(SysTool("shutdown.exe")).c_str(), L"/r /t 5", nullptr, SW_HIDE);
}

void Button(int i) {
    switch (Tab()) {
        case kEsp: if (i == 0) EspMoveAct(); else if (i == 1) EspRestoreAct(); else if (i == 2) EspPadAct(); else if (const EspVolume* v = CurEsp()) { std::string r = v->root; OpenOfflineExplorerAt(r); } break;
        case kShell: if (i == 0) ShellAct(); break;
        case kPrint: if (i == 0) PrintClearAct(); else if (i == 1) PrintModAct(true); else if (i == 2) PrintModAct(false); else PrintRestartAct(); break;
        case kMem: if (i == 0) MemScheduleAct(); else if (i == 1) MemCancelAct(); else if (i == 2) RebootAct(); break;
    }
}

void Layout() {
    RECT rc;
    GetClientRect(R.wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8), y = m, bh = S(32);
    Place(R.caveat, m, y, W_ - 2 * m, S(40));
    y += S(46);
    y = PlaceTargetBar(R.tb, m, y, W_ - 2 * m) + S(8);
    Place(R.tab, m, y, W_ - 2 * m, S(30));
    y += S(36);
    Place(GetDlgItem(R.wnd, ID_ESPLBL), m, y + S(4), S(90), S(20));
    Place(R.esp, m + S(94), y, std::min(S(640), W_ - 2 * m - S(94)), S(300));
    y += S(34);
    int descH = S(130), infoH = S(22), legH = S(18);
    int listH = std::max(S(140), H - m - bh - S(8) - y - legH - S(4) - infoH - S(6) - descH - S(6));
    for (int i = 0; i < kTabs; ++i) { Place(R.list[i], m, y, W_ - 2 * m, listH); }
    y += listH + S(4);
    for (int i = 0; i < kTabs; ++i) Place(R.legend[i], m, y, W_ - 2 * m, legH);
    y += legH + S(4);
    Place(R.info, m, y, W_ - 2 * m, infoH);
    y += infoH + S(6);
    Place(R.desc, m, y, W_ - 2 * m, descH);
    y = H - m - bh;
    int bw = (W_ - 2 * m - 5 * S(6) - 2 * S(120)) / 4;
    for (int i = 0; i < 4; ++i) Place(R.b[i], m + i * (bw + S(6)), y, bw, bh);
    Place(R.bRefresh, W_ - m - 2 * S(120) - S(6), y, S(120), bh);
    Place(R.bClose, W_ - m - S(120), y, S(120), bh);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (R.bClose) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1000); mm->ptMinTrackSize.y = S(680); return 0; }
        case WM_PAINT: PaintTargetBar(h, R.tb); return 0;
        case WM_MEASUREITEM: if (TargetBarMeasure(lp)) return TRUE; break;
        case WM_DRAWITEM: if (TargetBarDraw(R.tb, lp)) return TRUE; break;
        case WM_CONTEXTMENU:
            for (int i = 0; i < kTabs; ++i)
                if ((HWND)wp == R.list[i]) return ListContextMenu(h, R.list[i], lp, {ID_B0, ID_B1, ID_B2, ID_B3, 0, ID_REFRESH});
            return 0;
        case WM_CTLCOLORSTATIC:
            if (HBRUSH b = TargetBarColor(R.tb, (HDC)wp, (HWND)lp)) return (LRESULT)b;
            if ((HWND)lp == R.desc) {
                Tone t = Tone::None;
                int s = Sel(Tab());
                if (Tab() == kEsp) { if (const EspItem* it = CurItem()) t = ToneOf(*it); }
                else if (Tab() == kShell) t = ToneOfShell(s);
                else if (Tab() == kPrint) { if (s >= 0 && s < (int)R.prows.size()) t = ToneOf(R.prows[(size_t)s]); }
                else t = ToneOfMem(s);
                return (LRESULT)DescColor((HDC)wp, t);
            }
            if ((HWND)lp == R.info) {
                SetBkColor((HDC)wp, ToneFill(R.infoTone, 18));
                SetTextColor((HDC)wp, theme::Mix(ToneColor(R.infoTone), RGB(0, 0, 0), 35));
                return (LRESULT)ToneBrush(R.infoTone, 18);
            }
            if ((HWND)lp == R.caveat) {
                static HBRUSH yb = CreateSolidBrush(RGB(255, 247, 214));
                SetBkColor((HDC)wp, RGB(255, 247, 214));
                SetTextColor((HDC)wp, RGB(110, 70, 0));
                return (LRESULT)yb;
            }
            break;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_TARGET && code == CBN_SELCHANGE) { UpdateTargetChip(R.tb); Scan(); }
            else if (id == ID_ESP && code == CBN_SELCHANGE) { ScanEsp(); Fill(); }
            else if (id >= ID_B0 && id <= ID_B3) Button(id - ID_B0);
            else if (id == ID_REFRESH) { R.targets = FillTargetCombo(R.combo, false); UpdateTargetChip(R.tb); Scan(); }
            else if (id == ID_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == R.tab && nh->code == TCN_SELCHANGE) { Fill(); return 0; }
            for (int i = 0; i < kTabs; ++i) {
                if (nh->hwndFrom != R.list[i]) continue;
                if (nh->code == LVN_ITEMCHANGED) ShowDesc();
                else if (nh->code == NM_DBLCLK && IsWindowEnabled(R.b[0]) && i == kShell) Button(0);
                else if (nh->code == LVN_KEYDOWN && ((NMLVKEYDOWN*)lp)->wVKey == VK_F5) SendMessageW(h, WM_COMMAND, ID_REFRESH, 0);
                else if (nh->code == NM_CUSTOMDRAW) {
                    if (i == kEsp) return ListToneDraw(lp, [](int r) { return r >= 0 && r < (int)R.items.size() ? ToneOf(R.items[(size_t)r]) : Tone::None; }, 2, true);
                    if (i == kShell) return ListToneDraw(lp, [](int r) { return ToneOfShell(r); }, 1, true);
                    if (i == kPrint) return ListToneDraw(lp, [](int r) { return r >= 0 && r < (int)R.prows.size() ? ToneOf(R.prows[(size_t)r]) : Tone::None; }, 4, true);
                    return ListToneDraw(lp, [](int r) { return ToneOfMem(r); }, 1, true);
                }
            }
            return 0;
        }
        case WM_DESTROY:
            if (R.pinned) { Hives().unpin(); R.pinned = false; }
            R.wnd = nullptr;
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

// Фоновая задача окна завершилась — перечитать.
void SysRepairJobDone() {
    if (!R.job || !R.wnd) return;
    R.job = false;
    Scan();
}

void OpenSysRepairToolImpl(int tab) {
    if (R.wnd) {
        ShowWindow(R.wnd, SW_RESTORE);
        SetForegroundWindow(R.wnd);
        if (tab >= 0 && tab < kTabs) { TabCtrl_SetCurSel(R.tab, tab); Fill(); }
        return;
    }
    RegisterOnce(L"WRSysRep", Proc);
    R = State();
    Hives().pin();
    R.pinned = true;
    R.wnd = CreateWindowExW(0, L"WRSysRep", L"Раздел EFI, Пуск и панель задач, печать, проверка памяти (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1200), S(820), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = R.wnd;
    R.caveat = Mk(h, L"STATIC", L"  Каждое изменение можно вернуть: файлы раздела EFI переносятся в копию, модули печати — в отключённые, прежние значения реестра сохраняются. Пуск и панель задач исправляются только в работающей Windows.",
                  SS_LEFT | SS_NOPREFIX, ID_CAVEAT);
    MkTargetBar(h, R.tb, ID_TLABEL, ID_TARGET, ID_CHIP);
    R.tb.list = &R.targets;
    R.tb.onlineChip = L"Работающая Windows";
    R.tb.offlineChip = L"Офлайн-Windows — при её следующей загрузке";
    R.combo = R.tb.combo;
    R.targets = FillTargetCombo(R.combo, false);
    UpdateTargetChip(R.tb);
    R.tab = Mk(h, WC_TABCONTROLW, L"", WS_TABSTOP, ID_TAB);
    SendMessageW(R.tab, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    for (int i = 0; i < kTabs; ++i) {
        std::wstring t = TrW(kTabNames[i]);
        TCITEMW ti{};
        ti.mask = TCIF_TEXT;
        ti.pszText = (LPWSTR)t.c_str();
        TabCtrl_InsertItem(R.tab, i, &ti);
    }
    Mk(h, L"STATIC", L"Раздел EFI:", SS_LEFT, ID_ESPLBL);
    R.esp = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_ESP);
    R.list[kEsp] = MkList(h, ID_L0, {{L"Путь на разделе EFI", 360}, {L"Размер", 100}, {L"Что это", 300}, {L"Состояние", 330}});
    R.list[kShell] = MkList(h, ID_L1, {{L"Исправление", 560}, {L"Состояние", 520}});
    R.list[kPrint] = MkList(h, ID_L2, {{L"Что", 230}, {L"Имя", 220}, {L"Файл", 200}, {L"Производитель", 190}, {L"Состояние", 330}});
    R.list[kMem] = MkList(h, ID_L3, {{L"Дата", 150}, {L"Результат", 220}, {L"Сообщение", 700}});
    R.legend[kEsp] = MkLegend(h, ID_G0, {{Tone::Orange, L"файлы производителя и прочее — можно перенести"}, {Tone::Blue, L"загрузчик другой ОС"}, {Tone::Teal, L"перенесено WinRepair — можно вернуть"}});
    R.legend[kShell] = MkLegend(h, ID_G1, {{Tone::Red, L"неполадка — исправьте"}, {Tone::Gray, L"недоступно: не работающая Windows"}});
    R.legend[kPrint] = MkLegend(h, ID_G2, {{Tone::Red, L"файла нет / служба отключена"}, {Tone::Orange, L"есть задания / служба остановлена"}, {Tone::Blue, L"сторонний модуль"},
                                           {Tone::Teal, L"отключён WinRepair — можно вернуть"}});
    R.legend[kMem] = MkLegend(h, ID_G3, {{Tone::Green, L"ошибок нет"}, {Tone::Red, L"найдены ошибки памяти"}});
    R.info = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, ID_INFO);
    R.desc = Mk(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP, ID_DESC, WS_EX_CLIENTEDGE);
    for (int i = 0; i < 4; ++i) R.b[i] = MkBtn(h, L"—", ID_B0 + i, Tone::Gray);
    R.bRefresh = MkBtn(h, L"Обновить", ID_REFRESH, Tone::Gray);
    R.bClose = MkBtn(h, L"Закрыть", ID_CLOSE, Tone::Gray);
    if (tab >= 0 && tab < kTabs) TabCtrl_SetCurSel(R.tab, tab);
    Layout();
    ShowWindow(h, SW_SHOW);
    UpdateWindow(h);
    Scan();
}

}  // namespace ui

void OpenSysRepairTool(int tab) { ui::OpenSysRepairToolImpl(tab); }

}  // namespace wr
