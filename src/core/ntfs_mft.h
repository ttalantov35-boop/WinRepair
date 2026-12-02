// Спасение данных, модуль C, уровень 1: поиск удалённых файлов NTFS по таблице $MFT.
// Без зависимостей от Windows: том читается функцией VolRead, поэтому весь разбор (загрузочный сектор,
// записи FILE с fixup, атрибуты, data runs, $ATTRIBUTE_LIST, пути, $Bitmap и оценка шанса) проверяется
// в tests/test_ntfs.cpp на синтетическом образе тома.
//
// Как это работает (план «WinRepair: спасение данных», модуль C):
//   * загрузочный сектор → размер кластера, размер записи, где лежит $MFT;
//   * запись 0 ($MFT) → карта кластеров самой таблицы (таблица бывает фрагментирована);
//   * каждая запись FILE: флаг «используется» снят → кандидат в удалённые; имя и родитель — из $FILE_NAME,
//     время и атрибуты — из $STANDARD_INFORMATION, размер и цепочки кластеров — из $DATA;
//     маленькие файлы (до ~700 байт) лежат прямо в записи и восстанавливаются целиком;
//   * путь собирается по цепочке родителей (с проверкой номера последовательности: папка могла быть удалена
//     или её запись занята другим файлом);
//   * $Bitmap: если кластеры файла уже заняты другими файлами — данные перезаписаны; отсюда «шанс».
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "rescue_copy.h"

namespace wr {
namespace ntfs {

inline uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t U32(const uint8_t* p) { return (uint32_t)U16(p) | ((uint32_t)U16(p + 2) << 16); }
inline uint64_t U64(const uint8_t* p) { return (uint64_t)U32(p) | ((uint64_t)U32(p + 4) << 32); }
constexpr uint64_t kRefMask = 0x0000FFFFFFFFFFFFull;   // номер записи в ссылке (младшие 48 бит)
inline uint64_t RefRec(uint64_t ref) { return ref & kRefMask; }
inline uint16_t RefSeq(uint64_t ref) { return (uint16_t)(ref >> 48); }

// UTF-16LE → UTF-8 (суррогатные пары; одиночный суррогат → U+FFFD).
inline std::string Utf16ToUtf8(const uint8_t* p, size_t chars) {
    std::string o;
    o.reserve(chars);
    for (size_t i = 0; i < chars; ++i) {
        uint32_t c = U16(p + 2 * i);
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < chars) {
            uint32_t d = U16(p + 2 * i + 2);
            if (d >= 0xDC00 && d <= 0xDFFF) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); ++i; }
            else c = 0xFFFD;
        } else if (c >= 0xD800 && c <= 0xDFFF) c = 0xFFFD;
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
        else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    }
    return o;
}

// ---- загрузочный сектор -----------------------------------------------------------------------------------

enum class FsKind { Ntfs, BitLocker, Fat, ExFat, Unknown };
inline FsKind DetectFs(const uint8_t* b, size_t n) {
    if (n < 512) return FsKind::Unknown;
    if (!memcmp(b + 3, "NTFS    ", 8)) return FsKind::Ntfs;
    if (!memcmp(b + 3, "-FVE-FS-", 8)) return FsKind::BitLocker;
    if (!memcmp(b + 3, "EXFAT   ", 8)) return FsKind::ExFat;
    if (!memcmp(b + 0x52, "FAT32   ", 8) || !memcmp(b + 0x36, "FAT", 3)) return FsKind::Fat;
    return FsKind::Unknown;
}

struct Boot {
    uint32_t bytesPerSector = 0, clusterSize = 0, recordSize = 0;
    uint64_t totalClusters = 0, mftLcn = 0, mftMirrLcn = 0, serial = 0;
};

inline bool IsPow2(uint64_t v) { return v && !(v & (v - 1)); }

// Разбор загрузочного сектора NTFS. err — причина отказа (по-русски).
inline bool ParseBoot(const uint8_t* b, size_t n, Boot& o, std::string& err) {
    FsKind k = DetectFs(b, n);
    if (k == FsKind::BitLocker) { err = "Том зашифрован BitLocker и заблокирован: сначала разблокируйте его (вкладка «5 Диски и данные» → «BitLocker и драйверы хранилища»)."; return false; }
    if (k == FsKind::Fat || k == FsKind::ExFat) { err = "Файловая система FAT/exFAT: поиск по таблице $MFT работает только для NTFS. Выберите режим «По сигнатурам»."; return false; }
    if (k != FsKind::Ntfs) { err = "Загрузочный сектор тома не похож на NTFS (повреждён или другая файловая система)."; return false; }
    o = Boot();
    o.bytesPerSector = U16(b + 0x0B);
    uint8_t spc = b[0x0D];
    uint64_t sectorsPerCluster = spc <= 0x80 ? spc : (1ull << (256 - spc));
    if (!IsPow2(o.bytesPerSector) || o.bytesPerSector < 512 || o.bytesPerSector > 4096 || !IsPow2(sectorsPerCluster)) {
        err = "Загрузочный сектор NTFS повреждён: неверный размер сектора или кластера.";
        return false;
    }
    uint64_t cs = o.bytesPerSector * sectorsPerCluster;
    if (cs > (2u << 20)) { err = "Загрузочный сектор NTFS повреждён: слишком большой кластер."; return false; }
    o.clusterSize = (uint32_t)cs;
    o.totalClusters = U64(b + 0x28) / sectorsPerCluster;
    o.mftLcn = U64(b + 0x30);
    o.mftMirrLcn = U64(b + 0x38);
    int8_t cpr = (int8_t)b[0x40];
    uint64_t rs = cpr > 0 ? (uint64_t)cpr * cs : (cpr > -32 ? (1ull << (-cpr)) : 0);
    if (!IsPow2(rs) || rs < 512 || rs > 65536 || rs < o.bytesPerSector) { err = "Загрузочный сектор NTFS повреждён: неверный размер записи $MFT."; return false; }
    o.recordSize = (uint32_t)rs;
    o.serial = U64(b + 0x48);
    if (!o.totalClusters || o.mftLcn >= o.totalClusters) { err = "Загрузочный сектор NTFS повреждён: $MFT за пределами тома."; return false; }
    return true;
}

