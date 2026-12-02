// Спасение данных, этап 1: ядро копирования с пропуском ошибок чтения и SHA-256.
// Без зависимостей от Windows: чтение и запись передаются функциями, поэтому всё поведение
// (блоки, деление, повторы, карта плохих диапазонов, лимит, сверка) проверяется в tests/test_rescue.cpp.
//
// Схема (план «WinRepair: спасение данных», модуль A, режим «Файлы»):
//   * файл читается крупными блоками (по умолчанию 1 МБ), SHA-256 считается потоком;
//   * крупный блок не повторяется: при ошибке он делится пополам (до 4 КБ) — так быстро
//     отсекается плохое место и забирается всё читаемое вокруг него (идея ddrescue);
//   * минимальный блок читается 1 + retries раз; если не прочитан — заполняется нулями,
//     диапазон попадает в карту плохих диапазонов;
//   * зависшее чтение (таймаут) не повторяется — повторы на плохом месте только добивают диск;
//   * лимит плохих данных на файл: после него остаток файла не читается (нули + отметка).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "sha256.h"

namespace wr {
namespace rescue {

struct Range { uint64_t off = 0, len = 0; };

// Добавить диапазон в конец карты; соседний с последним — склеивается.
inline void AddRange(std::vector<Range>& v, uint64_t off, uint64_t len) {
    if (!len) return;
    if (!v.empty() && v.back().off + v.back().len == off) { v.back().len += len; return; }
    v.push_back({off, len});
}
inline uint64_t RangesTotal(const std::vector<Range>& v) {
    uint64_t s = 0;
    for (const auto& r : v) s += r.len;
    return s;
}

// Результат одной попытки чтения.
enum ReadStatus { kReadOk = 0, kReadError = 1, kReadCancelled = 2, kReadTimeout = 3 };

// Прочитать [off, off+len) в buf. got — сколько байт прочитано (меньше len — только у конца файла).
// err — код ошибки ОС (для журнала). Возвращает ReadStatus.
using ReadFn = std::function<int(uint64_t off, uint8_t* buf, size_t len, size_t& got, uint32_t& err)>;
// Записать len байт (запись идёт строго подряд, off — для контроля). false — ошибка записи, err — код.
using WriteFn = std::function<bool(uint64_t off, const uint8_t* buf, size_t len, uint32_t& err)>;
// Ход работы: сколько байт файла уже обработано.
using ProgressFn = std::function<void(uint64_t done)>;

struct Params {
    size_t block = 1u << 20;      // крупный блок чтения
    size_t minBlock = 4096;       // минимальный блок (кратен размеру сектора; дальше не делим)
    int retries = 3;              // повторы минимального блока после первой неудачи
    uint64_t maxBadPerFile = 0;   // 0 — без лимита; иначе после стольких плохих байт остаток файла не читается
};

struct CopyResult {
    uint64_t size = 0;            // размер файла
    uint64_t good = 0;            // прочитано
    uint64_t bad = 0;             // не прочитано — в копии нули
    std::vector<Range> badRanges; // карта нечитаемых диапазонов (смещение, длина)
    std::string sha;              // SHA-256 копии; если bad == 0 — это и SHA-256 исходного файла
    int readErrors = 0;           // неудачных попыток чтения (с повторами)
    int timeouts = 0;             // из них зависших (прерваны по таймауту)
    uint32_t lastErr = 0;         // последний код ошибки чтения
    bool cancelled = false;       // остановлено пользователем
    bool writeFailed = false;     // ошибка записи в приёмник
    uint32_t writeErr = 0;
    bool limitHit = false;        // сработал лимит плохих данных на файл
    bool shrunk = false;          // файл оказался короче, чем был при обходе (изменился во время копирования)
    bool partial() const { return bad > 0; }
};

namespace detail {

inline void MarkBad(CopyResult& r, uint64_t off, uint8_t* buf, size_t len) {
    memset(buf, 0, len);
    AddRange(r.badRanges, off, len);
    r.bad += len;
}

// Заполнить buf[0..len) данными [off, off+len): прочитанное — как есть, нечитаемое — нулями.
// Возвращает false только при отмене.
inline bool ReadSpan(const ReadFn& rd, const Params& p, uint64_t off, uint8_t* buf, size_t len, CopyResult& r) {
    if (!len) return true;
    if (p.maxBadPerFile && r.bad >= p.maxBadPerFile) {
        r.limitHit = true;
        MarkBad(r, off, buf, len);
        return true;
    }
    size_t minB = std::max<size_t>(1, p.minBlock);
    bool leaf = len <= minB;
    int tries = leaf ? 1 + std::max(0, p.retries) : 1;
    for (int t = 0; t < tries; ++t) {
        size_t got = 0;
        uint32_t e = 0;
        int s = rd(off, buf, len, got, e);
        if (s == kReadCancelled) { r.cancelled = true; return false; }
        if (s == kReadOk) {
            got = std::min(got, len);
            r.good += got;
            if (got < len) {   // файл стал короче: недостающее не прочитать
                r.shrunk = true;
                MarkBad(r, off + got, buf + got, len - got);
            }
            return true;
        }
        ++r.readErrors;
        r.lastErr = e;
        if (s == kReadTimeout) { ++r.timeouts; break; }   // зависание: не повторяем
    }
    if (leaf) {
        MarkBad(r, off, buf, len);
        return true;
    }
    // делим пополам; граница кратна минимальному блоку (смещения остаются выровненными по сектору)
    size_t half = (len / 2 + minB - 1) / minB * minB;
    if (half == 0 || half >= len) half = minB;
    if (!ReadSpan(rd, p, off, buf, half, r)) return false;
    return ReadSpan(rd, p, off + half, buf + half, len - half, r);
}

}  // namespace detail

// Скопировать поток размера size. buf — буфер не меньше p.block байт (на Windows — выровненный, см. rescue_copy.cpp).
// Запись идёт подряд; SHA-256 считается по записанным данным (с нулями на месте нечитаемого).
inline CopyResult CopyStream(uint64_t size, const ReadFn& rd, const WriteFn& wr, const Params& p, uint8_t* buf,
                             const ProgressFn& progress = nullptr) {
    CopyResult r;
    r.size = size;
    Sha256 sha;
    size_t block = std::max<size_t>(p.block, std::max<size_t>(1, p.minBlock));
    for (uint64_t off = 0; off < size;) {
        size_t len = (size_t)std::min<uint64_t>(block, size - off);
        if (!detail::ReadSpan(rd, p, off, buf, len, r)) return r;   // отмена: SHA не считается
        sha.update(buf, len);
        uint32_t e = 0;
        if (!wr(off, buf, len, e)) { r.writeFailed = true; r.writeErr = e; return r; }
        off += len;
        if (progress) progress(off);
    }
    r.sha = sha.hex();
    return r;
}

// Перечитать поток (сверка копии) и посчитать SHA-256. Возвращает ReadStatus; при ошибке — err.
inline int HashStream(uint64_t size, const ReadFn& rd, size_t block, uint8_t* buf, std::string& sha, uint32_t& err) {
    Sha256 h;
    for (uint64_t off = 0; off < size;) {
        size_t len = (size_t)std::min<uint64_t>(block, size - off);
        size_t got = 0;
        err = 0;
        int s = rd(off, buf, len, got, err);
        if (s != kReadOk) return s;
        if (got != len) return kReadError;
        h.update(buf, len);
        off += len;
    }
    sha = h.hex();
    return kReadOk;
}

// ---- пути (без обращения к диску) --------------------------------------------------------------

inline std::string LowerAscii(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}
// Склеить путь Windows: "D:\" + "a" = "D:\a", "D:\x" + "a" = "D:\x\a".
inline std::string JoinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return (a.back() == '\\' || a.back() == '/') ? a + b : a + "\\" + b;
}
// child совпадает с parent или лежит внутри него (без учёта регистра латиницы; '/' == '\').
// Кириллица сравнивается как есть — для проверки «приёмник внутри источника» этого достаточно (пути берутся из одного поля).
inline bool PathInside(std::string parent, std::string child) {
    for (auto* s : {&parent, &child}) {
        for (auto& c : *s) if (c == '/') c = '\\';
        *s = LowerAscii(*s);
        while (s->size() > 3 && s->back() == '\\') s->pop_back();
    }
    if (child == parent) return true;
    std::string pre = parent.back() == '\\' ? parent : parent + "\\";
    return child.size() > pre.size() && child.compare(0, pre.size(), pre) == 0;
}
// Имя папки для копии: "D:\Users\Ivan" → "Ivan", "D:\" → "D_drive".
inline std::string LeafName(std::string p) {
    while (p.size() > 1 && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    if (p.size() == 2 && p[1] == ':') return std::string(1, p[0]) + "_drive";
    size_t k = p.find_last_of("\\/");
    std::string n = k == std::string::npos ? p : p.substr(k + 1);
    return n.empty() ? "source" : n;
}
// Приоритет файла при спасении с больного диска (меньше — раньше): 0 — документы, почта, ключи; 1 — фото;
// 2 — прочее (архивы, музыка, неизвестное); 3 — видео и образы дисков; 4 — программы и системные файлы.
// Если диск умрёт посередине, важное уже будет спасено.
inline int RescuePriority(const std::string& name) {
    size_t d = name.find_last_of('.'), s = name.find_last_of("\\/");
    if (d == std::string::npos || (s != std::string::npos && d < s)) return 2;
    std::string e = LowerAscii(name.substr(d + 1));
    static const char* docs[] = {"doc", "docx", "docm", "dot", "dotx", "xls", "xlsx", "xlsm", "xlsb", "csv", "ppt", "pptx", "pptm", "pps", "ppsx", "odt", "ods", "odp", "odg",
                                 "rtf", "txt", "md", "pdf", "djvu", "xps", "oxps", "epub", "fb2", "pages", "numbers", "key", "pst", "ost", "eml", "msg", "mbox", "vcf", "ics",
                                 "one", "onepkg", "kdbx", "kdb", "pfx", "p12", "cer", "dwg", "dxf", "cdr", "ai", "accdb", "mdb", "1cd", "sqlite", "db", "dbf", "xml", "json", "html", "htm"};
    static const char* photos[] = {"jpg", "jpeg", "jpe", "png", "heic", "heif", "gif", "bmp", "tif", "tiff", "webp", "psd", "svg", "raw", "dng", "cr2", "cr3", "nef", "nrw",
                                   "arw", "srf", "sr2", "orf", "rw2", "raf", "pef", "x3f", "ico"};
    static const char* video[] = {"mp4", "m4v", "mov", "avi", "mkv", "wmv", "mpg", "mpeg", "mts", "m2ts", "ts", "vob", "3gp", "flv", "webm", "iso", "img", "vhd", "vhdx",
                                  "vmdk", "vdi", "wim", "esd"};
    static const char* progs[] = {"exe", "dll", "sys", "msi", "msp", "cab", "ocx", "drv", "mui", "cat", "inf", "pnf", "pdb", "lib", "obj", "tmp", "log", "etl", "dmp",
                                  "pf", "manifest", "lnk"};
    for (auto* x : docs) if (e == x) return 0;
    for (auto* x : photos) if (e == x) return 1;
    for (auto* x : video) if (e == x) return 3;
    for (auto* x : progs) if (e == x) return 4;
    return 2;
}
// Только документы и фото (для фильтра «Что копировать»).
inline bool IsDocOrPhoto(const std::string& name) { return RescuePriority(name) <= 1; }

// Строка манифеста в формате sha256sum ("<64 hex>  <путь>"), читается ManifestLookup (sha256.h).
inline std::string ManifestLine(const std::string& sha, const std::string& rel) { return sha + "  " + rel; }

// Карта плохих диапазонов текстом: "0x1000+4096, 0x8000+8192" (не больше maxItems, дальше «…»).
inline std::string RangesText(const std::vector<Range>& v, size_t maxItems = 8) {
    std::string s;
    char b[64];
    for (size_t i = 0; i < v.size() && i < maxItems; ++i) {
        snprintf(b, sizeof b, "%s0x%llX+%llu", i ? ", " : "", (unsigned long long)v[i].off, (unsigned long long)v[i].len);
        s += b;
    }
    if (v.size() > maxItems) s += ", …";
    return s;
}

}  // namespace rescue
}  // namespace wr
