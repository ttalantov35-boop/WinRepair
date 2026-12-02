// WinRepair Toolkit - native Win32 GUI (no .NET / PowerShell / VC++ runtime required).
#include "win/integrity.h"
#include "win/backups.h"
#include "ui_theme.h"
#include <richedit.h>
#include <set>
#include "win/app.h"
#include "modules/catalog.h"
#include "modules/bcd.h"
#include "modules/winre.h"
#include "modules/playbook.h"
#include "modules/undo.h"
#include "ui_tools_common.h"
#include "ui_tools.h"

#include <cctype>
#include <cstring>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")

using namespace wr;
namespace wr {
void OpenServicesTool();   // службы и драйверы (ui_services.cpp)
namespace ui {
bool EnterClicksButton(const MSG& msg);   // ui_common.cpp — управление с клавиатуры
bool ToolWindowKeys(MSG& msg);
HWND ArrowNeighbor(HWND root, HWND from, UINT vk, bool (*accept)(HWND));
void FocusWithCues(HWND h);
} }

namespace {

enum {
    WM_APP_LOG = WM_APP + 1, WM_APP_STATUS, WM_APP_DONE, WM_APP_ASK = WM_APP + 10, WM_APP_CONFIRM, WM_APP_OPENWIN, WM_APP_SYMPTOM, WM_APP_FINDRUN, WM_APP_QUICKCHECK,
    IDC_BANNER = 100, IDC_TARGET, IDC_REFRESH, IDC_DAYS, IDC_EXT, IDC_FORCE, IDC_HOST, IDC_PORT, IDC_SOURCE,
    IDC_TAB, IDC_LOG, IDC_CANCEL, IDC_OPENREP, IDC_OPENLOG, IDC_SAVELOG, IDC_CLEAR, IDC_COPYLOG, IDC_PROG, IDC_STATUS,
    IDC_L1, IDC_L2, IDC_L3, IDC_L4, IDC_L5, IDC_L6, IDC_DESC, IDC_UNDO, IDC_ABOUT, IDC_ACTION0 = 1000,
    IDC_CAT_LIST = 2001, IDC_CAT_FILTER, IDC_CAT_RUN, IDC_CAT_CLOSE, IDC_CAT_DESC, IDC_CAT_E0 = 2010, IDC_CAT_L0 = 2020, IDC_CAT_FIND = 2030, IDC_LANG = 2040, IDC_EXIT = 2050, IDC_HELPBTN = 2060, IDC_WHAT = 2070, IDC_SYM0 = 2080, IDC_FINDBTN = 2090, IDC_FIND_EDIT = 2091, IDC_FIND_LIST = 2092, IDC_MODE = 2100, IDC_RECENT = 2110, IDC_RECENT0 = 2120
};

struct Action {
    const wchar_t* text;
    int tab;
    ModuleFn fn;
    const char* name;
    const wchar_t* confirm;  // non-null => mutating, ask first
};

void ShowAbout();
void OpenUndoSession();
void OpenLastReport();
void OpenCatalog();
void ChangeLanguage();
void PutClipboard(const std::wstring& txt);
LRESULT CALLBACK LogSubProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
void QuickCmd(int no);
Target CurrentTarget();
const wchar_t* UnavailReason(const char* name);
void RefreshAvailability();
void RememberRecent(const char* name);

// Простой режим: на вкладках только основные кнопки, без параметров; эксперт — все. Ctrl+F ищет по всем.
bool g_simple = false;
bool ExpertOnly(const char* name) {
    static const char* k[] = {"playbooks", "system", "bcd", "secureboot", "winre-menu", "winpeusb", "dump", "memory", "events",
                              "autoruns", "partition", "rescueimage", "imageattach", "registry", "cmd", "catalog", "restore-info", "backups"};
    for (auto n : k) if (!strcmp(n, name)) return true;
    return false;
}

const wchar_t* kTabs[] = {L"1 Старт", L"2 Не загружается", L"3 Синий экран и сбои", L"4 Windows сбоит", L"5 Диски и данные", L"6 Доступ и откат"};

const wchar_t* kStageNote[] = {
    L"Начните здесь: кнопка «Что случилось? ▾» или мастер по симптому. Полная диагностика ничего не меняет.",
    L"Windows не загружается: проверка загрузки только читает; загрузчик, WinRE и обновления меняют систему — читайте подсказки.",
    L"Синий экран и сбои: дампы, драйверы, память, журналы. Отключение служб и драйверов — с возвратом.",
    L"Сначала проверка (без изменений), потом ремонт: он меняет систему и просит подтверждение.",
    L"Диски и данные: проверка дисков только читает; спасение данных ничего не пишет на повреждённый диск.",
    L"Доступ и откат: пароль и реестр меняют систему — сначала точка восстановления. Здесь же точки, копии и журналы.",
};

// Отменить отложенные операции обновления — исправление №16 мастера (DISM /RevertPendingActions).
void ModPendingRevert(Ctx& c) {
    c.opt.fixIds = {16};
    ModFixes(c);
}

Action kActions[] = {
    // ---- 1 Старт ----
    {L"Мастер «Что случилось?» (диагностика по симптому)…", 0, nullptr, "triage", nullptr},
    {L"Сценарии ремонта (playbooks)…", 0, nullptr, "playbooks", nullptr},
    {L"Полная диагностика + HTML-отчёт", 0, ModFull, "full", nullptr},
    {L"Сведения о системе (подробно, датчики)…", 0, nullptr, "sysinfo", nullptr},
    {L"Снимок системы", 0, ModSystem, "system", nullptr},
    {L"Открыть последний HTML-отчёт", 0, nullptr, "open-report", nullptr},
    // ---- 2 Не загружается ----
    {L"Загрузка (BCD / GPT / WinRE)", 1, ModBoot, "boot", nullptr},
    {L"BCD / Загрузка: хранилище, записи, режимы…", 1, nullptr, "bcd", nullptr},
    {L"Раздел EFI: место, перенос файлов, ошибка 0x800f0922…", 1, nullptr, "sysrepair-esp", nullptr},
    {L"Обновления Windows: просмотр, удаление, пауза…", 1, nullptr, "updates", nullptr},
    {L"Отменить отложенные операции обновления (DISM /RevertPendingActions)", 1, ModPendingRevert, "pending",
     L"Будет выполнено ИЗМЕНЯЮЩЕЕ действие:\nDISM /RevertPendingActions — отмена незавершённой установки обновлений (частая причина цикла «Отмена изменений»).\n\nПеред этим сохраняются копии кустов реестра. Продолжить?"},
    {L"Secure Boot: сертификаты 2023", 1, nullptr, "secureboot", nullptr},
    {L"WinRE: вход в среду восстановления, WinRE + WinRepair…", 1, nullptr, "winre", nullptr},
    {L"Выйти в штатное меню WinRE (RecEnv)…", 1, nullptr, "winre-menu", nullptr},
    {L"Создать загрузочную флешку WinPE с WinRepair…", 1, nullptr, "winpeusb", nullptr},
    // ---- 3 Синий экран и сбои ----
    {L"BSOD: события и дампы", 2, ModBsod, "bsod", nullptr},
    {L"Разбор дампов (заголовок + cdb)", 2, ModDump, "dump", nullptr},
    {L"Справочник кодов BSOD…", 2, nullptr, "bsodref", nullptr},
    {L"Службы и драйверы: отключение, недавно добавленные, фильтры устройств…", 2, nullptr, "services", nullptr},
    {L"Проверка памяти Windows: запланировать и результат…", 2, nullptr, "sysrepair-mem", nullptr},
    {L"Память (SMBIOS, диагностика)", 2, ModMemory, "memory", nullptr},
    {L"Драйверы и устройства с ошибками", 2, ModDrivers, "drivers", nullptr},
    {L"Ошибки System / Application", 2, ModEvents, "events", nullptr},
    // ---- 4 Windows сбоит ----
    {L"Проверка целостности (без изменений)", 3, ModIntegrity, "integrity", nullptr},
    {L"ИСПРАВИТЬ целостность (DISM + SFC)", 3, ModRepair, "repair",
     L"Будет выполнено ИЗМЕНЯЮЩЕЕ действие:\nDISM /RestoreHealth, затем sfc /scannow на выбранной ОС.\n\n"
     L"Операция может занять десятки минут. Перед ремонтом рекомендуется точка восстановления и резервная копия данных.\n\nПродолжить?"},
    {L"Пуск и панель задач: Проводник, перерегистрация, Магазин…", 3, nullptr, "sysrepair-shell", nullptr},
    {L"Печать: очередь, служба, модули печати…", 3, nullptr, "sysrepair-print", nullptr},
    {L"Сетевая диагностика", 3, ModNetwork, "network", nullptr},
    {L"Мастер исправлений после заражений…", 3, nullptr, "fixes", nullptr},
    {L"Автозагрузка и службы: текущая и офлайн-Windows (Autoruns + msconfig)…", 3, nullptr, "autoruns", nullptr},
    {L"Установленные приложения: текущая и офлайн-Windows (удалить программу)…", 3, nullptr, "apps", nullptr},
    {L"Профили пользователей: временный профиль, путь, права…", 3, nullptr, "profiles", nullptr},
    // ---- 5 Диски и данные ----
    {L"Диски, SMART, ошибки ФС", 4, ModDisk, "disk", nullptr},
    {L"Разделы диска (создать, удалить, форматировать)…", 4, nullptr, "partition", nullptr},
    {L"BitLocker и драйверы хранилища (диск не виден)…", 4, nullptr, "storagefix", nullptr},
    {L"Что случилось с файлами? Мастер спасения данных…", 4, nullptr, "rescueguide", nullptr},
    {L"Копировать файлы с проверкой (спасение данных)…", 4, nullptr, "rescuecopy", nullptr},
    {L"Создать образ диска (спасение данных)…", 4, nullptr, "rescueimage", nullptr},
    {L"Подключить образ (.img) как диск…", 4, nullptr, "imageattach", nullptr},
    {L"Теневые копии (предыдущие версии файлов)…", 4, nullptr, "shadows", nullptr},
    {L"Найти удалённые файлы…", 4, nullptr, "undelete", nullptr},
    {L"Офлайн-проводник: файлы выбранной Windows…", 4, nullptr, "explorer", nullptr},
    // ---- 6 Доступ и откат ----
    {L"Изменено WinRepair: что можно вернуть…", 5, nullptr, "changed", nullptr},
    {L"Снятие пароля и разблокировка учётных записей…", 5, nullptr, "password", nullptr},
    {L"Учётные записи: администраторы, включение, пароль…", 5, nullptr, "accounts", nullptr},
    {L"Реестр офлайн-Windows (просмотр и правка)…", 5, nullptr, "registry", nullptr},
    {L"Командная строка (администратор)…", 5, nullptr, "cmd", nullptr},
    {L"Каталог команд…", 5, nullptr, "catalog", nullptr},
    {L"Создать точку восстановления", 5, ModRestorePoint, "restorepoint",
     L"Будет создана точка восстановления Windows (изменяющее действие).\n\nПродолжить?"},
    {L"Точки восстановления: состояние", 5, nullptr, "restore-info", nullptr},
    {L"Восстановление системы: rstrui…", 5, nullptr, "rstrui", nullptr},
    {L"Резервные копии: просмотр и очистка…", 5, nullptr, "backups", nullptr},
    {L"Сохранить журналы и отчёты на диск…", 5, nullptr, "savedata", nullptr},
};
const int kActionCount = (int)(sizeof kActions / sizeof kActions[0]);

HWND g_wnd, g_tab, g_log, g_target, g_days, g_ext, g_force, g_host, g_port, g_source, g_prog, g_status, g_banner;
HWND g_modeBtn = nullptr;
HWND g_btn[kActionCount], g_cancelBtn, g_refreshBtn, g_lbl[6], g_hint, g_stage, g_undoBtn, g_aboutBtn;
HWND g_langBtn = nullptr, g_exitBtn = nullptr, g_helpBtn = nullptr, g_whatBtn = nullptr, g_findBtn = nullptr, g_recentBtn = nullptr;
HICON g_icon = nullptr;
bool g_logRich = false;
RECT g_targetFrame{};
std::vector<theme::Chip> g_chips;
std::wstring g_hdrSub;
HWND g_cat = nullptr, g_catList, g_catFilter, g_catDesc, g_catRun, g_catClose, g_catEd[6], g_catLb[6], g_catFind;
std::vector<std::string> g_bcdPaths;
std::vector<int> g_catMap;
std::vector<std::string> g_catCats;
HFONT g_font, g_mono;
int g_dpi = 96;
std::vector<Target> g_targets;
Results g_results;
std::atomic<bool> g_cancel(false);
bool g_running = false;
std::string g_lastOut, g_jobName;
ULONGLONG g_jobStart = 0;

int S(int v) { return MulDiv(v, g_dpi, 96); }

// What each command does (shown in the card under the tabs when the pointer is on a button)
struct ActionDesc { const char* name; const wchar_t* text; };
const ActionDesc kDescs[] = {
    {"sysrepair-shell", L"Не открывается «Пуск», пропала панель задач, не работают поиск или «Параметры»: перезапуск Проводника, перерегистрация оболочки, сброс кэша Магазина, AutoRestartShell. Только в работающей Windows."},
    {"sysrepair-print", L"Не печатает или служба печати останавливается: очистка зависшей очереди, отключение сторонних мониторов портов и обработчиков печати (с возвратом)."},
    {"sysrepair-esp", L"Раздел EFI: свободное место, перенос файлов производителя и старых загрузчиков в копию с возвратом, обход ошибки обновления 0x800f0922."},
    {"sysrepair-mem", L"Проверка памяти Windows: запланировать на следующую загрузку и прочитать результат из журнала. При синих экранах с разными кодами — сначала она."},
    {"pending", L"Отменяет незавершённую установку обновлений (DISM /RevertPendingActions, pending.xml) — частая причина цикла «Отмена изменений» и зависаний при загрузке. Перед этим сохраняются копии кустов реестра. Потребуется подтверждение."},
    {"changed", L"Всё, что WinRepair поменял в выбранной Windows и сохранил для возврата, в одном окне: типы запуска служб и драйверов, фильтры классов устройств, удалённые пакеты драйверов, файлы раздела EFI и EspPaddingPercent, отключённые модули печати, папки карантина WinRepair_Removed и журнал текущего сеанса. «Вернуть выбранное…» или «Вернуть всё…» — с подтверждением."},
    {"triage", L"Выберите, что случилось (не загружается, синий экран, медленно работает, нет сети и т. д.). Программа выполнит набор проверок только на чтение, покажет найденные проблемы по важности и предложит действие для каждой."},
    {"playbooks", L"Готовые пошаговые сценарии ремонта: ошибка 0x7B, зацикленное обновление, ремонт загрузки UEFI и другие. Перед запуском показывается весь план, каждый шаг, меняющий систему, подтверждается отдельно."},
    {"full", L"Запускает 9 диагностических модулей подряд, выставляет оценку состояния системы и сохраняет HTML-отчёт в папку отчётов. Ничего не изменяет."},
    {"open-report", L"Открывает в браузере последний сохранённый HTML-отчёт полной диагностики."},
    {"catalog", L"Каталог из 83 команд Windows (winver, systeminfo, sfc, DISM, bcdedit, diskpart, netsh и др.) с описанием, уровнем риска и точной командной строкой. Каждый запуск подтверждается отдельно."},
    {"about", L"Версия программы, разработчик (Tynychsoft), среда запуска, права, расположение журналов и отчётов, результат проверки целостности."},
    {"cmd", L"Консоль cmd с правами администратора — для своих команд (diskpart, bcdedit, dism, sfc и др.). В WinPE и WinRE открывается сразу, в обычной Windows — через запрос UAC. Открывается в корне выбранной целевой ОС. Команды из консоли не попадают в журнал программы."},
    {"system", L"Снимок системы: версия и сборка Windows, имя и состояние компьютера, процессор, память, BIOS и плата, TPM, Secure Boot, диски. Только чтение."},
    {"memory", L"Модули памяти по данным SMBIOS (объём, тип, скорость, слоты) и результаты диагностики памяти Windows, если она запускалась. Даёт рекомендации при подозрении на неисправное ОЗУ. Только чтение."},
    {"boot", L"Состояние загрузки выбранной ОС: хранилище BCD, записи загрузки, схема дисков (GPT/MBR), системный раздел ESP и среда WinRE. Показывает замечания, например отсутствующую запись. Только чтение."},
    {"disk", L"Состояние дисков: SMART и здоровье, тома и свободное место, ошибки файловой системы из журнала событий за выбранный период. В расширенном режиме добавляется chkdsk /scan. Ничего не меняет."},
    {"integrity", L"Проверяет целостность системных файлов и хранилища компонентов Windows (DISM, SFC) только в режиме проверки: ничего не исправляет, показывает, есть ли нарушения."},
    {"repair", L"ИСПРАВЛЯЕТ целостность: DISM /RestoreHealth, затем sfc /scannow на выбранной ОС. Может занять десятки минут. Перед запуском создайте точку восстановления и сохраните данные. Потребуется подтверждение."},
    {"restorepoint", L"Создаёт точку восстановления Windows, чтобы можно было откатить изменения. Обычно система разрешает не чаще одной точки в 24 часа: галка рядом снимает это ограничение."},
    {"drivers", L"Устройства с ошибками драйверов (код проблемы, ИД оборудования) и список установленных пакетов драйверов. Помогает найти устройство без драйвера. Только чтение."},
    {"bsod", L"События BugCheck за выбранный период и найденные файлы дампов (Minidump, MEMORY.DMP). Код синего экрана — категория, а не диагноз. Только чтение."},
    {"dump", L"Разбор файлов дампов: заголовок и коды остановки; если в папке Tools есть cdb.exe, выполняется подробный анализ. Только чтение."},
    {"bsodref", L"Справочник типовых кодов синего экрана: что означает код, с чего начать проверку и что важно знать. Поиск по коду (7B, 0x7B) и названию. Только чтение."},
    {"events", L"Ошибки и критические события из журналов System и Application за выбранный период. Только чтение."},
    {"network", L"Сетевая диагностика: адаптеры, настройки IP, шлюз, DNS, проверка связи с указанным хостом и портом. Только чтение."},
    {"registry", L"Офлайн-редактор реестра выбранной Windows: просмотр и правка кустов (SYSTEM, SOFTWARE, профили пользователей). Перед изменением сохраняется копия ветки; правки подтверждаются и пишутся в журнал."},
    {"bcd", L"Менеджер загрузки: просмотр и правка записей BCD, режимы безопасной загрузки при следующем запуске, создание загрузочных файлов (bcdboot). Перед изменением делается копия хранилища."},
    {"apps", L"Список программ офлайн-Windows из реестра (машина и пользователи) с выделением антивирусов и средств защиты. Для программы, из-за которой Windows не запускается: отключить её службы, драйверы и автозапуск, переместить папку в карантин (обратимо) и убрать запись из списка. Деинсталлятор без работающей Windows не запустить — это принудительное удаление."},
    {"explorer", L"Автономный проводник для файлов выбранной (в том числе неработающей) Windows: дерево дисков, копирование, перемещение, переименование, поиск. Удаление по умолчанию — в карантин WinRepair_Removed (обратимо), есть окончательное удаление и получение прав владельца, если доступ запрещён."},
    {"autoruns", L"Автозагрузка и службы выбранной (в том числе офлайн) Windows: ключи Run, задачи, службы, драйверы. Подозрительные записи можно отключить, режим запуска служб менять (аналог msconfig). Отключение обратимо."},
    {"services", L"Все службы и драйверы выбранной (в том числе офлайн) Windows: производитель, дата установки, файл. Недавно добавленные сторонние — одной кнопкой «Отключить недавно добавленные» (совет Microsoft при синем экране). Тип запуска с возвратом «как было», защита компонентов, без которых Windows не загрузится. Фильтр-драйверы классов устройств: фильтр без драйвера после удаления антивируса — частая причина 0x7B."},
    {"fixes", L"Обратимые исправления после заражения: Winlogon Shell/Userinit, IFEO, AppInit_DLLs, политики, прокси, файл hosts и др. Каждое исправление описано, подтверждается и записывается в журнал."},
    {"password", L"Снятие пароля и разблокировка локальных учётных записей выбранной офлайн-Windows (из WinPE/WinRE). Снятие пароля = вход с пустым паролем; можно включить отключённую запись и снять блокировку. Учётные записи Microsoft офлайн не сбрасываются. Перед изменением сохраняется копия куста SAM; новый пароль не задаётся и в журнал не пишется."},
    {"sysinfo", L"Подробные сведения о компьютере в одном окне: модель, серийный номер, ОС выбранной Windows (в том числе офлайн), процессор, плата и BIOS, TPM и Secure Boot, модули памяти по слотам, видеоадаптеры и драйверы, мониторы (модель, диагональ, серийный номер), диски с SMART, тома, сеть, батарея (износ) и датчики температуры. Экспорт в HTML и копирование. Только чтение."},
    {"accounts", L"Локальные учётные записи текущей или офлайн-Windows: тип, состояние, членство в «Администраторах», «пароль не истекает», последний вход. Для текущей Windows: включить/отключить, разблокировать, сделать администратором или убрать из администраторов, создать нового локального администратора, задать пароль. Для офлайн-Windows: включить, отключить, разблокировать (копия куста SAM). Последнего включённого администратора отключить нельзя."},
    {"updates", L"Установленные обновления текущей или офлайн-Windows (накопительные, безопасности, .NET) с датой и состоянием, журнал установки с расшифровкой кодов ошибок. Удаление выбранного или последнего обновления (DISM /Remove-Package, в том числе из WinPE, когда Windows не загружается), отмена отложенных операций, пауза обновлений на 7 или 35 дней, сброс Центра обновления. Удаление подтверждается и не отменяется кнопкой отката."},
    {"profiles", L"Профили пользователей текущей или офлайн-Windows: находит вход во временный профиль (запись .bak), неверный путь профиля, отсутствующий или повреждённый NTUSER.DAT. Исправляет запись профиля, путь и права папки, пересоздаёт профиль (старая папка сохраняется) и переносит документы в новый профиль. Перед изменением сохраняется копия, откат — «Отменить изменения сеанса»."},
    {"partition", L"Разделы диска (обёртка над diskpart) для работы из WinPE/WinRE: список дисков и их разделов/томов, создание, удаление, форматирование, назначение буквы, активный раздел (MBR), сжатие/расширение, очистка диска (clean) и конвертация GPT/MBR. ВСЕ операции необратимы — данные не восстановить; для продвинутых пользователей."},
    {"rstrui", L"Запускает мастер восстановления системы (rstrui.exe) для отката к точке восстановления, если она есть. Меняет систему, потребуется подтверждение."},
    {"winpeusb", L"Собирает независимый загрузочный WinPE с автозапуском WinRepair: укажите корень флешки (FAT32) — и с неё можно загрузить любой компьютер. База — Windows ADK (если установлен) или winre.wim этой системы."},
    {"restore-info", L"Показывает, какие точки восстановления есть в системе, их дату и описание. Только чтение."},
    {"winre", L"Среда восстановления Windows (WinRE): состояние, вход в неё при следующей загрузке или сразу, создание образа WinRE с этой утилитой и его удаление."},
    {"winre-menu", L"Из WinRE выходит в штатное меню среды восстановления (Поиск и устранение неисправностей, Командная строка и др.). Работает только внутри WinRE."},
    {"savedata", L"Копирует журналы и отчёты на выбранный диск: оперативный диск WinPE/WinRE очищается при перезагрузке, и результаты иначе потеряются."},
    {"backups", L"Показывает резервные копии кустов реестра, BCD и файлов, сделанные перед изменениями: размер и расположение. Можно удалить все копии или открыть папку. Хранится одна копия на систему."},
    {"undo", L"Показывает всё, что программа изменила в этом сеансе (по журналу резервных копий), и возвращает состояние на его начало: кусты реестра — копией целиком, BCD — импортом, файлы и карантин — обратно на место. Каждый шаг подтверждается и записывается в журнал."},
    {"secureboot", L"Проверка Secure Boot: включён ли он и есть ли в KEK и db сертификаты 2023 года взамен истекающих в 2026. Только чтение."},
    {"rescueguide", L"С чего начать спасение данных: выберите, что случилось — удалили файлы, отформатировали флешку, диск просит форматирования или стал RAW, диск щёлкает и читается с ошибками, не загружается Windows, файлы испорчены или зашифрованы, удалён раздел, есть файл образа. Мастер объяснит, что делать и чего НЕ делать (чтобы не затереть то, что ещё можно спасти), и откроет нужный инструмент сразу в нужном режиме."},
    {"rescuecopy", L"Спасение данных с больного диска: копирует папку или файл на ДРУГОЙ физический диск, пропуская нечитаемые места. Файл читается блоками по 1 МБ; при ошибке блок делится до 4 КБ, нечитаемое заполняется нулями и попадает в отчёт. Копия перечитывается и сверяется по SHA-256. Источник только читается; повторный запуск продолжает с места остановки."},
    {"rescueimage", L"Образ больного диска или тома (.img) — точная посекторная копия на ДРУГОЙ физический диск. Сначала быстрый проход крупными блоками с пропуском плохих зон, потом дочитывание плохих мест по секторам; нечитаемое — нули. Карта прочитанного (.map, формат GNU ddrescue) сохраняется на ходу: после «Стоп», зависания или отключения диска работа продолжается с того же места. В конце — SHA-256 и отчёт. В образе можно искать удалённые файлы (окно «Найти удалённые файлы…» → «Открыть файл образа…») — больной диск читается только один раз."},
    {"imageattach", L"Подключает файл образа (.img, сделанный «Создать образ диска» или ddrescue/dd) как диск ТОЛЬКО ДЛЯ ЧТЕНИЯ: тома образа получают буквы, и с них можно копировать файлы «Копировать файлы с проверкой» или проводником — больной диск больше не нужен. Образ до 2040 ГБ. Для подключения в конец файла временно дописываются 512 байт (хвост VHD); при отключении (этой же кнопкой или при выходе из программы) файл возвращается в исходный вид."},
    {"shadows", L"Теневые копии томов (точки восстановления, «Предыдущие версии»): список снимков с датами. В снимке файлы такие, какими были на его дату — даже удалённые позже, перезаписанные или испорченные шифровальщиком. «Открыть в проводнике» — посмотреть файлы снимка, «Копировать файлы из снимка…» — забрать их на другой диск с проверкой SHA-256. Снимки только читаются. Особенно важно на SSD, где удалённые файлы стирает TRIM."},
    {"undelete", L"Поиск удалённых файлов. Два режима: по записям ФС (NTFS — таблица $MFT, FAT/FAT32/exFAT — записи папок: имена, папки, даты, шанс по карте занятости) и по сигнатурам (любая ФС, отформатированный или RAW-том; 14 форматов — фото, документы, архивы, видео, звук, программы, без имён). Фильтры по имени, маске, типу, шансу и дате; выбранные файлы восстанавливаются на ДРУГОЙ физический диск с пропуском нечитаемых мест и сверкой SHA-256. Том только читается."},
    {"storagefix", L"Если диск не виден или синий экран 0x7B: поиск томов, заблокированных BitLocker (разблокировка ключом), устройств без драйвера хранилища (Intel VMD/RST, NVMe, RAID) и загрузка драйвера."},
};

const wchar_t* DescOf(const char* name) {
    for (const auto& d : kDescs) if (!strcmp(d.name, name)) return d.text;
    return L"";
}

// Purpose of a command -> colour (see ui_theme.h)
theme::Cat CatOfAction(const char* n) {
    static const char* guide[] = {"triage", "playbooks", "catalog", "cmd", "bsodref", "rescueguide"};
    static const char* repair[] = {"repair", "fixes", "password", "partition", "registry", "bcd", "autoruns", "winre", "winre-menu", "winpeusb", "storagefix", "rstrui", "apps", "explorer", "services", "profiles", "updates", "accounts", "sysrepair", "sysrepair-shell", "sysrepair-print", "sysrepair-esp", "sysrepair-mem", "pending"};
    static const char* protect[] = {"changed", "restorepoint", "savedata", "backups", "undo", "rescuecopy", "rescueimage", "imageattach", "shadows", "undelete"};
    for (auto g : guide) if (!strcmp(n, g)) return theme::Cat::Guide;
    for (auto g : repair) if (!strcmp(n, g)) return theme::Cat::Repair;
    for (auto g : protect) if (!strcmp(n, g)) return theme::Cat::Protect;
    if (!strcmp(n, "about")) return theme::Cat::Info;
    return theme::Cat::Diag;
}

std::wstring GetText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize((size_t)n);
    return s;
}