// ---- запись FILE ------------------------------------------------------------------------------------------

// Вернуть на место последние 2 байта каждого 512-байтового куска (update sequence). false — запись повреждена.
inline bool ApplyFixup(uint8_t* r, size_t size) {
    if (size < 512) return false;
    uint16_t off = U16(r + 4), cnt = U16(r + 6);
    if (cnt < 2 || (size_t)off + (size_t)cnt * 2 > size || (size_t)(cnt - 1) * 512 > size) return false;
    uint16_t usn = U16(r + off);
    for (uint16_t i = 1; i < cnt; ++i) {
        uint8_t* p = r + (size_t)i * 512 - 2;
        if (U16(p) != usn) return false;   // запись была повреждена (не дописана)
        p[0] = r[off + 2 * i];
        p[1] = r[off + 2 * i + 1];
    }
    return true;
}

struct Run {
    uint64_t vcn = 0, lcn = 0, len = 0;   // кластеры файла [vcn, vcn+len) лежат в кластерах тома [lcn, lcn+len)
    bool sparse = false;                  // разреженный участок: на диске не хранится, читается нулями
};

// Разбор цепочки кластеров (data runs). false — цепочка повреждена.
inline bool DecodeRuns(const uint8_t* p, size_t n, uint64_t vcn, std::vector<Run>& out) {
    int64_t lcn = 0;
    size_t i = 0;
    while (i < n && p[i]) {
        uint8_t h = p[i++];
        int ls = h & 15, os = h >> 4;
        if (ls == 0 || ls > 8 || os > 8 || i + (size_t)ls + (size_t)os > n) return false;
        uint64_t len = 0;
        for (int k = 0; k < ls; ++k) len |= (uint64_t)p[i + k] << (8 * k);
        i += (size_t)ls;
        if (!len) return false;
        Run r;
        r.vcn = vcn;
        r.len = len;
        if (os == 0) r.sparse = true;
        else {
            uint64_t d = 0;
            for (int k = 0; k < os; ++k) d |= (uint64_t)p[i + k] << (8 * k);
            if (os < 8 && (p[i + os - 1] & 0x80)) d |= ~0ull << (8 * os);   // знак: смещение относительно предыдущего
            i += (size_t)os;
            lcn += (int64_t)d;
            if (lcn < 0) return false;
            r.lcn = (uint64_t)lcn;
        }
        out.push_back(r);
        vcn += len;
    }
    return true;
}

struct Record {
    uint64_t num = 0;
    uint16_t seq = 0;
    bool inUse = false, isDir = false;
    uint64_t baseRef = 0;                    // ≠ 0 — это запись-продолжение (extension) другой записи
    // $FILE_NAME (лучшее из имён: Win32 вместо короткого DOS 8.3)
    bool hasName = false;
    std::string name;
    uint64_t parentRef = 0;
    uint8_t nameNs = 255;
    // $STANDARD_INFORMATION
    uint64_t ctime = 0, mtime = 0, atime = 0;
    uint32_t fileAttrs = 0;
    // $DATA (безымянный поток)
    bool hasData = false, dataResident = false, compressed = false, encrypted = false;
    bool sizesKnown = false;                 // размеры есть только в первом фрагменте атрибута (start VCN = 0)
    uint64_t size = 0, initSize = 0, allocSize = 0;
    uint8_t compUnit = 0;                    // сжатый поток: размер единицы сжатия — 2^compUnit кластеров (обычно 4 → 16)
    std::vector<uint8_t> resident;
    std::vector<Run> runs;
    bool runsBad = false;
    // $ATTRIBUTE_LIST: в каких записях лежат фрагменты $DATA (если атрибутов не хватило места в одной записи)
    bool attrList = false, attrListNonResident = false;
    std::vector<uint64_t> dataRecs;
};

