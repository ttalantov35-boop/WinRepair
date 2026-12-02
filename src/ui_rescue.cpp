// Спасение данных (вкладка «5 Диски и данные»): окна параметров «Копировать файлы с проверкой» и «Создать образ диска»
// и запуск фоновых заданий. Работа — src/modules/rescue_copy.cpp и rescue_image.cpp; ход — в журнале и строке
// статуса главного окна, остановка — кнопка «Стоп».
#include "ui_tools_common.h"
#include "modules/rescue.h"
#include "modules/rescue_image.h"
#include "core/rescue_copy.h"
#include "core/rescue_guide.h"
#include <shellapi.h>   // ShellExecuteW — открыть снимок в проводнике

namespace wr {

namespace {

const wchar_t* kRetries[] = {L"3 повтора (рекомендуется)", L"1 повтор", L"Без повторов (бережно к диску)", L"5 повторов"};
const int kRetriesVal[] = {3, 1, 0, 5};
const wchar_t* kTimeout[] = {L"30 с (рекомендуется)", L"10 с", L"60 с", L"120 с"};
const int kTimeoutVal[] = {30, 10, 60, 120};
const wchar_t* kLimit[] = {L"32 МБ на файл (рекомендуется)", L"256 МБ на файл", L"Без лимита (читать всё, дольше)"};
const unsigned long long kLimitVal[] = {32ull << 20, 256ull << 20, 0};
const wchar_t* kExisting[] = {L"Пропускать уже скопированные (тот же размер и дата)", L"Перезаписывать"};
const wchar_t* kWhat[] = {L"Все файлы", L"Только документы и фото (и почта, ключи, базы) — быстрее, если диск плох"};
const wchar_t* kOrder[] = {L"Сначала важное: документы, затем фото, видео в конце; мелкие вперёд (рекомендуется)", L"Как лежат в папках"};
const wchar_t* kVerify[] = {L"Перечитать копию и сверить SHA-256 (рекомендуется)", L"Не перечитывать (быстрее)"};
// образ диска
const wchar_t* kScrape[] = {L"Дочитывать по секторам, 1 повтор (рекомендуется)", L"Дочитывать по секторам, 3 повтора",
                            L"Не дочитывать — быстрее и бережнее (можно дочитать потом)"};
const wchar_t* kImgTimeout[] = {L"10 с (рекомендуется)", L"30 с", L"60 с"};
const int kImgTimeoutVal[] = {10, 30, 60};
const wchar_t* kImgArea[] = {L"Весь диск — нужен для поиска удалённых файлов (рекомендуется)",
                             L"Только занятое место — быстрее и бережнее; удалённые файлы в образ не попадут"};
const wchar_t* kImgHash[] = {L"Посчитать SHA-256 образа (рекомендуется)", L"Не считать (быстрее)"};

template <size_t N>
int Pick(const wchar_t* (&opts)[N], const std::wstring& v) {
    for (size_t i = 0; i < N; ++i) if (v == opts[i]) return (int)i;
    return 0;
}
template <size_t N>
ui::FormField Choice(const wchar_t* label, const wchar_t* (&opts)[N], int sel) {
    ui::FormField f;
    f.label = label;
    f.kind = 2;
    for (size_t i = 0; i < N; ++i) f.options.push_back(opts[i]);
    f.value = opts[sel >= 0 && sel < (int)N ? sel : 0];
    return f;
}

}  // namespace

// presetSrc — «Откуда» заранее (из окна теневых копий); avoid — том, на который нельзя писать (исходный том снимка:
// запись туда может вытеснить сами теневые копии).
void RescueCopyDialog(const std::string* presetSrc, char avoid) {
    if (UiRunning()) { MessageBoxW(g_ui.main, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    static RescueOptions last;   // параметры запоминаются до конца сеанса
    static bool have = false;
    std::string src = presetSrc ? *presetSrc : last.src, dst = last.dst;
    if (!have) {   // по умолчанию — папка пользователей выбранной Windows
        Target t = UiCurrentTarget();
        if (t.valid) {
            std::string u = rescue::JoinPath(t.root, "Users");
            if (IsDir(u)) src = u;
        }
        if (!src.empty()) dst = RescueSuggestDest(src);
    }
    if (presetSrc && (dst.empty() || (avoid && !dst.empty() && toupper((unsigned char)dst[0]) == avoid))) {
        dst = RescueSuggestDest(avoid ? std::string(1, avoid) + ":\\" : src);
    }
    int sRet = 0, sTo = 0, sLim = 0;
    for (int i = 0; i < 4; ++i) if (kRetriesVal[i] == last.retries) sRet = i;
    for (int i = 0; i < 4; ++i) if (kTimeoutVal[i] == last.timeoutSec) sTo = i;
    for (int i = 0; i < 3; ++i) if (kLimitVal[i] == last.maxBadPerFile) sLim = i;
    for (;;) {
        std::vector<ui::FormField> f;
        ui::FormField a;
        a.label = L"Откуда — папка или файл (источник только читается):";
        a.value = WRaw(src);
        a.pickMenu = 1;   // правый клик / «Выбрать…»: папка, файл, диски и их папки Users
        a.emphasis = true;
        f.push_back(a);
        ui::FormField b;
        b.label = L"Куда — папка на ДРУГОМ физическом диске (флешка, внешний диск):";
        b.value = WRaw(dst);
        b.pickMenu = 2;   // правый клик / «Выбрать…»: папка или диск (без CD/DVD)
        b.emphasis = true;
        b.tone = 1;       // сюда пишется — оранжевая подпись
        f.push_back(b);
        f.push_back(Choice(L"Что копировать:", kWhat, last.onlyDocs ? 1 : 0));
        f.push_back(Choice(L"Порядок (если диск умрёт посередине — важное уже спасено):", kOrder, last.priority ? 0 : 1));
        f.push_back(Choice(L"Повторы нечитаемого блока 4 КБ:", kRetries, sRet));
        f.push_back(Choice(L"Зависшее чтение прерывать через:", kTimeout, sTo));
        f.push_back(Choice(L"Лимит нечитаемого на файл (дальше файл не читается):", kLimit, sLim));
        f.push_back(Choice(L"Если файл уже есть в приёмнике:", kExisting, last.overwrite ? 1 : 0));
        f.push_back(Choice(L"Проверка копии:", kVerify, last.verify ? 0 : 1));
        ui::FormStyle fs;
        fs.big = true;
        fs.note = L"Источник только читается. Копия пишется на ДРУГОЙ физический диск: запись на больной диск может затереть то, что ещё можно спасти. Нечитаемые места заменяются нулями и попадают в отчёт; копия сверяется по SHA-256.";
        fs.okText = L"Начать копирование";
        if (!ui::FormDialog(g_ui.main, L"Копировать файлы с проверкой (спасение данных)", f, fs)) return;
        RescueOptions o;
        o.src = RescueCleanPath(U(f[0].value));
        o.dst = RescueCleanPath(U(f[1].value));
        o.onlyDocs = Pick(kWhat, f[2].value) == 1;
        o.priority = Pick(kOrder, f[3].value) == 0;
        sRet = Pick(kRetries, f[4].value);
        sTo = Pick(kTimeout, f[5].value);
        sLim = Pick(kLimit, f[6].value);
        o.retries = kRetriesVal[sRet];
        o.timeoutSec = kTimeoutVal[sTo];
        o.maxBadPerFile = kLimitVal[sLim];
        o.overwrite = Pick(kExisting, f[7].value) == 1;
        o.verify = Pick(kVerify, f[8].value) == 0;
        src = o.src;
        dst = o.dst;
        if (!src.empty() && dst.empty()) dst = RescueSuggestDest(src);
        std::string why = RescueCheckPaths(o);
        if (why.empty() && avoid && o.dst.size() >= 2 && o.dst[1] == ':' && toupper((unsigned char)o.dst[0]) == avoid)
            why = std::string("Приёмник на том же томе ") + avoid + ":, с которого снимок. Запись туда может вытеснить теневые копии (им не хватит места) — выберите другой диск.";
        if (!why.empty()) {
            MessageBoxW(g_ui.main, W(why).c_str(), L"Копировать файлы с проверкой", MB_OK | MB_ICONWARNING);
            continue;   // форма открывается снова с введёнными значениями
        }
        last = o;
        have = true;
        UiStartJob("rescuecopy", "Копирование файлов с проверкой (спасение данных)", [o](Ctx& c) { RescueCopyRun(c, o); });
        return;
    }
}

void OpenRescueCopy() { RescueCopyDialog(nullptr, 0); }

void OpenRescueImage() {
    if (UiRunning()) { MessageBoxW(g_ui.main, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    std::string err;
    std::vector<ImageSource> srcs = ImageListSources(err);
    if (srcs.empty()) { MessageBoxW(g_ui.main, W(err).c_str(), L"Создать образ диска", MB_OK | MB_ICONWARNING); return; }
    static ImageOptions last;   // параметры запоминаются до конца сеанса
    static int sScr = 0, sTo = 0, sHash = 0, sArea = 0;
    int sSrc = 0;
    for (size_t i = 0; i < srcs.size(); ++i) if (srcs[i].path == last.src.path && srcs[i].size == last.src.size) sSrc = (int)i;
    std::string dst = last.dstFolder;
    for (;;) {
        std::vector<ui::FormField> f;
        ui::FormField a;
        a.label = L"Что снимать — диск целиком или том (только чтение):";
        a.kind = 2;
        for (auto& x : srcs) a.options.push_back(WRaw(x.title));
        a.value = a.options[(size_t)sSrc];
        a.emphasis = true;
        f.push_back(a);
        ui::FormField b;
        b.label = L"Куда — папка на ДРУГОМ физическом диске (NTFS или exFAT, места — не меньше размера источника):";
        b.value = WRaw(dst.empty() ? ImageSuggestDest(srcs[(size_t)sSrc]) : dst);
        b.pickMenu = 2;
        b.emphasis = true;
        b.tone = 1;   // сюда пишется — оранжевая подпись
        f.push_back(b);
        f.push_back(Choice(L"Что читать:", kImgArea, sArea));
        f.push_back(Choice(L"Плохие места (после быстрого прохода по всему диску):", kScrape, sScr));
        f.push_back(Choice(L"Зависшее чтение прерывать через:", kImgTimeout, sTo));
        f.push_back(Choice(L"В конце:", kImgHash, sHash));
        ui::FormStyle fs;
        fs.big = true;
        fs.note = L"Больной диск читается один раз и только на чтение. Образ (.img) пишется на ДРУГОЙ физический диск — места нужно не меньше размера источника. «Стоп» можно нажать в любой момент: повторный запуск продолжит по карте.";
        fs.okText = L"Снять образ";
        if (!ui::FormDialog(g_ui.main, L"Создать образ диска (спасение данных)", f, fs)) return;
        for (size_t i = 0; i < srcs.size(); ++i) if (f[0].value == WRaw(srcs[i].title)) sSrc = (int)i;
        sArea = Pick(kImgArea, f[2].value);
        sScr = Pick(kScrape, f[3].value);
        sTo = Pick(kImgTimeout, f[4].value);
        sHash = Pick(kImgHash, f[5].value);
        ImageOptions o;
        o.src = srcs[(size_t)sSrc];
        o.dstFolder = RescueCleanPath(U(f[1].value));
        dst = o.dstFolder;
        o.scrape = sScr != 2;
        o.retries = sScr == 1 ? 3 : 1;
        o.timeoutSec = kImgTimeoutVal[sTo];
        o.hash = sHash == 0;
        o.usedOnly = sArea == 1;
        if (o.dstFolder.empty()) o.dstFolder = ImageSuggestDest(o.src);
        o.file = rescue::JoinPath(o.dstFolder, ImageFileName(o.src));
        // уже есть образ этого источника с картой — продолжить?
        std::string info = ImageResumeInfo(o);
        if (!info.empty()) {
            std::string q = "В папке уже есть образ этого источника:\n" + o.file + "\n\nПо карте: " + info +
                            ".\n\nДа — продолжить с места остановки (уже прочитанное не читается снова).\nНет — начать новый образ (с другим именем).\nОтмена — вернуться к параметрам.";
            int ans = MessageBoxW(g_ui.main, W(q).c_str(), L"Создать образ диска", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (ans == IDCANCEL) continue;
            if (ans == IDYES) o.resume = true;
            else o.file = o.file.substr(0, o.file.size() - 4) + "_" + Stamp() + ".img";
        } else if (GetFileAttributesW(WRaw(o.file).c_str()) != INVALID_FILE_ATTRIBUTES) {
            o.file = o.file.substr(0, o.file.size() - 4) + "_" + Stamp() + ".img";   // файл без карты — не трогаем
        }
        std::string why = ImageCheck(o);
        if (!why.empty()) {
            MessageBoxW(g_ui.main, W(why).c_str(), L"Создать образ диска", MB_OK | MB_ICONWARNING);
            continue;
        }
        if (o.src.system &&
            MessageBoxW(g_ui.main, L"Это диск с работающей Windows: файлы меняются во время чтения, и образ получится несогласованным.\n\nДля спасения данных надёжнее загрузиться с флешки WinPE (вкладка «2 Не загружается») и снимать образ оттуда.\n\nВсё равно продолжить?",
                        L"Создать образ диска", MB_YESNO | MB_ICONWARNING) != IDYES)
            continue;
        last = o;
        UiStartJob("rescueimage", "Создание образа диска (спасение данных)", [o](Ctx& c) { ImageRun(c, o); });
        return;
    }
}

// «Подключить образ (.img) как диск…»: если что-то уже подключено — предложить отключить.
void OpenImageAttach() {
    if (UiRunning()) { MessageBoxW(g_ui.main, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    std::vector<std::string> att = ImageAttachedList();
    if (!att.empty()) {
        std::string list;
        for (auto& a : att) list += "\n• " + a;
        int ans = MessageBoxW(g_ui.main, W("Подключено только для чтения:" + list + "\n\nДа — отключить (файлы образов вернутся в исходный вид).\nНет — подключить ещё один образ.\nОтмена — ничего не делать.").c_str(),
                              L"Подключить образ как диск", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (ans == IDCANCEL) return;
        if (ans == IDYES) {
            UiStartJob("imagedetach", "Отключение образа", [](Ctx& c) { ImageDetachAll(&c); });
            return;
        }
    }
    wchar_t file[MAX_PATH * 2] = L"";
    std::wstring filt = TrW(L"Образы дисков (*.img, *.dd, *.raw, *.bin, *.001)") + std::wstring(1, L'\0') + L"*.img;*.dd;*.raw;*.bin;*.ima;*.001;*.vhd" + std::wstring(1, L'\0') +
                        TrW(L"Все файлы (*.*)") + std::wstring(1, L'\0') + L"*.*" + std::wstring(1, L'\0');
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = g_ui.main;
    o.lpstrFilter = filt.c_str();
    o.lpstrFile = file;
    o.nMaxFile = (DWORD)(sizeof file / sizeof file[0]);
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
    if (!GetOpenFileNameW(&o)) return;
    std::string path = U(file);
    uint64_t ds = 0;
    bool ours = false;
    if (!ImageHasVhdFooter(path, ds, ours)) {
        std::string q = "Образ будет подключён как диск только для чтения:\n" + path +
                        "\n\nДля этого в конец файла временно дописываются 512 байт (служебный хвост VHD) и рядом создаётся ссылка «" + path.substr(path.find_last_of('\\') + 1) +
                        ".vhd». При отключении — этой же кнопкой или при выходе из программы — всё убирается, и файл снова совпадает с SHA-256.\n\nПодключить?";
        if (MessageBoxW(g_ui.main, W(q).c_str(), L"Подключить образ как диск", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    }
    UiStartJob("imageattach", "Подключение образа как диска", [path](Ctx& c) { ImageAttach(c, path); });
}

// ---- окно «Теневые копии (предыдущие версии файлов)» ----------------------------------------------------------

namespace {
enum { SH_NOTE = 8101, SH_LIST, SH_STATUS, SH_B0 = 8120 };
enum { SB_OPEN, SB_COPY, SB_REFRESH, SB_CLOSE, SB_COUNT };
struct ShSt {
    HWND wnd = nullptr, note = nullptr, list = nullptr, status = nullptr, btn[SB_COUNT] = {};
    std::vector<ShadowCopy> items;
};
ShSt SQ;
HFONT ShFont(double scale, int weight) {
    LOGFONTW lf{};
    GetObjectW(g_ui.font, sizeof lf, &lf);
    lf.lfHeight = (LONG)(lf.lfHeight * scale);
    lf.lfWeight = weight;
    return CreateFontIndirectW(&lf);
}
int ShSel() { return SQ.list ? ListView_GetNextItem(SQ.list, -1, LVNI_SELECTED) : -1; }
void ShStatus(const std::string& s) { SetWindowTextW(SQ.status, W(s).c_str()); }
void ShFill() {
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    std::string note;
    SQ.items = ShadowList(note);
    SetCursor(old);
    ListView_DeleteAllItems(SQ.list);
    for (size_t i = 0; i < SQ.items.size(); ++i) {
        const ShadowCopy& sc = SQ.items[i];
        std::wstring c0 = WRaw(sc.letter ? std::string(1, sc.letter) + ":" : Tr("том без буквы"));
        std::wstring c1 = WRaw(sc.created.empty() ? Tr("неизвестна") : sc.created);
        std::wstring c2 = WRaw(Tr(fmt("снимок %d", sc.number)) + "  —  " + sc.device);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = (int)i;
        it.pszText = (LPWSTR)c0.c_str();
        ListView_InsertItem(SQ.list, &it);
        ListView_SetItemText(SQ.list, (int)i, 1, (LPWSTR)c1.c_str());
        ListView_SetItemText(SQ.list, (int)i, 2, (LPWSTR)c2.c_str());
    }
    if (!SQ.items.empty()) ListView_SetItemState(SQ.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    if (SQ.items.empty()) { ShStatus(note); return; }
    std::string st = fmt("Снимков: %zu. Выберите снимок с нужной датой: «Открыть в проводнике» — посмотреть файлы, «Копировать файлы из снимка…» — забрать их с проверкой.", SQ.items.size());
    ShStatus(note.empty() ? st : Tr(st) + " " + Tr(note));
}
void ShOpen() {
    int i = ShSel();
    if (i < 0 || i >= (int)SQ.items.size()) { ShStatus("Выберите снимок в списке."); return; }
    const ShadowCopy& sc = SQ.items[(size_t)i];
    std::string link, err;
    if (!ShadowLink(sc, link, err)) { ShStatus("Не удалось открыть снимок: " + err); return; }
    // Проводник Windows — только если он есть (в WinPE/WinRE его нет) и снимок открыт через папку-ссылку;
    // иначе — встроенный офлайн-проводник: он понимает и путь устройства снимка (GLOBALROOT).
    wchar_t wd[MAX_PATH] = L"";
    GetWindowsDirectoryW(wd, MAX_PATH);
    bool shell = link != sc.device && GetFileAttributesW((std::wstring(wd) + L"\\explorer.exe").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (shell && (INT_PTR)ShellExecuteW(SQ.wnd, L"open", WRaw(link).c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32) {
        ShStatus("Снимок открыт в проводнике: " + link + " — это ссылка на снимок только для чтения; она убирается при выходе из программы. Нужные файлы копируйте на другой диск.");
        return;
    }
    ui::OpenOfflineExplorerAt(link);
    ShStatus("Снимок открыт во встроенном офлайн-проводнике: " + link + " — только чтение. Нужные файлы забирайте кнопкой «Копировать файлы из снимка…» на другой диск.");
}
void ShCopy() {
    int i = ShSel();
    if (i < 0 || i >= (int)SQ.items.size()) { ShStatus("Выберите снимок в списке."); return; }
    const ShadowCopy& sc = SQ.items[(size_t)i];
    // снимок — через папку-ссылку: её подпапки и файлы выбираются обычными окнами «Выбрать папку / файл»
    std::string link, err;
    if (!ShadowLink(sc, link, err)) { ShStatus("Не удалось открыть снимок: " + err); return; }
    std::string users = link + (link.back() == '\\' ? "" : "\\") + "Users";
    DWORD a = GetFileAttributesW(WRaw(users).c_str());
    std::string src = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? users : link;
    if (link == sc.device)
        ShStatus("Снимок открыт по пути " + link + " (в WinPE папку-ссылку сделать нельзя). Нужную папку можно дописать к пути в поле «Откуда» или найти во встроенном офлайн-проводнике («Открыть в проводнике») и вставить её путь.");
    else
        ShStatus("Снимок открыт как папка " + link + ": в окне копирования «Выбрать…» → «Выбрать папку…» или «Выбрать файл…» начинается внутри снимка — выберите только нужное.");
    RescueCopyDialog(&src, sc.letter);
}
void ShLayout() {
    RECT rc;
    GetClientRect(SQ.wnd, &rc);
    int W_ = rc.right, H_ = rc.bottom, m = ui::S(10), bh = ui::S(36), gap = ui::S(8);
    ui::Place(SQ.note, m, m, W_ - 2 * m, ui::S(64));
    int y = m + ui::S(72);
    int listH = H_ - y - m - bh - ui::S(32);
    ui::Place(SQ.list, m, y, W_ - 2 * m, std::max(ui::S(120), listH));
    y += std::max(ui::S(120), listH) + ui::S(6);
    ui::Place(SQ.status, m, y, W_ - 2 * m, ui::S(22));
    y += ui::S(26);
    int ws[SB_COUNT] = {ui::S(230), ui::S(290), ui::S(180), ui::S(140)}, x = m;
    for (int k = 0; k < SB_COUNT; ++k) {
        if (k == SB_CLOSE) x = W_ - m - ws[k];
        ui::Place(SQ.btn[k], x, y, ws[k], bh);
        x += ws[k] + gap;
    }
}
LRESULT CALLBACK ShProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (SQ.btn[SB_CLOSE]) ShLayout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = ui::S(900); mm->ptMinTrackSize.y = ui::S(420); return 0; }
        case WM_DRAWITEM: if (ui::DrawToolButton(lp)) return TRUE; break;
        case WM_CTLCOLORSTATIC:
            if ((HWND)lp == SQ.note) {
                static HBRUSH gb = CreateSolidBrush(RGB(232, 245, 236));
                SetBkColor((HDC)wp, RGB(232, 245, 236));
                SetTextColor((HDC)wp, RGB(20, 100, 50));
                return (LRESULT)gb;
            }
            if ((HWND)lp == SQ.status) { SetBkMode((HDC)wp, TRANSPARENT); SetTextColor((HDC)wp, RGB(26, 103, 210)); return (LRESULT)GetSysColorBrush(COLOR_BTNFACE); }
            break;
        case WM_COMMAND:
            switch (LOWORD(wp) - SH_B0) {
                case SB_OPEN: ShOpen(); return 0;
                case SB_COPY: ShCopy(); return 0;
                case SB_REFRESH: ShFill(); return 0;
                case SB_CLOSE: DestroyWindow(h); return 0;
            }
            return 0;
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom == SQ.list && nh->code == NM_DBLCLK) { ShOpen(); return 0; }
            return 0;
        }
        case WM_DESTROY: SQ.wnd = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
}  // namespace

void OpenShadowCopies() {
    if (SQ.wnd) { ShowWindow(SQ.wnd, SW_RESTORE); SetForegroundWindow(SQ.wnd); return; }
    ui::RegisterOnce(L"WRShadow", ShProc);
    SQ = ShSt();
    SQ.wnd = CreateWindowExW(0, L"WRShadow", L"Теневые копии — предыдущие версии файлов (только чтение)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             ui::S(1040), ui::S(560), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = SQ.wnd;
    SQ.note = ui::Mk(h, L"STATIC", L"Теневые копии — снимки томов, которые Windows делает при точках восстановления и для «Предыдущих версий». В снимке файлы такие, какими были на его дату: даже удалённые позже, перезаписанные или испорченные (в том числе шифровальщиком, если он не удалил снимки). Снимки только читаются; копируйте из них на другой диск.",
                     SS_LEFT | SS_NOPREFIX, SH_NOTE);
    static HFONT big = ShFont(1.12, FW_SEMIBOLD), note = ShFont(1.05, FW_NORMAL), statFont = ShFont(1.05, FW_SEMIBOLD);
    SendMessageW(SQ.note, WM_SETFONT, (WPARAM)note, TRUE);
    SQ.list = ui::Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, SH_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(SQ.list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    SendMessageW(SQ.list, WM_SETFONT, (WPARAM)big, TRUE);
    const wchar_t* cols[] = {L"Том", L"Дата снимка", L"Снимок"};
    int cw[] = {ui::S(120), ui::S(230), ui::S(640)};
    for (int i = 0; i < 3; ++i) {
        std::wstring t = TrW(cols[i]);
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (LPWSTR)t.c_str();
        c.cx = cw[i];
        ListView_InsertColumn(SQ.list, i, &c);
    }
    SQ.status = ui::Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, SH_STATUS);
    SendMessageW(SQ.status, WM_SETFONT, (WPARAM)statFont, TRUE);
    const wchar_t* bt[] = {L"Открыть в проводнике", L"Копировать файлы из снимка…", L"Обновить список", L"Закрыть"};
    ui::Tone tn[] = {ui::Tone::Teal, ui::Tone::Green, ui::Tone::Gray, ui::Tone::Gray};
    for (int i = 0; i < SB_COUNT; ++i) SQ.btn[i] = ui::MkBtn(h, bt[i], SH_B0 + i, tn[i]);
    ShLayout();
    ShowWindow(h, SW_SHOW);
    ShFill();
}

// ---- мастер «Что случилось с файлами?» ----------------------------------------------------------------------

namespace {
enum { GD_RULE = 8201, GD_LIST, GD_TITLE, GD_WHAT, GD_LDONT, GD_DONT, GD_B0 = 8220 };
enum { GB_ACT1, GB_ACT2, GB_CLOSE, GB_COUNT };
struct GdSt {
    HWND wnd = nullptr, rule = nullptr, list = nullptr, title = nullptr, what = nullptr, ldont = nullptr, dont = nullptr, btn[GB_COUNT] = {};
    int cur = -1;
};
GdSt GQ;

void GdRun(const char* a) {
    if (!a) return;
    std::string s = a;
    if (s == "undelete") OpenUndelete();
    else if (s == "undelete-carve") OpenUndeleteAs(1);
    else if (s == "undelete-lost") OpenUndeleteAs(2);
    else if (s == "undelete-image") OpenUndeleteAs(3);
    else if (s == "rescueimage") OpenRescueImage();
    else if (s == "rescuecopy") OpenRescueCopy();
    else if (s == "shadows") OpenShadowCopies();
    else if (s == "imageattach") OpenImageAttach();
    else if (s == "winpeusb") OpenWinPeBuilder();
}
void GdShow(int i) {
    int n = 0;
    const guide::Situation* g = guide::Situations(n);
    if (i < 0 || i >= n) return;
    GQ.cur = i;
    SetWindowTextW(GQ.title, W(g[i].title).c_str());
    SetWindowTextW(GQ.what, W(g[i].what).c_str());
    SetWindowTextW(GQ.dont, W(g[i].dont).c_str());
    SetWindowTextW(GQ.btn[GB_ACT1], W(g[i].label1).c_str());
    SetWindowTextW(GQ.btn[GB_ACT2], g[i].act2 ? W(g[i].label2).c_str() : L"");
    ShowWindow(GQ.btn[GB_ACT2], g[i].act2 ? SW_SHOW : SW_HIDE);
    for (HWND x : {GQ.title, GQ.what, GQ.ldont, GQ.dont, GQ.btn[GB_ACT1]}) ShowWindow(x, SW_SHOW);
    for (HWND x : {GQ.btn[GB_ACT1], GQ.btn[GB_ACT2]}) InvalidateRect(x, nullptr, TRUE);
}
void GdLayout() {
    RECT rc;
    GetClientRect(GQ.wnd, &rc);
    int W_ = rc.right, H_ = rc.bottom, m = ui::S(12), bh = ui::S(40), gap = ui::S(10);
    int n = 0;
    guide::Situations(n);
    ui::Place(GQ.rule, m, m, W_ - 2 * m, ui::S(46));
    int y = m + ui::S(54);
    int listH = std::min(ui::S(34) * n + ui::S(6), std::max(ui::S(150), H_ / 2 - y));
    ui::Place(GQ.list, m, y, W_ - 2 * m, listH);
    ListView_SetColumnWidth(GQ.list, 0, W_ - 2 * m - ui::S(26));
    y += listH + ui::S(10);
    ui::Place(GQ.title, m, y, W_ - 2 * m, ui::S(28));
    y += ui::S(32);
    int rest = H_ - y - m - bh - ui::S(14);   // what + «Чего не делать» + dont
    int whatH = std::max(ui::S(70), rest * 55 / 100), dontH = std::max(ui::S(56), rest - whatH - ui::S(28));
    ui::Place(GQ.what, m, y, W_ - 2 * m, whatH);
    y += whatH + ui::S(4);
    ui::Place(GQ.ldont, m, y, W_ - 2 * m, ui::S(22));
    y += ui::S(24);
    ui::Place(GQ.dont, m, y, W_ - 2 * m, dontH);
    y = H_ - m - bh;
    int w1 = ui::S(330), w2 = ui::S(300), wc = ui::S(140);
    ui::Place(GQ.btn[GB_ACT1], m, y, w1, bh);
    ui::Place(GQ.btn[GB_ACT2], m + w1 + gap, y, w2, bh);
    ui::Place(GQ.btn[GB_CLOSE], W_ - m - wc, y, wc, bh);
}
LRESULT CALLBACK GdProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SIZE: if (GQ.btn[GB_CLOSE]) GdLayout(); return 0;
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = ui::S(860); mm->ptMinTrackSize.y = ui::S(620); return 0; }
        case WM_DRAWITEM: if (ui::DrawToolButton(lp)) return TRUE; break;
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)wp;
            HWND c = (HWND)lp;
            if (c == GQ.rule) {
                static HBRUSH gb = CreateSolidBrush(RGB(232, 245, 236));
                SetBkColor(dc, RGB(232, 245, 236));
                SetTextColor(dc, RGB(20, 100, 50));
                return (LRESULT)gb;
            }
            if (c == GQ.dont) {
                static HBRUSH ob = CreateSolidBrush(RGB(255, 242, 224));
                SetBkColor(dc, RGB(255, 242, 224));
                SetTextColor(dc, RGB(150, 65, 0));
                return (LRESULT)ob;
            }
            if (c == GQ.title || c == GQ.ldont) {
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, c == GQ.title ? RGB(26, 103, 210) : RGB(190, 80, 0));
                return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
            }
            break;
        }
        case WM_COMMAND: {
            int n = 0;
            const guide::Situation* g = guide::Situations(n);
            switch (LOWORD(wp) - GD_B0) {
                case GB_ACT1: if (GQ.cur >= 0 && GQ.cur < n) GdRun(g[GQ.cur].act1); return 0;
                case GB_ACT2: if (GQ.cur >= 0 && GQ.cur < n) GdRun(g[GQ.cur].act2); return 0;
                case GB_CLOSE: DestroyWindow(h); return 0;
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->hwndFrom != GQ.list) return 0;
            if (nh->code == LVN_ITEMCHANGED) {
                auto* lv = (NMLISTVIEW*)lp;
                if ((lv->uNewState & LVIS_SELECTED) && !(lv->uOldState & LVIS_SELECTED)) GdShow(lv->iItem);
                return 0;
            }
            if (nh->code == NM_DBLCLK) {   // двойной щелчок — главное действие
                int n = 0;
                const guide::Situation* g = guide::Situations(n);
                if (GQ.cur >= 0 && GQ.cur < n) GdRun(g[GQ.cur].act1);
                return 0;
            }
            return 0;
        }
        case WM_DESTROY: GQ.wnd = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
}  // namespace

void OpenRescueGuide() {
    if (GQ.wnd) { ShowWindow(GQ.wnd, SW_RESTORE); SetForegroundWindow(GQ.wnd); return; }
    ui::RegisterOnce(L"WRRescueGuide", GdProc);
    GQ = GdSt();
    GQ.wnd = CreateWindowExW(0, L"WRRescueGuide", L"Что случилось с файлами? — мастер спасения данных (F1 — справка)", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, ui::S(1060), ui::S(760), g_ui.main, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = GQ.wnd;
    static HFONT big = ShFont(1.18, FW_SEMIBOLD), head = ShFont(1.25, FW_BOLD), note = ShFont(1.06, FW_NORMAL), semi = ShFont(1.06, FW_SEMIBOLD);
    GQ.rule = ui::Mk(h, L"STATIC", W(guide::GoldenRule()).c_str(), SS_LEFT | SS_NOPREFIX, GD_RULE);
    SendMessageW(GQ.rule, WM_SETFONT, (WPARAM)semi, TRUE);
    GQ.list = ui::Mk(h, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER | WS_TABSTOP, GD_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(GQ.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SendMessageW(GQ.list, WM_SETFONT, (WPARAM)big, TRUE);
    LVCOLUMNW col{};
    col.mask = LVCF_WIDTH;
    col.cx = ui::S(980);
    ListView_InsertColumn(GQ.list, 0, &col);
    int n = 0;
    const guide::Situation* g = guide::Situations(n);
    for (int i = 0; i < n; ++i) {
        std::wstring t = W(std::string(g[i].title));
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.pszText = (LPWSTR)t.c_str();
        ListView_InsertItem(GQ.list, &it);
    }
    GQ.title = ui::Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, GD_TITLE);
    SendMessageW(GQ.title, WM_SETFONT, (WPARAM)head, TRUE);
    GQ.what = ui::Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, GD_WHAT);
    SendMessageW(GQ.what, WM_SETFONT, (WPARAM)note, TRUE);
    GQ.ldont = ui::Mk(h, L"STATIC", L"Чего не делать:", SS_LEFT | SS_NOPREFIX, GD_LDONT);
    SendMessageW(GQ.ldont, WM_SETFONT, (WPARAM)semi, TRUE);
    GQ.dont = ui::Mk(h, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, GD_DONT);
    SendMessageW(GQ.dont, WM_SETFONT, (WPARAM)note, TRUE);
    const wchar_t* bt[] = {L"", L"", L"Закрыть"};
    ui::Tone tn[] = {ui::Tone::Green, ui::Tone::Teal, ui::Tone::Gray};
    for (int i = 0; i < GB_COUNT; ++i) GQ.btn[i] = ui::MkBtn(h, bt[i], GD_B0 + i, tn[i]);
    SetWindowTextW(GQ.title, L"Выберите ситуацию в списке — здесь появится, что делать и какой инструмент открыть.");
    for (HWND x : {GQ.what, GQ.ldont, GQ.dont, GQ.btn[GB_ACT1], GQ.btn[GB_ACT2]}) ShowWindow(x, SW_HIDE);   // до выбора ситуации
    GdLayout();
    ShowWindow(h, SW_SHOW);
    SetFocus(GQ.list);
}

}  // namespace wr
