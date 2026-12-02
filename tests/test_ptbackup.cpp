// Tests for the partition table backup / restore (src/core/ptable_backup.h).
// Build: g++ -std=c++17 -Wall -Wextra tests/test_ptbackup.cpp -o t && ./t
#include <cstdio>
#include "../src/core/ptable_backup.h"
using namespace wr;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

struct Disk {
    std::vector<uint8_t> d;
    uint32_t ss;
    Disk(uint64_t size, uint32_t sector) : d((size_t)size, 0), ss(sector) {}
    ptab::ReadFn rd() {
        return [this](uint64_t off, uint8_t* b, size_t len) {
            if (off + len > d.size()) return false;   // the program's reader turns any read into whole-sector reads
            memcpy(b, &d[(size_t)off], len);
            return true;
        };
    }
    void put32(uint64_t o, uint32_t v) { for (int i = 0; i < 4; ++i) d[(size_t)o + i] = (uint8_t)(v >> (8 * i)); }
    void put64(uint64_t o, uint64_t v) { for (int i = 0; i < 8; ++i) d[(size_t)o + i] = (uint8_t)(v >> (8 * i)); }
    void restore(const ptbak::Backup& b) { for (auto& x : b.blocks) memcpy(&d[(size_t)x.off], x.data.data(), x.data.size()); }
    uint64_t lbas() const { return d.size() / ss; }
};