// Разбор записи FILE (fixup применяется на месте). false — не запись FILE или повреждена.
inline bool ParseRecord(uint8_t* r, size_t size, uint64_t num, Record& o) {
    o = Record();
    o.num = num;
    if (size < 512 || memcmp(r, "FILE", 4) != 0) return false;
    if (!ApplyFixup(r, size)) return false;
    o.seq = U16(r + 0x10);
    uint16_t flags = U16(r + 0x16), first = U16(r + 0x14);
    uint32_t used = U32(r + 0x18);
    o.inUse = (flags & 1) != 0;
    o.isDir = (flags & 2) != 0;
    o.baseRef = U64(r + 0x20);
    if (used > size || first < 0x2A || first >= used) return false;
    if (first >= 0x30) {   // номер записи хранится в ней самой (XP и новее) — сверяем
        uint32_t n = U32(r + 0x2C);
        if (n != (uint32_t)num) return false;
    }
    for (uint32_t off = first; off + 16 <= used;) {
        const uint8_t* a = r + off;
        uint32_t type = U32(a);
        if (type == 0xFFFFFFFF) break;
        uint32_t len = U32(a + 4);
        if (len < 16 || off + len > used || (len & 7)) break;   // дальше атрибуты повреждены — берём, что успели
        bool nonres = a[8] != 0;
        uint8_t nameLen = a[9];
        uint16_t aflags = U16(a + 0x0C);
        const uint8_t* v = nullptr;
        uint32_t vl = 0;
        if (!nonres && len >= 0x18) {
            vl = U32(a + 0x10);
            uint16_t vo = U16(a + 0x14);
            if ((uint64_t)vo + vl <= len) v = a + vo;
        }
        if (type == 0x10 && v && vl >= 0x24) {   // $STANDARD_INFORMATION
            o.ctime = U64(v);
            o.mtime = U64(v + 8);
            o.atime = U64(v + 0x18);
            o.fileAttrs = U32(v + 0x20);
        } else if (type == 0x20) {   // $ATTRIBUTE_LIST
            o.attrList = true;
            if (!v) o.attrListNonResident = true;
            else {
                for (uint32_t e = 0; e + 0x1A <= vl;) {
                    uint16_t el = U16(v + e + 4);
                    if (el < 0x1A || e + el > vl) break;
                    uint32_t et = U32(v + e);
                    uint8_t enl = v[e + 6];
                    uint64_t rec = RefRec(U64(v + e + 0x10));
                    if (et == 0x80 && enl == 0 && rec != num) o.dataRecs.push_back(rec);
                    e += el;
                }
            }
        } else if (type == 0x30 && v && vl >= 0x42) {   // $FILE_NAME
            uint8_t nl = v[0x40], ns = v[0x41];
            if (0x42u + nl * 2u <= vl) {
                bool better = !o.hasName || (o.nameNs == 2 && ns != 2);   // DOS 8.3 — только если другого нет
                if (better) {
                    o.hasName = true;
                    o.nameNs = ns;
                    o.parentRef = U64(v);
                    o.name = Utf16ToUtf8(v + 0x42, nl);
                }
            }
        } else if (type == 0x80 && nameLen == 0) {   // $DATA (безымянный поток; именованные — альтернативные потоки, пропускаем)
            o.hasData = true;
            o.compressed = o.compressed || (aflags & 0x0001);
            o.encrypted = o.encrypted || (aflags & 0x4000);
            if (!nonres) {
                o.dataResident = true;
                o.sizesKnown = true;
                if (v) o.resident.assign(v, v + vl);
                o.size = o.initSize = o.allocSize = vl;
            } else if (len >= 0x40) {
                uint64_t startVcn = U64(a + 0x10);
                uint16_t ro = U16(a + 0x20);
                if (startVcn == 0) {
                    o.sizesKnown = true;
                    o.compUnit = (uint8_t)std::min<uint16_t>(U16(a + 0x22), 255);
                    o.allocSize = U64(a + 0x28);
                    o.size = U64(a + 0x30);
                    o.initSize = U64(a + 0x38);
                }
                if (ro >= 0x40 && ro < len) {
                    if (!DecodeRuns(a + ro, len - ro, startVcn, o.runs)) o.runsBad = true;
                } else o.runsBad = true;
            }
        }
        off += len;
    }
    return true;
}

// ---- чтение потока по цепочке кластеров -------------------------------------------------------------------

// Чтение тома: [off, off+len), off и len кратны размеру кластера. false — ошибка чтения.
using VolRead = std::function<bool(uint64_t off, uint8_t* buf, size_t len)>;

inline const Run* FindRun(const std::vector<Run>& runs, uint64_t vcn) {
    for (const auto& r : runs) if (vcn >= r.vcn && vcn < r.vcn + r.len) return &r;
    return nullptr;
}
// Прочитать целые кластеры [vcn, vcn+count) потока в buf. false — нет в карте, за пределами тома или ошибка чтения.
inline bool ReadClusters(const std::vector<Run>& runs, const Boot& bt, const VolRead& vr, uint64_t vcn, uint64_t count, uint8_t* buf) {
    while (count) {
        const Run* r = FindRun(runs, vcn);
        if (!r) return false;
        uint64_t n = std::min(count, r->vcn + r->len - vcn);
        size_t bytes = (size_t)(n * bt.clusterSize);
        if (r->sparse) memset(buf, 0, bytes);
        else {
            uint64_t lcn = r->lcn + (vcn - r->vcn);
            if (lcn + n > bt.totalClusters) return false;
            if (!vr(lcn * bt.clusterSize, buf, bytes)) return false;
        }
        buf += bytes;
        vcn += n;
        count -= n;
    }
    return true;
}

