// Спасение данных: проверка восстановленного файла по его внутренней структуре — «цел» или «внутри чужое».
// У удалённого файла FAT цепочка кластеров стёрта, и он собирается подряд: если файл был фрагментирован, середина
// окажется чужой. Узнать это можно только по самому файлу: начало должно совпадать с форматом по расширению,
// структура — разбираться до конца (разборщики модуля «по сигнатурам», src/core/carve.h), а там, где в формате
// есть контрольные суммы, — совпадать: PNG (CRC каждого блока), ZIP и документы Office / OpenDocument (CRC32
// каждого файла внутри — для этого здесь свой маленький распаковщик deflate).
// Без зависимостей от Windows, проверяется в tests/test_verify.cpp.
#pragma once
#include "carve.h"

namespace wr {
namespace verify {

enum class St { NotChecked, Ok, Damaged };
struct Verdict {
    St st = St::NotChecked;
    std::string note;   // по-русски: что проверено / что не так
};

// ---- CRC32 (zlib) ----
inline uint32_t Crc32(uint32_t crc, const uint8_t* p, size_t n) {
    static uint32_t t[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = t[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// ---- распаковка deflate (RFC 1951) с подсчётом CRC32 и размера на лету ----
namespace detail {
struct Huff {
    uint16_t count[16];
    uint16_t sym[320];
};
inline bool Build(Huff& h, const uint8_t* len, int n) {
    uint16_t offs[16];
    memset(h.count, 0, sizeof h.count);
    for (int i = 0; i < n; ++i) h.count[len[i]]++;
    h.count[0] = 0;
    int left = 1;
    for (int i = 1; i < 16; ++i) {
        left <<= 1;
        left -= h.count[i];
        if (left < 0) return false;   // переполнение кода
    }
    offs[1] = 0;
    for (int i = 1; i < 15; ++i) offs[i + 1] = (uint16_t)(offs[i] + h.count[i]);
    for (int i = 0; i < n; ++i)
        if (len[i]) h.sym[offs[len[i]]++] = (uint16_t)i;
    return true;
}
class Inflater {
public:
    Inflater(const uint8_t* in, size_t n, uint64_t maxOut) : in_(in), n_(n), maxOut_(maxOut), win_(32768) {}
    bool run() {
        for (;;) {
            int last = bits(1), type = bits(2);
            if (bad_) return false;
            bool ok = type == 0 ? stored() : type == 1 ? fixed() : type == 2 ? dynamic() : false;
            if (!ok) return false;
            if (last) return true;
        }
    }
    uint32_t crc = 0;
    uint64_t out = 0;
    size_t used() const { return pos_; }

private:
    int bits(int need) {
        while (cnt_ < need) {
            if (pos_ >= n_) { bad_ = true; return 0; }
            buf_ |= (uint32_t)in_[pos_++] << cnt_;
            cnt_ += 8;
        }
        int v = (int)(buf_ & ((1u << need) - 1));
        buf_ >>= need;
        cnt_ -= need;
        return v;
    }
    int decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= bits(1);
            if (bad_) return -1;
            int count = h.count[len];
            if (code - count < first) return h.sym[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
    bool emit(uint8_t b) {
        if (++out > maxOut_) return false;
        win_[wpos_] = b;
        wpos_ = (wpos_ + 1) & 32767;
        pend_[pn_++] = b;
        if (pn_ == sizeof pend_) { crc = Crc32(crc, pend_, pn_); pn_ = 0; }
        return true;
    }
    void done() { if (pn_) { crc = Crc32(crc, pend_, pn_); pn_ = 0; } }
    bool stored() {
        buf_ = 0;
        cnt_ = 0;
        if (pos_ + 4 > n_) return false;
        uint16_t len = (uint16_t)(in_[pos_] | in_[pos_ + 1] << 8), nlen = (uint16_t)(in_[pos_ + 2] | in_[pos_ + 3] << 8);
        pos_ += 4;
        if ((uint16_t)~len != nlen || pos_ + len > n_) return false;
        for (uint16_t i = 0; i < len; ++i) if (!emit(in_[pos_ + i])) return false;
        pos_ += len;
        done();
        return true;
    }
    bool codes(const Huff& lc, const Huff& dc) {
        static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int s = decode(lc);
            if (s < 0) return false;
            if (s < 256) { if (!emit((uint8_t)s)) return false; continue; }
            if (s == 256) { done(); return true; }
            s -= 257;
            if (s >= 29) return false;
            int len = lbase[s] + bits(lext[s]);
            int d = decode(dc);
            if (d < 0 || d >= 30) return false;
            uint32_t dist = dbase[d] + (uint32_t)bits(dext[d]);
            if (bad_ || dist > out) return false;   // ссылка назад дальше начала — поток испорчен
            for (int i = 0; i < len; ++i) if (!emit(win_[(wpos_ - dist) & 32767])) return false;
        }
    }
    bool fixed() {
        static Huff lc, dc;
        static bool init = false;
        if (!init) {
            uint8_t l[288];
            for (int i = 0; i < 144; ++i) l[i] = 8;
            for (int i = 144; i < 256; ++i) l[i] = 9;
            for (int i = 256; i < 280; ++i) l[i] = 7;
            for (int i = 280; i < 288; ++i) l[i] = 8;
            Build(lc, l, 288);
            uint8_t d[30];
            for (int i = 0; i < 30; ++i) d[i] = 5;
            Build(dc, d, 30);
            init = true;
        }
        return codes(lc, dc);
    }
    bool dynamic() {
        static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
        if (bad_ || nlen > 286 || ndist > 30) return false;
        uint8_t lens[320];
        memset(lens, 0, sizeof lens);
        for (int i = 0; i < ncode; ++i) lens[order[i]] = (uint8_t)bits(3);
        Huff lc, dc;
        if (bad_ || !Build(lc, lens, 19)) return false;
        int idx = 0;
        memset(lens, 0, sizeof lens);
        while (idx < nlen + ndist) {
            int s = decode(lc);
            if (s < 0) return false;
            if (s < 16) { lens[idx++] = (uint8_t)s; continue; }
            int rep = 0;
            uint8_t v = 0;
            if (s == 16) { if (!idx) return false; v = lens[idx - 1]; rep = 3 + bits(2); }
            else if (s == 17) rep = 3 + bits(3);
            else rep = 11 + bits(7);
            if (bad_ || idx + rep > nlen + ndist) return false;
            while (rep--) lens[idx++] = v;
        }
        if (!lens[256]) return false;
        if (!Build(lc, lens, nlen) || !Build(dc, lens + nlen, ndist)) return false;
        return codes(lc, dc);
    }
    const uint8_t* in_;
    size_t n_, pos_ = 0;
    uint32_t buf_ = 0;
    int cnt_ = 0;
    bool bad_ = false;
    uint64_t maxOut_;
    std::vector<uint8_t> win_;
    size_t wpos_ = 0;
    uint8_t pend_[4096];
    size_t pn_ = 0;
};
}  // namespace detail

// Распаковать deflate из in[0..n) и посчитать CRC32 и размер распакованного. false — поток испорчен.
inline bool InflateCrc(const uint8_t* in, size_t n, uint64_t maxOut, uint32_t& crc, uint64_t& outSize) {
    detail::Inflater f(in, n, maxOut);
    if (!f.run()) return false;
    crc = f.crc;
    outSize = f.out;
    return true;
}

namespace detail {
inline std::string LowerExt(const std::string& name) {
    size_t d = name.find_last_of('.');
    if (d == std::string::npos) return "";
    std::string e = name.substr(d + 1);
    for (auto& ch : e) ch = (char)tolower((unsigned char)ch);
    return e;
}
// Ожидаемый формат (расширение из carve::Formats) по расширению имени; "" — расширение незнакомо.
inline std::string Expected(const std::string& ext) {
    static const std::map<std::string, std::string> m = {
        {"jpg", "jpg"}, {"jpeg", "jpg"}, {"jpe", "jpg"}, {"png", "png"}, {"gif", "gif"}, {"bmp", "bmp"}, {"pdf", "pdf"},
        {"zip", "zip"}, {"docx", "zip"}, {"xlsx", "zip"}, {"pptx", "zip"}, {"docm", "zip"}, {"xlsm", "zip"}, {"odt", "zip"}, {"ods", "zip"},
        {"odp", "zip"}, {"epub", "zip"}, {"jar", "zip"}, {"apk", "zip"}, {"7z", "7z"}, {"rar", "rar"},
        {"doc", "doc"}, {"xls", "doc"}, {"ppt", "doc"}, {"msg", "doc"}, {"vsd", "doc"},
        {"mp4", "mp4"}, {"mov", "mp4"}, {"m4a", "mp4"}, {"m4v", "mp4"}, {"3gp", "mp4"}, {"heic", "mp4"}, {"avif", "mp4"},
        {"sqlite", "sqlite"}, {"db", "sqlite"}, {"exe", "exe"}, {"dll", "exe"}, {"sys", "exe"}, {"mp3", "mp3"},
        {"wav", "wav"}, {"avi", "wav"}, {"webp", "wav"}};
    auto it = m.find(ext);
    return it == m.end() ? "" : it->second;
}
// PNG: CRC каждого блока.
inline bool PngCrc(carve::Src& s, uint64_t size) {
    uint64_t pos = 8;
    std::vector<uint8_t> b;
    while (pos + 12 <= size) {
        uint8_t h[8];
        if (!s.get(pos, h, 8)) return false;
        uint32_t len = carve::B32(h);
        if (pos + 12 + (uint64_t)len > size) return false;
        uint32_t crc = Crc32(0, h + 4, 4);
        uint64_t p = pos + 8, left = len;
        b.resize(65536);
        while (left) {
            size_t k = (size_t)std::min<uint64_t>(left, b.size());
            if (!s.get(p, b.data(), k)) return false;
            crc = Crc32(crc, b.data(), k);
            p += k;
            left -= k;
        }
        uint8_t c4[4];
        if (!s.get(p, c4, 4) || carve::B32(c4) != crc) return false;
        if (!memcmp(h + 4, "IEND", 4)) return true;
        pos = p + 4;
    }
    return false;
}
// ZIP: CRC32 каждого файла внутри (без сжатия и deflate; остальные способы, шифрованные и огромные — пропускаются).
// bad — какой файл внутри испорчен. Возвращает false, если нашёлся испорченный.
inline bool ZipCrc(carve::Src& s, uint64_t size, std::string& bad, int& checked) {
    uint64_t pos = 0;
    std::vector<uint8_t> data;
    checked = 0;
    for (int k = 0; k < 200000 && pos + 30 <= size; ++k) {
        uint8_t h[30];
        if (!s.get(pos, h, 30) || memcmp(h, "PK\x03\x04", 4)) break;   // дальше — центральный каталог
        uint16_t flags = carve::U16(h + 6), method = carve::U16(h + 8), nl = carve::U16(h + 26), xl = carve::U16(h + 28);
        uint32_t crc = carve::U32(h + 14);
        uint64_t cs = carve::U32(h + 18), us = carve::U32(h + 22);
        std::string name(nl, '\0');
        if (nl && !s.get(pos + 30, &name[0], nl)) return true;
        uint64_t dataPos = pos + 30 + nl + xl;
        if ((flags & 8) || cs == 0xFFFFFFFF || us == 0xFFFFFFFF) return true;   // размеры в дескрипторе после данных / ZIP64 — CRC не проверяем
        if (dataPos + cs > size) { bad = name; return false; }
        if (!(flags & 1) && (method == 0 || method == 8) && cs <= (64u << 20) && us <= (512u << 20)) {
            data.resize((size_t)cs);
            if (cs && !s.get(dataPos, data.data(), (size_t)cs)) return true;
            uint32_t got = 0;
            uint64_t outN = 0;
            bool ok = method == 0 ? (got = Crc32(0, data.data(), data.size()), outN = cs, true) : InflateCrc(data.data(), data.size(), us, got, outN);
            if (!ok || got != crc || outN != us) { bad = name; return false; }
            ++checked;
        }
        pos = dataPos + cs;
    }
    return true;
}
// PDF: startxref указывает на таблицу xref или поток с перекрёстными ссылками.
inline bool PdfXref(carve::Src& s, uint64_t size) {
    uint64_t from = size > 2048 ? size - 2048 : 0;
    std::string tail((size_t)(size - from), '\0');
    if (!s.get(from, (uint8_t*)&tail[0], tail.size())) return true;
    size_t k = tail.rfind("startxref");
    if (k == std::string::npos) return false;
    uint64_t x = strtoull(tail.c_str() + k + 9, nullptr, 10);
    if (!x || x >= size) return false;
    char b[24] = {0};
    if (!s.get(x, (uint8_t*)b, (size_t)std::min<uint64_t>(20, size - x))) return true;
    std::string t(b);
    return t.rfind("xref", 0) == 0 || t.find(" obj") != std::string::npos;
}
}  // namespace detail

// Проверить файл размером size (чтение — rd), name — имя файла (по расширению — ожидаемый формат).
inline Verdict File(const carve::Read& rd, uint64_t size, const std::string& name) {
    Verdict v;
    if (size < 16) return v;
    // разборщики читают несколько байт за концом (маркер конца JPEG — последние 2 байта): за концом файла — нули
    const uint64_t pad = 64;
    carve::Src s([&](uint64_t off, uint8_t* b, size_t n) {
        if (off >= size) { memset(b, 0, n); return true; }
        size_t in = (size_t)std::min<uint64_t>(n, size - off);
        if (!rd(off, b, in)) return false;
        if (in < n) memset(b + in, 0, n - in);
        return true;
    }, size + pad, 256u << 10);
    uint8_t head[64] = {0};
    if (!s.get(0, head, (size_t)std::min<uint64_t>(64, size))) return v;
    std::string want = detail::Expected(detail::LowerExt(name));
    const carve::Format* fm = nullptr;
    for (auto& f : carve::Formats()) {
        if (!want.empty() && want != f.ext) continue;
        if (!memcmp(head + f.sigOff, f.sig, f.sigLen)) { fm = &f; break; }
    }
    if (!fm) {
        if (want.empty()) return v;   // формат по расширению незнаком — не проверяем
        v.st = St::Damaged;
        v.note = "начало файла не похоже на " + carve::KindOf(want) + " — первый кластер, вероятно, уже занят другим файлом";
        return v;
    }
    carve::Layout L;
    L.start = 0;
    L.unit = size + 1;   // внутри одного файла «новых файлов на границах кластеров» не ищем
    L.count = 1;
    carve::Ctx c{s, L};
    carve::Hit h;
    uint64_t len = fm->len(c, 0, size + 8, h);
    if (!len || len > size) {
        v.st = St::Damaged;
        v.note = "структура нарушена — внутри чужие данные (файл был фрагментирован или перезаписан) или файл неполный";
        return v;
    }
    std::string ext = fm->ext;
    if (ext == "png" && !detail::PngCrc(s, size)) {
        v.st = St::Damaged;
        v.note = "контрольные суммы внутри PNG не совпадают — внутри чужие данные";
        return v;
    }
    if (ext == "zip") {
        std::string bad;
        int n = 0;
        if (!detail::ZipCrc(s, size, bad, n)) {
            v.st = St::Damaged;
            v.note = "контрольная сумма не совпадает у «" + bad + "» внутри архива — внутри чужие данные";
            return v;
        }
        v.st = St::Ok;
        v.note = n ? "структура и контрольные суммы в порядке" : "структура в порядке (контрольные суммы записаны после данных — не проверялись)";
        return v;
    }
    if (ext == "pdf" && !detail::PdfXref(s, size)) {
        v.st = St::Damaged;
        v.note = "ссылка на таблицу объектов PDF указывает не туда — внутри чужие данные";
        return v;
    }
    v.st = St::Ok;
    if (ext == "png") v.note = "структура и контрольные суммы в порядке";
    else if (ext == "jpg" || ext == "pdf") v.note = "структура в порядке";
    else v.note = "структура в порядке (контрольных сумм в этом формате нет — середина файла не проверяется)";
    return v;
}

}  // namespace verify
}  // namespace wr
