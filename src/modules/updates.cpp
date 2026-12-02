// Обновления Windows: пакеты CBS, удаление (DISM), журнал установки, состояние и пауза. Логика разбора — core/wucodes.h.
#include "updates.h"
#include "../win/offreg.h"
#include "../win/backups.h"
#include "../core/event_explain.h"

namespace wr {

namespace {

const char* kCbs = "Microsoft\\Windows\\CurrentVersion\\Component Based Servicing";
const char* kPause = "Microsoft\\WindowsUpdate\\UX\\Settings";
const char* kPauseVals[] = {"PauseUpdatesStartTime", "PauseUpdatesExpiryTime", "PauseFeatureUpdatesStartTime", "PauseFeatureUpdatesEndTime",
                            "PauseQualityUpdatesStartTime", "PauseQualityUpdatesEndTime"};

struct SoftKey {
    HKEY soft = nullptr;
    ~SoftKey() { if (soft) { RegFlushKey(soft); RegCloseKey(soft); } }
};
// Корень SOFTWARE цели: живой HKLM\SOFTWARE или куст офлайн-Windows (копия куста — при первой загрузке за сеанс).
bool OpenSoftware(const Target& t, bool write, SoftKey& k, std::string& err) {
    REGSAM acc = write ? KEY_READ | KEY_WRITE : KEY_READ;
    if (t.online) {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, acc, &k.soft) != ERROR_SUCCESS) { k.soft = nullptr; err = "Не удалось открыть HKLM\\SOFTWARE"; return false; }
        return true;
    }
    for (const auto& h : ListHives(t, false)) {
        if (h.label != "SOFTWARE") continue;
        if (!Hives().load(h, err)) return false;
        k.soft = Hives().open(h.mount, acc);
        if (!k.soft) { err = "Не удалось открыть загруженный куст SOFTWARE."; return false; }
        return true;
    }
    err = "Куст SOFTWARE не найден в " + t.winDir;
    return false;
}

bool ReadDword(HKEY k, const char* name, uint32_t& out) {
    RegVal v;
    if (!QueryVal(k, "", name, v) || v.type != REG_DWORD || v.data.size() < 4) return false;
    out = (uint32_t)v.data[0] | ((uint32_t)v.data[1] << 8) | ((uint32_t)v.data[2] << 16) | ((uint32_t)v.data[3] << 24);
    return true;
}

// Манифест пакета: KB и тип выпуска. Файлы небольшие; читается начало файла.
void ReadManifest(const Target& t, UpdPkg& p) {
    std::vector<uint8_t> raw;
    if (!ReadBytes(t.winDir + "\\servicing\\Packages\\" + p.name + ".mum", raw, 65536) || raw.empty()) return;
    std::string xml;
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) xml = utf16leToUtf8(raw.data() + 2, raw.size() - 2);
    else xml.assign((const char*)raw.data(), raw.size());
    std::string id = XmlAttr(xml, "package", "identifier");
    if (p.kb.empty() && id.size() > 2 && (id[0] == 'K' || id[0] == 'k') && (id[1] == 'B' || id[1] == 'b')) p.kb = id;
    p.release = XmlAttr(xml, "package", "releaseType");
}

std::string UtcIso(unsigned long long ft) {
    FILETIME f;
    f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
    f.dwHighDateTime = (DWORD)(ft >> 32);
    SYSTEMTIME s;
    if (!FileTimeToSystemTime(&f, &s)) return "";
    return fmt("%04d-%02d-%02dT%02d:%02d:%02dZ", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond);
}

std::string DismHead(Ctx& c) {
    std::string h = "\"" + SysTool("dism.exe") + "\"";
    if (c.target.online) return h + " /Online";
    return h + " /Image:" + c.target.root + " /ScratchDir:\"" + c.dismScratch() + "\"";
}

}  // namespace

