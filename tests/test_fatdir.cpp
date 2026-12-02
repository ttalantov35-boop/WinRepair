// Tests for deleted-file search on FAT12/16/32 and exFAT by directory entries (src/core/fat_dir.h).
// Build: g++ -std=c++17 -Wall -Wextra tests/test_fatdir.cpp -o t && ./t
// Synthetic FAT16 (fixed root), FAT32 and exFAT volumes with real directory structures: long (LFN) Cyrillic names,
// 8.3 names, live and deleted folders, reused clusters, exFAT NoFatChain and a fragmented file with a FAT chain.
// Recovered contents are compared byte by byte (through ntfs::FileReader + rescue::CopyStream, like the program).
#include <cstdio>
#include <string>
#include "../src/core/fat_dir.h"
using namespace wr;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

using Bytes = std::vector<uint8_t>;
static void P16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void P32(uint8_t* p, uint32_t v) { P16(p, (uint16_t)v); P16(p + 2, (uint16_t)(v >> 16)); }
static void P64(uint8_t* p, uint64_t v) { P32(p, (uint32_t)v); P32(p + 4, (uint32_t)(v >> 32)); }
static uint8_t Pat(uint64_t c, size_t i) { return (uint8_t)(c * 31 + i * 7 + 3); }
static const uint16_t kDate = (uint16_t)(((2024 - 1980) << 9) | (5 << 5) | 17), kTime = (uint16_t)((10 << 11) | (20 << 5) | 15);

struct Img {
    Bytes d;
    explicit Img(size_t n) : d(n, 0) {}
    carve::Read reader() { return [this](uint64_t o, uint8_t* b, size_t l) { if (o + l > d.size()) return false; memcpy(b, &d[o], l); return true; }; }
};

// ---- FAT directory entries ----
struct Dir {
    Bytes b;
    void shortEnt(const char* n11, uint8_t attr, uint32_t cl, uint32_t size, bool del) {
        uint8_t e[32] = {0};
        memcpy(e, n11, 11);
        e[11] = attr;
        P16(e + 14, kTime); P16(e + 16, kDate); P16(e + 20, (uint16_t)(cl >> 16)); P16(e + 22, kTime); P16(e + 24, kDate); P16(e + 26, (uint16_t)cl); P32(e + 28, size);
        if (del) e[0] = 0xE5;
        b.insert(b.end(), e, e + 32);
    }
    void file(const std::u16string& lfn, const char* n11, uint8_t attr, uint32_t cl, uint32_t size, bool del) {
        uint8_t sum = 0;
        for (int i = 0; i < 11; ++i) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + (uint8_t)n11[i]);
        size_t parts = (lfn.size() + 12) / 13;
        for (size_t p = parts; p-- > 0;) {   // last part first
            uint8_t e[32] = {0};
            e[0] = (uint8_t)((p + 1) | (p + 1 == parts ? 0x40 : 0));
            e[11] = 0x0F;
            e[13] = sum;
            const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            for (int k = 0; k < 13; ++k) {
                size_t ci = p * 13 + k;
                uint16_t ch = ci < lfn.size() ? (uint16_t)lfn[ci] : ci == lfn.size() ? 0x0000 : 0xFFFF;
                P16(e + pos[k], ch);
            }
            if (del) e[0] = 0xE5;
            b.insert(b.end(), e, e + 32);
        }
        shortEnt(n11, attr, cl, size, del);
    }
};

static std::vector<uint8_t> Recover(Img& im, const ntfs::ScanResult& r, const ntfs::Found& f) {
    auto vr = [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t&) -> int {
        if (off + len > im.d.size()) return rescue::kReadError;
        memcpy(b, &im.d[off], len);
        got = len;
        return rescue::kReadOk;
    };
    rescue::Params p;
    std::vector<uint8_t> buf(p.block + 65536), out;
    rescue::WriteFn wr = [&](uint64_t, const uint8_t* b, size_t len, uint32_t&) { out.insert(out.end(), b, b + len); return true; };
    rescue::CopyStream(f.size, ntfs::FileReader(f, r.boot, vr), wr, p, buf.data());
    return out;
}
static const ntfs::Found* Find(const ntfs::ScanResult& r, const std::string& name) {
    for (auto& f : r.cat.found) if (f.name == name) return &f;
    return nullptr;
}