// Log line colour by level tag: "2026-... [WARN ] text"
int LevelOf(const std::string& line) {
    if (line.find("──────") != std::string::npos) return 5;
    size_t p = line.find('[');
    if (p != std::string::npos && p < 30 && line.size() > p + 6) {
        if (!line.compare(p, 5, "[WARN")) return 1;
        if (!line.compare(p, 6, "[ERROR")) return 2;
        if (!line.compare(p, 4, "[OUT")) return 3;
        if (!line.compare(p, 3, "[OK")) return 4;
    }
    return 0;
}

void AppendLog(const std::string& utf8) {
    std::wstring w = W(utf8) + L"\r\n";
    int len = GetWindowTextLengthW(g_log);
    if (len > 3000000) {  // keep the control responsive: drop the oldest ~1/3
        SendMessageW(g_log, EM_SETSEL, 0, 1000000);
        SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)L"");
    }
    SendMessageW(g_log, EM_SETSEL, (WPARAM)-1, -1);   // end of text (works for EDIT and RichEdit)
    if (g_logRich) {
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof cf;
        cf.dwMask = CFM_COLOR | CFM_BOLD;
        bool bold = false;
        cf.crTextColor = theme::LevelColor(LevelOf(utf8), &bold);
        cf.dwEffects = bold ? CFE_BOLD : 0;
        SendMessageW(g_log, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    }
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)w.c_str());
    SendMessageW(g_log, WM_VSCROLL, SB_BOTTOM, 0);
}

void OpenPath(const std::string& p) {
    HINSTANCE r = ShellExecuteW(g_wnd, L"open", W(p).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        r = ShellExecuteW(g_wnd, nullptr, L"notepad.exe", W(p).c_str(), nullptr, SW_SHOWNORMAL);
        if ((INT_PTR)r <= 32) Logger::I().log(Lvl::Warn, "Не удалось открыть автоматически (нет проводника/браузера). Путь: " + p);
    }
}

void FillTargets() {
    SendMessageW(g_target, CB_RESETCONTENT, 0, 0);
    g_targets = FindTargets();
    for (auto& t : g_targets) SendMessageW(g_target, CB_ADDSTRING, 0, (LPARAM)W(t.label).c_str());
    if (g_targets.empty()) SendMessageW(g_target, CB_ADDSTRING, 0, (LPARAM)TrP(L"(установленная Windows не найдена)"));
    SendMessageW(g_target, CB_SETCURSEL, 0, 0);
    RefreshAvailability();
}

void Layout();
bool ShownInMode(int i);
std::wstring QuickNote(int tab);
void ShowTabButtons() {
    int sel = TabCtrl_GetCurSel(g_tab);
    for (int i = 0; i < kActionCount; ++i) ShowWindow(g_btn[i], kActions[i].tab == sel && ShownInMode(i) ? SW_SHOW : SW_HIDE);
    if (g_stage && sel >= 0 && sel < (int)(sizeof kStageNote / sizeof kStageNote[0])) {
        std::wstring q = QuickNote(sel);   // замечание быстрой проверки — вместо общей подписи вкладки
        SetWindowTextW(g_stage, q.empty() ? TrW(kStageNote[sel]).c_str() : q.c_str());
    }
    Layout();   // options (period, DISM source, host...) follow the selected tab
}

// Options live inside the tab they belong to, right under that tab's buttons: 2 = 3 Синий экран и сбои (период), 3 = 4 Windows сбоит (DISM, хост), 4 = 5 Диски и данные (период, chkdsk), 5 = 6 Доступ и откат (точка восстановления).
int OptionsStripH(int tab) {
    if (g_simple) return 0;   // в простом режиме параметры по умолчанию, полос параметров нет
    switch (tab) {
        case 2: case 4: case 5: return S(88);   // одна строка параметров + подсказка в две строки
        case 3: return S(164);                  // три строки + подсказка
        default: return 0;
    }
}

void PlaceOptions(const RECT& tr, const int* cnt, int cols, int bh, int gap) {
    int sel = TabCtrl_GetCurSel(g_tab);
    HWND all[] = {g_lbl[1], g_days, g_ext, g_force, g_lbl[2], g_host, g_lbl[3], g_port, g_lbl[4], g_source, g_hint};
    for (HWND o : all) ShowWindow(o, SW_HIDE);
    if (sel < 0 || sel > 15 || !OptionsStripH(sel)) return;
    int rowsB = (cnt[sel] + cols - 1) / cols;
    int ox = tr.left + S(10), oy = tr.top + S(6) + rowsB * (bh + gap) + S(6), ow = (int)(tr.right - tr.left) - S(20);
    int rowH = S(30), step = S(38);
    auto put = [&](HWND o, int x, int yy, int w) { MoveWindow(o, x, yy, w, rowH, TRUE); ShowWindow(o, SW_SHOW); };
    auto label = [&](HWND o, int x, int yy, int w) { MoveWindow(o, x, yy + S(5), w, rowH - S(5), TRUE); ShowWindow(o, SW_SHOW); };
    const wchar_t* hint = L"";
    int rows = 1;
    if (sel == 4) {
        label(g_lbl[1], ox, oy, S(130));
        put(g_days, ox + S(134), oy, S(64));
        SetWindowTextW(g_ext, TrW(L"Расширенный режим: chkdsk /scan (дольше)").c_str());
        put(g_ext, ox + S(230), oy, ow - S(230));
        hint = L"Период — за сколько последних дней искать ошибки дисков и файловой системы в журнале событий. Расширенный режим добавляет проверку chkdsk /scan (занимает больше времени).";
    } else if (sel == 3) {
        SetWindowTextW(g_ext, TrW(L"Расширенный режим: DISM /ScanHealth (дольше)").c_str());
        put(g_ext, ox, oy, ow);
        label(g_lbl[4], ox, oy + step, S(210));
        put(g_source, ox + S(214), oy + step, ow - S(214));
        label(g_lbl[2], ox, oy + 2 * step, S(170));
        put(g_host, ox + S(174), oy + 2 * step, S(260));
        label(g_lbl[3], ox + S(450), oy + 2 * step, S(60));
        put(g_port, ox + S(514), oy + 2 * step, S(90));
        rows = 3;
        hint = L"Источник DISM (/Source) нужен, если Windows Update недоступен: папка вида D:\\sources\\sxs или WIM:D:\\sources\\install.wim:1 (пусто — обычный источник). Хост и порт — для сетевой диагностики.";
    } else if (sel == 2) {
        label(g_lbl[1], ox, oy, S(130));
        put(g_days, ox + S(134), oy, S(64));
        hint = L"Период — за сколько последних дней показывать ошибки и предупреждения из журналов System и Application.";
    } else if (sel == 5) {
        put(g_force, ox, oy, ow);
        hint = L"Точка восстановления Windows обычно создаётся не чаще раза в 24 часа; галка отключает это ограничение (для «Создать точку восстановления» и точки перед ремонтом).";
    }
    SetWindowTextW(g_hint, hint);
    MoveWindow(g_hint, ox, oy + rows * step + S(2), ow, S(40), TRUE);
    ShowWindow(g_hint, SW_SHOW);
}

void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8);
    int hdrH = S(72);
    MoveWindow(g_banner, 0, 0, 1, 1, TRUE);   // hidden: the header band is painted in WM_PAINT
    MoveWindow(g_exitBtn, W_ - m - S(104), S(20), S(104), S(32), TRUE);
    MoveWindow(g_langBtn, W_ - m - S(104) - S(8) - S(96), S(20), S(96), S(32), TRUE);
    MoveWindow(g_helpBtn, W_ - m - S(104) - S(8) - S(96) - S(8) - S(110), S(20), S(110), S(32), TRUE);
    {   // строка легенды цветов под заголовком: справа — «Недавние ▾» и «Поиск (Ctrl+F)»
        int fy = hdrH + S(3), fh = S(26), fw = S(150), rw = S(130);
        MoveWindow(g_findBtn, W_ - m - fw, fy, fw, fh, TRUE);
        MoveWindow(g_recentBtn, W_ - m - fw - S(6) - rw, fy, rw, fh, TRUE);
    }
    int y = hdrH + S(32);
    int rh = S(24);
    y += S(2);
    g_targetFrame = {m, y, W_ - m, y + S(42)};
    int wbw = S(196), mbw = S(170);   // «Что случилось? ▾» и «Режим: …» — слева в строке целевой ОС
    MoveWindow(g_whatBtn, m + S(6), y + S(5), wbw, S(32), TRUE);
    MoveWindow(g_modeBtn, m + S(6) + wbw + S(6), y + S(5), mbw, S(32), TRUE);
    int lx = m + S(6) + wbw + S(6) + mbw;
    MoveWindow(g_lbl[0], lx + S(10), y + S(11), S(104), rh, TRUE);
    MoveWindow(g_target, lx + S(118), y + S(7), W_ - m - S(124) - (lx + S(118)), S(300), TRUE);
    MoveWindow(g_refreshBtn, W_ - m - S(112), y + S(6), S(100), S(30), TRUE);
    y += S(52);
    int gap = S(8), bh = S(44);
    int innerW = W_ - 2 * m - S(16);
    int cols = std::max(1, (innerW + gap) / (S(235) + gap));
    int cnt[16] = {0}, maxRows = 1;
    for (int i = 0; i < kActionCount; ++i) if (ShownInMode(i)) cnt[kActions[i].tab]++;
    for (int t = 0; t < 16; ++t) maxRows = std::max(maxRows, (cnt[t] + cols - 1) / cols);
    int need = 0;   // tallest tab: its button rows + its options strip
    for (int t = 0; t < 16; ++t) {
        int rowsT = (cnt[t] + cols - 1) / cols;
        need = std::max(need, rowsT * (bh + gap) + OptionsStripH(t));
    }
    (void)maxRows;
    need += S(36);   // the stage caption line (+ the always-visible undo button on its right) at the bottom of the panel
    int tabHdr = S(50);
    int tabH = tabHdr + need + S(8);
    MoveWindow(g_tab, m, y, W_ - 2 * m, tabH, TRUE);
    {   // the tab strip spans the whole width: every tab gets an equal share up to the right edge
        RECT tc;
        GetClientRect(g_tab, &tc);
        int n = (int)(sizeof kTabs / sizeof kTabs[0]);
        TabCtrl_SetItemSize(g_tab, std::max(S(60), (int)(tc.right - tc.left - S(6)) / n), S(44));   // a few pixels spare: no scroll arrows, every tab visible
    }
    RECT tr = {m, y, W_ - m, y + tabH};
    TabCtrl_AdjustRect(g_tab, FALSE, &tr);
    int bw = std::max(S(150), ((int)(tr.right - tr.left) - S(12) - gap * (cols - 1)) / cols);
    int idxInTab[16] = {0};
    for (int i = 0; i < kActionCount; ++i) {
        if (!ShownInMode(i)) continue;
        int t = kActions[i].tab, k = idxInTab[t]++;
        MoveWindow(g_btn[i], tr.left + S(6) + (k % cols) * (bw + gap), tr.top + S(6) + (k / cols) * (bh + gap), bw, bh, TRUE);
    }
    PlaceOptions(tr, cnt, cols, bh, gap);
    {   // bottom row of the panel: caption on the left, "undo session changes" always visible at the right end
        int ubw = S(270), abw = S(210), ubh = S(30), ry = tr.bottom - S(34);
        MoveWindow(g_undoBtn, tr.right - S(10) - ubw, ry, ubw, ubh, TRUE);
        ShowWindow(g_undoBtn, SW_SHOW);
        MoveWindow(g_aboutBtn, tr.right - S(10) - ubw - S(8) - abw, ry, abw, ubh, TRUE);
        ShowWindow(g_aboutBtn, SW_SHOW);
        MoveWindow(g_stage, tr.left + S(10), ry + S(4), std::max(S(100), (int)(tr.right - tr.left) - S(40) - ubw - abw), S(24), TRUE);
        ShowWindow(g_stage, SW_SHOW);
    }
    y += tabH + S(6);
    y += m;
    int barH = S(34);
    MoveWindow(g_log, m, y, W_ - 2 * m, std::max(S(60), H - y - barH - 2 * m - S(22)), TRUE);
    int by = H - barH - S(22) - m + S(0);
    by = y + std::max(S(60), H - y - barH - 2 * m - S(22)) + m;
    int x = m;
    int ws[] = {S(110), S(200), S(170), S(180), S(170), S(100)};
    HWND hs[] = {g_cancelBtn, GetDlgItem(g_wnd, IDC_OPENREP), GetDlgItem(g_wnd, IDC_OPENLOG), GetDlgItem(g_wnd, IDC_SAVELOG), GetDlgItem(g_wnd, IDC_COPYLOG), GetDlgItem(g_wnd, IDC_CLEAR)};
    for (int i = 0; i < 6; ++i) { MoveWindow(hs[i], x, by, ws[i], barH - S(4), TRUE); x += ws[i] + gap; }
    MoveWindow(g_prog, x + gap, by + S(6), std::max(S(60), W_ - x - m - gap), S(18), TRUE);
    MoveWindow(g_status, m, H - S(22) - m / 2, W_ - 2 * m, S(20), TRUE);
}

void SetRunning(bool run) {
    g_running = run;
    for (int i = 0; i < kActionCount; ++i) EnableWindow(g_btn[i], !run);
    EnableWindow(g_refreshBtn, !run);
    EnableWindow(g_cancelBtn, run);
    if (g_undoBtn) EnableWindow(g_undoBtn, !run);
    if (g_aboutBtn) EnableWindow(g_aboutBtn, !run);
    if (g_cat) EnableWindow(g_catRun, !run);
    SendMessageW(g_prog, PBM_SETMARQUEE, run, 30);
    ShowWindow(g_prog, run ? SW_SHOW : SW_HIDE);
}

struct JobData { Ctx ctx; std::function<void(Ctx&)> fn; std::string name; };

DWORD WINAPI JobThread(LPVOID p) {
    std::unique_ptr<JobData> d((JobData*)p);
    try { d->fn(d->ctx); }
    catch (const std::exception& e) { Logger::I().log(Lvl::Error, std::string("Необработанное исключение: ") + e.what()); }
    catch (...) { Logger::I().log(Lvl::Error, "Необработанное исключение"); }
    PostMessageW(g_wnd, WM_APP_DONE, 0, 0);
    return 0;
}

JobData* MakeJob(const std::string& name, std::function<void(Ctx&)> fn) {
    auto* d = new JobData();
    int ti = (int)SendMessageW(g_target, CB_GETCURSEL, 0, 0);
    if (ti >= 0 && ti < (int)g_targets.size()) d->ctx.target = g_targets[ti];
    d->ctx.opt.days = std::max(1, std::min(90, _wtoi(GetText(g_days).c_str())));
    d->ctx.opt.extended = SendMessageW(g_ext, BM_GETCHECK, 0, 0) == BST_CHECKED;
    d->ctx.opt.force = SendMessageW(g_force, BM_GETCHECK, 0, 0) == BST_CHECKED;
    std::string host = trim(U(GetText(g_host)));
    if (!host.empty()) d->ctx.opt.host = host;
    int port = _wtoi(GetText(g_port).c_str());
    d->ctx.opt.port = (port > 0 && port < 65536) ? port : 443;
    d->ctx.opt.source = trim(U(GetText(g_source)));
    d->ctx.outDir = DataDir() + "Reports\\" + Stamp() + "_" + name + "\\";
    MakeDirs(d->ctx.outDir);
    g_lastOut = d->ctx.outDir;
    d->ctx.cancel = &g_cancel;
    d->ctx.res = &g_results;
    d->fn = fn;
    d->name = name;
    g_jobName = name;
    return d;
}

