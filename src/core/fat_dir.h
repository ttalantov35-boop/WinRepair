// Спасение данных, модуль C: удалённые файлы FAT12/16/32 и exFAT по записям каталогов — с именами и папками.
// Без зависимостей от Windows (чтение — carve::Src), проверяется в tests/test_fatdir.cpp.
//
// FAT12/16/32: удалённая запись каталога — первый байт 0xE5; длинное имя — в записях LFN перед ней (они тоже
//   помечены 0xE5, но символы целы). При удалении цепочка кластеров в FAT стирается, поэтому файл считается
//   непрерывным: первый кластер + размер (у фрагментированного файла середина будет чужой — это честно
//   показывается в шансе). Папки обходятся по цепочкам FAT, удалённые — подряд с первого кластера.
// exFAT: удалённый набор записей (0x05 + 0x40 + 0x41…) остаётся целым. Флаг NoFatChain — файл непрерывный,
//   восстановление точное; иначе используется цепочка FAT (exFAT при удалении её обычно не стирает).
// Шанс — по карте занятости (FAT: таблица FAT, exFAT: битовая карта) из carve::DetectLayout.
#pragma once
#include <set>
#include "carve.h"

namespace wr {
namespace fatdir {

using ntfs::Found;
using ntfs::Run;
using ntfs::State;
using ntfs::U16;
using ntfs::U32;
using ntfs::U64;

// DOS-дата и время (FAT, exFAT) → FILETIME местного времени.
inline uint64_t DosTime(uint16_t date, uint16_t time) {
    if (!date) return 0;
    return carve::CivilToFiletime(1980 + (date >> 9), (date >> 5) & 15, date & 31, time >> 11, (time >> 5) & 63, (time & 31) * 2);
}

class Volume {
public:
    Volume(carve::Src& s) : s_(s) {}
    std::string error;
    bool open() {
        uint8_t b[512];
        if (!s_.get(0, b, 512)) { error = "Не читается загрузочный сектор тома."; return false; }
        ntfs::FsKind k = ntfs::DetectFs(b, 512);
        if (k != ntfs::FsKind::Fat && k != ntfs::FsKind::ExFat) { error = "Том не FAT/exFAT."; return false; }
        L_ = carve::DetectLayout(s_, true);
        if (L_.fs.empty() || !L_.unit || !L_.count) { error = "Загрузочный сектор FAT/exFAT повреждён."; return false; }
        exfat_ = k == ntfs::FsKind::ExFat;
        if (exfat_) {
            if (b[0x6C] < 9 || b[0x6C] > 12) { error = "Загрузочный сектор FAT/exFAT повреждён."; return false; }
            uint64_t bps = 1ull << b[0x6C];
            fatOff_ = U32(b + 0x50) * bps;
            rootCl_ = U32(b + 0x60);
            bps_ = (uint32_t)bps;
            bits_ = 32;
        } else {
            bps_ = U16(b + 0x0B);
            uint32_t rsv = U16(b + 0x0E), nf = b[0x10], rootEnt = U16(b + 0x11);
            uint32_t fsz = U16(b + 0x16) ? U16(b + 0x16) : U32(b + 0x24);
            fatOff_ = (uint64_t)rsv * bps_;
            bits_ = L_.fs == "FAT32" ? 32 : L_.fs == "FAT16" ? 16 : 12;
            if (bits_ == 32) rootCl_ = U32(b + 0x2C);
            else { rootOff_ = ((uint64_t)rsv + (uint64_t)nf * fsz) * bps_; rootLen_ = (uint64_t)rootEnt * 32; }
        }
        return true;
    }
    const carve::Layout& layout() const { return L_; }
    bool exfat() const { return exfat_; }
    uint32_t bps() const { return bps_; }
    uint64_t cs() const { return L_.unit; }
    bool validCl(uint64_t c) const { return c >= 2 && c < L_.count + 2; }
    uint64_t clOff(uint64_t c) const { return L_.start + (c - 2) * L_.unit; }
    bool used(uint64_t c) const { return L_.used_(c - 2); }
    bool fatEntry(uint64_t c, uint32_t& e) {
        uint8_t x[4] = {0, 0, 0, 0};
        if (bits_ == 32) { if (!s_.get(fatOff_ + c * 4, x, 4)) return false; e = U32(x) & (exfat_ ? 0xFFFFFFFF : 0x0FFFFFFF); }
        else if (bits_ == 16) { if (!s_.get(fatOff_ + c * 2, x, 2)) return false; e = U16(x); }
        else { if (!s_.get(fatOff_ + c * 3 / 2, x, 2)) return false; uint16_t v = U16(x); e = (c & 1) ? (v >> 4) : (v & 0xFFF); }
        return true;
    }
    bool isEnd(uint32_t e) const {
        if (exfat_) return e >= 0xFFFFFFF7;
        return bits_ == 32 ? e >= 0x0FFFFFF7 : bits_ == 16 ? e >= 0xFFF7 : e >= 0xFF7;
    }
    // Цепочка кластеров с c (не длиннее maxN). ok = false — цепочка оборвалась (свободный кластер посреди).
    std::vector<uint32_t> chain(uint64_t c, uint64_t maxN, bool& ok) {
        std::vector<uint32_t> v;
        ok = true;
        while (validCl(c) && v.size() < maxN) {
            v.push_back((uint32_t)c);
            uint32_t e;
            if (!fatEntry(c, e)) { ok = false; break; }
            if (isEnd(e)) break;
            if (!validCl(e)) { ok = false; break; }
            c = e;
        }
        return v;
    }
    bool read(uint64_t off, uint8_t* buf, size_t n) { return s_.get(off, buf, n); }
    uint64_t rootOff() const { return rootOff_; }
    uint64_t rootLen() const { return rootLen_; }
    uint32_t rootCl() const { return rootCl_; }

private:
    carve::Src& s_;
    carve::Layout L_;
    bool exfat_ = false;
    int bits_ = 32;
    uint32_t bps_ = 512, rootCl_ = 0;
    uint64_t fatOff_ = 0, rootOff_ = 0, rootLen_ = 0;
};

namespace detail {

inline void Assess(Volume& v, Found& f) {
    uint64_t need = (f.size + v.cs() - 1) / v.cs(), have = 0, used = 0;
    for (const Run& r : f.runs)
        for (uint64_t k = 0; k < r.len && have < need; ++k, ++have)
            if (!v.validCl(r.lcn + k + 2) || v.used(r.lcn + k + 2)) ++used;
    uint64_t missing = need > have ? need - have : 0;
    f.clusters = need;
    f.clustersUsed = used + missing;
    if (!need) { f.state = State::Good; f.chance = 100; return; }
    if (!v.layout().usedKnown) { f.state = State::Unknown; f.chance = -1; return; }
    f.chance = (int)((need - f.clustersUsed) * 100 / need);
    f.state = f.clustersUsed == 0 ? State::Good : f.chance == 0 ? State::Overwritten : State::Partial;
}

// Карта «подряд с первого кластера» на n кластеров.
inline std::vector<Run> Contig(uint64_t first, uint64_t n) {
    std::vector<Run> r;
    if (n) { Run x; x.vcn = 0; x.lcn = first - 2; x.len = n; r.push_back(x); }
    return r;
}
// Карта по списку кластеров (соседние склеиваются).
inline std::vector<Run> FromList(const std::vector<uint32_t>& cl) {
    std::vector<Run> r;
    for (size_t i = 0; i < cl.size(); ++i) {
        if (!r.empty() && r.back().lcn + r.back().len == (uint64_t)cl[i] - 2) { ++r.back().len; continue; }
        Run x;
        x.vcn = i;
        x.lcn = (uint64_t)cl[i] - 2;
        x.len = 1;
        r.push_back(x);
    }
    return r;
}

inline std::string ShortName(const uint8_t* e, bool deleted) {
    auto part = [](const uint8_t* p, int n, bool lower) {
        std::string s;
        for (int i = 0; i < n; ++i) s += (char)(lower && p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    };
    std::string base = part(e, 8, (e[12] & 0x08) != 0), ext = part(e + 8, 3, (e[12] & 0x10) != 0);
    if (!base.empty()) {
        if (deleted) base[0] = '_';   // первая буква стёрта при удалении
        else if ((uint8_t)base[0] == 0x05) base[0] = (char)0xE5;
    }
    for (auto& ch : base) if ((uint8_t)ch >= 0x80) ch = '_';   // кодовая страница OEM неизвестна
    for (auto& ch : ext) if ((uint8_t)ch >= 0x80) ch = '_';
    return ext.empty() ? base : base + "." + ext;
}
// Контрольная сумма набора записей exFAT. Считается с битом «используется» во всех записях — так она
// совпадает и у удалённого набора (при удалении меняется только этот бит).
inline bool ExFatSetOk(const uint8_t* e, uint8_t sec) {
    uint16_t sum = 0;
    for (size_t i = 0; i < (size_t)(sec + 1) * 32; ++i) {
        if (i == 2 || i == 3) continue;
        uint8_t b = i % 32 == 0 ? (uint8_t)(e[i] | 0x80) : e[i];
        sum = (uint16_t)(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + b);
    }
    return sum == U16(e + 2);
}
inline uint8_t LfnChecksum(const uint8_t* e) {
    uint8_t s = 0;
    for (int i = 0; i < 11; ++i) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + e[i]);
    return s;
}
// Символы UTF-16 до 0x0000 / 0xFFFF → UTF-8.
inline std::string Utf16z(const std::vector<uint16_t>& w) {
    std::vector<uint8_t> b;
    for (uint16_t c : w) {
        if (c == 0 || c == 0xFFFF) break;
        b.push_back((uint8_t)c);
        b.push_back((uint8_t)(c >> 8));
    }
    return ntfs::Utf16ToUtf8(b.data(), b.size() / 2);
}

}  // namespace detail

struct Stats { uint64_t entries = 0, dirs = 0, deletedDirs = 0, deletedFiles = 0, readErrors = 0; };

// Найти удалённые файлы. Результат — в формате модуля NTFS (ntfs::ScanResult), чтобы окно и восстановление были общими.
inline ntfs::ScanResult Scan(carve::Src& s, const std::function<void(double)>& progress = nullptr, const std::function<bool()>& cancel = nullptr) {
    ntfs::ScanResult res;
    Volume v(s);
    if (!v.open()) { res.error = v.error; return res; }
    const carve::Layout& L = v.layout();
    res.fs = L.fs;
    res.boot.clusterSize = (uint32_t)L.unit;
    res.boot.totalClusters = L.count;
    res.boot.bytesPerSector = v.bps();
    Stats st;
    // папка в очереди: читается, когда до неё дойдёт очередь (в памяти — только одна папка)
    struct Job { uint64_t first = 0; std::string path; bool deleted = false; std::vector<Run> runs; };
    std::vector<Job> queue;
    std::set<uint64_t> seen;
    const uint64_t cs = v.cs();
    // каталог по цепочке (живой) или подряд (удалённый: цепочка стёрта) — данные целиком
    // runs — готовая карта (exFAT: по NoFatChain или цепочке); без неё — живая папка по цепочке FAT, удалённая — подряд
    auto loadDir = [&](uint64_t first, bool deleted, const std::vector<Run>* runs) -> std::vector<uint8_t> {
        std::vector<uint8_t> d;
        if (!v.validCl(first) || !seen.insert(first).second) return d;
        std::vector<uint32_t> cl;
        uint64_t maxCl = std::min<uint64_t>(L.count, (64u << 20) / cs + 1);   // каталог не больше 64 МБ
        if (runs && !runs->empty()) {
            for (const Run& r : *runs)
                for (uint64_t k = 0; k < r.len && cl.size() < maxCl; ++k) cl.push_back((uint32_t)(r.lcn + 2 + k));
        } else if (deleted) {   // удалённая папка FAT: цепочка стёрта — подряд, пока кластеры свободны
            for (uint64_t c = first; v.validCl(c) && cl.size() < std::min<uint64_t>(256, maxCl) && (cl.empty() || !v.used(c)); ++c) cl.push_back((uint32_t)c);
        } else {
            bool ok;
            cl = v.chain(first, maxCl, ok);
        }
        d.resize(cl.size() * cs);
        for (size_t i = 0; i < cl.size(); ++i)
            if (!v.read(v.clOff(cl[i]), d.data() + i * cs, (size_t)cs)) { ++st.readErrors; memset(d.data() + i * cs, 0, (size_t)cs); }
        if (deleted && !v.exfat() && !d.empty()) {
            // удалённая папка FAT начинается с записи «.», указывающей на саму себя; иначе кластер уже занят другим
            const uint8_t* e = d.data();
            uint64_t self = ((uint64_t)(L.fs == "FAT32" ? U16(e + 20) : 0) << 16) | U16(e + 26);
            if (!((e[0] == '.' || e[0] == 0xE5) && !memcmp(e + 1, "          ", 10) && (e[11] & 0x10) && self == first)) return std::vector<uint8_t>();
            // обрезать на первом кластере, который не похож на каталог
            for (size_t i = 1; i < cl.size(); ++i) {
                const uint8_t* e = d.data() + i * cs;
                bool dirLike = e[0] == 0 || e[0] == 0xE5 || e[0] == '.' || (e[0] > 0x20 && e[0] < 0x7F && !(e[11] & 0xC0));
                if (!dirLike) { d.resize(i * cs); break; }
            }
        }
        return d;
    };
    // корень
    std::vector<uint8_t> rootData;
    if (v.exfat() || v.rootCl()) rootData = loadDir(v.rootCl(), false, nullptr);
    else {
        rootData.resize((size_t)v.rootLen());
        if (!v.read(v.rootOff(), rootData.data(), rootData.size())) rootData.clear();
    }
    if (rootData.empty()) { res.error = "Корневой каталог не читается."; return res; }
    queue.push_back(Job());
    uint64_t done = 0;
    while (!queue.empty()) {
        if (cancel && cancel()) { res.error = "Остановлено пользователем."; return res; }
        Job j = std::move(queue.back());
        queue.pop_back();
        std::vector<uint8_t> data;
        if (j.first == 0 && j.path.empty()) data = std::move(rootData);
        else data = loadDir(j.first, j.deleted, &j.runs);
        if (data.empty()) continue;
        if (j.deleted) ++st.deletedDirs;
        ++st.dirs;
        ++done;
        if (progress) progress(std::min(0.99, (double)done / (double)(done + queue.size() + 1)));
        auto add = [&](const std::string& name, bool isDir, bool deleted, uint64_t first, uint64_t size, uint64_t validLen,
                       uint64_t ctime, uint64_t mtime, uint32_t attrs, std::vector<Run> runs, bool guessed) {
            std::string path = j.path.empty() ? name : j.path + "\\" + name;
            if (isDir) {
                if (!v.validCl(first) || seen.count(first) || queue.size() >= 200000) return;
                Job c;
                c.first = first;
                c.path = path;
                c.deleted = deleted;
                c.runs = std::move(runs);
                queue.push_back(std::move(c));
                return;
            }
            if (!deleted || !size) return;
            Found f;
            f.rec = first;
            f.name = name;
            f.dir = j.path;
            f.size = size;
            f.initSize = std::min(validLen, size);
            f.ctime = ctime;
            f.mtime = mtime;
            f.attrs = attrs;
            f.localTime = true;
            f.base = L.start;
            f.guessed = guessed;
            f.runs = std::move(runs);
            if (f.runs.empty()) { f.state = State::NoMap; f.chance = 0; }
            else detail::Assess(v, f);
            ++st.deletedFiles;
            res.cat.found.push_back(std::move(f));
        };
        const size_t n = data.size() / 32;
        if (v.exfat()) {
            for (size_t i = 0; i < n; ++i) {
                const uint8_t* e = &data[i * 32];
                uint8_t type = e[0];
                if (type == 0) break;   // конец каталога
                ++st.entries;
                if ((type & 0x7F) != 0x05) continue;
                uint8_t sec = e[1];
                if (sec < 2 || sec > 18 || i + sec >= n) continue;
                if (!detail::ExFatSetOk(&data[i * 32], sec)) continue;   // контрольная сумма набора: отсекает мусор
                bool del = !(type & 0x80) || j.deleted;
                const uint8_t* se = &data[(i + 1) * 32];
                if ((se[0] & 0x7F) != 0x40) continue;
                uint16_t attrs = U16(e + 4);
                uint8_t flags = se[1], nl = se[3];
                uint64_t validLen = U64(se + 8), first = U32(se + 20), len = U64(se + 24);
                std::vector<uint16_t> w;
                for (uint8_t k = 2; k <= sec && w.size() < nl; ++k) {
                    const uint8_t* ne = &data[(i + k) * 32];
                    if ((ne[0] & 0x7F) != 0x41) break;
                    for (int c = 0; c < 15 && w.size() < nl; ++c) w.push_back(U16(ne + 2 + 2 * c));
                }
                i += sec;
                std::string name = detail::Utf16z(w);
                if (name.empty()) continue;
                uint32_t ct = U32(e + 8), mt = U32(e + 12);
                uint64_t ctime = DosTime((uint16_t)(ct >> 16), (uint16_t)ct), mtime = DosTime((uint16_t)(mt >> 16), (uint16_t)mt);
                uint64_t ncl = (len + cs - 1) / cs;
                std::vector<Run> runs;
                bool guessed = false;
                if (v.validCl(first) && ncl) {
                    if (flags & 2) runs = detail::Contig(first, ncl);   // NoFatChain: файл непрерывный
                    else {
                        bool ok;
                        std::vector<uint32_t> cl = v.chain(first, ncl, ok);
                        if (ok && cl.size() == ncl) runs = detail::FromList(cl);
                        else { runs = detail::Contig(first, ncl); guessed = true; }
                    }
                }
                add(name, (attrs & 0x10) != 0, del, first, len, validLen, ctime, mtime, attrs, std::move(runs), guessed);
            }
        } else {
            std::vector<std::vector<uint16_t>> lfn;   // части длинного имени в порядке появления (последняя часть — первой)
            int lfnChk = -1;
            for (size_t i = 0; i < n; ++i) {
                const uint8_t* e = &data[i * 32];
                if (e[0] == 0x00) break;   // конец каталога
                ++st.entries;
                uint8_t attr = e[11];
                if (attr == 0x0F) {   // часть длинного имени
                    if (e[13] != lfnChk) { lfn.clear(); lfnChk = e[13]; }
                    std::vector<uint16_t> w;
                    for (int k = 0; k < 5; ++k) w.push_back(U16(e + 1 + 2 * k));
                    for (int k = 0; k < 6; ++k) w.push_back(U16(e + 14 + 2 * k));
                    for (int k = 0; k < 2; ++k) w.push_back(U16(e + 28 + 2 * k));
                    lfn.push_back(w);
                    continue;
                }
                bool delMark = e[0] == 0xE5, del = delMark || j.deleted;
                std::string name;
                if (!lfn.empty() && (delMark || detail::LfnChecksum(e) == (uint8_t)lfnChk)) {
                    std::vector<uint16_t> w;
                    for (auto it = lfn.rbegin(); it != lfn.rend(); ++it) w.insert(w.end(), it->begin(), it->end());
                    name = detail::Utf16z(w);
                }
                lfn.clear();
                lfnChk = -1;
                if (attr & 0x08) continue;   // метка тома
                if (e[0] == '.') continue;   // . и ..
                if (name.empty()) name = detail::ShortName(e, delMark);
                if (name.empty() || name == "_") continue;
                uint64_t first = ((uint64_t)(L.fs == "FAT32" ? U16(e + 20) : 0) << 16) | U16(e + 26);
                uint64_t size = U32(e + 28);
                uint64_t ctime = DosTime(U16(e + 16), U16(e + 14)), mtime = DosTime(U16(e + 24), U16(e + 22));
                bool isDir = (attr & 0x10) != 0;
                std::vector<Run> runs;
                bool guessed = true;
                if (!isDir && v.validCl(first) && size) {
                    uint64_t ncl = (size + cs - 1) / cs;
                    if (!delMark) {   // файл живой, но папка удалена: цепочка FAT может быть цела
                        bool ok;
                        std::vector<uint32_t> cl = v.chain(first, ncl, ok);
                        if (ok && cl.size() == ncl) { runs = detail::FromList(cl); guessed = false; }
                    }
                    if (runs.empty()) runs = detail::Contig(first, ncl);
                }
                add(name, isDir, del, first, size, size, ctime, mtime, attr, std::move(runs), guessed);
            }
        }
    }
    res.cat.st.records = st.entries;
    res.cat.st.deletedFiles = st.deletedFiles;
    res.cat.st.deletedDirs = st.deletedDirs;
    res.cat.st.bitmapOk = L.usedKnown;
    res.cat.st.unread = st.readErrors;
    res.cat.st.inUse = st.dirs;   // для FAT — число просмотренных папок
    if (progress) progress(1.0);
    res.ok = true;
    return res;
}

}  // namespace fatdir
}  // namespace wr