int main() {
    // ===== FAT32 =====
    {
        const uint32_t bps = 512, spc = 8, rsv = 32, nf = 2, fsz = 16, clusters = 1500;
        const uint64_t cs = bps * spc, data = (rsv + nf * fsz) * bps;
        Img im((size_t)(data + clusters * cs));
        uint8_t* bs = im.d.data();
        memcpy(bs + 3, "MSWIN4.1", 8);
        P16(bs + 0x0B, bps); bs[0x0D] = spc; P16(bs + 0x0E, rsv); bs[0x10] = nf; P32(bs + 0x20, (uint32_t)(im.d.size() / bps)); P32(bs + 0x24, fsz); P32(bs + 0x2C, 2);
        memcpy(bs + 0x52, "FAT32   ", 8);
        uint8_t* fat = &im.d[rsv * bps];
        auto cl = [&](uint64_t c) { return data + (c - 2) * cs; };
        auto end = [&](uint32_t c) { P32(fat + 4 * c, 0x0FFFFFFF); };
        end(0); end(1); end(2); end(3); end(41);
        for (uint64_t c = 10; c < 60; ++c) for (size_t i = 0; i < cs; ++i) im.d[cl(c) + i] = Pat(c, i);
        Dir root;
        root.shortEnt("FLASH      ", 0x08, 0, 0, false);   // volume label
        root.file(u"Документы", "DOKUME~1   ", 0x10, 3, 0, false);
        root.file(u"Отчёт за 2024 год.docx", "OTCHYO~1DOC", 0x20, 10, 9000, true);
        root.shortEnt("PHOTO   JPG", 0x20, 20, 5000, true);
        root.file(u"Старое", "STAROE     ", 0x10, 30, 0, true);
        root.file(u"over.bin", "OVER    BIN", 0x20, 40, 8192, true);
        root.shortEnt("KEEP    TXT", 0x20, 41, 100, false);
        root.shortEnt("BIG     BIN", 0x20, 0x10000 | 5, 100, true);   // first cluster beyond the volume → no map
        root.file(u"Занятая", "ZANYAT~1   ", 0x10, 41, 0, true);   // deleted folder whose cluster now holds KEEP.TXT
        memcpy(&im.d[cl(2)], root.b.data(), root.b.size());
        Dir docs;
        docs.shortEnt(".          ", 0x10, 3, 0, false);
        docs.shortEnt("..         ", 0x10, 0, 0, false);
        docs.file(u"смета.xlsx", "SMETA   XLS", 0x20, 50, 4096, true);
        memcpy(&im.d[cl(3)], docs.b.data(), docs.b.size());
        Dir old;   // deleted folder at cluster 30 (its clusters are free)
        old.shortEnt(".          ", 0x10, 30, 0, true);
        old.file(u"inner.txt", "INNER   TXT", 0x20, 31, 100, true);
        for (size_t i = 0; i < cs; ++i) im.d[cl(30) + i] = 0;
        memcpy(&im.d[cl(30)], old.b.data(), old.b.size());
        for (size_t i = 0; i < cs; ++i) im.d[cl(31) + i] = Pat(31, i);

        carve::Src s(im.reader(), im.d.size());
        ntfs::ScanResult r = fatdir::Scan(s);
        CHECK(r.ok && r.fs == "FAT32" && r.boot.clusterSize == cs);
        CHECK(r.cat.st.deletedDirs == 1);
        const ntfs::Found* f = Find(r, "Отчёт за 2024 год.docx");
        CHECK(f && f->dir == "" && f->size == 9000 && f->state == ntfs::State::Good && f->guessed && f->localTime && f->base == data);
        CHECK(f && f->mtime == fatdir::DosTime(kDate, kTime) && f->mtime == carve::CivilToFiletime(2024, 5, 17, 10, 20, 30));
        if (f) {
            Bytes exp;
            for (uint64_t c = 10; c < 13; ++c) for (size_t i = 0; i < cs; ++i) exp.push_back(Pat(c, i));
            exp.resize(9000);
            CHECK(Recover(im, r, *f) == exp);
            CHECK(ntfs::StateText(*f) == "высокий, если файл не был фрагментирован");
        }
        CHECK(Find(r, "_HOTO.JPG") && Find(r, "_HOTO.JPG")->state == ntfs::State::Good);
        f = Find(r, "смета.xlsx");
        CHECK(f && f->dir == "Документы");
        f = Find(r, "inner.txt");
        CHECK(f && f->dir == "Старое" && f->state == ntfs::State::Good);
        if (f) { Bytes exp; for (size_t i = 0; i < 100; ++i) exp.push_back(Pat(31, i)); CHECK(Recover(im, r, *f) == exp); }
        f = Find(r, "over.bin");
        CHECK(f && f->state == ntfs::State::Partial && f->chance == 50);
        f = Find(r, "BIG.BIN");
        CHECK(!f);   // name of a deleted entry is never "BIG.BIN" (first letter lost)…
        f = Find(r, "_IG.BIN");
        CHECK(f && f->state == ntfs::State::NoMap && !ntfs::Recoverable(*f));
        CHECK(!Find(r, "KEEP.TXT") && !Find(r, "Документы") && !Find(r, "FLASH"));
        CHECK(r.cat.found.size() == 6);
    }
    // ===== FAT16 with a fixed root directory =====
    {
        const uint32_t bps = 512, spc = 4, rsv = 1, nf = 2, rootEnt = 512, clusters = 4500;
        const uint32_t fsz = (clusters + 2) * 2 / bps + 1;
        const uint64_t cs = bps * spc, rootOff = (rsv + nf * fsz) * bps, data = rootOff + rootEnt * 32;
        Img im((size_t)(data + clusters * cs));
        uint8_t* bs = im.d.data();
        memcpy(bs + 3, "MSDOS5.0", 8);
        P16(bs + 0x0B, bps); bs[0x0D] = spc; P16(bs + 0x0E, rsv); bs[0x10] = nf; P16(bs + 0x11, rootEnt); P32(bs + 0x20, (uint32_t)(im.d.size() / bps)); P16(bs + 0x16, (uint16_t)fsz);
        memcpy(bs + 0x36, "FAT16   ", 8);
        uint8_t* fat = &im.d[rsv * bps];
        P16(fat, 0xFFF8); P16(fat + 2, 0xFFFF);
        for (size_t i = 0; i < 3 * cs; ++i) im.d[data + 98 * cs + i] = Pat(100 + i / cs, i % cs);   // clusters 100–102
        Dir root;
        root.file(u"Длинное имя файла с фото.jpg", "DLINNO~1JPG", 0x20, 100, 5000, true);
        memcpy(&im.d[rootOff], root.b.data(), root.b.size());
        carve::Src s(im.reader(), im.d.size());
        ntfs::ScanResult r = fatdir::Scan(s);
        CHECK(r.ok && r.fs == "FAT16" && r.cat.found.size() == 1);
        const ntfs::Found* f = Find(r, "Длинное имя файла с фото.jpg");
        CHECK(f && f->state == ntfs::State::Good);
        if (f) { Bytes exp; for (size_t i = 0; i < 5000; ++i) exp.push_back(Pat(100 + i / cs, i % cs)); CHECK(Recover(im, r, *f) == exp); }
    }
    // ===== exFAT =====
    {
        const uint64_t bps = 512, cs = 4096, heap = 64, clusters = 400, fatOff = 24;
        Img im((size_t)(heap * bps + clusters * cs));
        uint8_t* bs = im.d.data();
        memcpy(bs + 3, "EXFAT   ", 8);
        P32(bs + 0x50, (uint32_t)fatOff); P32(bs + 0x54, 8); P32(bs + 0x58, (uint32_t)heap); P32(bs + 0x5C, (uint32_t)clusters); P32(bs + 0x60, 4);
        bs[0x6C] = 9; bs[0x6D] = 3;
        auto cl = [&](uint64_t c) { return heap * bps + (c - 2) * cs; };
        uint8_t* fat = &im.d[fatOff * bps];
        uint8_t* bm = &im.d[cl(2)];
        auto mark = [&](uint64_t c) { bm[(c - 2) >> 3] |= (uint8_t)(1 << ((c - 2) & 7)); };
        P32(fat + 4 * 2, 0xFFFFFFFF); P32(fat + 4 * 4, 0xFFFFFFFF);
        mark(2); mark(4); mark(6);
        for (uint64_t c = 20; c < 60; ++c) for (size_t i = 0; i < cs; ++i) im.d[cl(c) + i] = Pat(c, i);
        // fragmented deleted file: chain 30 → 35 → 36 (exFAT keeps the FAT chain after deletion)
        P32(fat + 4 * 30, 35); P32(fat + 4 * 35, 36); P32(fat + 4 * 36, 0xFFFFFFFF);
        auto set = [&](Bytes& d, bool inUse, uint16_t attrs, const std::u16string& name, uint32_t first, uint64_t len, bool noChain) {
            uint8_t sec = (uint8_t)(1 + (name.size() + 14) / 15);
            uint8_t e[32] = {0};
            e[0] = inUse ? 0x85 : 0x05; e[1] = sec; P16(e + 4, attrs);
            uint32_t ts = (uint32_t)kDate << 16 | kTime;
            P32(e + 8, ts); P32(e + 12, ts);
            d.insert(d.end(), e, e + 32);
            uint8_t st[32] = {0};
            st[0] = inUse ? 0xC0 : 0x40; st[1] = (uint8_t)(1 | (noChain ? 2 : 0)); st[3] = (uint8_t)name.size();
            P64(st + 8, len); P32(st + 20, first); P64(st + 24, len);
            d.insert(d.end(), st, st + 32);
            for (size_t k = 0; k < name.size(); k += 15) {
                uint8_t ne[32] = {0};
                ne[0] = inUse ? 0xC1 : 0x41;
                for (size_t c = 0; c < 15 && k + c < name.size(); ++c) P16(ne + 2 + 2 * c, (uint16_t)name[k + c]);
                d.insert(d.end(), ne, ne + 32);
            }
            uint8_t* fe = &d[d.size() - (size_t)(sec + 1) * 32];   // set checksum (computed with the in-use bit)
            uint16_t sum = 0;
            for (size_t i = 0; i < (size_t)(sec + 1) * 32; ++i)
                if (i != 2 && i != 3) sum = (uint16_t)(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + (i % 32 == 0 ? (fe[i] | 0x80) : fe[i]));
            P16(fe + 2, sum);
        };
        Bytes root;
        { uint8_t e[32] = {0}; e[0] = 0x83; root.insert(root.end(), e, e + 32); }
        { uint8_t e[32] = {0}; e[0] = 0x81; P32(e + 20, 2); P64(e + 24, (clusters + 7) / 8); root.insert(root.end(), e, e + 32); }
        set(root, false, 0x20, u"фото отпуска.jpg", 20, 9000, true);
        set(root, false, 0x20, u"фрагменты.bin", 30, 3 * cs, false);
        set(root, true, 0x10, u"Папка", 6, cs, true);
        set(root, false, 0x10, u"Старое", 8, cs, true);
        set(root, true, 0x20, u"живой.txt", 50, 10, true);
        set(root, false, 0x20, u"мусор.bin", 21, 100, true);
        root[root.size() - 32 + 5] ^= 0x55;   // damaged name entry: checksum mismatch → skipped
        mark(50);
        memcpy(&im.d[cl(4)], root.data(), root.size());
        Bytes sub;
        set(sub, false, 0x20, u"внутри.txt", 40, 100, true);
        memcpy(&im.d[cl(6)], sub.data(), sub.size());
        Bytes old;
        set(old, true, 0x20, u"a.txt", 45, 50, true);   // entries of a deleted folder may still look "in use"
        memcpy(&im.d[cl(8)], old.data(), old.size());

        carve::Src s(im.reader(), im.d.size());
        ntfs::ScanResult r = fatdir::Scan(s);
        CHECK(r.ok && r.fs == "exFAT" && r.cat.st.deletedDirs == 1);
        const ntfs::Found* f = Find(r, "фото отпуска.jpg");
        CHECK(f && f->state == ntfs::State::Good && !f->guessed && f->dir == "");
        if (f) { Bytes exp; for (size_t i = 0; i < 9000; ++i) exp.push_back(Pat(20 + i / cs, i % cs)); CHECK(Recover(im, r, *f) == exp); CHECK(ntfs::StateText(*f) == "высокий"); }
        f = Find(r, "фрагменты.bin");
        CHECK(f && !f->guessed && f->runs.size() == 2);
        if (f) { Bytes exp; for (uint64_t c : {30, 35, 36}) for (size_t i = 0; i < cs; ++i) exp.push_back(Pat(c, i)); CHECK(Recover(im, r, *f) == exp); }
        f = Find(r, "внутри.txt");
        CHECK(f && f->dir == "Папка");
        f = Find(r, "a.txt");
        CHECK(f && f->dir == "Старое");
        CHECK(!Find(r, "живой.txt") && !Find(r, "Папка"));
        CHECK(!Find(r, "мусор.bin"));
        CHECK(r.cat.found.size() == 4);
    }
    // ===== not FAT =====
    {
        Img im(1 << 16);
        memcpy(&im.d[3], "NTFS    ", 8);
        carve::Src s(im.reader(), im.d.size());
        ntfs::ScanResult r = fatdir::Scan(s);
        CHECK(!r.ok && !r.error.empty());
        CHECK(fatdir::DosTime(0, 0) == 0);
    }
    printf(fails ? "FAILED: %d\n" : "FATDIR TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