void RunJob(JobData* d, const std::string& title) {
    g_cancel = false;
    g_jobStart = GetTickCount64();
    SetRunning(true);
    Logger::I().log(Lvl::Info, "────── ЗАПУСК: " + title + " ──────");
    Logger::I().log(Lvl::Info, "Целевая ОС: " + (d->ctx.target.valid ? d->ctx.target.label : std::string("не выбрана")) + "; папка отчёта: " + d->ctx.outDir);
    SetWindowTextW(g_status, L"Выполняется…");
    HANDLE h = CreateThread(nullptr, 0, JobThread, d, 0, nullptr);
    if (h) CloseHandle(h);
    else { delete d; SetRunning(false); }
}

// Tab colour = how risky the tab is (by the new order): blue = read-only, orange = may change the system, green = protection
theme::Cat TabCat(int tab) {
    switch (tab) {
        case 0: return theme::Cat::Guide;                    // 1 Старт
        case 1: case 3: return theme::Cat::Repair;           // 2 Не загружается, 4 Windows сбоит
        case 5: return theme::Cat::Protect;                  // 6 Доступ и откат
        default: return theme::Cat::Diag;                    // 3 Синий экран и сбои, 5 Диски и данные
    }
}

const wchar_t* CatLabel(theme::Cat c) {
    switch (c) {
        case theme::Cat::Diag: return L"Диагностика — только чтение";
        case theme::Cat::Guide: return L"Мастера и сценарии";
        case theme::Cat::Repair: return L"Изменяет систему";
        case theme::Cat::Protect: return L"Защита и сохранение";
        default: return L"Служебное";
    }
}

// Hover tooltip for every command button: title + what the command does.
HWND g_tip = nullptr;
std::wstring g_tipText;

