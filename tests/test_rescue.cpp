// Tests for the data-rescue copy core (src/core/rescue_copy.h). Build: g++ -std=c++17 -Wall -Wextra tests/test_rescue.cpp -o t && ./t
// The "source" is a buffer with artificial bad 512-byte sectors: a read fails if it touches a bad sector
// (as a real disk does), optionally only for the first N attempts (a sector that reads on a retry).
#include <cstdio>
#include <map>
#include <set>
#include "../src/core/rescue_copy.h"
#include "../src/core/rescue_guide.h"
using namespace wr;
using namespace wr::rescue;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

struct FakeDisk {
    std::vector<uint8_t> data;
    std::set<uint64_t> bad;                 // bad sector numbers (512 B)
    std::map<uint64_t, int> flaky;          // sector -> failures left before it reads
    std::set<uint64_t> hang;                // sectors whose read "hangs" (timeout)
    int calls = 0, cancelAfter = -1;
    uint64_t shrinkTo = UINT64_MAX;         // the file "becomes shorter" while being copied
    int read(uint64_t off, uint8_t* buf, size_t len, size_t& got, uint32_t& err) {
        ++calls;
        if (cancelAfter >= 0 && calls > cancelAfter) return kReadCancelled;
        uint64_t end = std::min<uint64_t>({off + len, (uint64_t)data.size(), shrinkTo});
        for (uint64_t s = off / 512; s * 512 < off + len; ++s) {
            if (hang.count(s)) { err = 258; return kReadTimeout; }
            if (bad.count(s)) { err = 23; return kReadError; }
            auto f = flaky.find(s);
            if (f != flaky.end() && f->second > 0) { f->second--; err = 1117; return kReadError; }
        }
        got = off < end ? (size_t)(end - off) : 0;
        if (got) memcpy(buf, data.data() + off, got);
        return kReadOk;
    }
};

static std::vector<uint8_t> Pattern(size_t n) {
    std::vector<uint8_t> v(n);
    uint32_t x = 12345;
    for (auto& b : v) { x = x * 1103515245u + 12345u; b = (uint8_t)(x >> 16); }
    return v;
}

struct Run {
    CopyResult r;
    std::vector<uint8_t> out;
};
static Run Copy(FakeDisk& d, Params p, uint64_t size = UINT64_MAX) {
    Run run;
    if (size == UINT64_MAX) size = d.data.size();
    std::vector<uint8_t> buf(p.block);
    ReadFn rd = [&](uint64_t o, uint8_t* b, size_t l, size_t& g, uint32_t& e) { return d.read(o, b, l, g, e); };
    WriteFn wr = [&](uint64_t o, const uint8_t* b, size_t l, uint32_t&) {
        if (o != run.out.size()) return false;   // writes must be sequential
        run.out.insert(run.out.end(), b, b + l);
        return true;
    };
    run.r = CopyStream(size, rd, wr, p, buf.data());
    return run;
}

