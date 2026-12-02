// Tests for the signature finder (src/core/carve.h). Build: g++ -std=c++17 -Wall -Wextra tests/test_carve.cpp -o t && ./t
// Minimal but structurally real files of every supported format are built in memory and placed on synthetic FAT32,
// exFAT and NTFS volumes (some in used clusters — must NOT be found), with garbage, truncated files and fake headers.
#include <cstdio>
#include <array>
#include <set>
#include <string>
#include "../src/core/carve.h"
using namespace wr;
using namespace wr::carve;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

using Bytes = std::vector<uint8_t>;
static void Add(Bytes& b, const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }
static void Add(Bytes& b, std::initializer_list<int> v) { for (int x : v) b.push_back((uint8_t)x); }
static void L16(Bytes& b, uint32_t v) { b.push_back((uint8_t)v); b.push_back((uint8_t)(v >> 8)); }
static void L32(Bytes& b, uint32_t v) { L16(b, v & 0xFFFF); L16(b, v >> 16); }
static void L64(Bytes& b, uint64_t v) { L32(b, (uint32_t)v); L32(b, (uint32_t)(v >> 32)); }
static void M16(Bytes& b, uint32_t v) { b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
static void M32(Bytes& b, uint32_t v) { M16(b, v >> 16); M16(b, v & 0xFFFF); }
static void P32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void P16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void P64(uint8_t* p, uint64_t v) { P32(p, (uint32_t)v); P32(p + 4, (uint32_t)(v >> 32)); }
static Bytes Rnd(size_t n, uint32_t seed) {   // noise without 0xFF (so it never forms JPEG markers)
    Bytes b(n);
    for (auto& x : b) { seed = seed * 1103515245u + 12345u; x = (uint8_t)((seed >> 16) % 0xFE); }
    return b;
}

// ---- file builders ----
static Bytes Jpeg(bool withEoi = true, bool exif = true) {
    Bytes b;
    Add(b, {0xFF, 0xD8});
    if (exif) {   // APP1: Exif, big-endian TIFF, IFD0 → ExifIFD → DateTimeOriginal
        Bytes t;
        Add(t, "MM");
        M16(t, 42);
        M32(t, 8);
        M16(t, 1);   // IFD0: 1 entry
        M16(t, 0x8769); M16(t, 4); M32(t, 1); M32(t, 26);
        M32(t, 0);
        M16(t, 1);   // Exif IFD at 26
        M16(t, 0x9003); M16(t, 2); M32(t, 20); M32(t, 44);
        M32(t, 0);
        Add(t, "2024:05:01 12:30:45");
        t.push_back(0);
        Bytes app;
        Add(app, std::string("Exif\0\0", 6));
        app.insert(app.end(), t.begin(), t.end());
        Add(b, {0xFF, 0xE1});
        M16(b, (uint32_t)app.size() + 2);
        b.insert(b.end(), app.begin(), app.end());
    }
    Add(b, {0xFF, 0xDB}); M16(b, 67); b.push_back(0); for (int i = 0; i < 64; ++i) b.push_back((uint8_t)(1 + i));
    Add(b, {0xFF, 0xC0}); M16(b, 11); Add(b, {8, 0, 16, 0, 16, 1, 1, 0x11, 0});
    Add(b, {0xFF, 0xC4}); M16(b, 20); b.push_back(0); for (int i = 0; i < 16; ++i) b.push_back(i == 0 ? 1 : 0); b.push_back(0);
    Add(b, {0xFF, 0xDA}); M16(b, 8); Add(b, {1, 1, 0, 0, 63, 0});
    Bytes data = Rnd(9000, 7);
    data[100] = 0xFF; data[101] = 0x00;    // stuffed byte
    data[3000] = 0xFF; data[3001] = 0xD3;  // restart marker
    data[5000] = 0xFF; data[5001] = 0xFF; data[5002] = 0x00;   // fill + stuffed
    b.insert(b.end(), data.begin(), data.end());
    if (withEoi) Add(b, {0xFF, 0xD9});
    return b;
}
static Bytes Png() {
    Bytes b;
    Add(b, std::string("\x89PNG\r\n\x1A\n", 8));
    M32(b, 13); Add(b, "IHDR"); M32(b, 16); M32(b, 16); Add(b, {8, 6, 0, 0, 0}); M32(b, 0x12345678);
    Bytes d = Rnd(3000, 3);
    M32(b, (uint32_t)d.size()); Add(b, "IDAT"); b.insert(b.end(), d.begin(), d.end()); M32(b, 1);
    M32(b, 0); Add(b, "IEND"); M32(b, 0xAE426082);
    return b;
}
static Bytes Gif() {
    Bytes b;
    Add(b, "GIF89a"); L16(b, 2); L16(b, 2); Add(b, {0x80, 0, 0}); Add(b, {0, 0, 0, 255, 255, 255});
    Add(b, {0x21, 0xF9, 4, 0, 0, 0, 0, 0});
    Add(b, {0x2C}); L16(b, 0); L16(b, 0); L16(b, 2); L16(b, 2); b.push_back(0);
    Add(b, {2, 3, 0x44, 0x01, 0x05, 0});
    Add(b, {0x3B});
    return b;
}
static Bytes Bmp() {
    Bytes b;
    Add(b, "BM"); L32(b, 54 + 16); L32(b, 0); L32(b, 54);
    L32(b, 40); L32(b, 2); L32(b, 2); L16(b, 1); L16(b, 24); L32(b, 0); L32(b, 16); L32(b, 2835); L32(b, 2835); L32(b, 0); L32(b, 0);
    Bytes px = Rnd(16, 5);
    b.insert(b.end(), px.begin(), px.end());
    return b;
}
static Bytes Pdf() {
    Bytes b;
    Add(b, "%PDF-1.4\n1 0 obj << /Type /Catalog /CreationDate (D:20230102030405+03'00') >> endobj\n");
    Bytes body = Rnd(6000, 11);
    b.insert(b.end(), body.begin(), body.end());
    Add(b, "\nstartxref\n123\n%%EOF\n");
    Add(b, "2 0 obj << >> endobj\nstartxref\n456\n%%EOF\r\n");   // incremental update
    return b;
}
static void ZipEntry(Bytes& b, Bytes& cd, const std::string& name, const Bytes& data, bool descriptor) {
    uint32_t off = (uint32_t)b.size();
    L32(b, 0x04034b50); L16(b, 20); L16(b, descriptor ? 8 : 0); L16(b, 0); L16(b, 0x6000); L16(b, (uint16_t)(((2022 - 1980) << 9) | (3 << 5) | 4));
    L32(b, 0); L32(b, descriptor ? 0 : (uint32_t)data.size()); L32(b, descriptor ? 0 : (uint32_t)data.size());
    L16(b, (uint16_t)name.size()); L16(b, 0); Add(b, name);
    b.insert(b.end(), data.begin(), data.end());
    if (descriptor) { L32(b, 0x08074b50); L32(b, 0); L32(b, (uint32_t)data.size()); L32(b, (uint32_t)data.size()); }
    L32(cd, 0x02014b50); L16(cd, 20); L16(cd, 20); L16(cd, descriptor ? 8 : 0); L16(cd, 0); L16(cd, 0); L16(cd, 0); L32(cd, 0);
    L32(cd, (uint32_t)data.size()); L32(cd, (uint32_t)data.size()); L16(cd, (uint16_t)name.size()); L16(cd, 0); L16(cd, 0); L16(cd, 0); L16(cd, 0); L32(cd, 0); L32(cd, off);
    Add(cd, name);
}
static Bytes Zip(const std::vector<std::pair<std::string, Bytes>>& files, bool descriptor = false, const std::string& comment = "") {
    Bytes b, cd;
    for (auto& f : files) ZipEntry(b, cd, f.first, f.second, descriptor);
    uint32_t cdOff = (uint32_t)b.size();
    b.insert(b.end(), cd.begin(), cd.end());
    L32(b, 0x06054b50); L16(b, 0); L16(b, 0); L16(b, (uint16_t)files.size()); L16(b, (uint16_t)files.size()); L32(b, (uint32_t)cd.size()); L32(b, cdOff);
    L16(b, (uint16_t)comment.size()); Add(b, comment);
    return b;
}
static Bytes Docx() { return Zip({{"[Content_Types].xml", Rnd(300, 1)}, {"_rels/.rels", Rnd(200, 2)}, {"word/document.xml", Rnd(5000, 3)}}); }
static Bytes SevenZ() {
    Bytes b;
    Add(b, std::string("7z\xBC\xAF\x27\x1C", 6)); Add(b, {0, 4}); L32(b, 0); L64(b, 1000); L64(b, 50); L32(b, 0);
    Bytes r = Rnd(1050, 9);
    b.insert(b.end(), r.begin(), r.end());
    return b;
}
static Bytes Rar5() {
    Bytes b;
    Add(b, std::string("Rar!\x1A\x07\x01\x00", 8));
    Add(b, {0, 0, 0, 0, 3, 1, 0, 0});              // main: size 3 (type 1, flags 0, archive flags 0)
    Add(b, {0, 0, 0, 0, 4, 2, 2, 0x96, 0x01});     // file: size 4 (type 2, flags 2=data, data size vint 150)
    Bytes d = Rnd(150, 4);
    b.insert(b.end(), d.begin(), d.end());
    Add(b, {0, 0, 0, 0, 3, 5, 0, 0});              // end of archive
    return b;
}
static Bytes Rar4() {
    Bytes b;
    Add(b, std::string("Rar!\x1A\x07\x00", 7));
    Add(b, {0, 0, 0x73, 0, 0}); L16(b, 13); Add(b, {0, 0, 0, 0, 0, 0});
    Add(b, {0, 0, 0x74, 0, 0x80}); L16(b, 32); L32(b, 400); for (int i = 0; i < 21; ++i) b.push_back(0);
    Bytes d = Rnd(400, 8);
    b.insert(b.end(), d.begin(), d.end());
    Add(b, {0, 0, 0x7B, 0, 0}); L16(b, 7);
    return b;
}
static Bytes Ole() {
    Bytes b(2560, 0);
    memcpy(b.data(), "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8);
    P16(&b[0x18], 0x3E); P16(&b[0x1A], 3); P16(&b[0x1C], 0xFFFE); P16(&b[0x1E], 9); P16(&b[0x20], 6);
    P32(&b[0x2C], 1); P32(&b[0x30], 1); P32(&b[0x3C], 0xFFFFFFFE); P32(&b[0x44], 0xFFFFFFFE);
    for (int i = 0; i < 109; ++i) P32(&b[0x4C + 4 * i], 0xFFFFFFFF);
    P32(&b[0x4C], 0);   // FAT in sector 0
    uint8_t* fat = &b[512];
    for (int i = 0; i < 128; ++i) P32(fat + 4 * i, 0xFFFFFFFF);
    P32(fat + 0, 0xFFFFFFFD); P32(fat + 4, 0xFFFFFFFE); P32(fat + 8, 3); P32(fat + 12, 0xFFFFFFFE);
    uint8_t* dir = &b[1024];
    std::u16string names[] = {u"Root Entry", u"WordDocument"};
    for (int e = 0; e < 2; ++e) {
        for (size_t i = 0; i < names[e].size(); ++i) P16(dir + e * 128 + 2 * i, (uint16_t)names[e][i]);
        P16(dir + e * 128 + 0x40, (uint16_t)((names[e].size() + 1) * 2));
        dir[e * 128 + 0x42] = e == 0 ? 5 : 2;
    }
    return b;
}
static Bytes Mp4(const char* brand = "isom", bool heic = false) {
    Bytes b;
    M32(b, 24); Add(b, "ftyp"); Add(b, brand); M32(b, 0); Add(b, brand); Add(b, "mp41");
    if (heic) { M32(b, 40); Add(b, "meta"); Bytes m = Rnd(32, 1); b.insert(b.end(), m.begin(), m.end()); }
    else { M32(b, 108); Add(b, "moov"); Bytes m = Rnd(100, 2); b.insert(b.end(), m.begin(), m.end()); }
    M32(b, 8); Add(b, "free");
    M32(b, 2008); Add(b, "mdat");
    Bytes d = Rnd(2000, 6);
    b.insert(b.end(), d.begin(), d.end());
    return b;
}
static Bytes Sqlite() {
    Bytes b(3 * 1024, 0);
    memcpy(b.data(), "SQLite format 3\0", 16);
    b[16] = 4; b[17] = 0; b[18] = 1; b[19] = 1; b[21] = 64; b[22] = 32; b[23] = 32;
    b[27] = 7; b[31] = 3; b[95] = 7;   // change counter 7 == version-valid-for 7; 3 pages
    return b;
}
static Bytes Wav() {
    Bytes b;
    Add(b, "RIFF"); L32(b, 4 + 24 + 8 + 400); Add(b, "WAVE");
    Add(b, "fmt "); L32(b, 16); L16(b, 1); L16(b, 1); L32(b, 8000); L32(b, 16000); L16(b, 2); L16(b, 16);
    Add(b, "data"); L32(b, 400);
    Bytes d = Rnd(400, 12);
    b.insert(b.end(), d.begin(), d.end());
    return b;
}

static Bytes Pe(bool dll = false) {   // PE32: 1 section (512 + 1024) + certificate table (200 bytes) after it
    Bytes b(1736, 0);
    b[0] = 'M'; b[1] = 'Z'; P32(&b[0x3C], 0x80);
    uint8_t* pe = &b[0x80];
    memcpy(pe, "PE\0\0", 4); P16(pe + 4, 0x14C); P16(pe + 6, 1); P16(pe + 20, 224); P16(pe + 22, dll ? 0x2102 : 0x102);
    uint8_t* opt = pe + 24;
    P16(opt, 0x10B); P32(opt + 32, 4096); P32(opt + 36, 512); P32(opt + 60, 512); P16(opt + 68, 2); P32(opt + 92, 16);
    P32(opt + 96 + 4 * 8, 1536); P32(opt + 96 + 4 * 8 + 4, 200);   // certificate table
    uint8_t* sec = opt + 224;
    memcpy(sec, ".text", 5); P32(sec + 16, 1024); P32(sec + 20, 512);
    for (size_t i = 512; i < b.size(); ++i) b[i] = (uint8_t)(i * 7 + 1);
    return b;
}
static Bytes Mp3() {   // ID3v2.3 (20 bytes) + 5 frames MPEG-1 Layer III 128 kbit/s 44.1 kHz (417 bytes each)
    Bytes b;
    Add(b, "ID3"); Add(b, {3, 0, 0, 0, 0, 0, 20});
    for (int i = 0; i < 20; ++i) b.push_back(0x41);
    for (int f = 0; f < 5; ++f) { Add(b, {0xFF, 0xFB, 0x90, 0x00}); Bytes d = Rnd(413, 30 + f); b.insert(b.end(), d.begin(), d.end()); }
    return b;
}


// ---- TIFF / RAW, PST, MKV, RTF builders ----
struct TiffW {   // writes little- or big-endian numbers into a fixed-size buffer
    Bytes b;
    bool le;
    TiffW(size_t n, bool l) : b(n, 0), le(l) {}
    void w16(size_t o, uint32_t v) { if (le) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); } else { b[o] = (uint8_t)(v >> 8); b[o + 1] = (uint8_t)v; } }
    void w32(size_t o, uint32_t v) { if (le) { w16(o, v & 0xFFFF); w16(o + 2, v >> 16); } else { w16(o, v >> 16); w16(o + 2, v & 0xFFFF); } }
    void entry(size_t o, uint16_t tag, uint16_t type, uint32_t cnt, uint32_t val) { w16(o, tag); w16(o + 2, type); w32(o + 4, cnt); w32(o + 8, val); }
    void str(size_t o, const std::string& t) { memcpy(&b[o], t.data(), t.size()); }
};
// magic 42 — TIFF; 0x4F52 — ORF; 0x55 — RW2. cr2: "CR\2" after the header; sub: a SubIFD whose raw strip is the end of the file.
static Bytes Tiff(bool le, uint16_t magic, const std::string& make, bool cr2, bool dng, bool sub) {
    size_t total = sub ? 26000 : 6000;
    TiffW t(total, le);
    t.str(0, le ? "II" : "MM");
    t.w16(2, magic);
    size_t ifd0 = cr2 ? 16 : 8;
    t.w32(4, (uint32_t)ifd0);
    if (cr2) { t.str(8, std::string("CR\x02\0", 4)); t.w32(12, 0); }
    std::vector<std::array<uint32_t, 4>> e = {{256, 3, 1, 100}, {257, 3, 1, 80}};
    if (!make.empty()) { t.str(400, make); e.push_back({271, 2, (uint32_t)make.size() + 1, 400}); }
    e.push_back({273, 4, 2, 480});
    e.push_back({279, 4, 2, 488});
    t.str(440, "2021:02:03 04:05:06");
    e.push_back({306, 2, 20, 440});
    if (sub) e.push_back({330, 4, 1, 600});
    e.push_back({34665, 4, 1, 520});
    if (dng) e.push_back({50706, 1, 4, 0x00000401});
    t.w16(ifd0, (uint32_t)e.size());
    for (size_t i = 0; i < e.size(); ++i) {
        size_t o = ifd0 + 2 + i * 12;
        t.entry(o, (uint16_t)e[i][0], (uint16_t)e[i][1], e[i][2], e[i][3]);
        if (e[i][1] == 3 && e[i][2] == 1) t.w16(o + 8, e[i][3]);   // SHORT values sit in the first two bytes
    }
    t.w32(ifd0 + 2 + e.size() * 12, 0);
    t.w32(480, 1000); t.w32(484, 4000); t.w32(488, 3000); t.w32(492, 2000);   // two strips
    t.w16(520, 1); t.entry(522, 36867, 2, 20, 560); t.w32(534, 0); t.str(560, "2023:07:08 09:10:11");
    if (sub) { t.w16(600, 2); t.entry(602, 273, 4, 1, 6000); t.entry(614, 279, 4, 1, 20000); t.w32(626, 0); }
    Bytes d = Rnd(total - 1000, 77);
    memcpy(&t.b[1000], d.data(), d.size());
    return t.b;
}
static Bytes Pst(bool unicode, bool ost, uint64_t size) {
    Bytes b((size_t)size, 0);
    memcpy(&b[0], "!BDN", 4);
    b[8] = 'S'; b[9] = ost ? 'O' : 'M';
    P16(&b[10], unicode ? 23 : 14);
    if (unicode) P64(&b[0xB8], size); else P32(&b[0xA8], (uint32_t)size);
    Bytes d = Rnd((size_t)size - 0x400, 55);
    memcpy(&b[0x400], d.data(), d.size());
    return b;
}
static Bytes Mkv(bool webm, bool unknownSize) {
    Bytes b;
    Add(b, {0x1A, 0x45, 0xDF, 0xA3});
    std::string doc = webm ? "webm" : "matroska";
    Bytes h;
    Add(h, {0x42, 0x86, 0x81, 0x01});
    Add(h, {0x42, 0x82, 0x80 | (int)doc.size()}); Add(h, doc);
    b.push_back((uint8_t)(0x80 | h.size()));
    b.insert(b.end(), h.begin(), h.end());
    Bytes seg;
    Add(seg, {0x11, 0x4D, 0x9B, 0x74, 0x10, 0x00, 0x01, 0x00}); { Bytes x = Rnd(256, 9); seg.insert(seg.end(), x.begin(), x.end()); }   // SeekHead 256
    Add(seg, {0x1F, 0x43, 0xB6, 0x75, 0x10, 0x00, 0x0F, 0xA0}); { Bytes x = Rnd(4000, 10); seg.insert(seg.end(), x.begin(), x.end()); }  // Cluster 4000
    Add(b, {0x18, 0x53, 0x80, 0x67});
    if (unknownSize) Add(b, {0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    else { b.push_back(0x01); for (int i = 6; i >= 0; --i) b.push_back((uint8_t)((uint64_t)seg.size() >> (8 * i))); }
    b.insert(b.end(), seg.begin(), seg.end());
    return b;
}
static Bytes Rtf(bool closed) {
    Bytes b;
    Add(b, "{\\rtf1\\ansi{\\fonttbl{\\f0 Arial;}}\\f0 Text \\{ not a group \\} {\\b bold}{\\*\\pict\\bin6 ");
    Add(b, {'}', '{', 0, '}', '\\', 1});   // binary data: braces and a zero must not count
    Add(b, "}\\par ");
    Bytes body;
    for (int i = 0; i < 300; ++i) Add(body, "{\\i line} plain text \\'e9 ");
    b.insert(b.end(), body.begin(), body.end());
    if (closed) Add(b, "}");
    return b;
}
// ---- volume helpers ----
struct Img {
    Bytes d;
    std::set<uint64_t> badSectors;
    explicit Img(size_t n) : d(n, 0) {}
    void put(uint64_t off, const Bytes& b) { memcpy(&d[off], b.data(), b.size()); }
    Read reader() {
        return [this](uint64_t off, uint8_t* buf, size_t len) {
            if (off + len > d.size()) return false;
            for (uint64_t s = off / 512; s * 512 < off + len; ++s) if (badSectors.count(s)) return false;
            memcpy(buf, &d[off], len);
            return true;
        };
    }
};
static const Hit* At(const Result& r, uint64_t off) {
    for (auto& h : r.hits) if (h.off == off) return &h;
    return nullptr;
}
static bool Same(const Img& im, const Hit* h, const Bytes& want) {
    return h && h->len == want.size() && !memcmp(&im.d[h->off], want.data(), want.size());
}

int main() {
    Bytes jpg = Jpeg(), png = Png(), gif = Gif(), bmp = Bmp(), pdf = Pdf(), docx = Docx(), z7 = SevenZ(), r5 = Rar5(), r4 = Rar4(), ole = Ole();
    Bytes mp4 = Mp4(), mov = Mp4("qt  "), heic = Mp4("heic", true), sql = Sqlite(), wav = Wav(), exe = Pe(), dll = Pe(true), mp3 = Mp3();
    Bytes plainZip = Zip({{"a.txt", Rnd(700, 21)}, {"b/c.bin", Rnd(900, 22)}}, true, "hello");
    Bytes odt = Zip({{"mimetype", Bytes{'a','p','p','l','i','c','a','t','i','o','n','/','v','n','d','.','o','a','s','i','s','.','o','p','e','n','d','o','c','u','m','e','n','t','.','t','e','x','t'}}, {"content.xml", Rnd(400, 5)}});
    Bytes xlsx = Zip({{"[Content_Types].xml", Rnd(100, 1)}, {"xl/workbook.xml", Rnd(300, 2)}});

    // --- 1. FAT32 volume, free-space mode: everything in free clusters is found exactly; used clusters are skipped
    {
        const uint32_t bps = 512, spc = 8, rsv = 32, nf = 2, fsz = 16, clusters = 1500;
        const uint64_t cs = bps * spc, dataOff = (rsv + nf * fsz) * bps;
        Img im((size_t)(dataOff + clusters * cs));
        uint8_t* bs = im.d.data();
        bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90; memcpy(bs + 3, "MSDOS5.0", 8);
        P16(bs + 0x0B, bps); bs[0x0D] = spc; P16(bs + 0x0E, rsv); bs[0x10] = nf; P32(bs + 0x20, (uint32_t)(im.d.size() / bps)); P32(bs + 0x24, fsz); P32(bs + 0x2C, 2);
        memcpy(bs + 0x52, "FAT32   ", 8);
        uint8_t* fat = &im.d[rsv * bps];
        auto used = [&](uint32_t c) { P32(fat + 4 * c, 0x0FFFFFFF); };
        auto cl = [&](uint32_t c) { return dataOff + (uint64_t)(c - 2) * cs; };
        used(0); used(1); used(2);   // root dir
        std::vector<std::pair<uint32_t, Bytes*>> files = {{10, &jpg}, {20, &png}, {25, &gif}, {27, &bmp}, {30, &pdf}, {40, &docx}, {50, &z7},
                                                         {60, &r5}, {65, &r4}, {70, &ole}, {80, &mp4}, {90, &mov}, {100, &heic}, {110, &sql}, {120, &wav},
                                                         {130, &plainZip}, {140, &odt}, {150, &xlsx}, {160, &exe}, {165, &dll}, {170, &mp3}};
        for (auto& f : files) im.put(cl(f.first), *f.second);
        // an existing (used) JPEG — must not be listed
        im.put(cl(300), jpg);
        for (uint32_t c = 300; c < 300 + (jpg.size() + cs - 1) / cs; ++c) used(c);
        // garbage and fake headers in free clusters
        for (uint32_t c = 400; c < 420; ++c) im.put(cl(c), Rnd(cs, c));
        im.put(cl(430), Bytes{0xFF, 0xD8, 0xFF, 0xE0, 0x00});   // JPEG header with nothing valid after it
        im.put(cl(431), Bytes{'B', 'M', 1, 2, 3, 4});            // fake BMP
        im.put(cl(432), Bytes{'P', 'K', 3, 4, 0xFF, 0xFF});      // fake ZIP
        Bytes trunc = Jpeg(false);                               // truncated JPEG followed by a PNG on the next cluster boundary
        im.put(cl(500), trunc);
        uint32_t nextC = 500 + (uint32_t)((trunc.size() + cs - 1) / cs);
        im.put(cl(nextC), png);

        Src s(im.reader(), im.d.size());
        Layout L = DetectLayout(s, true);
        CHECK(L.fs == "FAT32" && L.unit == cs && L.start == dataOff && L.count == clusters && L.usedKnown);
        CHECK(L.freeUnits == clusters - 1 - (jpg.size() + cs - 1) / cs);   // the root dir and the existing JPEG are used
        Result r = Scan(s, L);
        CHECK(r.ok);
        for (auto& f : files) CHECK(Same(im, At(r, cl(f.first)), *f.second));
        CHECK(!At(r, cl(300)));
        CHECK(!At(r, cl(430)) && !At(r, cl(431)) && !At(r, cl(432)));
        CHECK(!At(r, cl(500)) && Same(im, At(r, cl(nextC)), png));
        CHECK(r.hits.size() == files.size() + 1);
        const Hit* h = At(r, cl(10));
        CHECK(h && h->ext == "jpg" && h->mtime == CivilToFiletime(2024, 5, 1, 12, 30, 45) && h->name == "f0000001.jpg");
        h = At(r, cl(30)); CHECK(h && h->ext == "pdf" && h->mtime == CivilToFiletime(2023, 1, 2, 3, 4, 5));
        h = At(r, cl(40)); CHECK(h && h->ext == "docx" && h->mtime == CivilToFiletime(2022, 3, 4, 12, 0, 0));
        h = At(r, cl(70)); CHECK(h && h->ext == "doc" && h->len == 2560);
        h = At(r, cl(80)); CHECK(h && h->ext == "mp4");
        h = At(r, cl(90)); CHECK(h && h->ext == "mov");
        h = At(r, cl(100)); CHECK(h && h->ext == "heic");
        h = At(r, cl(110)); CHECK(h && h->ext == "sqlite" && h->len == 3072);
        h = At(r, cl(120)); CHECK(h && h->ext == "wav");
        h = At(r, cl(130)); CHECK(h && h->ext == "zip");
        h = At(r, cl(140)); CHECK(h && h->ext == "odt");
        h = At(r, cl(150)); CHECK(h && h->ext == "xlsx");
        h = At(r, cl(50)); CHECK(h && h->ext == "7z" && h->len == 32 + 1000 + 50);
        h = At(r, cl(160)); CHECK(h && h->ext == "exe" && h->len == 1736);
        h = At(r, cl(165)); CHECK(h && h->ext == "dll");
        h = At(r, cl(170)); CHECK(h && h->ext == "mp3" && h->len == 30 + 5 * 417);
        h = At(r, cl(60)); CHECK(h && h->ext == "rar");
        h = At(r, cl(65)); CHECK(h && h->ext == "rar");
        CHECK(r.st.byExt["jpg"] == 1 && r.st.byExt["png"] == 2);
        CHECK(r.st.rejected >= 4);

        // whole-volume mode finds the used JPEG too (and the boot area is not mistaken for a file)
        Layout W = DetectLayout(s, false);
        CHECK(!W.usedKnown && W.unit == 512 && W.start == 0);
        Result rw = Scan(s, W);
        CHECK(rw.ok && At(rw, cl(300)) && At(rw, cl(10)) && rw.hits.size() == files.size() + 2);

        // an unreadable header: that file is lost, the rest are found; errors are counted
        im.badSectors.insert(cl(20) / 512);
        Src s2(im.reader(), im.d.size());
        Result r2 = Scan(s2, DetectLayout(s2, true));
        CHECK(r2.ok && !At(r2, cl(20)) && At(r2, cl(25)) && r2.st.readErrors > 0);
        // an unreadable sector in the middle of PNG data that the finder does not need: still found (zeros on recovery)
        im.badSectors.clear();
        im.badSectors.insert(cl(20) / 512 + 2);
        Src s2b(im.reader(), im.d.size());
        Result r2b = Scan(s2b, DetectLayout(s2b, true));
        CHECK(r2b.ok && At(r2b, cl(20)) && At(r2b, cl(20))->len == png.size());
        // an unreadable sector where the JPEG end marker is searched: the JPEG is not listed (end unknown)
        im.badSectors.clear();
        im.badSectors.insert(cl(10) / 512 + 6);
        Src s2c(im.reader(), im.d.size());
        Result r2c = Scan(s2c, DetectLayout(s2c, true));
        CHECK(r2c.ok && !At(r2c, cl(10)) && At(r2c, cl(20)));
        im.badSectors.clear();

        // cancel and progress
        Src s3(im.reader(), im.d.size());
        std::vector<double> pr;
        Result r3 = Scan(s3, DetectLayout(s3, true), [&](double d) { pr.push_back(d); });
        CHECK(!pr.empty() && pr.back() == 1.0);
        Result r4c = Scan(s3, DetectLayout(s3, true), nullptr, [] { return true; });
        CHECK(!r4c.ok && r4c.error.find("Остановлено") != std::string::npos);
    }

    // --- 2. exFAT volume: allocation bitmap from the root directory
    {
        const uint64_t bps = 512, cs = 4096, heap = 64, clusters = 400, fatOff = 24;
        Img im((size_t)(heap * bps + clusters * cs));
        uint8_t* bs = im.d.data();
        memcpy(bs + 3, "EXFAT   ", 8);
        P32(bs + 0x50, (uint32_t)fatOff); P32(bs + 0x54, 8); P32(bs + 0x58, (uint32_t)heap); P32(bs + 0x5C, (uint32_t)clusters); P32(bs + 0x60, 4);
        bs[0x6C] = 9; bs[0x6D] = 3;
        auto cl = [&](uint64_t c) { return heap * bps + (c - 2) * cs; };
        uint8_t* fat = &im.d[fatOff * bps];
        P32(fat + 4 * 2, 0xFFFFFFFF); P32(fat + 4 * 4, 0xFFFFFFFF);
        uint8_t* root = &im.d[cl(4)];
        root[0] = 0x83;   // volume label entry
        root[32] = 0x81; P32(root + 32 + 20, 2); P64(root + 32 + 24, (clusters + 7) / 8);
        uint8_t* bm = &im.d[cl(2)];
        auto mark = [&](uint64_t c) { bm[(c - 2) >> 3] |= (uint8_t)(1 << ((c - 2) & 7)); };
        mark(2); mark(3); mark(4);
        im.put(cl(50), jpg);                                     // existing file
        for (uint64_t c = 50; c < 50 + (jpg.size() + cs - 1) / cs; ++c) mark(c);
        im.put(cl(100), pdf);                                    // deleted
        im.put(cl(200), docx);
        Src s(im.reader(), im.d.size());
        Layout L = DetectLayout(s, true);
        CHECK(L.fs == "exFAT" && L.usedKnown && L.unit == cs && L.start == heap * bps && L.count == clusters);
        Result r = Scan(s, L);
        CHECK(r.ok && r.hits.size() == 2 && Same(im, At(r, cl(100)), pdf) && Same(im, At(r, cl(200)), docx) && !At(r, cl(50)));
    }

    // --- 3. NTFS volume: free space from $Bitmap
    {
        const uint64_t cs = 4096, ncl = 128, rs = 1024;
        Img im((size_t)(ncl * cs));
        uint8_t* bs = im.d.data();
        memcpy(bs + 3, "NTFS    ", 8);
        P16(bs + 0x0B, 512); bs[0x0D] = 8; P64(bs + 0x28, ncl * 8); P64(bs + 0x30, 4); P64(bs + 0x38, 2); bs[0x40] = 0xF6;
        auto rec = [&](uint32_t num, uint64_t lcn, uint64_t len, uint64_t size) {   // record with a non-resident $DATA of one run
            uint8_t* r = &im.d[4 * cs + num * rs];
            memcpy(r, "FILE", 4); P16(r + 4, 0x30); P16(r + 6, 3); P16(r + 0x10, 1); P16(r + 0x14, 0x38); P16(r + 0x16, 1); P32(r + 0x1C, (uint32_t)rs); P32(r + 0x2C, num);
            uint8_t* a = r + 0x38;
            P32(a, 0x80); P32(a + 4, 0x48); a[8] = 1; P16(a + 0x20, 0x40); P64(a + 0x28, len * cs); P64(a + 0x30, size); P64(a + 0x38, size);
            a[0x40] = 0x11; a[0x41] = (uint8_t)len; a[0x42] = (uint8_t)lcn; a[0x43] = 0;
            P32(a + 0x48, 0xFFFFFFFF);
            P32(r + 0x18, 0x38 + 0x48 + 8);
            P16(r + 0x30, 1);   // update sequence number; the sector ends must hold it
            r[0x32] = r[510]; r[0x33] = r[511]; P16(r + 510, 1);
            r[0x34] = r[1022]; r[0x35] = r[1023]; P16(r + 1022, 1);
        };
        rec(0, 4, 2, 8 * rs);      // $MFT: clusters 4–5
        rec(6, 3, 1, ncl / 8);     // $Bitmap: cluster 3
        uint8_t* bm = &im.d[3 * cs];
        for (int c : {0, 1, 2, 3, 4, 5}) bm[c / 8] |= (uint8_t)(1 << (c % 8));
        im.put(40 * cs, png); bm[40 / 8] |= (uint8_t)(1 << (40 % 8));   // existing
        im.put(60 * cs, gif);                                           // deleted
        im.put(70 * cs, sql);
        Src s(im.reader(), im.d.size());
        Layout L = DetectLayout(s, true);
        CHECK(L.fs == "NTFS" && L.usedKnown && L.unit == cs && L.count == ncl && L.freeUnits == ncl - 7);
        Result r = Scan(s, L);
        CHECK(r.ok && r.hits.size() == 2 && Same(im, At(r, 60 * cs), gif) && Same(im, At(r, 70 * cs), sql) && !At(r, 40 * cs));
        // BitLocker: whole volume and a note
        memcpy(bs + 3, "-FVE-FS-", 8);
        Src sb(im.reader(), im.d.size());
        Layout B = DetectLayout(sb, true);
        CHECK(!B.usedKnown && B.note.find("BitLocker") != std::string::npos);
    }

    // --- 4. unknown file system → whole volume; small helpers
    {
        Img im(64 * 1024);
        im.put(8192, wav);
        im.put(16384 + 512, gif);   // not cluster aligned but sector aligned
        Src s(im.reader(), im.d.size());
        Layout L = DetectLayout(s, true);
        CHECK(!L.usedKnown && L.unit == 512 && L.note.find("не распознана") != std::string::npos);
        Result r = Scan(s, L);
        CHECK(r.ok && r.hits.size() == 2 && Same(im, At(r, 8192), wav) && Same(im, At(r, 16384 + 512), gif));
        CHECK(CivilToFiletime(1601, 1, 1, 0, 0, 0) == 0 && CivilToFiletime(2000, 1, 1, 0, 0, 0) == 125911584000000000ull);
        CHECK(KindOf("docx") == "Документ Word" && KindOf("xyz") == "xyz");
    }


    // --- new formats: TIFF / RAW photos, Outlook PST / OST, MKV / WebM, RTF (whole-volume mode on a blank image)
    {
        Bytes cr2 = Tiff(true, 42, "Canon", true, false, true), nef = Tiff(true, 42, "NIKON CORPORATION", false, false, true);
        Bytes arw = Tiff(true, 42, "SONY", false, false, false), dngF = Tiff(true, 42, "Leica", false, true, false), tifBe = Tiff(false, 42, "", false, false, false);
        Bytes orf = Tiff(true, 0x4F52, "OLYMPUS", false, false, false), rw2 = Tiff(true, 0x55, "Panasonic", false, false, false), pef = Tiff(true, 42, "PENTAX", false, false, false);
        Bytes pstU = Pst(true, false, 16384), ostA = Pst(false, true, 17 * 512), mkv = Mkv(false, false), webm = Mkv(true, false), mkvLive = Mkv(false, true);
        Bytes rtf = Rtf(true), rtfCut = Rtf(false);
        Img im(4u << 20);
        std::vector<std::pair<uint64_t, Bytes*>> put = {{0x10000, &cr2}, {0x20000, &nef}, {0x30000, &arw}, {0x40000, &dngF}, {0x50000, &tifBe}, {0x60000, &orf},
                                                       {0x70000, &rw2}, {0x80000, &pef}, {0x90000, &pstU}, {0xA0000, &ostA}, {0xB0000, &mkv}, {0xC0000, &webm},
                                                       {0xD0000, &mkvLive}, {0xE0000, &rtf}};
        for (auto& f : put) im.put(f.first, *f.second);
        im.put(0xF0000, rtfCut);                                                // no closing brace, then zeros — not listed
        Bytes badPst = Pst(true, false, 16384); P64(&badPst[0xB8], 16000);    // size not a multiple of 512 — not a PST
        im.put(0x100000, badPst);
        Bytes fakeTiff = {'I', 'I', '*', 0, 8, 0, 0, 0, 0xFF, 0xFF};           // IFD with 65535 entries — garbage
        im.put(0x120000, fakeTiff);
        Bytes fakeMkv = {0x1A, 0x45, 0xDF, 0xA3, 0x84, 0x42, 0x82, 0x81, 'x'}; // unknown DocType
        im.put(0x130000, fakeMkv);
        Src s(im.reader(), im.d.size());
        Layout W = DetectLayout(s, false);
        Result r = Scan(s, W);
        CHECK(r.ok);
        const char* want[] = {"cr2", "nef", "arw", "dng", "tif", "orf", "rw2", "pef", "pst", "ost", "mkv", "webm", "mkv", "rtf"};
        for (size_t i = 0; i < put.size(); ++i) {
            const Hit* h = At(r, put[i].first);
            CHECK(Same(im, h, *put[i].second));
            if (h && h->ext != want[i]) printf("  at %llx: ext %s, want %s\n", (unsigned long long)put[i].first, h->ext.c_str(), want[i]);
            CHECK(h && h->ext == want[i]);
        }
        const Hit* h = At(r, 0x10000);
        CHECK(h && h->mtime == CivilToFiletime(2023, 7, 8, 9, 10, 11) && h->kind == "Фото RAW Canon (CR2)");   // DateTimeOriginal wins over DateTime
        CHECK(!At(r, 0xF0000) && !At(r, 0x100000) && !At(r, 0x120000) && !At(r, 0x130000));
        CHECK(KindOf("pst") == "Почта Outlook (PST)" && KindOf("webm") == "Видео WebM" && KindOf("cr3") == "Фото RAW Canon (CR3)");
    }
    printf(fails ? "FAILED: %d\n" : "CARVE TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
