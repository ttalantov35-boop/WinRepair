// Спасение данных, модуль B: посекторный образ диска или тома с пропуском ошибок, картой и продолжением.
//
// Источник открывается только на чтение ("\\.\PhysicalDriveN" или "\\.\X:", GENERIC_READ, без кэша, чтение
// с таймаутом — rescue_io.h). Алгоритм (проходы, пропуски, дочитывание по секторам) — src/core/disk_image.h.
// Образ пишется по смещениям в файл на другом физическом диске; карта (.map, формат GNU ddrescue)
// сохраняется каждые несколько секунд — только после сброса образа на диск, поэтому карта никогда не
// обещает больше, чем записано. «Стоп», сбой питания или отключение диска — повторный запуск продолжает.
#include "rescue_image.h"
#include "rescue_io.h"
#include "partition.h"
#include "../core/disk_image.h"
#include "../core/part_table.h"
#include "../core/carve.h"
#include "../core/sha256.h"
#include "../core/vhd_footer.h"
#include "../core/health_watch.h"
#include <memory>
#include <mutex>

namespace wr {

namespace {

bool En() { return CurrentLang() == Lang::EN; }
std::string Bytes(uint64_t b) { return fmtBytes(b, En()); }
std::string DriveRoot(char l) { return std::string(1, l) + ":\\"; }
char DriveOf(const std::string& p) { return p.size() >= 2 && p[1] == ':' ? (char)toupper((unsigned char)p[0]) : 0; }

// Размер для имени файла: 931GB, 29GB, 512MB.
std::string ShortSize(uint64_t b) {
    if (b >= (1ull << 30)) return fmt("%lluGB", (unsigned long long)((b + (1ull << 29)) >> 30));
    return fmt("%lluMB", (unsigned long long)((b + (1ull << 19)) >> 20));
}
std::string FilePart(const std::string& s) {
    std::string o;
    for (char ch : s) {
        unsigned char u = (unsigned char)ch;
        if (u < 32 || strchr("<>:\"/\\|?*", ch)) o += '_';
        else if (ch == ' ') o += '-';
        else o += ch;
    }
    while (!o.empty() && (o.back() == '-' || o.back() == '.' || o.back() == '_')) o.pop_back();
    if (o.size() > 40) o.resize(40);
    return o;
}

// Ошибки, после которых читать дальше бессмысленно: диск отключился, пропал или не готов.
bool DeviceGone(uint32_t e) {
    return e == ERROR_DEVICE_NOT_CONNECTED || e == ERROR_NO_SUCH_DEVICE || e == ERROR_DEV_NOT_EXIST || e == ERROR_NOT_READY ||
           e == ERROR_DEVICE_REMOVED || e == ERROR_MEDIA_CHANGED || e == ERROR_INVALID_HANDLE || e == ERROR_BAD_UNIT || e == ERROR_FILE_INVALID;
}

uint32_t SectorSize(HANDLE h) {
    DISK_GEOMETRY_EX g{};
    DWORD ret = 0;
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &g, sizeof g, &ret, nullptr) && g.Geometry.BytesPerSector >= 512 &&
        g.Geometry.BytesPerSector <= 4096 && !(g.Geometry.BytesPerSector & (g.Geometry.BytesPerSector - 1)))
        return g.Geometry.BytesPerSector;
    return 512;
}

