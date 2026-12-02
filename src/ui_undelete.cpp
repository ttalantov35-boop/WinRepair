// Спасение данных (вкладка «5 Диски и данные»): окно «Найти удалённые файлы».
// Два режима (как у winfr): по записям ФС (NTFS — таблица $MFT, FAT/exFAT — каталоги; с именами и папками)
// и по сигнатурам (любая ФС, без имён).
// Поиск и восстановление идут фоновыми заданиями главного окна (журнал, строка статуса, «Стоп»).
// Список — виртуальный (LVS_OWNERDATA): найденных файлов могут быть сотни тысяч.
#include "ui_tools_common.h"
#include "modules/rescue_undelete.h"
#include "modules/rescue_image.h"   // список дисков — для поиска потерянных разделов
#include "modules/rescue.h"
#include "core/rescue_copy.h"
#include <cctype>
#include <shellapi.h>   // ShellExecuteW — запуск winfr

namespace wr {
namespace ui {

namespace {

using ntfs::Found;
using ntfs::State;

enum { ID_VOL = 7801, ID_FILTER, ID_CHANCE, ID_TYPE, ID_DATE, ID_LIST, ID_WARN, ID_STATUS, ID_LEGEND, ID_LVOL, ID_LFILTER, ID_MODE, ID_AREA, ID_LMODE, ID_B0 = 7830 };
enum { B_SCAN, B_STOP, B_RESET, B_RECOVER, B_SELALL, B_CSV, B_OPEN, B_REFRESH, B_CLOSE, B_COUNT };
enum Mode { M_MFT = 0, M_CARVE = 1 };

struct St {
    HWND wnd = nullptr, vol = nullptr, filter = nullptr, chance = nullptr, type = nullptr, date = nullptr, list = nullptr, mode = nullptr, area = nullptr;
    HWND warn = nullptr, status = nullptr, legend = nullptr, lvol = nullptr, lfilter = nullptr, lmode = nullptr, btn[B_COUNT] = {};
    std::vector<UndeleteVolume> vols;
};
St Q;
// результаты: по записям ФС и по сигнатурам — хранятся оба, показывается выбранный режим
std::shared_ptr<ntfs::ScanResult> g_res, g_pendingScan;
std::shared_ptr<carve::Result> g_carve, g_pendingCarve;
std::shared_ptr<std::vector<UndeleteVolume>> g_pendingLost;   // поиск потерянных разделов (g_job = 4)
std::string g_pendingLostSrc;
UndeleteVolume g_resVol, g_carveVol, g_pendingVol;   // где искали (том или раздел файла образа)
std::vector<UndeleteVolume> g_imgVols;                // открытые в этом сеансе файлы образов (их разделы)
int g_volSel = -1;                                    // выбранная строка списка томов (вернуть, если выбор образа отменён)
std::shared_ptr<std::string> g_pendingOut;
std::string g_lastOut, g_lastDst;
int g_job = 0;   // 1 — поиск по записям ФС, 2 — восстановление, 3 — поиск по сигнатурам
std::vector<uint32_t> g_view;   // индексы в результатах текущего режима после фильтра и сортировки
int g_sortCol = -1;
bool g_sortAsc = true;

const wchar_t* kMode[] = {L"По записям ФС — NTFS, FAT32, exFAT, с именами и папками", L"По сигнатурам — любая ФС, без имён (после форматирования)"};
const wchar_t* kArea[] = {L"Только свободное место (удалённые файлы)", L"Весь том (повреждённая ФС, RAW)"};
const wchar_t* kChance[] = {L"Только восстанавливаемые", L"Только с высоким шансом", L"Все найденные"};
const wchar_t* kType[] = {L"Все типы", L"Документы", L"Фото и картинки", L"Видео", L"Музыка", L"Архивы и образы", L"Программы (exe, dll, msi)"};
const wchar_t* kDate[] = {L"Любая дата изменения", L"Изменён за 7 дней", L"Изменён за 30 дней", L"Изменён за год"};
const char* kExt[][32] = {
    {nullptr},
    {"doc", "docx", "docm", "xls", "xlsx", "xlsm", "ppt", "pptx", "pdf", "txt", "rtf", "odt", "ods", "odp", "csv", "xml", "md", "djvu", "epub", "fb2", "1cd", "dbf", "msg", "vsd", "ole", "sqlite", nullptr},
    {"jpg", "jpeg", "png", "gif", "bmp", "tif", "tiff", "heic", "heif", "avif", "webp", "raw", "cr2", "cr3", "nef", "arw", "dng", "orf", "rw2", "pef", "sr2", "psd", "svg", "ico", nullptr},
    {"mp4", "mov", "avi", "mkv", "wmv", "m4v", "3gp", "mts", "m2ts", "mpg", "mpeg", "webm", "flv", "vob", nullptr},
    {"mp3", "wav", "flac", "m4a", "aac", "ogg", "wma", "opus", "aiff", "ape", "amr", nullptr},
    {"zip", "rar", "7z", "gz", "tgz", "tar", "bz2", "xz", "iso", "img", "vhd", "vhdx", "cab", "wim", "pst", "ost", "bak", "jar", "apk", nullptr},
    {"exe", "dll", "sys", "msi", "msp", "com", "scr", "cpl", "ocx", "bat", "cmd", "ps1", "vbs", "lnk", nullptr},
};
const int kTypeCount = (int)(sizeof kType / sizeof kType[0]);

// Шрифты: том и режим — крупно и жирно, подписи шагов — жирно (видно, с чего начинать).
HFONT MkFont(double scale, int weight) {
    LOGFONTW lf{};
    GetObjectW(g_ui.font, sizeof lf, &lf);
    lf.lfHeight = (LONG)(lf.lfHeight * scale);
    lf.lfWeight = weight;
    return CreateFontIndirectW(&lf);
}
HFONT BigBold() { static HFONT f = nullptr; if (!f) f = MkFont(1.20, FW_BOLD); return f; }
HFONT Big() { static HFONT f = nullptr; if (!f) f = MkFont(1.12, FW_SEMIBOLD); return f; }
HFONT LabelFont() { static HFONT f = nullptr; if (!f) f = MkFont(1.15, FW_BOLD); return f; }
const COLORREF kBlue = RGB(26, 103, 210), kOrange = RGB(214, 110, 0), kFilterBk = RGB(255, 244, 214);
bool g_statusWarn = false;   // строка статуса оранжевая (всё скрыто фильтром и т. п.)

int Sel(HWND cb) { int s = (int)SendMessageW(cb, CB_GETCURSEL, 0, 0); return s < 0 ? 0 : s; }
int CurMode() { return Q.mode ? Sel(Q.mode) : M_MFT; }
bool ShowCarve() { return CurMode() == M_CARVE; }
// Фильтр включён (что-то может быть скрыто): текст, тип, дата; в режиме $MFT — ещё «только высокий шанс».
bool FilterActive() {
    return !GetText(Q.filter).empty() || Sel(Q.type) != 0 || Sel(Q.date) != 0 || (!ShowCarve() && Sel(Q.chance) == 1);
}
bool HaveResults() { return ShowCarve() ? (g_carve && g_carve->ok) : (g_res && g_res->ok); }
const UndeleteVolume& ResVol() { return ShowCarve() ? g_carveVol : g_resVol; }
const Found& F(int row) { return g_res->cat.found[g_view[(size_t)row]]; }
const carve::Hit& H(int row) { return g_carve->hits[g_view[(size_t)row]]; }

Tone ToneOf(int row) {
    if (row < 0 || row >= (int)g_view.size() || !HaveResults()) return Tone::None;
    if (ShowCarve()) return Tone::Green;
    switch (F(row).state) {
        case State::Resident:
        case State::Good: return Tone::Green;
        case State::Partial: return Tone::Orange;
        case State::Unknown: return Tone::Gray;
        default: return Tone::Red;
    }
}
int Rank(const Found& f) {   // для сортировки по шансу: лучшие сверху
    switch (f.state) {
        case State::Resident: return 1000;
        case State::Good: return 900;
        case State::Partial: return 100 + f.chance;
        case State::Unknown: return 50;
        default: return 0;
    }
}

std::string Lower(const std::string& s) { return toLowerUtf8(s); }
std::string ExtOf(const std::string& lowerName) {
    size_t d = lowerName.find_last_of('.');
    return d == std::string::npos || d == 0 ? "" : lowerName.substr(d + 1);
}
// Маска с * и ? (? — один символ UTF-8). Строки уже в нижнем регистре.
bool Wild(const char* p, const char* s) {
    if (!*p) return !*s;
    if (*p == '*') {
        for (const char* t = s;; ++t) {
            if (Wild(p + 1, t)) return true;
            if (!*t) return false;
        }
    }
    if (!*s) return false;
    if (*p == '?') {
        ++s;
        while (((unsigned char)*s & 0xC0) == 0x80) ++s;
        return Wild(p + 1, s);
    }
    return *p == *s && Wild(p + 1, s + 1);
}
std::vector<std::string> Patterns() {
    std::string t = Lower(U(GetText(Q.filter)));
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i <= t.size(); ++i) {
        if (i == t.size() || t[i] == ';' || t[i] == ',') {
            std::string x = trim(cur);
            if (!x.empty()) out.push_back(x);
            cur.clear();
        } else cur += t[i];
    }
    return out;
}
bool TypeOk(int ty, const std::string& lowerName) {
    if (!ty) return true;
    std::string e = ExtOf(lowerName);
    for (const char* const* x = kExt[ty]; *x; ++x) if (e == *x) return true;
    return false;
}
// name — имя (в нижнем регистре), extra — где ещё искать подстроку (путь или тип)
bool PatternOk(const std::vector<std::string>& pats, const std::string& ln, const std::function<std::string()>& extra) {
    if (pats.empty()) return true;
    std::string lx;
    for (auto& pt : pats) {
        if (pt.find_first_of("*?") != std::string::npos) { if (Wild(pt.c_str(), ln.c_str())) return true; }
        else {
            if (ln.find(pt) != std::string::npos) return true;
            if (lx.empty()) lx = Lower(extra());
            if (lx.find(pt) != std::string::npos) return true;
        }
    }
    return false;
}

void SetColumns() {
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT;
    std::wstring t = TrW(ShowCarve() ? L"Тип и смещение на томе" : L"Папка");
    c.pszText = (LPWSTR)t.c_str();
    SendMessageW(Q.list, LVM_SETCOLUMNW, 1, (LPARAM)&c);
    std::wstring t4 = TrW(ShowCarve() ? L"Как найден" : L"Шанс восстановления");
    c.pszText = (LPWSTR)t4.c_str();
    SendMessageW(Q.list, LVM_SETCOLUMNW, 4, (LPARAM)&c);
    std::wstring t3 = TrW(ShowCarve() ? L"Дата из файла" : L"Изменён");
    c.pszText = (LPWSTR)t3.c_str();
    SendMessageW(Q.list, LVM_SETCOLUMNW, 3, (LPARAM)&c);
    EnableWindow(Q.area, ShowCarve());
    EnableWindow(Q.chance, !ShowCarve());
    bool fa = FilterActive();
    SetWindowTextW(Q.lfilter, fa ? L"Фильтр (вкл.):" : L"Фильтр:");
    EnableWindow(Q.btn[B_RESET], fa);
    InvalidateRect(Q.lfilter, nullptr, TRUE);
    InvalidateRect(Q.filter, nullptr, TRUE);
}

void UpdateStatus() {
    if (!Q.wnd || g_job == 1 || g_job == 3 || g_job == 4) return;   // идёт поиск — статус ставит DoScan
    bool carveMode = ShowCarve();
    if (!HaveResults()) {
        if (carveMode && g_carve && !g_carve->ok) SetWindowTextW(Q.status, W(g_carve->error).c_str());
        else if (!carveMode && g_res && !g_res->ok) SetWindowTextW(Q.status, W(g_res->error).c_str());
        else SetWindowTextW(Q.status, carveMode ? L"Выберите том и нажмите «Найти удалённые». Поиск по сигнатурам читает свободное место (или весь том) — это долго, ход в строке статуса главного окна."
                                                : L"Выберите том (NTFS, FAT32 или exFAT) и нажмите «Найти удалённые». Том только читается.");
        return;
    }
    size_t total = carveMode ? g_carve->hits.size() : g_res->cat.found.size(), sel = (size_t)ListView_GetSelectedCount(Q.list);
    uint64_t selBytes = 0;
    for (int i = ListView_GetNextItem(Q.list, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(Q.list, i, LVNI_SELECTED))
        selBytes += carveMode ? H(i).len : F(i).size;
    std::string sz = fmtBytes(selBytes, CurrentLang() == Lang::EN);
    g_statusWarn = false;
    if (total && g_view.empty()) {   // найдено, но всё скрыто — говорим прямо, иначе кажется, что ничего нет
        g_statusWarn = true;
        SetWindowTextW(Q.status, W(UndeleteSourceName(ResVol()) + fmt(" найдено %zu, но все скрыты фильтром (имя, тип, дата или шанс) — нажмите «Сбросить фильтр».", total)).c_str());
        InvalidateRect(Q.status, nullptr, TRUE);
        return;
    }
    std::string s = UndeleteSourceName(ResVol()) + (carveMode ? fmt(" найдено по сигнатурам: %zu, показано: %zu, выбрано: %zu (%s).", total, g_view.size(), sel, sz.c_str())
                                                              : fmt(" найдено удалённых файлов: %zu, показано: %zu, выбрано: %zu (%s).", total, g_view.size(), sel, sz.c_str()));
    if (g_view.size() < total) s += fmt(" Скрыто фильтром: %zu.", total - g_view.size());
    SetWindowTextW(Q.status, W(s).c_str());
    InvalidateRect(Q.status, nullptr, TRUE);
}

void ApplyFilter() {
    g_view.clear();
    SetColumns();
    if (HaveResults()) {
        auto pats = Patterns();
        int ch = Sel(Q.chance), ty = Sel(Q.type), dt = Sel(Q.date);
        FILETIME nowf;
        GetSystemTimeAsFileTime(&nowf);
        uint64_t now = ((uint64_t)nowf.dwHighDateTime << 32) | nowf.dwLowDateTime, day = 864000000000ull;
        uint64_t since = dt == 1 ? now - 7 * day : dt == 2 ? now - 30 * day : dt == 3 ? now - 365 * day : 0;
        if (ShowCarve()) {
            const auto& all = g_carve->hits;
            for (uint32_t i = 0; i < (uint32_t)all.size(); ++i) {
                const carve::Hit& h = all[i];
                if (since && h.mtime < since) continue;
                std::string ln = Lower(h.name);
                if (!TypeOk(ty, ln)) continue;
                if (!PatternOk(pats, ln, [&] { return Tr(h.kind); })) continue;
                g_view.push_back(i);
            }
            if (g_sortCol >= 0) {
                int col = g_sortCol;
                std::stable_sort(g_view.begin(), g_view.end(), [&](uint32_t a, uint32_t b) {
                    const carve::Hit &x = all[g_sortAsc ? a : b], &y = all[g_sortAsc ? b : a];
                    switch (col) {
                        case 0: return x.ext != y.ext ? x.ext < y.ext : x.off < y.off;
                        case 1: return x.off < y.off;
                        case 2: return x.len < y.len;
                        case 3: return x.mtime < y.mtime;
                        default: return x.kind < y.kind;
                    }
                });
            }
        } else {
            const auto& all = g_res->cat.found;
            for (uint32_t i = 0; i < (uint32_t)all.size(); ++i) {
                const Found& f = all[i];
                if (ch == 0 && !ntfs::Recoverable(f)) continue;
                if (ch == 1 && !(f.state == State::Good || f.state == State::Resident)) continue;
                if (since && f.mtime < since) continue;
                std::string ln = Lower(f.name);
                if (!TypeOk(ty, ln)) continue;
                if (!PatternOk(pats, ln, [&] { return f.path(); })) continue;
                g_view.push_back(i);
            }
            if (g_sortCol >= 0) {
                int col = g_sortCol;
                std::stable_sort(g_view.begin(), g_view.end(), [&](uint32_t a, uint32_t b) {
                    const Found &x = all[g_sortAsc ? a : b], &y = all[g_sortAsc ? b : a];
                    switch (col) {
                        case 0: return Lower(x.name) < Lower(y.name);
                        case 1: return Lower(x.dir) < Lower(y.dir);
                        case 2: return x.size < y.size;
                        case 3: return x.mtime < y.mtime;
                        default: return Rank(x) < Rank(y);
                    }
                });
            }
        }
    }
    ListView_SetItemState(Q.list, -1, 0, LVIS_SELECTED);
    ListView_SetItemCountEx(Q.list, (int)g_view.size(), 0);
    InvalidateRect(Q.list, nullptr, TRUE);
    UpdateStatus();
}

const UndeleteVolume* CurVol() {
    int s = (int)SendMessageW(Q.vol, CB_GETCURSEL, 0, 0);
    return s >= 0 && s < (int)Q.vols.size() ? &Q.vols[(size_t)s] : nullptr;
}
std::string VolKey(const UndeleteVolume& v) { return v.letter ? std::string(1, v.letter) : v.image + fmt("#%llu", (unsigned long long)v.offset); }
// «Тот же носитель»: буква/образ + метка, файловая система, размер — другая флешка с той же буквой отличается.
std::string VolSig(const UndeleteVolume& v) { return VolKey(v) + "|" + v.label + "|" + v.fs + fmt("|%llu", (unsigned long long)v.size); }
bool g_haveResVol = false, g_haveCarveVol = false;   // результаты поиска относятся к g_resVol / g_carveVol
void ApplyFilter();
// Выбранный том — не тот, на котором искали (другой том или вставлена другая флешка): прежние результаты убираются.
void ClearStaleResults() {
    const UndeleteVolume* v = CurVol();
    if (!v || UiRunning()) return;
    bool cleared = false;
    if (g_res && g_haveResVol && VolSig(*v) != VolSig(g_resVol)) { g_res.reset(); g_haveResVol = false; cleared = true; }
    if (g_carve && g_haveCarveVol && VolSig(*v) != VolSig(g_carveVol)) { g_carve.reset(); g_haveCarveVol = false; cleared = true; }
    if (!cleared) return;
    ListView_SetItemState(Q.list, -1, 0, LVIS_SELECTED);
    ApplyFilter();
    SetWindowTextW(Q.status, L"Выбран другой том — прежние результаты поиска убраны. Нажмите «Найти удалённые».");
}
// Том не NTFS/FAT/exFAT (или не читается) — сразу предлагаем режим «по сигнатурам».
void ModeForVolume() {
    const UndeleteVolume* v = CurVol();
    if (v && !UndeleteFsSupported(v->fs) && CurMode() == M_MFT) {
        SendMessageW(Q.mode, CB_SETCURSEL, M_CARVE, 0);
        ApplyFilter();
    }
}
// Список: тома, разделы открытых файлов образов и последней строкой — «Открыть файл образа…».
// keepKey — что выбрать (VolKey); пусто — оставить выбранное.
void FillVolumes(const std::string& keepKey = "") {
    std::string keep = keepKey;
    if (keep.empty())
        if (const UndeleteVolume* v = CurVol()) keep = VolKey(*v);
    if (keep.empty()) {   // по умолчанию — том выбранной в главном окне Windows
        Target t = UiCurrentTarget();
        if (t.valid && !t.root.empty()) keep = std::string(1, (char)toupper((unsigned char)t.root[0]));
    }
    Q.vols = UndeleteListVolumes();
    Q.vols.insert(Q.vols.end(), g_imgVols.begin(), g_imgVols.end());
    SendMessageW(Q.vol, CB_RESETCONTENT, 0, 0);
    int pick = -1, firstNtfs = -1;
    for (size_t i = 0; i < Q.vols.size(); ++i) {
        SendMessageW(Q.vol, CB_ADDSTRING, 0, (LPARAM)WRaw(UndeleteVolumeText(Q.vols[i])).c_str());
        if (VolKey(Q.vols[i]) == keep) pick = (int)i;
        if (firstNtfs < 0 && Q.vols[i].fs == "NTFS") firstNtfs = (int)i;
    }
    SendMessageW(Q.vol, CB_ADDSTRING, 0, (LPARAM)TrW(L"Открыть файл образа (.img) — искать в образе диска…").c_str());
    SendMessageW(Q.vol, CB_ADDSTRING, 0, (LPARAM)TrW(L"Найти потерянные разделы (таблица разделов стёрта, диск RAW)…").c_str());
    g_volSel = pick >= 0 ? pick : (firstNtfs >= 0 ? firstNtfs : 0);
    SendMessageW(Q.vol, CB_SETCURSEL, g_volSel, 0);
}

// «Открыть файл образа…»: образ тома или диска (созданный «Создать образ диска…», ddrescue, dd и т. п.).
void PickImage() {
    wchar_t file[MAX_PATH * 2] = L"";
    std::wstring filt = TrW(L"Образы дисков (*.img, *.dd, *.raw, *.bin, *.001)") + std::wstring(1, L'\0') + L"*.img;*.dd;*.raw;*.bin;*.ima;*.001" + std::wstring(1, L'\0') +
                        TrW(L"Все файлы (*.*)") + std::wstring(1, L'\0') + L"*.*" + std::wstring(1, L'\0');
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = Q.wnd;
    o.lpstrFilter = filt.c_str();
    o.lpstrFile = file;
    o.nMaxFile = (DWORD)(sizeof file / sizeof file[0]);
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
    if (!GetOpenFileNameW(&o)) { SendMessageW(Q.vol, CB_SETCURSEL, g_volSel, 0); return; }
    std::string path = U(file), err;
    std::vector<UndeleteVolume> parts = UndeleteOpenImage(path, err);
    if (parts.empty()) {
        MessageBoxW(Q.wnd, W(err).c_str(), L"Открыть файл образа", MB_OK | MB_ICONWARNING);
        SendMessageW(Q.vol, CB_SETCURSEL, g_volSel, 0);
        return;
    }
    g_imgVols.erase(std::remove_if(g_imgVols.begin(), g_imgVols.end(), [&](const UndeleteVolume& v) { return v.image == path; }), g_imgVols.end());
    g_imgVols.insert(g_imgVols.end(), parts.begin(), parts.end());
    size_t best = 0;   // раздел с файловой системой побольше (а не EFI)
    for (size_t i = 0; i < parts.size(); ++i)
        if (UndeleteFsSupported(parts[i].fs) && (!UndeleteFsSupported(parts[best].fs) || parts[i].size > parts[best].size)) best = i;
    FillVolumes(VolKey(parts[best]));
    if (UndeleteFsSupported(parts[best].fs) && CurMode() == M_CARVE) { SendMessageW(Q.mode, CB_SETCURSEL, M_MFT, 0); ApplyFilter(); }
    ModeForVolume();
    std::string note = fmt("Образ открыт: %s — разделов: %zu. Выберите раздел в списке «Том» и нажмите «Найти удалённые». Образ только читается.", path.c_str(), parts.size());
    if (GetFileAttributesW(WRaw(path + ".map").c_str()) != INVALID_FILE_ATTRIBUTES)
        note += " " + Tr("Рядом есть карта (.map): нечитаемые места больного диска в образе — нули.");
    SetWindowTextW(Q.status, W(note).c_str());
}
bool Busy();
void DoExportCsv();
// «Найти потерянные разделы…»: физический диск или открытый файл образа — поиск загрузочных секторов и резервной GPT.
void FindLost() {
    SendMessageW(Q.vol, CB_SETCURSEL, g_volSel, 0);
    if (Busy()) return;
    std::string err;
    std::vector<ImageSource> disks = ImageListSources(err);
    std::vector<std::string> srcs;
    std::vector<std::wstring> titles;
    for (auto& d : disks)
        if (!d.letter) { srcs.push_back(d.path); titles.push_back(WRaw(d.title)); }
    for (auto& v : g_imgVols)
        if (!v.image.empty() && v.image.rfind("\\\\.\\", 0) != 0 && std::find(srcs.begin(), srcs.end(), v.image) == srcs.end()) {
            srcs.push_back(v.image);
            titles.push_back(WRaw(Tr("Файл образа: ") + v.image));
        }
    if (srcs.empty()) { MessageBoxW(Q.wnd, W(err.empty() ? std::string("Диски не найдены (нужны права администратора).") : err).c_str(), L"Найти потерянные разделы", MB_OK | MB_ICONWARNING); return; }
    std::vector<FormField> f(1);
    f[0].label = L"Где искать — диск целиком или файл образа диска (только чтение):";
    f[0].kind = 2;
    f[0].options = titles;
    f[0].value = titles[0];
    f[0].emphasis = true;
    FormStyle fs;
    fs.big = true;
    fs.note = L"Если таблица разделов стёрта или испорчена (диск «пустой», раздел RAW), файловые системы на диске обычно целы. Программа ищет загрузочные секторы NTFS, FAT32, exFAT (и их резервные копии) на границах разделов и резервную таблицу GPT в конце диска. Диск только читается; найденные разделы появятся в списке «Том».";
    fs.okText = L"Искать разделы";
    if (!FormDialog(Q.wnd, L"Найти потерянные разделы", f, fs)) return;
    size_t k = 0;
    for (size_t i = 0; i < titles.size(); ++i) if (titles[i] == f[0].value) k = i;
    std::string src = srcs[k];
    g_pendingLost = std::make_shared<std::vector<UndeleteVolume>>();
    g_pendingLostSrc = src;
    g_job = 4;
    SetWindowTextW(Q.status, L"Идёт поиск потерянных разделов — ход в строке статуса главного окна. Остановить — «Стоп».");
    auto res = g_pendingLost;
    UiStartJob("undelete-lost", "Поиск потерянных разделов", [res, src](Ctx& c) { *res = UndeleteFindLost(c, src); });
    if (!UiRunning()) g_job = 0;
}
void OnVolChange() {
    int s = (int)SendMessageW(Q.vol, CB_GETCURSEL, 0, 0);
    if (s == (int)Q.vols.size()) { PickImage(); return; }
    if (s == (int)Q.vols.size() + 1) { FindLost(); return; }
    g_volSel = s;
    ModeForVolume();
    ClearStaleResults();
}

bool Busy() {
    if (!UiRunning()) return false;
    MessageBoxW(Q.wnd, L"Дождитесь завершения текущей операции (или нажмите «Стоп»).", L"Занято", MB_OK | MB_ICONINFORMATION);
    return true;
}

void DoScan() {
    if (Busy()) return;
    const UndeleteVolume* v = CurVol();
    if (!v) { PickImage(); return; }
    UndeleteVolume vv = *v;
    std::string nm = UndeleteSourceName(vv);
    if (CurMode() == M_MFT) {
        if (!UndeleteFsSupported(v->fs)) {
            std::string fs = v->fs.empty() ? Tr("не распознана (RAW, повреждена или заблокирована BitLocker)") : v->fs;
            if (MessageBoxW(Q.wnd, W("Файловая система тома — " + fs + ". Поиск по записям ФС работает для NTFS, FAT и exFAT.\n\nИскать по сигнатурам?").c_str(),
                            L"Найти удалённые файлы", MB_YESNO | MB_ICONQUESTION) != IDYES)
                return;
            SendMessageW(Q.mode, CB_SETCURSEL, M_CARVE, 0);
            ApplyFilter();
        } else {
            g_pendingScan = std::make_shared<ntfs::ScanResult>();
            g_pendingVol = vv;
            g_job = 1;
            SetWindowTextW(Q.status, W(nm + " идёт поиск — ход в строке статуса главного окна. Остановить — «Стоп».").c_str());
            auto res = g_pendingScan;
            UiStartJob("undelete-scan", "Поиск удалённых файлов", [res, vv](Ctx& c) { UndeleteScan(c, vv, res); });
            if (!UiRunning()) g_job = 0;
            return;
        }
    }
    bool freeOnly = Sel(Q.area) == 0;
    g_pendingCarve = std::make_shared<carve::Result>();
    g_pendingVol = vv;
    g_job = 3;
    SetWindowTextW(Q.status, W(nm + fmt(" идёт поиск по сигнатурам — это долго (читается %s); ход и оставшееся время — в строке статуса главного окна. Остановить — «Стоп».",
                                        Tr(freeOnly ? "свободное место" : "весь том").c_str())).c_str());
    auto res = g_pendingCarve;
    UiStartJob("undelete-carve", "Поиск удалённых файлов по сигнатурам", [res, vv, freeOnly](Ctx& c) { CarveScan(c, vv, freeOnly, res); });
    if (!UiRunning()) g_job = 0;
}

// Папка-приёмник (форма с выбором правым кликом); "" — отменено.
std::string AskDest(const UndeleteVolume& v) {
    std::string dst = g_lastDst.empty() ? RescueSuggestDest(v.letter ? std::string(1, v.letter) + ":\\" : v.image) : g_lastDst;
    for (;;) {
        std::vector<FormField> f(1);
        f[0].label = L"Куда восстановить — папка на ДРУГОМ физическом диске (правый клик — выбор):";
        f[0].value = WRaw(dst);
        f[0].pickMenu = 2;
        if (!FormDialog(Q.wnd, L"Восстановить выбранные файлы", f)) return "";
        dst = RescueCleanPath(U(f[0].value));
        std::string why = UndeleteCheckDest(v, dst);
        if (why.empty()) { g_lastDst = dst; return dst; }
        MessageBoxW(Q.wnd, W(why).c_str(), L"Восстановить", MB_OK | MB_ICONWARNING);
    }
}

void DoRecover() {
    if (!HaveResults() || g_view.empty()) return;
    if (Busy()) return;
    if (ListView_GetSelectedCount(Q.list) == 0) {
        MessageBoxW(Q.wnd, L"Выберите файлы в списке (Ctrl или Shift — несколько; «Выделить все» — все показанные).", L"Восстановить", MB_OK | MB_ICONINFORMATION);
        return;
    }
    UndeleteVolume l = ResVol();
    if (ShowCarve()) {
        auto items = std::make_shared<std::vector<carve::Hit>>();
        for (int i = ListView_GetNextItem(Q.list, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(Q.list, i, LVNI_SELECTED)) items->push_back(H(i));
        std::string dst = AskDest(l);
        if (dst.empty()) return;
        g_pendingOut = std::make_shared<std::string>();
        g_job = 2;
        auto out = g_pendingOut;
        SetWindowTextW(Q.status, W(fmt("Восстанавливаю %zu файлов — ход в строке статуса главного окна.", items->size())).c_str());
        UiStartJob("undelete-recover", "Восстановление удалённых файлов", [l, items, dst, out](Ctx& c) { CarveRecover(c, l, *items, dst, out); });
        if (!UiRunning()) g_job = 0;
        return;
    }
    auto items = std::make_shared<std::vector<Found>>();
    size_t notRec = 0;
    for (int i = ListView_GetNextItem(Q.list, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(Q.list, i, LVNI_SELECTED)) {
        items->push_back(F(i));
        if (!ntfs::Recoverable(F(i))) ++notRec;
    }
    std::string dst = AskDest(l);
    if (dst.empty()) return;
    if (notRec)
        MessageBoxW(Q.wnd, W(fmt("Среди выбранных %zu файлов нельзя восстановить (перезаписаны, зашифрованы или без карты кластеров) — они будут пропущены и перечислены в отчёте.", notRec)).c_str(),
                    L"Восстановить", MB_OK | MB_ICONINFORMATION);
    g_pendingOut = std::make_shared<std::string>();
    g_job = 2;
    auto out = g_pendingOut;
    ntfs::Boot bt = g_res->boot;
    SetWindowTextW(Q.status, W(fmt("Восстанавливаю %zu файлов — ход в строке статуса главного окна.", items->size())).c_str());
    UiStartJob("undelete-recover", "Восстановление удалённых файлов", [l, bt, items, dst, out](Ctx& c) { UndeleteRecover(c, l, bt, *items, dst, out); });
    if (!UiRunning()) g_job = 0;
}

void ResetFilter() {
    SetWindowTextW(Q.filter, L"");   // EN_CHANGE → ApplyFilter
    SendMessageW(Q.type, CB_SETCURSEL, 0, 0);
    SendMessageW(Q.date, CB_SETCURSEL, 0, 0);
    SendMessageW(Q.chance, CB_SETCURSEL, ShowCarve() ? 0 : (Sel(Q.chance) == 1 ? 0 : Sel(Q.chance)), 0);
    ApplyFilter();
}

std::string RowPath(int i) {
    if (ShowCarve()) return UndeleteSourceRoot(ResVol()) + fmt(" @0x%llX  %s", (unsigned long long)H(i).off, H(i).name.c_str());
    return UndeleteSourceRoot(ResVol()) + F(i).path();
}

void ShowListMenu(LPARAM lp) {
    POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
    if (lp == (LPARAM)-1) { RECT r; GetWindowRect(Q.list, &r); pt = {r.left + 12, r.top + 12}; }
    else {
        POINT c = pt;
        ScreenToClient(Q.list, &c);
        LVHITTESTINFO hi{};
        hi.pt = c;
        int i = ListView_HitTest(Q.list, &hi);
        if (i >= 0 && !(ListView_GetItemState(Q.list, i, LVIS_SELECTED) & LVIS_SELECTED)) {
            ListView_SetItemState(Q.list, -1, 0, LVIS_SELECTED);
            ListView_SetItemState(Q.list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
    int sel = ListView_GetNextItem(Q.list, -1, LVNI_SELECTED);
    enum { M_REC = 1, M_ALL, M_COPY, M_CSV };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (sel < 0 ? MF_GRAYED : 0), M_REC, TrW(L"Восстановить выбранные…").c_str());
    AppendMenuW(m, MF_STRING | (g_view.empty() ? MF_GRAYED : 0), M_ALL, TrW(L"Выделить все в списке").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (sel < 0 ? MF_GRAYED : 0), M_COPY, TrW(L"Копировать путь").c_str());
    AppendMenuW(m, MF_STRING | (g_view.empty() ? MF_GRAYED : 0), M_CSV, TrW(L"Сохранить список в CSV…").c_str());
    SetForegroundWindow(Q.wnd);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, Q.wnd, nullptr);
    DestroyMenu(m);
    if (c == M_REC) DoRecover();
    else if (c == M_CSV) DoExportCsv();
    else if (c == M_ALL) { ListView_SetItemState(Q.list, -1, LVIS_SELECTED, LVIS_SELECTED); UpdateStatus(); }
    else if (c == M_COPY && sel >= 0) {
        std::wstring all;
        for (int i = sel; i >= 0; i = ListView_GetNextItem(Q.list, i, LVNI_SELECTED)) all += WRaw(RowPath(i)) + L"\r\n";
        ClipText(Q.wnd, all);
    }
}

void Layout() {
    RECT rc;
    GetClientRect(Q.wnd, &rc);
    int W_ = rc.right, H_ = rc.bottom, m = S(8), y = m, bh = S(30), gap = S(6);
    Place(Q.warn, m, y, W_ - 2 * m, S(40));
    y += S(46);
    int bw = S(170), lw = S(84);
    Place(Q.lvol, m, y + S(4), lw - S(4), S(22));
    Place(Q.vol, m + lw, y, W_ - 2 * m - lw - 2 * (bw + gap), S(300));
    Place(Q.btn[B_SCAN], W_ - m - 2 * bw - gap, y - S(2), bw, bh);
    Place(Q.btn[B_STOP], W_ - m - bw, y - S(2), bw, bh);
    y += S(40);
    int half = (W_ - 2 * m - lw - gap) / 2;
    Place(Q.lmode, m, y + S(4), lw - S(4), S(22));
    Place(Q.mode, m + lw, y, half, S(200));
    Place(Q.area, m + lw + half + gap, y, W_ - 2 * m - lw - half - gap, S(200));
    y += S(40);
    int cw = S(220), rw = S(150);
    Place(Q.lfilter, m, y + S(4), lw + S(40), S(22));
    int fx = m + lw + S(44);
    Place(Q.filter, fx, y, W_ - m - fx - 3 * (cw + gap) - rw - gap, S(28));
    Place(Q.chance, W_ - m - 3 * cw - 2 * gap - rw - gap, y, cw, S(260));
    Place(Q.type, W_ - m - 2 * cw - gap - rw - gap, y, cw, S(260));
    Place(Q.date, W_ - m - cw - rw - gap, y, cw, S(260));
    Place(Q.btn[B_RESET], W_ - m - rw, y - S(1), rw, S(30));
    y += S(40);
    // нижний ряд кнопок: ширина — по длине надписи (шрифт кнопок), остаток делится поровну;
    // если в одну строку не помещается — кнопки выше, надпись в две строки
    const int nb = B_COUNT - B_RECOVER, avail = W_ - 2 * m - (nb - 1) * gap;
    int need[B_COUNT] = {0}, sum = 0;
    if (HDC dc = GetDC(Q.wnd)) {
        HGDIOBJ of = SelectObject(dc, theme::Semi());
        for (int i = B_RECOVER; i < B_COUNT; ++i) {
            wchar_t t[256] = L"";
            GetWindowTextW(Q.btn[i], t, 255);
            SIZE sz{};
            GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
            need[i] = sz.cx + S(24) + S(12);   // полоса слева и поля, как в theme::DrawButton
            sum += need[i];
        }
        SelectObject(dc, of);
        ReleaseDC(Q.wnd, dc);
    }
    bool oneLine = sum > 0 && sum <= avail;
    int rowH = oneLine ? bh : S(48);
    int listH = std::max(S(160), H_ - y - m - S(22) - S(24) - rowH - S(8));
    Place(Q.list, m, y, W_ - 2 * m, listH);
    y += listH + S(4);
    Place(Q.legend, m, y, W_ - 2 * m, S(18));
    y += S(22);
    Place(Q.status, m, y, W_ - 2 * m, S(20));
    y += S(24);
    int x = m, extra = oneLine ? (avail - sum) / nb : 0;
    for (int i = B_RECOVER; i < B_COUNT; ++i) {
        int w = oneLine ? need[i] + extra : avail / nb;
        if (i == B_COUNT - 1) w = W_ - m - x;   // последняя — до правого края
        Place(Q.btn[i], x, y, w, rowH);
        x += w + gap;
    }
}

std::wstring CellText(int row, int col) {
    bool en = CurrentLang() == Lang::EN;
    if (ShowCarve()) {
        const carve::Hit& h = H(row);
        switch (col) {
            case 0: return WRaw(h.name);
            case 1: return WRaw(Tr(h.kind) + fmt("  @ 0x%llX", (unsigned long long)h.off));
            case 2: return WRaw(fmtBytes(h.len, en));
            case 3: return WRaw(UndeleteLocalTimeText(h.mtime));
            default: return TrW(L"по сигнатуре, структура проверена");
        }
    }
    const Found& f = F(row);
    switch (col) {
        case 0: return WRaw(f.name);
        case 1: return f.dirKnown ? WRaw(UndeleteSourceRoot(ResVol()) + f.dir) : TrW(WRaw(f.dir));
        case 2: return WRaw(fmtBytes(f.size, en));
        case 3: return WRaw(f.localTime ? UndeleteLocalTimeText(f.mtime) : UndeleteTimeText(f.mtime));
        default: return WRaw(Tr(ntfs::StateText(f)));
    }
}

// Показанный список (с фильтром и сортировкой) — в CSV до восстановления: просмотреть в Excel, отметить нужное, сравнить.
// Файл пишется не на просматриваемый том: запись туда может затереть удалённые данные.
void DoExportCsv() {
    if (!HaveResults() || g_view.empty()) { SetWindowTextW(Q.status, L"Список пуст — сначала найдите удалённые файлы (или сбросьте фильтр)."); return; }
    const UndeleteVolume& v = ResVol();
    bool carveMode = ShowCarve();
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::string vol = v.letter ? std::string(1, v.letter) : std::string("image");
    std::wstring name = WRaw(fmt("WinRepair_%s_%s_%04u%02u%02u_%02u%02u.csv", carveMode ? "carve" : "deleted", vol.c_str(), t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute));
    std::wstring dir = g_lastDst.empty() ? L"" : WRaw(g_lastDst);
    for (;;) {
        wchar_t file[MAX_PATH] = L"";
        lstrcpynW(file, name.c_str(), MAX_PATH);
        std::wstring filter = TrW(L"Таблица CSV (*.csv)") + std::wstring(L"\0*.csv\0", 7) + TrW(L"Все файлы") + std::wstring(L"\0*.*\0\0", 6);
        OPENFILENAMEW o{};
        o.lStructSize = sizeof o;
        o.hwndOwner = Q.wnd;
        o.lpstrFilter = filter.c_str();
        o.lpstrFile = file;
        o.nMaxFile = MAX_PATH;
        o.lpstrDefExt = L"csv";
        if (!dir.empty()) o.lpstrInitialDir = dir.c_str();
        o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&o)) return;
        std::string path = U(file);
        if (v.letter && path.size() >= 2 && path[1] == ':' && (char)toupper((unsigned char)path[0]) == v.letter) {
            MessageBoxW(Q.wnd, W(fmt("Список нельзя сохранять на просматриваемый том %c: — запись туда может затереть удалённые файлы. Выберите другой диск (например, флешку).", v.letter)).c_str(),
                        L"Список в CSV", MB_OK | MB_ICONWARNING);
            continue;
        }
        auto q = [](const std::string& x) {
            std::string r = "\"";
            for (char ch : x) { if (ch == '"') r += '"'; r += ch; }
            return r + "\"";
        };
        std::string root = UndeleteSourceRoot(v), csv;
        if (carveMode) {
            csv = Tr("Имя;Тип;Смещение на томе;Размер, байт;Дата из файла;Источник") + "\r\n";
            for (uint32_t i : g_view) {
                const carve::Hit& h = g_carve->hits[i];
                csv += q(h.name) + ";" + q(Tr(h.kind)) + fmt(";%llu;%llu;", (unsigned long long)h.off, (unsigned long long)h.len) + q(UndeleteLocalTimeText(h.mtime)) + ";" + q(root) + "\r\n";
            }
        } else {
            csv = Tr("Имя;Папка;Полный путь;Размер, байт;Изменён;Шанс, %;Состояние") + "\r\n";
            for (uint32_t i : g_view) {
                const Found& f = g_res->cat.found[i];
                std::string folder = f.dirKnown ? root + f.dir : Tr(f.dir);
                std::string full = f.dirKnown ? root + f.path() : Tr(f.dir) + "\\" + f.name;
                csv += q(f.name) + ";" + q(folder) + ";" + q(full) + fmt(";%llu;", (unsigned long long)f.size) +
                       q(f.localTime ? UndeleteLocalTimeText(f.mtime) : UndeleteTimeText(f.mtime)) + fmt(";%d;", f.chance) + q(Tr(ntfs::StateText(f))) + "\r\n";
            }
        }
        if (!WriteText(path, csv)) {
            MessageBoxW(Q.wnd, W("Не удалось записать файл: " + path + " — " + ErrMsg(GetLastError())).c_str(), L"Список в CSV", MB_OK | MB_ICONERROR);
            return;
        }
        Logger::I().log(Lvl::Ok, fmt("Список найденного сохранён: %s (строк: %zu).", path.c_str(), g_view.size()));
        SetWindowTextW(Q.status, W(fmt("Список сохранён: %s (строк: %zu). Откройте в Excel: кодировка UTF-8, разделитель «;».", path.c_str(), g_view.size())).c_str());
        return;
    }
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (Q.btn[B_CLOSE]) Layout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(1000); mm->ptMinTrackSize.y = S(600); return 0; }
        case WM_CONTEXTMENU:
            if ((HWND)wp == Q.list) { ShowListMenu(lp); return 1; }
            return 0;
        case WM_CTLCOLORSTATIC:
            if ((HWND)lp == Q.warn) {
                static HBRUSH gb = CreateSolidBrush(RGB(232, 245, 236));
                SetBkColor((HDC)wp, RGB(232, 245, 236));
                SetTextColor((HDC)wp, RGB(20, 100, 50));
                return (LRESULT)gb;
            }
            if ((HWND)lp == Q.status) { SetBkMode((HDC)wp, TRANSPARENT); SetTextColor((HDC)wp, g_statusWarn ? kOrange : kBlue); return (LRESULT)GetSysColorBrush(COLOR_BTNFACE); }
            if ((HWND)lp == Q.lvol || (HWND)lp == Q.lmode || (HWND)lp == Q.lfilter) {   // подписи шагов — цветные
                SetBkMode((HDC)wp, TRANSPARENT);
                SetTextColor((HDC)wp, (HWND)lp == Q.lfilter && FilterActive() ? kOrange : kBlue);
                return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
            }
            break;
        case WM_CTLCOLOREDIT:
            if ((HWND)lp == Q.filter && !GetText(Q.filter).empty()) {   // введён фильтр — поле подсвечено
                static HBRUSH fb = CreateSolidBrush(kFilterBk);
                SetBkColor((HDC)wp, kFilterBk);
                return (LRESULT)fb;
            }
            break;
        case WM_DEVICECHANGE:
            // вставили или вынули флешку / диск: обновить список томов; если на месте прежнего тома теперь другой — убрать результаты
            if ((wp == 0x8000 /*DBT_DEVICEARRIVAL*/ || wp == 0x8004 /*DBT_DEVICEREMOVECOMPLETE*/) && !UiRunning()) {
                FillVolumes();
                ModeForVolume();
                ClearStaleResults();
            }
            return TRUE;
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == ID_FILTER && code == EN_CHANGE) { ApplyFilter(); return 0; }
            if ((id == ID_CHANCE || id == ID_TYPE || id == ID_DATE || id == ID_MODE) && code == CBN_SELCHANGE) {
                if (id == ID_MODE) g_sortCol = -1;
                ApplyFilter();
                return 0;
            }
            if (id == ID_VOL && code == CBN_SELCHANGE) { OnVolChange(); return 0; }
            if (id >= ID_B0 && id < ID_B0 + B_COUNT) {
                switch (id - ID_B0) {
                    case B_SCAN: DoScan(); break;
                    case B_STOP: UiCancelJob(); break;
                    case B_RESET: ResetFilter(); break;
                    case B_RECOVER: DoRecover(); break;
                    case B_SELALL: ListView_SetItemState(Q.list, -1, LVIS_SELECTED, LVIS_SELECTED); SetFocus(Q.list); UpdateStatus(); break;
                    case B_CSV: DoExportCsv(); break;
                    case B_OPEN: if (!g_lastOut.empty()) OpenOfflineExplorerAt(g_lastOut); break;
                    case B_REFRESH: FillVolumes(); ClearStaleResults(); break;
                    case B_CLOSE: DestroyWindow(h); break;
                }
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom != Q.list) return 0;
            if (nh->code == LVN_GETDISPINFOW) {
                auto* di = (NMLVDISPINFOW*)lp;
                if (!(di->item.mask & LVIF_TEXT) || !HaveResults() || di->item.iItem < 0 || di->item.iItem >= (int)g_view.size()) return 0;
                std::wstring t = CellText(di->item.iItem, di->item.iSubItem);
                lstrcpynW(di->item.pszText, t.c_str(), di->item.cchTextMax);
                return 0;
            }
            if (nh->code == NM_CUSTOMDRAW) return ListToneDraw(lp, ToneOf, 4, true);
            if (nh->code == LVN_COLUMNCLICK) {
                int col = ((NMLISTVIEW*)lp)->iSubItem;
                g_sortAsc = col == g_sortCol ? !g_sortAsc : (col == 2 || col == 3 || (col == 4 && !ShowCarve()) ? false : true);   // размер, дата, шанс — по убыванию
                g_sortCol = col;
                ApplyFilter();
                return 0;
            }
            if (nh->code == LVN_ITEMCHANGED || nh->code == LVN_ODSTATECHANGED) { UpdateStatus(); return 0; }
            if (nh->code == NM_DBLCLK) { DoRecover(); return 0; }
            return 0;
        }
        case WM_DESTROY: Q.wnd = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

HWND MkCombo(HWND h, int id, const wchar_t* const* items, int n, int sel) {
    HWND c = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id);
    for (int i = 0; i < n; ++i) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)TrW(items[i]).c_str());
    SendMessageW(c, CB_SETCURSEL, sel, 0);
    return c;
}

}  // namespace

