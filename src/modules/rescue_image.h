// Спасение данных, модуль B: посекторный образ диска или тома (.img) с пропуском ошибок, картой (.map)
// в формате GNU ddrescue и продолжением с места остановки. Источник только читается; образ пишется на
// ДРУГОЙ физический диск. Ядро — src/core/disk_image.h. Искать удалённые файлы в образе — окно
// «Найти удалённые файлы…» → «Том: Открыть файл образа…».
#pragma once
#include "../win/app.h"

namespace wr {

struct ImageSource {
    std::string path;      // "\\.\PhysicalDriveN" (диск целиком) или "\\.\X:" (том)
    std::string title;     // строка для списка
    std::string model;     // модель диска
    uint64_t size = 0;
    int disk = -1;         // номер физического диска
    char letter = 0;       // буква тома (0 — диск целиком)
    bool system = false;   // на этом диске работающая Windows
    uint64_t freeBytes = 0;   // свободно на томах источника (по Windows) — для оценки «только занятого места»
};
// Диски целиком и их тома с буквами (только чтение, Windows API). err — если список пуст.
std::vector<ImageSource> ImageListSources(std::string& err);

struct ImageOptions {
    ImageSource src;
    std::string dstFolder;     // папка на другом физическом диске
    std::string file;          // полный путь образа (.img); карта — file + ".map"
    int retries = 1;           // повторы сектора при дочитывании
    int timeoutSec = 10;       // зависшее чтение прерывается
    bool scrape = true;        // дочитывать плохие блоки по секторам
    bool hash = true;          // SHA-256 образа в конце
    bool resume = false;       // продолжить по существующей карте
    bool usedOnly = false;     // только занятое место файловых систем (свободные кластеры не читаются; удалённые файлы в образ не попадут)
};

// Имя файла образа по источнику: "Disk_WDC-WD10EZEX_931GB.img", "Volume_D_Data_100GB.img".
std::string ImageFileName(const ImageSource& s);
// Папка-приёмник по умолчанию: другой физический диск с наибольшим свободным местом + "\WinRepair_Rescue".
std::string ImageSuggestDest(const ImageSource& s);
// Проверка до старта ("" — можно). Учитывает продолжение: место нужно только под недостающее.
std::string ImageCheck(const ImageOptions& o);
// Есть образ с картой по этому пути — описание состояния для вопроса «продолжить?» ("" — карты нет или она от другого диска).
std::string ImageResumeInfo(const ImageOptions& o);
// Снять образ (фоновое задание; «Стоп» — карта сохраняется, повторный запуск продолжает).
void ImageRun(Ctx& c, const ImageOptions& o);

// ---- подключение образа как диска (только чтение) ----
// Фиксированный VHD = сырой образ + 512 байт хвоста. Хвост временно дописывается в конец .img, рядом создаётся
// жёсткая ссылка «<имя>.vhd» (на NTFS; иначе файл временно переименовывается), и Windows подключает её как диск
// только для чтения (AttachVirtualDisk). При отключении — той же кнопкой или при выходе из программы — всё
// убирается: .img снова точно такой, как был (совпадает с .sha256).
void ImageAttach(Ctx& c, const std::string& img);
void ImageDetachAll(Ctx* c);                       // c = nullptr — при выходе из программы, без журнала
std::vector<std::string> ImageAttachedList();      // "D:\x.img — диск 5, тома F:, G:"
// Есть ли у файла хвост VHD (дописанный этой программой — ours). Для чтения образа без хвоста.
bool ImageHasVhdFooter(const std::string& img, uint64_t& dataSize, bool& ours);

}  // namespace wr
