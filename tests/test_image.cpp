// Tests for the sector imaging core (src/core/disk_image.h).
// Build: g++ -std=c++17 -Wall -Wextra tests/test_image.cpp -o t && ./t
// A simulated failing disk: a large bad zone, scattered bad sectors, a "flaky" sector that reads on retry,
// a hanging (timeout) zone, stop and resume through the map text, a disconnected disk, a map from GNU ddrescue.
#include <cstdio>
#include <set>
#include "../src/core/disk_image.h"
#include "../src/core/part_table.h"
#include "../src/core/vhd_footer.h"
using namespace wr;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

struct Disk {
    std::vector<uint8_t> d;
    std::set<uint64_t> bad, hang;     // sector numbers (4 KiB)
    std::map<uint64_t, int> flaky;     // sector → failures before it reads
    int reads = 0, cancelAt = -1, lostAt = -1;
    std::vector<std::pair<uint64_t, size_t>> log;
    explicit Disk(size_t n) : d(n) { for (size_t i = 0; i < n; ++i) d[i] = (uint8_t)(i * 7 + i / 4096 * 13 + 1); }
    rescue::ReadFn reader() {
        return [this](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& err) -> int {
            ++reads;
            log.push_back({off, len});
            got = 0;
            if (cancelAt >= 0 && reads > cancelAt) return rescue::kReadCancelled;
            if (lostAt >= 0 && reads > lostAt) { err = 1167; return rescue::kReadError; }
            if (off >= d.size()) return rescue::kReadOk;
            if (len > d.size() - off) len = (size_t)(d.size() - off);
            for (uint64_t s = off / 4096; s * 4096 < off + len; ++s) {
                if (hang.count(s)) { err = 0x102; return rescue::kReadTimeout; }
                if (bad.count(s)) { err = 23; return rescue::kReadError; }
                auto f = flaky.find(s);
                if (f != flaky.end() && f->second > 0) { --f->second; err = 23; return rescue::kReadError; }
            }
            memcpy(b, &d[off], len);
            got = len;
            return rescue::kReadOk;
        };
    }
};
struct Image {
    std::vector<uint8_t> d;
    int writes = 0;
    dimg::WriteAtFn writer() {
        return [this](uint64_t off, const uint8_t* b, size_t len, uint32_t&) {
            ++writes;
            if (off + len > d.size()) d.resize((size_t)(off + len), 0xEE);   // a gap would show up as 0xEE
            memcpy(&d[off], b, len);
            return true;
        };
    }
};

// Expected image: data where readable, zeros where the sector is bad.
static bool Matches(const Disk& k, const Image& im, const std::set<uint64_t>& badSet) {
    if (im.d.size() != k.d.size()) { printf("size %zu vs %zu\n", im.d.size(), k.d.size()); return false; }
    for (size_t i = 0; i < k.d.size(); ++i) {
        uint8_t want = badSet.count(i / 4096) ? 0 : k.d[i];
        if (im.d[i] != want) { printf("byte %zu: %d vs %d\n", i, im.d[i], want); return false; }
    }
    return true;
}