static const uint8_t kBasic[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
static const uint8_t kEfi[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};

// GPT: entries right after the header (LBA 2), backup entries before the last LBA.
static void MakeGpt(Disk& k, const std::vector<std::pair<uint64_t, uint64_t>>& parts) {   // first/last LBA
    uint32_t ss = k.ss, n = 128, esz = 128;
    uint64_t entSectors = (uint64_t)n * esz / ss + ((uint64_t)n * esz % ss ? 1 : 0), last = k.lbas() - 1;
    k.d[446 + 4] = 0xEE;
    k.put32(446 + 8, 1);
    k.put32(446 + 12, 0xFFFFFFFF);
    k.d[510] = 0x55, k.d[511] = 0xAA;
    auto header = [&](uint64_t at, uint64_t alt, uint64_t ent) {
        uint64_t o = at * ss;
        memcpy(&k.d[(size_t)o], "EFI PART", 8);
        k.put64(o + 24, at);
        k.put64(o + 32, alt);
        k.put64(o + 72, ent);
        k.put32(o + 80, n);
        k.put32(o + 84, esz);
    };
    header(1, last, 2);
    header(last, 1, last - entSectors);
    for (uint64_t base : {(uint64_t)2, last - entSectors})
        for (size_t i = 0; i < parts.size(); ++i) {
            uint64_t o = base * ss + i * esz;
            memcpy(&k.d[(size_t)o], i == 0 ? kEfi : kBasic, 16);
            k.d[(size_t)o + 16] = (uint8_t)(i + 1);   // unique GUID (any non-zero)
            k.put64(o + 32, parts[i].first);
            k.put64(o + 40, parts[i].second);
        }
}
static void FillData(Disk& k, const ptab::Table& t) {   // recognisable bytes inside every partition
    for (auto& p : t.parts)
        for (uint64_t o = p.offset; o < p.offset + p.size; o += 4096) k.d[(size_t)o] = (uint8_t)(0x5A + p.index);
}
static bool SameLayout(const ptab::Table& a, const ptab::Table& b) {
    if (a.style != b.style || a.parts.size() != b.parts.size()) return false;
    for (size_t i = 0; i < a.parts.size(); ++i)
        if (a.parts[i].offset != b.parts[i].offset || a.parts[i].size != b.parts[i].size || a.parts[i].type != b.parts[i].type) return false;
    return true;
}
static bool NoBlockInParts(const ptbak::Backup& b, const ptab::Table& t) {
    for (auto& x : b.blocks)
        for (auto& p : t.parts)
            if (x.off < p.offset + p.size && p.offset < x.off + x.data.size()) return false;
    return true;
}

int main() {
    // ===== GPT: take, file round trip, "delete" both tables, restore =====
    for (uint32_t ss : {512u, 4096u}) {
        uint64_t size = 64ull << 20;
        Disk k(size, ss);
        uint64_t a = (1u << 20) / ss;
        MakeGpt(k, {{a, a + (16u << 20) / ss - 1}, {a + (16u << 20) / ss, k.lbas() - 34 - (ss == 4096 ? 0 : 0) - 8}});
        ptab::Table t0 = ptab::Read(k.rd(), size);
        CHECK(t0.style == "GPT" && t0.parts.size() == 2);
        FillData(k, t0);
        Disk orig = k;
        ptbak::Backup b;
        std::string err;
        CHECK(ptbak::Take(k.rd(), size, ss, b, err));
        b.info["serial"] = "WD-123";
        b.info["model"] = "Disk X";
        b.info["reason"] = "Удаление раздела 2";
        CHECK(NoBlockInParts(b, t0));
        CHECK(b.blocks.size() == 2 && b.blocks[0].off == 0 && b.blocks[1].off + b.blocks[1].data.size() == size);
        CHECK(SameLayout(ptbak::Layout(b), t0));
        std::vector<uint8_t> file = ptbak::Serialize(b);
        ptbak::Backup b2;
        CHECK(ptbak::Parse(file, b2, err) && b2.get("serial") == "WD-123" && b2.get("reason") == "Удаление раздела 2" && b2.blocks.size() == b.blocks.size());
        // any damaged byte — refused
        for (size_t pos : {(size_t)3, file.size() / 2, file.size() - 1}) {
            std::vector<uint8_t> bad = file;
            bad[pos] ^= 0x10;
            ptbak::Backup b3;
            CHECK(!ptbak::Parse(bad, b3, err));
        }
        // diskpart "clean": zeros at the start and the end of the disk
        memset(&k.d[0], 0, 1u << 20);
        memset(&k.d[(size_t)(size - (1u << 20))], 0, 1u << 20);
        CHECK(ptab::Read(k.rd(), size).style.empty());
        k.restore(b2);
        CHECK(SameLayout(ptab::Read(k.rd(), size), t0));
        // partition data was never in the backup and is untouched (except the last MiB wiped by "clean" itself)
        bool dataOk = true;
        for (auto& p : t0.parts)
            for (uint64_t o = p.offset; o < std::min(p.offset + p.size, size - (1u << 20)); o += 4096)
                if (k.d[(size_t)o] != orig.d[(size_t)o]) dataOk = false;
        CHECK(dataOk);
        // checks against the target disk
        auto c = ptbak::CheckTarget(b2, size, ss, "Disk X", "WD-123");
        CHECK(c.ok && c.stop.empty() && c.warn.empty());
        CHECK(!ptbak::CheckTarget(b2, size + ss, ss, "Disk X", "WD-123").ok);
        CHECK(!ptbak::CheckTarget(b2, size, ss == 512 ? 4096 : 512, "Disk X", "WD-123").ok);
        CHECK(!ptbak::CheckTarget(b2, size, ss, "Disk X", "OTHER").ok);
        c = ptbak::CheckTarget(b2, size, ss, "Disk Y", "");
        CHECK(c.ok && c.warn.size() == 2);
        auto desc = ptbak::Describe(ptbak::Layout(b2), [](uint64_t x) { return std::to_string(x >> 20) + " MiB"; });
        CHECK(desc.size() == 2 && desc[0].find("EFI") != std::string::npos && desc[1].find("Основной") != std::string::npos);
    }
    // ===== MBR with logical drives (EBR chain) and an old-style first partition at sector 63 =====
    {
        uint64_t size = 128ull << 20, ss = 512;
        Disk k(size, 512);
        auto entry = [&](uint64_t at, uint8_t type, uint32_t lba, uint32_t cnt) { k.d[(size_t)at + 4] = type; k.put32(at + 8, lba); k.put32(at + 12, cnt); };
        entry(446, 0x07, 63, 40000);                       // primary at sector 63
        uint32_t ext = 63 + 40000 + 1000, extLen = 150000;
        entry(446 + 16, 0x0F, ext, extLen);                // extended
        k.d[510] = 0x55, k.d[511] = 0xAA;
        // EBR 1 at ext: logical 1 (+63, 50000); link to EBR 2 at ext+60000
        uint64_t e1 = (uint64_t)ext * ss, e2 = (uint64_t)(ext + 60000) * ss;
        entry(e1 + 446, 0x07, 63, 50000);
        entry(e1 + 446 + 16, 0x05, 60000, 70000);
        k.d[(size_t)e1 + 510] = 0x55, k.d[(size_t)e1 + 511] = 0xAA;
        entry(e2 + 446, 0x0B, 63, 60000);
        k.d[(size_t)e2 + 510] = 0x55, k.d[(size_t)e2 + 511] = 0xAA;
        ptab::Table t0 = ptab::Read(k.rd(), size);
        CHECK(t0.style == "MBR" && t0.parts.size() == 3);
        ptbak::Backup b;
        std::string err;
        CHECK(ptbak::Take(k.rd(), size, 512, b, err));
        CHECK(NoBlockInParts(b, t0));
        bool hasE1 = false, hasE2 = false;
        for (auto& x : b.blocks) { if (x.off == e1) hasE1 = true; if (x.off == e2) hasE2 = true; }
        CHECK(hasE1 && hasE2 && b.blocks[0].off == 0 && b.blocks[0].data.size() == 34 * 512);
        // delete the extended partition and wipe its EBRs (what "delete partition" of logical drives does)
        memset(&k.d[446 + 16], 0, 16);
        memset(&k.d[(size_t)e1], 0, 512);
        memset(&k.d[(size_t)e2], 0, 512);
        CHECK(ptab::Read(k.rd(), size).parts.size() == 1);
        ptbak::Backup b2;
        CHECK(ptbak::Parse(ptbak::Serialize(b), b2, err));
        k.restore(b2);
        CHECK(SameLayout(ptab::Read(k.rd(), size), t0));
    }
    // ===== a partition starting very early: the start block stops before it =====
    {
        uint64_t size = 16ull << 20;
        Disk k(size, 512);
        k.d[446 + 4] = 0x0C;
        k.put32(446 + 8, 20);
        k.put32(446 + 12, 30000);
        k.d[510] = 0x55, k.d[511] = 0xAA;
        ptbak::Backup b;
        std::string err;
        CHECK(ptbak::Take(k.rd(), size, 512, b, err));
        CHECK(b.blocks[0].off == 0 && b.blocks[0].data.size() == 20 * 512 && NoBlockInParts(b, ptab::Read(k.rd(), size)));
    }
    // ===== an empty disk: backup is possible (undo of "create partition"), restore warns that it becomes empty =====
    {
        uint64_t size = 8ull << 20;
        Disk k(size, 512);
        ptbak::Backup b;
        std::string err;
        CHECK(ptbak::Take(k.rd(), size, 512, b, err) && b.blocks.size() == 2);
        auto c = ptbak::CheckTarget(b, size, 512, "", "");
        CHECK(c.ok && c.warn.size() == 2);
        CHECK(ptbak::Describe(ptbak::Layout(b), [](uint64_t) { return std::string(); })[0] == "таблицы разделов нет");
    }
    // ===== unreadable disk / garbage files =====
    {
        ptbak::Backup b;
        std::string err;
        CHECK(!ptbak::Take([](uint64_t, uint8_t*, size_t) { return false; }, 8ull << 20, 512, b, err) && !err.empty());
        CHECK(!ptbak::Take([](uint64_t, uint8_t*, size_t) { return true; }, 4096, 512, b, err));
        std::vector<uint8_t> junk(200, 7);
        CHECK(!ptbak::Parse(junk, b, err));
        std::vector<uint8_t> empty;
        CHECK(!ptbak::Parse(empty, b, err));
    }
    printf(fails ? "FAILED: %d\n" : "PTBACKUP TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
