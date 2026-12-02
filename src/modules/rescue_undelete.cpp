// Спасение данных, модуль C, уровень 1: поиск и восстановление удалённых файлов по записям файловой системы —
// NTFS по таблице $MFT, FAT12/16/32 и exFAT по записям каталогов (src/core/fat_dir.h).
//
// Том открывается только на чтение (\\.\X:, GENERIC_READ) — пути записи на него в коде нет.
// Сканирование: src/core/ntfs_mft.h (ScanVolume) поверх чтения с таймаутом (rescue_io.h).
// Восстановление: содержимое собирается по карте кластеров (ntfs::FileReader) и копируется ядром этапа 1
// (rescue::CopyStream): нечитаемые места — нули и карта диапазонов, SHA-256, перечитывание копии и сверка.
// Копия пишется в «имя.wrpart» и получает настоящее имя после сверки.
#include "rescue_undelete.h"
#include "rescue_io.h"
#include "rescue.h"
#include "../core/sha256.h"
#include "../core/fat_dir.h"
#include "../core/part_table.h"
#include "../core/verify.h"
#include "../core/lost_parts.h"
#include "rescue_image.h"   // хвост VHD у подключённого образа
#include "../ui_tools.h"   // UiConfirm

namespace wr {

namespace {

using namespace ntfs;

bool En() { return CurrentLang() == Lang::EN; }
std::string Bytes(uint64_t b) { return fmtBytes(b, En()); }
std::wstring VolPath(char l) { std::wstring p = L"\\\\.\\X:"; p[4] = (wchar_t)l; return p; }

// Имя файла/папки из NTFS → допустимое в Windows (POSIX-имена NTFS могут быть недопустимы для Win32).
std::string SafeName(std::string n) {
    for (auto& ch : n) {
        unsigned char u = (unsigned char)ch;
        if (u < 32 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') ch = '_';
    }
    while (!n.empty() && (n.back() == ' ' || n.back() == '.')) n.back() = '_';
    if (n.empty()) n = "_";
    std::string up = n;
    for (auto& ch : up) if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    std::string stem = up.substr(0, up.find('.'));
    static const char* reserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
                                     "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    for (auto* r : reserved) if (stem == r) { n = "_" + n; break; }
    return n;
}
std::string SafeRelDir(const std::string& dir) {
    std::string out, part;
    for (size_t i = 0; i <= dir.size(); ++i) {
        if (i == dir.size() || dir[i] == '\\') {
            if (!part.empty()) out += (out.empty() ? "" : "\\") + SafeName(part);
            part.clear();
        } else part += dir[i];
    }
    return out;
}
bool Exists(const std::string& p) { return GetFileAttributesW(rio::LongPath(p).c_str()) != INVALID_FILE_ATTRIBUTES; }
// "a.txt" → "a (2).txt", если имя занято (в той же папке могло быть удалено несколько файлов с одним именем).
std::string Unique(const std::string& dir, const std::string& name) {
    std::string p = rescue::JoinPath(dir, name);
    if (!Exists(p) && !Exists(p + ".wrpart")) return p;
    size_t dot = name.find_last_of('.');
    std::string stem = dot == std::string::npos || dot == 0 ? name : name.substr(0, dot), ext = dot == std::string::npos || dot == 0 ? "" : name.substr(dot);
    for (int i = 2; i < 100000; ++i) {
        p = rescue::JoinPath(dir, stem + fmt(" (%d)", i) + ext);
        if (!Exists(p) && !Exists(p + ".wrpart")) return p;
    }
    return p;
}

// Местное время (FAT, exFAT) → UTC для SetFileTime.
uint64_t LocalToUtc(uint64_t ft) {
    if (!ft) return 0;
    FILETIME l, u;
    l.dwLowDateTime = (DWORD)ft;
    l.dwHighDateTime = (DWORD)(ft >> 32);
    if (!LocalFileTimeToFileTime(&l, &u)) return 0;
    return ((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime;
}

void EnableBackupPrivilege() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeBackupPrivilege", &tp.Privileges[0].Luid)) AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(tok);
}

// Файл образа: имя без папки.
std::string FileName(const std::string& p) {
    size_t k = p.find_last_of("\\/");
    return k == std::string::npos ? p : p.substr(k + 1);
}
// Физический диск ("\\.\PhysicalDriveN") как источник найденных разделов: номер диска или −1.
int PhysDisk(const std::string& p) {
    const std::string pre = "\\\\.\\PhysicalDrive";
    return p.size() > pre.size() && !_strnicmp(p.c_str(), pre.c_str(), pre.size()) ? atoi(p.c_str() + pre.size()) : -1;
}
std::string ImgName(const UndeleteVolume& v) { return FileName(v.image) + (v.part ? fmt(", раздел %d", v.part) : ""); }
// Источник для сообщений: «на томе F:» / «в образе Disk1.img, раздел 2» / «на диске 1, найденный раздел 2»; метка для имён папок.
std::string Where(const UndeleteVolume& v) {
    if (v.letter) return fmt("на томе %c:", v.letter);
    int d = PhysDisk(v.image);
    return d >= 0 ? fmt("на диске %d, найденный раздел %d", d, v.part) : "в образе " + ImgName(v);
}
std::string What(const UndeleteVolume& v) {
    if (v.letter) return fmt("том %c:", v.letter);
    int d = PhysDisk(v.image);
    return d >= 0 ? fmt("диск %d, найденный раздел %d", d, v.part) : "образ " + ImgName(v);
}
std::string Tag(const UndeleteVolume& v) {
    if (v.letter) return std::string(1, v.letter);
    int d = PhysDisk(v.image);
    return d >= 0 ? fmt("Disk%d_part%d", d, v.part) : std::string("Image");
}

// Источник поиска и восстановления: том ("\\.\X:") или файл образа (раздел — со смещением). Только чтение.
class VolIn {
public:
    VolIn(Ctx& c, uint32_t align = 4096) : rd(c, 30000, align) {}
    bool open(const UndeleteVolume& v, std::string& err) {
        DWORD e = 0;
        if (v.letter) {
            std::string vol = std::string(1, v.letter) + ":";
            if (!rd.open(VolPath(v.letter), e, true)) { err = "Не удалось открыть том " + vol + " для чтения: " + ErrMsg(e) + " (нужны права администратора)."; return false; }
            len = rio::DeviceLength(rd.handle());
            if (!len) { err = "Не удалось узнать размер тома " + vol + ": " + ErrMsg(GetLastError()); return false; }
            return true;
        }
        bool dev = PhysDisk(v.image) >= 0;
        if (!rd.open(dev ? WRaw(v.image) : rio::LongPath(v.image), e, dev)) {
            err = dev ? "Не удалось открыть диск для чтения: " + ErrMsg(e) + " (нужны права администратора)." : "Не удалось открыть файл образа " + v.image + ": " + ErrMsg(e);
            return false;
        }
        base = v.offset;
        len = v.size;
        return true;
    }
    int read(uint64_t off, uint8_t* b, size_t n, size_t& got, uint32_t& er) { return rd.read(base + off, b, n, got, er); }
    rio::Reader rd;
    uint64_t base = 0, len = 0;
};

}  // namespace

// ---- тома ------------------------------------------------------------------------------------------------

std::vector<UndeleteVolume> UndeleteListVolumes() {
    std::vector<UndeleteVolume> out;
    DWORD mask = GetLogicalDrives();
    UINT em = SetErrorMode(SEM_FAILCRITICALERRORS);
    for (int i = 2; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        UndeleteVolume v;
        v.letter = (char)('A' + i);
        std::wstring root = std::wstring(1, (wchar_t)v.letter) + L":\\";
        v.type = GetDriveTypeW(root.c_str());
        if (v.type != DRIVE_FIXED && v.type != DRIVE_REMOVABLE) continue;
        wchar_t label[MAX_PATH + 1] = L"", fs[32] = L"";
        if (GetVolumeInformationW(root.c_str(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, fs, 32)) {
            v.label = U(label);
            v.fs = U(fs);
        }
        ULARGE_INTEGER fr{}, tot{};
        if (GetDiskFreeSpaceExW(root.c_str(), &fr, &tot, nullptr)) { v.size = tot.QuadPart; v.freeBytes = fr.QuadPart; }
        out.push_back(v);
    }
    SetErrorMode(em);
    return out;
}

std::string UndeleteVolumeText(const UndeleteVolume& v) {
    if (!v.letter && PhysDisk(v.image) >= 0) {   // раздел, найденный на физическом диске
        std::string s = Tr(fmt("Диск %d: найденный раздел %d", PhysDisk(v.image), v.part)) + "  " + Tr(fmt("(с %s)", Bytes(v.offset).c_str()));
        s += "  — " + (v.fs.empty() ? Tr("ФС не распознана") : v.fs) + ", " + Bytes(v.size);
        if (!v.partType.empty()) s += "  — " + Tr(v.partType);
        return s;
    }
    if (!v.letter) {   // файл образа (модуль B)
        std::string s = Tr("Образ:") + " " + FileName(v.image);
        if (v.part) s += "  " + Tr(fmt("раздел %d", v.part)) + (v.partType.empty() ? "" : " (" + Tr(v.partType) + ")");
        s += "  — " + (v.fs.empty() ? Tr("ФС не распознана") : v.fs) + ", " + Bytes(v.size);
        if (!UndeleteFsSupported(v.fs)) s += "  " + Tr("— только поиск по сигнатурам");
        return s;
    }
    std::string s = std::string(1, v.letter) + ":";
    if (!v.label.empty()) s += "  " + v.label;
    if (v.fs.empty()) return s + "  " + Tr("— не читается (заблокирован BitLocker или повреждён)");
    s += "  — " + v.fs;
    if (v.size) s += ", " + Tr(fmt("%s (свободно %s)", Bytes(v.size).c_str(), Bytes(v.freeBytes).c_str()));
    if (!UndeleteFsSupported(v.fs)) s += "  " + Tr("— не NTFS/FAT/exFAT: только поиск по сигнатурам");
    return s;
}

std::string UndeleteSourceName(const UndeleteVolume& v) {
    if (v.letter) return Tr(fmt("Том %c:", v.letter));
    int d = PhysDisk(v.image);
    return d >= 0 ? Tr(fmt("Диск %d, раздел %d:", d, v.part)) : Tr("Образ " + ImgName(v) + ":");
}
std::string UndeleteSourceRoot(const UndeleteVolume& v) { return v.letter ? std::string(1, v.letter) + ":\\" : "\\"; }

std::string UndeleteCheckDest(const UndeleteVolume& v, const std::string& dst0) {
    std::string dst = RescueCleanPath(dst0);
    if (v.letter) {
        RescueOptions o;
        o.src = std::string(1, v.letter) + ":\\";
        o.dst = dst;
        return RescueCheckPaths(o);
    }
    // образ: больной диск уже не участвует — нужен любой записываемый диск
    if (dst.empty()) return "Укажите папку, куда восстановить файлы.";
    char dl = dst.size() >= 2 && dst[1] == ':' ? (char)toupper((unsigned char)dst[0]) : 0;
    int pd = PhysDisk(v.image);   // раздел, найденный на диске: на этот же диск писать нельзя
    if (pd >= 0 && dl && VolumeDiskNumber(dl) == pd)
        return fmt("Приёмник %c:\\ находится на том же физическом диске (диск %d), где ищутся файлы. Запись туда может затереть то, что ещё можно восстановить. Выберите другой диск.", dl, pd);
    if (dl) {
        UINT t = GetDriveTypeW(WRaw(std::string(1, dl) + ":\\").c_str());
        if (t == DRIVE_NO_ROOT_DIR || t == DRIVE_UNKNOWN) return "Диск приёмника " + std::string(1, dl) + ":\\ не найден.";
        if (t == DRIVE_CDROM) return "Приёмник " + std::string(1, dl) + ":\\ — CD/DVD: на него нельзя записывать. Выберите флешку или внешний диск.";
    }
    return "";
}

// Файл образа: том целиком или разделы образа диска (MBR/GPT). Для каждого — файловая система по загрузочному сектору.
std::vector<UndeleteVolume> UndeleteOpenImage(const std::string& path, std::string& err) {
    std::vector<UndeleteVolume> out;
    HANDLE h = CreateFileW(rio::LongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = "Не удалось открыть файл образа: " + ErrMsg(GetLastError()); return out; }
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    uint64_t total = (uint64_t)sz.QuadPart;
    {   // образ подключали как диск: последние 512 байт — служебный хвост VHD, не данные
        uint64_t ds = 0;
        bool ours = false;
        if (ImageHasVhdFooter(path, ds, ours) && ds < total) total = ds;
    }
    auto rd = [&](uint64_t off, uint8_t* b, size_t len) {
        if (off + len > total) return false;
        LARGE_INTEGER o;
        o.QuadPart = (LONGLONG)off;
        DWORD n = 0;
        return SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, b, (DWORD)len, &n, nullptr) && n == len;
    };
    auto fsAt = [&](uint64_t off) -> std::string {
        uint8_t b[512];
        if (!rd(off, b, 512)) return "";
        switch (DetectFs(b, 512)) {
            case FsKind::Ntfs: return "NTFS";
            case FsKind::ExFat: return "exFAT";
            case FsKind::Fat: return U16(b + 0x16) == 0 ? "FAT32" : "FAT";
            case FsKind::BitLocker: return "BitLocker";
            default: return "";
        }
    };
    if (total < 4096) { CloseHandle(h); err = "Файл слишком мал для образа диска."; return out; }
    UndeleteVolume base;
    base.image = path;
    base.type = DRIVE_FIXED;
    std::string fs0 = fsAt(0);
    if (!fs0.empty()) {   // образ тома
        base.fs = fs0;
        base.size = total;
        out.push_back(base);
    } else {
        ptab::Table t = ptab::Read(rd, total);
        for (const ptab::Part& p : t.parts) {
            UndeleteVolume v = base;
            v.offset = p.offset;
            v.size = p.size;
            v.part = p.index;
            v.partType = p.name.empty() ? p.type : p.type + ", " + p.name;
            v.fs = fsAt(p.offset);
            if (v.partType == "MSR") continue;   // служебный раздел без файловой системы
            out.push_back(v);
        }
        if (out.empty()) {   // таблицы нет или она испорчена — весь файл, только сигнатуры
            base.size = total;
            out.push_back(base);
        }
    }
    CloseHandle(h);
    return out;
}

std::vector<UndeleteVolume> UndeleteFindLost(Ctx& c, const std::string& src) {
    std::vector<UndeleteVolume> out;
    int pd = PhysDisk(src);
    std::string what = pd >= 0 ? fmt("диск %d", pd) : "образ " + FileName(src);
    c.info("Поиск потерянных разделов: " + what + " (только чтение)…");
    rio::Reader rd(c, 30000, 4096);
    DWORD e = 0;
    if (!rd.open(pd >= 0 ? WRaw(src) : rio::LongPath(src), e, pd >= 0)) { c.error("Не удалось открыть для чтения: " + ErrMsg(e) + " (нужны права администратора)."); return out; }
    uint64_t size = 0;
    if (pd >= 0) size = rio::DeviceLength(rd.handle());
    else {
        LARGE_INTEGER sz{};
        if (GetFileSizeEx(rd.handle(), &sz)) size = (uint64_t)sz.QuadPart;
        uint64_t ds = 0;
        bool ours = false;
        if (ImageHasVhdFooter(src, ds, ours) && ds < size) size = ds;
    }
    if (!size) { c.error("Не удалось узнать размер: " + ErrMsg(GetLastError())); return out; }
    ULONGLONG last = 0, t0 = GetTickCount64();
    auto parts = lost::Search([&](uint64_t off, uint8_t* b, size_t len) {
        size_t got = 0;
        uint32_t er = 0;
        return rd.read(off, b, len, got, er) == rescue::kReadOk && got == len;
    }, size, [&](double d) {
        ULONGLONG now = GetTickCount64();
        if (now - last < 500) return;
        last = now;
        Logger::I().progress(fmt("Поиск потерянных разделов (%s): %d%%", what.c_str(), (int)(d * 100)));
    }, [&] { return c.cancelled(); });
    if (c.cancelled()) { c.warn("Поиск остановлен пользователем."); return out; }
    int n = 0;
    for (const lost::Part& p : parts) {
        UndeleteVolume v;
        v.image = src;
        v.offset = p.offset;
        v.size = p.size;
        v.fs = p.fs;
        v.part = ++n;
        v.partType = p.how;
        v.lost = true;
        v.type = DRIVE_FIXED;
        out.push_back(v);
        c.info(fmt("Раздел %d: с %s, %s, %s — %s%s", n, Bytes(p.offset).c_str(), Bytes(p.size).c_str(), p.fs.empty() ? "ФС не распознана" : p.fs.c_str(), p.how.c_str(),
                   p.truncated ? " (обрезан: выходит за конец диска)" : ""));
    }
    uint64_t sec = (GetTickCount64() - t0) / 1000;
    if (out.empty())
        c.warn(fmt("Разделы не найдены (%llu с). Если файловая система разрушена полностью — ищите файлы по сигнатурам: «Открыть файл образа» или том RAW, режим «По сигнатурам», «Весь том».", (unsigned long long)sec));
    else
        c.ok(fmt("Найдено разделов: %zu (%llu с). Они добавлены в список «Том» — выберите раздел и нажмите «Найти удалённые». Диск только читается.", out.size(), (unsigned long long)sec));
    return out;
}

bool UndeleteFsSupported(const std::string& fs) {
    return fs == "NTFS" || fs == "FAT" || fs == "FAT12" || fs == "FAT16" || fs == "FAT32" || fs == "exFAT";
}

std::string UndeleteTimeText(uint64_t ft) {
    if (!ft) return "";
    FILETIME f, l;
    f.dwLowDateTime = (DWORD)ft;
    f.dwHighDateTime = (DWORD)(ft >> 32);
    SYSTEMTIME s;
    if (!FileTimeToLocalFileTime(&f, &l) || !FileTimeToSystemTime(&l, &s)) return "";
    return fmt("%04u-%02u-%02u %02u:%02u", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute);
}

// Файлы в Корзине не удалены: для файловой системы это обычные файлы в X:\$Recycle.Bin\<SID>\$R…,
// поэтому поиск удалённых их не показывает. Подсказываем, если там что-то есть.
void RecycleBinNote(Ctx& c, char letter) {
    uint64_t n = 0, bytes = 0;
    std::wstring base = std::wstring(1, (wchar_t)letter) + L":\\$Recycle.Bin";
    WIN32_FIND_DATAW sd;
    HANDLE h1 = FindFirstFileW((base + L"\\*").c_str(), &sd);
    if (h1 == INVALID_HANDLE_VALUE) return;
    do {
        if (!(sd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(sd.cFileName, L".") || !wcscmp(sd.cFileName, L"..")) continue;
        WIN32_FIND_DATAW fd;
        HANDLE h2 = FindFirstFileW((base + L"\\" + sd.cFileName + L"\\$R*").c_str(), &fd);
        if (h2 == INVALID_HANDLE_VALUE) continue;
        do {
            ++n;
            bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        } while (FindNextFileW(h2, &fd));
        FindClose(h2);
    } while (FindNextFileW(h1, &sd));
    FindClose(h1);
    if (n)
        c.info(fmt("В Корзине тома %c: — объектов: %llu (%s). Они не удалены окончательно и поиском удалённых не видны: откройте Корзину и восстановите их оттуда.",
                   letter, (unsigned long long)n, Bytes(bytes).c_str()));
}

// ---- сканирование ----------------------------------------------------------------------------------------

void UndeleteScan(Ctx& c, const UndeleteVolume& v, std::shared_ptr<ScanResult> out) {
    const char letter = v.letter;
    std::string vol = std::string(1, letter) + ":";
    c.info("Поиск удалённых файлов " + Where(v) + " (записи файловой системы, только чтение)…");
    if (letter) {
        RecycleBinNote(c, letter);
        int ssd = rio::VolumeIsSsd(letter);
        if (ssd == 1)
            c.warn("Том " + vol + " на SSD: после удаления команда TRIM обычно стирает данные — файлы могут найтись, но восстановиться нулями. Проверьте также теневые копии и точки восстановления.");
    }
    VolIn in(c);
    if (!in.open(v, out->error)) { c.error(out->error); return; }
    rio::Reader& rd = in.rd;
    ULONGLONG last = 0, t0 = GetTickCount64();
    uint64_t readErrors = 0;
    VolRead vr = [&](uint64_t off, uint8_t* buf, size_t len) {
        size_t got = 0;
        uint32_t er = 0;
        int s = in.read(off, buf, len, got, er);
        if (s != rescue::kReadOk || got != len) { ++readErrors; return false; }
        return true;
    };
    uint8_t bs[512];
    FsKind kind = vr(0, bs, sizeof bs) ? DetectFs(bs, sizeof bs) : FsKind::Unknown;
    bool fat = kind == FsKind::Fat || kind == FsKind::ExFat;
    if (fat) {
        carve::Src src(vr, in.len, 64u << 10);   // папки разбросаны по тому: читаем небольшими блоками
        *out = fatdir::Scan(src, [&](double d) {
            ULONGLONG now = GetTickCount64();
            if (now - last < 400) return;
            last = now;
            Logger::I().progress(fmt("Чтение папок (%s): %d%%", What(v).c_str(), (int)(d * 100)));
        }, [&] { return c.cancelled(); });
    } else {
        *out = ScanVolume(vr, [&](double d) {
            ULONGLONG now = GetTickCount64();
            if (now - last < 400) return;
            last = now;
            Logger::I().progress(fmt("Чтение таблицы $MFT (%s): %d%%", What(v).c_str(), (int)(d * 100)));
        }, [&] { return c.cancelled(); });
    }
    if (!out->ok) {
        if (c.cancelled()) c.warn("Поиск остановлен пользователем.");
        else c.error(out->error);
        return;
    }
    const ScanStats& st = out->cat.st;
    size_t good = 0, part = 0, lost = 0;
    uint64_t goodBytes = 0;
    for (auto& f : out->cat.found) {
        if (f.state == State::Good || f.state == State::Resident) { ++good; goodBytes += f.size; }
        else if (f.state == State::Partial || f.state == State::Unknown) ++part;
        else ++lost;
    }
    if (fat) {
        c.info(fmt("Файловая система %s: просмотрено папок %llu, записей %llu; кластер %u байт; прочитано за %llu с.", out->fs.c_str(),
                   (unsigned long long)st.inUse, (unsigned long long)st.records, out->boot.clusterSize, (unsigned long long)((GetTickCount64() - t0) / 1000)));
        if (st.unread) c.warn(fmt("Не прочитано кластеров папок из-за ошибок диска: %llu — файлы из них не найдутся.", (unsigned long long)st.unread));
        if (!st.bitmapOk) c.warn("Таблица занятости кластеров не прочитана: шанс восстановления оценить нельзя (файлы показаны как «неизвестно»).");
        if (out->fs != "exFAT")
            c.info("FAT при удалении стирает цепочку кластеров и первую букву короткого имени (в списке — «_»): файл собирается подряд с первого кластера. "
                   "Если он был фрагментирован, середина окажется чужой — проверьте восстановленное; для фото и документов можно дополнительно запустить режим «По сигнатурам».");
    } else {
        c.info(fmt("Таблица $MFT: %s, записей %llu (занято %llu, свободно %llu); кластер %u байт; прочитано за %llu с.",
                   Bytes(out->mftBytes).c_str(), (unsigned long long)st.records, (unsigned long long)st.inUse, (unsigned long long)st.free,
                   out->boot.clusterSize, (unsigned long long)((GetTickCount64() - t0) / 1000)));
        if (st.bad || st.unread)
            c.warn(fmt("Повреждённых записей: %llu, не прочитано из-за ошибок диска: %llu — файлы из них не найдутся.", (unsigned long long)st.bad, (unsigned long long)st.unread));
        if (!st.bitmapOk) c.warn("$Bitmap не прочитан: шанс восстановления оценить нельзя (файлы показаны как «неизвестно»).");
    }
    if (rd.timeouts) c.warn(fmt("Зависших чтений (прервано по таймауту): %d — диск, возможно, неисправен.", rd.timeouts));
    std::string sum = fmt("Найдено удалённых файлов: %zu (высокий шанс: %zu на %s, частичный или неизвестно: %zu, перезаписано или не поддерживается: %zu); удалённых папок: %llu.",
                          out->cat.found.size(), good, Bytes(goodBytes).c_str(), part, lost, (unsigned long long)st.deletedDirs);
    if (out->cat.found.empty()) c.warn(sum + (fat ? " Записи удалённых файлов уже заняты новыми (или том форматировался) — попробуйте режим «По сигнатурам»."
                                                   : " Записи удалённых файлов уже заняты новыми — попробуйте режим «По сигнатурам»."));
    else c.ok(sum);
    (void)readErrors;
}

// ---- восстановление --------------------------------------------------------------------------------------

void UndeleteRecover(Ctx& c, const UndeleteVolume& v, const Boot& boot, const std::vector<Found>& items, const std::string& dst0, std::shared_ptr<std::string> outFolder) {
    std::string why = UndeleteCheckDest(v, dst0);
    if (!why.empty()) { c.error(why); return; }
    std::string dstRoot = RescueCleanPath(dst0);
    EnableBackupPrivilege();
    std::string root = rescue::JoinPath(dstRoot, fmt("WinRepair_Undelete_%s_%s", Tag(v).c_str(), Stamp().c_str()));
    if (!rio::MkDirLong(root)) { c.error("Не удалось создать папку в приёмнике: " + root + " — " + ErrMsg(GetLastError())); return; }
    *outFolder = root;
    uint64_t total = 0;
    for (auto& f : items) if (Recoverable(f)) total += f.size;
    ULARGE_INTEGER fr{};
    if (GetDiskFreeSpaceExW(WRaw(root + "\\").c_str(), &fr, nullptr, nullptr) && fr.QuadPart < total) {
        std::string q = fmt("В приёмнике свободно %s, а восстановить нужно %s.\n\nВсё не поместится. Продолжить?", Bytes(fr.QuadPart).c_str(), Bytes(total).c_str());
        if (!UiConfirm(W(q), 1)) { c.warn("Отменено: в приёмнике мало места."); return; }
    }
    c.info("Источник (только чтение): " + What(v));
    c.info("Восстанавливаю в: " + root);
    VolIn vin(c, boot.bytesPerSector);
    DWORD e = 0;
    std::string oerr;
    if (!vin.open(v, oerr)) { c.error(oerr); return; }
    auto volRead = [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return vin.read(off, b, len, got, er); };

    rescue::Params p;
    p.retries = 1;                     // удалённые данные на исправном томе читаются с первого раза; больной — бережём
    p.maxBadPerFile = 64ull << 20;
    const size_t cap = p.block + 65536;
    uint8_t* buf = (uint8_t*)VirtualAlloc(nullptr, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { c.error("Не хватает памяти для буфера."); return; }

    struct Row { std::string rel, result, sha, check; uint64_t size = 0; int chance = 0; };
    std::vector<Row> rows;
    std::vector<std::string> manifest;
    size_t nFull = 0, nPartial = 0, nZero = 0, nSkip = 0, nFail = 0, idx = 0, nTotal = items.size();
    size_t nChkOk = 0, nChkBad = 0, nChkNa = 0;   // проверка структуры восстановленных файлов
    uint64_t done = 0, goodB = 0, badB = 0;
    bool stopped = false, noSpace = false;
    ULONGLONG lastProg = 0, t0 = GetTickCount64();
    for (const Found& f : items) {
        if (c.cancelled()) { stopped = true; break; }
        ++idx;
        std::string relDir = SafeRelDir(f.dir);
        std::string rel = relDir.empty() ? SafeName(f.name) : relDir + "\\" + SafeName(f.name);
        Row row;
        row.rel = rel;
        row.size = f.size;
        row.chance = f.chance;
        if (!Recoverable(f)) {
            row.result = "пропущен: " + StateText(f);
            rows.push_back(row);
            ++nSkip;
            continue;
        }
        std::string dir = relDir.empty() ? root : rescue::JoinPath(root, relDir);
        if (!rio::MkDirLong(dir)) {
            row.result = "не создаётся папка в приёмнике: " + ErrMsg(GetLastError());
            rows.push_back(row);
            ++nFail;
            continue;
        }
        std::string dp = Unique(dir, SafeName(f.name)), tp = dp + ".wrpart";
        row.rel = dp.substr(root.size() + 1);
        rio::Writer wr;
        if (!wr.open(rio::LongPath(tp), e)) {
            row.result = "не создаётся в приёмнике: " + ErrMsg(e);
            rows.push_back(row);
            ++nFail;
            if (rio::DiskFull(e)) { noSpace = true; break; }
            continue;
        }
        bool nonZero = false;
        auto prog = [&](uint64_t fileDone) {
            ULONGLONG now = GetTickCount64();
            if (now - lastProg < 400) return;
            lastProg = now;
            int pct = total ? (int)((done + fileDone) * 100 / total) : 100;
            Logger::I().progress(fmt("Восстановление: %d%% — файл %zu из %zu", pct, idx, nTotal));
        };
        rescue::WriteFn wfn = [&](uint64_t, const uint8_t* b, size_t len, uint32_t& er) {
            if (!nonZero) for (size_t k = 0; k < len; ++k) if (b[k]) { nonZero = true; break; }
            return wr.write(b, len, er);
        };
        rescue::CopyResult r;
        if (f.resident) {
            uint32_t er = 0;
            r.size = f.data.size();
            if (!wfn(0, f.data.data(), f.data.size(), er)) { r.writeFailed = true; r.writeErr = er; }
            else { r.good = f.data.size(); r.sha = Sha256::of(f.data.data(), f.data.size()); }
        } else {
            r = rescue::CopyStream(f.size, FileReader(f, boot, volRead), wfn, p, buf, prog);
        }
        if (r.cancelled) { wr.close(); DeleteFileW(rio::LongPath(tp).c_str()); stopped = true; break; }
        if (r.writeFailed) {
            wr.close();
            DeleteFileW(rio::LongPath(tp).c_str());
            row.result = "ошибка записи в приёмник: " + ErrMsg(r.writeErr);
            rows.push_back(row);
            ++nFail;
            if (rio::DiskFull(r.writeErr)) { noSpace = true; break; }
            continue;
        }
        if (f.localTime) wr.finish(LocalToUtc(f.ctime), 0, LocalToUtc(f.mtime));   // FAT хранит местное время
        else wr.finish(f.ctime, 0, f.mtime);
        // сверка: копия перечитывается с приёмника и сравнивается по SHA-256
        std::string vsha;
        bool vOk = false;
        {
            rio::Reader vr(c, 30000);
            uint32_t ve = 0;
            DWORD oe = 0;
            if (vr.open(rio::LongPath(tp), oe)) {
                int st = rescue::HashStream(r.size, [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return vr.read(off, b, len, got, er); },
                                            p.block, buf, vsha, ve);
                if (st == rescue::kReadCancelled) { vr.close(); DeleteFileW(rio::LongPath(tp).c_str()); stopped = true; break; }
                vOk = st == rescue::kReadOk && vsha == r.sha;
            }
        }
        if (!MoveFileExW(rio::LongPath(tp).c_str(), rio::LongPath(dp).c_str(), 0)) {
            row.result = "копия оставлена как .wrpart: " + ErrMsg(GetLastError());
            rows.push_back(row);
            ++nFail;
            continue;
        }
        done += f.size;
        goodB += r.good;
        badB += r.bad;
        row.sha = r.sha;
        manifest.push_back(rescue::ManifestLine(r.sha, row.rel));
        if (!vOk) { row.result = "сверка копии не прошла — приёмник может быть неисправен"; ++nFail; c.error("Сверка не прошла: " + row.rel); }
        else if (f.size && !nonZero) { row.result = "только нули — данные уже стёрты (TRIM на SSD или перезапись)"; ++nZero; }
        else if (r.partial()) {
            row.result = "частично: не прочитано " + Bytes(r.bad) + " (нули) — " + rescue::RangesText(r.badRanges, 6);
            ++nPartial;
            c.warn("Частично: " + row.rel + " — не прочитано " + Bytes(r.bad));
        } else {
            row.result = f.state == State::Partial ? "восстановлен, но часть кластеров уже занята — содержимое может быть испорчено" : "восстановлен";
            ++nFull;
        }
        // проверка по структуре файла: у собранного «подряд» (FAT) или частично перезаписанного внутри может быть чужое
        if (vOk && nonZero) {
            rio::Reader cr(c, 30000);
            DWORD ce = 0;
            if (cr.open(rio::LongPath(dp), ce)) {
                verify::Verdict vd = verify::File([&](uint64_t off, uint8_t* b, size_t len) {
                    size_t got = 0;
                    uint32_t er = 0;
                    return cr.read(off, b, len, got, er) == rescue::kReadOk && got == len;
                }, r.size, f.name);
                if (vd.st == verify::St::Ok) { ++nChkOk; row.check = vd.note; }
                else if (vd.st == verify::St::Damaged) {
                    ++nChkBad;
                    row.check = "ПОВРЕЖДЁН: " + vd.note;
                    c.warn("Структура нарушена: " + row.rel + " — " + Tr(vd.note) + ".");
                } else { ++nChkNa; row.check = "не проверялся (формат без проверки)"; }
            }
        }
        c.detail(row.rel + " — " + row.result + (row.check.empty() ? "" : "; " + Tr(row.check)) + (row.sha.empty() ? "" : "; SHA-256 " + row.sha));
        rows.push_back(row);
    }
    VirtualFree(buf, 0, MEM_RELEASE);

    // отчёт, контрольные суммы, таблица — в папку восстановления (копия отчёта — в папку отчётов)
    ULONGLONG sec = (GetTickCount64() - t0) / 1000;
    std::string rep;
    auto Add = [&](const std::string& line) { rep += Tr(line) + "\r\n"; };
    Add(std::string(kAppName) + " " + kAppVersion + " — поиск удалённых файлов: восстановление по записям ФС (" +
        (!items.empty() && items[0].localTime ? std::string("FAT/exFAT, записи папок") : std::string("NTFS, таблица $MFT")) + ")");
    Add("Дата: " + NiceNow() + "; время работы: " + fmt("%llu мин %llu с", (unsigned long long)(sec / 60), (unsigned long long)(sec % 60)));
    Add("Источник (только чтение): " + What(v));
    Add("Приёмник: " + root);
    if (stopped) Add("ВНИМАНИЕ: работа остановлена пользователем — восстановлено не всё.");
    if (noSpace) Add("ВНИМАНИЕ: в приёмнике закончилось место — восстановлено не всё.");
    Add("");
    Add(fmt("Выбрано: %zu. Восстановлено: %zu. Частично (нечитаемое заменено нулями): %zu. Только нули (данные стёрты): %zu. Пропущено (перезаписан или не поддерживается): %zu. Ошибки: %zu.",
            nTotal, nFull, nPartial, nZero, nSkip, nFail));
    Add("Объём: прочитано " + Bytes(goodB) + ", не прочитано (нули) " + Bytes(badB) + ".");
    if (nChkOk || nChkBad || nChkNa)
        Add(fmt("Проверка структуры файлов: в порядке — %zu, ПОВРЕЖДЕНЫ (внутри чужие данные) — %zu, не проверялись (формат без проверки) — %zu.", nChkOk, nChkBad, nChkNa));
    Add("Контрольные суммы SHA-256 — в файле undelete.sha256 (формат sha256sum).");
    Add("Важно: у удалённого файла нельзя проверить, что содержимое — именно то, что было: если кластеры успели занять и освободить другие файлы, внутри может оказаться чужое. Откройте файлы и проверьте.");
    Add("");
    Add("== Файлы ==");
    for (auto& rw : rows) Add(rw.rel + " — " + Tr(rw.result) + (rw.check.empty() ? "" : "; " + Tr(rw.check)));
    std::string man;
    for (auto& m : manifest) man += m + "\n";
    std::string csv = Tr("Файл;Размер;Шанс, %;Результат;Проверка структуры;SHA-256") + "\r\n";
    for (auto& rw : rows) {
        std::string q = "\"";
        for (char ch : rw.rel) { if (ch == '"') q += '"'; q += ch; }
        q += "\"";
        std::string res = "\"";
        for (char ch : Tr(rw.result)) { if (ch == '"') res += '"'; res += ch; }
        res += "\"";
        std::string chk = "\"";
        for (char ch : Tr(rw.check)) { if (ch == '"') chk += '"'; chk += ch; }
        chk += "\"";
        csv += fmt("%s;%llu;%d;%s;%s;%s\r\n", q.c_str(), (unsigned long long)rw.size, rw.chance, res.c_str(), chk.c_str(), rw.sha.c_str());
    }
    bool wrote = WriteText(rescue::JoinPath(root, "undelete_report.txt"), rep) && WriteText(rescue::JoinPath(root, "undelete.sha256"), man, false) &&
                 WriteText(rescue::JoinPath(root, "undelete_files.csv"), csv);
    c.saveText("undelete_report.txt", rep);
    if (!wrote) c.warn("Не удалось записать отчёт в приёмник — копия отчёта есть в папке отчётов.");
    std::string sum = fmt("Восстановлено: %zu, частично: %zu, только нули: %zu, пропущено: %zu, ошибки: %zu.", nFull, nPartial, nZero, nSkip, nFail);
    if (stopped) c.warn("Остановлено пользователем. " + sum);
    else if (noSpace) c.error("В приёмнике закончилось место. " + sum);
    else if (nPartial || nZero || nFail || nChkBad) c.warn("Готово с замечаниями. " + sum);
    else c.ok("Готово. " + sum);
    if (nChkOk || nChkBad || nChkNa)
        c.info(fmt("Проверка структуры файлов: в порядке — %zu, ПОВРЕЖДЕНЫ (внутри чужие данные) — %zu, не проверялись (формат без проверки) — %zu.", nChkOk, nChkBad, nChkNa));
    if (nChkBad)
        c.warn("Повреждённые файлы на FAT обычно были фрагментированы (цепочка кластеров стёрта): для фото и документов попробуйте ещё режим «По сигнатурам» — он собирает файл по его структуре.");
    c.info("Результат и отчёт: " + root);
    if (nZero && nZero == nFull + nPartial + nZero)
        c.warn("Все восстановленные файлы — нули: данные на томе уже стёрты (обычно TRIM на SSD). Проверьте теневые копии, точки восстановления, облако и резервные копии.");
}


std::string UndeleteLocalTimeText(uint64_t ft) {
    if (!ft) return "";
    FILETIME f;
    f.dwLowDateTime = (DWORD)ft;
    f.dwHighDateTime = (DWORD)(ft >> 32);
    SYSTEMTIME s;
    if (!FileTimeToSystemTime(&f, &s)) return "";
    return fmt("%04u-%02u-%02u %02u:%02u", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute);
}

// ---- уровень 2: поиск по сигнатурам ----------------------------------------------------------------------

void CarveScan(Ctx& c, const UndeleteVolume& v, bool freeOnly, std::shared_ptr<carve::Result> out) {
    const char letter = v.letter;
    std::string vol = std::string(1, letter) + ":";
    c.info("Поиск по сигнатурам " + Where(v) + (freeOnly ? " — только свободное место" : " — весь том") + " (только чтение)…");
    if (letter) {
        RecycleBinNote(c, letter);
        if (rio::VolumeIsSsd(letter) == 1)
            c.warn("Том " + vol + " на SSD: после удаления TRIM обычно стирает данные — в свободном месте могут остаться одни нули.");
    }
    VolIn in(c);
    if (!in.open(v, out->error)) { c.error(out->error); return; }
    rio::Reader& rd = in.rd;
    uint64_t size = in.len;
    carve::Src src([&](uint64_t off, uint8_t* buf, size_t len) {
        size_t got = 0;
        uint32_t er = 0;
        return in.read(off, buf, len, got, er) == rescue::kReadOk && got == len;
    }, size);
    carve::Layout L = carve::DetectLayout(src, freeOnly);
    if (L.note.find("BitLocker") != std::string::npos) {
        out->error = letter ? "Том " + vol + " зашифрован BitLocker и заблокирован: в нём только шифрованные данные. Сначала разблокируйте его (вкладка «5 Диски и данные» → «BitLocker и драйверы хранилища»)."
                            : std::string("Раздел образа зашифрован BitLocker: без ключа в нём только шифрованные данные — файлы не найти.");
        c.error(out->error);
        return;
    }
    if (!L.note.empty()) c.warn(L.note);
    uint64_t toRead = L.usedKnown ? L.freeUnits * L.unit : L.count * L.unit;
    c.info(fmt("Файловая система: %s; шаг поиска %llu байт; читать: %s из %s.", L.fs.empty() ? "не распознана" : L.fs.c_str(), (unsigned long long)L.unit,
               Bytes(toRead).c_str(), Bytes(size).c_str()));
    ULONGLONG last = 0, t0 = GetTickCount64();
    *out = carve::Scan(src, L, [&](double d) {
        ULONGLONG now = GetTickCount64();
        if (now - last < 500) return;
        last = now;
        double sec = (double)(now - t0) / 1000.0;
        std::string eta = d > 0.01 && sec > 5 ? fmt(", осталось ~%d мин", (int)(sec / d * (1 - d) / 60) + 1) : "";
        Logger::I().progress(fmt("Поиск по сигнатурам (%s): %d%%%s", What(v).c_str(), (int)(d * 100), eta.c_str()));
    }, [&] { return c.cancelled(); });
    if (!out->ok) {
        if (c.cancelled()) c.warn("Поиск остановлен пользователем.");
        else c.error(out->error);
        return;
    }
    const carve::Stats& st = out->st;
    std::string by;
    for (auto& kv : st.byExt) by += (by.empty() ? "" : ", ") + kv.first + ": " + std::to_string(kv.second);
    uint64_t sec = (GetTickCount64() - t0) / 1000;
    c.info(fmt("Прочитано %s за %llu мин %llu с; заголовков: %llu, отброшено как не прошедшие проверку структуры: %llu.", Bytes(st.bytesScanned).c_str(),
               (unsigned long long)(sec / 60), (unsigned long long)(sec % 60), (unsigned long long)st.headers, (unsigned long long)st.rejected));
    if (st.readErrors) c.warn(fmt("Ошибок чтения: %d — нечитаемые места пропущены.", st.readErrors));
    if (rd.timeouts) c.warn(fmt("Зависших чтений (прервано по таймауту): %d — диск, возможно, неисправен.", rd.timeouts));
    if (out->hits.empty()) c.warn("По сигнатурам ничего не найдено. Если искали только в свободном месте — попробуйте «Весь том».");
    else c.ok(fmt("Найдено файлов по сигнатурам: %zu (%s).", out->hits.size(), by.c_str()));
}

void CarveRecover(Ctx& c, const UndeleteVolume& v, const std::vector<carve::Hit>& items, const std::string& dst0, std::shared_ptr<std::string> outFolder) {
    std::string why = UndeleteCheckDest(v, dst0);
    if (!why.empty()) { c.error(why); return; }
    std::string root = rescue::JoinPath(RescueCleanPath(dst0), fmt("WinRepair_Carve_%s_%s", Tag(v).c_str(), Stamp().c_str()));
    if (!rio::MkDirLong(root)) { c.error("Не удалось создать папку в приёмнике: " + root + " — " + ErrMsg(GetLastError())); return; }
    *outFolder = root;
    uint64_t total = 0;
    for (auto& h : items) total += h.len;
    ULARGE_INTEGER fr{};
    if (GetDiskFreeSpaceExW(WRaw(root + "\\").c_str(), &fr, nullptr, nullptr) && fr.QuadPart < total) {
        std::string q = fmt("В приёмнике свободно %s, а восстановить нужно %s.\n\nВсё не поместится. Продолжить?", Bytes(fr.QuadPart).c_str(), Bytes(total).c_str());
        if (!UiConfirm(W(q), 1)) { c.warn("Отменено: в приёмнике мало места."); return; }
    }
    c.info("Источник (только чтение): " + What(v));
    c.info("Восстанавливаю в: " + root);
    VolIn vol(c);
    DWORD e = 0;
    std::string oerr;
    if (!vol.open(v, oerr)) { c.error(oerr); return; }
    rescue::Params p;
    p.retries = 1;
    p.maxBadPerFile = 64ull << 20;
    uint8_t* buf = (uint8_t*)VirtualAlloc(nullptr, p.block + 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { c.error("Не хватает памяти для буфера."); return; }
    struct Row { std::string rel, result, sha, kind; uint64_t off = 0, size = 0; };
    std::vector<Row> rows;
    std::vector<std::string> manifest;
    size_t nFull = 0, nPartial = 0, nZero = 0, nFail = 0, idx = 0, nTotal = items.size();
    uint64_t done = 0, goodB = 0, badB = 0;
    bool stopped = false, noSpace = false;
    ULONGLONG lastProg = 0, t0 = GetTickCount64();
    for (const carve::Hit& h : items) {
        if (c.cancelled()) { stopped = true; break; }
        ++idx;
        Row row;
        row.kind = h.kind;
        row.off = h.off;
        row.size = h.len;
        std::string dir = rescue::JoinPath(root, h.ext);   // по папкам типов: jpg, pdf, docx…
        if (!rio::MkDirLong(dir)) { row.rel = h.ext + "\\" + h.name; row.result = "не создаётся папка в приёмнике: " + ErrMsg(GetLastError()); rows.push_back(row); ++nFail; continue; }
        std::string dp = Unique(dir, h.name), tp = dp + ".wrpart";
        row.rel = dp.substr(root.size() + 1);
        rio::Writer wr;
        if (!wr.open(rio::LongPath(tp), e)) {
            row.result = "не создаётся в приёмнике: " + ErrMsg(e);
            rows.push_back(row);
            ++nFail;
            if (rio::DiskFull(e)) { noSpace = true; break; }
            continue;
        }
        bool nonZero = false;
        rescue::ReadFn rfn = [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return vol.read(h.off + off, b, len, got, er); };
        rescue::WriteFn wfn = [&](uint64_t, const uint8_t* b, size_t len, uint32_t& er) {
            if (!nonZero) for (size_t k = 0; k < len; ++k) if (b[k]) { nonZero = true; break; }
            return wr.write(b, len, er);
        };
        rescue::CopyResult r = rescue::CopyStream(h.len, rfn, wfn, p, buf, [&](uint64_t fileDone) {
            ULONGLONG now = GetTickCount64();
            if (now - lastProg < 400) return;
            lastProg = now;
            Logger::I().progress(fmt("Восстановление: %d%% — файл %zu из %zu", total ? (int)((done + fileDone) * 100 / total) : 100, idx, nTotal));
        });
        if (r.cancelled) { wr.close(); DeleteFileW(rio::LongPath(tp).c_str()); stopped = true; break; }
        if (r.writeFailed) {
            wr.close();
            DeleteFileW(rio::LongPath(tp).c_str());
            row.result = "ошибка записи в приёмник: " + ErrMsg(r.writeErr);
            rows.push_back(row);
            ++nFail;
            if (rio::DiskFull(r.writeErr)) { noSpace = true; break; }
            continue;
        }
        uint64_t mt = 0;   // дата из файла (местное время) → UTC
        if (h.mtime) {
            FILETIME lf, uf;
            lf.dwLowDateTime = (DWORD)h.mtime;
            lf.dwHighDateTime = (DWORD)(h.mtime >> 32);
            if (LocalFileTimeToFileTime(&lf, &uf)) mt = ((uint64_t)uf.dwHighDateTime << 32) | uf.dwLowDateTime;
        }
        wr.finish(mt, 0, mt);
        std::string vsha;
        bool vOk = false;
        {
            rio::Reader vr(c, 30000);
            uint32_t ve = 0;
            DWORD oe = 0;
            if (vr.open(rio::LongPath(tp), oe)) {
                int st = rescue::HashStream(r.size, [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return vr.read(off, b, len, got, er); },
                                            p.block, buf, vsha, ve);
                if (st == rescue::kReadCancelled) { vr.close(); DeleteFileW(rio::LongPath(tp).c_str()); stopped = true; break; }
                vOk = st == rescue::kReadOk && vsha == r.sha;
            }
        }
        if (!MoveFileExW(rio::LongPath(tp).c_str(), rio::LongPath(dp).c_str(), 0)) {
            row.result = "копия оставлена как .wrpart: " + ErrMsg(GetLastError());
            rows.push_back(row);
            ++nFail;
            continue;
        }
        done += h.len;
        goodB += r.good;
        badB += r.bad;
        row.sha = r.sha;
        manifest.push_back(rescue::ManifestLine(r.sha, row.rel));
        if (!vOk) { row.result = "сверка копии не прошла — приёмник может быть неисправен"; ++nFail; c.error("Сверка не прошла: " + row.rel); }
        else if (!nonZero) { row.result = "только нули — данные уже стёрты (TRIM на SSD или перезапись)"; ++nZero; }
        else if (r.partial()) {
            row.result = "частично: не прочитано " + Bytes(r.bad) + " (нули) — " + rescue::RangesText(r.badRanges, 6);
            ++nPartial;
            c.warn("Частично: " + row.rel + " — не прочитано " + Bytes(r.bad));
        } else { row.result = "восстановлен"; ++nFull; }
        c.detail(row.rel + " — " + row.result + (row.sha.empty() ? "" : "; SHA-256 " + row.sha));
        rows.push_back(row);
    }
    VirtualFree(buf, 0, MEM_RELEASE);

    ULONGLONG sec = (GetTickCount64() - t0) / 1000;
    std::string rep;
    auto Add = [&](const std::string& line) { rep += Tr(line) + "\r\n"; };
    Add(std::string(kAppName) + " " + kAppVersion + " — поиск удалённых файлов: восстановление по сигнатурам");
    Add("Дата: " + NiceNow() + "; время работы: " + fmt("%llu мин %llu с", (unsigned long long)(sec / 60), (unsigned long long)(sec % 60)));
    Add("Источник (только чтение): " + What(v));
    Add("Приёмник: " + root);
    if (stopped) Add("ВНИМАНИЕ: работа остановлена пользователем — восстановлено не всё.");
    if (noSpace) Add("ВНИМАНИЕ: в приёмнике закончилось место — восстановлено не всё.");
    Add("");
    Add(fmt("Выбрано: %zu. Восстановлено: %zu. Частично (нечитаемое заменено нулями): %zu. Только нули (данные стёрты): %zu. Ошибки: %zu.", nTotal, nFull, nPartial, nZero, nFail));
    Add("Объём: прочитано " + Bytes(goodB) + ", не прочитано (нули) " + Bytes(badB) + ".");
    Add("Контрольные суммы SHA-256 — в файле carve.sha256 (формат sha256sum).");
    Add("Важно: у файлов, найденных по сигнатурам, нет имён и папок (имена f0000001.jpg и т. д. — по порядку на диске). Файл считается непрерывным: если он был фрагментирован, внутри может оказаться чужое — откройте и проверьте.");
    Add("");
    Add("== Файлы ==");
    for (auto& rw : rows) Add(rw.rel + " — " + rw.result);
    std::string man;
    for (auto& m : manifest) man += m + "\n";
    std::string csv = Tr("Файл;Тип;Смещение на томе;Размер;Результат;SHA-256") + "\r\n";
    auto q = [](const std::string& s) { std::string o = "\""; for (char ch : s) { if (ch == '"') o += '"'; o += ch; } return o + "\""; };
    for (auto& rw : rows)
        csv += fmt("%s;%s;%llu;%llu;%s;%s\r\n", q(rw.rel).c_str(), q(Tr(rw.kind)).c_str(), (unsigned long long)rw.off, (unsigned long long)rw.size, q(Tr(rw.result)).c_str(), rw.sha.c_str());
    bool wrote = WriteText(rescue::JoinPath(root, "carve_report.txt"), rep) && WriteText(rescue::JoinPath(root, "carve.sha256"), man, false) &&
                 WriteText(rescue::JoinPath(root, "carve_files.csv"), csv);
    c.saveText("carve_report.txt", rep);
    if (!wrote) c.warn("Не удалось записать отчёт в приёмник — копия отчёта есть в папке отчётов.");
    std::string sum = fmt("Восстановлено: %zu, частично: %zu, только нули: %zu, ошибки: %zu.", nFull, nPartial, nZero, nFail);
    if (stopped) c.warn("Остановлено пользователем. " + sum);
    else if (noSpace) c.error("В приёмнике закончилось место. " + sum);
    else if (nPartial || nZero || nFail) c.warn("Готово с замечаниями. " + sum);
    else c.ok("Готово. " + sum);
    c.info("Результат и отчёт: " + root);
}

}  // namespace wr