int main() {
    Params p;   // 1 MB blocks, 4 KB minimum, 3 retries

    // --- 1. healthy file of an odd size: exact copy, SHA of the source, one read per block
    {
        FakeDisk d;
        d.data = Pattern(3 * 1048576 + 1234);
        Run x = Copy(d, p);
        CHECK(x.out == d.data);
        CHECK(!x.r.partial() && x.r.good == d.data.size() && x.r.badRanges.empty());
        CHECK(x.r.sha == Sha256::of(d.data.data(), d.data.size()));
        CHECK(d.calls == 4 && x.r.readErrors == 0);
    }
    // --- 2. empty file
    {
        FakeDisk d;
        Run x = Copy(d, p);
        CHECK(x.out.empty() && x.r.sha == Sha256::of("", 0) && !x.r.partial());
    }
    // --- 3. one bad sector: only its 4 KB block becomes zeros, everything else is read
    {
        FakeDisk d;
        d.data = Pattern(2 * 1048576);
        d.bad.insert(1048576 / 512 + 20);   // inside the 2nd MB, at offset 1 MB + 10240
        Run x = Copy(d, p);
        CHECK(x.out.size() == d.data.size());
        CHECK(x.r.badRanges.size() == 1 && x.r.badRanges[0].off == 1048576 + 8192 && x.r.badRanges[0].len == 4096);
        CHECK(x.r.bad == 4096 && x.r.good == d.data.size() - 4096);
        std::vector<uint8_t> exp = d.data;
        memset(exp.data() + 1048576 + 8192, 0, 4096);
        CHECK(x.out == exp);
        CHECK(x.r.sha == Sha256::of(exp.data(), exp.size()));   // SHA of the copy = what was read + zeros
        CHECK(x.r.lastErr == 23);
        // reads: 1 (1st MB) + 1 failed 1 MB + halving down to 4 KB (two halves per level) + 3 retries of the bad leaf
        CHECK(x.r.readErrors == 1 + 8 + 3);
        CHECK(d.calls < 30);
    }
    // --- 4. adjacent bad blocks are merged into one range; a bad region spanning a 1 MB boundary
    {
        FakeDisk d;
        d.data = Pattern(3 * 1048576);
        for (uint64_t s = (1048576 - 8192) / 512; s < (1048576 + 12288) / 512; ++s) d.bad.insert(s);
        Run x = Copy(d, p);
        CHECK(x.r.badRanges.size() == 1);
        CHECK(x.r.badRanges.size() == 1 && x.r.badRanges[0].off == 1048576 - 8192 && x.r.badRanges[0].len == 20480);
        CHECK(RangesTotal(x.r.badRanges) == x.r.bad && x.r.bad == 20480);
        CHECK(memcmp(x.out.data(), d.data.data(), 1048576 - 8192) == 0);
        CHECK(memcmp(x.out.data() + 1048576 + 12288, d.data.data() + 1048576 + 12288, 2 * 1048576 - 12288) == 0);
    }
    // --- 5. a sector that reads on the last retry: nothing is lost
    {
        FakeDisk d;
        d.data = Pattern(1048576);
        d.flaky[100] = 8 + 3;   // fails the big reads on the way down (1 MB … 8 KB, 8 levels) + the first 3 leaf attempts
        Run x = Copy(d, p);
        CHECK(x.out == d.data && !x.r.partial());
        CHECK(x.r.sha == Sha256::of(d.data.data(), d.data.size()));
        CHECK(x.r.readErrors == 11);
    }
    // --- 6. retries = 0: a flaky sector is given up after one attempt
    {
        FakeDisk d;
        d.data = Pattern(65536);
        d.flaky[3] = 100;
        Params q = p;
        q.retries = 0;
        Run x = Copy(d, q);
        CHECK(x.r.bad == 4096 && x.r.badRanges[0].off == 0);
    }
    // --- 7. a hanging (timed out) leaf is not retried
    {
        FakeDisk d;
        d.data = Pattern(1048576);
        d.hang.insert(16);   // offset 8192
        Run x = Copy(d, p);
        CHECK(x.r.bad == 4096 && x.r.badRanges[0].off == 8192);
        CHECK(x.r.readErrors == x.r.timeouts);   // every attempt that touched the sector timed out
        CHECK(x.r.timeouts == 9);                // 8 halving levels (1 MB … 8 KB) + 1 leaf attempt, no retries
    }
    // --- 8. file tail not multiple of 4 KB with a bad sector in it
    {
        FakeDisk d;
        d.data = Pattern(10000);
        d.bad.insert(19);   // offset 9728, inside the last 1808-byte tail
        Run x = Copy(d, p);
        CHECK(x.out.size() == 10000);
        CHECK(x.r.badRanges.size() == 1 && x.r.badRanges[0].off == 8192 && x.r.badRanges[0].len == 1808);
        CHECK(memcmp(x.out.data(), d.data.data(), 8192) == 0);
    }
    // --- 9. limit of bad data per file: the rest is not read
    {
        FakeDisk d;
        d.data = Pattern(4 * 1048576);
        for (uint64_t s = 0; s < 4 * 2048; s += 8) d.bad.insert(s);   // every 4 KB block is bad
        Params q = p;
        q.maxBadPerFile = 64 * 1024;
        q.retries = 0;
        Run x = Copy(d, q);
        CHECK(x.r.limitHit && x.r.bad == d.data.size() && x.r.good == 0);
        CHECK(x.r.badRanges.size() == 1 && x.r.badRanges[0].len == d.data.size());
        CHECK(d.calls < 120);   // reading stopped soon after 64 KB of bad data
        CHECK(x.out.size() == d.data.size());
    }
    // --- 10. cancel: stops at once, no SHA
    {
        FakeDisk d;
        d.data = Pattern(5 * 1048576);
        d.cancelAfter = 2;
        Run x = Copy(d, p);
        CHECK(x.r.cancelled && x.r.sha.empty() && x.out.size() == 2 * 1048576);
    }
    // --- 11. write failure stops the copy
    {
        FakeDisk d;
        d.data = Pattern(3 * 1048576);
        std::vector<uint8_t> buf(p.block);
        int n = 0;
        ReadFn rd = [&](uint64_t o, uint8_t* b, size_t l, size_t& g, uint32_t& e) { return d.read(o, b, l, g, e); };
        WriteFn wr = [&](uint64_t, const uint8_t*, size_t, uint32_t& e) { if (++n == 2) { e = 112; return false; } return true; };
        CopyResult r = CopyStream(d.data.size(), rd, wr, p, buf.data());
        CHECK(r.writeFailed && r.writeErr == 112 && r.sha.empty());
    }
    // --- 12. the file got shorter during the copy: missing tail is marked
    {
        FakeDisk d;
        d.data = Pattern(1048576 + 5000);
        d.shrinkTo = 1048576 + 1000;
        Run x = Copy(d, p);
        CHECK(x.r.shrunk && x.r.bad == 4000 && x.r.badRanges[0].off == 1048576 + 1000);
    }
    // --- 13. verification pass (HashStream) and progress callback
    {
        FakeDisk d;
        d.data = Pattern(2 * 1048576 + 7);
        std::vector<uint8_t> buf(p.block);
        std::vector<uint64_t> prog;
        ReadFn rd = [&](uint64_t o, uint8_t* b, size_t l, size_t& g, uint32_t& e) { return d.read(o, b, l, g, e); };
        WriteFn wr = [&](uint64_t, const uint8_t*, size_t, uint32_t&) { return true; };
        CopyResult r = CopyStream(d.data.size(), rd, wr, p, buf.data(), [&](uint64_t done) { prog.push_back(done); });
        CHECK(prog.size() == 3 && prog.back() == d.data.size());
        std::string h;
        uint32_t e = 0;
        CHECK(HashStream(d.data.size(), rd, p.block, buf.data(), h, e) == kReadOk && h == r.sha);
        d.bad.insert(5);
        CHECK(HashStream(d.data.size(), rd, p.block, buf.data(), h, e) == kReadError && e == 23);
        CHECK(HashStream(d.data.size() + 10, [&](uint64_t o, uint8_t* b, size_t l, size_t& g, uint32_t& er) { d.bad.clear(); return d.read(o, b, l, g, er); },
                         p.block, buf.data(), h, e) == kReadError);   // copy shorter than expected
    }
    // --- 14. range map and path helpers
    {
        std::vector<Range> v;
        AddRange(v, 0, 4096);
        AddRange(v, 4096, 4096);
        AddRange(v, 16384, 512);
        AddRange(v, 20000, 0);
        CHECK(v.size() == 2 && v[0].len == 8192 && RangesTotal(v) == 8704);
        CHECK(RangesText(v) == "0x0+8192, 0x4000+512");
        CHECK(JoinPath("D:\\", "a") == "D:\\a" && JoinPath("D:\\x", "a") == "D:\\x\\a" && JoinPath("", "a") == "a");
        CHECK(PathInside("D:\\Users", "d:\\users\\Ivan\\x"));
        CHECK(PathInside("D:\\Users\\", "D:\\Users"));
        CHECK(!PathInside("D:\\Users", "D:\\Users2"));
        CHECK(PathInside("D:\\", "D:\\Rescue"));
        CHECK(!PathInside("D:\\", "E:\\Rescue"));
        CHECK(LeafName("D:\\Users\\Ivan\\") == "Ivan" && LeafName("D:\\") == "D_drive" && LeafName("D:") == "D_drive");
        std::string sha = Sha256::of("abc", 3);
        std::string man = ManifestLine(sha, "Ivan\\Документы\\a.txt") + "\r\n";
        CHECK(ManifestLookup(man, "ivan\\Документы\\A.TXT") == sha);
    }
    // --- 15. big random-ish damage: copy = source with zeros exactly on the reported ranges
    {
        FakeDisk d;
        d.data = Pattern(6 * 1048576 + 333);
        uint32_t x = 7;
        for (int i = 0; i < 60; ++i) { x = x * 1103515245u + 12345u; d.bad.insert((x >> 8) % (d.data.size() / 512)); }
        Params q = p;
        q.retries = 1;
        Run r = Copy(d, q);
        std::vector<uint8_t> exp = d.data;
        for (auto& g : r.r.badRanges) memset(exp.data() + g.off, 0, (size_t)g.len);
        CHECK(r.out == exp);
        CHECK(r.r.good + r.r.bad == d.data.size());
        bool covered = true;   // every bad sector lies inside a reported range
        for (uint64_t s : d.bad) {
            bool in = false;
            for (auto& g : r.r.badRanges) if (s * 512 >= g.off && s * 512 < g.off + g.len) in = true;
            covered = covered && in;
        }
        CHECK(covered);
        CHECK(r.r.bad <= 60 * 4096);   // no more than one 4 KB block lost per bad sector
    }

    // ---- order of copying: important first ----
    {
        using rescue::RescuePriority;
        CHECK(RescuePriority("Users\\Ivan\\Documents\\Отчёт.DOCX") == 0);
        CHECK(RescuePriority("a\\mail.pst") == 0 && RescuePriority("pass.kdbx") == 0);
        CHECK(RescuePriority("Pictures\\IMG_0001.JPG") == 1 && RescuePriority("x.heic") == 1 && RescuePriority("x.CR2") == 1);
        CHECK(RescuePriority("Music\\song.mp3") == 2 && RescuePriority("noext") == 2 && RescuePriority("dir.v2\\noext") == 2);
        CHECK(RescuePriority("Videos\\clip.MP4") == 3 && RescuePriority("backup.iso") == 3);
        CHECK(RescuePriority("AppData\\x\\app.exe") == 4 && RescuePriority("y.dll") == 4);
        CHECK(rescue::IsDocOrPhoto("a.pdf") && rescue::IsDocOrPhoto("b.png") && !rescue::IsDocOrPhoto("c.mp4") && !rescue::IsDocOrPhoto("d.exe"));
    }
    // ===== the "What happened to the files?" guide: complete texts, known tools, no duplicates =====
    {
        int n = 0;
        const guide::Situation* g = guide::Situations(n);
        CHECK(n >= 6);
        std::set<std::string> titles;
        for (int i = 0; i < n; ++i) {
            CHECK(g[i].title && *g[i].title && g[i].what && strlen(g[i].what) > 80 && g[i].dont && strlen(g[i].dont) > 40);
            CHECK(guide::KnownAction(g[i].act1) && g[i].label1 && *g[i].label1);
            CHECK(!g[i].act2 || (guide::KnownAction(g[i].act2) && g[i].label2 && *g[i].label2 && strcmp(g[i].act1, g[i].act2)));
            CHECK(titles.insert(g[i].title).second);
        }
        CHECK(!guide::KnownAction("format") && !guide::KnownAction(nullptr));
    }
    printf(fails ? "FAILED: %d\n" : "RESCUE TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