// ---- каталог удалённых файлов -----------------------------------------------------------------------------

enum class State {
    Resident,     // данные внутри записи — восстанавливается целиком
    Good,         // все кластеры свободны
    Partial,      // часть кластеров уже занята другими файлами
    Overwritten,  // все кластеры заняты
    Compressed,   // сжатый NTFS-файл с необычными параметрами (кластер > 4 КБ) — не поддерживается
    Encrypted,    // зашифрован EFS — без ключа бесполезен
    NoMap,        // нет карты кластеров (повреждена или потеряна)
    Unknown       // $Bitmap не прочитан — оценить нельзя
};

struct Found {
    uint64_t rec = 0;
    std::string name, dir;                 // имя и папка (относительно корня тома; "" — корень)
    bool dirKnown = true;                  // false — папка неизвестна (её запись занята другим файлом)
    uint64_t parent = 0;
    uint16_t parentSeq = 0;
    uint64_t size = 0, initSize = 0;
    uint64_t ctime = 0, mtime = 0;         // FILETIME (NTFS-время)
    uint32_t attrs = 0;
    bool resident = false, compressed = false, encrypted = false;
    uint8_t compUnit = 0;                  // сжатый NTFS: единица сжатия — 2^compUnit кластеров
    std::vector<uint8_t> data;             // резидентные данные
    std::vector<Run> runs;
    uint64_t clusters = 0, clustersUsed = 0;
    State state = State::Unknown;
    int chance = 0;                        // 0…100, % кластеров, которые свободны
    // FAT/exFAT (src/core/fat_dir.h): область данных начинается не с начала тома; lcn = номер кластера − 2
    uint64_t base = 0;                     // смещение на томе кластера с lcn 0
    bool localTime = false;                // ctime/mtime — местное время (FAT хранит без часового пояса)
    bool guessed = false;                  // цепочка кластеров стёрта: файл считается непрерывным
    std::string path() const { return dir.empty() ? name : dir + "\\" + name; }
};

struct ScanStats {
    uint64_t records = 0, inUse = 0, free = 0, bad = 0, unread = 0, deletedFiles = 0, deletedDirs = 0, empty = 0;
    bool bitmapOk = false;
};

class Catalog {
public:
    std::vector<Found> found;
    ScanStats st;

    void Add(const Record& r) {
        if (r.inUse) ++st.inUse;
        else ++st.free;
        if (r.baseRef) {   // фрагменты $DATA удалённых файлов в записях-продолжениях
            if (!r.inUse && r.hasData && !r.runs.empty()) {
                Ext e;
                e.baseSeq = RefSeq(r.baseRef);
                e.sizesKnown = r.sizesKnown;
                e.compUnit = r.compUnit;
                e.size = r.size;
                e.initSize = r.initSize;
                e.runs = r.runs;
                e.compressed = r.compressed;
                e.encrypted = r.encrypted;
                ext_[RefRec(r.baseRef)].push_back(std::move(e));
            }
            return;
        }
        if (!r.hasName) return;
        if (r.isDir) {
            Dir d;
            d.name = r.name;
            d.parent = RefRec(r.parentRef);
            d.parentSeq = RefSeq(r.parentRef);
            d.seq = r.seq;
            d.inUse = r.inUse;
            dirs_[r.num] = std::move(d);
            if (!r.inUse) ++st.deletedDirs;
            return;
        }
        if (r.inUse || r.num < 16) return;   // 0…15 — служебные файлы NTFS ($MFT, $Bitmap, $LogFile…)
        if (!r.hasData && !r.attrList) return;
        Found f;
        f.rec = r.num;
        f.name = r.name;
        f.parent = RefRec(r.parentRef);
        f.parentSeq = RefSeq(r.parentRef);
        f.size = r.size;
        f.initSize = r.initSize;
        f.ctime = r.ctime;
        f.mtime = r.mtime;
        f.attrs = r.fileAttrs;
        f.resident = r.dataResident;
        f.compressed = r.compressed;
        f.compUnit = r.compUnit;
        f.encrypted = r.encrypted || (r.fileAttrs & 0x4000);
        f.data = r.resident;
        f.runs = r.runs;
        if (r.runsBad) badRuns_.push_back(found.size());
        if (!r.hasData || !r.sizesKnown) needExt_[found.size()] = r.seq;
        found.push_back(std::move(f));
    }

    // После обхода: дособрать фрагменты из записей-продолжений, пути, шансы по $Bitmap (bitmap может быть пустым).
    void Finish(const std::vector<uint8_t>& bitmap, uint64_t totalClusters, uint32_t clusterSize) {
        st.bitmapOk = !bitmap.empty();
        for (auto& kv : needExt_) MergeExt(found[kv.first], kv.second);
        for (size_t i = 0; i < found.size(); ++i) {   // записи с $DATA в базовой и частью в продолжениях
            Found& f = found[i];
            if (!f.resident && ext_.count(f.rec) && !needExt_.count(i)) MergeExt(f, 0);
        }
        std::vector<Found> keep;
        keep.reserve(found.size());
        std::vector<bool> bad(found.size(), false);
        for (size_t i : badRuns_) bad[i] = true;
        for (size_t i = 0; i < found.size(); ++i) {
            Found& f = found[i];
            if (f.size == 0 && !f.resident && f.runs.empty()) { ++st.empty; continue; }   // пустой файл — восстанавливать нечего
            f.dir = PathOf(f.parent, f.parentSeq, f.dirKnown);
            Assess(f, bad[i], bitmap, totalClusters, clusterSize);
            keep.push_back(std::move(f));
        }
        found.swap(keep);
        st.deletedFiles = found.size();
    }

