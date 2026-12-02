// Tests for the NTFS deleted-file finder (src/core/ntfs_mft.h). Build: g++ -std=c++17 -Wall -Wextra tests/test_ntfs.cpp -o t && ./t
// A small but real NTFS volume is built in memory (boot sector, fragmented $MFT, $Bitmap, folders) with deleted files of
// every kind; the full scan and the recovery (through the rescue copy core) are checked byte by byte.
#include <cstdio>
#include <set>
#include "../src/core/ntfs_mft.h"
using namespace wr;
using namespace wr::ntfs;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static const uint32_t CS = 4096, RS = 1024, NCL = 64;

static void P16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void P32(uint8_t* p, uint32_t v) { P16(p, (uint16_t)v); P16(p + 2, (uint16_t)(v >> 16)); }
static void P64(uint8_t* p, uint64_t v) { P32(p, (uint32_t)v); P32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t Ref(uint64_t rec, uint16_t seq) { return rec | ((uint64_t)seq << 48); }

// data runs: (length, lcn) with lcn < 0 = sparse
static std::vector<uint8_t> Runs(const std::vector<std::pair<uint64_t, int64_t>>& v) {
    std::vector<uint8_t> o;
    int64_t prev = 0;
    for (auto& r : v) {
        int lb = 1;
        while (lb < 8 && (r.first >> (8 * lb))) ++lb;
        if (r.second < 0) {
            o.push_back((uint8_t)lb);
            for (int k = 0; k < lb; ++k) o.push_back((uint8_t)(r.first >> (8 * k)));
            continue;
        }
        int64_t d = r.second - prev;
        int ob = 1;
        while (ob < 8 && !(d >= -(1ll << (8 * ob - 1)) && d < (1ll << (8 * ob - 1)))) ++ob;
        o.push_back((uint8_t)(lb | (ob << 4)));
        for (int k = 0; k < lb; ++k) o.push_back((uint8_t)(r.first >> (8 * k)));
        for (int k = 0; k < ob; ++k) o.push_back((uint8_t)((uint64_t)d >> (8 * k)));
        prev = r.second;
    }
    o.push_back(0);
    return o;
}

struct RB {   // MFT record builder
    std::vector<uint8_t> b;
    uint32_t off = 0x38;
    RB(uint32_t num, uint16_t seq, uint16_t flags, uint64_t baseRef = 0) : b(RS, 0) {
        memcpy(b.data(), "FILE", 4);
        P16(&b[4], 0x30);
        P16(&b[6], RS / 512 + 1);
        P16(&b[0x10], seq);
        P16(&b[0x12], 1);
        P16(&b[0x14], 0x38);
        P16(&b[0x16], flags);
        P32(&b[0x1C], RS);
        P64(&b[0x20], baseRef);
        P32(&b[0x2C], num);
    }
    void res(uint32_t type, const std::vector<uint8_t>& v, uint16_t flags = 0) {
        uint32_t len = (uint32_t)((0x18 + v.size() + 7) & ~(size_t)7);
        P32(&b[off], type);
        P32(&b[off + 4], len);
        P16(&b[off + 0x0A], 0x18);
        P16(&b[off + 0x0C], flags);
        P32(&b[off + 0x10], (uint32_t)v.size());
        P16(&b[off + 0x14], 0x18);
        if (!v.empty()) memcpy(&b[off + 0x18], v.data(), v.size());
        off += len;
    }
    void nonres(uint32_t type, uint64_t startVcn, const std::vector<uint8_t>& runs, uint64_t alloc, uint64_t size, uint64_t init, uint16_t flags = 0) {
        uint32_t len = (uint32_t)((0x40 + runs.size() + 7) & ~(size_t)7);
        P32(&b[off], type);
        P32(&b[off + 4], len);
        b[off + 8] = 1;
        P16(&b[off + 0x0A], 0x40);
        P16(&b[off + 0x0C], flags);
        P64(&b[off + 0x10], startVcn);
        P64(&b[off + 0x18], startVcn + (alloc ? alloc / CS - 1 : 0));
        P16(&b[off + 0x20], 0x40);
        P64(&b[off + 0x28], alloc);
        P64(&b[off + 0x30], size);
        P64(&b[off + 0x38], init);
        memcpy(&b[off + 0x40], runs.data(), runs.size());
        off += len;
    }
    void std(uint64_t ctime, uint64_t mtime, uint32_t attrs = 0x20) {
        std::vector<uint8_t> v(0x48, 0);
        P64(&v[0], ctime);
        P64(&v[8], mtime);
        P32(&v[0x20], attrs);
        res(0x10, v);
    }
    void name(uint64_t parentRef, const std::u16string& n, uint8_t ns = 1) {
        std::vector<uint8_t> v(0x42 + n.size() * 2, 0);
        P64(&v[0], parentRef);
        v[0x40] = (uint8_t)n.size();
        v[0x41] = ns;
        for (size_t i = 0; i < n.size(); ++i) P16(&v[0x42 + 2 * i], (uint16_t)n[i]);
        res(0x30, v);
    }
    std::vector<uint8_t> done(bool brokenFixup = false) {
        P32(&b[off], 0xFFFFFFFF);
        P32(&b[0x18], off + 8);
        const uint16_t usn = 7;
        P16(&b[0x30], usn);
        for (uint32_t i = 1; i <= RS / 512; ++i) {
            uint32_t pos = i * 512 - 2;
            b[0x30 + 2 * i] = b[pos];
            b[0x30 + 2 * i + 1] = b[pos + 1];
            P16(&b[pos], usn);
        }
        if (brokenFixup) P16(&b[RS - 2], 0x1234);
        return b;
    }
};

static uint8_t Pat(uint64_t cluster, size_t i) { return (uint8_t)(cluster * 37 + i * 11 + 1); }

struct Vol {
    std::vector<uint8_t> img;
    std::set<uint64_t> badClusters;   // reads touching these clusters fail
    int reads = 0;
    Vol() : img((size_t)NCL * CS, 0) {
        for (uint64_t c = 16; c < NCL; ++c)   // file data area: a recognisable pattern per cluster
            for (size_t i = 0; i < CS; ++i) img[c * CS + i] = Pat(c, i);
        uint8_t* bs = img.data();
        memcpy(bs + 3, "NTFS    ", 8);
        P16(bs + 0x0B, 512);
        bs[0x0D] = 8;
        P64(bs + 0x28, (uint64_t)NCL * 8);
        P64(bs + 0x30, 4);
        P64(bs + 0x38, 1);
        bs[0x40] = 0xF6;   // record = 2^10 = 1024 bytes
        P64(bs + 0x48, 0x1122334455667788ull);
    }
    void put(uint32_t num, const std::vector<uint8_t>& rec) {   // $MFT: vcn 0-3 → lcn 4-7, vcn 4-7 → lcn 12-15
        uint64_t off = (uint64_t)num * RS, vcn = off / CS;
        uint64_t lcn = vcn < 4 ? 4 + vcn : 12 + (vcn - 4);
        memcpy(&img[lcn * CS + off % CS], rec.data(), RS);
    }
    bool read(uint64_t off, uint8_t* buf, size_t len) {
        ++reads;
        if (off + len > img.size()) return false;
        for (uint64_t c = off / CS; c * CS < off + len; ++c) if (badClusters.count(c)) return false;
        memcpy(buf, &img[off], len);
        return true;
    }
};

static Vol Build() {
    Vol v;
    {   // 0: $MFT — fragmented in two runs
        RB r(0, 1, 1);
        r.std(1, 1, 6);
        r.name(Ref(5, 5), u"$MFT");
        r.nonres(0x80, 0, Runs({{4, 4}, {4, 12}}), 8 * CS, 32 * RS, 32 * RS);
        v.put(0, r.done());
    }
    {   // 5: root
        RB r(5, 5, 3);
        r.name(Ref(5, 5), u".");
        v.put(5, r.done());
    }
    {   // 6: $Bitmap (64 clusters → 8 bytes) at cluster 2
        RB r(6, 6, 1);
        r.name(Ref(5, 5), u"$Bitmap");
        r.nonres(0x80, 0, Runs({{1, 2}}), CS, 8, 8);
        v.put(6, r.done());
        uint8_t* bm = &v.img[2 * CS];
        std::set<int> used = {0, 1, 2, 4, 5, 6, 7, 12, 13, 14, 15, 33, 50};
        for (int c : used) bm[c / 8] |= (uint8_t)(1 << (c % 8));
    }
    {   RB r(16, 1, 3); r.name(Ref(5, 5), u"Docs"); v.put(16, r.done()); }
    {   // 17: deleted, resident data
        RB r(17, 2, 0);
        r.std(100, 200);
        r.name(Ref(16, 1), u"note.txt");
        std::string t = "Hello, deleted world!";
        r.res(0x80, std::vector<uint8_t>(t.begin(), t.end()));
        v.put(17, r.done());
    }
    {   // 18: deleted, contiguous, in the root; short DOS name first, the long one must win
        RB r(18, 2, 0);
        r.std(300, 132000000000000000ull);
        r.name(Ref(5, 5), u"PHOTO~1.JPG", 2);
        r.name(Ref(5, 5), u"photo.jpg", 1);
        r.nonres(0x80, 0, Runs({{3, 20}}), 3 * CS, 10000, 10000);
        v.put(18, r.done());
    }
    {   // 19: deleted, fragmented, Cyrillic name
        RB r(19, 2, 0);
        r.std(1, 2);
        r.name(Ref(16, 1), u"отчёт.docx");
        r.nonres(0x80, 0, Runs({{1, 24}, {2, 28}}), 3 * CS, 3 * CS, 3 * CS);
        v.put(19, r.done());
    }
    {   // 20: deleted, cluster 33 already reused (bitmap) → 50 %
        RB r(20, 2, 0);
        r.name(Ref(16, 1), u"over.doc");
        r.nonres(0x80, 0, Runs({{2, 32}}), 2 * CS, 2 * CS, 2 * CS);
        v.put(20, r.done());
    }
    {   RB r(21, 3, 2); r.name(Ref(16, 1), u"Old"); v.put(21, r.done()); }   // deleted folder (seq bumped to 3)
    {   // 22: deleted file in the deleted folder (parent ref still has seq 2)
        RB r(22, 2, 0);
        r.name(Ref(21, 2), u"inold.txt");
        r.res(0x80, {'o', 'l', 'd'});
        v.put(22, r.done());
    }
    {   // 23: parent record 27 is now a live FILE with another seq → folder unknown
        RB r(23, 2, 0);
        r.name(Ref(27, 3), u"orphan.txt");
        r.res(0x80, {'x'});
        v.put(23, r.done());
    }
    {   RB r(24, 2, 0); r.name(Ref(5, 5), u"comp.bin"); r.nonres(0x80, 0, Runs({{1, 40}}), CS, CS, CS, 0x0001); v.put(24, r.done()); }
    {   RB r(25, 2, 0); r.name(Ref(5, 5), u"enc.bin"); r.nonres(0x80, 0, Runs({{1, 41}}), CS, CS, CS, 0x4000); v.put(25, r.done()); }
    {   // 26: sparse middle cluster + initialized size shorter than the file
        RB r(26, 2, 0);
        r.name(Ref(5, 5), u"sparse.dat");
        r.nonres(0x80, 0, Runs({{1, 36}, {1, -1}, {1, 38}}), 3 * CS, 3 * CS, 2 * CS + 100, 0x8000);
        v.put(26, r.done());
    }
    {   RB r(27, 7, 1); r.name(Ref(5, 5), u"live.txt"); r.nonres(0x80, 0, Runs({{1, 50}}), CS, 10, 10); v.put(27, r.done()); }
    {   // 28: deleted, $DATA moved to extension record 29 ($ATTRIBUTE_LIST)
        RB r(28, 2, 0);
        r.std(5, 6);
        r.name(Ref(16, 1), u"big.iso");
        std::vector<uint8_t> al(0x20, 0);
        P32(&al[0], 0x80);
        P16(&al[4], 0x20);
        al[7] = 0x1A;
        P64(&al[0x10], Ref(29, 1));
        r.res(0x20, al);
        v.put(28, r.done());
    }
    {   RB r(29, 2, 0, Ref(28, 1)); r.nonres(0x80, 0, Runs({{2, 44}}), 2 * CS, 8000, 8000); v.put(29, r.done()); }
    {   RB r(30, 2, 0); r.name(Ref(5, 5), u"broken.txt"); r.res(0x80, {'b'}); v.put(30, r.done(true)); }   // torn write
    return v;   // 31: never used (zeros)
}

static const Found* Find(const ScanResult& r, const std::string& name) {
    for (auto& f : r.cat.found) if (f.name == name) return &f;
    return nullptr;
}

// recover through the rescue copy core

// ---- LZNT1 compressor for the tests (greedy longest match, the same bit split as the format) ----
static std::vector<uint8_t> Lznt1Pack(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out;
    for (size_t c0 = 0; c0 < in.size(); c0 += 4096) {
        size_t cl = std::min<size_t>(4096, in.size() - c0);
        const uint8_t* d = &in[c0];
        std::vector<uint8_t> body;
        size_t pos = 0;
        while (pos < cl) {
            size_t flagAt = body.size();
            body.push_back(0);
            for (int bit = 0; bit < 8 && pos < cl; ++bit) {
                int lg = 0;
                if (pos) for (size_t x = pos - 1; x >= 0x10; x >>= 1) ++lg;
                size_t maxDisp = std::min<size_t>(pos, (size_t)1 << (4 + lg)), maxLen = std::min<size_t>((0x0FFFu >> lg) + 3, cl - pos);
                size_t bestLen = 0, bestDisp = 0;
                for (size_t disp = 1; disp <= maxDisp; ++disp) {
                    size_t l = 0;
                    while (l < maxLen && d[pos + l] == d[pos + l - disp]) ++l;
                    if (l > bestLen) { bestLen = l; bestDisp = disp; }
                }
                if (bestLen >= 3) {
                    uint16_t t = (uint16_t)(((bestDisp - 1) << (12 - lg)) | (bestLen - 3));
                    body.push_back((uint8_t)t);
                    body.push_back((uint8_t)(t >> 8));
                    body[flagAt] |= (uint8_t)(1 << bit);
                    pos += bestLen;
                } else body.push_back(d[pos++]);
            }
        }
        if (body.size() >= cl) {   // does not compress — a raw chunk
            out.push_back((uint8_t)((cl - 1) & 0xFF));
            out.push_back((uint8_t)(0x30 | ((cl - 1) >> 8)));
            out.insert(out.end(), d, d + cl);
        } else {
            uint16_t h = (uint16_t)(0xB000 | (body.size() - 1));
            out.push_back((uint8_t)h);
            out.push_back((uint8_t)(h >> 8));
            out.insert(out.end(), body.begin(), body.end());
        }
    }
    out.push_back(0);
    out.push_back(0);
    return out;
}
static std::vector<uint8_t> Recover(Vol& v, const ScanResult& s, const Found& f, rescue::CopyResult* out = nullptr) {
    std::vector<uint8_t> data;
    if (f.resident) return f.data;
    auto vr = [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& err) -> int {
        if (!v.read(off, b, len)) { err = 23; return rescue::kReadError; }
        got = len;
        return rescue::kReadOk;
    };
    rescue::Params p;
    p.retries = 0;
    std::vector<uint8_t> buf(p.block + 65536);
    rescue::ReadFn rd = FileReader(f, s.boot, vr);
    rescue::WriteFn wr = [&](uint64_t, const uint8_t* b, size_t len, uint32_t&) { data.insert(data.end(), b, b + len); return true; };
    rescue::CopyResult r = rescue::CopyStream(f.size, rd, wr, p, buf.data());
    if (out) *out = r;
    return data;
}

static std::vector<uint8_t> Clusters(const Vol& v, std::vector<uint64_t> cl, size_t size) {
    std::vector<uint8_t> o;
    for (auto c : cl) o.insert(o.end(), v.img.begin() + (long)(c * CS), v.img.begin() + (long)((c + 1) * CS));
    o.resize(size);
    return o;
}

int main() {
    // --- 1. full scan of the synthetic volume
    Vol v = Build();
    VolRead vr = [&](uint64_t o, uint8_t* b, size_t l) { return v.read(o, b, l); };
    std::vector<double> prog;
    ScanResult s = ScanVolume(vr, [&](double d) { prog.push_back(d); });
    CHECK(s.ok);
    CHECK(s.boot.clusterSize == CS && s.boot.recordSize == RS && s.boot.totalClusters == NCL && s.boot.mftLcn == 4);
    CHECK(s.cat.st.records == 32 && s.cat.st.bad == 1 && s.cat.st.unread == 0);
    CHECK(s.cat.st.bitmapOk);
    CHECK(s.cat.found.size() == 10);
    CHECK(!prog.empty() && prog.back() == 1.0);
    CHECK(!Find(s, "live.txt") && !Find(s, "broken.txt") && !Find(s, "$MFT"));

    const Found* f = Find(s, "note.txt");
    CHECK(f && f->resident && f->state == State::Resident && f->chance == 100 && f->dir == "Docs" && f->ctime == 100 && f->mtime == 200);
    if (f) CHECK(std::string(f->data.begin(), f->data.end()) == "Hello, deleted world!" && f->path() == "Docs\\note.txt");

    f = Find(s, "photo.jpg");   // the Win32 name wins over PHOTO~1.JPG
    CHECK(f && f->dir == "" && f->state == State::Good && f->chance == 100 && f->clusters == 3 && f->size == 10000);
    CHECK(!Find(s, "PHOTO~1.JPG"));
    if (f) CHECK(Recover(v, s, *f) == Clusters(v, {20, 21, 22}, 10000));

    f = Find(s, "отчёт.docx");   // fragmented: clusters 24, 28, 29
    CHECK(f && f->path() == "Docs\\отчёт.docx" && f->state == State::Good && f->runs.size() == 2);
    if (f) CHECK(Recover(v, s, *f) == Clusters(v, {24, 28, 29}, 3 * CS));

    f = Find(s, "over.doc");
    CHECK(f && f->state == State::Partial && f->chance == 50 && f->clustersUsed == 1 && Recoverable(*f));
    if (f) CHECK(StateText(*f) == "частичный: перезаписано 50%");

    f = Find(s, "inold.txt");   // its folder was deleted too
    CHECK(f && f->dirKnown && f->dir == "Docs\\Old");

    f = Find(s, "orphan.txt");
    CHECK(f && !f->dirKnown && f->dir == "[папка неизвестна]");

    f = Find(s, "comp.bin");
    CHECK(f && f->state == State::Compressed && !Recoverable(*f));
    f = Find(s, "enc.bin");
    CHECK(f && f->state == State::Encrypted && !Recoverable(*f));

    f = Find(s, "sparse.dat");   // cluster 36, a sparse hole, then 100 initialised bytes of cluster 38
    CHECK(f && f->state == State::Good && f->clusters == 2 && f->initSize == 2 * CS + 100);
    if (f) {
        std::vector<uint8_t> exp = Clusters(v, {36}, CS);
        exp.resize(2 * CS, 0);
        for (size_t i = 0; i < 100; ++i) exp.push_back(Pat(38, i));
        exp.resize(3 * CS, 0);
        CHECK(Recover(v, s, *f) == exp);
    }

    f = Find(s, "big.iso");   // runs and size come from extension record 29
    CHECK(f && f->size == 8000 && f->runs.size() == 1 && f->state == State::Good && f->dir == "Docs");
    if (f) CHECK(Recover(v, s, *f) == Clusters(v, {44, 45}, 8000));

    // --- 2. unreadable data cluster during recovery: zeros + bad range, the rest is read
    {
        Vol w = Build();
        ScanResult s2 = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); });
        const Found* p = Find(s2, "photo.jpg");
        CHECK(p != nullptr);
        if (p) {
            w.badClusters.insert(21);
            rescue::CopyResult cr;
            std::vector<uint8_t> got = Recover(w, s2, *p, &cr);
            std::vector<uint8_t> exp = Clusters(w, {20, 21, 22}, 10000);
            memset(exp.data() + CS, 0, CS);
            CHECK(got == exp && cr.bad == CS && cr.badRanges.size() == 1 && cr.badRanges[0].off == CS);
        }
    }
    // --- 3. an unreadable part of $MFT: those records are counted, the scan goes on
    {
        Vol w = Build();
        w.badClusters.insert(13);   // MFT vcn 5 → records 20…23
        ScanResult s3 = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); });
        CHECK(s3.ok && s3.cat.st.unread == 4);
        CHECK(Find(s3, "photo.jpg") && Find(s3, "big.iso") && !Find(s3, "over.doc") && !Find(s3, "inold.txt"));
    }
    // --- 4. $Bitmap unreadable: chance unknown, files still listed and recoverable
    {
        Vol w = Build();
        w.badClusters.insert(2);
        ScanResult s4 = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); });
        CHECK(s4.ok && !s4.cat.st.bitmapOk);
        const Found* p = Find(s4, "photo.jpg");
        CHECK(p && p->state == State::Unknown && p->chance == -1 && Recoverable(*p));
        p = Find(s4, "note.txt");
        CHECK(p && p->state == State::Resident);
    }
    // --- 5. first MFT cluster unreadable → $MFTMirr is used for record 0
    {
        Vol w = Build();
        memcpy(&w.img[1 * CS], &w.img[4 * CS], CS);   // mirror at cluster 1
        w.badClusters.insert(4);                       // records 0…3 unreadable in place
        ScanResult s5 = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); });
        CHECK(s5.ok && s5.cat.st.unread == 4 && Find(s5, "photo.jpg"));
    }
    // --- 6. not NTFS / BitLocker / broken boot sector
    {
        Vol w = Build();
        memcpy(&w.img[3], "-FVE-FS-", 8);
        ScanResult a = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); });
        CHECK(!a.ok && a.error.find("BitLocker") != std::string::npos);
        memcpy(&w.img[3], "MSDOS5.0", 8);
        memcpy(&w.img[0x52], "FAT32   ", 8);
        a = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); });
        CHECK(!a.ok && a.error.find("FAT") != std::string::npos);
        Vol z = Build();
        z.img[0x0D] = 3;   // 3 sectors per cluster — invalid
        a = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return z.read(o, b, l); });
        CHECK(!a.ok && a.error.find("повреждён") != std::string::npos);
        Vol y = Build();
        y.badClusters.insert(0);
        a = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return y.read(o, b, l); });
        CHECK(!a.ok && a.error.find("загрузочный") != std::string::npos);
    }
    // --- 7. cancel
    {
        Vol w = Build();
        int n = 0;
        ScanResult c = ScanVolume([&](uint64_t o, uint8_t* b, size_t l) { return w.read(o, b, l); }, nullptr, [&] { return ++n > 0; });
        CHECK(!c.ok && c.error.find("Остановлено") != std::string::npos);
    }
    // --- 8. low-level pieces
    {
        std::vector<Run> r;
        std::vector<uint8_t> enc = Runs({{5, 1000}, {3, 200}, {2, -1}, {1, 70000}});
        CHECK(DecodeRuns(enc.data(), enc.size(), 0, r) && r.size() == 4);
        CHECK(r[1].lcn == 200 && r[1].vcn == 5 && r[2].sparse && r[2].vcn == 8 && r[3].lcn == 70000 && r[3].vcn == 10);
        uint8_t badRun[] = {0x91, 1, 0};   // offset size 9 — invalid
        std::vector<Run> rr;
        CHECK(!DecodeRuns(badRun, sizeof badRun, 0, rr));
        uint8_t u16[] = {0x3D, 0xD8, 0x00, 0xDE, 0x41, 0x00};   // U+1F600, 'A'
        CHECK(Utf16ToUtf8(u16, 3) == "\xF0\x9F\x98\x80" "A");
        RB b(40, 1, 0);
        std::vector<uint8_t> rec = b.done(true);
        Record x;
        CHECK(!ParseRecord(rec.data(), RS, 40, x));
        rec = RB(40, 1, 0).done();
        CHECK(!ParseRecord(rec.data(), RS, 41, x));   // record number mismatch → not trusted
        std::vector<uint8_t> boot(512, 0);
        CHECK(DetectFs(boot.data(), boot.size()) == FsKind::Unknown);
    }


    // --- LZNT1: a hand-made block, round trips, damaged data
    {
        const uint8_t blk[] = {0x05, 0xB0, 0x08, 'a', 'b', 'c', 0x06, 0x20, 0, 0};   // "abc" + (back 3, length 9)
        uint8_t out[64];
        size_t n = 0;
        CHECK(Lznt1(blk, sizeof blk, out, sizeof out, n) && n == 12 && !memcmp(out, "abcabcabcabc", 12));
        std::vector<uint8_t> text;
        for (int i = 0; i < 9000; ++i) { const char* w = i % 7 ? "файл восстановлен " : "WinRepair "; text.insert(text.end(), w, w + strlen(w)); }
        text.resize(40000 + 123);
        std::vector<uint8_t> rnd(9000);
        uint32_t sd = 9;
        for (auto& x : rnd) { sd = sd * 1103515245u + 12345u; x = (uint8_t)(sd >> 16); }
        for (auto* src : {&text, &rnd}) {
            std::vector<uint8_t> pk = Lznt1Pack(*src), un(src->size() + 4096);
            CHECK(Lznt1(pk.data(), pk.size(), un.data(), un.size(), n) && n == src->size() && !memcmp(un.data(), src->data(), n));
        }
        std::vector<uint8_t> pk = Lznt1Pack(text);
        CHECK(pk.size() < text.size() / 3);   // the text really compresses (back references far into the 4 KB block work)
        std::vector<uint8_t> un(text.size());
        std::vector<uint8_t> bad = pk;
        bad[1] = 0x40;                        // wrong signature
        CHECK(!Lznt1(bad.data(), bad.size(), un.data(), un.size(), n));
        bad = pk;
        bad[0] = 0xFF; bad[1] = 0xBF;         // block longer than the data
        CHECK(!Lznt1(bad.data(), bad.size(), un.data(), un.size(), n));
        const uint8_t far[] = {0x03, 0xB0, 0x01, 0x00, 0x10, 0, 0};    // reference before the block start
        CHECK(!Lznt1(far, sizeof far, un.data(), un.size(), n));
    }
    // --- a compressed NTFS stream: compressed, sparse (zeros), stored-as-is and compressed tail units
    {
        const uint64_t cs = 4096, U = 16, ub = U * cs;
        std::vector<uint8_t> orig;
        for (int i = 0; orig.size() < ub; ++i) { std::string w = "строка " + std::to_string(i % 50) + " текста; "; orig.insert(orig.end(), w.begin(), w.end()); }
        orig.resize(ub);                                  // unit 0: text
        orig.resize(2 * ub, 0);                           // unit 1: zeros (sparse)
        uint32_t sd = 3;
        for (uint64_t i = 0; i < ub; ++i) { sd = sd * 1103515245u + 12345u; orig.push_back((uint8_t)(sd >> 16)); }   // unit 2: noise, stored as is
        for (int i = 0; i < 5000; ++i) orig.push_back((uint8_t)("tail"[i % 4]));   // unit 3: short compressed tail
        std::vector<uint8_t> vol(1000 * cs, 0xEE);
        std::vector<Run> runs;
        auto put = [&](uint64_t lcn, const std::vector<uint8_t>& d) { memcpy(&vol[lcn * cs], d.data(), d.size()); };
        std::vector<uint8_t> u0(orig.begin(), orig.begin() + ub), u3(orig.begin() + 3 * ub, orig.end());
        std::vector<uint8_t> p0 = Lznt1Pack(u0), p3 = Lznt1Pack(u3);
        uint64_t k0 = (p0.size() + cs - 1) / cs, k3 = (p3.size() + cs - 1) / cs;
        CHECK(k0 < U && k3 < U);
        put(100, p0);
        put(200, std::vector<uint8_t>(orig.begin() + 2 * ub, orig.begin() + 3 * ub));
        put(300, p3);
        runs.push_back({0, 100, k0, false});
        runs.push_back({k0, 0, U - k0 + U, true});       // rest of unit 0 + all of unit 1
        runs.push_back({2 * U, 200, U, false});
        runs.push_back({3 * U, 300, k3, false});
        runs.push_back({3 * U + k3, 0, U - k3, true});
        Found f;
        f.name = "big.txt";
        f.compressed = true;
        f.compUnit = 4;
        f.size = f.initSize = orig.size();
        f.runs = runs;
        Boot bt;
        bt.clusterSize = (uint32_t)cs;
        bt.totalClusters = 1000;
        int reads = 0;
        std::set<uint64_t> badLcn;
        auto vr = [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& err) -> int {
            ++reads;
            for (uint64_t c = off / cs; c * cs < off + len; ++c) if (badLcn.count(c)) { err = 23; return rescue::kReadError; }
            memcpy(b, &vol[off], len);
            got = len;
            return rescue::kReadOk;
        };
        rescue::ReadFn rd = FileReader(f, bt, vr);
        std::vector<uint8_t> got(orig.size());
        for (uint64_t off = 0; off < orig.size(); off += 7777) {   // odd pieces: units are decoded once and kept
            size_t len = (size_t)std::min<uint64_t>(7777, orig.size() - off), g = 0;
            uint32_t e = 0;
            CHECK(rd(off, &got[off], len, g, e) == rescue::kReadOk && g == len);
        }
        CHECK(got == orig);
        CHECK(reads <= 8);                                // 3 units with data, one read per run piece
        // a damaged compressed unit: that unit fails, the others are fine
        badLcn.insert(100);
        rescue::ReadFn rd2 = FileReader(f, bt, vr);
        size_t g = 0;
        uint32_t e = 0;
        CHECK(rd2(10, got.data(), 100, g, e) == rescue::kReadError);
        CHECK(rd2(2 * ub + 5, got.data(), 1000, g, e) == rescue::kReadOk && !memcmp(got.data(), &orig[2 * ub + 5], 1000));
        badLcn.clear();
        vol[100 * cs + 1] = 0x00;                         // garbage instead of LZNT1 (someone else's data)
        rescue::ReadFn rd3 = FileReader(f, bt, vr);
        CHECK(rd3(0, got.data(), 100, g, e) == rescue::kReadError);
        // an incomplete map (a run missing) — an error, not silent zeros
        Found f2 = f;
        f2.runs.pop_back();
        rescue::ReadFn rd4 = FileReader(f2, bt, vr);
        CHECK(rd4(3 * ub, got.data(), 100, g, e) == rescue::kReadError);
        // a whole-stream copy through the copy core
        put(100, p0);
        Found f3 = f;
        std::vector<uint8_t> all;
        rescue::Params p;
        p.retries = 0;
        std::vector<uint8_t> buf(p.block + 65536);
        rescue::CopyResult cr = rescue::CopyStream(f3.size, FileReader(f3, bt, vr), [&](uint64_t, const uint8_t* b, size_t len, uint32_t&) { all.insert(all.end(), b, b + len); return true; }, p, buf.data(), nullptr);
        CHECK(!cr.partial() && all == orig);
    }
    // --- the catalog: a compressed file with the usual unit is assessed like any other; with 64 KB clusters — not supported
    {
        Record r;
        r.num = 40; r.seq = 2; r.hasName = true; r.name = "c.txt"; r.parentRef = Ref(5, 5);
        r.hasData = true; r.compressed = true; r.compUnit = 4; r.sizesKnown = true; r.size = r.initSize = 3 * 4096; r.allocSize = 16 * 4096;
        r.runs = {{0, 10, 2, false}, {2, 0, 14, true}};
        Catalog cat;
        cat.Add(r);
        std::vector<uint8_t> bm(8, 0);
        bm[1] = 0x04;                                     // cluster 10 used, 11 free
        cat.Finish(bm, 64, 4096);
        CHECK(cat.found.size() == 1 && cat.found[0].state == State::Partial && cat.found[0].chance == 50 && cat.found[0].compUnit == 4 && Recoverable(cat.found[0]));
        CHECK(StateText(cat.found[0]) == "частичный (сжатый NTFS): перезаписано 50%");
        Catalog big;
        big.Add(r);
        big.Finish(std::vector<uint8_t>(8, 0), 64, 65536);
        CHECK(big.found.size() == 1 && big.found[0].state == State::Compressed && !Recoverable(big.found[0]));
    }
    // --- the state of a compressed file with a normal compression unit
    {
        Found f;
        f.compressed = true;
        f.compUnit = 4;
        f.state = State::Good;
        CHECK(StateText(f) == "высокий (сжатый NTFS — распакуется)");
    }
    printf(fails ? "FAILED: %d\n" : "NTFS TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
