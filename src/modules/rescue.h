// Спасение данных (вкладка «5 Диски и данные»). Этап 1: копирование файлов с пропуском ошибок чтения и проверкой SHA-256.
// Источник только читается; всё пишется на другой физический диск. Ядро — src/core/rescue_copy.h.
#pragma once
#include "../win/app.h"

namespace wr {

struct RescueOptions {
    std::string src;                       // откуда: папка или файл
    std::string dst;                       // куда: папка на другом диске (копия кладётся в подпапку с именем источника)
    int retries = 3;                       // повторы минимального блока (4 КБ) после первой неудачи
    int timeoutSec = 30;                   // зависшее чтение прерывается через столько секунд
    unsigned long long maxBadPerFile = 32ull << 20;   // после стольких нечитаемых байт остаток файла не читается; 0 — без лимита
    bool overwrite = false;                // false — пропускать уже скопированные (тот же размер и дата изменения)
    bool verify = true;                    // перечитать копию с диска и сверить SHA-256
    bool priority = true;                  // сначала важное: документы, затем фото, мелкие файлы вперёд (на случай, если диск умрёт посередине)
    bool onlyDocs = false;                 // копировать только документы и фото (и почту)
};

// Привести путь к полному виду: кавычки, '/', "D:" → "D:\", без лишнего '\' в конце.
std::string RescueCleanPath(const std::string& p);
// Проверка путей до старта. "" — можно начинать, иначе — причина (по-русски, для окна сообщения).
std::string RescueCheckPaths(const RescueOptions& o);
// Предложение приёмника: другой физический диск с наибольшим свободным местом + "\WinRepair_Rescue" (или "").
std::string RescueSuggestDest(const std::string& src);
// Выполнить копирование (в фоновом задании; отмена — кнопка «Стоп» главного окна).
void RescueCopyRun(Ctx& c, const RescueOptions& o);

// ---- теневые копии (снимки томов VSS: точки восстановления, «Предыдущие версии») ----
// Снимок — том в том виде, как он был на дату снимка: целые файлы, удалённые или испорченные позже.
// Снимки только читаются; копировать из них — «Копировать файлы с проверкой» (Откуда — путь снимка).
struct ShadowCopy {
    std::string device;    // \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN\ (с '\' в конце)
    int number = 0;        // N — чем больше, тем новее
    char letter = 0;       // буква исходного тома (0 — неизвестна)
    std::string created;   // дата снимка, как её показывает Windows ("" — неизвестна)
};
// Список снимков: vssadmin (с датами), иначе — объекты ядра \Device (без дат; так бывает в WinPE/WinRE).
// note — пояснение, если список пуст или неполон.
std::vector<ShadowCopy> ShadowList(std::string& note);
// Ссылка-папка на снимок для проводника (%TEMP%\WinRepair_Shadows\C_снимок7). Убираются ShadowUnlinkAll (при выходе).
bool ShadowLink(const ShadowCopy& s, std::string& linkPath, std::string& err);
void ShadowUnlinkAll();
// Открытые папки-ссылки на снимки: путь ссылки и подпись («Снимок C: от 27.11.2026 10:15») — для меню «Выбрать…».
std::vector<std::pair<std::string, std::string>> ShadowLinks();
// Путь внутри папки-ссылки на снимок → путь внутри самого снимка (\\?\GLOBALROOT\…). Остальные пути — без изменений.
std::string ShadowResolve(const std::string& p);
bool IsShadowPath(const std::string& p);   // путь внутри снимка (\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy…)

}  // namespace wr