void CreateTooltips() {
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_tip) return;
    SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(420));
    SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_INITIAL, 350);
    SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_RESHOW, 100);
    for (int i = 0; i < kActionCount; ++i) {
        TOOLINFOW ti{};
        ti.cbSize = sizeof ti;
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = g_wnd;
        ti.uId = (UINT_PTR)g_btn[i];
        ti.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
    for (HWND hb : {g_helpBtn, g_undoBtn, g_aboutBtn, g_modeBtn, g_findBtn, g_recentBtn}) {   // кнопка заголовка / нижней строки панели: текст — в TooltipNeedText
        TOOLINFOW ti{};
        ti.cbSize = sizeof ti;
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = g_wnd;
        ti.uId = (UINT_PTR)hb;
        ti.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
}

// TTN_GETDISPINFO: title and text for the button under the pointer
void TooltipNeedText(NMTTDISPINFOW* di) {
    int id = GetDlgCtrlID((HWND)di->hdr.idFrom);
    if (id == IDC_HELPBTN) {
        static std::wstring title;
        title = TrW(L"Справка");
        g_tipText = TrW(L"Справка по программе (F1). В окнах инструментов F1 открывает раздел про это окно.");
        SendMessageW(g_tip, TTM_SETTITLEW, TTI_INFO, (LPARAM)title.c_str());
        di->lpszText = const_cast<wchar_t*>(g_tipText.c_str());
        return;
    }
    if (id == IDC_RECENT) {
        static std::wstring ttl;
        ttl = TrW(L"Недавние действия");
        g_tipText = TrW(L"Последние запущенные функции (до 8, запоминаются между запусками). Выбор — перейти на вкладку и запустить снова.");
        SendMessageW(g_tip, TTM_SETTITLEW, TTI_INFO, (LPARAM)ttl.c_str());
        di->lpszText = const_cast<wchar_t*>(g_tipText.c_str());
        return;
    }
    if (id == IDC_MODE || id == IDC_FINDBTN) {
        static std::wstring ttl;
        ttl = TrW(id == IDC_MODE ? L"Простой режим и режим эксперта" : L"Поиск по функциям");
        g_tipText = TrW(id == IDC_MODE
            ? L"Простой режим: на вкладках только основные кнопки, без полей параметров (период, источник DISM, хост) — подходят значения по умолчанию. Режим эксперта: все кнопки — редактор BCD, реестр, разделы, каталог команд, командная строка, разбор дампов, журналы и др. Щелчок — переключить; выбор запоминается. В простом режиме скрытые функции находятся поиском (Ctrl+F)."
            : L"Найти кнопку по слову из названия или описания и сразу её запустить (Ctrl+F).");
        SendMessageW(g_tip, TTM_SETTITLEW, TTI_INFO, (LPARAM)ttl.c_str());
        di->lpszText = const_cast<wchar_t*>(g_tipText.c_str());
        return;
    }
    if (id == IDC_UNDO || id == IDC_ABOUT) {   // buttons of the bottom row: text from the same descriptions as the old tab buttons
        const char* nm = id == IDC_UNDO ? "undo" : "about";
        static std::wstring ttl;
        ttl = TrW(id == IDC_UNDO ? L"Отменить изменения сеанса" : L"О программе WinRepair");
        g_tipText = W(U(std::wstring(DescOf(nm))));
        SendMessageW(g_tip, TTM_SETTITLEW, TTI_INFO, (LPARAM)ttl.c_str());
        di->lpszText = const_cast<wchar_t*>(g_tipText.c_str());
        return;
    }
    if (id < IDC_ACTION0 || id >= IDC_ACTION0 + kActionCount) return;
    const Action& a = kActions[id - IDC_ACTION0];
    std::wstring t = W(U(std::wstring(a.text)));
    while (!t.empty() && (t.back() == L'…' || t.back() == L'.')) t.pop_back();
    g_tipText = W(U(std::wstring(DescOf(a.name))));
    if (g_tipText.empty()) g_tipText = t;
    if (const wchar_t* why = UnavailReason(a.name)) g_tipText = TrW(L"Недоступно") + L": " + TrW(why) + L"\r\n\r\n" + g_tipText;
    SendMessageW(g_tip, TTM_SETTITLEW, TTI_INFO, (LPARAM)t.c_str());
    di->lpszText = const_cast<wchar_t*>(g_tipText.c_str());
}

// Командная строка cmd с правами администратора. В WinPE/WinRE программа уже работает с полными правами —
// консоль наследует их; в обычной Windows без прав — запрос UAC (runas). Открывается в корне целевой ОС.
void OpenAdminCmd() {
    const Env& e = GetEnv();
    std::wstring cmd = W(SysTool("cmd.exe"));
    Target t = CurrentTarget();
    std::wstring dir = t.valid && IsDir(t.root) ? WRaw(t.root) : WRaw(ExeDir());
    std::wstring title = TrW(L"WinRepair — командная строка (администратор)");
    std::wstring l1 = t.valid ? W("Целевая Windows: " + t.winDir) : TrW(L"Целевая Windows не выбрана.");
    std::wstring l2 = TrW(L"Буквы дисков в WinPE могут отличаться: diskpart, затем list volume. Список команд: help");
    // Внутри /k "..." нельзя символы & | < > ^ в тексте сообщений — они служебные для cmd.
    auto safe = [](std::wstring s) { for (wchar_t& ch : s) if (ch == L'&' || ch == L'|' || ch == L'<' || ch == L'>' || ch == L'^' || ch == L'"') ch = L' '; return s; };
    std::wstring args = L"/k \"title " + safe(title) + L" & echo " + safe(l1) + L" & echo " + safe(l2) + L" & echo.\"";
    bool ok = false;
    if (e.isAdmin) {
        std::wstring cl = L"\"" + cmd + L"\" " + args;
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        ok = CreateProcessW(cmd.c_str(), &cl[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT, nullptr, dir.c_str(), &si, &pi) != FALSE;
        if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    } else {
        ok = (INT_PTR)ShellExecuteW(g_wnd, L"runas", cmd.c_str(), args.c_str(), dir.c_str(), SW_SHOWNORMAL) > 32;
    }
    if (ok) Logger::I().log(Lvl::Info, "Открыта командная строка (администратор) в " + U(dir) + ". Команды из неё в журнал программы не попадают.");
    else Logger::I().log(Lvl::Error, "Не удалось открыть командную строку: " + ErrMsg(GetLastError()));
}

void ManageBackups() {
    std::vector<BackupItem> bk = ListBackups();
    if (bk.empty()) { MessageBoxW(g_wnd, L"Резервных копий нет: папка Data\\Backups пуста.", L"Резервные копии", MB_OK | MB_ICONINFORMATION); return; }
    std::wstring msg = W(fmt("Резервные копии хранятся по одной на систему и не накапливаются.\n\n%s\nДа — удалить все копии.\nНет — открыть папку с копиями.\nОтмена — закрыть окно.", BackupsSummary(bk).c_str()));
    int r = MessageBoxW(g_wnd, msg.c_str(), L"Резервные копии", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
    if (r == IDYES) {
        if (MessageBoxW(g_wnd, L"Удалить все резервные копии? Вернуть изменённые системные файлы из них после этого будет нельзя.", L"Подтверждение", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES) {
            int n = DeleteBackups(bk);
            Logger::I().log(Lvl::Ok, fmt("Удалено резервных копий: %d", n));
        }
    } else if (r == IDNO) OpenPath(DataDir() + "Backups");
}

// «Отменить изменения сеанса»: список изменений по журналу копий и возврат состояния на начало сеанса.
void OpenUndoSession() {
    std::vector<SessionChange> v = SessionChanges();
    bool onlyHiveSnapshots = !v.empty() && SessionAuditCount() == 0;
    for (const auto& c : v) if (c.kind != "hive") onlyHiveSnapshots = false;
    if (onlyHiveSnapshots) v.clear();   // кусты копировались при загрузке реестра, но правок не было
    bool previous = false;
    if (v.empty()) {
        std::string started;
        std::vector<SessionChange> prev = LoadPreviousSession(started);
        if (prev.empty()) {
            MessageBoxW(g_wnd, L"В этом сеансе программа ничего не меняла.\nЖурнала прошлого сеанса с сохранившимися копиями тоже нет.", L"Отменить изменения сеанса", MB_OK | MB_ICONINFORMATION);
            return;
        }
        std::wstring q = W(fmt("В этом сеансе программа ничего не меняла.\n\nНайден журнал прошлого сеанса (начат: %s), записей с сохранившимися копиями: %zu.\nПоказать его и предложить откат?", started.c_str(), prev.size()));
        if (MessageBoxW(g_wnd, q.c_str(), L"Отменить изменения сеанса", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
        v = prev;
        previous = true;
    }
    const char* head = previous ? "Изменения прошлого сеанса (%zu):\n\n%s\nОткат вернёт состояние на начало сеанса. Текущие файлы сохраняются рядом с расширением .before_undo.\n\nДа — откатить всё. Нет — открыть папку журналов. Отмена — закрыть."
                                : "Изменения этого сеанса (%zu):\n\n%s\nОткат вернёт состояние на начало сеанса. Текущие файлы сохраняются рядом с расширением .before_undo.\n\nДа — откатить всё. Нет — открыть папку журналов. Отмена — закрыть.";
    std::wstring msg = W(fmt(head, v.size(), UndoSummary(v).c_str()));
    int r = MessageBoxW(g_wnd, msg.c_str(), L"Отменить изменения сеанса", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
    if (r == IDNO) { OpenPath(DataDir() + "Logs"); return; }
    if (r != IDYES) return;
    if (MessageBoxW(g_wnd, L"Выполнить откат всех перечисленных изменений?\n\nПеред откатом закройте окна реестра и других инструментов. После отката рекомендуется перезагрузка.", L"Подтверждение отката", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    Logger::I().log(Lvl::Info, previous ? "Откат изменений прошлого сеанса…" : "Откат изменений сеанса…");
    UndoReport rep = UndoRestore(v);
    Logger::I().log(rep.failed ? Lvl::Warn : Lvl::Ok, fmt("Откат завершён: успешно %d, с ошибками %d, пропущено %d", rep.ok, rep.failed, rep.skipped));
    std::string tail = rep.text;
    if (tail.size() > 1600) tail = tail.substr(0, 1600) + "…\n";
    std::wstring done = W(fmt("Откат завершён.\nУспешно: %d, с ошибками: %d, пропущено: %d.\n\n%s\nПодробности — в журнале. После отката рекомендуется перезагрузка.", rep.ok, rep.failed, rep.skipped, tail.c_str()));
    MessageBoxW(g_wnd, done.c_str(), L"Отменить изменения сеанса", rep.failed ? MB_OK | MB_ICONWARNING : MB_OK | MB_ICONINFORMATION);
}

// Copies left by other computers (the Data folder travels on the USB drive) and old-format folders are offered for deletion at start.
void CheckForeignBackups() {
    std::vector<BackupItem> bk = ListBackups();
    if (bk.empty()) return;
    std::set<std::string> mine;
    mine.insert(VolumeId(""));
    for (auto& t : g_targets) mine.insert(VolumeId(t.root));
    std::vector<BackupItem> foreign;
    for (auto& i : bk) if (i.legacy || !mine.count(i.name)) foreign.push_back(i);
    if (foreign.empty()) return;
    std::wstring msg = W(fmt("В папке Data\\Backups найдены резервные копии от других систем или старого формата.\nСейчас здесь должны быть только копии проверяемых вами систем.\n\n%s\nУдалить эти копии?", BackupsSummary(foreign).c_str()));
    if (MessageBoxW(g_wnd, msg.c_str(), L"Резервные копии других систем", MB_YESNO | MB_ICONQUESTION) == IDYES) {
        int n = DeleteBackups(foreign);
        Logger::I().log(Lvl::Ok, fmt("Удалено резервных копий других систем: %d", n));
    } else Logger::I().log(Lvl::Info, "Резервные копии других систем оставлены по выбору пользователя.");
}

// ---- «Что случилось? ▾»: выпадающая панель симптомов поверх вкладок (журнал не закрывает) ----
// Рецепт: что сделать по шагам и кнопки перехода в окно, где это чинится (имя действия главного окна; «fixes:N» — мастер исправлений с отмеченным пунктом N).
struct Recipe {
    const wchar_t* title;
    const wchar_t* text;
    const wchar_t* btn1; const char* act1;
    const wchar_t* btn2; const char* act2;
};
const Recipe kRecipes[] = {
    {L"Забыли пароль Windows",
     L"Локальная учётная запись (вход по имени, без почты):\r\n"
     L"1. Загрузите компьютер с флешки WinRepair (WinPE). В работающей Windows пароль не снимается — нужна загрузка с флешки.\r\n"
     L"2. В «Целевая ОС» выберите эту Windows.\r\n"
     L"3. «Снятие пароля и разблокировка учётных записей…» → выберите учётную запись → «Снять пароль и включить вход» (снимает пароль, включает и разблокирует запись).\r\n"
     L"4. Загрузите Windows, войдите без пароля и задайте новый в «Параметрах».\r\n\r\n"
     L"Учётная запись Microsoft (вход по адресу почты) так не сбрасывается: восстановите пароль на account.live.com/password/reset с телефона или другого компьютера. "
     L"Если диск зашифрован BitLocker, сначала понадобится ключ восстановления (aka.ms/myrecoverykey).",
     L"Снятие пароля…", "password", L"Флешка WinPE с WinRepair…", "winpeusb"},
    {L"Программы и ярлыки не запускаются или открываются не той программой",
     L"Признаки: при запуске .exe или ярлыка открывается Блокнот или окно «Выберите приложение», не открываются .bat, .cmd, .reg — обычно после вируса или «чистильщика».\r\n"
     L"1. Откройте мастер исправлений — пункт «Исправить ассоциации .exe/.bat/.cmd/.com/.reg/.lnk» будет уже отмечен.\r\n"
     L"2. Выберите целевую Windows и нажмите «Выполнить отмеченное…». Копия веток реестра сохраняется, отменить можно.\r\n"
     L"3. Если было заражение — отметьте там же «Сброс Winlogon», «Удалить подмену запуска программ (IFEO)», «Удалить политики» и проверьте компьютер антивирусом.\r\n\r\n"
     L"Если же не той программой открываются документы и фото (.pdf, .jpg, .docx) — это выбор программы по умолчанию: «Параметры» → «Приложения» → «Приложения по умолчанию».",
     L"Мастер исправлений (ассоциации)…", "fixes:8", nullptr, nullptr},
    {L"Вход во временный профиль",
     L"Признаки: «Вы вошли с временным профилем», пропали рабочий стол и документы, «Служба профилей пользователей препятствует входу в систему».\r\n"
     L"1. Откройте «Профили пользователей», выберите эту Windows.\r\n"
     L"2. Профиль с ошибкой отмечен красным: запись с .bak, неверный путь, повреждённый NTUSER.DAT, нет прав на папку.\r\n"
     L"3. «Исправить запись профиля» — по способу Microsoft, копия реестра сохраняется; при неверном пути — «Изменить путь…», без прав — «Исправить права папки…». Если профиль не восстановить — «Пересоздать профиль…» (старая папка остаётся) и «Перенести данные…».\r\n"
     L"4. Перезагрузитесь и войдите снова.\r\n\r\n"
     L"Файлы при этом не пропадают: они лежат в C:\\Users\\<имя>.",
     L"Профили пользователей…", "profiles", nullptr, nullptr},
    {L"«Отмена изменений» или зависание при загрузке после обновления",
     L"Признаки: при каждом включении «Не удалось завершить обновления. Отмена изменений», бесконечная перезагрузка, зависание на логотипе после установки обновлений.\r\n"
     L"1. Загрузитесь с флешки WinRepair или в WinRE, выберите эту Windows.\r\n"
     L"2. «Отменить отложенные операции обновления» — DISM /RevertPendingActions, перед этим сохраняются копии кустов реестра.\r\n"
     L"3. Если не помогло — «Обновления Windows»: удалите последнее установленное обновление и поставьте паузу обновлений на 7 дней.\r\n"
     L"4. Перезагрузитесь в Windows.\r\n\r\n"
     L"Всё сразу по шагам делает сценарий «Не загружается после обновления» в мастере «Что случилось?» (симптом «Не загружается»).",
     L"Отменить отложенные операции…", "pending", L"Обновления Windows…", "updates"},
    {L"Чёрный экран после входа",
     L"Признаки: после ввода пароля чёрный экран и только курсор мыши, нет панели задач и рабочего стола.\r\n"
     L"1. Нажмите Ctrl+Shift+Esc → «Запустить новую задачу» → explorer.exe. Если рабочий стол появился — оболочка не запускается сама.\r\n"
     L"2. Мастер исправлений — пункт «Сброс Winlogon: Shell и Userinit» уже отмечен: вирус или «оптимизатор» часто подменяет оболочку. Работает и из WinPE для офлайн-Windows.\r\n"
     L"3. В работающей Windows — «Пуск и панель задач»: перезапуск Проводника, AutoRestartShell, перерегистрация.\r\n\r\n"
     L"Если чёрный экран ещё до входа — это загрузка или видеодрайвер: пункт «Не загружается» или безопасный режим («BCD / Загрузка» → режимы).",
     L"Мастер исправлений (Winlogon)…", "fixes:1", L"Пуск и панель задач…", "sysrepair-shell"},
    {L"Интернет есть, но сайты не открываются или полно рекламы",
     L"Признаки: Wi-Fi или кабель подключены, но сайты не открываются или открываются чужие страницы, реклама поверх сайтов, «Прокси-сервер не отвечает».\r\n"
     L"1. Мастер исправлений — уже отмечены «Сбросить прокси-настройки», «Восстановить файл hosts» и «Сброс сетевого стека».\r\n"
     L"2. Нажмите «Выполнить отмеченное…» и перезагрузите компьютер.\r\n"
     L"3. Удалите лишние расширения браузера и незнакомые программы («Установленные приложения»), проверьте компьютер антивирусом.\r\n\r\n"
     L"Если сети нет совсем — пункт «Нет интернета» (проверка адаптера, IP и DNS).",
     L"Мастер исправлений (сеть)…", "fixes:5,6,13", L"Установленные приложения…", "apps"},
    {L"«Отключено администратором»: диспетчер задач, реестр, панель управления",
     L"Признаки: «Диспетчер задач отключён администратором», не запускаются редактор реестра, панель управления или командная строка, вместо программы открывается другая.\r\n"
     L"1. Мастер исправлений — уже отмечены «Удалить политики, оставленные заражением» и «Удалить подмену запуска программ (IFEO Debugger)».\r\n"
     L"2. Нажмите «Выполнить отмеченное…», перезагрузите компьютер и проверьте его антивирусом.\r\n"
     L"3. Что ещё запускается само — «Автозагрузка и службы».\r\n\r\n"
     L"На рабочем компьютере такие запреты может ставить организация — сначала уточните у администратора.",
     L"Мастер исправлений (политики)…", "fixes:4,2", L"Автозагрузка и службы…", "autoruns"},
    {L"Мало места на диске",
     L"Признаки: «Недостаточно места на диске», красная полоса у диска C:, не ставятся обновления, всё работает медленно.\r\n"
     L"1. Мастер исправлений — уже отмечены «Очистить временные файлы» и «Сбросить кэш значков и миниатюр».\r\n"
     L"2. «Установленные приложения» — удалите ненужные большие программы и игры.\r\n"
     L"3. «Диски, SMART, ошибки ФС» — свободное место на каждом томе и здоровье диска.\r\n"
     L"4. В работающей Windows: «Параметры» → «Система» → «Память» → «Рекомендации по очистке»; проверьте «Загрузки» и рабочий стол.\r\n\r\n"
     L"Если не хватает места на разделе EFI (ошибка обновления 0x800f0922) — кнопка «Раздел EFI…» на вкладке «2 Не загружается».",
     L"Мастер исправлений (временные файлы)…", "fixes:11,12", L"Установленные приложения…", "apps"},
    {L"Компьютер сам выключается или перезагружается",
     L"Признаки: компьютер внезапно выключается или перезагружается, иногда с синим экраном, чаще под нагрузкой (игры, видео).\r\n"
     L"1. «Сведения о системе» → «Датчики»: температура. Перегрев — почистите от пыли, проверьте вентиляторы и термопасту.\r\n"
     L"2. Проверка памяти Windows: запланируйте и дождитесь результата — ошибки памяти частая причина.\r\n"
     L"3. Были ли синие экраны — пункт «Синий экран» (дампы и вероятный драйвер).\r\n\r\n"
     L"Выключается сразу, без синего экрана и без следов в журнале — часто блок питания или батарея ноутбука.",
     L"Проверка памяти…", "sysrepair-mem", L"Сведения о системе (датчики)…", "sysinfo"},
    {L"BitLocker просит ключ или диск не виден",
     L"Признаки: при включении экран «Восстановление BitLocker» с просьбой ввести ключ; в WinPE диск с Windows не виден в «Целевая ОС» или не открывается.\r\n"
     L"1. Найдите ключ восстановления (48 цифр): учётная запись Microsoft владельца — aka.ms/myrecoverykey (с телефона), администратор организации, распечатка или файл на флешке.\r\n"
     L"2. «BitLocker и драйверы хранилища» → выберите том → «Разблокировать…» и введите ключ (в журнал он не пишется).\r\n"
     L"3. Диск совсем не виден в WinPE (часто ноутбуки с Intel RST/VMD) — там же «Найти драйверы хранилища» и «Загрузить драйвер в WinPE (drvload)…».\r\n\r\n"
     L"Без ключа данные на зашифрованном диске прочитать нельзя — ни этой, ни другой программой.",
     L"BitLocker и драйверы хранилища…", "storagefix", nullptr, nullptr},
    {L"Файлы зашифрованы вирусом или испорчены",
     L"Признаки: у файлов новое странное расширение, документы и фото не открываются, на рабочем столе записка с требованием выкупа.\r\n"
     L"1. Отключите компьютер от сети: шифровальщик может продолжать работу и шифровать сетевые папки.\r\n"
     L"2. «Теневые копии»: если они уцелели, скопируйте предыдущие версии файлов на другой диск.\r\n"
     L"3. Мастер спасения данных — поиск удалённых оригиналов: шифровальщики часто удаляют их после шифрования.\r\n"
     L"4. Не платите выкуп. Поищите бесплатный дешифратор по названию вируса на nomoreransom.org и проверьте компьютер антивирусом.",
     L"Теневые копии…", "shadows", L"Мастер спасения данных…", "rescueguide"},
};

struct Symptom { const wchar_t* text; int triage; int recipe; const wchar_t* tip; };   // triage — номер симптома мастера (-1 — мастер спасения данных); recipe ≥ 0 — рецепт с переходом; tip — всплывающая подсказка
const Symptom kSymptomsUi[] = {
    {L"Не загружается", 0, -1,
     L"Почему Windows не запускается: загрузчик и BCD, раздел EFI, BitLocker, отложенные обновления, последний синий экран. Только проверка — потом рекомендуемое действие."},
    {L"Синий экран", 1, -1,
     L"Разбор синих экранов: коды из журнала и дампов, вероятный драйвер-виновник, результат проверки памяти. Только проверка."},
    {L"Тормозит, зависает", 5, -1,
     L"Почему компьютер медленный или зависает: диск и SMART, свободное место, автозагрузка, службы, ошибки в журнале. Только проверка."},
    {L"Нет интернета", 4, -1,
     L"Проверка сети: адаптеры, IP-адрес, шлюз, DNS, прокси, файл hosts, связь с сайтом. Только проверка."},
    {L"Не работает «Пуск»", 8, -1,
     L"Почему не открываются «Пуск», панель задач, поиск или «Параметры»: оболочка, Проводник, службы. Только проверка."},
    {L"Не печатает", 9, -1,
     L"Проверка печати: служба печати, зависшая очередь, сторонние модули печати, принтеры. Только проверка."},
    {L"Не ставятся обновления", 6, -1,
     L"Почему не ставятся обновления: ошибки установки, отложенные операции, место на разделе EFI, служба обновлений. Только проверка."},
    {L"Пропали файлы", -1, -1,
     L"Мастер спасения данных: удалили, отформатировали, диск RAW, диск умирает — что делать, чего НЕ делать и переход в нужный инструмент."},
    {L"Забыл пароль", -1, 0,
     L"Как снять пароль локальной учётной записи с флешки WinPE и что делать, если вход по учётной записи Microsoft. Шаги и переход в «Снятие пароля»."},
    {L"Не запускаются программы", -1, 1,
     L".exe и ярлыки открываются Блокнотом или не той программой — исправление ассоциаций файлов в мастере исправлений."},
    {L"Временный профиль", -1, 2,
     L"«Вы вошли с временным профилем», «Служба профилей препятствует входу» — шаги и переход в «Профили пользователей»."},
    {L"«Отмена изменений»", -1, 3,
     L"Цикл «Отмена изменений» или зависание после обновления — отмена отложенных операций, удаление последнего обновления."},
    {L"Чёрный экран после входа", -1, 4,
     L"После входа чёрный экран и только курсор — сброс оболочки (Winlogon) и перезапуск Проводника."},
    {L"Сайты не открываются", -1, 5,
     L"Интернет есть, но сайты не открываются, чужие страницы или реклама — сброс прокси, hosts и сетевого стека."},
    {L"«Отключено администратором»", -1, 6,
     L"Заблокированы диспетчер задач, редактор реестра или панель управления — снятие политик и подмены запуска, оставленных вирусом."},
    {L"Мало места на диске", -1, 7,
     L"«Недостаточно места на диске» — очистка временных файлов и кэша, удаление лишних программ, проверка дисков."},
    {L"Сам выключается", -1, 8,
     L"Внезапные выключения и перезагрузки — температура, проверка памяти, синие экраны, блок питания."},
    {L"BitLocker просит ключ", -1, 9,
     L"Экран восстановления BitLocker или диск не виден в WinPE — где взять ключ, разблокировка тома и драйверы хранилища."},
    {L"Файлы зашифрованы", -1, 10,
     L"Вирус-шифровальщик или испорченные файлы — предыдущие версии из теневых копий и поиск удалённых оригиналов."},
};
const int kSymptomCountUi = (int)(sizeof kSymptomsUi / sizeof kSymptomsUi[0]);
HWND g_sym = nullptr;
HWND g_symBtn[kSymptomCountUi] = {};
ULONGLONG g_symClosedAt = 0;
void OpenRecipe(int r);

void RunSymptom(int i) {
    if (i < 0 || i >= kSymptomCountUi) return;
    if (g_running) { MessageBoxW(g_wnd, TrW(L"Дождитесь завершения текущей операции.").c_str(), TrW(L"Занято").c_str(), MB_OK | MB_ICONINFORMATION); return; }
    Logger::I().log(Lvl::Info, "Что случилось? — " + U(TrW(kSymptomsUi[i].text)));
    if (kSymptomsUi[i].recipe >= 0) OpenRecipe(kSymptomsUi[i].recipe);
    else if (kSymptomsUi[i].triage < 0) OpenRescueGuide();
    else OpenTriageWith(kSymptomsUi[i].triage);
}

void CloseSymptoms(bool focusButton) {
    if (!g_sym) return;
    HWND w = g_sym;
    g_sym = nullptr;
    g_symClosedAt = GetTickCount64();
    DestroyWindow(w);
    if (focusButton && g_whatBtn) { SetActiveWindow(g_wnd); SetFocus(g_whatBtn); }
}

void PickSymptom(int i) {
    CloseSymptoms(false);
    PostMessageW(g_wnd, WM_APP_SYMPTOM, (WPARAM)i, 0);
}

const int kSymCols = 4;
void ShowCues();

LRESULT CALLBACK SymProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && g_sym == h) PostMessageW(h, WM_CLOSE, 0, 0);   // щелчок мимо панели — закрыть
            return 0;
        case WM_CLOSE: if (g_sym == h) CloseSymptoms(false); else DestroyWindow(h); return 0;
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id >= IDC_SYM0 && id < IDC_SYM0 + kSymptomCountUi) PickSymptom(id - IDC_SYM0);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->code != TTN_GETDISPINFOW) break;
            auto* di = (NMTTDISPINFOW*)lp;
            static std::wstring tipText, tipTitle;
            for (int i = 0; i < kSymptomCountUi; ++i)
                if ((HWND)di->hdr.idFrom == g_symBtn[i]) {
                    tipTitle = TrW(kSymptomsUi[i].text);
                    tipText = TrW(kSymptomsUi[i].tip) + L"\r\n\r\n" +
                              TrW(kSymptomsUi[i].recipe >= 0 ? L"Откроется: что делать по шагам и кнопка перехода в нужное окно." :
                                  kSymptomsUi[i].triage < 0 ? L"Откроется мастер спасения данных." : L"Откроется мастер «Что случилось?» и сразу начнётся проверка выбранной Windows.");
                    SendMessageW(nh->hwndFrom, TTM_SETTITLEW, TTI_INFO, (LPARAM)tipTitle.c_str());
                    di->lpszText = const_cast<wchar_t*>(tipText.c_str());
                }
            return 0;
        }
        case WM_DRAWITEM: {
            auto* d = (DRAWITEMSTRUCT*)lp;
            if (d->CtlType != ODT_BUTTON) break;
            int si = (int)d->CtlID - IDC_SYM0;   // проверка по симптому — бирюзовый, рецепт с переходом — синий, спасение файлов — зелёный
            const Symptom& sy = kSymptomsUi[si >= 0 && si < kSymptomCountUi ? si : 0];
            theme::DrawButton(d, sy.recipe >= 0 ? theme::Cat::Diag : sy.triage < 0 ? theme::Cat::Protect : theme::Cat::Guide, theme::IsHover(d->hwndItem));
            return TRUE;
        }
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect((HDC)wp, &rc, theme::BgBrush());
            HBRUSH bar = CreateSolidBrush(theme::Accent(theme::Cat::Lang));
            RECT top = {0, 0, rc.right, S(4)};
            FillRect((HDC)wp, &top, bar);
            DeleteObject(bar);
            SetBkMode((HDC)wp, TRANSPARENT);
            SetTextColor((HDC)wp, theme::Text());
            HGDIOBJ of = SelectObject((HDC)wp, theme::Semi());
            RECT t = {S(14), S(10), rc.right - S(14), S(38)};
            DrawTextW((HDC)wp, TrW(L"Что случилось с компьютером?").c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject((HDC)wp, theme::Small());
            SetTextColor((HDC)wp, theme::Mix(theme::Text(), theme::LogBg(), 40));
            RECT f = {S(14), rc.bottom - S(44), rc.right - S(14), rc.bottom - S(4)};
            int fi = -1;   // пункт с фокусом — его пояснение (для работы с клавиатуры, где всплывающей подсказки нет)
            for (int i = 0; i < kSymptomCountUi; ++i) if (GetFocus() == g_symBtn[i]) fi = i;
            std::wstring foot = fi >= 0 ? TrW(kSymptomsUi[fi].tip)
                                        : TrW(L"Бирюзовые — проверка (только чтение), синие — что делать по шагам и переход в нужное окно. Стрелки, Enter, 1–9, Esc — закрыть.");
            DrawTextW((HDC)wp, foot.c_str(), -1, &f, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject((HDC)wp, of);
            return 1;
        }
        case WM_DESTROY: if (g_sym == h) g_sym = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

void OpenSymptoms() {
    if (g_sym) return;
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = SymProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = theme::BgBrush();
        wc.lpszClassName = L"WRSymptoms";
        RegisterClassExW(&wc);
        reg = true;
    }
    RECT br;
    GetWindowRect(g_whatBtn, &br);
    int bw = S(215), bh = S(42), gap = S(8), rows = (kSymptomCountUi + kSymCols - 1) / kSymCols;
    int w = S(14) * 2 + kSymCols * bw + (kSymCols - 1) * gap, h = S(46) + rows * (bh + gap) + S(48);
    g_sym = CreateWindowExW(WS_EX_TOOLWINDOW, L"WRSymptoms", TrW(L"Что случилось?").c_str(), WS_POPUP | WS_BORDER | WS_CLIPCHILDREN,
                            br.left, br.bottom + S(4), w, h, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    for (int i = 0; i < kSymptomCountUi; ++i) {
        std::wstring t = (i < 9 ? std::to_wstring(i + 1) + L"  " : std::wstring(L"     ")) + TrW(kSymptomsUi[i].text);
        g_symBtn[i] = CreateWindowExW(0, L"BUTTON", t.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                      S(14) + (i % kSymCols) * (bw + gap), S(46) + (i / kSymCols) * (bh + gap), bw, bh, g_sym, (HMENU)(INT_PTR)(IDC_SYM0 + i), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_symBtn[i], WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
        theme::AttachHover(g_symBtn[i]);
    }
    HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                               g_sym, nullptr, GetModuleHandleW(nullptr), nullptr);   // подсказки: что делает каждый пункт (принадлежит панели и закрывается вместе с ней)
    if (tip) {
        SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, S(400));
        SendMessageW(tip, TTM_SETDELAYTIME, TTDT_INITIAL, 300);
        SendMessageW(tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
        for (int i = 0; i < kSymptomCountUi; ++i) {
            TOOLINFOW ti{};
            ti.cbSize = sizeof ti;
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = g_sym;
            ti.uId = (UINT_PTR)g_symBtn[i];
            ti.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }
    ShowWindow(g_sym, SW_SHOW);
    SetFocus(g_symBtn[0]);
    ShowCues();
}

void ToggleSymptoms() {
    if (g_sym) { CloseSymptoms(true); return; }
    if (GetTickCount64() - g_symClosedAt < 300) return;   // панель только что закрылась щелчком по этой же кнопке
    OpenSymptoms();
}

// Клавиатура панели: стрелки — по сетке 2×4, Enter/пробел — выбрать, 1–8 — сразу, Esc — закрыть.
bool SymptomKeys(const MSG& msg) {
    if (!g_sym || msg.message != WM_KEYDOWN || GetAncestor(msg.hwnd, GA_ROOT) != g_sym) return false;
    WPARAM k = msg.wParam;
    int cur = 0;
    for (int i = 0; i < kSymptomCountUi; ++i) if (GetFocus() == g_symBtn[i]) cur = i;
    int to = -1;
    if (k == VK_ESCAPE) { CloseSymptoms(true); return true; }
    if (k == VK_RETURN || k == VK_SPACE) { PickSymptom(cur); return true; }
    if (k >= '1' && k <= '9' && (int)(k - '1') < kSymptomCountUi) { PickSymptom((int)(k - '1')); return true; }
    if (k >= VK_NUMPAD1 && k <= VK_NUMPAD9 && (int)(k - VK_NUMPAD1) < kSymptomCountUi) { PickSymptom((int)(k - VK_NUMPAD1)); return true; }
    if (k == VK_RIGHT || (k == VK_TAB && GetKeyState(VK_SHIFT) >= 0)) to = (cur + 1) % kSymptomCountUi;
    else if (k == VK_LEFT || k == VK_TAB) to = (cur + kSymptomCountUi - 1) % kSymptomCountUi;
    else if (k == VK_DOWN) to = (cur + kSymCols) % kSymptomCountUi;
    else if (k == VK_UP) to = (cur + kSymptomCountUi - kSymCols) % kSymptomCountUi;
    if (to < 0) return true;   // прочие клавиши в панели не нужны
    SetFocus(g_symBtn[to]);
    ShowCues();
    for (int i = 0; i < kSymptomCountUi; ++i) InvalidateRect(g_symBtn[i], nullptr, FALSE);
    RECT rc;
    GetClientRect(g_sym, &rc);
    rc.top = rc.bottom - S(46);
    InvalidateRect(g_sym, &rc, TRUE);   // пояснение выбранного пункта внизу панели
    return true;
}

// ---- Рецепт «что делать»: шаги и кнопки перехода в окно, где это чинится ----
HWND g_recipe = nullptr, g_recipeText = nullptr, g_recipeBtn[3] = {};
int g_recipeIdx = -1;
enum { IDC_REC_TEXT = 2200, IDC_REC_B1, IDC_REC_B2, IDC_REC_CLOSE };
void RunFound(int idx);

void RecipeGo(const char* act) {
    if (!act) return;
    if (g_running) { MessageBoxW(g_wnd, TrW(L"Дождитесь завершения текущей операции.").c_str(), TrW(L"Занято").c_str(), MB_OK | MB_ICONINFORMATION); return; }
    std::string a = act;
    std::vector<int> fix;   // «fixes:5,6,13» — мастер исправлений с отмеченными пунктами
    if (a.rfind("fixes:", 0) == 0) {
        for (size_t p = 6; p < a.size();) {
            size_t q = a.find(',', p);
            if (q == std::string::npos) q = a.size();
            int id = atoi(a.substr(p, q - p).c_str());
            if (id > 0) fix.push_back(id);
            p = q + 1;
        }
        a = "fixes";
    }
    for (int i = 0; i < kActionCount; ++i)
        if (a == kActions[i].name) {
            if (fix.empty()) { RunFound(i); return; }
            TabCtrl_SetCurSel(g_tab, kActions[i].tab);   // показать, где кнопка, и открыть мастер с отмеченным пунктом
            ShowTabButtons();
            InvalidateRect(g_tab, nullptr, FALSE);
            if (IsWindowVisible(g_btn[i])) SetFocus(g_btn[i]);
            OpenFixWizardWith(fix);
            return;
        }
}

LRESULT CALLBACK RecipeProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDC_REC_CLOSE) { DestroyWindow(h); return 0; }
            if ((id == IDC_REC_B1 || id == IDC_REC_B2) && g_recipeIdx >= 0) {
                const Recipe& r = kRecipes[g_recipeIdx];
                const char* act = id == IDC_REC_B1 ? r.act1 : r.act2;
                DestroyWindow(h);
                RecipeGo(act);
            }
            return 0;
        }
        case WM_DRAWITEM: {
            auto* d = (DRAWITEMSTRUCT*)lp;
            if (d->CtlType != ODT_BUTTON) break;
            theme::Cat c = theme::Cat::Info;
            if (g_recipeIdx >= 0 && (d->CtlID == IDC_REC_B1 || d->CtlID == IDC_REC_B2)) {
                const char* act = d->CtlID == IDC_REC_B1 ? kRecipes[g_recipeIdx].act1 : kRecipes[g_recipeIdx].act2;
                std::string a = act ? act : "";
                if (a.rfind("fixes:", 0) == 0) a = "fixes";
                c = CatOfAction(a.c_str());
            }
            theme::DrawButton(d, c, theme::IsHover(d->hwndItem));
            return TRUE;
        }
        case WM_CTLCOLORSTATIC:
            if ((HWND)lp == g_recipeText) {
                SetBkColor((HDC)wp, RGB(255, 255, 255));
                SetTextColor((HDC)wp, RGB(20, 30, 50));
                return (LRESULT)GetStockObject(WHITE_BRUSH);
            }
            break;
        case WM_CLOSE: DestroyWindow(h); return 0;
        case WM_DESTROY: if (g_recipe == h) { g_recipe = nullptr; g_recipeIdx = -1; } return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

void OpenRecipe(int r) {
    if (r < 0 || r >= (int)(sizeof kRecipes / sizeof kRecipes[0])) return;
    if (g_recipe) DestroyWindow(g_recipe);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = RecipeProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = theme::BgBrush();
        wc.lpszClassName = L"WRRecipe";
        RegisterClassExW(&wc);
        reg = true;
    }
    const Recipe& rc = kRecipes[r];
    g_recipeIdx = r;
    RECT mr;
    GetWindowRect(g_wnd, &mr);
    int w = S(760), hgt = S(470);
    int x = mr.left + ((int)(mr.right - mr.left) - w) / 2, y = mr.top + S(120);
    g_recipe = CreateWindowExW(0, L"WRRecipe", (TrW(L"Что делать: ") + TrW(rc.title)).c_str(), WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                               x, y, w, hgt, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    RECT cr;
    GetClientRect(g_recipe, &cr);
    int m = S(12), bh = S(36);
    g_recipeText = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", TrW(rc.text).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY,
                                   m, m, cr.right - 2 * m, cr.bottom - 3 * m - bh, g_recipe, (HMENU)(INT_PTR)IDC_REC_TEXT, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_recipeText, WM_SETFONT, (WPARAM)theme::Body(), TRUE);
    int bx = m, by = cr.bottom - m - bh;
    const wchar_t* texts[3] = {rc.btn1, rc.btn2, L"Закрыть"};
    int ids[3] = {IDC_REC_B1, IDC_REC_B2, IDC_REC_CLOSE};
    for (int i = 0; i < 3; ++i) {
        g_recipeBtn[i] = nullptr;
        if (!texts[i]) continue;
        int bw = i == 2 ? S(120) : S(270);
        int xx = i == 2 ? cr.right - m - bw : bx;
        g_recipeBtn[i] = CreateWindowExW(0, L"BUTTON", TrW(texts[i]).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, xx, by, bw, bh, g_recipe, (HMENU)(INT_PTR)ids[i], GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_recipeBtn[i], WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
        theme::AttachHover(g_recipeBtn[i]);
        if (i < 2) bx += bw + S(8);
    }
    Logger::I().log(Lvl::Info, "Что случилось? — " + U(TrW(rc.title)));
    ShowWindow(g_recipe, SW_SHOW);
    SetFocus(g_recipeBtn[0]);
    ShowCues();
}

// Клавиатура рецепта: Tab, стрелки — по кнопкам, Enter — нажать кнопку с фокусом (в тексте — первую), Esc — закрыть.
bool RecipeKeys(const MSG& msg) {
    if (!g_recipe || msg.message != WM_KEYDOWN || GetAncestor(msg.hwnd, GA_ROOT) != g_recipe) return false;
    WPARAM k = msg.wParam;
    HWND f = GetFocus();
    if (k == VK_ESCAPE) { DestroyWindow(g_recipe); SetFocus(g_whatBtn); return true; }
    if (k == VK_RETURN || (k == VK_SPACE && f != g_recipeText)) {
        HWND b = (f == g_recipeBtn[0] || f == g_recipeBtn[1] || f == g_recipeBtn[2]) ? f : g_recipeBtn[0];
        if (b) SendMessageW(g_recipe, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(b), BN_CLICKED), (LPARAM)b);
        return true;
    }
    bool fwd = k == VK_RIGHT || (k == VK_TAB && GetKeyState(VK_SHIFT) >= 0);
    bool back = k == VK_LEFT || (k == VK_TAB && GetKeyState(VK_SHIFT) < 0);
    if (!fwd && !back) return false;   // стрелки вверх/вниз, PgUp/PgDn — прокрутка текста
    if (f == g_recipeText && (k == VK_LEFT || k == VK_RIGHT)) return false;
    std::vector<HWND> order = {g_recipeText};
    for (HWND b : g_recipeBtn) if (b) order.push_back(b);
    int cur = 0;
    for (size_t i = 0; i < order.size(); ++i) if (order[i] == f) cur = (int)i;
    int n = (int)order.size();
    SetFocus(order[(size_t)((cur + (fwd ? 1 : n - 1)) % n)]);
    ShowCues();
    for (HWND b : g_recipeBtn) if (b) InvalidateRect(b, nullptr, FALSE);
    return true;
}

// ---- Ctrl+F: поиск по функциям программы ----
// Панель поверх вкладок: поле ввода и список найденных кнопок («название — вкладка»). Ищется по названию и описанию,
// на обоих языках; все слова запроса должны встретиться. Enter — перейти на вкладку и запустить, Esc — закрыть.
HWND g_find = nullptr, g_findEdit = nullptr, g_findList = nullptr;
ULONGLONG g_findClosedAt = 0;
void StartAction(int idx);

std::wstring Lower(std::wstring t) {
    if (!t.empty()) CharLowerBuffW(&t[0], (DWORD)t.size());
    for (auto& ch : t) if (ch == L'ё') ch = L'е';
    return t;
}

void FindFill() {
    if (!g_findList) return;
    std::wstring q = Lower(GetText(g_findEdit));
    std::vector<std::wstring> words;
    for (size_t i = 0; i < q.size();) {
        size_t j = q.find(L' ', i);
        if (j == std::wstring::npos) j = q.size();
        if (j > i) words.push_back(q.substr(i, j - i));
        i = j + 1;
    }
    struct Hit { int idx; int rank; };
    std::vector<Hit> hits;
    for (int i = 0; i < kActionCount; ++i) {
        const Action& a = kActions[i];
        std::wstring title = Lower(std::wstring(a.text) + L" " + TrW(a.text));
        std::wstring all = title + L" " + Lower(std::wstring(DescOf(a.name)) + L" " + TrW(DescOf(a.name)) + L" " + kTabs[a.tab] + L" " + TrW(kTabs[a.tab]));
        int rank = 0;
        bool ok = true;
        for (auto& w : words) {
            if (title.find(w) != std::wstring::npos) rank += 2;
            else if (all.find(w) != std::wstring::npos) rank += 1;
            else { ok = false; break; }
        }
        if (ok) hits.push_back({i, rank});
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) { return x.rank > y.rank; });
    SendMessageW(g_findList, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_findList, LB_RESETCONTENT, 0, 0);
    for (auto& h : hits) {
        const Action& a = kActions[h.idx];
        std::wstring line = TrW(a.text) + L"   —   " + TrW(kTabs[a.tab]);
        if (UnavailReason(a.name)) line += L"   (" + TrW(L"недоступно") + L")";
        else if (!ShownInMode(h.idx)) line += L"   (" + TrW(L"режим эксперта") + L")";
        int pos = (int)SendMessageW(g_findList, LB_ADDSTRING, 0, (LPARAM)line.c_str());
        SendMessageW(g_findList, LB_SETITEMDATA, (WPARAM)pos, (LPARAM)h.idx);
    }
    if (!hits.empty()) SendMessageW(g_findList, LB_SETCURSEL, 0, 0);
    SendMessageW(g_findList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_findList, nullptr, TRUE);
}

void CloseFind(bool focusMain) {
    if (!g_find) return;
    HWND w = g_find;
    g_find = g_findEdit = g_findList = nullptr;
    g_findClosedAt = GetTickCount64();
    DestroyWindow(w);
    if (focusMain) SetActiveWindow(g_wnd);
}

void PickFound() {
    if (!g_findList) return;
    int sel = (int)SendMessageW(g_findList, LB_GETCURSEL, 0, 0);
    if (sel < 0) return;
    int idx = (int)SendMessageW(g_findList, LB_GETITEMDATA, (WPARAM)sel, 0);
    CloseFind(false);
    PostMessageW(g_wnd, WM_APP_FINDRUN, (WPARAM)idx, 0);
}

void RunFound(int idx) {
    if (idx < 0 || idx >= kActionCount) return;
    TabCtrl_SetCurSel(g_tab, kActions[idx].tab);   // показать, где кнопка живёт
    ShowTabButtons();
    InvalidateRect(g_tab, nullptr, FALSE);
    SetFocus(IsWindowVisible(g_btn[idx]) ? g_btn[idx] : g_tab);   // в простом режиме кнопка эксперта скрыта — запускаем без фокуса на ней
    ShowCues();
    if (g_running) { Logger::I().log(Lvl::Warn, "Дождитесь завершения текущей операции."); return; }
    StartAction(idx);
}

LRESULT CALLBACK FindProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && g_find == h) PostMessageW(h, WM_CLOSE, 0, 0);
            return 0;
        case WM_CLOSE: if (g_find == h) CloseFind(false); else DestroyWindow(h); return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == IDC_FIND_EDIT && HIWORD(wp) == EN_CHANGE) FindFill();
            else if (LOWORD(wp) == IDC_FIND_LIST && HIWORD(wp) == LBN_DBLCLK) PickFound();
            return 0;
        case WM_ERASEBKGND: {
            HDC dc = (HDC)wp;
            RECT rc;
            GetClientRect(h, &rc);
            FillRect(dc, &rc, theme::BgBrush());
            HBRUSH bar = CreateSolidBrush(theme::Accent(theme::Cat::Diag));
            RECT top = {0, 0, rc.right, S(4)};
            FillRect(dc, &top, bar);
            DeleteObject(bar);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, theme::Text());
            HGDIOBJ of = SelectObject(dc, theme::Semi());
            RECT t = {S(14), S(8), rc.right - S(14), S(34)};
            DrawTextW(dc, TrW(L"Найти функцию программы").c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, theme::Small());
            SetTextColor(dc, theme::Mix(theme::Text(), theme::LogBg(), 40));
            RECT f = {S(14), rc.bottom - S(28), rc.right - S(14), rc.bottom - S(6)};
            DrawTextW(dc, TrW(L"Введите слово (например: пароль, BCD, печать, дамп). ↑↓ — выбор, Enter — открыть, Esc — закрыть.").c_str(), -1, &f, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject(dc, of);
            return 1;
        }
        case WM_DESTROY: if (g_find == h) g_find = g_findEdit = g_findList = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

void OpenFind() {
    if (g_find) { SetFocus(g_findEdit); return; }
    if (GetTickCount64() - g_findClosedAt < 300) return;
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = FindProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = theme::BgBrush();
        wc.lpszClassName = L"WRFind";
        RegisterClassExW(&wc);
        reg = true;
    }
    RECT tr;
    GetWindowRect(g_tab, &tr);
    int w = std::min(S(640), (int)(tr.right - tr.left) - S(20)), hgt = std::min(S(420), (int)(tr.bottom - tr.top) + S(120));
    int x = tr.left + ((int)(tr.right - tr.left) - w) / 2, y = tr.top + S(8);
    g_find = CreateWindowExW(WS_EX_TOOLWINDOW, L"WRFind", TrW(L"Поиск").c_str(), WS_POPUP | WS_BORDER | WS_CLIPCHILDREN, x, y, w, hgt, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    g_findEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, S(14), S(38), w - S(30), S(30), g_find, (HMENU)(INT_PTR)IDC_FIND_EDIT, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_findEdit, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    g_findList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, S(14), S(74), w - S(30), hgt - S(74) - S(34), g_find, (HMENU)(INT_PTR)IDC_FIND_LIST, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_findList, WM_SETFONT, (WPARAM)theme::Body(), TRUE);
    FindFill();
    ShowWindow(g_find, SW_SHOW);
    SetFocus(g_findEdit);
}