void OpenUndeleteImpl() {
    if (Q.wnd) { ShowWindow(Q.wnd, SW_RESTORE); SetForegroundWindow(Q.wnd); return; }
    RegisterOnce(L"WRUndelete", Proc);
    Q = St();
    Q.wnd = CreateWindowExW(0, L"WRUndelete", L"Найти удалённые файлы — том только читается (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1180), S(780), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = Q.wnd;
    Q.warn = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_WARN);
    SetWindowTextW(Q.warn, L"Том только читается. Восстанавливайте на ДРУГОЙ диск. Чем меньше записано на этот том после удаления, тем выше шанс — не устанавливайте на него программ и не копируйте файлов. На SSD после удаления данные обычно стирает TRIM.");
    Q.lvol = Mk(h, L"STATIC", L"Том:", SS_LEFT, ID_LVOL);
    Q.vol = Mk(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_VOL);
    Q.lmode = Mk(h, L"STATIC", L"Режим:", SS_LEFT, ID_LMODE);
    Q.mode = MkCombo(h, ID_MODE, kMode, 2, M_MFT);
    Q.area = MkCombo(h, ID_AREA, kArea, 2, 0);
    Q.lfilter = Mk(h, L"STATIC", L"Фильтр:", SS_LEFT, ID_LFILTER);
    Q.filter = Mk(h, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, ID_FILTER, WS_EX_CLIENTEDGE);
    for (HWND x : {Q.lvol, Q.lmode, Q.lfilter}) SendMessageW(x, WM_SETFONT, (WPARAM)LabelFont(), TRUE);
    SendMessageW(Q.vol, WM_SETFONT, (WPARAM)BigBold(), TRUE);
    for (HWND x : {Q.mode, Q.area, Q.filter}) SendMessageW(x, WM_SETFONT, (WPARAM)Big(), TRUE);
    SendMessageW(Q.filter, EM_SETCUEBANNER, TRUE, (LPARAM)TrW(L"имя, часть пути или маска: *.docx; отчёт*; *.jpg").c_str());
    Q.chance = MkCombo(h, ID_CHANCE, kChance, 3, 0);
    Q.type = MkCombo(h, ID_TYPE, kType, kTypeCount, 0);
    Q.date = MkCombo(h, ID_DATE, kDate, 4, 0);
    for (HWND x : {Q.chance, Q.type, Q.date}) SendMessageW(x, WM_SETFONT, (WPARAM)Big(), TRUE);
    Q.list = Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(Q.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Имя", L"Папка", L"Размер", L"Изменён", L"Шанс восстановления"};
    int cw[] = {S(260), S(400), S(100), S(140), S(240)};
    for (int i = 0; i < 5; ++i) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        c.fmt = i == 2 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.pszText = (LPWSTR)cols[i];
        c.cx = cw[i];
        ListView_InsertColumn(Q.list, i, &c);
    }
    Q.legend = MkLegend(h, ID_LEGEND, {{Tone::Green, L"высокий шанс"}, {Tone::Orange, L"частично перезаписан"}, {Tone::Gray, L"шанс неизвестен"}, {Tone::Red, L"перезаписан или не поддерживается"}});
    Q.status = Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, ID_STATUS);
    const wchar_t* bt[] = {L"Найти удалённые", L"Стоп", L"Сбросить фильтр", L"Восстановить выбранные…", L"Выделить все", L"Список в CSV…",
                           L"Открыть папку с результатом", L"Обновить список томов", L"Закрыть"};
    Tone tn[] = {Tone::Blue, Tone::Gray, Tone::Orange, Tone::Green, Tone::Gray, Tone::Teal, Tone::Teal, Tone::Gray, Tone::Gray};
    for (int i = 0; i < B_COUNT; ++i) Q.btn[i] = MkBtn(h, bt[i], ID_B0 + i, tn[i]);
    FillVolumes();
    if (g_carve && !g_res) SendMessageW(Q.mode, CB_SETCURSEL, M_CARVE, 0);   // результаты прошлого поиска в этом сеансе
    ModeForVolume();
    Layout();
    ShowWindow(h, SW_SHOW);
    ApplyFilter();
    EnableWindow(Q.btn[B_OPEN], !g_lastOut.empty());
}

