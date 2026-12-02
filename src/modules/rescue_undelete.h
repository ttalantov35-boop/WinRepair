// Спасение данных, модуль C: поиск удалённых файлов (уровень 1 — NTFS по таблице $MFT, FAT/exFAT по записям каталогов).
// Том только читается (\\.\X:, GENERIC_READ); восстановленные файлы пишутся на ДРУГОЙ физический диск.
// Разбор NTFS — src/core/ntfs_mft.h, чтение с пропуском ошибок и SHA-256 — src/core/rescue_copy.h.
#pragma once
#include "../win/app.h"
#include "../core/ntfs_mft.h"
#include "../core/carve.h"
#include <memory>

namespace wr {

struct UndeleteVolume {
    char letter = 0;
    std::string label, fs;      // fs пусто — том не читается (заблокирован BitLocker и т. п.)
    uint64_t size = 0, freeBytes = 0;
    unsigned type = 0;          // DRIVE_FIXED / DRIVE_REMOVABLE
    // источник — файл образа (модуль B, «Создать образ диска»): letter = 0
    std::string image;          // путь к файлу образа
    uint64_t offset = 0;        // смещение раздела в образе (0 — образ тома)
    int part = 0;               // номер раздела в образе диска (0 — образ тома или весь файл)
    std::string partType;       // тип раздела (EFI, Основной …); у найденного поиском — как найден
    bool lost = false;          // раздел найден поиском потерянных разделов (image — файл образа или "\\.\PhysicalDriveN")
};
std::vector<UndeleteVolume> UndeleteListVolumes();
std::string UndeleteVolumeText(const UndeleteVolume& v);   // "D:  Данные — NTFS, 465 ГБ (свободно 120 ГБ)"
bool UndeleteFsSupported(const std::string& fs);           // поиск по записям ФС: NTFS, FAT12/16/32, exFAT
// Файл образа (.img/.dd/.raw): том целиком или разделы образа диска (MBR/GPT). Пусто — err.
std::vector<UndeleteVolume> UndeleteOpenImage(const std::string& path, std::string& err);
std::string UndeleteSourceName(const UndeleteVolume& v);   // "Том F:" / "Образ Disk1.img, раздел 2:"
std::string UndeleteSourceRoot(const UndeleteVolume& v);   // "F:" / "" — начало пути в списке
// Проверка папки-приёмника для восстановления ("" — можно): для тома — другой физический диск, для образа — любой записываемый.
std::string UndeleteCheckDest(const UndeleteVolume& v, const std::string& dst);
// Поиск потерянных разделов (таблица разделов стёрта / диск RAW) на физическом диске ("\\.\PhysicalDriveN") или
// в файле образа диска. Найденные тома — как разделы образа: в них работают все режимы поиска. Фоновое задание.
std::vector<UndeleteVolume> UndeleteFindLost(Ctx& c, const std::string& src);

// Сканирование тома или раздела образа (фоновое задание). Результат — в out (всегда не null).
void UndeleteScan(Ctx& c, const UndeleteVolume& v, std::shared_ptr<ntfs::ScanResult> out);

// Восстановление выбранных файлов в dstFolder (папка «WinRepair_Undelete_<буква>_<дата>» создаётся внутри).
// outFolder — куда легло (для кнопки «Открыть папку»).
void UndeleteRecover(Ctx& c, const UndeleteVolume& v, const ntfs::Boot& boot, const std::vector<ntfs::Found>& items, const std::string& dstFolder,
                     std::shared_ptr<std::string> outFolder);

// FILETIME → "2026-11-27 10:05" (местное время); 0 → "".
std::string UndeleteTimeText(uint64_t ft);
// То же для времени, которое уже местное (дата из EXIF, ZIP, PDF — найденные по сигнатурам).
std::string UndeleteLocalTimeText(uint64_t ft);

// Уровень 2: поиск по сигнатурам (любая ФС). freeOnly — только свободное место (по карте ФС), иначе весь том.
void CarveScan(Ctx& c, const UndeleteVolume& v, bool freeOnly, std::shared_ptr<carve::Result> out);
void CarveRecover(Ctx& c, const UndeleteVolume& v, const std::vector<carve::Hit>& items, const std::string& dstFolder, std::shared_ptr<std::string> outFolder);

}  // namespace wr