// Клавиатура панели поиска: ↑↓/PgUp/PgDn — по списку (и из поля ввода), Enter — открыть, Esc — закрыть.
bool FindKeys(const MSG& msg) {
    if (!g_find || msg.message != WM_KEYDOWN || GetAncestor(msg.hwnd, GA_ROOT) != g_find) return false;
    WPARAM k = msg.wParam;
    if (k == VK_ESCAPE) { CloseFind(true); return true; }
    if (k == VK_RETURN) { PickFound(); return true; }
    if (k == VK_UP || k == VK_DOWN || k == VK_PRIOR || k == VK_NEXT) {
        int n = (int)SendMessageW(g_findList, LB_GETCOUNT, 0, 0);
        if (n <= 0) return true;
        int cur = (int)SendMessageW(g_findList, LB_GETCURSEL, 0, 0);
        int step = (k == VK_PRIOR || k == VK_NEXT) ? 8 : 1;
        cur += (k == VK_UP || k == VK_PRIOR) ? -step : step;
        cur = std::max(0, std::min(n - 1, cur));
        SendMessageW(g_findList, LB_SETCURSEL, (WPARAM)cur, 0);
        return true;
    }
    if (k == VK_TAB) { SetFocus(GetFocus() == g_findEdit ? g_findList : g_findEdit); return true; }
    return false;
}