void UndeleteJobDone() {
    int job = g_job;
    g_job = 0;
    if (job == 1 && g_pendingScan) {
        g_res = g_pendingScan;
        g_resVol = g_pendingVol;
        g_haveResVol = true;
        g_pendingScan.reset();
        if (Q.wnd) { SendMessageW(Q.mode, CB_SETCURSEL, M_MFT, 0); g_sortCol = -1; ResetFilter(); }   // новый поиск — показать всё найденное
    } else if (job == 3 && g_pendingCarve) {
        g_carve = g_pendingCarve;
        g_carveVol = g_pendingVol;
        g_haveCarveVol = true;
        g_pendingCarve.reset();
        if (Q.wnd) { SendMessageW(Q.mode, CB_SETCURSEL, M_CARVE, 0); g_sortCol = -1; ResetFilter(); }
    } else if (job == 4 && g_pendingLost) {
        std::vector<UndeleteVolume> found = *g_pendingLost;
        g_pendingLost.reset();
        g_imgVols.erase(std::remove_if(g_imgVols.begin(), g_imgVols.end(), [&](const UndeleteVolume& v) { return v.lost && v.image == g_pendingLostSrc; }), g_imgVols.end());
        g_imgVols.insert(g_imgVols.end(), found.begin(), found.end());
        if (Q.wnd) {
            if (found.empty()) {
                FillVolumes();
                SetWindowTextW(Q.status, L"Потерянные разделы не найдены (подробности в журнале). Попробуйте поиск по сигнатурам по всему тому или образу.");
            } else {
                size_t best = 0;
                for (size_t i = 0; i < found.size(); ++i)
                    if (UndeleteFsSupported(found[i].fs) && (!UndeleteFsSupported(found[best].fs) || found[i].size > found[best].size)) best = i;
                FillVolumes(VolKey(found[best]));
                ModeForVolume();
                SetWindowTextW(Q.status, W(fmt("Найдено разделов: %zu — они добавлены в список «Том». Выберите раздел и нажмите «Найти удалённые».", found.size())).c_str());
            }
        }
    } else if (job == 2 && g_pendingOut) {
        if (!g_pendingOut->empty()) g_lastOut = *g_pendingOut;
        g_pendingOut.reset();
        if (Q.wnd) {
            EnableWindow(Q.btn[B_OPEN], !g_lastOut.empty());
            SetWindowTextW(Q.status, W("Восстановление завершено (подробности в журнале). Результат и отчёт: " + g_lastOut).c_str());
        }
    }
}

// Открыть окно с нужным началом (мастер «Что случилось с файлами?»): 1 — режим «по сигнатурам»,
// 2 — сразу «Найти потерянные разделы», 3 — сразу «Открыть файл образа». 0 — как обычно.
void OpenUndeleteAsImpl(int how) {
    OpenUndeleteImpl();
    if (!Q.wnd || how <= 0) return;
    if (how == 1) {
        if (UiRunning()) return;
        SendMessageW(Q.mode, CB_SETCURSEL, M_CARVE, 0);
        g_sortCol = -1;
        ApplyFilter();
        SetWindowTextW(Q.status, L"Режим «по сигнатурам»: выберите том (флешку, карту, раздел) и нажмите «Найти удалённые». Файлы находятся по содержимому, без имён и папок.");
    } else if (how == 2) {
        FindLost();
    } else if (how == 3) {
        if (!Busy()) PickImage();
    }
}

}  // namespace ui

void OpenUndelete() { ui::OpenUndeleteImpl(); }
void OpenUndeleteAs(int how) { ui::OpenUndeleteAsImpl(how); }

}  // namespace wr