    // Путь папки по цепочке родителей: "Users\Ivan\Documents"; "" — корень тома.
    std::string PathOf(uint64_t parent, uint16_t parentSeq, bool& known) const {
        std::vector<const std::string*> parts;
        known = true;
        for (int depth = 0; depth < 256; ++depth) {
            if (parent == 5) break;   // корень тома
            auto it = dirs_.find(parent);
            // NTFS увеличивает номер последовательности при удалении записи: живая папка — seq совпадает,
            // удалённая — seq на 1 больше; иначе запись папки уже занята другим файлом → папка неизвестна.
            if (it == dirs_.end() || !(it->second.seq == parentSeq || (!it->second.inUse && it->second.seq == (uint16_t)(parentSeq + 1)))) {
                known = false;
                break;
            }
            parts.push_back(&it->second.name);
            parent = it->second.parent;
            parentSeq = it->second.parentSeq;
            if (depth == 255) known = false;   // петля
        }
        std::string p = known ? "" : "[папка неизвестна]";
        for (auto it = parts.rbegin(); it != parts.rend(); ++it) p += (p.empty() ? "" : "\\") + **it;
        return p;
    }

private:
    struct Dir { std::string name; uint64_t parent = 0; uint16_t parentSeq = 0, seq = 0; bool inUse = false; };
    struct Ext { uint16_t baseSeq = 0; bool sizesKnown = false, compressed = false, encrypted = false; uint8_t compUnit = 0; uint64_t size = 0, initSize = 0; std::vector<Run> runs; };
    std::unordered_map<uint64_t, Dir> dirs_;
    std::unordered_map<uint64_t, std::vector<Ext>> ext_;
    std::map<size_t, uint16_t> needExt_;
    std::vector<size_t> badRuns_;

    void MergeExt(Found& f, uint16_t /*seq*/) {
        auto it = ext_.find(f.rec);
        if (it == ext_.end()) return;
        for (auto& e : it->second) {
            if (e.sizesKnown && f.size == 0) { f.size = e.size; f.initSize = e.initSize; }
            if (e.sizesKnown && !f.compUnit) f.compUnit = e.compUnit;
            f.compressed = f.compressed || e.compressed;
            f.encrypted = f.encrypted || e.encrypted;
            for (auto& r : e.runs) {
                bool dup = false;
                for (auto& x : f.runs) if (x.vcn == r.vcn) dup = true;
                if (!dup) f.runs.push_back(r);
            }
        }
        std::sort(f.runs.begin(), f.runs.end(), [](const Run& a, const Run& b) { return a.vcn < b.vcn; });
    }

    static void Assess(Found& f, bool runsBad, const std::vector<uint8_t>& bm, uint64_t total, uint32_t cs) {
        if (f.encrypted) { f.state = State::Encrypted; f.chance = 0; return; }
        if (f.resident) { f.state = State::Resident; f.chance = 100; return; }   // резидентный сжатым не бывает
        // сжатие NTFS (LZNT1) распаковывается при восстановлении — если единица сжатия обычная, а кластер не больше 4 КБ
        if (f.compressed && (cs > 4096 || f.compUnit == 0 || f.compUnit > 8)) { f.state = State::Compressed; f.chance = 0; return; }
        uint64_t need = cs ? (f.size + cs - 1) / cs : 0;
        if (runsBad || (need && f.runs.empty())) { f.state = State::NoMap; f.chance = 0; return; }
        uint64_t have = 0, used = 0, missing = 0;
        for (uint64_t v = 0; v < need;) {   // кластеры, нужные для данных (хвост выделенного места не важен)
            const Run* r = FindRun(f.runs, v);
            if (!r) { ++missing; ++v; continue; }
            uint64_t n = std::min(need - v, r->vcn + r->len - v);
            if (!r->sparse) {
                uint64_t l0 = r->lcn + (v - r->vcn);
                for (uint64_t k = 0; k < n; ++k) {
                    uint64_t l = l0 + k;
                    ++have;
                    if (l >= total) { ++used; continue; }   // за пределами тома — карта испорчена
                    if (!bm.empty() && (l >> 3) < bm.size() && (bm[l >> 3] >> (l & 7) & 1)) ++used;
                }
            }
            v += n;
        }
        f.clusters = have + missing;
        f.clustersUsed = used + missing;
        if (missing == need && need) { f.state = State::NoMap; f.chance = 0; return; }
        if (bm.empty()) { f.state = State::Unknown; f.chance = -1; return; }
        f.chance = f.clusters ? (int)((f.clusters - f.clustersUsed) * 100 / f.clusters) : 100;
        f.state = f.clustersUsed == 0 ? State::Good : (f.chance == 0 ? State::Overwritten : State::Partial);
    }
};