void StartAction(int idx) {
    const Action& a = kActions[idx];
    if (const wchar_t* why = UnavailReason(a.name)) {
        MessageBoxW(g_wnd, TrW(why).c_str(), TrW(L"Недоступно для выбранной системы").c_str(), MB_OK | MB_ICONINFORMATION);
        return;
    }
    RememberRecent(a.name);
    if (!a.fn) {
        if (!strcmp(a.name, "open-report")) OpenLastReport();
        else if (!strcmp(a.name, "catalog")) OpenCatalog();
        else if (!strcmp(a.name, "cmd")) OpenAdminCmd();
        else if (!strcmp(a.name, "bsodref")) OpenBsodReference();
        else if (!strcmp(a.name, "triage")) OpenTriage();
        else if (!strcmp(a.name, "playbooks")) OpenPlaybooks();
        else if (!strcmp(a.name, "registry")) OpenRegistryEditor();
        else if (!strcmp(a.name, "bcd")) OpenBcdManager();
        else if (!strcmp(a.name, "autoruns")) OpenAutoruns();
        else if (!strcmp(a.name, "apps")) OpenInstalledApps();
        else if (!strcmp(a.name, "explorer")) OpenOfflineExplorer();
        else if (!strcmp(a.name, "fixes")) OpenFixWizard();
        else if (!strcmp(a.name, "password")) OpenPasswordTool();
        else if (!strcmp(a.name, "profiles")) OpenProfilesTool();
        else if (!strcmp(a.name, "sysrepair")) OpenSysRepairTool(0);
        else if (!strcmp(a.name, "sysrepair-esp")) OpenSysRepairTool(0);
        else if (!strcmp(a.name, "sysrepair-shell")) OpenSysRepairTool(1);
        else if (!strcmp(a.name, "sysrepair-print")) OpenSysRepairTool(2);
        else if (!strcmp(a.name, "sysrepair-mem")) OpenSysRepairTool(3);
        else if (!strcmp(a.name, "updates")) OpenUpdatesTool();
        else if (!strcmp(a.name, "services")) OpenServicesTool();
        else if (!strcmp(a.name, "accounts")) OpenAccountsTool();
        else if (!strcmp(a.name, "sysinfo")) OpenSysInfoTool();
        else if (!strcmp(a.name, "partition")) OpenPartitionTool();
        else if (!strcmp(a.name, "rstrui")) { Target t = CurrentTarget(); QuickCmd(t.valid && t.online ? 56 : 57); }
        else if (!strcmp(a.name, "restore-info")) QuickCmd(59);
        else if (!strcmp(a.name, "winre")) OpenWinReManager();
        else if (!strcmp(a.name, "winpeusb")) OpenWinPeBuilder();
        else if (!strcmp(a.name, "savedata")) OpenSaveData();
        else if (!strcmp(a.name, "backups")) ManageBackups();
        else if (!strcmp(a.name, "undo")) OpenUndoSession();
        else if (!strcmp(a.name, "changed")) OpenChangedTool();
        else if (!strcmp(a.name, "secureboot")) QuickCmd(80);
        else if (!strcmp(a.name, "storagefix")) OpenStorageAccess();
        else if (!strcmp(a.name, "rescueguide")) OpenRescueGuide();
        else if (!strcmp(a.name, "rescuecopy")) OpenRescueCopy();
        else if (!strcmp(a.name, "rescueimage")) OpenRescueImage();
        else if (!strcmp(a.name, "imageattach")) OpenImageAttach();
        else if (!strcmp(a.name, "shadows")) OpenShadowCopies();
        else if (!strcmp(a.name, "undelete")) OpenUndelete();
        else if (!strcmp(a.name, "winre-menu")) {
            const Env& e = GetEnv();
            if (e.winreShell) {
                if (MessageBoxW(g_wnd, L"Закрыть WinRepair и открыть штатное меню WinRE (Выбор действия)?\n\nПосле выхода из меню можно вернуться через «Командная строка» → WinRepair.exe.", L"WinRE", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    // Если RecEnv.exe был подменён на WinRepair, штатное меню сохранено как RecEnvOrig.exe — запускаем его явно.
                    for (const std::string& orig : {e.sysDrive + "\\sources\\recovery\\RecEnvOrig.exe", e.winDir + "\\System32\\Recovery\\RecEnvOrig.exe"})
                        if (PathExists(orig)) { ShellExecuteW(nullptr, L"open", W(orig).c_str(), nullptr, nullptr, SW_SHOWNORMAL); break; }
                    DestroyWindow(g_wnd);
                }
            } else if (e.isWinRE) {
                std::string rec = PathExists(e.sysDrive + "\\sources\\recovery\\RecEnv.exe") ? e.sysDrive + "\\sources\\recovery\\RecEnv.exe" : e.winDir + "\\System32\\Recovery\\RecEnv.exe";
                ShellExecuteW(g_wnd, L"open", W(rec).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else MessageBoxW(g_wnd, L"Эта функция работает только внутри WinRE. Откройте «WinRE: вход в среду восстановления…», чтобы загрузиться в WinRE.", L"WinRE", MB_OK | MB_ICONINFORMATION);
        }
        else ShowAbout();
        return;
    }
    if (a.confirm && MessageBoxW(g_wnd, a.confirm, L"Подтверждение изменяющего действия", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    if (*DescOf(a.name)) Logger::I().log(Lvl::Info, "Назначение: " + U(std::wstring(DescOf(a.name))));
    RunJob(MakeJob(a.name, a.fn), U(a.text));
}

void StartCommand(const CmdItem& it, const CmdParams& p) {
    JobData* d = MakeJob(fmt("cmd%02d", it.no), ModCommand);
    d->ctx.opt.cmdNo = it.no;
    d->ctx.opt.cp = p;
    RunJob(d, fmt("Команда №%d: %s", it.no, it.title));
}

void ChangeLanguage() {
    if (g_running) { MessageBoxW(g_wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    bool toEn = CurrentLang() == Lang::RU;
    const wchar_t* q = toEn ? L"Switch the interface to English? The program will restart." : L"Сменить язык интерфейса на русский? Программа перезапустится.";
    if (MessageBoxW(g_wnd, q, L"Language / Язык", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    SetLanguage(toEn ? Lang::EN : Lang::RU);
    wchar_t exe[MAX_PATH * 2] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    ShellExecuteW(nullptr, L"open", exe, nullptr, nullptr, SW_SHOWNORMAL);
    DestroyWindow(g_wnd);
}

void OpenLastReport() {
    if (!g_results.lastReportHtml.empty() && PathExists(g_results.lastReportHtml)) OpenPath(g_results.lastReportHtml);
    else Logger::I().log(Lvl::Warn, "HTML-отчёта ещё нет — сначала запустите «Полную диагностику».");
}

void ShowAbout() {
    const Env& e = GetEnv();
    std::string t = fmt("%s %s\nРазработчик: %s\n%s\n\nНативное приложение Win32 (C++17), без зависимостей от .NET, PowerShell и VC++ Runtime.\n\n"
                        "Среда: %s, %s%s\nАдминистратор: %s\nЖурналы и отчёты: %s",
                        kAppName, kAppVersion, WR_COMPANY, WR_COPYRIGHT, e.osName.c_str(), e.arch.c_str(), e.isWinPE ? " (WinPE)" : "", e.isAdmin ? "да" : "нет", DataDir().c_str());
    MessageBoxW(g_wnd, W(t).c_str(), L"О программе WinRepair", MB_OK | MB_ICONINFORMATION);
}

void CopyLog() {   // whole log to the clipboard (handy for pasting into a ticket or a message)
    std::wstring w = GetText(g_log), n;
    for (size_t i = 0; i < w.size(); ++i) {
        n += w[i];
        if (w[i] == L'\r' && (i + 1 >= w.size() || w[i + 1] != L'\n')) n += L'\n';
    }
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (n.size() + 1) * sizeof(wchar_t));
    if (g) {
        memcpy(GlobalLock(g), n.c_str(), (n.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
    SetWindowTextW(g_status, L"Журнал скопирован в буфер обмена.");
}

void SaveLogAs() {
    wchar_t file[MAX_PATH] = L"WinRepair_log.txt";
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = g_wnd;
    o.lpstrFilter = L"Текст (*.txt)\0*.txt\0Все файлы\0*.*\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.Flags = OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&o)) return;
    std::wstring w = GetText(g_log), n;
    for (size_t i = 0; i < w.size(); ++i) {   // RichEdit stores line breaks as a lone CR
        n += w[i];
        if (w[i] == L'\r' && (i + 1 >= w.size() || w[i + 1] != L'\n')) n += L'\n';
    }
    if (WriteText(U(file), U(n))) Logger::I().log(Lvl::Ok, "Журнал сохранён: " + U(file));
}

// ---- command catalogue window ---------------------------------------------------------------------------
Target CurrentTarget() {
    int ti = (int)SendMessageW(g_target, CB_GETCURSEL, 0, 0);
    return (ti >= 0 && ti < (int)g_targets.size()) ? g_targets[ti] : Target();
}

// Функции, которым нужна работающая Windows (или сама среда WinRE): при другой цели кнопка серая,
// подсказка и щелчок объясняют почему. Кнопка не отключается совсем — иначе не видна подсказка и её не выбрать с клавиатуры.
const wchar_t* UnavailReason(const char* name) {
    const Env& e = GetEnv();
    if (!strcmp(name, "restorepoint") || !strcmp(name, "sysrepair-shell")) {
        Target t = CurrentTarget();
        if (e.isWinPE || !t.valid || !t.online)
            return L"Только в работающей Windows. Сейчас выбрана офлайн-Windows с диска или программа запущена из WinPE/WinRE — загрузите эту Windows и запустите WinRepair в ней.";
    }
    if (!strcmp(name, "winre-menu") && !e.isWinRE)
        return L"Только внутри среды восстановления WinRE. Чтобы попасть в неё — «WinRE: вход в среду восстановления, WinRE + WinRepair…» на этой же вкладке.";
    return nullptr;
}

bool ShownInMode(int i) { return !g_simple || !ExpertOnly(kActions[i].name); }

void UpdateModeButton() {
    if (!g_modeBtn) return;
    SetWindowTextW(g_modeBtn, TrW(g_simple ? L"Режим: простой" : L"Режим: эксперт").c_str());
    InvalidateRect(g_modeBtn, nullptr, FALSE);
}

void ToggleMode() {
    g_simple = !g_simple;
    SetSetting("mode", g_simple ? "simple" : "expert");
    UpdateModeButton();
    HWND f = GetFocus();
    ShowTabButtons();   // и Layout
    if (f && !IsWindowVisible(f)) SetFocus(g_modeBtn);
    InvalidateRect(g_wnd, nullptr, TRUE);
    Logger::I().log(Lvl::Info, g_simple ? "Простой режим: показаны основные кнопки (остальные — в режиме эксперта и через поиск Ctrl+F)." : "Режим эксперта: показаны все кнопки и параметры.");
}

// ---- Быстрая проверка при запуске и при смене цели: цветные точки на вкладках ----
// Только чтение файлов, без реестра и внешних программ — в отдельном потоке, за доли секунды:
// незавершённая установка обновлений (pending.xml) — «2 Не загружается», свежие дампы синих экранов — «3 Синий экран и сбои»,
// мало места на диске Windows — «5 Диски и данные». Уровень: 1 — внимание (оранжевая точка), 2 — проблема (красная).
struct QuickCheck { std::string winDir; int level[6] = {}; std::string note[6]; };
QuickCheck g_quick;
std::string g_quickLogged;

DWORD WINAPI QuickCheckThread(LPVOID p) {
    std::unique_ptr<Target> t((Target*)p);
    auto* r = new QuickCheck;
    r->winDir = t->winDir;
    if (PathExists(t->winDir + "\\WinSxS\\pending.xml")) {
        r->level[1] = 1;
        r->note[1] = "незавершённая установка обновлений (WinSxS\\pending.xml) — если Windows не загружается или крутит «Отмена изменений», отмените отложенные операции";
    }
    {
        ULONGLONG now = 0;
        FILETIME fnow;
        GetSystemTimeAsFileTime(&fnow);
        now = ((ULONGLONG)fnow.dwHighDateTime << 32) | fnow.dwLowDateTime;
        const ULONGLONG day = 864000000000ULL;
        int week = 0, month = 0;
        ULONGLONG newest = 0;
        auto look = [&](const std::string& mask) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(W(mask).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                ULONGLONG ft = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
                if (ft > now) continue;
                if (now - ft <= 7 * day) ++week;
                if (now - ft <= 30 * day) ++month;
                newest = std::max(newest, ft);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        look(t->winDir + "\\Minidump\\*.dmp");
        look(t->winDir + "\\MEMORY.DMP");
        if (month) {
            r->level[2] = week ? 2 : 1;
            r->note[2] = fmt("синих экранов за 30 дней: %d (за 7 дней: %d), последний — %s", month, week, FileTimeStr(newest).c_str());
        }
    }
    {
        ULARGE_INTEGER freeB{}, total{};
        if (!t->root.empty() && GetDiskFreeSpaceExW(W(t->root).c_str(), &freeB, &total, nullptr) && total.QuadPart) {
            ULONGLONG f = freeB.QuadPart, all = total.QuadPart;
            int lvl = (f < (2ULL << 30) || f * 100 < all * 5) ? 2 : (f * 100 < all * 10) ? 1 : 0;
            if (lvl) {
                r->level[4] = lvl;
                r->note[4] = fmt("на диске %s мало места: свободно %s из %s — обновления и восстановление могут не работать", t->root.c_str(), fmtBytes(f, CurrentLang() == Lang::EN).c_str(), fmtBytes(all, CurrentLang() == Lang::EN).c_str());
            }
        }
    }
    if (!g_wnd || !PostMessageW(g_wnd, WM_APP_QUICKCHECK, 0, (LPARAM)r)) delete r;
    return 0;
}

void StartQuickCheck() {
    Target t = CurrentTarget();
    if (!t.valid || t.winDir == g_quick.winDir) return;
    g_quick = QuickCheck();
    g_quick.winDir = t.winDir;   // пока идёт проверка — точек нет
    HANDLE h = CreateThread(nullptr, 0, QuickCheckThread, new Target(t), 0, nullptr);
    if (h) CloseHandle(h);
}

void QuickCheckDone(QuickCheck* r) {
    std::unique_ptr<QuickCheck> q(r);
    if (q->winDir != CurrentTarget().winDir) return;   // цель уже сменили
    g_quick = *q;
    if (g_tab) InvalidateRect(g_tab, nullptr, FALSE);
    ShowTabButtons();
    if (g_quickLogged == q->winDir) return;
    g_quickLogged = q->winDir;
    int n = 0;
    for (int i = 0; i < 6; ++i)
        if (q->level[i]) {
            ++n;
            Logger::I().log(q->level[i] > 1 ? Lvl::Error : Lvl::Warn, Tr("Быстрая проверка") + " (" + U(TrW(kTabs[i])) + "): " + Tr(q->note[i]));
        }
    if (!n) Logger::I().log(Lvl::Ok, Tr("Быстрая проверка: замечаний нет (обновления, синие экраны, место на диске).") + " " + q->winDir);
}

std::wstring QuickNote(int tab) {
    if (tab < 0 || tab >= 6 || !g_quick.level[tab] || g_quick.winDir != CurrentTarget().winDir) return L"";
    return TrW(L"Замечено: ") + W(Tr(g_quick.note[tab]));
}

// ---- «Недавние ▾»: последние запущенные функции (запоминаются между запусками) ----
std::vector<std::string> g_recent;

void LoadRecent() {
    g_recent.clear();
    std::string v = GetSetting("recent");
    for (size_t i = 0; i < v.size();) {
        size_t j = v.find(',', i);
        if (j == std::string::npos) j = v.size();
        if (j > i) g_recent.push_back(v.substr(i, j - i));
        i = j + 1;
    }
}

void RememberRecent(const char* name) {
    if (!strcmp(name, "open-report")) return;
    g_recent.erase(std::remove(g_recent.begin(), g_recent.end(), std::string(name)), g_recent.end());
    g_recent.insert(g_recent.begin(), name);
    if (g_recent.size() > 8) g_recent.resize(8);
    std::string v;
    for (const auto& n : g_recent) v += (v.empty() ? "" : ",") + n;
    SetSetting("recent", v);
}

void RunFound(int idx);
void ShowRecentMenu() {
    HMENU m = CreatePopupMenu();
    int n = 0;
    for (const auto& name : g_recent)
        for (int i = 0; i < kActionCount; ++i)
            if (name == kActions[i].name) {
                std::wstring t = TrW(kActions[i].text) + L"\t" + TrW(kTabs[kActions[i].tab]);
                AppendMenuW(m, MF_STRING, (UINT_PTR)(IDC_RECENT0 + i), t.c_str());
                ++n;
                break;
            }
    if (!n) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, TrW(L"(пока ничего не запускалось)").c_str());
    RECT r;
    GetWindowRect(g_recentBtn, &r);
    int c = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, r.right, r.bottom, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (c >= IDC_RECENT0 && c < IDC_RECENT0 + kActionCount) RunFound(c - IDC_RECENT0);
}

void RefreshAvailability() {
    for (int i = 0; i < kActionCount; ++i)
        if (g_btn[i]) InvalidateRect(g_btn[i], nullptr, FALSE);
    StartQuickCheck();
}

CmdParams ReadParams() {
    CmdParams p;
    p.vol = trim(U(GetText(g_catEd[0])));
    p.src = trim(U(GetText(g_catEd[1])));
    p.host = trim(U(GetText(g_catEd[2])));
    p.win = trim(U(GetText(g_catEd[3])));
    p.efi = trim(U(GetText(g_catEd[4])));
    p.bcd = trim(U(GetText(g_catEd[5])));
    return p;
}

const CmdItem* CatSelected() {
    int s = (int)SendMessageW(g_catList, LB_GETCURSEL, 0, 0);
    if (s < 0 || s >= (int)g_catMap.size()) return nullptr;
    return &Catalog()[(size_t)g_catMap[(size_t)s]];
}

void CatUpdate() {
    const CmdItem* it = CatSelected();
    unsigned mask = it ? it->params : 0;
    for (int i = 0; i < 6; ++i) { EnableWindow(g_catEd[i], (mask & (1u << i)) != 0); EnableWindow(g_catLb[i], (mask & (1u << i)) != 0); }
    EnableWindow(g_catFind, (mask & P_BCD) != 0);
    EnableWindow(g_catRun, it != nullptr && !g_running);
    if (!it) { SetWindowTextW(g_catDesc, L"Выберите команду в списке."); return; }
    std::string sw = ScopeWarning(*it, CurrentTarget());
    std::string t = fmt("Команда №%d\r\nКатегория: %s\r\nТип: %s\r\nУровень: %s\r\n\r\n%s\r\n%s\r\nБудет выполнено:\r\n%s", it->no, it->cat, KindText(it->kind),
                        RiskText(it->risk), it->note, sw.empty() ? "" : ("\r\n" + sw + "\r\n").c_str(), CmdBuild(*it, ReadParams(), CurrentTarget(), "<папка отчёта>\\scratch", "<временный файл>").c_str());
    SetWindowTextW(g_catDesc, W(t).c_str());
}

void CatFillList() {
    int fi = (int)SendMessageW(g_catFilter, CB_GETCURSEL, 0, 0);
    std::string cat = (fi > 0 && fi <= (int)g_catCats.size()) ? g_catCats[(size_t)fi - 1] : "";
    SendMessageW(g_catList, LB_RESETCONTENT, 0, 0);
    g_catMap.clear();
    const auto& all = Catalog();
    for (size_t i = 0; i < all.size(); ++i) {
        if (!cat.empty() && cat != all[i].cat) continue;
        std::string line = fmt("%2d. [%s] %s", all[i].no, Tr(all[i].cat).c_str(), Tr(all[i].title).c_str());
        SendMessageW(g_catList, LB_ADDSTRING, 0, (LPARAM)W(line).c_str());
        g_catMap.push_back((int)i);
    }
    SendMessageW(g_catList, LB_SETCURSEL, 0, 0);
}

bool ConfirmStart(HWND owner, const CmdItem& it, const CmdParams& p) {
    std::string err;
    if (!CmdValidate(it, p, err)) { MessageBoxW(owner, W(err).c_str(), L"Проверьте параметры", MB_OK | MB_ICONWARNING); return false; }
    Target t = CurrentTarget();
    std::string sw = ScopeWarning(it, t);
    std::string msg = fmt("Команда №%d [%s]\n\n%s\n\nЦелевая ОС: %s\nТип: %s\nУровень: %s\n\n", it.no, it.cat,
                          CmdBuild(it, p, t, "<папка отчёта>\\scratch", "<временный файл>").c_str(), t.valid ? t.label.c_str() : "не выбрана", KindText(it.kind), RiskText(it.risk));
    if (!sw.empty()) msg += sw + "\n\n";
    msg += it.kind == CKind::Manual ? "Будет показана инструкция. Ничего не выполняется.\n\nПоказать?" : "Выполнить эту команду?";
    UINT flags = MB_YESNO | (it.risk == Risk::Safe ? MB_ICONQUESTION : (MB_ICONWARNING | MB_DEFBUTTON2));
    if (MessageBoxW(owner, W(msg).c_str(), L"Подтверждение команды", flags) != IDYES) return false;
    if (it.risk == Risk::Danger &&
        MessageBoxW(owner, L"ОПАСНАЯ операция: возможна потеря загрузки или данных.\n\nУ вас есть резервная копия, и вы понимаете последствия?\nПодтвердите повторно.",
                    L"Повторное подтверждение", MB_YESNO | MB_ICONSTOP | MB_DEFBUTTON2) != IDYES)
        return false;
    return true;
}

void CatRun() {
    if (g_running) { MessageBoxW(g_cat, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    const CmdItem* it = CatSelected();
    if (!it) { MessageBoxW(g_cat, L"Выберите команду.", L"Каталог команд", MB_OK | MB_ICONINFORMATION); return; }
    CmdParams p = ReadParams();
    if (ConfirmStart(g_cat, *it, p)) StartCommand(*it, p);
}

void QuickCmd(int no) {
    if (g_running) { MessageBoxW(g_wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    const CmdItem* it = FindCmd(no);
    if (!it) return;
    Target t = CurrentTarget();
    CmdParams p;
    p.vol = t.valid ? std::string(1, t.letter()) + ":" : "C:";
    p.win = t.valid ? t.winDir : "C:\\Windows";
    p.host = trim(U(GetText(g_host)));
    p.src = trim(U(GetText(g_source)));
    if (ConfirmStart(g_wnd, *it, p)) StartCommand(*it, p);
}

void CatFindBcd() {
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    auto st = FindBcdStores();
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
    SendMessageW(g_catEd[5], CB_RESETCONTENT, 0, 0);
    g_bcdPaths.clear();
    for (auto& s : st) { if (s.path.empty()) continue; SendMessageW(g_catEd[5], CB_ADDSTRING, 0, (LPARAM)W(s.label).c_str()); g_bcdPaths.push_back(s.path); }
    if (g_bcdPaths.empty()) MessageBoxW(g_cat, L"Хранилища BCD не найдены.", L"BCD", MB_OK | MB_ICONINFORMATION);
    else { SendMessageW(g_catEd[5], CB_SHOWDROPDOWN, TRUE, 0); }
}

HWND MkC(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
    HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    bool push = !wcscmp(cls, L"BUTTON") && (style & 0xF) <= BS_DEFPUSHBUTTON;   // command buttons of tool windows are bold
    SendMessageW(h, WM_SETFONT, (WPARAM)(push ? theme::Semi() : g_font), TRUE);
    return h;
}

// Цвет и метка команды каталога по действию: синий — только чтение, бирюзовый — открывает окно Windows,
// оранжевый — меняет систему, красный — опасно, серый — только инструкция (ничего не запускается).
COLORREF CatToneColor(const CmdItem& it, const wchar_t** label) {
    const wchar_t* l;
    COLORREF c;
    if (it.kind == CKind::Manual) { l = L"инструкция"; c = RGB(110, 118, 130); }
    else if (it.risk == Risk::Danger) { l = L"опасно"; c = RGB(200, 32, 32); }
    else if (it.risk == Risk::Changing) { l = L"меняет систему"; c = RGB(214, 110, 0); }
    else if (it.kind == CKind::Launch) { l = L"окно Windows"; c = RGB(0, 137, 123); }
    else { l = L"только чтение"; c = RGB(26, 103, 210); }
    if (label) *label = l;
    return c;
}

void CatDrawItem(const DRAWITEMSTRUCT* d) {
    if (d->itemID == (UINT)-1) return;
    HDC dc = d->hDC;
    RECT r = d->rcItem;
    bool sel = (d->itemState & ODS_SELECTED) != 0;
    const auto& all = Catalog();
    int idx = (d->itemID < g_catMap.size()) ? g_catMap[d->itemID] : -1;
    const wchar_t* lbl = L"";
    COLORREF acc = idx >= 0 ? CatToneColor(all[(size_t)idx], &lbl) : RGB(120, 120, 120);
    HBRUSH bg = CreateSolidBrush(sel ? theme::Mix(RGB(255, 255, 255), acc, 22) : (d->itemID % 2 ? RGB(250, 251, 253) : RGB(255, 255, 255)));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    RECT st{r.left, r.top + S(1), r.left + S(6), r.bottom - S(1)};
    HBRUSH sb = CreateSolidBrush(acc);
    FillRect(dc, &st, sb);
    // метка типа справа — цветная «плашка»
    std::wstring tag = TrW(lbl);
    HGDIOBJ of = SelectObject(dc, theme::Small());
    SIZE ts{};
    GetTextExtentPoint32W(dc, tag.c_str(), (int)tag.size(), &ts);
    RECT pill{r.right - ts.cx - S(18), r.top + S(4), r.right - S(6), r.bottom - S(4)};
    HBRUSH pb = CreateSolidBrush(theme::Mix(RGB(255, 255, 255), acc, sel ? 30 : 14));
    HPEN pp = CreatePen(PS_SOLID, 1, acc);
    HGDIOBJ ob = SelectObject(dc, pb), op = SelectObject(dc, pp);
    RoundRect(dc, pill.left, pill.top, pill.right, pill.bottom, S(10), S(10));
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pb);
    DeleteObject(pp);
    DeleteObject(sb);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, acc);
    DrawTextW(dc, tag.c_str(), -1, &pill, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    // текст команды
    SelectObject(dc, sel ? theme::Semi() : g_font);
    SetTextColor(dc, theme::Text());
    wchar_t buf[600] = L"";
    SendMessageW(d->hwndItem, LB_GETTEXT, d->itemID, (LPARAM)buf);
    RECT tr{r.left + S(14), r.top, pill.left - S(8), r.bottom};
    DrawTextW(dc, buf, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) theme::DrawFocusRing(dc, r);   // хорошо заметно с клавиатуры
}

void CatLayout(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    int W_ = rc.right, H = rc.bottom, m = S(8);
    int leftW = std::max(S(380), W_ * 56 / 100);
    MoveWindow(g_catFilter, m, m, leftW, S(300), TRUE);
    MoveWindow(g_catList, m, m + S(32), leftW, H - 2 * m - S(32), TRUE);
    int x = leftW + 2 * m, rw = W_ - x - m, y = m;
    int descH = std::max(S(120), H - S(6 * 50) - S(60) - 2 * m);
    MoveWindow(g_catDesc, x, y, rw, descH, TRUE);
    y += descH + m;
    for (int i = 0; i < 6; ++i) {
        MoveWindow(g_catLb[i], x, y, i == 5 ? rw - S(110) : rw, S(18), TRUE);
        MoveWindow(g_catEd[i], x, y + S(18), rw, i == 5 ? S(300) : S(24), TRUE);
        if (i == 5) MoveWindow(g_catFind, x + rw - S(106), y - S(2), S(106), S(20), TRUE);
        y += S(50);
    }
    MoveWindow(g_catRun, x, H - m - S(32), S(150), S(32), TRUE);
    MoveWindow(g_catClose, x + S(160), H - m - S(32), S(110), S(32), TRUE);
}

void CatContextMenu(HWND h, HWND src, LPARAM lp) {
    POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
    if (lp == (LPARAM)-1) { RECT r; GetWindowRect(src, &r); pt = {r.left + S(20), r.top + S(20)}; }
    else if (src == g_catList) {   // right-click selects the item under the pointer
        POINT c = pt;
        ScreenToClient(src, &c);
        DWORD r = (DWORD)SendMessageW(src, LB_ITEMFROMPOINT, 0, MAKELPARAM(c.x, c.y));
        if (HIWORD(r) == 0 && LOWORD(r) != 0xFFFF) { SendMessageW(src, LB_SETCURSEL, LOWORD(r), 0); CatUpdate(); }
    }
    const CmdItem* it = CatSelected();
    enum { K_RUN = 1, K_NAME, K_CMD, K_CLOSE };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (it && !g_running ? 0 : MF_GRAYED), K_RUN, TrW(L"Выполнить выбранную команду").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (it ? 0 : MF_GRAYED), K_NAME, TrW(L"Копировать название").c_str());
    AppendMenuW(m, MF_STRING | (it ? 0 : MF_GRAYED), K_CMD, TrW(L"Копировать текст команды").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, K_CLOSE, TrW(L"Закрыть").c_str());
    SetForegroundWindow(h);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, nullptr);
    DestroyMenu(m);
    if (c == K_RUN) CatRun();
    else if (c == K_NAME && it) PutClipboard(W(fmt("%d  %s", it->no, it->title)));
    else if (c == K_CMD && it) PutClipboard(W(CmdBuild(*it, ReadParams(), CurrentTarget(), "<папка отчёта>\\scratch", "<временный файл>")));
    else if (c == K_CLOSE) DestroyWindow(h);
}

LRESULT CALLBACK CatProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_CONTEXTMENU: CatContextMenu(h, (HWND)wp, lp); return 0;
        case WM_SIZE: if (g_catClose) CatLayout(h); return 0;
        case WM_MEASUREITEM: { auto* mi = (MEASUREITEMSTRUCT*)lp; if (mi->CtlID == IDC_CAT_LIST) { mi->itemHeight = S(28); return TRUE; } break; }
        case WM_DRAWITEM: {
            auto* d = (DRAWITEMSTRUCT*)lp;
            if (d->CtlID == IDC_CAT_LIST) { CatDrawItem(d); return TRUE; }
            if (d->CtlType == ODT_BUTTON) {
                theme::Cat c = d->CtlID == IDC_CAT_RUN ? theme::Cat::Repair : d->CtlID == IDC_CAT_FIND ? theme::Cat::Diag : theme::Cat::Info;
                theme::DrawButton(d, c, theme::IsHover(d->hwndItem));
                return TRUE;
            }
            break;
        }
        case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize.x = S(820); mm->ptMinTrackSize.y = S(560); return 0; }
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == IDC_CAT_LIST && code == LBN_SELCHANGE) CatUpdate();
            else if (id == IDC_CAT_LIST && code == LBN_DBLCLK) CatRun();
            else if (id == IDC_CAT_FILTER && code == CBN_SELCHANGE) { CatFillList(); CatUpdate(); }
            else if (id >= IDC_CAT_E0 && id < IDC_CAT_E0 + 5 && code == EN_CHANGE) CatUpdate();
            else if (id == IDC_CAT_E0 + 5 && code == CBN_SELCHANGE) { int si = (int)SendMessageW(g_catEd[5], CB_GETCURSEL, 0, 0); if (si >= 0 && si < (int)g_bcdPaths.size()) { SetWindowTextW(g_catEd[5], W(g_bcdPaths[(size_t)si]).c_str()); CatUpdate(); } }
            else if (id == IDC_CAT_E0 + 5 && code == CBN_EDITCHANGE) CatUpdate();
            else if (id == IDC_CAT_FIND) CatFindBcd();
            else if (id == IDC_CAT_RUN) CatRun();
            else if (id == IDC_CAT_CLOSE) DestroyWindow(h);
            return 0;
        }
        case WM_DESTROY: g_cat = nullptr; return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

void OpenCatalog() {
    if (g_cat) { ShowWindow(g_cat, SW_RESTORE); SetForegroundWindow(g_cat); return; }
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = CatProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.hbrBackground = theme::BgBrush();
        wc.lpszClassName = L"WinRepairCatalog";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_cat = CreateWindowExW(0, L"WinRepairCatalog", L"Каталог команд — каждое действие требует подтверждения", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, S(1060), S(680), g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND h = g_cat;
    g_catFilter = MkC(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDC_CAT_FILTER);
    SendMessageW(g_catFilter, CB_ADDSTRING, 0, (LPARAM)TrP(L"Все категории"));
    g_catCats.clear();
    for (const auto& it : Catalog())
        if (std::find(g_catCats.begin(), g_catCats.end(), std::string(it.cat)) == g_catCats.end()) g_catCats.push_back(it.cat);
    for (const auto& c : g_catCats) SendMessageW(g_catFilter, CB_ADDSTRING, 0, (LPARAM)W(c).c_str());
    SendMessageW(g_catFilter, CB_SETCURSEL, 0, 0);
    g_catList = MkC(h, L"LISTBOX", L"", LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, IDC_CAT_LIST, WS_EX_CLIENTEDGE);
    g_catDesc = MkC(h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, IDC_CAT_DESC, WS_EX_CLIENTEDGE);
    static const wchar_t* lbl[6] = {L"Том (например C:)", L"Источник (/Source: папка или wim:файл:индекс)", L"Узел / имя (host, IP)", L"Путь Windows (например C:\\Windows)", L"EFI-раздел (буква, например S:)", L"BCD-хранилище (файл; пусто = хранилище текущей среды)"};
    Target t = CurrentTarget();
    std::string def[6] = {t.valid ? std::string(1, t.letter()) + ":" : "C:", trim(U(GetText(g_source))), trim(U(GetText(g_host))), t.valid ? t.winDir : "C:\\Windows", "", ""};
    for (int i = 0; i < 6; ++i) {
        g_catLb[i] = MkC(h, L"STATIC", lbl[i], SS_LEFT, IDC_CAT_L0 + i);
        if (i == 5) g_catEd[i] = MkC(h, L"COMBOBOX", W(def[i]).c_str(), CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP, IDC_CAT_E0 + i);
        else g_catEd[i] = MkC(h, L"EDIT", W(def[i]).c_str(), ES_AUTOHSCROLL | WS_TABSTOP, IDC_CAT_E0 + i, WS_EX_CLIENTEDGE);
    }
    g_catFind = MkC(h, L"BUTTON", L"Найти BCD", BS_OWNERDRAW | WS_TABSTOP, IDC_CAT_FIND);
    g_catRun = MkC(h, L"BUTTON", L"Выполнить…", BS_OWNERDRAW | WS_TABSTOP, IDC_CAT_RUN);
    g_catClose = MkC(h, L"BUTTON", L"Закрыть", BS_OWNERDRAW | WS_TABSTOP, IDC_CAT_CLOSE);
    for (HWND b : {g_catFind, g_catRun, g_catClose}) theme::AttachHover(b);
    SendMessageW(g_catDesc, WM_SETFONT, (WPARAM)g_mono, TRUE);
    CatLayout(h);
    CatFillList();
    CatUpdate();
    ShowWindow(h, SW_SHOW);
}

HWND Mk(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
    HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, g_wnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_font, TRUE);
    return h;
}

void CreateControls() {
    const Env& e = GetEnv();
    g_banner = Mk(L"STATIC", L"", SS_LEFT, IDC_BANNER);
    std::string b = fmt("Среда: %s, %s%s  |  Администратор: %s  |  Версия %s", e.osName.c_str(), e.arch.c_str(), e.isWinRE ? "  [WinRE]" : (e.isWinPE ? "  [WinPE]" : ""), e.isAdmin ? "да" : "НЕТ", kAppVersion);
    SetWindowTextW(g_banner, W(b).c_str());
    ShowWindow(g_banner, SW_HIDE);
    g_hdrSub = W(e.osName);
    g_chips.push_back({W(e.arch), 0});
    if (e.isWinRE) g_chips.push_back({L"WinRE", 0}); else if (e.isWinPE) g_chips.push_back({L"WinPE", 0});
    g_chips.push_back({e.isAdmin ? W("Администратор: да") : W("БЕЗ прав администратора"), e.isAdmin ? 1 : 2});
    g_chips.push_back({W(std::string("v") + kAppVersion), 0});
    g_langBtn = Mk(L"BUTTON", CurrentLang() == Lang::RU ? L"English" : L"Русский", BS_OWNERDRAW | WS_TABSTOP, IDC_LANG);
    g_exitBtn = Mk(L"BUTTON", L"Выход", BS_OWNERDRAW | WS_TABSTOP, IDC_EXIT);
    g_helpBtn = Mk(L"BUTTON", L"Справка", BS_OWNERDRAW | WS_TABSTOP, IDC_HELPBTN);
    g_findBtn = Mk(L"BUTTON", L"Поиск (Ctrl+F)", BS_OWNERDRAW | WS_TABSTOP, IDC_FINDBTN);
    g_recentBtn = Mk(L"BUTTON", L"Недавние ▾", BS_OWNERDRAW | WS_TABSTOP, IDC_RECENT);
    LoadRecent();
    g_whatBtn = Mk(L"BUTTON", L"Что случилось? ▾", BS_OWNERDRAW | WS_TABSTOP, IDC_WHAT);
    g_lbl[0] = Mk(L"STATIC", L"Целевая ОС:", SS_LEFT, IDC_L1);
    g_target = Mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IDC_TARGET);
    g_refreshBtn = Mk(L"BUTTON", L"Обновить", BS_OWNERDRAW | WS_TABSTOP, IDC_REFRESH);
    g_simple = GetSetting("mode") == "simple";
    g_modeBtn = Mk(L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP, IDC_MODE);
    UpdateModeButton();
    g_lbl[1] = Mk(L"STATIC", L"Период, дней:", SS_LEFT, IDC_L2);
    g_hint = Mk(L"STATIC", L"", SS_LEFT, IDC_L6);
    g_stage = Mk(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, IDC_DESC);
    g_undoBtn = Mk(L"BUTTON", L"Отменить изменения сеанса…", BS_OWNERDRAW | WS_TABSTOP, IDC_UNDO);
    g_aboutBtn = Mk(L"BUTTON", L"О программе WinRepair", BS_OWNERDRAW | WS_TABSTOP, IDC_ABOUT);
    g_days = Mk(L"EDIT", L"3", ES_NUMBER | WS_TABSTOP, IDC_DAYS, WS_EX_CLIENTEDGE);
    g_ext = Mk(L"BUTTON", L"Расширенный режим (ScanHealth, chkdsk /scan)", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_EXT);
    g_force = Mk(L"BUTTON", L"Точка восстановления: игнорировать лимит 24 ч", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_FORCE);
    g_lbl[2] = Mk(L"STATIC", L"Хост для проверки:", SS_LEFT, IDC_L3);
    g_host = Mk(L"EDIT", L"www.microsoft.com", ES_AUTOHSCROLL | WS_TABSTOP, IDC_HOST, WS_EX_CLIENTEDGE);
    g_lbl[3] = Mk(L"STATIC", L"Порт:", SS_LEFT, IDC_L4);
    g_port = Mk(L"EDIT", L"443", ES_NUMBER | WS_TABSTOP, IDC_PORT, WS_EX_CLIENTEDGE);
    g_lbl[4] = Mk(L"STATIC", L"Источник DISM (/Source):", SS_LEFT, IDC_L5);
    g_source = Mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_SOURCE, WS_EX_CLIENTEDGE);
    g_tab = Mk(WC_TABCONTROLW, L"", WS_TABSTOP | WS_CLIPSIBLINGS | TCS_OWNERDRAWFIXED | TCS_FIXEDWIDTH | TCS_MULTILINE, IDC_TAB);
    for (int i = 0; i < (int)(sizeof kTabs / sizeof kTabs[0]); ++i) {
        TCITEMW it{};
        it.mask = TCIF_TEXT;
        it.pszText = (LPWSTR)kTabs[i];
        TabCtrl_InsertItem(g_tab, i, &it);
    }
    for (int i = 0; i < kActionCount; ++i) {
        g_btn[i] = Mk(L"BUTTON", kActions[i].text, BS_OWNERDRAW | WS_TABSTOP, IDC_ACTION0 + i);
        SetParent(g_btn[i], g_wnd);
        SetWindowPos(g_btn[i], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    {   // RichEdit (msftedit.dll) gives per-level colours; fall back to a plain EDIT where it is missing (some WinPE images)
        g_logRich = LoadLibraryW(L"msftedit.dll") != nullptr;
        g_log = Mk(g_logRich ? L"RICHEDIT50W" : L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL | ES_AUTOHSCROLL, IDC_LOG, WS_EX_CLIENTEDGE);
        if (!g_log && g_logRich) {
            g_logRich = false;
            g_log = Mk(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL | ES_AUTOHSCROLL, IDC_LOG, WS_EX_CLIENTEDGE);
        }
        if (g_logRich) SendMessageW(g_log, EM_SETBKGNDCOLOR, 0, (LPARAM)theme::LogBg());
    }
    SendMessageW(g_log, WM_SETFONT, (WPARAM)g_mono, TRUE);
    SendMessageW(g_log, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
    g_cancelBtn = Mk(L"BUTTON", L"Отмена", BS_OWNERDRAW | WS_TABSTOP, IDC_CANCEL);
    Mk(L"BUTTON", L"Открыть папку отчётов", BS_OWNERDRAW | WS_TABSTOP, IDC_OPENREP);
    Mk(L"BUTTON", L"Открыть лог-файл", BS_OWNERDRAW | WS_TABSTOP, IDC_OPENLOG);
    Mk(L"BUTTON", L"Сохранить журнал…", BS_OWNERDRAW | WS_TABSTOP, IDC_SAVELOG);
    Mk(L"BUTTON", L"Копировать журнал", BS_OWNERDRAW | WS_TABSTOP, IDC_COPYLOG);
    Mk(L"BUTTON", L"Очистить", BS_OWNERDRAW | WS_TABSTOP, IDC_CLEAR);
    g_prog = Mk(PROGRESS_CLASSW, L"", PBS_MARQUEE, IDC_PROG);
    g_status = Mk(L"STATIC", L"Готово", SS_LEFT, IDC_STATUS);
    SendMessageW(g_tab, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    SendMessageW(g_target, WM_SETFONT, (WPARAM)theme::Big(), TRUE);
    SendMessageW(g_target, CB_SETITEMHEIGHT, (WPARAM)-1, S(22));
    SendMessageW(g_lbl[0], WM_SETFONT, (WPARAM)theme::Big(), TRUE);
    SendMessageW(g_hint, WM_SETFONT, (WPARAM)theme::Body(), TRUE);
    for (HWND o : {g_lbl[1], g_lbl[2], g_lbl[3], g_lbl[4], g_ext, g_force}) SendMessageW(o, WM_SETFONT, (WPARAM)theme::Big(), TRUE);   // option captions: big and bold
    for (HWND o : {g_days, g_host, g_port, g_source}) SendMessageW(o, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    SendMessageW(g_stage, WM_SETFONT, (WPARAM)theme::Semi(), TRUE);
    EnableWindow(g_cancelBtn, FALSE);
    ShowWindow(g_prog, SW_HIDE);
    for (HWND hb : {g_langBtn, g_exitBtn, g_helpBtn, g_refreshBtn, g_cancelBtn, GetDlgItem(g_wnd, IDC_OPENREP), GetDlgItem(g_wnd, IDC_OPENLOG), GetDlgItem(g_wnd, IDC_SAVELOG), GetDlgItem(g_wnd, IDC_COPYLOG), GetDlgItem(g_wnd, IDC_CLEAR), g_undoBtn, g_aboutBtn, g_whatBtn, g_findBtn, g_modeBtn, g_recentBtn}) theme::AttachHover(hb);
    for (int i = 0; i < kActionCount; ++i) theme::AttachHover(g_btn[i]);
    FillTargets();
    ShowTabButtons();
    SetWindowSubclass(g_log, LogSubProc, 7, 0);
    CreateTooltips();
}

// ---- right-click menus -----------------------------------------------------------------------------------
std::wstring Tm(const wchar_t* ru) { return TrW(ru); }

std::wstring StripAmp(std::wstring t) {
    t.erase(std::remove(t.begin(), t.end(), L'&'), t.end());
    return t;
}

void PutClipboard(const std::wstring& txt) {
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (txt.size() + 1) * sizeof(wchar_t));
    if (g) {
        memcpy(GlobalLock(g), txt.c_str(), (txt.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

POINT MenuPoint(HWND src, LPARAM lp) {
    POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
    if (lp == (LPARAM)-1) {   // keyboard (Shift+F10 / menu key): below the control
        RECT r;
        GetWindowRect(src, &r);
        pt = {r.left + S(12), r.top + S(12)};
    }
    return pt;
}

enum { CM_RUN = 1, CM_ABOUT, CM_COPYNAME, CM_COPYDESC, CM_COPYSEL, CM_SELALL, CM_COPYALL, CM_SAVE, CM_OPENLOG, CM_CLEAR, CM_OPENREP,
       CM_REFRESH, CM_LANG, CM_EXIT, CM_TAB0 = 100 };

// Menu for a command button: run it, read what it does, copy its name or description.
void CommandMenu(int idx, POINT pt) {
    const Action& a = kActions[idx];
    std::wstring name = W(U(std::wstring(a.text)));
    while (!name.empty() && (name.back() == L'\u2026' || name.back() == L'.')) name.pop_back();
    std::wstring desc = W(U(std::wstring(DescOf(a.name))));
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_running ? MF_GRAYED : 0), CM_RUN, (Tm(L"Запустить: ") + name).c_str());
    AppendMenuW(m, MF_STRING | (desc.empty() ? MF_GRAYED : 0), CM_ABOUT, Tm(L"Что делает эта команда…").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_COPYNAME, Tm(L"Копировать название").c_str());
    AppendMenuW(m, MF_STRING | (desc.empty() ? MF_GRAYED : 0), CM_COPYDESC, Tm(L"Копировать описание").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_OPENREP, Tm(L"Открыть папку отчётов").c_str());
    SetForegroundWindow(g_wnd);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    switch (c) {
        case CM_RUN: if (!g_running) StartAction(idx); break;
        case CM_ABOUT: MessageBoxW(g_wnd, desc.c_str(), name.c_str(), MB_OK | MB_ICONINFORMATION); break;
        case CM_COPYNAME: PutClipboard(name); break;
        case CM_COPYDESC: PutClipboard(desc); break;
        case CM_OPENREP: SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(IDC_OPENREP, 0), 0); break;
    }
}

// Menu for the log pane.
void LogMenu(POINT pt) {
    DWORD s0 = 0, s1 = 0;
    SendMessageW(g_log, EM_GETSEL, (WPARAM)&s0, (LPARAM)&s1);
    bool hasSel = s1 > s0;
    bool empty = GetWindowTextLengthW(g_log) == 0;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (hasSel ? 0 : MF_GRAYED), CM_COPYSEL, Tm(L"Копировать выделенное").c_str());
    AppendMenuW(m, MF_STRING | (empty ? MF_GRAYED : 0), CM_SELALL, Tm(L"Выделить всё").c_str());
    AppendMenuW(m, MF_STRING | (empty ? MF_GRAYED : 0), CM_COPYALL, Tm(L"Копировать весь журнал").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (empty ? MF_GRAYED : 0), CM_SAVE, Tm(L"Сохранить журнал…").c_str());
    AppendMenuW(m, MF_STRING, CM_OPENLOG, Tm(L"Открыть файл журнала").c_str());
    AppendMenuW(m, MF_STRING, CM_OPENREP, Tm(L"Открыть папку отчётов").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (empty ? MF_GRAYED : 0), CM_CLEAR, Tm(L"Очистить").c_str());
    SetForegroundWindow(g_wnd);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    switch (c) {
        case CM_COPYSEL: SendMessageW(g_log, WM_COPY, 0, 0); break;
        case CM_SELALL: SendMessageW(g_log, EM_SETSEL, 0, -1); break;
        case CM_COPYALL: CopyLog(); break;
        case CM_SAVE: SaveLogAs(); break;
        case CM_OPENLOG: SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(IDC_OPENLOG, 0), 0); break;
        case CM_OPENREP: SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(IDC_OPENREP, 0), 0); break;
        case CM_CLEAR: SetWindowTextW(g_log, L""); break;
    }
}

// Tab strip menu: jump to a tab.
void GeneralMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    int cur = TabCtrl_GetCurSel(g_tab);
    for (int i = 0; i < (int)(sizeof kTabs / sizeof kTabs[0]); ++i)
        AppendMenuW(m, MF_STRING | (i == cur ? MF_CHECKED : 0), CM_TAB0 + i, TrW(kTabs[i]).c_str());
    SetForegroundWindow(g_wnd);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (c >= CM_TAB0 && c < CM_TAB0 + 16) { TabCtrl_SetCurSel(g_tab, c - CM_TAB0); ShowTabButtons(); }
}

void OnContextMenu(HWND src, LPARAM lp) {
    POINT pt = MenuPoint(src, lp);
    if (src == g_log) { LogMenu(pt); return; }
    int id = GetDlgCtrlID(src);
    if (id >= IDC_ACTION0 && id < IDC_ACTION0 + kActionCount) { CommandMenu(id - IDC_ACTION0, pt); return; }
    if (src == g_tab) GeneralMenu(pt);   // tab strip: go to a tab; other places have no menu of their own
}

// the log (RichEdit) has its own built-in menu; route it to ours so Save / Clear / Open are there too
LRESULT CALLBACK LogSubProc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (m == WM_CONTEXTMENU) { OnContextMenu(h, lp); return 0; }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, LogSubProc, 7);
    return DefSubclassProc(h, m, wp, lp);
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_CREATE: g_wnd = h; return 0;
        case WM_CONTEXTMENU: OnContextMenu((HWND)wp, lp); return 0;
        case WM_SIZE: if (g_tab) Layout(); InvalidateRect(h, nullptr, FALSE); return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            RECT hr = rc;
            hr.bottom = S(72);
            theme::PaintHeader(dc, hr, g_icon, W(kAppName), g_hdrSub, g_chips, S(8) + S(104) + S(8) + S(96) + S(8) + S(110) + S(14));
            theme::PaintLegend(dc, S(10), hr.bottom + S(7), rc.right - S(20) - S(150) - S(6) - S(130) - S(10));   // справа — «Недавние» и «Поиск»
            theme::PaintTargetPanel(dc, g_targetFrame);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_DRAWITEM: {
            auto* di = (DRAWITEMSTRUCT*)lp;
            if (di->CtlType == ODT_TAB) {
                wchar_t buf[128] = {0};
                TCITEMW ti{};
                ti.mask = TCIF_TEXT;
                ti.pszText = buf;
                ti.cchTextMax = 127;
                TabCtrl_GetItem(g_tab, di->itemID, &ti);
                theme::DrawTab(di, buf, TabCat((int)di->itemID), (di->itemState & ODS_SELECTED) != 0);
                int qi = (int)di->itemID;
                if (qi >= 0 && qi < 6 && g_quick.level[qi] && g_quick.winDir == CurrentTarget().winDir) {   // точка быстрой проверки
                    int d = S(12), x = di->rcItem.right - d - S(8), y = di->rcItem.top + S(6);
                    HBRUSH br = CreateSolidBrush(g_quick.level[qi] > 1 ? RGB(214, 40, 40) : RGB(240, 140, 0));
                    HPEN pen = CreatePen(PS_SOLID, S(2), RGB(255, 255, 255));
                    HGDIOBJ ob = SelectObject(di->hDC, br), op = SelectObject(di->hDC, pen);
                    Ellipse(di->hDC, x, y, x + d, y + d);
                    SelectObject(di->hDC, ob); SelectObject(di->hDC, op);
                    DeleteObject(br); DeleteObject(pen);
                }
                return TRUE;
            }
            if (di->CtlType != ODT_BUTTON) break;
            int id = (int)di->CtlID;
            theme::Cat c = theme::Cat::Info;
            DRAWITEMSTRUCT grey;   // недоступно для выбранной цели — рисуем серой, но кнопка остаётся рабочей (подсказка, клавиатура)
            const wchar_t* why = (id >= IDC_ACTION0 && id < IDC_ACTION0 + kActionCount) ? UnavailReason(kActions[id - IDC_ACTION0].name) : nullptr;
            if (why) { grey = *di; grey.itemState |= ODS_DISABLED; di = &grey; }
            if (id >= IDC_ACTION0 && id < IDC_ACTION0 + kActionCount) c = CatOfAction(kActions[id - IDC_ACTION0].name);
            else if (id == IDC_EXIT) c = theme::Cat::Exit;
            else if (id == IDC_LANG) c = theme::Cat::Lang;
            else if (id == IDC_HELPBTN) c = theme::Cat::Help;
            else if (id == IDC_WHAT) c = theme::Cat::Lang;
            else if (id == IDC_FINDBTN || id == IDC_RECENT) c = theme::Cat::Diag;
            else if (id == IDC_MODE) c = g_simple ? theme::Cat::Help : theme::Cat::Mode;
            else if (id == IDC_CANCEL) c = theme::Cat::Repair;
            else if (id == IDC_REFRESH) c = theme::Cat::Diag;
            else if (id == IDC_UNDO) c = CatOfAction("undo");
            else if (id == IDC_ABOUT) c = CatOfAction("about");
            theme::DrawButton(di, c, theme::IsHover(di->hwndItem));
            return TRUE;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)wp;
            if ((HWND)lp == g_log) {
                SetTextColor(dc, theme::LogText());
                SetBkColor(dc, theme::LogBg());
                return (LRESULT)theme::LogBrush();
            }
            if ((HWND)lp == g_lbl[0]) {   // "Target OS" label sits on the highlighted panel
                SetBkColor(dc, theme::TintColor());
                SetTextColor(dc, RGB(16, 78, 168));
                return (LRESULT)theme::TintBrush();
            }
            SetBkMode(dc, TRANSPARENT);
            if ((HWND)lp == g_stage || (HWND)lp == g_hint || (HWND)lp == g_lbl[1] || (HWND)lp == g_lbl[2] || (HWND)lp == g_lbl[3] || (HWND)lp == g_lbl[4] || (HWND)lp == g_ext || (HWND)lp == g_force) {   // they sit on the grey tab page, not on the white window background
                SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
                SetTextColor(dc, (HWND)lp == g_stage ? theme::Mix(theme::Accent(TabCat(TabCtrl_GetCurSel(g_tab))), RGB(0, 0, 0), 30) : ((HWND)lp == g_hint ? RGB(52, 64, 88) : RGB(20, 30, 50)));
                return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
            }
            SetTextColor(dc, (HWND)lp == g_hint ? RGB(88, 100, 122) : theme::Text());
            return (LRESULT)theme::BgBrush();
        }
        case WM_GETMINMAXINFO: {
            auto* mm = (MINMAXINFO*)lp;
            mm->ptMinTrackSize.x = S(920);
            mm->ptMinTrackSize.y = S(720);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nh = (NMHDR*)lp;
            if (nh->code == TTN_GETDISPINFOW && nh->hwndFrom == g_tip) { TooltipNeedText((NMTTDISPINFOW*)lp); return 0; }
            if (nh->hwndFrom == g_tab && nh->code == TCN_SELCHANGE) ShowTabButtons();
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDC_TARGET && HIWORD(wp) == CBN_SELCHANGE) RefreshAvailability();
            else if (id >= IDC_ACTION0 && id < IDC_ACTION0 + kActionCount) { if (!g_running) StartAction(id - IDC_ACTION0); }
            else if (id == IDC_UNDO) { if (!g_running) OpenUndoSession(); }
            else if (id == IDC_ABOUT) { if (!g_running) ShowAbout(); }
            else if (id == IDC_CANCEL) { g_cancel = true; Logger::I().log(Lvl::Warn, "Запрошена отмена…"); }
            else if (id == IDC_REFRESH) { FillTargets(); Logger::I().log(Lvl::Info, fmt("Найдено целевых ОС: %zu", g_targets.size())); }
            else if (id == IDC_CLEAR) SetWindowTextW(g_log, L"");
            else if (id == IDC_LANG) ChangeLanguage();
            else if (id == IDC_HELPBTN) ShowHelp("");
            else if (id == IDC_WHAT) ToggleSymptoms();
            else if (id == IDC_FINDBTN) OpenFind();
            else if (id == IDC_RECENT) ShowRecentMenu();
            else if (id == IDC_MODE) ToggleMode();
            else if (id == IDC_EXIT) SendMessageW(h, WM_CLOSE, 0, 0);
            else if (id == IDC_OPENLOG) OpenPath(Logger::I().path());
            else if (id == IDC_OPENREP) OpenPath(g_lastOut.empty() ? DataDir() + "Reports" : g_lastOut);
            else if (id == IDC_SAVELOG) SaveLogAs();
            else if (id == IDC_COPYLOG) CopyLog();
            return 0;
        }
        case WM_APP_ASK: {
            struct AskData { std::wstring title, prompt, def; std::string out; bool ok; };
            auto* d = (AskData*)lp;
            std::vector<wr::ui::FormField> f(1);
            f[0].label = d->prompt;
            f[0].value = d->def;
            d->ok = wr::ui::FormDialog(h, d->title, f);
            if (d->ok) d->out = U(f[0].value);
            return 0;
        }
        case WM_APP_CONFIRM: {
            struct ConfData { std::wstring text; int level; bool yes; };
            auto* d = (ConfData*)lp;
            UINT fl = MB_YESNO | (d->level >= 2 ? MB_ICONSTOP : d->level == 1 ? MB_ICONWARNING : MB_ICONQUESTION) | (d->level > 0 ? MB_DEFBUTTON2 : 0);
            d->yes = MessageBoxW(h, d->text.c_str(), L"Подтверждение шага сценария", fl) == IDYES;
            return 0;
        }
        case WM_APP_OPENWIN: {
            std::unique_ptr<std::string> n((std::string*)lp);
            if (*n == "storage") wr::OpenStorageAccess();
            else if (*n == "bcd") wr::OpenBcdManager();
            else if (*n == "autoruns") wr::OpenAutoruns();
            else if (*n == "apps") wr::OpenInstalledApps();
            else if (*n == "explorer") wr::OpenOfflineExplorer();
            else if (*n == "registry") wr::OpenRegistryEditor();
            else if (*n == "winre") wr::OpenWinReManager();
            else if (*n == "fixes") wr::OpenFixWizard();
            else if (*n == "password") wr::OpenPasswordTool();
            else if (*n == "profiles") wr::OpenProfilesTool();
            else if (*n == "sysrepair") wr::OpenSysRepairTool(0);
            else if (*n == "changed") wr::OpenChangedTool();
            else if (*n == "sysrepair-esp") wr::OpenSysRepairTool(0);
            else if (*n == "sysrepair-shell") wr::OpenSysRepairTool(1);
            else if (*n == "sysrepair-print") wr::OpenSysRepairTool(2);
            else if (*n == "sysrepair-mem") wr::OpenSysRepairTool(3);
            else if (*n == "updates") wr::OpenUpdatesTool();
            else if (*n == "services") wr::OpenServicesTool();
            else if (*n == "accounts") wr::OpenAccountsTool();
            else if (*n == "sysinfo") wr::OpenSysInfoTool();
            else if (*n == "partition") wr::OpenPartitionTool();
            else if (*n == "triage") wr::OpenTriage();
            else if (*n == "rescueguide") wr::OpenRescueGuide();
            else if (*n == "playbooks") wr::OpenPlaybooks();
            else if (*n == "catalog") OpenCatalog();
            return 0;
        }
        case WM_APP_SYMPTOM: RunSymptom((int)wp); return 0;
        case WM_APP_FINDRUN: RunFound((int)wp); return 0;
        case WM_APP_QUICKCHECK: QuickCheckDone((QuickCheck*)lp); return 0;
        case WM_APP_LOG: {
            std::unique_ptr<std::string> s((std::string*)lp);
            AppendLog(*s);
            return 0;
        }
        case WM_APP_STATUS: {
            std::unique_ptr<std::string> s((std::string*)lp);
            SetWindowTextW(g_status, s->empty() ? L"Выполняется…" : W(*s).c_str());
            return 0;
        }
        case WM_APP_DONE: {
            double sec = (double)(GetTickCount64() - g_jobStart) / 1000.0;
            SetRunning(false);
            Logger::I().log(g_cancel ? Lvl::Warn : Lvl::Ok, fmt("────── ЗАВЕРШЕНО за %.1f с%s. Отчёт: %s", sec, g_cancel ? " (отменено)" : "", g_lastOut.c_str()));
            SetWindowTextW(g_status, W(fmt("Готово (%.1f с). Отчёт: %s", sec, g_lastOut.c_str())).c_str());
            if (!g_results.lastReportHtml.empty() && g_lastOut.find("_full") != std::string::npos && !g_cancel) OpenLastReport();
            if (g_jobName == "drvload" || g_jobName == "bl-unlock") FillTargets();
            UiJobDone();
            return 0;
        }
        case WM_CLOSE:
            if (GetEnv().winreShell && !g_running) {
                int r = MessageBoxW(h, L"Вы в WinRE с WinRepair.\n\nДа — выйти из WinRepair и открыть штатное меню WinRE.\nНет — перезагрузить компьютер.\nОтмена — остаться в WinRepair.", L"Выход из WinRepair", MB_YESNOCANCEL | MB_ICONQUESTION);
                if (r == IDCANCEL) return 0;
                if (r == IDNO) { RunProcess(RebootCommand(), "", nullptr, nullptr, 20); return 0; }
            }
            if (g_running && MessageBoxW(h, L"Операция выполняется. Прервать и выйти?", L"Выход", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
            g_cancel = true;
            {
                std::vector<BackupItem> bk = ListBackups();
                if (!bk.empty()) {
                    std::wstring msg = W(fmt("На диске остались резервные копии состояния проверенных систем (кусты реестра, BCD).\n\n%s\nДа — удалить копии сейчас.\nНет — оставить (удалить можно позже кнопкой «Резервные копии…»; при запуске на другом ПК копии чужих систем будут предложены к удалению).\nОтмена — не выходить.", BackupsSummary(bk).c_str()));
                    int r = MessageBoxW(h, msg.c_str(), L"Резервные копии", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2);
                    if (r == IDCANCEL) { g_cancel = false; return 0; }
                    if (r == IDYES) Logger::I().log(Lvl::Ok, fmt("Удалено резервных копий: %d", DeleteBackups(bk)));
                }
            }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

namespace wr {
Target UiCurrentTarget() { return CurrentTarget(); }
std::vector<Target> UiTargets() { return g_targets; }
bool UiRunning() { return g_running; }
void UiRefreshTargets() { FillTargets(); }
void UiSelectTarget(const Target& t) {
    for (size_t i = 0; i < g_targets.size(); ++i)
        if (g_targets[i].winDir == t.winDir) { SendMessageW(g_target, CB_SETCURSEL, (WPARAM)i, 0); RefreshAvailability(); return; }
}
void UiRunCatalog(int no) { QuickCmd(no); }
bool UiConfirm(const std::wstring& text, int level) {
    if (!g_wnd) return false;  // headless: risky steps are never confirmed automatically
    struct ConfData { std::wstring text; int level; bool yes; } d{text, level, false};
    SendMessageW(g_wnd, WM_APP_CONFIRM, 0, (LPARAM)&d);
    return d.yes;
}
bool UiAsk(const std::wstring& title, const std::wstring& prompt, const std::wstring& def, std::string& out) {
    if (!g_wnd) { out = U(def); return true; }
    struct AskData { std::wstring title, prompt, def; std::string out; bool ok; } d{title, prompt, def, "", false};
    SendMessageW(g_wnd, WM_APP_ASK, 0, (LPARAM)&d);
    out = d.out;
    return d.ok;
}
void UiOpenWindow(const std::string& name) {
    if (g_wnd) PostMessageW(g_wnd, WM_APP_OPENWIN, 0, (LPARAM) new std::string(name));
}
void UiOpenUndoSession() { if (!g_running) OpenUndoSession(); }
void UiRunModule(const std::string& name) {
    for (int i = 0; i < kActionCount; ++i)
        if (!strcmp(kActions[i].name, name.c_str())) { StartAction(i); return; }
}
// «Стоп» из окна инструмента — то же, что кнопка «Отмена» главного окна.
void UiCancelJob() {
    if (!g_running) return;
    g_cancel = true;
    Logger::I().log(Lvl::Warn, "Запрошена отмена…");
}
void UiStartJob(const std::string& name, const std::string& title, std::function<void(Ctx&)> fn, const Target* target) {
    if (g_running) { MessageBoxW(g_wnd, L"Дождитесь завершения текущей операции.", L"Занято", MB_OK | MB_ICONINFORMATION); return; }
    JobData* d = MakeJob(name, fn);
    if (target) d->ctx.target = *target;
    RunJob(d, title);
}
}  // namespace wr

namespace {

int RunHeadless() {
    // wrapper: WinRepair.exe /full [/out:<dir>]  -> full diagnostic without UI; exit code 0 = ok, 2 = poor health
    std::string out;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        std::wstring a = argv[i];
        if (a.rfind(L"/out:", 0) == 0) out = U(a.substr(5));
    }
    if (argv) LocalFree(argv);
    if (out.empty()) out = DataDir() + "Reports\\" + Stamp() + "_full\\";
    if (out.back() != '\\') out += '\\';
    MakeDirs(out);
    Results res;
    Ctx c;
    auto t = FindTargets();
    if (!t.empty()) c.target = t[0];
    c.outDir = out;
    c.res = &res;
    ModFull(c);
    return res.lastReportHtml.empty() ? 1 : 0;
}

IntegrityReport g_integrity;

// Аварийное завершение: в WinPE/WinRE журнал лежит на RAM-диске X: и пропадает после перезагрузки,
// поэтому запись об ошибке дублируется в корень флешки (или другого доступного диска) и показывается на экране.
// Вкладки и кнопки главного окна с клавиатуры (в WinRE на ноутбуке тачпад часто не работает — нет драйвера I2C):
// Ctrl+Tab / Ctrl+Shift+Tab — следующая/предыдущая вкладка, Ctrl+1…9 — по номеру; на полосе вкладок Enter, пробел
// или стрелка вниз — к кнопкам вкладки; стрелки на кнопках — к соседней кнопке, вверх с первого ряда — к вкладкам.
bool IsActionBtn(HWND h) { int id = GetDlgCtrlID(h); return id >= IDC_ACTION0 && id < IDC_ACTION0 + kActionCount; }
bool NotActionBtn(HWND h) { return !IsActionBtn(h); }
HWND FirstActionBtn() {
    HWND best = nullptr;
    RECT br{};
    for (int i = 0; i < kActionCount; ++i) {
        if (!g_btn[i] || !IsWindowVisible(g_btn[i]) || !IsWindowEnabled(g_btn[i])) continue;
        RECT r;
        GetWindowRect(g_btn[i], &r);
        if (!best || r.top < br.top - 4 || (r.top - br.top <= 4 && br.top - r.top <= 4 && r.left < br.left)) { best = g_btn[i]; br = r; }
    }
    return best;
}
void ShowCues() {
    SendMessageW(g_wnd, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
    if (g_sym) SendMessageW(g_sym, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
    if (g_recipe) SendMessageW(g_recipe, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
}

bool MainTabKeys(const MSG& msg) {
    if (msg.message != WM_KEYDOWN || !g_tab || GetKeyState(VK_MENU) < 0) return false;
    if (GetAncestor(msg.hwnd, GA_ROOT) != g_wnd) return false;
    WPARAM k = msg.wParam;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    HWND f = GetFocus();
    if (ctrl) {
        int n = TabCtrl_GetItemCount(g_tab), cur = TabCtrl_GetCurSel(g_tab), to = -1;
        if (n <= 0) return false;
        if (k == VK_TAB) to = (cur + (GetKeyState(VK_SHIFT) < 0 ? n - 1 : 1)) % n;
        else if (k >= '1' && k <= '9') to = (int)(k - '1');
        else if (k >= VK_NUMPAD1 && k <= VK_NUMPAD9) to = (int)(k - VK_NUMPAD1);
        if (to < 0 || to >= n) return false;
        TabCtrl_SetCurSel(g_tab, to);
        ShowTabButtons();
        SetFocus(g_tab);
        ShowCues();
        InvalidateRect(g_tab, nullptr, FALSE);
        return true;
    }
    if (f == g_tab && (k == VK_RETURN || k == VK_SPACE || k == VK_DOWN)) {   // войти во вкладку
        HWND b = FirstActionBtn();
        if (b) { SetFocus(b); ShowCues(); }
        return true;
    }
    if (f && (k == VK_LEFT || k == VK_RIGHT || k == VK_UP || k == VK_DOWN)) {
        wchar_t cls[16] = {0};
        GetClassNameW(f, cls, 16);
        if (_wcsicmp(cls, L"Button") != 0) return false;   // списки, поля, полоса вкладок — стрелки как обычно
        if (IsActionBtn(f)) {
            HWND nb = wr::ui::ArrowNeighbor(g_wnd, f, (UINT)k, IsActionBtn);
            if (!nb && k == VK_UP) { SetFocus(g_tab); ShowCues(); InvalidateRect(g_tab, nullptr, FALSE); return true; }
            wr::ui::FocusWithCues(nb);
            return true;
        }
        wr::ui::FocusWithCues(wr::ui::ArrowNeighbor(g_wnd, f, (UINT)k, NotActionBtn));
        return true;
    }
    return false;
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
    void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
    wchar_t mod[MAX_PATH] = L"?";
    HMODULE hm = nullptr;
    if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &hm))
        GetModuleFileNameW(hm, mod, MAX_PATH);
    unsigned long long off = (unsigned long long)((const char*)addr - (const char*)hm);
    const char* step = CrashStepNow();
    bool en = CurrentLang() == Lang::EN;
    std::string text = fmt(en ? "%s %s: crashed.\r\nException code: 0x%08lX\r\nModule: %s + 0x%llX\r\nAction: %s\r\nOS: %s%s\r\nLog: %s\r\n"
                              : "%s %s: аварийное завершение.\r\nКод исключения: 0x%08lX\r\nМодуль: %s + 0x%llX\r\nДействие: %s\r\nОС: %s%s\r\nЖурнал: %s\r\n",
                           kAppName, kAppVersion, (unsigned long)code, U(mod).c_str(), off, step ? step : "—",
                           GetEnv().osName.c_str(), GetEnv().isWinPE ? " (WinPE)" : "", Logger::I().path().c_str());
    Logger::I().log(Lvl::Error, text);
    std::string saved;
    if (GetEnv().isWinPE) {
        std::string stick, other;
        for (char d = 'C'; d <= 'Z'; ++d) {
            if (d == 'X') continue;
            std::string r = std::string(1, d) + ":\\";
            UINT t = GetDriveTypeW(W(r).c_str());
            if (t != DRIVE_REMOVABLE && t != DRIVE_FIXED) continue;
            if (stick.empty() && PathExists(r + "sources\\boot.wim")) stick = r;
            else if (other.empty() && t == DRIVE_FIXED && PathExists(r + "Windows\\System32\\config\\SYSTEM")) other = r;
        }
        for (const std::string& r : {stick, other}) {
            if (r.empty()) continue;
            std::string f = r + "WinRepair_crash_" + Stamp() + ".txt";
            if (WriteText(f, text, false)) { saved = f; break; }
        }
    }
    std::string msg = text + (saved.empty() ? std::string() : (en ? "\r\nSaved to: " : "\r\nЗапись сохранена: ") + saved + "\r\n") +
                      (en ? "\r\nThe program will close." : "\r\nПрограмма будет закрыта.");
    (MessageBoxW)(nullptr, WRaw(msg).c_str(), en ? L"WinRepair — crash" : L"WinRepair — аварийное завершение", MB_OK | MB_ICONSTOP | MB_SYSTEMMODAL);
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    SetUnhandledExceptionFilter(CrashFilter);
    InitEnvironment();
    InitLanguage();
    Logger::I().init(DataDir() + "Logs\\");
    ReloadPlaybooks();
    Logger::I().log(Lvl::Info, fmt("%s %s запущен. ОС: %s, %s%s, админ=%s", kAppName, kAppVersion, GetEnv().osName.c_str(), GetEnv().arch.c_str(),
                                   GetEnv().isWinPE ? " (WinPE)" : "", GetEnv().isAdmin ? "да" : "нет"));
    g_integrity = RunIntegrityCheck();
    Logger::I().log(g_integrity.tampered() ? Lvl::Error : Lvl::Info, IntegritySummary(g_integrity));
    for (auto& f : g_integrity.mismatched) Logger::I().log(Lvl::Error, "Файл изменён относительно MANIFEST.sha256: " + f);
    std::wstring cl = GetCommandLineW();
    if (g_integrity.tampered() && cl.find(L"/full") == std::wstring::npos)
        MessageBoxW(nullptr, W("Обнаружено нарушение целостности программы (см. журнал).\nФайлы могли быть изменены или повреждены. Используйте программу только если доверяете источнику.").c_str(),
                    W("WinRepair — целостность").c_str(), MB_ICONSTOP | MB_OK);
    if (cl.find(L"/full") != std::wstring::npos) return RunHeadless();

    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_TAB_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    HDC dc = GetDC(nullptr);
    g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);

    theme::Init(g_dpi);
    g_font = theme::Body();
    g_mono = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"WinRepairMain";
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    g_icon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, S(48), S(48), 0);
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, (W(kAppName) + L" — диагностика и ремонт Windows").c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, S(1120), S(840), nullptr, nullptr, hi, nullptr);
    g_wnd = w;
    g_ui.main = w; g_ui.font = g_font; g_ui.mono = g_mono; g_ui.dpi = g_dpi;
    CreateControls();
    Logger::I().attachUi(w, WM_APP_LOG, WM_APP_STATUS);
    Layout();
    ShowWindow(w, show);
    UpdateWindow(w);
    CheckForeignBackups();
    AppendLog("Файл журнала: " + Logger::I().path());
    if (!GetEnv().isAdmin) Logger::I().log(Lvl::Error, "Программа запущена БЕЗ прав администратора — большинство функций будет недоступно.");
    if (GetEnv().isWinPE) Logger::I().log(Lvl::Info, "Обнаружена WinPE: выберите установленную Windows в списке «Целевая ОС» (режим офлайн).");

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F1) { ShowHelp(HelpTopicForWindow(msg.hwnd)); continue; }   // F1 — справка (в окне инструмента — его раздел)
        {   // полоса вкладок рисует выделение сама — перерисовать, когда фокус пришёл на неё или ушёл
            static HWND lastFocus = nullptr;
            HWND nowFocus = GetFocus();
            if (nowFocus != lastFocus && g_tab && (nowFocus == g_tab || lastFocus == g_tab)) InvalidateRect(g_tab, nullptr, FALSE);
            lastFocus = nowFocus;
        }
        if (SymptomKeys(msg)) continue;           // панель «Что случилось?»
        if (RecipeKeys(msg)) continue;            // окно рецепта «что делать»
        if (FindKeys(msg)) continue;              // панель поиска
        if (msg.message == WM_KEYDOWN && msg.wParam == 'F' && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0 && GetAncestor(msg.hwnd, GA_ROOT) == w) { OpenFind(); continue; }   // Ctrl+F — поиск по функциям
        if ((msg.message == WM_KEYDOWN && msg.wParam == VK_F2) || (msg.message == WM_SYSKEYDOWN && msg.wParam == 'W')) {
            HWND root = GetAncestor(msg.hwnd, GA_ROOT);
            if (root == w || root == g_sym) { ToggleSymptoms(); continue; }   // F2 / Alt+W — «Что случилось? ▾»
        }
        if (MainTabKeys(msg)) continue;            // вкладки и кнопки главного окна: Ctrl+Tab, Ctrl+1…9, стрелки, Enter
        if (wr::ui::ToolWindowKeys(msg)) continue; // окна инструментов: Tab, Enter на кнопке, Esc
        if (wr::ui::EnterClicksButton(msg)) continue;   // главное окно и каталог: Enter нажимает кнопку с фокусом
        if (g_cat && IsDialogMessageW(g_cat, &msg)) continue;
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return (int)msg.wParam;
}