bool UpdatesScan(const Target& t, std::vector<UpdPkg>& out, std::string& err) {
    out.clear();
    if (!t.valid) { err = "Целевая Windows не выбрана."; return false; }
    SoftKey sk;
    if (!OpenSoftware(t, false, sk, err)) return false;
    HKEY pk = nullptr;
    if (RegOpenKeyExW(sk.soft, W(std::string(kCbs) + "\\Packages").c_str(), 0, KEY_READ, &pk) != ERROR_SUCCESS) {
        err = "В реестре этой Windows не найден список пакетов обслуживания (Component Based Servicing\\Packages).";
        return false;
    }
    std::vector<std::string> subs;
    EnumSubKeys(pk, subs);
    for (const auto& s : subs) {
        if (!UpdTopLevel(s)) continue;
        HKEY k = nullptr;
        if (RegOpenKeyExW(pk, W(s).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        UpdPkg p;
        p.name = s;
        p.kind = UpdKindOf(s);
        p.kb = UpdKbFromName(s);
        p.version = UpdVersionFromName(s);
        ReadDword(k, "CurrentState", p.state);
        uint32_t hi = 0, lo = 0;
        if (ReadDword(k, "InstallTimeHigh", hi) && ReadDword(k, "InstallTimeLow", lo)) p.installed = ((unsigned long long)hi << 32) | lo;
        RegCloseKey(k);
        if (p.state == 0) continue;   // пакет отсутствует — не показываем
        ReadManifest(t, p);
        if (p.kind == UpdKind::Ssu) p.whyNot = "Стек обслуживания (SSU) удалить нельзя.";
        else if (p.state == 0x80) p.whyNot = "Пакет помечен как постоянный — Windows не позволяет его удалить.";
        else if (p.state == 0x50) p.whyNot = "Пакет уже заменён более новым и не действует — удалять нечего.";
        else if (p.state == 0x05) p.whyNot = "Пакет уже ожидает удаления (завершится после перезагрузки).";
        else if (p.state != 0x70 && p.state != 0x60 && p.state != 0x65) p.whyNot = std::string("Пакет в состоянии «") + CbsStateText(p.state) + "» — удаление не предлагается.";
        p.removable = p.whyNot.empty();
        out.push_back(p);
    }
    RegCloseKey(pk);
    std::stable_sort(out.begin(), out.end(), [](const UpdPkg& a, const UpdPkg& b) { return a.installed > b.installed; });
    return true;
}

bool UpdatesHistory(const Target& t, int days, std::vector<UpdEvent>& out, std::string& err) {
    out.clear();
    if (!t.valid) { err = "Целевая Windows не выбрана."; return false; }
    Ctx c;
    c.target = t;
    std::vector<EvtRow> rows;
    std::string xp = XpathRecent(days, "Provider[@Name='Microsoft-Windows-WindowsUpdateClient'] and (EventID=19 or EventID=20)");
    if (!QueryEvents(c, "System", xp, 400, false, true, rows, err)) return false;
    for (const auto& r : rows) {
        UpdEvent e;
        e.time = r.time;
        e.id = r.id;
        e.ok = r.id == 19;
        e.title = EventDataValue(r.xml, "updateTitle");
        e.code = e.ok ? std::string() : EventDataValue(r.xml, "errorCode");
        out.push_back(e);
    }
    return true;
}

UpdStatus UpdatesStatus(const Target& t) {
    UpdStatus s;
    if (!t.valid) return s;
    s.pendingXml = PathExists(t.winDir + "\\WinSxS\\pending.xml");
    SoftKey sk;
    std::string err;
    if (!OpenSoftware(t, false, sk, err)) return s;
    HKEY k = nullptr;
    if (RegOpenKeyExW(sk.soft, W(std::string(kCbs) + "\\RebootPending").c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) { s.rebootPending = true; RegCloseKey(k); }
    if (RegOpenKeyExW(sk.soft, W(std::string(kCbs) + "\\PackagesPending").c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) { s.packagesPending = true; RegCloseKey(k); }
    RegVal v;
    if (QueryVal(sk.soft, kPause, "PauseUpdatesExpiryTime", v)) s.pausedUntil = RegText(v);
    return s;
}

bool UpdateRemove(Ctx& c, const std::string& package, std::string& err) {
    if (!c.needTarget()) { err = "Целевая Windows не выбрана."; return false; }
    std::vector<UpdPkg> pk;
    if (!UpdatesScan(c.target, pk, err)) return false;
    const UpdPkg* p = nullptr;
    for (const auto& x : pk) if (x.name == package) { p = &x; break; }
    if (!p) { err = "Пакет не найден: " + package; return false; }
    if (!p->removable) { err = p->whyNot; return false; }
    std::string label = p->kb.empty() ? p->name : p->kb;
    c.info("Удаление обновления " + label + " (" + p->name + ")");
    std::string cmd = DismHead(c) + " /Remove-Package /PackageName:" + p->name + (c.target.online ? " /NoRestart" : "");
    // DISM /Image сам загружает кусты офлайн-Windows: занятый программой куст SOFTWARE не даст ему этого сделать
    if (!c.target.online) Hives().unloadVolume(std::string(1, (char)toupper((unsigned char)c.target.letter())));
    ProcResult r = c.run("DISM /Remove-Package", cmd, 0);
    if (c.cancelled()) { err = "Прервано пользователем."; return false; }
    if (!r.started) { err = "Не удалось запустить DISM."; return false; }
    AuditChange(fmt("Удаление обновления %s (%s) на %s: код DISM %lu", label.c_str(), p->name.c_str(), c.target.label.c_str(), (unsigned long)r.exitCode));
    if (r.exitCode == 0 || r.exitCode == 3010) {
        c.ok("Обновление " + label + " удалено. Перезагрузите компьютер, чтобы завершить удаление.");
        if (c.target.online) c.info("Чтобы обновление не установилось снова, поставьте паузу обновлений (кнопки «Пауза…»).");
        return true;
    }
    err = "DISM: " + explainExitCode("dism", (uint32_t)r.exitCode, CurrentLang() == Lang::EN);
    return false;
}

bool UpdatesPause(Ctx& c, int days, std::string& err) {
    if (!c.needTarget()) { err = "Целевая Windows не выбрана."; return false; }
    if (days < 0) days = 0;
    if (days > 35) days = 35;   // Windows допускает паузу не дольше 5 недель
    SoftKey sk;
    if (!OpenSoftware(c.target, true, sk, err)) return false;
    HKEY k = nullptr;
    DWORD disp = 0;
    if (RegCreateKeyExW(sk.soft, W(kPause).c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, &disp) != ERROR_SUCCESS) {
        err = "Не удалось открыть раздел настроек Центра обновления.";
        return false;
    }
    if (c.target.online) {
        std::string reg, f;
        ExportRegKey(k, std::string("HKEY_LOCAL_MACHINE\\SOFTWARE\\") + kPause, reg);
        if (BackupRegText(c.target.root, "wu_pause", reg, f)) c.info("Резервная копия настроек Центра обновления: " + f);
    } else c.info("Копия куста SOFTWARE этой Windows сохранена при его загрузке — возврат кнопкой «Отменить изменения сеанса».");

    bool ok = true;
    if (days == 0) {
        for (const char* n : kPauseVals) RegDeleteValueW(k, W(n).c_str());
        AuditChange("Центр обновления: пауза снята (" + c.target.label + ")");
        c.ok("Пауза обновлений снята.");
    } else {
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        unsigned long long t0 = ((unsigned long long)now.dwHighDateTime << 32) | now.dwLowDateTime;
        unsigned long long t1 = t0 + (unsigned long long)days * 864000000000ULL;   // 100-нс интервалы в сутках
        std::string s0 = UtcIso(t0), s1 = UtcIso(t1);
        for (size_t i = 0; i < sizeof kPauseVals / sizeof kPauseVals[0]; ++i) {
            bool start = (i % 2) == 0;
            if (RegSetString(k, "", kPauseVals[i], start ? s0 : s1) != ERROR_SUCCESS) ok = false;
        }
        AuditChange(fmt("Центр обновления: пауза на %d дн., до %s (%s)", days, s1.c_str(), c.target.label.c_str()));
        if (ok) c.ok(fmt("Обновления приостановлены на %d дн. (до %s UTC). В «Параметрах» пауза видна после перезапуска окна.", days, s1.c_str()));
    }
    RegFlushKey(k);
    RegCloseKey(k);
    if (!ok) { err = "Не удалось записать все значения паузы."; return false; }
    return true;
}

}  // namespace wr