// ---- полный проход по тому --------------------------------------------------------------------------------

struct ScanResult {
    bool ok = false;
    std::string fs = "NTFS";    // файловая система тома
    std::string error;          // почему не удалось (по-русски)
    Boot boot;
    Catalog cat;
    uint64_t mftBytes = 0;
};

// Прочитать $MFT и найти удалённые файлы. progress(доля 0…1) вызывается по ходу; cancel() — остановить.
inline ScanResult ScanVolume(const VolRead& vr, const std::function<void(double)>& progress = nullptr,
                             const std::function<bool()>& cancel = nullptr) {
    ScanResult res;
    std::vector<uint8_t> b(4096);
    if (!vr(0, b.data(), b.size())) { res.error = "Не читается загрузочный сектор тома."; return res; }
    if (!ParseBoot(b.data(), b.size(), res.boot, res.error)) return res;
    const Boot& bt = res.boot;
    uint32_t cs = bt.clusterSize, rs = bt.recordSize;
    // запись 0 — сама $MFT: её карта кластеров
    uint64_t recClusters = (rs + cs - 1) / cs;
    std::vector<uint8_t> rb((size_t)(recClusters * cs));
    if (!vr(bt.mftLcn * cs, rb.data(), rb.size())) {
        // запасная копия начала таблицы ($MFTMirr) — первые записи
        if (!bt.mftMirrLcn || bt.mftMirrLcn >= bt.totalClusters || !vr(bt.mftMirrLcn * cs, rb.data(), rb.size())) {
            res.error = "Не читается начало таблицы $MFT (и её копия $MFTMirr): возможно, повреждена поверхность диска.";
            return res;
        }
    }
    Record mft;
    if (!ParseRecord(rb.data(), rs, 0, mft) || !mft.hasData || mft.dataResident || mft.runs.empty() || !mft.sizesKnown) {
        res.error = "Запись $MFT повреждена: карта таблицы не читается.";
        return res;
    }
    std::vector<Run> mftRuns = mft.runs;
    if (!mft.dataRecs.empty()) {   // сильно фрагментированная $MFT: остальная карта — в записях-продолжениях
        std::vector<uint8_t> xb(rb.size());
        for (uint64_t rec : mft.dataRecs) {
            uint64_t byteOff = rec * rs, vcn = byteOff / cs;
            if (!ReadClusters(mftRuns, bt, vr, vcn, recClusters, xb.data())) continue;
            Record x;
            if (ParseRecord(xb.data() + (byteOff % cs), rs, rec, x) && RefRec(x.baseRef) == 0)
                for (auto& r : x.runs) mftRuns.push_back(r);
        }
        std::sort(mftRuns.begin(), mftRuns.end(), [](const Run& a, const Run& c) { return a.vcn < c.vcn; });
    }
    res.mftBytes = mft.size;
    uint64_t count = mft.size / rs;
    res.cat.st.records = count;
    // обход: кусками до 1 МБ (кратно кластеру и записи); кусок не читается — по одной записи
    // кластер и запись — степени двойки, поэтому кусок max(1 МБ, кластер, запись) кратен обоим и выровнен
    uint64_t chunkBytes = std::max<uint64_t>(1u << 20, std::max(cs, rs)), chunkRecs = chunkBytes / rs;
    std::vector<uint8_t> buf((size_t)chunkBytes);
    Record bitmapRec;
    bool haveBitmap = false;
    for (uint64_t i = 0; i < count;) {
        if (cancel && cancel()) { res.error = "Остановлено пользователем."; return res; }
        uint64_t n = std::min(chunkRecs, count - i);
        uint64_t byteOff = i * rs;   // кратно куску, а значит и кластеру
        uint64_t cl = (n * rs + cs - 1) / cs;
        bool ok = ReadClusters(mftRuns, bt, vr, byteOff / cs, cl, buf.data());
        for (uint64_t k = 0; k < n; ++k) {
            uint64_t num = i + k;
            uint8_t* p = buf.data() + k * rs;
            if (!ok) {   // кусок не прочитался: пробуем каждую запись отдельно
                uint64_t bo = num * rs;
                if (!ReadClusters(mftRuns, bt, vr, bo / cs, recClusters, rb.data())) { ++res.cat.st.unread; continue; }
                p = rb.data() + (bo % cs);
            }
            if (U32(p) == 0) continue;   // никогда не использованная запись
            Record r;
            if (!ParseRecord(p, rs, num, r)) { ++res.cat.st.bad; continue; }
            if (num == 6) { bitmapRec = r; haveBitmap = true; }
            res.cat.Add(r);
        }
        i += n;
        if (progress) progress((double)i / (double)count * 0.95);
    }
    // $Bitmap: какие кластеры тома заняты
    std::vector<uint8_t> bitmap;
    if (haveBitmap && bitmapRec.inUse && bitmapRec.hasData) {
        uint64_t need = (bt.totalClusters + 7) / 8;
        if (bitmapRec.dataResident) bitmap = bitmapRec.resident;
        else if (bitmapRec.sizesKnown && bitmapRec.size >= need && need <= (512ull << 20)) {
            uint64_t clusters = (bitmapRec.size + cs - 1) / cs;
            bitmap.resize((size_t)(clusters * cs));
            const uint64_t step = std::max<uint64_t>(1, (1u << 20) / cs);
            for (uint64_t v = 0; v < clusters; v += step) {
                uint64_t c = std::min(step, clusters - v);
                if (!ReadClusters(bitmapRec.runs, bt, vr, v, c, bitmap.data() + v * cs)) { bitmap.clear(); break; }
            }
            if (!bitmap.empty()) bitmap.resize((size_t)need);
        }
    }
    res.cat.Finish(bitmap, bt.totalClusters, cs);
    if (progress) progress(1.0);
    res.ok = true;
    return res;
}

