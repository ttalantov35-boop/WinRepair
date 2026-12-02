// Unit tests for the platform-independent core. Build: g++ -std=c++17 -Wall -Wextra tests/test_core.cpp -o t && ./t
#include <cassert>
#include <cstdio>
#include "../src/core/textutil.h"
#include "../src/core/json.h"
#include "../src/core/smbios.h"
#include "../src/core/dumpheader.h"
#include "../src/core/health.h"
#include "../src/core/bsod_catalog.h"
#include "../src/core/bcdparse.h"
#include "../src/core/playbook_parse.h"
#include "../src/core/i18n.h"
#include "../src/core/sha256.h"
#include "../src/core/profilecheck.h"
#include "../src/core/wucodes.h"
#include "../src/core/samalias.h"
#include "../src/core/edid.h"
using namespace wr;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static void addStr(std::vector<uint8_t>& v, const char* s) { while (*s) v.push_back((uint8_t)*s++); v.push_back(0); }

int main() {
    // --- JSON
    Json j = Json::object();
    j.set("a", 1).set("b", "x\"y\n").set("c", Json::array().add(true).add(2.5));
    j.set("a", 7);
    std::string s = j.dump(0);
    CHECK(s == "{\"a\":7,\"b\":\"x\\\"y\\n\",\"c\":[true,2.5]}\n");

    // --- UTF-16 detection / conversion (sfc output)
    const uint8_t u16[] = {'W',0,'i',0,'n',0,' ',0,0x3F,0x04,0x40,0x04,0x0D,0,0x0A,0}; // "Win пр\r\n"
    CHECK(looksLikeUtf16le(u16, sizeof u16));
    CHECK(utf16leToUtf8(u16, sizeof u16) == "Win пр\r\n");
    const uint8_t oem[] = {'a','b','c','d','e','f'};
    CHECK(!looksLikeUtf16le(oem, sizeof oem));

    // --- lowercase / integrity keywords
    CHECK(toLowerUtf8("ЗАЩИТА Ёж") == "защита еж");
    CHECK(integrityViolationFound("Windows Resource Protection found integrity violations."));
    CHECK(!integrityViolationFound("Windows Resource Protection did not find any integrity violations."));
    CHECK(integrityViolationFound("Защита ресурсов Windows обнаружила нарушения целостности."));
    CHECK(!integrityViolationFound("Защита ресурсов Windows не обнаружила нарушений целостности."));
    CHECK(integrityViolationFound("The component store is repairable."));
    CHECK(!integrityViolationFound("No component store corruption detected."));

    // --- helpers
    uint32_t code = 0;
    CHECK(parseHexCode("0x00000133 (0x0000000000000001, 0x2)", code) && code == 0x133);
    CHECK(fieldValue("BUGCHECK_CODE:  133\nMODULE_NAME: nvlddmkm\n", "MODULE_NAME:") == "nvlddmkm");
    CHECK(bsodByCode(0x133) && std::string(bsodByCode(0x133)->name) == "DPC_WATCHDOG_VIOLATION");
    // загрузка после обновления: оба кода ведут к сценарию repair-after-update
    CHECK(bsodByCode(0xED) && std::string(bsodByCode(0xED)->name) == "UNMOUNTABLE_BOOT_VOLUME" && std::string(bsodByCode(0xED)->category) == "update_boot");
    CHECK(bsodByCode(0xC0430001) && std::string(bsodByCode(0xC0430001)->category) == "update_boot");
    CHECK(bsodByCode(0x100000ED) == bsodByCode(0xED));
    {   // шаг type=update: известные действия проходят, неизвестное и неверные дни — ошибка
        Playbook pb;
        std::vector<std::string> e;
        parsePlaybook("[playbook]\nid = t\ntitle = T\n[step]\ntype = update\naction = remove-latest\n[step]\ntype = update\naction = pause\ndays = 7\n[step]\ntype = update\naction = revert-pending\n", pb, e);
        CHECK(pb.valid && e.empty());
        Playbook pb2;
        std::vector<std::string> e2;
        parsePlaybook("[playbook]\nid = t\ntitle = T\n[step]\ntype = update\naction = wipe\n[step]\ntype = update\naction = pause\ndays = 90\n", pb2, e2);
        CHECK(!pb2.valid && e2.size() == 2);
        Playbook pb3;
        std::vector<std::string> e3;
        parsePlaybook("[playbook]\nid = t\ntitle = T\nkind = triage\n[step]\ntype = update\naction = pause\n", pb3, e3);
        CHECK(!pb3.valid);
    }
    CHECK(truncUtf8("привет", 3) == "п");

    // --- SMBIOS: type0 + type17 (one DDR4 module 16GB, 3200) + type127
    std::vector<uint8_t> t;
    { // type 0
        uint8_t h[0x18] = {0}; h[0] = 0; h[1] = 0x18; h[4] = 1; h[5] = 2; h[8] = 3;
        t.insert(t.end(), h, h + 0x18);
        addStr(t, "AMI"); addStr(t, "F12"); addStr(t, "01/02/2023"); t.push_back(0);
    }
    { // type 17
        uint8_t h[0x28] = {0}; h[0] = 17; h[1] = 0x28;
        h[0x0C] = 0x00; h[0x0D] = 0x40; // 16384 MB
        h[0x10] = 1; h[0x11] = 2; h[0x12] = 0x1A;
        h[0x15] = 0x80; h[0x16] = 0x0C; // 3200
        h[0x17] = 3; h[0x18] = 4; h[0x1A] = 5;
        h[0x20] = 0x80; h[0x21] = 0x0C;
        t.insert(t.end(), h, h + 0x28);
        addStr(t, "DIMM A1"); addStr(t, "BANK 0"); addStr(t, "Kingston"); addStr(t, "SN123"); addStr(t, "KF3200"); t.push_back(0);
    }
    { uint8_t h[4] = {127, 4, 0, 0}; t.insert(t.end(), h, h + 4); t.push_back(0); t.push_back(0); }
    std::vector<uint8_t> raw = {0, 3, 3, 0, (uint8_t)(t.size() & 0xFF), (uint8_t)(t.size() >> 8), 0, 0};
    raw.insert(raw.end(), t.begin(), t.end());
    SmbInfo si = parseSmbios(raw.data(), raw.size());
    CHECK(si.ok && si.biosVendor == "AMI" && si.biosVersion == "F12" && si.biosDate == "01/02/2023");
    CHECK(si.mem.size() == 1);
    if (si.mem.size() == 1) {
        CHECK(si.mem[0].sizeMB == 16384 && si.mem[0].speed == 3200 && si.mem[0].configSpeed == 3200);
        CHECK(si.mem[0].locator == "DIMM A1" && si.mem[0].manufacturer == "Kingston" && si.mem[0].part == "KF3200");
        CHECK(std::string(smbMemTypeName(si.mem[0].type)) == "DDR4");
    }

    // --- dump header x64
    std::vector<uint8_t> d(0x1000, 0);
    memcpy(d.data(), "PAGEDU64", 8);
    d[0x38] = 0x33; d[0x39] = 0x01; d[0x40] = 0x01; d[0xF98] = 2;
    DumpInfo di = parseDumpHeader(d.data(), d.size());
    CHECK(di.ok && di.is64 && di.bugcheck == 0x133 && di.param[0] == 1 && di.dumpType == 2);
    CHECK(!parseDumpHeader((const uint8_t*)"MDMP0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", 100).ok);

    // --- health score
    HealthInput hi;
    hi.haveDisk = true;
    hi.disks.push_back({"D1", "Warning", 85, 3, 0});
    hi.haveIntegrity = hi.integrityBad = true;
    hi.haveBsod = true; hi.bsodEvents = 5;
    HealthResult hr = computeHealth(hi);
    CHECK(hr.score == 0);  // 100-25-15-20-25-30 clamps to 0
    CHECK(hr.band == "Critical");
    HealthInput ok; ok.haveDisk = true; ok.disks.push_back({"D", "Healthy", 10, 0, 0});
    CHECK(computeHealth(ok).score == 100 && computeHealth(ok).band == "Excellent");

    // --- bcdedit parser
    const char* bcd = "Windows Boot Manager\r\n--------------------\r\nidentifier              {bootmgr}\r\ndescription             Windows Boot Manager\r\n"
        "displayorder            {current}\r\n                        {abc-123}\r\ntimeout                 30\r\n\r\n"
        "Windows Boot Loader\r\n-------------------\r\nidentifier              {current}\r\ndevice                  partition=C:\r\ndescription             Windows 10\r\nsafeboot                Minimal\r\n";
    auto be = parseBcdEnum(bcd);
    CHECK(be.size() == 2);
    if (be.size() == 2) {
        CHECK(be[0].id() == "{bootmgr}" && be[0].heading == "Windows Boot Manager");
        CHECK(be[0].get("displayorder") == "{current}, {abc-123}");
        CHECK(be[1].id() == "{current}" && be[1].desc() == "Windows 10" && be[1].get("SafeBoot") == "Minimal");
    }
    const char* bcdRu = "Диспетчер загрузки Windows\n---------------------------\nИдентификатор           {bootmgr}\nОписание                Диспетчер\n";
    auto br = parseBcdEnum(bcdRu);
    CHECK(br.size() == 1 && br[0].id() == "{bootmgr}" && br[0].desc() == "Диспетчер");

    // --- playbook parser
    const char* pbText = "# demo\n[playbook]\nid = Test-One\ntitle = Проверка\nkind = repair\nrisk = changing\ndescription = строка 1\n  строка 2\n\n"
        "[step]\ntype = message\ntext = Привет {VOL}\n\n[step]\ntype = cmd\nrun = dism.exe /Image:{TARGET} /X\nrisk = changing\n";
    Playbook pbk;
    std::vector<std::string> perr;
    CHECK(parsePlaybook(pbText, pbk, perr));
    CHECK(pbk.id == "test-one" && pbk.steps.size() == 2 && pbk.description == "строка 1\nстрока 2");
    CHECK(pbk.steps[1].get("run") == "dism.exe /Image:{TARGET} /X");
    std::map<std::string, std::string> vv = {{"VOL", "C:"}, {"TARGET", "C:\\"}};
    CHECK(expandVars("a {vol} b {TARGET}x {nope}", vv) == "a C: b C:\\x {nope}");
    Playbook bad;
    std::vector<std::string> berr;
    CHECK(!parsePlaybook("[playbook]\nid = x y\ntitle = T\nkind = triage\n[step]\ntype = cmd\nrun = a\n[step]\ntype = zzz\n", bad, berr));
    CHECK(berr.size() >= 3);

    // --- i18n dictionary
    Dict dict;
    dict.load("# test\nЗагрузка ==> Boot\nТомов: {}, заблокировано: {} ==> Volumes: {}, locked: {}\nОшибка: {} ==> Error: {}\n{} не найден ==> {} not found\n"
              "Строка\\nдве ==> Line\\ntwo\nДиск {}: {} ==> Disk {}: {}\n");
    CHECK(dict.tr("Загрузка") == "Boot");
    CHECK(dict.tr("Томов: 3, заблокировано: 1") == "Volumes: 3, locked: 1");
    CHECK(dict.tr("Ошибка: Загрузка") == "Error: Boot");           // captured value is translated too
    CHECK(dict.tr("Winre.wim не найден") == "Winre.wim not found");
    CHECK(dict.tr("Строка\nдве") == "Line\ntwo");
    CHECK(dict.tr("Disk 0: X") == "Disk 0: X");                      // no Cyrillic -> untouched
    CHECK(dict.tr("Неизвестная фраза") == "Неизвестная фраза");      // untranslated falls back to the original
    CHECK(dict.tr("Диск 0: Загрузка") == "Disk 0: Boot");
    Dict short_; short_.load("{} в {} ==> {} in {}\n");
    CHECK(short_.tr("Это окно в реестре") == "Это окно в реестре");  // short templates do not capture Cyrillic text
    CHECK(short_.tr("5 в 7") == "5 in 7");                          // numbers / ASCII values are captured

    // --- SHA-256 (FIPS 180-4 vectors) + manifest
    CHECK(Sha256::of("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha256::of("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    {
        const char* m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        CHECK(Sha256::of(m, strlen(m)) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        std::string million(1000000, 'a');
        CHECK(Sha256::of(million.data(), million.size()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        Sha256 inc; for (size_t i = 0; i < strlen(m); i++) inc.update(m + i, 1);
        CHECK(inc.hex() == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }
    {
        std::string man = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD *WinRepair_x64.exe\r\n"
                          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  Lang/en.txt\n";
        CHECK(ManifestLookup(man, "winrepair_x64.exe") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        CHECK(ManifestLookup(man, "Lang/en.txt") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        CHECK(ManifestLookup(man, "missing.exe").empty());
    }

    // --- console code page detection (pnputil writes CP1251 into the pipe, cmd tools write CP866)
    {   // same bytes, three decodings: right one (1251), real mojibake from the log (1251 read as 866) and 866-as-1251
        std::u16string good = u"\u0421\u043B\u0443\u0436\u0435\u0431\u043D\u0430\u044F \u043F\u0440\u043E\u0433\u0440\u0430\u043C\u043C\u0430 PnP (\u041C\u0430\u0439\u043A\u0440\u043E\u0441\u043E\u0444\u0442)";
        std::u16string moji = u"\u2564\u044B\u0443\u0446\u0445\u0441\u044D\u0440\u00A0 \u044F\u0401\u044E\u0443\u0401\u0440\u044C\u044C\u0440 PnP (\u2560\u0440\u0449\u044A\u0401\u044E\u0451\u044E\u0407\u0404)";
        std::u16string rev  = u"\u2018\u00AB\u0433\u00A6\u0490\u040E\u00AD\u00A0 \u00AF\u0440\u043E\u0433\u0440\u00A0\u00AC\u00AC\u00A0 PnP (\u0402\u0453\u201A\u0409\u040A)";
        CHECK(cyrillicScore(good) > cyrillicScore(moji) + 5);
        CHECK(cyrillicScore(good) > cyrillicScore(rev) + 15);
        CHECK(cyrillicScore(u"English only text") == 0);
    }
    { size_t m = 0; CHECK(utf8Valid("\xD0\xA1\xD0\xBB\xD1\x83\xD0\xB6", 8, &m) && m == 4); }
    CHECK(!utf8Valid("\xD1\xEB\xF3\xE6\xE5\xE1\xED\xE0", 8));                                                  // raw CP1251 is not UTF-8
    CHECK(utf8CompletePrefix("ab\xD0", 3) == 2);
    CHECK(utf8CompletePrefix("ab\xD0\xA1", 4) == 4);
    CHECK(utf8CompletePrefix("a\xE2\x82", 3) == 1);

    // --- profiles: regf header + ProfileList analysis
    {
        std::vector<uint8_t> h(4096, 0);
        memcpy(h.data(), "regf", 4);
        h[4] = 7; h[8] = 7;
        uint32_t ck = RegfChecksum(h.data());
        for (int i = 0; i < 4; ++i) h[0x1FC + i] = (uint8_t)(ck >> (8 * i));
        CHECK(CheckRegfHeader(h.data(), h.size()) == HiveHdr::Ok);
        h[8] = 6;   // sequence numbers differ; recompute checksum
        ck = RegfChecksum(h.data());
        for (int i = 0; i < 4; ++i) h[0x1FC + i] = (uint8_t)(ck >> (8 * i));
        CHECK(CheckRegfHeader(h.data(), h.size()) == HiveHdr::Dirty);
        h[0x30] ^= 0x55;   // payload change without checksum update
        CHECK(CheckRegfHeader(h.data(), h.size()) == HiveHdr::BadChecksum);
        h[0] = 'x';
        CHECK(CheckRegfHeader(h.data(), h.size()) == HiveHdr::BadSignature);
        CHECK(CheckRegfHeader(h.data(), 100) == HiveHdr::Short);
        CHECK(CheckRegfHeader(h.data(), 0) == HiveHdr::Empty);
    }
    CHECK(IsBakKey("S-1-5-21-1-2-3-1001.bak") && IsBakKey("S-1-5-21-1-2-3-1001.BAK") && !IsBakKey("S-1-5-21-1-2-3-1001"));
    CHECK(BaseSid("S-1-5-21-1-2-3-1001.bak") == "S-1-5-21-1-2-3-1001");
    CHECK(IsUserSid("S-1-5-21-1-2-3-1001") && IsUserSid("S-1-12-1-5-6") && !IsUserSid("S-1-5-18"));
    CHECK(IsTempPath("C:\\Users\\TEMP") && IsTempPath("C:\\Users\\TEMP.PC-01.001") && !IsTempPath("C:\\Users\\Temperance"));
    CHECK(MapProfilePath("C:\\Users\\bob", 'D', false) == "D:\\Users\\bob");
    CHECK(MapProfilePath("C:\\Users\\bob", 'D', true) == "C:\\Users\\bob");
    CHECK(MapProfilePath("%SystemDrive%\\Users\\bob", 'E', false) == "E:\\Users\\bob");
    CHECK(ParentPath("C:\\Users\\bob\\") == "C:\\Users" && LastComponent("C:\\Users\\bob\\") == "bob");
    {
        auto mk = [](const char* key, const char* path, bool folder, HiveHdr nt) {
            ProfileEntry e; e.present = true; e.key = key; e.imagePath = path; e.localPath = path; e.folderExists = folder; e.ntuser = nt; return e;
        };
        ProfileEntry none;
        // classic temp profile: SID -> TEMP, SID.bak -> real folder
        ProfileDiag d = AnalyzeProfile(mk("S-1-5-21-9-1001", "C:\\Users\\TEMP", true, HiveHdr::Locked), mk("S-1-5-21-9-1001.bak", "C:\\Users\\bob", true, HiveHdr::Ok), false);
        CHECK(d.sev == 2 && d.fix == ProfFix::KeepBak);
        // main real, bak stale TEMP
        d = AnalyzeProfile(mk("S-1-5-21-9-1001", "C:\\Users\\bob", true, HiveHdr::Ok), mk("S-1-5-21-9-1001.bak", "C:\\Users\\TEMP", false, HiveHdr::Missing), false);
        CHECK(d.fix == ProfFix::KeepMain);
        // only .bak
        d = AnalyzeProfile(none, mk("S-1-5-21-9-1001.bak", "C:\\Users\\bob", true, HiveHdr::Dirty), false);
        CHECK(d.fix == ProfFix::RenameBak && d.sev == 2);
        // healthy
        d = AnalyzeProfile(mk("S-1-5-21-9-1001", "C:\\Users\\bob", true, HiveHdr::Ok), none, false);
        CHECK(d.sev == 0 && d.fix == ProfFix::None && d.problems.empty());
        // folder renamed
        d = AnalyzeProfile(mk("S-1-5-21-9-1001", "C:\\Users\\bob", false, HiveHdr::Missing), none, false);
        CHECK(d.sev == 2 && d.fix == ProfFix::None && !d.advice.empty());
        // corrupt hive
        d = AnalyzeProfile(mk("S-1-5-21-9-1001", "C:\\Users\\bob", true, HiveHdr::BadSignature), none, false);
        CHECK(d.sev == 2 && d.advice.find("Пересоздать") != std::string::npos);
        // stale RefCount offline -> counters reset; online -> normal
        ProfileEntry r = mk("S-1-5-21-9-1001", "C:\\Users\\bob", true, HiveHdr::Ok); r.haveRef = true; r.refCount = 2;
        CHECK(AnalyzeProfile(r, none, false).fix == ProfFix::ResetCounters);
        CHECK(AnalyzeProfile(r, none, true).sev == 0);
    }

    // --- Windows Update: CBS packages, manifests, events, error codes
    CHECK(UpdTopLevel("Package_for_RollupFix~31bf3856ad364e35~amd64~~22621.4317.1.12") && !UpdTopLevel("Package_1_for_KB5034441~31bf"));
    CHECK(UpdKindOf("Package_for_RollupFix~31bf3856ad364e35~amd64~~22621.4317.1.12") == UpdKind::Lcu);
    CHECK(UpdKindOf("Package_for_ServicingStack_4310~31bf3856ad364e35~amd64~~22621.4310.1.0") == UpdKind::Ssu);
    CHECK(UpdKindOf("Package_for_DotNetRollup_481~31bf3856ad364e35~amd64~~10.0.9277.1") == UpdKind::DotNet);
    CHECK(UpdKindOf("Package_for_KB5034441~31bf3856ad364e35~amd64~~10.0.1.0") == UpdKind::Kb);
    CHECK(UpdKbFromName("Package_for_KB5034441~31bf3856ad364e35~amd64~~10.0.1.0") == "KB5034441");
    CHECK(UpdKbFromName("Package_for_RollupFix~31bf3856ad364e35~amd64~~22621.4317.1.12").empty());
    CHECK(UpdVersionFromName("Package_for_RollupFix~31bf3856ad364e35~amd64~~22621.4317.1.12") == "22621.4317.1.12");
    {
        std::string mum = "<?xml version=\"1.0\"?><assembly><assemblyIdentity name=\"Package_for_RollupFix\"/>"
                          "<package identifier=\"KB5044285\" releaseType=\"Security Update\" restart=\"required\"><update name=\"x\"/></package></assembly>";
        CHECK(XmlAttr(mum, "package", "identifier") == "KB5044285");
        CHECK(XmlAttr(mum, "package", "releaseType") == "Security Update");
        CHECK(XmlAttr(mum, "packageExtended", "identifier").empty());
        CHECK(std::string(UpdReleaseTypeText("Security Update")) == "обновление безопасности");
    }
    {
        std::string ev = "<Event><EventData><Data Name='errorCode'>0x800f0922</Data><Data Name='updateTitle'>2026-11 Cumulative Update (KB5044285)</Data></EventData></Event>";
        CHECK(EventDataValue(ev, "errorCode") == "0x800f0922");
        CHECK(EventDataValue(ev, "updateTitle") == "2026-11 Cumulative Update (KB5044285)");
        CHECK(EventDataValue("<Data Name=\"errorCode\">0x80070002</Data>", "errorCode") == "0x80070002");
        CHECK(EventDataValue(ev, "missing").empty());
    }
    CHECK(ExplainWuCode("0x800f0922").find("системном разделе") != std::string::npos);
    CHECK(ExplainWuCode("0x800F0922", true).find("system partition") != std::string::npos);
    CHECK(ExplainWuCode("0x12345678").empty() && ExplainWuCode("garbage").empty());
    CHECK(std::string(CbsStateText(0x70)) == "установлен" && std::string(CbsStateText(0x50)) == "заменён более новым");

    // --- SAM groups (offline, read-only)
    {
        auto sid = [](std::vector<uint8_t>& b, std::vector<uint32_t> sub, uint8_t auth) {
            b.push_back(1); b.push_back((uint8_t)sub.size());
            for (int i = 0; i < 5; ++i) b.push_back(0);
            b.push_back(auth);
            for (uint32_t x : sub) for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(x >> (8 * i)));
        };
        std::vector<uint8_t> mem;
        sid(mem, {21, 111, 222, 333, 500}, 5);
        sid(mem, {21, 111, 222, 333, 1001}, 5);
        sid(mem, {21, 9, 8, 7, 512}, 5);   // domain group
        std::vector<uint8_t> c(0x34 + 20, 0);   // name etc. occupy the first 20 data bytes
        uint32_t ofs = 20, len = (uint32_t)mem.size(), cnt = 3;
        for (int i = 0; i < 4; ++i) { c[0x28 + i] = (uint8_t)(ofs >> (8 * i)); c[0x2C + i] = (uint8_t)(len >> (8 * i)); c[0x30 + i] = (uint8_t)(cnt >> (8 * i)); }
        c.insert(c.end(), mem.begin(), mem.end());
        auto m = SamAliasMembers(c);
        CHECK(m.size() == 3 && m[0] == "S-1-5-21-111-222-333-500" && m[2] == "S-1-5-21-9-8-7-512");
        std::vector<uint8_t> v(40, 0xAA);
        sid(v, {21, 111, 222, 333}, 5);
        CHECK(SamDomainSid(v) == "S-1-5-21-111-222-333");
        CHECK(SamLocalRid(m[1], "S-1-5-21-111-222-333") == 1001 && SamLocalRid(m[2], "S-1-5-21-111-222-333") == 0);
        CHECK(SamAliasMembers(std::vector<uint8_t>(10, 0)).empty());
    }

    // --- SMBIOS UUID / chassis, EDID
    {
        const uint8_t u[16] = {0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
        CHECK(smbUuid(u) == "00112233-4455-6677-8899-AABBCCDDEEFF");
        uint8_t z[16] = {0};
        CHECK(smbUuid(z).empty());
        CHECK(std::string(smbChassisName(10)) == "ноутбук" && std::string(smbChassisName(99)).empty());
        std::vector<uint8_t> e(128, 0);
        const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
        for (int i = 0; i < 8; ++i) e[i] = hdr[i];
        e[8] = 0x10; e[9] = 0xAC;   // DEL
        e[10] = 0x34; e[11] = 0x12;
        e[16] = 10; e[17] = 33;     // 2023
        e[21] = 60; e[22] = 34;
        e[54] = 0x02; e[55] = 0x3A; e[56] = 0x80; e[58] = 0x70; e[59] = 0x38; e[61] = 0x40;   // 1920x1080
        uint8_t* d = e.data() + 72;
        d[3] = 0xFC;
        const char* nm = "DELL P2422H\n ";
        for (int i = 0; i < 13; ++i) d[5 + i] = (uint8_t)nm[i];
        d = e.data() + 90;
        d[3] = 0xFF;
        const char* sn = "ABC123\n      ";
        for (int i = 0; i < 13; ++i) d[5 + i] = (uint8_t)sn[i];
        EdidInfo ei = parseEdid(e);
        CHECK(ei.ok && ei.mfr == "DEL" && ei.product == 0x1234 && ei.name == "DELL P2422H" && ei.serial == "ABC123" && ei.year == 2023);
        CHECK(ei.hRes == 1920 && ei.vRes == 1080 && ei.diagonalIn > 27.0 && ei.diagonalIn < 27.3);
        e[0] = 1;
        CHECK(!parseEdid(e).ok);
    }

    printf(fails ? "FAILED: %d\n" : "ALL TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