int main() {
    const size_t N = (64u << 20) + 3 * 4096;   // not a multiple of the 1 MiB block
    std::vector<uint8_t> buf(1u << 20);
    // ===== full run =====
    {
        Disk k(N);
        for (uint64_t s = 3000; s < 3000 + 2048; ++s) k.bad.insert(s);   // 8 MiB bad zone
        k.bad.insert(100);
        k.bad.insert(9001);
        k.bad.insert(N / 4096 - 1);   // last sector
        k.hang.insert(12000);
        k.flaky[500] = 1;         // reads on the first retry
        Image im;
        dimg::Map m;
        m.init(N);
        dimg::Params p;
        p.retries = 2;
        int steps = 0;
        dimg::Result r = dimg::Run(k.reader(), im.writer(), m, p, buf.data(), [&](const dimg::Map&) { ++steps; });
        CHECK(!r.cancelled && !r.writeFailed && !r.deviceLost);
        CHECK(m.status == dimg::kDone && m.pos == N);
        std::set<uint64_t> expBad = k.bad;
        expBad.insert(k.hang.begin(), k.hang.end());
        CHECK(Matches(k, im, expBad));
        CHECK(m.total(dimg::kBad) == expBad.size() * 4096);
        CHECK(m.total(dimg::kUntried) == 0 && m.total(dimg::kNonScraped) == 0);
        CHECK(m.total(dimg::kDone) + m.total(dimg::kBad) == N);
        for (uint64_t s : expBad) CHECK(m.at(s * 4096) == dimg::kBad);
        CHECK(m.at(500 * 4096) == dimg::kDone && m.at(99 * 4096) == dimg::kDone);
        CHECK(r.timeouts >= 1 && r.readErrors > 0 && steps > 0);
        // skipping in pass 1 keeps the reads inside the bad zone low: the zone is 8 blocks, scraping is 2048×3 sectors
        int bigReadsInZone = 0;
        for (auto& e : k.log) if (e.second > 4096 && e.first >= 3000ull * 4096 && e.first < 5048ull * 4096) ++bigReadsInZone;
        CHECK(bigReadsInZone <= 8);
        // map text round trip
        std::string t = m.text("# Mapfile. Created by WinRepair\n# Source: test");
        dimg::Map m2;
        std::string err;
        std::vector<std::string> com;
        CHECK(m2.parse(t, err, &com));
        CHECK(m2.size() == N && m2.total(dimg::kBad) == m.total(dimg::kBad) && m2.areas() == m.areas() && m2.status == dimg::kDone);
        CHECK(com.size() >= 2 && com[1] == "# Source: test");
    }
    // ===== stop and resume (and no re-reading of what is done) =====
    {
        Disk k(N);
        for (uint64_t s = 7000; s < 7100; ++s) k.bad.insert(s);
        Image im;
        dimg::Map m;
        m.init(N);
        dimg::Params p;
        k.cancelAt = 20;
        dimg::Result r = dimg::Run(k.reader(), im.writer(), m, p, buf.data());
        CHECK(r.cancelled && m.status == dimg::kUntried && m.pass == 1 && m.pos == 20ull << 20);
        std::string t = m.text("# x");
        dimg::Map m2;
        std::string err;
        CHECK(m2.parse(t, err));
        k.cancelAt = -1;
        k.log.clear();
        r = dimg::Run(k.reader(), im.writer(), m2, p, buf.data());
        CHECK(!r.cancelled && m2.status == dimg::kDone);
        bool reread = false;
        for (auto& e : k.log) if (e.first < (20ull << 20)) reread = true;
        CHECK(!reread);
        CHECK(Matches(k, im, k.bad));
        // stop during scraping, resume
        Disk k2(N);
        for (uint64_t s = 7000; s < 7100; ++s) k2.bad.insert(s);
        Image im2;
        dimg::Map m3;
        m3.init(N);
        p.retries = 0;
        k2.cancelAt = 64 + 6 + 60;   // past pass 1, inside the scrape of the bad zone
        r = dimg::Run(k2.reader(), im2.writer(), m3, p, buf.data());
        CHECK(r.cancelled && (m3.status == dimg::kNonScraped || m3.status == dimg::kTrimming) && m3.total(dimg::kNonScraped) > 0);
        dimg::Map m4;
        CHECK(m4.parse(m3.text(""), err));
        k2.cancelAt = -1;
        r = dimg::Run(k2.reader(), im2.writer(), m4, p, buf.data());
        CHECK(!r.cancelled && m4.status == dimg::kDone && m4.total(dimg::kBad) == 100 * 4096);
        CHECK(Matches(k2, im2, k2.bad));
    }
    // ===== without scraping: '/' remains, a later run with scraping finishes =====
    {
        Disk k(N);
        k.bad.insert(4000);
        Image im;
        dimg::Map m;
        m.init(N);
        dimg::Params p;
        p.scrape = false;
        dimg::Run(k.reader(), im.writer(), m, p, buf.data());
        // pass 3 (edges) read every good sector of the failed 1 MiB block: only the bad sector itself is left
        CHECK(m.status == dimg::kNonScraped && m.total(dimg::kNonScraped) == 4096 && m.total(dimg::kBad) == 0);
        p.scrape = true;
        k.log.clear();
        dimg::Run(k.reader(), im.writer(), m, p, buf.data());
        CHECK(m.status == dimg::kDone && m.total(dimg::kBad) == 4096);
        for (auto& e : k.log) CHECK(e.second <= 4096);   // only sector reads
        CHECK(Matches(k, im, k.bad));
    }
    // ===== disconnected disk: stop without marking the rest as bad =====
    {
        Disk k(N);
        Image im;
        dimg::Map m;
        m.init(N);
        dimg::Params p;
        p.fatal = [](uint32_t e) { return e == 1167; };
        k.lostAt = 10;
        dimg::Result r = dimg::Run(k.reader(), im.writer(), m, p, buf.data());
        CHECK(r.deviceLost && r.lostErr == 1167 && m.total(dimg::kBad) == 0 && m.total(dimg::kNonScraped) == 0);
        CHECK(m.total(dimg::kDone) == 10ull << 20);
        k.lostAt = -1;
        r = dimg::Run(k.reader(), im.writer(), m, p, buf.data());
        CHECK(!r.deviceLost && m.status == dimg::kDone && Matches(k, im, {}));
    }
    // ===== map parsing =====
    {
        dimg::Map m;
        std::string err;
        const char* dd =
            "# Mapfile. Created by GNU ddrescue version 1.27\n"
            "# Command line: ddrescue /dev/sdb disk.img disk.map\n"
            "# current_pos  current_status  current_pass\n"
            "0x00200000     ?               1\n"
            "#      pos        size  status\n"
            "0x00000000  0x00100000  +\n"
            "0x00100000  0x00001000  *\n"
            "0x00101000  0x00000200  -\n"
            "0x00101200  0x000FEE00  ?\n";
        CHECK(m.parse(dd, err));
        CHECK(m.size() == 0x200000 && m.pos == 0x200000 && m.status == '?' && m.pass == 1);
        CHECK(m.at(0x100000) == dimg::kNonScraped && m.at(0x101000) == dimg::kBad && m.total(dimg::kUntried) == 0xFEE00);
        CHECK(!m.parse("hello\n", err) && !err.empty());
        CHECK(!m.parse("0x0 ? 1\n0x0 0x100 +\n0x200 0x100 +\n", err));   // gap
        CHECK(!m.parse("0x0 ? 1\n0x0 0x100 Z\n", err));
        CHECK(!m.parse("", err));
        // set/merge
        dimg::Map a;
        a.init(100);
        a.set(10, 10, dimg::kDone);
        a.set(20, 10, dimg::kDone);
        CHECK(a.areas() == 3 && a.total(dimg::kDone) == 20);
        a.set(15, 10, dimg::kBad);
        CHECK(a.areas() == 5 && a.total(dimg::kBad) == 10 && a.total(dimg::kDone) == 10 && a.total(dimg::kUntried) == 80);
        a.set(0, 1000, dimg::kDone);
        CHECK(a.areas() == 1 && a.total(dimg::kDone) == 100);
        uint64_t s, l;
        CHECK(!a.find(dimg::kUntried, 0, s, l) && a.find(dimg::kDone, 40, s, l) && s == 40 && l == 60);
    }
    // ===== only the used space (read domain) =====
    {
        Disk k(N);
        k.bad.insert(1000);                         // inside the domain
        k.bad.insert(9000);                         // outside: never read, so never seen as bad
        Image im;
        dimg::Map m;
        m.init(N);
        dimg::Params p;
        p.domain = {{0, 1u << 20}, {(3u << 20) + 4096, 5u << 20}, {16u << 20, 16u << 20}, {60u << 20, N + 4096}};   // incl. an empty and an overhanging area
        CHECK(dimg::DomainBytes(p, N) == (1u << 20) + (2u << 20) - 4096 + (N - (60u << 20)));
        dimg::Result r = dimg::Run(k.reader(), im.writer(), m, p, buf.data());
        CHECK(!r.cancelled && m.status == dimg::kDone);
        bool outside = false;
        for (auto& e : k.log) {
            bool in = false;
            for (auto& d : p.domain) if (e.first >= d.first && e.first + e.second <= std::min<uint64_t>(d.second, N)) in = true;
            if (!in) outside = true;
        }
        CHECK(!outside);
        CHECK(m.total(dimg::kBad) == 4096 && m.at(1000ull * 4096) == dimg::kBad && m.at(9000ull * 4096) == dimg::kUntried);
        CHECK(m.total(dimg::kDone) + m.total(dimg::kBad) == dimg::DomainBytes(p, N));
        for (auto& d : p.domain)
            for (uint64_t i = d.first; i < std::min<uint64_t>(d.second, N); i += 4093)
                CHECK(im.d[i] == (i / 4096 == 1000 ? 0 : k.d[i]));
        // resume with the whole disk: only the rest is read
        k.log.clear();
        dimg::Params all;
        dimg::Run(k.reader(), im.writer(), m, all, buf.data());
        CHECK(m.status == dimg::kDone && m.total(dimg::kUntried) == 0 && m.at(9000ull * 4096) == dimg::kBad);
        for (auto& e : k.log) CHECK(!(e.first < (1u << 20)));   // the first area was not read again
    }
    // ===== pass 2 runs from the end; pass 3 reads the edges of bad places, failing at most twice per place =====
    {
        Disk k(N);
        for (uint64_t s = 2000; s < 2300; ++s) k.bad.insert(s);   // ~1.2 MiB bad zone, starts inside a block
        k.bad.insert(9000);
        Image im;
        dimg::Map m;
        m.init(N);
        dimg::Params p;
        p.retries = 0;
        size_t mark2 = 0, mark3 = 0, mark4 = 0;
        auto step = [&](const dimg::Map& mm) {
            if (mm.status == dimg::kUntried && mm.pass == 2 && !mark2) mark2 = k.log.size();
            if (mm.status == dimg::kTrimming && !mark3) mark3 = k.log.size();
            if (mm.status == dimg::kNonScraped && !mark4) mark4 = k.log.size();
        };
        dimg::Result r = dimg::Run(k.reader(), im.writer(), m, p, buf.data(), step);
        CHECK(!r.cancelled && m.status == dimg::kDone && Matches(k, im, k.bad));
        CHECK(m.total(dimg::kBad) == 301 * 4096);
        CHECK(mark2 && mark3 > mark2 && mark4 >= mark3);
        // pass 2 (large reads between its start and pass 3) — strictly descending offsets
        bool desc = true;
        for (size_t i = mark2; i + 1 < mark3 && i + 1 < k.log.size(); ++i)
            if (k.log[i].second > 4096 && k.log[i + 1].second > 4096 && k.log[i + 1].first >= k.log[i].first) desc = false;
        CHECK(mark3 > mark2 + 1 && desc);
        // pass 3: sector reads only; failed reads at most 2 per bad place (the forward and the backward edge)
        int failed3 = 0;
        for (size_t i = mark3 > 0 ? mark3 - 1 : 0; i < (mark4 ? mark4 : k.log.size()); ++i) {
            auto& e = k.log[i];
            if (e.second > 4096) continue;
            bool bad = false;
            for (uint64_t s = e.first / 4096; s * 4096 < e.first + e.second; ++s) if (k.bad.count(s)) bad = true;
            if (bad) ++failed3;
        }
        CHECK(failed3 >= 2 && failed3 <= 2 * (int)m.list().size());
        // a map stopped in a FORWARD pass 2 (old program version) finishes correctly with the reverse pass
        std::string err;
        bool stopped2 = false;
        for (int at = 40; at < 200 && !stopped2; ++at) {
            Disk k2(N);
            for (uint64_t s = 2000; s < 2300; ++s) k2.bad.insert(s);
            k2.bad.insert(5000);
            k2.bad.insert(9000);   // several places skipped in pass 1 — pass 2 has more than one area
            Image im2;
            dimg::Map m2;
            m2.init(N);
            dimg::Params p1 = p;
            p1.reverse = false;
            k2.cancelAt = at;
            dimg::Run(k2.reader(), im2.writer(), m2, p1, buf.data());
            if (!(m2.status == dimg::kUntried && m2.pass == 2 && m2.pos > 0)) continue;
            stopped2 = true;
            k2.cancelAt = -1;
            dimg::Map m3;
            CHECK(m3.parse(m2.text("# x"), err));
            r = dimg::Run(k2.reader(), im2.writer(), m3, p, buf.data());
            CHECK(!r.cancelled && m3.status == dimg::kDone && m3.total(dimg::kUntried) == 0 && Matches(k2, im2, k2.bad));
        }
        CHECK(stopped2);
        // stop inside pass 3 and resume: the '*' status survives the map text
        std::set<uint64_t> bad3;
        for (uint64_t s = 2000; s < 2300; ++s) bad3.insert(s);
        bool stopped3 = false;
        for (int at = 60; at < 400 && !stopped3; at += 3) {
            Disk kk(N);
            kk.bad = bad3;
            Image ii;
            dimg::Map mm;
            mm.init(N);
            kk.cancelAt = at;
            dimg::Run(kk.reader(), ii.writer(), mm, p, buf.data());
            if (mm.status == dimg::kTrimming) {
                stopped3 = true;
                dimg::Map m6;
                CHECK(m6.parse(mm.text(""), err) && m6.status == dimg::kTrimming);
                kk.cancelAt = -1;
                r = dimg::Run(kk.reader(), ii.writer(), m6, p, buf.data());
                CHECK(!r.cancelled && m6.status == dimg::kDone && m6.total(dimg::kBad) == 300 * 4096 && Matches(kk, ii, kk.bad));
            }
        }
        CHECK(stopped3);
    }
    // ===== backward search with a read domain equals brute force =====
    {
        uint64_t seed = 12345;
        auto rnd = [&](uint64_t n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return (seed >> 33) % n; };
        for (int it = 0; it < 300; ++it) {
            const uint64_t S = 200;
            dimg::Map m;
            m.init(S);
            for (int j = 0; j < 12; ++j) { uint64_t a = rnd(S), l = 1 + rnd(30); m.set(a, l, "?+/-"[rnd(4)]); }
            dimg::Params p;
            uint64_t c = 0;
            int nd = (int)rnd(5);
            for (int j = 0; j < nd; ++j) { uint64_t a = c + rnd(40), b = a + rnd(40); p.domain.push_back({a, b}); c = b; }
            uint64_t before = rnd(S + 20);
            uint64_t s = 0, l = 0;
            bool got = dimg::FindInBack(m, p, dimg::kUntried, before, s, l);
            // brute force: last '?' byte below before inside the domain (or anywhere if no domain)
            int64_t last = -1;
            for (uint64_t x = 0; x < std::min(before, S); ++x) {
                bool in = p.domain.empty();
                for (auto& d : p.domain) if (x >= d.first && x < d.second) in = true;
                if (in && m.at(x) == dimg::kUntried) last = (int64_t)x;
            }
            bool ok = got == (last >= 0);
            if (got && ok) {
                ok = s + l == (uint64_t)last + 1 && l > 0;
                for (uint64_t x = s; x < s + l && ok; ++x) {
                    bool in = p.domain.empty();
                    for (auto& d : p.domain) if (x >= d.first && x < d.second) in = true;
                    if (!in || m.at(x) != dimg::kUntried) ok = false;
                }
            }
            if (!ok) { printf("FindInBack mismatch it=%d before=%llu got=%d s=%llu l=%llu last=%lld\n", it, (unsigned long long)before, got, (unsigned long long)s, (unsigned long long)l, (long long)last); ++fails; break; }
        }
    }
    // ===== VHD footer (mount an .img as a disk) =====
    {
        uint16_t c; uint8_t h, sp;
        vhd::Geometry(1ull << 30, c, h, sp);
        CHECK(c == 2080 && h == 16 && sp == 63);            // 1 GiB: same as qemu-img / Hyper-V
        vhd::Geometry(32ull << 20, c, h, sp);
        CHECK((uint64_t)c * h * sp <= (32ull << 20) / 512 && h >= 4 && h <= 16);
        vhd::Geometry(3ull << 40, c, h, sp);                // beyond CHS: capped
        CHECK(c == 65535 && h == 16 && sp == 255);
        uint8_t f[512], id[16];
        for (int i = 0; i < 16; ++i) id[i] = (uint8_t)(i * 17);
        const uint64_t sz = 512ull * 123457;
        vhd::MakeFooter(f, sz, id, 12345);
        CHECK(!memcmp(f, "conectix", 8) && f[60] == 0 && f[63] == 2);
        vhd::Info i = vhd::Parse(f, sz + 512);
        CHECK(i.ok && i.fixed && i.ours && i.size == sz);
        CHECK(!vhd::Parse(f, sz + 1024).ok);              // a footer of another size
        f[100] ^= 1;
        CHECK(!vhd::Parse(f, sz + 512).ok);               // checksum
        uint8_t z[512] = {0};
        CHECK(!vhd::Parse(z, 512).ok);
    }
    // ===== partition tables =====
    {
        auto P32 = [](uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); };
        auto P64 = [&](uint8_t* p, uint64_t v) { P32(p, (uint32_t)v); P32(p + 4, (uint32_t)(v >> 32)); };
        auto rdOf = [](const std::vector<uint8_t>& img) {
            return ptab::ReadFn([&img](uint64_t o, uint8_t* b, size_t l) { if (o + l > img.size()) return false; memcpy(b, &img[o], l); return true; });
        };
        // GPT, 512-byte sectors: EFI, MSR, basic data (named), and a partition past the end of a truncated image
        for (uint32_t ss : {512u, 4096u}) {
            std::vector<uint8_t> img(ss * 4096, 0);
            img[510] = 0x55; img[511] = 0xAA; img[446 + 4] = 0xEE; P32(&img[446 + 8], 1); P32(&img[446 + 12], 0xFFFFFFFF);
            uint8_t* h = &img[ss];
            memcpy(h, "EFI PART", 8);
            P64(h + 72, 2); P32(h + 80, 128); P32(h + 84, 128);
            const uint8_t efi[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
            const uint8_t bas[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
            uint8_t* e = &img[2 * ss];
            memcpy(e, efi, 16); e[16] = 1; P64(e + 32, 34); P64(e + 40, 233);
            e += 128;
            memcpy(e, bas, 16); e[16] = 2; P64(e + 32, 234); P64(e + 40, 2000);
            const char16_t* nm = u"Данные";
            for (int i = 0; nm[i]; ++i) { e[56 + 2 * i] = (uint8_t)nm[i]; e[57 + 2 * i] = (uint8_t)(nm[i] >> 8); }
            e += 128;
            memcpy(e, bas, 16); e[16] = 3; P64(e + 32, 3000); P64(e + 40, 9000);   // ends past the image
            ptab::Table t = ptab::Read(rdOf(img), img.size());
            CHECK(t.style == "GPT" && t.sector == ss && t.parts.size() == 3);
            if (t.parts.size() == 3) {
                CHECK(t.parts[0].type == "EFI" && t.parts[0].offset == 34ull * ss && t.parts[0].size == 200ull * ss);
                CHECK(t.parts[1].type == "Основной" && t.parts[1].name == "Данные" && t.parts[1].index == 2);
                CHECK(t.parts[2].offset == 3000ull * ss && t.parts[2].size == (4096ull - 3000) * ss);
            }
        }
        // MBR: two primaries + extended with two logical drives
        {
            std::vector<uint8_t> img(1u << 20, 0);
            img[510] = 0x55; img[511] = 0xAA;
            auto ent = [&](uint8_t* p, uint8_t type, uint32_t lba, uint32_t cnt) { p[4] = type; P32(p + 8, lba); P32(p + 12, cnt); };
            img[446] = 0x80;
            ent(&img[446], 0x07, 63, 100);
            ent(&img[462], 0x0C, 200, 100);
            ent(&img[478], 0x0F, 400, 1000);
            // EBR 1 at 400: logical at +10, next EBR at +300 (relative to the extended start)
            uint8_t* b = &img[400 * 512];
            b[510] = 0x55; b[511] = 0xAA;
            ent(b + 446, 0x07, 10, 50);
            ent(b + 462, 0x05, 300, 200);
            b = &img[700 * 512];
            b[510] = 0x55; b[511] = 0xAA;
            ent(b + 446, 0x0B, 5, 40);
            ptab::Table t = ptab::Read(rdOf(img), img.size());
            CHECK(t.style == "MBR" && t.parts.size() == 4);
            if (t.parts.size() == 4) {
                CHECK(t.parts[0].offset == 63ull * 512 && t.parts[0].type == "NTFS / exFAT");
                CHECK(t.parts[1].type == "FAT32" && t.parts[1].index == 2);
                CHECK(t.parts[2].offset == 410ull * 512 && t.parts[2].size == 50ull * 512 && t.parts[2].type.find("логический") != std::string::npos);
                CHECK(t.parts[3].offset == 705ull * 512 && t.parts[3].index == 4);
            }
            // EBR loop protection
            ent(&img[700 * 512 + 462], 0x05, 0, 10);
            CHECK(ptab::Read(rdOf(img), img.size()).parts.size() == 4);
        }
        // not a partition table: a FAT boot sector (boot code where the table would be) and garbage
        {
            std::vector<uint8_t> img(4096, 0x41);
            img[510] = 0x55; img[511] = 0xAA;
            CHECK(ptab::Read(rdOf(img), img.size()).parts.empty());
            std::vector<uint8_t> z(4096, 0);
            CHECK(ptab::Read(rdOf(z), z.size()).style.empty());
            std::vector<uint8_t> tiny(100, 0);
            CHECK(ptab::Read(rdOf(tiny), tiny.size()).parts.empty());
        }
    }
    printf(fails ? "FAILED: %d\n" : "IMAGE TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