// ---- чтение содержимого найденного файла ------------------------------------------------------------------

// ReadFn для rescue::CopyStream: смещение в файле → кластеры тома по карте. Разреженные участки и всё,
// что за initSize (выделено, но не записано), — нули. Нет в карте или ошибка чтения — kReadError
// (ядро копирования поделит блок, нечитаемое заполнит нулями и внесёт в отчёт).
// volRead здесь — со смещениями, кратными сектору (не кластеру), см. rescue_undelete.cpp.
// ---- сжатие NTFS: LZNT1 ([MS-XCA] 2.5) ------------------------------------------------------------------------
// Поток делится на блоки по 4096 байт исходных данных. Заголовок блока (2 байта): биты 0–11 — длина данных блока
// минус 1, биты 12–14 — подпись 3, бит 15 — блок сжат. Сжатый блок: байт флагов на 8 элементов, 0 — байт как есть,
// 1 — ссылка назад (2 байта): деление на смещение и длину зависит от того, сколько уже распаковано в этом блоке.
// false — данные испорчены (не LZNT1 или внутри чужое).
inline bool Lznt1(const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t& outLen) {
    size_t ip = 0, op = 0;
    outLen = 0;
    while (ip + 2 <= n) {
        uint16_t h = U16(in + ip);
        if (h == 0) break;   // конец данных
        if ((h & 0x7000) != 0x3000) return false;
        size_t csz = (size_t)(h & 0x0FFF) + 1;
        ip += 2;
        if (ip + csz > n) return false;
        size_t start = op;
        if (!(h & 0x8000)) {   // несжатый блок
            if (csz > 4096 || op + csz > cap) return false;
            memcpy(out + op, in + ip, csz);
            op += csz;
        } else {
            size_t q = ip, qe = ip + csz;
            while (q < qe) {
                uint8_t flags = in[q++];
                for (int bit = 0; bit < 8 && q < qe; ++bit) {
                    size_t pos = op - start;
                    if (!((flags >> bit) & 1)) {
                        if (pos >= 4096 || op >= cap) return false;
                        out[op++] = in[q++];
                        continue;
                    }
                    if (q + 2 > qe || pos == 0) return false;
                    uint16_t t = U16(in + q);
                    q += 2;
                    int lg = 0;
                    for (size_t x = pos - 1; x >= 0x10; x >>= 1) ++lg;
                    size_t len = (size_t)(t & (0x0FFF >> lg)) + 3, disp = (size_t)(t >> (12 - lg)) + 1;
                    if (disp > pos || pos + len > 4096 || op + len > cap) return false;
                    for (size_t k = 0; k < len; ++k, ++op) out[op] = out[op - disp];   // перекрытие допустимо: побайтно
                }
            }
        }
        ip += csz;
        // каждый блок, кроме последнего, означает ровно 4096 байт: короче — дополнить нулями
        if (op - start < 4096 && ip + 2 <= n && U16(in + ip) != 0) {
            size_t fill = std::min(cap, start + 4096);
            memset(out + op, 0, fill - op);
            op = fill;
        }
    }
    outLen = op;
    return true;
}