// Запись образа по смещениям (файл открыт синхронно, смещение — в OVERLAPPED).
class ImgWriter {
public:
    ~ImgWriter() { close(); }
    bool open(const std::string& path, bool resume, DWORD& err) {
        h_ = CreateFileW(rio::LongPath(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, resume ? OPEN_ALWAYS : CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
        return true;
    }
    bool writeAt(uint64_t off, const uint8_t* b, size_t len, uint32_t& err) {
        while (len) {
            OVERLAPPED ov{};
            ov.Offset = (DWORD)off;
            ov.OffsetHigh = (DWORD)(off >> 32);
            DWORD n = 0, part = (DWORD)std::min<size_t>(len, 1u << 30);
            if (!WriteFile(h_, b, part, &n, &ov) || n == 0) { err = GetLastError(); return false; }
            off += n;
            b += n;
            len -= n;
        }
        return true;
    }
    bool flush() { return FlushFileBuffers(h_) != FALSE; }
    // Разреженный файл (NTFS): пропущенное не занимает места и не записывается нулями. Размер — сразу полный.
    bool makeSparse(uint64_t size) {
        DWORD ret = 0;
        if (!DeviceIoControl(h_, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ret, nullptr)) return false;
        return setLength(size);
    }
    bool setLength(uint64_t size) {
        LARGE_INTEGER s;
        s.QuadPart = (LONGLONG)size;
        return SetFilePointerEx(h_, s, nullptr, FILE_BEGIN) && SetEndOfFile(h_);
    }
    uint64_t length() {
        LARGE_INTEGER s{};
        return GetFileSizeEx(h_, &s) ? (uint64_t)s.QuadPart : 0;
    }
    void close() {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

bool ReadMap(const std::string& path, dimg::Map& m, std::vector<std::string>& comments, std::string& err) {
    std::vector<uint8_t> b;
    if (!ReadBytes(path, b, 64u << 20)) { err = "Файл карты не читается."; return false; }
    return m.parse(std::string(b.begin(), b.end()), err, &comments);
}
// Запись карты: во временный файл, затем замена — оборванная запись не портит прежнюю карту.
bool SaveMap(const std::string& path, const dimg::Map& m, const std::string& comment) {
    std::string tmp = path + ".tmp";
    if (!WriteText(tmp, m.text(comment), false)) return false;
    return MoveFileExW(rio::LongPath(tmp).c_str(), rio::LongPath(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}
// «Только занятое место»: всё, кроме свободных кластеров распознанных файловых систем (NTFS, FAT, exFAT).
// Служебные области, таблицы разделов, нераспознанные разделы и места между разделами читаются целиком.
// Свободные участки короче 2 МБ тоже читаются: подряд быстрее, чем с прыжками.
std::vector<std::pair<uint64_t, uint64_t>> UsedDomain(rio::Reader& dev, uint64_t size, bool volume, std::string& what, uint64_t& skipped) {
    auto rd = [&](uint64_t off, uint8_t* b, size_t len) {
        size_t got = 0;
        uint32_t e = 0;
        return dev.read(off, b, len, got, e) == rescue::kReadOk && got == len;
    };
    std::vector<std::pair<uint64_t, uint64_t>> freeRuns;
    const uint64_t kMinRun = 2ull << 20;
    auto addFs = [&](uint64_t base, uint64_t len, const std::string& label) {
        carve::Src src([&](uint64_t off, uint8_t* b, size_t n) { return off + n <= len && rd(base + off, b, n); }, len, 1u << 20);
        carve::Layout L = carve::DetectLayout(src, true);
        if (L.fs.empty() || !L.usedKnown || !L.unit) return;
        uint64_t runStart = UINT64_MAX, freeHere = 0;
        auto closeRun = [&](uint64_t u) {
            uint64_t a = base + L.start + runStart * L.unit, b = std::min(base + len, base + L.start + u * L.unit);
            if (b > a && b - a >= kMinRun) { freeRuns.push_back({a, b}); freeHere += b - a; }
            runStart = UINT64_MAX;
        };
        for (uint64_t u = 0; u < L.count;) {
            if ((u & 7) == 0 && u + 8 <= L.count && (u >> 3) < L.used.size()) {   // по байтам карты — быстро
                uint8_t byte = L.used[(size_t)(u >> 3)];
                if (byte == 0xFF) { if (runStart != UINT64_MAX) closeRun(u); u += 8; continue; }
                if (byte == 0x00) { if (runStart == UINT64_MAX) runStart = u; u += 8; continue; }
            }
            bool fr = !L.used_(u);
            if (fr && runStart == UINT64_MAX) runStart = u;
            if (!fr && runStart != UINT64_MAX) closeRun(u);
            ++u;
        }
        if (runStart != UINT64_MAX) closeRun(L.count);
        what += (what.empty() ? "" : ", ") + L.fs + (label.empty() ? "" : " (" + label + ")") + " — " + Tr(fmt("свободно %s", Bytes(freeHere).c_str()));
    };
    if (volume) addFs(0, size, "");
    else {
        ptab::Table t = ptab::Read(rd, size);
        for (const ptab::Part& pt : t.parts) addFs(pt.offset, pt.size, Tr(fmt("раздел %d", pt.index)));
        if (t.parts.empty()) addFs(0, size, "");   // диск без таблицы разделов (файловая система на весь диск)
    }
    std::sort(freeRuns.begin(), freeRuns.end());
    std::vector<std::pair<uint64_t, uint64_t>> dom;
    uint64_t pos = 0;
    skipped = 0;
    for (auto& f : freeRuns) {
        if (f.first < pos) continue;   // перекрытие (испорченная таблица разделов) — не пропускаем
        if (f.first > pos) dom.push_back({pos, f.first});
        skipped += f.second - f.first;
        pos = f.second;
    }
    if (freeRuns.empty()) return {};
    if (pos < size) dom.push_back({pos, size});
    return dom;
}

std::string SourceComment(const ImageSource& s) {
    return fmt("# Source: %s | %s | %llu bytes", s.path.c_str(), s.model.empty() ? "-" : s.model.c_str(), (unsigned long long)s.size);
}

}  // namespace

// Замер здоровья диска с ограничением времени: запрос к больному диску может зависнуть — тогда ждать не будем
// (поток остаётся ждать ответа сам по себе), а слежение выключится. hung — замер не уложился во время.
struct HealthJob {
    int disk = -1;
    bool ok = false;
    hw::Sample s;
    HANDLE done = nullptr;
};
static DWORD WINAPI HealthThread(LPVOID p) {
    auto* sp = (std::shared_ptr<HealthJob>*)p;   // своя ссылка: задание живо, пока поток не закончил
    std::shared_ptr<HealthJob> j = *sp;
    delete sp;
    j->ok = hw::DiskHealthRead(j->disk, j->s);
    SetEvent(j->done);
    return 0;
}
static bool HealthSample(int disk, hw::Sample& out, DWORD ms, bool& hung) {
    hung = false;
    auto j = std::shared_ptr<HealthJob>(new HealthJob, [](HealthJob* x) { if (x->done) CloseHandle(x->done); delete x; });
    j->disk = disk;
    j->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!j->done) return false;
    auto* arg = new std::shared_ptr<HealthJob>(j);
    HANDLE t = CreateThread(nullptr, 0, HealthThread, arg, 0, nullptr);
    if (!t) { delete arg; return false; }
    CloseHandle(t);
    if (WaitForSingleObject(j->done, ms) != WAIT_OBJECT_0) { hung = true; return false; }
    out = j->s;
    return j->ok;
}

// ---- источники ----------------------------------------------------------------------------------------------

std::vector<ImageSource> ImageListSources(std::string& err) {
    std::vector<ImageSource> out;
    std::vector<PartDisk> disks;
    if (!PartScan(disks, err)) return out;
    const Env& e = GetEnv();
    int sysDisk = (!e.isWinPE && !e.isWinRE && DriveOf(e.sysDrive)) ? VolumeDiskNumber(DriveOf(e.sysDrive)) : -1;
    for (const PartDisk& d : disks) {
        if (!d.size) continue;
        ImageSource s;
        s.path = fmt("\\\\.\\PhysicalDrive%d", d.number);
        s.model = d.model;
        s.size = d.size;
        s.disk = d.number;
        s.system = d.number == sysDisk;
        for (const PartItem& it : d.items) if (!it.free && it.hasVol) s.freeBytes += it.freeBytes;
        s.title = Tr(fmt("Диск %d — %s, %s", d.number, d.model.empty() ? "?" : d.model.c_str(), Bytes(d.size).c_str()));
        if (!d.style.empty()) s.title += " (" + d.style + ")";
        s.title += " " + Tr("— весь диск");
        if (s.system) s.title += " " + Tr("— с работающей Windows");
        out.push_back(s);
        for (const PartItem& it : d.items) {
            if (it.free || !it.letter) continue;
            ImageSource v = s;
            v.path = fmt("\\\\.\\%c:", it.letter);
            v.letter = it.letter;
            v.size = it.size;
            v.freeBytes = it.freeBytes;
            v.title = "      " + Tr(fmt("Том %c:", it.letter));
            if (!it.label.empty()) v.title += " " + it.label;
            v.title += " — " + (it.fs.empty() ? Tr("ФС не распознана") : it.fs) + ", " + Bytes(it.size) + " " + Tr(fmt("(диск %d)", d.number));
            out.push_back(v);
        }
    }
    if (out.empty() && err.empty()) err = "Диски не найдены (нужны права администратора).";
    return out;
}

std::string ImageFileName(const ImageSource& s) {
    if (s.letter) {
        wchar_t label[MAX_PATH + 1] = L"";
        UINT em = SetErrorMode(SEM_FAILCRITICALERRORS);
        GetVolumeInformationW(WRaw(DriveRoot(s.letter)).c_str(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0);
        SetErrorMode(em);
        std::string l = FilePart(U(label));
        return fmt("Volume_%c_", s.letter) + (l.empty() ? "" : l + "_") + ShortSize(s.size) + ".img";
    }
    // без номера диска: после перезагрузки или переподключения номер может смениться, а продолжить нужно тот же образ
    std::string m = FilePart(s.model);
    return (m.empty() ? fmt("Disk%d", s.disk) : "Disk_" + m) + "_" + ShortSize(s.size) + ".img";
}

std::string ImageSuggestDest(const ImageSource& s) {
    const Env& e = GetEnv();
    char sys = DriveOf(e.sysDrive), best = 0;
    uint64_t bestFree = 0;
    DWORD mask = GetLogicalDrives();
    for (int i = 2; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        char l = (char)('A' + i);
        if ((e.isWinPE || e.isWinRE) && l == sys) continue;
        UINT t = GetDriveTypeW(WRaw(DriveRoot(l)).c_str());
        if (t != DRIVE_FIXED && t != DRIVE_REMOVABLE) continue;
        if (s.disk >= 0 && VolumeDiskNumber(l) == s.disk) continue;
        ULARGE_INTEGER fr{};
        if (!GetDiskFreeSpaceExW(WRaw(DriveRoot(l)).c_str(), &fr, nullptr, nullptr)) continue;
        if (fr.QuadPart > bestFree) { bestFree = fr.QuadPart; best = l; }
    }
    return best ? DriveRoot(best) + "WinRepair_Rescue" : "";
}

std::string ImageCheck(const ImageOptions& o) {
    if (o.src.path.empty() || !o.src.size) return "Выберите диск или том, с которого снимать образ.";
    if (o.dstFolder.empty()) return "Укажите папку на другом физическом диске (внешний диск), куда записать образ.";
    char dl = DriveOf(o.dstFolder);
    if (!dl) return "Приёмник — папка на диске с буквой (например, E:\\WinRepair_Rescue).";
    UINT t = GetDriveTypeW(WRaw(DriveRoot(dl)).c_str());
    if (t == DRIVE_NO_ROOT_DIR || t == DRIVE_UNKNOWN) return "Диск приёмника " + DriveRoot(dl) + " не найден.";
    if (t == DRIVE_CDROM) return "Приёмник " + DriveRoot(dl) + " — CD/DVD: на него нельзя записывать.";
    const Env& e = GetEnv();
    if ((e.isWinPE || e.isWinRE) && DriveOf(e.sysDrive) == dl)
        return "Диск " + DriveRoot(dl) + " в WinPE/WinRE находится в памяти и очищается при перезагрузке. Выберите внешний диск.";
    if (o.src.letter == dl) return "Образ тома нельзя записать на этот же том.";
    int dn = VolumeDiskNumber(dl);
    if (o.src.disk >= 0 && dn == o.src.disk)
        return fmt("Приёмник %s находится на том же физическом диске (диск %d), с которого снимается образ.\n\nЗапись на больной диск может затереть то, что ещё можно спасти, и ускорить отказ. Выберите другой физический диск.",
                   DriveRoot(dl).c_str(), dn);
    wchar_t fs[32] = L"";
    UINT em = SetErrorMode(SEM_FAILCRITICALERRORS);
    GetVolumeInformationW(WRaw(DriveRoot(dl)).c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, 32);
    SetErrorMode(em);
    std::string fsName = U(fs);
    if ((fsName == "FAT32" || fsName == "FAT") && o.src.size >= (4ull << 30))
        return "Приёмник " + DriveRoot(dl) + " — " + fsName + ": эта файловая система не хранит файлы больше 4 ГБ, а образ займёт " + Bytes(o.src.size) +
               ".\n\nВыберите диск NTFS или exFAT.";
    uint64_t have = 0;
    if (o.resume) {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (GetFileAttributesExW(rio::LongPath(o.file).c_str(), GetFileExInfoStandard, &a)) have = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    }
    uint64_t need = o.src.size > have ? o.src.size - have : 0;
    if (o.usedOnly && fsName == "NTFS")   // разреженный файл: место — только под занятое (оценка по Windows; у тома без буквы она занижена)
        need = o.src.size > o.src.freeBytes + have ? o.src.size - o.src.freeBytes - have : 0;
    ULARGE_INTEGER fr{};
    if (GetDiskFreeSpaceExW(WRaw(DriveRoot(dl)).c_str(), &fr, nullptr, nullptr) && fr.QuadPart < need + (64ull << 20))
        return "На " + DriveRoot(dl) + " свободно " + Bytes(fr.QuadPart) + ", а для образа нужно " + Bytes(need) + ".\n\nОбраз — точная копия всего источника, включая пустое место. Выберите диск побольше.";
    return "";
}

std::string ImageResumeInfo(const ImageOptions& o) {
    if (GetFileAttributesW(rio::LongPath(o.file).c_str()) == INVALID_FILE_ATTRIBUTES) return "";
    dimg::Map m;
    std::vector<std::string> com;
    std::string err;
    if (GetFileAttributesW(rio::LongPath(o.file + ".map").c_str()) == INVALID_FILE_ATTRIBUTES || !ReadMap(o.file + ".map", m, com, err)) return "";
    if (m.size() != o.src.size) return "";
    uint64_t done = m.total(dimg::kDone), bad = m.total(dimg::kBad);
    return Tr(fmt("прочитано %s из %s (%d%%), плохих секторов: %s, ещё не читалось: %s", Bytes(done).c_str(), Bytes(m.size()).c_str(),
                  (int)(done * 100 / std::max<uint64_t>(1, m.size())), Bytes(bad).c_str(), Bytes(m.total(dimg::kUntried) + m.total(dimg::kNonScraped)).c_str()));
}

// ---- снятие образа ------------------------------------------------------------------------------------------

void ImageRun(Ctx& c, const ImageOptions& o) {
    std::string why = ImageCheck(o);
    if (!why.empty()) { c.error(why); return; }
    const ImageSource& s = o.src;
    c.info(fmt("Образ: %s, %s — источник только читается.", ((s.letter ? fmt("том %c:", s.letter) : fmt("диск %d", s.disk)) + (s.model.empty() ? "" : " (" + s.model + ")")).c_str(),
               Bytes(s.size).c_str()));
    c.info("Файл образа: " + o.file);
    if (s.system) c.warn("Снимается диск с работающей Windows: файлы меняются во время чтения, образ будет несогласованным. Надёжнее снимать из WinPE (вкладка «2 Не загружается» → загрузочная флешка).");
    // размер и логический сектор источника
    DWORD e = 0;
    HANDLE qh = CreateFileW(WRaw(s.path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (qh == INVALID_HANDLE_VALUE) {
        c.error("Не удалось открыть источник для чтения: " + ErrMsg(GetLastError()) + " (нужны права администратора).");
        return;
    }
    uint64_t size = rio::DeviceLength(qh);
    uint32_t logical = SectorSize(qh);
    CloseHandle(qh);
    if (!size) size = s.size;
    // дочитывание по 4 КБ (физический сектор современных дисков), если размер кратен; иначе — по логическому сектору
    uint32_t sector = size % 4096 == 0 ? 4096 : logical;
    rio::Reader dev(c, (DWORD)o.timeoutSec * 1000, logical);   // выравнивание чтения — по логическому сектору
    if (!dev.open(WRaw(s.path), e, true)) {
        c.error("Не удалось открыть источник для чтения: " + ErrMsg(e) + " (нужны права администратора).");
        return;
    }

    // карта: новая или продолжение
    std::string mapPath = o.file + ".map";
    dimg::Map m;
    std::string comment = std::string("# Mapfile. Created by ") + kAppName + " " + kAppVersion + " (GNU ddrescue format)\n" + SourceComment(s);
    if (o.resume && GetFileAttributesW(rio::LongPath(mapPath).c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::vector<std::string> com;
        std::string err;
        if (!ReadMap(mapPath, m, com, err)) { c.error("Карта не читается: " + mapPath + " — " + Tr(err)); return; }
        if (m.size() != size) {
            c.error(fmt("Карта %s — от источника другого размера (%s, а сейчас %s). Выберите тот же диск или начните новый образ.", mapPath.c_str(), Bytes(m.size()).c_str(), Bytes(size).c_str()));
            return;
        }
        for (auto& l : com) if (l.rfind("# Source:", 0) == 0 && l != SourceComment(s)) c.warn("В карте записан другой источник: " + l.substr(9) + " — проверьте, что выбран тот же диск (номер диска мог измениться).");
        c.info(fmt("Продолжение по карте: прочитано %s, плохих секторов %s, осталось %s.", Bytes(m.total(dimg::kDone)).c_str(), Bytes(m.total(dimg::kBad)).c_str(),
                   Bytes(m.total(dimg::kUntried) + m.total(dimg::kNonScraped)).c_str()));
        if (m.status == dimg::kDone) m.status = m.total(dimg::kNonScraped) ? dimg::kNonScraped : dimg::kDone;
        if (m.status == 'F' || m.status == 'G' || m.status == '-') m.status = m.total(dimg::kNonScraped) ? dimg::kNonScraped : dimg::kDone;   // прочие состояния ddrescue
    } else {
        m.init(size);
    }
    if (!rio::MkDirLong(o.dstFolder)) { c.error("Не удалось создать папку: " + o.dstFolder + " — " + ErrMsg(GetLastError())); return; }
    ImgWriter w;
    if (!w.open(o.file, o.resume, e)) {
        c.error("Не удалось создать файл образа: " + ErrMsg(e) + (e == ERROR_FILE_EXISTS ? " (файл уже есть — выберите «продолжить» или другую папку)" : ""));
        return;
    }
    if (!SaveMap(mapPath, m, comment)) { c.error("Не удалось записать карту: " + mapPath + " — " + ErrMsg(GetLastError())); return; }

    dimg::Params p;
    p.block = 1u << 20;
    p.sector = sector;
    p.retries = o.retries;
    p.scrape = o.scrape;
    p.fatal = DeviceGone;
    if (o.usedOnly) {
        std::string what;
        uint64_t skipped = 0;
        c.info("Только занятое место: читаю карты файловых систем источника…");
        p.domain = UsedDomain(dev, size, s.letter != 0, what, skipped);
        if (p.domain.empty())
            c.warn("Файловые системы источника не распознаны (или их карты не читаются) — читается весь источник.");
        else
            c.info(fmt("Только занятое место: будет прочитано %s из %s; пропускается свободное место (%s). Удалённые файлы из свободного места в образ не попадут.",
                       Bytes(dimg::DomainBytes(p, size)).c_str(), Bytes(size).c_str(), what.c_str()));
        if (!w.makeSparse(size) && !p.domain.empty())
            c.info("Приёмник не поддерживает разреженные файлы (не NTFS): пропущенное место будет записано нулями — чтение больного диска всё равно короче.");
    }
    // слежение за температурой и SMART источника (src/core/health_watch.h)
    hw::Watch watch;
    bool watching = false, watchHung = false;
    if (s.disk >= 0) {
        hw::Sample hs;
        bool hung = false;
        if (HealthSample(s.disk, hs, 5000, hung)) {
            watch.start(hs);
            watching = true;
            std::string cnt = hw::Watch::Counters(hs);
            if (hs.temp >= 0 && !cnt.empty())
                c.info(fmt("Слежение за диском: температура %d °C, SMART: %s. Пауза при %d °C, продолжение при %d °C.", hs.temp, cnt.c_str(), watch.limits().pause, watch.limits().resume));
            else if (hs.temp >= 0)
                c.info(fmt("Слежение за диском: температура %d °C (счётчики SMART недоступны). Пауза при %d °C, продолжение при %d °C.", hs.temp, watch.limits().pause, watch.limits().resume));
            else if (!cnt.empty())
                c.info("Слежение за диском: температура недоступна, SMART: " + cnt + ".");
            if (hs.predict) c.warn("SMART: диск сам предсказывает свой отказ — снимайте образ сейчас, не откладывая.");
            if (watch.paused()) c.warn(fmt("Диск уже горячий: %d °C — чтение начнётся, когда он остынет до %d °C. Обеспечьте обдув.", hs.temp, watch.limits().resume));
        } else {
            watchHung = hung;
            c.info(hung ? "Диск не ответил на запрос состояния (SMART) — слежение за температурой выключено, чтобы не мешать чтению."
                        : "Температура и SMART источника недоступны (часто так у USB-переходников) — слежение выключено. Следите, чтобы диск не перегревался.");
        }
    }
    std::vector<uint8_t> bufv(p.block + 65536);
    ULONGLONG t0 = GetTickCount64(), lastProg = 0, lastSave = t0, nextPoll = t0 + (watch.paused() ? 0 : 60000), pausedTotal = 0;
    uint64_t done0 = m.total(dimg::kDone), lastBad = m.total(dimg::kBad) + m.total(dimg::kNonScraped);
    auto passOf = [](const dimg::Map& mm) { return mm.status == dimg::kTrimming ? 3 : mm.status == dimg::kNonScraped ? 4 : mm.pass; };
    int lastPass = passOf(m);
    bool saveFail = false;
    auto poll = [&]() {   // очередной замер; true — слежение продолжается
        hw::Sample hs;
        bool hung = false;
        if (!HealthSample(s.disk, hs, 5000, hung)) {
            if (hung) {
                watching = false;
                watchHung = true;
                c.warn("Диск не ответил на запрос состояния (SMART) — слежение за температурой выключено, чтобы не мешать чтению.");
            }
            return watching;
        }
        for (auto& ev : watch.feed(hs)) {
            if (ev.warn) c.warn(ev.text);
            else c.info(ev.text);
        }
        return watching;
    };
    auto step = [&](const dimg::Map& mm) {
        ULONGLONG now = GetTickCount64();
        if (watching && now >= nextPoll) {
            nextPoll = now + 60000;
            poll();
            if (watching && watch.paused()) {   // перегрев: образ и карту — на диск, ждать остывания
                if (!w.flush() || !SaveMap(mapPath, mm, comment)) saveFail = true;
                ULONGLONG p0 = GetTickCount64();
                while (watching && watch.paused() && !c.cancelled()) {
                    Logger::I().progress(fmt("Пауза: диск перегрет (%d °C) — жду остывания до %d °C…", watch.last().temp, watch.limits().resume));
                    for (int i = 0; i < 15 && !c.cancelled(); ++i) Sleep(1000);
                    if (!c.cancelled()) poll();
                }
                pausedTotal += GetTickCount64() - p0;   // скорость и «осталось» — без времени паузы
                now = GetTickCount64();
                lastSave = now;
                nextPoll = now + 60000;
            }
        }
        int pass = passOf(mm);
        if (pass != lastPass && pass <= 4) {
            lastPass = pass;
            if (pass == 2) c.info("Проход 2: чтение мест, пропущенных после ошибок, с конца к началу (к плохому месту — с другой стороны) — " + Bytes(mm.total(dimg::kUntried)) + ".");
            if (pass == 3) c.info("Проход 3: края плохих мест — по секторам от краёв к середине, сначала всё читаемое рядом с ошибками — " + Bytes(mm.total(dimg::kNonScraped)) + ".");
            if (pass == 4 && p.scrape) c.info("Проход 4: дочитывание по секторам середин плохих мест — " + Bytes(mm.total(dimg::kNonScraped)) + ".");
        }
        uint64_t badNow = mm.total(dimg::kBad) + mm.total(dimg::kNonScraped);
        if (badNow > lastBad && now - lastProg >= 700) c.detail(fmt("Ошибки чтения около 0x%llX: нечитаемо всего %s", (unsigned long long)mm.pos, Bytes(badNow).c_str()));
        lastBad = badNow;
        if (now - lastSave >= 5000) {   // карта — только после сброса образа на диск
            lastSave = now;
            if (!w.flush() || !SaveMap(mapPath, mm, comment)) saveFail = true;
        }
        if (now - lastProg < 700) return;
        lastProg = now;
        uint64_t done = mm.total(dimg::kDone);
        double sec = (double)(now - t0 - pausedTotal) / 1000.0, rate = sec > 3 ? (double)(done - done0) / sec : 0;
        uint64_t doneAll = mm.total(dimg::kDone) + mm.total(dimg::kBad);
        uint64_t want0 = dimg::DomainBytes(p, size);
        uint64_t left = (want0 > doneAll ? want0 - doneAll : 0);
        std::string eta = rate > 1 && pass < 3 ? fmt(", осталось ~%d мин", (int)((double)left / rate / 60) + 1) : "";
        uint64_t want = dimg::DomainBytes(p, size);
        std::string temp = watching && watch.last().temp >= 0 ? fmt(", диск %d °C", watch.last().temp) : "";
        Logger::I().progress(fmt("Образ: %d%% — прочитано %s из %s, нечитаемо %s, проход %d%s%s", (int)(std::min(done, want) * 100 / std::max<uint64_t>(1, want)), Bytes(done).c_str(),
                                 Bytes(want).c_str(), Bytes(badNow).c_str(), pass, eta.c_str(), temp.c_str()));
    };
    dimg::Result r = dimg::Run([&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return dev.read(off, b, len, got, er); },
                               [&](uint64_t off, const uint8_t* b, size_t len, uint32_t& er) { return w.writeAt(off, b, len, er); }, m, p, bufv.data(), step);
    if (w.length() < size && !r.writeFailed) w.setLength(size);   // хвост за последней прочитанной областью — нули
    bool flushed = w.flush();
    w.close();
    if (!SaveMap(mapPath, m, comment) || !flushed || saveFail) c.warn("Карта или образ сохранились не полностью (ошибка записи в приёмник) — при продолжении часть данных будет прочитана заново.");
    ULONGLONG sec = (GetTickCount64() - t0) / 1000;
    uint64_t done = m.total(dimg::kDone), bad = m.total(dimg::kBad), ns = m.total(dimg::kNonScraped), un = m.total(dimg::kUntried);

    // SHA-256 образа (только когда образ закончен)
    std::string sha;
    if (o.hash && m.status == dimg::kDone && !r.cancelled && !r.deviceLost && !r.writeFailed) {
        c.info("Подсчёт SHA-256 образа…");
        rio::Reader hr(c, 60000);
        DWORD he = 0;
        uint32_t hrr = 0;
        if (hr.open(rio::LongPath(o.file), he)) {
            ULONGLONG lp = 0;
            int st = rescue::HashStream(size, [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) {
                int res = hr.read(off, b, len, got, er);
                ULONGLONG now = GetTickCount64();
                if (now - lp > 700) { lp = now; Logger::I().progress(fmt("SHA-256 образа: %d%%", (int)(off * 100 / std::max<uint64_t>(1, size)))); }
                return res;
            }, p.block, bufv.data(), sha, hrr);
            if (st == rescue::kReadOk) {
                std::string name = o.file.substr(o.file.find_last_of('\\') + 1);
                WriteText(o.file + ".sha256", sha + " *" + name + "\n", false);
            } else {
                sha.clear();
                if (st != rescue::kReadCancelled) c.warn("SHA-256 образа не посчитан: ошибка чтения приёмника " + ErrMsg(hrr) + ".");
            }
        }
    }

    // отчёт рядом с образом
    std::string rep;
    auto Add = [&](const std::string& line) { rep += Tr(line) + "\r\n"; };
    Add(std::string(kAppName) + " " + kAppVersion + " — образ диска (спасение данных)");
    Add("Дата: " + NiceNow() + "; время работы: " + fmt("%llu ч %llu мин", (unsigned long long)(sec / 3600), (unsigned long long)(sec / 60 % 60)));
    Add("Источник (только чтение): " + s.path + (s.model.empty() ? "" : " — " + s.model) + ", " + Bytes(size) + fmt(", сектор дочитывания %u байт", sector));
    Add("Образ: " + o.file);
    Add("Карта (формат GNU ddrescue): " + mapPath);
    if (r.cancelled) Add("ВНИМАНИЕ: остановлено пользователем — образ не закончен. Повторный запуск с тем же диском и папкой продолжит по карте.");
    if (r.deviceLost) Add("ВНИМАНИЕ: источник перестал отвечать (" + ErrMsg(r.lostErr) + ") — образ не закончен. Переподключите диск и продолжите по карте.");
    if (r.writeFailed) Add("ВНИМАНИЕ: ошибка записи в приёмник (" + ErrMsg(r.writeErr) + ") — образ не закончен.");
    Add("");
    Add("Прочитано: " + Bytes(done) + fmt(" (%.3f%%)", size ? (double)done * 100 / (double)size : 0.0));
    Add("Плохие секторы (в образе — нули): " + Bytes(bad));
    if (ns) Add("Не дочитано по секторам: " + Bytes(ns) + (p.scrape ? "" : " — дочитать можно позже, продолжив с включённым дочитыванием"));
    if (un && o.usedOnly && m.status == dimg::kDone) Add("Свободное место файловых систем не читалось (режим «только занятое место», в образе — нули): " + Bytes(un));
    else if (un) Add("Ещё не читалось: " + Bytes(un));
    Add(fmt("Ошибок чтения: %d, зависших чтений: %d.", r.readErrors, r.timeouts));
    if (watch.started()) {
        hw::Sample hs;   // последний замер — для строки «в конце» (без сообщений: чтение уже закончено)
        bool hung = false;
        if (watching && HealthSample(s.disk, hs, 5000, hung)) watch.feed(hs);
        for (auto& l : watch.summary()) Add(l);
    }
    if (watchHung) Add("Слежение за температурой и SMART выключено: диск не ответил на запрос состояния.");
    if (!sha.empty()) Add("SHA-256 образа: " + sha);
    Add("");
    Add("Искать удалённые файлы в образе: вкладка «5 Диски и данные» → «Найти удалённые файлы…» → в списке томов «Открыть файл образа…». Больной диск для этого больше не нужен.");
    auto areas = m.list();
    size_t nBad = 0;
    for (auto& a : areas) if (a.st == dimg::kBad || a.st == dimg::kNonScraped) ++nBad;
    if (nBad) {
        Add("");
        Add(fmt("== Нечитаемые области (%zu) ==", nBad));
        size_t k = 0;
        for (auto& a : areas) {
            if (a.st != dimg::kBad && a.st != dimg::kNonScraped) continue;
            if (++k > 300) { Add("… полный список — в файле карты."); break; }
            rep += fmt("0x%012llX  %s  %c\r\n", (unsigned long long)a.pos, Bytes(a.len).c_str(), a.st);
        }
    }
    std::string repPath = o.file.size() > 4 ? o.file.substr(0, o.file.size() - 4) + "_report.txt" : o.file + "_report.txt";
    WriteText(repPath, rep);

    if (r.cancelled) c.warn("Остановлено. Карта сохранена: повторный запуск «Создать образ диска…» с тем же диском и папкой продолжит с места остановки.");
    else if (r.deviceLost) c.error("Источник перестал отвечать (" + ErrMsg(r.lostErr) + "): отключился или завис. Переподключите диск (дайте ему остыть) и запустите снова — работа продолжится по карте.");
    else if (r.writeFailed) c.error("Ошибка записи образа: " + ErrMsg(r.writeErr) + (rio::DiskFull(r.writeErr) ? " — в приёмнике закончилось место." : ""));
    std::string sum = fmt("Образ: прочитано %s из %s, плохих секторов %s", Bytes(done).c_str(), Bytes(size).c_str(), Bytes(bad).c_str());
    uint64_t notRead = ns + (o.usedOnly && m.status == dimg::kDone ? 0 : un);
    if (notRead) sum += fmt(", не дочитано %s", Bytes(notRead).c_str());
    sum += ". Отчёт: " + repPath;
    if (m.status == dimg::kDone && !bad) c.ok(sum);
    else if (m.status == dimg::kDone) c.warn(sum);
    else c.info(sum);
}

// ---- подключение образа как диска -------------------------------------------------------------------------

namespace {

// virtdisk.dll загружается при первом подключении: в любой Windows 7+ и в WinPE, без библиотеки при сборке.
struct VStorType { ULONG DeviceId; GUID VendorId; };
struct VOpenParams { int Version; ULONG RWDepth; uint8_t pad[56]; };
struct VAttachParams { int Version; ULONG Reserved; uint8_t pad[24]; };
typedef DWORD(WINAPI* OpenVD_t)(VStorType*, PCWSTR, int, int, void*, HANDLE*);
typedef DWORD(WINAPI* AttachVD_t)(HANDLE, PSECURITY_DESCRIPTOR, int, ULONG, void*, LPOVERLAPPED);
typedef DWORD(WINAPI* PhysPath_t)(HANDLE, PULONG, PWSTR);
const int kVhdDevice = 2;                    // VIRTUAL_STORAGE_TYPE_DEVICE_VHD
const int kAccessRead = 0x000d0000;          // VIRTUAL_DISK_ACCESS_READ (ATTACH_RO | DETACH | GET_INFO)
const int kAttachReadOnly = 0x00000001;      // ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY

struct Attached {
    std::string img, vhdPath;    // исходный файл и путь, по которому подключён
    HANDLE h = INVALID_HANDLE_VALUE;
    bool link = false, renamed = false, footerAdded = false;
    uint64_t dataSize = 0;
    int disk = -1;
    std::string letters;
};
std::mutex g_attMx;
std::vector<Attached> g_att;

std::string LowerExt(const std::string& p) {
    size_t d = p.find_last_of('.'), s = p.find_last_of('\\');
    if (d == std::string::npos || (s != std::string::npos && d < s)) return "";
    std::string e = p.substr(d);
    for (auto& ch : e) ch = (char)tolower((unsigned char)ch);
    return e;
}
bool SameFile(const std::string& a, const std::string& b) {
    auto id = [](const std::string& p, BY_HANDLE_FILE_INFORMATION& i) {
        HANDLE h = CreateFileW(rio::LongPath(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool ok = GetFileInformationByHandle(h, &i) != FALSE;
        CloseHandle(h);
        return ok;
    };
    BY_HANDLE_FILE_INFORMATION x{}, y{};
    return id(a, x) && id(b, y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}
bool FileLen(const std::string& p, uint64_t& len) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(rio::LongPath(p).c_str(), GetFileExInfoStandard, &a)) return false;
    len = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    return true;
}
bool ReadTail(const std::string& p, uint64_t len, uint8_t* b) {
    if (len < 1024) return false;
    HANDLE h = CreateFileW(rio::LongPath(p).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED ov{};
    uint64_t off = len - 512;
    ov.Offset = (DWORD)off;
    ov.OffsetHigh = (DWORD)(off >> 32);
    DWORD n = 0;
    bool ok = ReadFile(h, b, 512, &n, &ov) && n == 512;
    CloseHandle(h);
    return ok;
}
// Дописать хвост (append) или срезать файл до len (cut).
bool AppendFooter(const std::string& p, uint64_t len, const uint8_t* f, DWORD& err) {
    HANDLE h = CreateFileW(rio::LongPath(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
    OVERLAPPED ov{};
    ov.Offset = (DWORD)len;
    ov.OffsetHigh = (DWORD)(len >> 32);
    DWORD n = 0;
    bool ok = WriteFile(h, f, 512, &n, &ov) && n == 512 && FlushFileBuffers(h);
    if (!ok) err = GetLastError();
    CloseHandle(h);
    return ok;
}
bool CutTo(const std::string& p, uint64_t len) {
    HANDLE h = CreateFileW(rio::LongPath(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER s;
    s.QuadPart = (LONGLONG)len;
    bool ok = SetFilePointerEx(h, s, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    CloseHandle(h);
    return ok;
}
// Вернуть файл в исходный вид: убрать ссылку / переименование, срезать свой хвост. Пусто — всё убрано,
// иначе — что не получилось (готовые фразы для журнала).
std::vector<std::string> Restore(Attached& a) {
    std::vector<std::string> why;
    if (a.link) {
        bool ok = false;
        for (int i = 0; i < 20 && !(ok = DeleteFileW(rio::LongPath(a.vhdPath).c_str()) != FALSE); ++i) Sleep(250);   // Windows отпускает файл не сразу
        if (!ok) why.push_back("Не удалена ссылка " + a.vhdPath + " — удалите её вручную (сам образ не пострадает).");
    }
    if (a.renamed) {
        bool ok = false;
        for (int i = 0; i < 20 && !(ok = MoveFileW(rio::LongPath(a.vhdPath).c_str(), rio::LongPath(a.img).c_str()) != FALSE); ++i) Sleep(250);
        if (!ok) why.push_back("Файл образа не переименован обратно: " + a.vhdPath + " — переименуйте его вручную в " + a.img + ".");
    }
    if (a.footerAdded && !CutTo(a.img, a.dataSize))
        why.push_back("Не снят служебный хвост VHD (512 байт) с " + a.img + " — он не мешает, но SHA-256 файла не совпадёт; подключите и отключите образ ещё раз.");
    return why;
}
std::string AttLine(const Attached& a) {
    return fmt("%s — диск %d, тома: %s", a.img.c_str(), a.disk, a.letters.empty() ? "без букв" : a.letters.c_str());
}
std::vector<std::string> DetachOne(Attached& a) {
    if (a.h != INVALID_HANDLE_VALUE) CloseHandle(a.h);   // подключение без «постоянного» флага: закрыли — диск отключён
    a.h = INVALID_HANDLE_VALUE;
    Sleep(500);
    return Restore(a);
}
std::string VolumesOf(int disk) {
    std::string s;
    DWORD mask = GetLogicalDrives();
    for (int i = 2; i < 26; ++i)
        if ((mask & (1u << i)) && VolumeDiskNumber((char)('A' + i)) == disk) s += (s.empty() ? "" : ", ") + std::string(1, (char)('A' + i)) + ":";
    return s;
}

}  // namespace

bool ImageHasVhdFooter(const std::string& img, uint64_t& dataSize, bool& ours) {
    uint64_t len = 0;
    uint8_t f[512];
    if (!FileLen(img, len) || !ReadTail(img, len, f)) return false;
    vhd::Info i = vhd::Parse(f, len);
    if (!i.ok || !i.fixed) return false;
    dataSize = i.size;
    ours = i.ours;
    return true;
}

void ImageAttach(Ctx& c, const std::string& img) {
    {
        std::lock_guard<std::mutex> lk(g_attMx);
        for (auto& a : g_att)
            if (a.img == img) { c.warn("Этот образ уже подключён: " + AttLine(a)); return; }
    }
    Attached a;
    a.img = img;
    uint64_t len = 0;
    if (!FileLen(img, len)) { c.error("Файл образа не найден: " + img); return; }
    bool ours = false;
    if (ImageHasVhdFooter(img, a.dataSize, ours)) {
        a.footerAdded = ours;   // хвост остался от прошлого раза (программа была закрыта аварийно) — снимем при отключении
    } else {
        a.dataSize = len;
        if (len % 512) { c.error(fmt("Размер образа (%llu байт) не кратен 512 — это не образ диска, подключить нельзя.", (unsigned long long)len)); return; }
        if (len > vhd::kMaxSize) {
            c.error("Образ больше 2040 ГБ: Windows подключает образы (VHD) только до этого размера. Ищите файлы в образе через «Найти удалённые файлы» → «Открыть файл образа».");
            return;
        }
        uint8_t f[512], id[16];
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        uint64_t t = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10000000ull;
        uint64_t y2000 = 12591158400ull;   // 2000-01-01 в секундах от 1601-01-01
        for (int i = 0; i < 16; ++i) id[i] = (uint8_t)((t >> (i % 8 * 8)) ^ (len >> (i * 3 % 56)) ^ (i * 37));
        vhd::MakeFooter(f, len, id, (uint32_t)(t > y2000 ? t - y2000 : 0));
        DWORD e = 0;
        if (!AppendFooter(img, len, f, e)) { c.error("Не удалось дописать служебный хвост VHD: " + ErrMsg(e) + " (файл занят или диск только для чтения)."); return; }
        a.footerAdded = true;
    }
    // Windows подключает только файлы .vhd: ссылка с этим именем (или временное переименование)
    if (LowerExt(img) == ".vhd") a.vhdPath = img;
    else {
        a.vhdPath = img + ".vhd";
        if (GetFileAttributesW(rio::LongPath(a.vhdPath).c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (SameFile(img, a.vhdPath)) a.link = true;   // ссылка осталась от прошлого раза
            else {
                Restore(a);
                c.error("Рядом уже есть другой файл " + a.vhdPath + " — переименуйте или удалите его и подключите снова.");
                return;
            }
        } else if (CreateHardLinkW(rio::LongPath(a.vhdPath).c_str(), rio::LongPath(img).c_str(), nullptr)) {
            a.link = true;
        } else if (MoveFileW(rio::LongPath(img).c_str(), rio::LongPath(a.vhdPath).c_str())) {
            a.renamed = true;   // не NTFS (exFAT): ссылок нет — файл на время подключения называется .vhd
        } else {
            DWORD e = GetLastError();
            Restore(a);
            c.error("Не удалось подготовить файл к подключению: " + ErrMsg(e));
            return;
        }
    }
    HMODULE vd = LoadLibraryW(L"virtdisk.dll");
    auto openVD = vd ? (OpenVD_t)GetProcAddress(vd, "OpenVirtualDisk") : nullptr;
    auto attachVD = vd ? (AttachVD_t)GetProcAddress(vd, "AttachVirtualDisk") : nullptr;
    auto physVD = vd ? (PhysPath_t)GetProcAddress(vd, "GetVirtualDiskPhysicalPath") : nullptr;
    if (!openVD || !attachVD || !physVD) {
        Restore(a);
        c.error("В этой Windows нет поддержки виртуальных дисков (virtdisk.dll). Ищите файлы в образе через «Найти удалённые файлы» → «Открыть файл образа».");
        return;
    }
    VStorType st{};
    st.DeviceId = kVhdDevice;
    st.VendorId = GUID{0xEC984AEC, 0xA0F9, 0x47E9, {0x90, 0x1F, 0x71, 0x41, 0x5A, 0x66, 0x34, 0x5B}};   // VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT
    std::wstring wp = rio::LongPath(a.vhdPath);
    if (wp.compare(0, 4, L"\\\\?\\") == 0 && wp.compare(0, 8, L"\\\\?\\UNC\\") != 0) wp = wp.substr(4);   // virtdisk — обычный путь
    VOpenParams op{};
    op.Version = 1;
    op.RWDepth = 1;
    DWORD r = openVD(&st, wp.c_str(), kAccessRead, 0, nullptr, &a.h);
    if (r != ERROR_SUCCESS) r = openVD(&st, wp.c_str(), kAccessRead, 0, &op, &a.h);
    if (r == ERROR_SUCCESS) {
        VAttachParams ap{};
        ap.Version = 1;
        r = attachVD(a.h, nullptr, kAttachReadOnly, 0, nullptr, nullptr);
        if (r == ERROR_INVALID_PARAMETER) r = attachVD(a.h, nullptr, kAttachReadOnly, 0, &ap, nullptr);
        if (r != ERROR_SUCCESS) { CloseHandle(a.h); a.h = INVALID_HANDLE_VALUE; }
    }
    if (r != ERROR_SUCCESS) {
        Restore(a);
        c.error("Windows не подключила образ: " + ErrMsg(r) + " (нужны права администратора).");
        return;
    }
    wchar_t phys[MAX_PATH] = L"";
    ULONG sz = sizeof phys;
    if (physVD(a.h, &sz, phys) == ERROR_SUCCESS) {
        std::wstring ps = phys;
        size_t k = ps.find(L"PhysicalDrive");
        if (k != std::wstring::npos) a.disk = _wtoi(ps.c_str() + k + 13);
    }
    // буквы томам Windows назначает сама — ждём, пока появятся и перестанут прибавляться
    std::string prev;
    ULONGLONG t0 = GetTickCount64(), stable = t0;
    while (a.disk >= 0 && GetTickCount64() - t0 < 15000 && !c.cancelled()) {
        Sleep(500);
        std::string cur = VolumesOf(a.disk);
        if (cur != prev) { prev = cur; stable = GetTickCount64(); }
        else if (!cur.empty() && GetTickCount64() - stable >= 2000) break;
    }
    a.letters = prev;
    std::string line = AttLine(a);
    {
        std::lock_guard<std::mutex> lk(g_attMx);
        g_att.push_back(a);
    }
    if (!a.letters.empty())
        c.ok("Образ подключён как диск только для чтения: " + line + ". Копируйте файлы «Копировать файлы с проверкой» (Откуда — " + a.letters.substr(0, 2) +
             "\\) или проводником. Отключить — кнопка «Подключить образ (.img) как диск…» ещё раз или выход из программы.");
    else
        c.warn("Образ подключён (" + line + "), но Windows не назначила томам буквы: раздел без файловой системы, BitLocker или NTFS, которой нужно восстановление журнала (на диске только для чтения оно невозможно). "
               "Ищите файлы через «Найти удалённые файлы» → «Открыть файл образа».");
}

void ImageDetachAll(Ctx* c) {
    std::vector<Attached> list;
    {
        std::lock_guard<std::mutex> lk(g_attMx);
        list.swap(g_att);
    }
    for (auto& a : list) {
        std::vector<std::string> why = DetachOne(a);
        if (!c) continue;
        if (why.empty()) c->ok("Образ отключён, файл возвращён в исходный вид: " + a.img);
        else {
            c->warn("Образ отключён: " + a.img);
            for (auto& w : why) c->warn(w);
        }
    }
    if (c && list.empty()) c->info("Подключённых образов нет.");
}

std::vector<std::string> ImageAttachedList() {
    std::vector<std::string> v;
    std::lock_guard<std::mutex> lk(g_attMx);
    for (auto& a : g_att) v.push_back(AttLine(a));
    return v;
}

}  // namespace wr