// Чтение сжатого потока: по единицам сжатия (2^compUnit кластеров). В единице занятые кластеры идут подряд с начала:
// все заняты — данные как есть; ни одного — нули; часть — сжатые данные LZNT1, распаковываются в целую единицу.
// Последняя распакованная единица держится в памяти: ядро копирования читает кусками меньше единицы.
inline rescue::ReadFn CompressedReader(const Found& f, const Boot& bt, std::function<int(uint64_t, uint8_t*, size_t, size_t&, uint32_t&)> volRead) {
    struct Cache {
        uint64_t unit = UINT64_MAX;
        std::vector<uint8_t> data, packed;
    };
    auto cache = std::make_shared<Cache>();
    return [&f, bt, volRead, cache](uint64_t off, uint8_t* buf, size_t len, size_t& got, uint32_t& err) -> int {
        got = 0;
        err = 0;
        const uint64_t cs = bt.clusterSize, U = 1ull << f.compUnit, ub = U * cs;
        uint64_t end = std::min<uint64_t>(off + len, f.size), pos = off;
        auto decode = [&](uint64_t unit) -> int {
            cache->unit = UINT64_MAX;
            cache->data.assign((size_t)ub, 0);
            uint64_t v0 = unit * U, alloc = 0;
            bool hole = false;
            for (uint64_t v = v0; v < v0 + U; ++v) {
                const Run* r = FindRun(f.runs, v);
                if (!r) { err = 0x57; return rescue::kReadError; }   // кусок не описан в карте (у сжатого потока карта покрывает всю единицу)
                if (r->sparse) { hole = true; continue; }
                if (hole) { err = 0x0D; return rescue::kReadError; }   // занятый кластер после пустого — карта испорчена
                ++alloc;
            }
            if (alloc) {
                std::vector<uint8_t>& dst = alloc == U ? cache->data : cache->packed;
                dst.resize((size_t)(alloc * cs));
                for (uint64_t v = v0; v < v0 + alloc;) {
                    const Run* r = FindRun(f.runs, v);
                    uint64_t n = std::min(v0 + alloc - v, r->vcn + r->len - v), lcn = r->lcn + (v - r->vcn);
                    if (lcn + n > bt.totalClusters) { err = 0x57; return rescue::kReadError; }
                    size_t g = 0;
                    int s = volRead(f.base + lcn * cs, dst.data() + (size_t)((v - v0) * cs), (size_t)(n * cs), g, err);
                    if (s != rescue::kReadOk) return s;
                    if (g < n * cs) { err = 0x26; return rescue::kReadError; }
                    v += n;
                }
                if (alloc < U) {
                    size_t outLen = 0;
                    if (!Lznt1(cache->packed.data(), cache->packed.size(), cache->data.data(), cache->data.size(), outLen)) { err = 0x0D; return rescue::kReadError; }
                }
            }
            cache->unit = unit;
            return rescue::kReadOk;
        };
        while (pos < end) {
            uint8_t* dst = buf + (pos - off);
            if (pos >= f.initSize) { memset(dst, 0, (size_t)(end - pos)); pos = end; break; }
            uint64_t unit = pos / ub;
            if (cache->unit != unit) {
                int s = decode(unit);
                if (s != rescue::kReadOk) return s;
            }
            uint64_t piece = std::min({end, (unit + 1) * ub, f.initSize}) - pos;
            memcpy(dst, cache->data.data() + (size_t)(pos - unit * ub), (size_t)piece);
            pos += piece;
        }
        got = (size_t)(end > off ? end - off : 0);
        return rescue::kReadOk;
    };
}

inline rescue::ReadFn FileReader(const Found& f, const Boot& bt, std::function<int(uint64_t, uint8_t*, size_t, size_t&, uint32_t&)> volRead) {
    if (f.compressed && f.compUnit && f.compUnit <= 8 && bt.clusterSize <= 4096) return CompressedReader(f, bt, volRead);
    return [&f, bt, volRead](uint64_t off, uint8_t* buf, size_t len, size_t& got, uint32_t& err) -> int {
        got = 0;
        err = 0;
        const uint64_t cs = bt.clusterSize;
        uint64_t end = std::min<uint64_t>(off + len, f.size);
        uint64_t pos = off;
        while (pos < end) {
            uint8_t* dst = buf + (pos - off);
            if (pos >= f.initSize) { memset(dst, 0, (size_t)(end - pos)); pos = end; break; }
            uint64_t vcn = pos / cs;
            const Run* r = FindRun(f.runs, vcn);
            if (!r) { err = 0x57; return rescue::kReadError; }   // кусок файла не описан в карте
            uint64_t runEnd = (r->vcn + r->len) * cs;
            uint64_t piece = std::min({end, runEnd, f.initSize}) - pos;
            if (r->sparse) memset(dst, 0, (size_t)piece);
            else {
                uint64_t lcn = r->lcn + (vcn - r->vcn);
                if (lcn >= bt.totalClusters) { err = 0x57; return rescue::kReadError; }
                uint64_t vo = f.base + lcn * cs + pos % cs;
                size_t g = 0;
                int s = volRead(vo, dst, (size_t)piece, g, err);
                if (s != rescue::kReadOk) return s;
                if (g < piece) { err = 0x26; return rescue::kReadError; }   // конец тома
            }
            pos += piece;
        }
        got = (size_t)(end > off ? end - off : 0);
        return rescue::kReadOk;
    };
}

// Текст состояния для списка и отчёта (по-русски; перевод — по словарю).
inline std::string StateText(const Found& f) {
    switch (f.state) {
        case State::Resident: return "высокий (данные в записи)";
        case State::Good: return f.guessed ? "высокий, если файл не был фрагментирован" : f.compressed ? "высокий (сжатый NTFS — распакуется)" : "высокий";
        case State::Partial: return (f.compressed ? "частичный (сжатый NTFS): перезаписано " : "частичный: перезаписано ") + std::to_string(100 - f.chance) + "%";
        case State::Overwritten: return "перезаписан";
        case State::Compressed: return "сжатый NTFS с необычной единицей сжатия или кластером больше 4 КБ — не поддерживается";
        case State::Encrypted: return "зашифрован EFS — без ключа не прочитать";
        case State::NoMap: return "нет карты кластеров";
        default: return "неизвестно ($Bitmap не прочитан)";
    }
}
inline bool Recoverable(const Found& f) {
    // перезаписанный файл не восстанавливаем: в его кластерах уже чужие данные
    return f.state == State::Resident || f.state == State::Good || f.state == State::Partial || f.state == State::Unknown;
}

}  // namespace ntfs
}  // namespace wr
