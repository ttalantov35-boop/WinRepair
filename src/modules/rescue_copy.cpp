// Спасение данных, этап 1: копирование файлов с пропуском ошибок чтения и проверкой SHA-256.
//
// Источник открывается только на чтение (GENERIC_READ) — пути записи на него в коде нет.
// Чтение — без кэша Windows (FILE_FLAG_NO_BUFFERING), асинхронно, с таймаутом: зависшее на плохом месте
// чтение прерывается CancelIoEx, и одна плохая зона не останавливает всю работу. Логика блоков, деления,
// повторов и карты плохих диапазонов — в src/core/rescue_copy.h (покрыта тестами tests/test_rescue.cpp).
//
// Копия пишется во временный файл «имя.wrpart», после записи (и сверки) переименовывается в настоящее имя —
// так прерванная копия никогда не выглядит готовой. Повторный запуск пропускает уже скопированные файлы.
#include "rescue.h"
#include "../core/rescue_copy.h"
#include "../core/sha256.h"
#include "../core/vss_parse.h"
#include <mutex>
#include "../ui_tools.h"   // UiConfirm

namespace wr {

namespace {

using namespace rescue;

bool En() { return CurrentLang() == Lang::EN; }
std::string Bytes(uint64_t b) { return fmtBytes(b, En()); }

// "\\?\" — пути длиннее 260 символов (глубокие папки профилей) тоже открываются.
std::wstring LongPath(const std::string& p) {
    std::wstring w = WRaw(p);
    if (w.compare(0, 4, L"\\\\?\\") == 0) return w;
    if (w.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + w.substr(2);
    return L"\\\\?\\" + w;
}

bool IsShadowRoot(const std::string& p) {   // корень снимка: \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN[\]
    const std::string pre = "\\\\?\\GLOBALROOT\\Device\\";
    if (p.size() <= pre.size() || _strnicmp(p.c_str(), pre.c_str(), pre.size())) return false;
    size_t k = p.find('\\', pre.size());
    return k == std::string::npos || k == p.size() - 1;
}
bool IsDriveRoot(const std::string& p) { return (p.size() == 3 && p[1] == ':' && p[2] == '\\') || IsShadowRoot(p); }
char DriveLetter(const std::string& p) {
    if (p.size() >= 2 && p[1] == ':') { char c = p[0]; return (char)(c >= 'a' && c <= 'z' ? c - 32 : c); }
    return 0;
}
std::string DriveRoot(char l) { return std::string(1, l) + ":\\"; }

// Чтение файлов чужой (офлайн) Windows: права из её ACL на этом компьютере не действуют,
// привилегия резервного копирования позволяет читать файлы профилей без смены владельца.
void EnableBackupPrivilege() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeBackupPrivilege", &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(tok);
}

bool MkDirLong(const std::string& p) {
    if (IsDriveRoot(p)) return GetFileAttributesW(WRaw(p).c_str()) != INVALID_FILE_ATTRIBUTES;
    std::wstring lp = LongPath(p);
    if (CreateDirectoryW(lp.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return true;
    if (GetLastError() != ERROR_PATH_NOT_FOUND) return false;
    size_t k = p.find_last_of('\\');
    if (k == std::string::npos || k < 3) return false;
    if (!MkDirLong(p.substr(0, k))) return false;
    return CreateDirectoryW(lp.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

// ---- чтение с таймаутом ----------------------------------------------------------------------------------

class Reader {
public:
    Reader(const Ctx& c, DWORD timeoutMs) : c_(c), timeoutMs_(timeoutMs) {}
    ~Reader() { close(); }
    bool open(const std::wstring& path, DWORD& err) {
        path_ = path;
        h_ = openRaw(true);
        unbuffered_ = h_ != INVALID_HANDLE_VALUE;
        if (!unbuffered_) h_ = openRaw(false);   // ФС не умеет чтение без кэша — обычное чтение
        if (h_ == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
        ev_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev_) { err = GetLastError(); close(); return false; }
        return true;
    }
    void close() {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        if (ev_) CloseHandle(ev_);
        h_ = INVALID_HANDLE_VALUE;
        ev_ = nullptr;
    }
    // ReadFn для ядра. Без кэша длина округляется вверх до 4 КБ: ядро даёт смещения, кратные 4 КБ,
    // а буфер выровнен и вмещает округлённый хвост (см. CopyStream: блок кратен 4 КБ).
    int read(uint64_t off, uint8_t* buf, size_t len, size_t& got, uint32_t& err) {
        got = 0;
        err = 0;
        for (int attempt = 0; attempt < 2; ++attempt) {
            DWORD want = (DWORD)(unbuffered_ ? (len + 4095) & ~(size_t)4095 : len);
            OVERLAPPED ov{};
            ov.Offset = (DWORD)off;
            ov.OffsetHigh = (DWORD)(off >> 32);
            ov.hEvent = ev_;
            ResetEvent(ev_);
            DWORD n = 0;
            if (!ReadFile(h_, buf, want, nullptr, &ov)) {
                DWORD e = GetLastError();
                if (e == ERROR_HANDLE_EOF) return kReadOk;
                if (e == ERROR_INVALID_PARAMETER && unbuffered_ && attempt == 0) {   // сектор больше 4 КБ: без кэша не читается
                    if (!reopenBuffered()) { err = e; return kReadError; }
                    continue;
                }
                if (e != ERROR_IO_PENDING) { err = e; return kReadError; }
                ULONGLONG t0 = GetTickCount64();
                while (WaitForSingleObject(ev_, 200) == WAIT_TIMEOUT) {
                    bool stop = c_.cancelled();
                    if (stop || GetTickCount64() - t0 >= timeoutMs_) {
                        CancelIoEx(h_, &ov);
                        GetOverlappedResult(h_, &ov, &n, TRUE);
                        if (stop) { err = ERROR_OPERATION_ABORTED; return kReadCancelled; }
                        err = WAIT_TIMEOUT;
                        return kReadTimeout;
                    }
                }
            }
            // bWait=TRUE: событие уже сработало, возврат сразу; и OVERLAPPED не уходит со стека, пока чтение не закончено
            if (!GetOverlappedResult(h_, &ov, &n, TRUE)) {
                DWORD e = GetLastError();
                if (e == ERROR_HANDLE_EOF) return kReadOk;
                if (e == ERROR_INVALID_PARAMETER && unbuffered_ && attempt == 0) {
                    if (!reopenBuffered()) { err = e; return kReadError; }
                    continue;
                }
                err = e;
                return kReadError;
            }
            got = std::min((size_t)n, len);
            return kReadOk;
        }
        err = ERROR_INVALID_PARAMETER;
        return kReadError;
    }

private:
    HANDLE openRaw(bool noBuffering) {
        DWORD fl = FILE_FLAG_OVERLAPPED | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN | (noBuffering ? FILE_FLAG_NO_BUFFERING : 0);
        return CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, fl, nullptr);
    }
    bool reopenBuffered() {
        HANDLE h = openRaw(false);
        if (h == INVALID_HANDLE_VALUE) return false;
        CloseHandle(h_);
        h_ = h;
        unbuffered_ = false;
        return true;
    }
    const Ctx& c_;
    DWORD timeoutMs_;
    std::wstring path_;
    HANDLE h_ = INVALID_HANDLE_VALUE, ev_ = nullptr;
    bool unbuffered_ = false;
};

class Writer {
public:
    ~Writer() { close(); }
    bool open(const std::wstring& path, DWORD& err) {
        h_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) { err = GetLastError(); return false; }
        return true;
    }
    bool write(const uint8_t* buf, size_t len, uint32_t& err) {
        while (len) {
            DWORD n = 0, part = (DWORD)std::min<size_t>(len, 1u << 30);
            if (!WriteFile(h_, buf, part, &n, nullptr) || n == 0) { err = GetLastError(); return false; }
            buf += n;
            len -= n;
        }
        return true;
    }
    bool finish(const FILETIME& ct, const FILETIME& at, const FILETIME& wt) {
        bool ok = FlushFileBuffers(h_) != FALSE;
        SetFileTime(h_, &ct, &at, &wt);
        close();
        return ok;
    }
    void close() {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

// ---- список файлов ---------------------------------------------------------------------------------------

struct Item {
    std::string rel;   // путь относительно srcBase
    bool dir = false;
    uint64_t size = 0;
    DWORD attr = 0;
    FILETIME ct{}, at{}, wt{};
};
struct Note { std::string rel, text; };

bool SkipAtRoot(const std::string& lowerName, bool dir) {
    if (dir) return lowerName == "system volume information";   // теневые копии и служебные данные тома
    return lowerName == "pagefile.sys" || lowerName == "hiberfil.sys" || lowerName == "swapfile.sys" || lowerName == "dumpstack.log.tmp";
}

void Walk(const Ctx& c, const std::string& srcBase, bool srcIsRoot, std::vector<Item>& items, uint64_t& total,
          std::vector<Note>& problems, std::vector<std::string>& links, std::vector<std::string>& sysSkipped) {
    std::vector<std::string> stack{""};
    ULONGLONG last = 0;
    while (!stack.empty() && !c.cancelled()) {
        std::string rel = stack.back();
        stack.pop_back();
        std::string dir = rel.empty() ? srcBase : JoinPath(srcBase, rel);
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileExW(LongPath(JoinPath(dir, "*")).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (f == INVALID_HANDLE_VALUE) {
            DWORD e = GetLastError();
            if (e != ERROR_FILE_NOT_FOUND) problems.push_back({rel.empty() ? "." : rel, "папка не читается: " + ErrMsg(e)});
            continue;
        }
        std::vector<std::string> subdirs;
        do {
            std::wstring nm = fd.cFileName;
            if (nm == L"." || nm == L"..") continue;
            std::string name = U(nm), r = rel.empty() ? name : rel + "\\" + name;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (srcIsRoot && rel.empty() && SkipAtRoot(LowerAscii(name), isDir)) { sysSkipped.push_back(r); continue; }
            if (isDir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) { links.push_back(r); continue; }   // ссылка/junction: не идём (петли)
            Item it;
            it.rel = r;
            it.dir = isDir;
            it.attr = fd.dwFileAttributes;
            it.ct = fd.ftCreationTime;
            it.at = fd.ftLastAccessTime;
            it.wt = fd.ftLastWriteTime;
            if (!isDir) {
                it.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                total += it.size;
            } else subdirs.push_back(r);
            items.push_back(it);
            if (GetTickCount64() - last > 500) {
                last = GetTickCount64();
                Logger::I().progress(fmt("Составляю список файлов: %zu, %s…", items.size(), Bytes(total).c_str()));
            }
        } while (FindNextFileW(f, &fd));
        DWORD e = GetLastError();
        FindClose(f);
        if (e != ERROR_NO_MORE_FILES) problems.push_back({rel.empty() ? "." : rel, "список файлов папки прочитан не полностью: " + ErrMsg(e)});
        for (auto it = subdirs.rbegin(); it != subdirs.rend(); ++it) stack.push_back(*it);   // обход в естественном порядке
    }
}

bool SameTime(const FILETIME& a, const FILETIME& b) {   // ±2 с: FAT/exFAT хранят время с шагом 2 с
    uint64_t x = ((uint64_t)a.dwHighDateTime << 32) | a.dwLowDateTime, y = ((uint64_t)b.dwHighDateTime << 32) | b.dwLowDateTime;
    uint64_t d = x > y ? x - y : y - x;
    return d <= 20000000ull;
}

bool DiskFull(DWORD e) { return e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL; }

struct Partial { std::string rel; CopyResult r; };

}  // namespace

// ---- публичные функции -----------------------------------------------------------------------------------

std::string RescueCleanPath(const std::string& p0) {
    std::string p = trim(p0);
    while (!p.empty() && (p.front() == '"' || p.front() == ' ')) p.erase(p.begin());
    while (!p.empty() && (p.back() == '"' || p.back() == ' ')) p.pop_back();
    for (auto& ch : p) if (ch == '/') ch = '\\';
    if (p.empty()) return p;
    if (p.size() == 2 && p[1] == ':') p += "\\";
    std::wstring w = WRaw(p);
    DWORD n = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (n) {
        std::wstring out(n, L'\0');
        n = GetFullPathNameW(w.c_str(), n, &out[0], nullptr);
        out.resize(n);
        if (n) p = U(out);
    }
    while (p.size() > 3 && p.back() == '\\') p.pop_back();
    p = ShadowResolve(p);   // путь через папку-ссылку на снимок → путь в самом снимке (копирование без ограничений «тот же диск»)
    if (IsShadowRoot(p)) p += "\\";   // корень снимка открывается только с '\' на конце
    if (p.size() >= 1 && p[0] >= 'a' && p[0] <= 'z' && p.size() >= 2 && p[1] == ':') p[0] = (char)(p[0] - 32);
    return p;
}

std::string RescueCheckPaths(const RescueOptions& o) {
    std::string src = RescueCleanPath(o.src), dst = RescueCleanPath(o.dst);
    if (src.empty()) return "Укажите, откуда копировать: папку или файл.";
    if (GetFileAttributesW(LongPath(src).c_str()) == INVALID_FILE_ATTRIBUTES) {
        char l = DriveLetter(src);
        if (l) {   // диск есть, но не читается — чаще всего заблокирован BitLocker
            std::wstring root = WRaw(DriveRoot(l));
            wchar_t fs[32] = L"";
            UINT em = SetErrorMode(SEM_FAILCRITICALERRORS);
            UINT t = GetDriveTypeW(root.c_str());
            BOOL vi = GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, 32);
            SetErrorMode(em);
            if (t != DRIVE_NO_ROOT_DIR && t != DRIVE_UNKNOWN && !vi)
                return "Диск " + DriveRoot(l) + " не читается: он заблокирован BitLocker или не отформатирован (RAW).\n\nBitLocker: разблокируйте его ключом (вкладка «5 Диски и данные» → «BitLocker и драйверы хранилища»). RAW: файлы ищите через «Найти удалённые файлы…» в режиме «По сигнатурам», область «Весь том».";
        }
        return "Источник не найден: " + src + "\n\nПроверьте букву диска: в WinPE буквы часто другие (diskpart → list volume).";
    }
    if (dst.empty()) return "Укажите папку-приёмник на другом диске (флешка, внешний диск).";
    if (PathInside(src, dst)) return "Приёмник не может находиться внутри источника:\n" + dst;
    char sl = DriveLetter(src), dl = DriveLetter(dst);
    if (dl) {
        UINT t = GetDriveTypeW(WRaw(DriveRoot(dl)).c_str());
        if (t == DRIVE_NO_ROOT_DIR || t == DRIVE_UNKNOWN) return "Диск приёмника " + DriveRoot(dl) + " не найден.";
        if (t == DRIVE_CDROM) return "Приёмник " + DriveRoot(dl) + " — CD/DVD: на него нельзя записывать. Выберите флешку или внешний диск.";
        const Env& e = GetEnv();
        if ((e.isWinPE || e.isWinRE) && DriveLetter(e.sysDrive) == dl)
            return "Диск " + DriveRoot(dl) + " в WinPE/WinRE находится в памяти и очищается при перезагрузке — скопированное пропадёт. Выберите флешку или внешний диск.";
    }
    if (sl && dl) {
        if (sl == dl) return "Источник и приёмник на одном диске " + DriveRoot(sl) + ".\n\nЗапись на диск, с которого спасают данные, может затереть то, что ещё можно восстановить. Выберите другой диск.";
        int sn = VolumeDiskNumber(sl), dn = VolumeDiskNumber(dl);
        if (sn >= 0 && sn == dn)
            return fmt("Источник %s и приёмник %s — разделы одного физического диска (диск %d).\n\nЗапись на диск, с которого спасают данные, может затереть то, что ещё можно восстановить, и ускорить отказ. Выберите другой физический диск.",
                       DriveRoot(sl).c_str(), DriveRoot(dl).c_str(), sn);
    }
    return "";
}

std::string RescueSuggestDest(const std::string& src) {
    char sl = DriveLetter(RescueCleanPath(src));
    int sn = sl ? VolumeDiskNumber(sl) : -1;
    const Env& e = GetEnv();
    char sys = DriveLetter(e.sysDrive);
    char best = 0;
    uint64_t bestFree = 0;
    DWORD mask = GetLogicalDrives();
    for (int i = 2; i < 26; ++i) {   // без A: и B:
        if (!(mask & (1u << i))) continue;
        char l = (char)('A' + i);
        if (l == sl || ((e.isWinPE || e.isWinRE) && l == sys)) continue;
        UINT t = GetDriveTypeW(WRaw(DriveRoot(l)).c_str());
        if (t != DRIVE_FIXED && t != DRIVE_REMOVABLE) continue;
        if (sn >= 0 && VolumeDiskNumber(l) == sn) continue;
        ULARGE_INTEGER fr{};
        if (!GetDiskFreeSpaceExW(WRaw(DriveRoot(l)).c_str(), &fr, nullptr, nullptr)) continue;
        if (fr.QuadPart > bestFree) { bestFree = fr.QuadPart; best = l; }
    }
    return best ? DriveRoot(best) + "WinRepair_Rescue" : "";
}

void RescueCopyRun(Ctx& c, const RescueOptions& o0) {
    RescueOptions o = o0;
    o.src = RescueCleanPath(o.src);
    o.dst = RescueCleanPath(o.dst);
    std::string why = RescueCheckPaths(o);
    if (!why.empty()) { c.error(why); return; }
    EnableBackupPrivilege();
    ULONGLONG t0 = GetTickCount64();

    Params p;
    p.block = 1u << 20;
    p.minBlock = 4096;
    p.retries = std::max(0, std::min(10, o.retries));
    p.maxBadPerFile = o.maxBadPerFile;
    DWORD timeoutMs = (DWORD)std::max(5, std::min(600, o.timeoutSec)) * 1000;

    c.info("Источник (только чтение): " + o.src);
    c.info("Приёмник: " + o.dst);
    c.info(fmt("Параметры: блок 1 МБ, деление до 4 КБ, повторов %d, таймаут чтения %d с, лимит нечитаемого на файл: %s, сверка копии: %s, уже скопированные: %s.",
               p.retries, (int)(timeoutMs / 1000), p.maxBadPerFile ? Bytes(p.maxBadPerFile).c_str() : "без лимита",
               o.verify ? "да" : "нет", o.overwrite ? "перезаписывать" : "пропускать"));

    // 1. список файлов
    DWORD sa = GetFileAttributesW(LongPath(o.src).c_str());
    bool single = !(sa & FILE_ATTRIBUTE_DIRECTORY);
    std::string srcBase, dstBase = o.dst;
    std::vector<Item> items;
    std::vector<Note> problems, failed, verifyBad;
    std::vector<std::string> links, sysSkipped;
    uint64_t total = 0;
    if (single) {
        size_t k = o.src.find_last_of('\\');
        srcBase = o.src.substr(0, k);
        if (srcBase.size() == 2) srcBase += "\\";
        WIN32_FILE_ATTRIBUTE_DATA ad{};
        if (!GetFileAttributesExW(LongPath(o.src).c_str(), GetFileExInfoStandard, &ad)) { c.error("Источник не читается: " + ErrMsg(GetLastError())); return; }
        Item it;
        it.rel = o.src.substr(k + 1);
        it.size = ((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
        it.attr = ad.dwFileAttributes;
        it.ct = ad.ftCreationTime;
        it.at = ad.ftLastAccessTime;
        it.wt = ad.ftLastWriteTime;
        total = it.size;
        items.push_back(it);
    } else {
        srcBase = o.src;
        dstBase = JoinPath(o.dst, LeafName(o.src));
        c.info("Составляю список файлов…");
        Walk(c, srcBase, IsDriveRoot(o.src), items, total, problems, links, sysSkipped);
        if (c.cancelled()) { c.warn("Остановлено пользователем при составлении списка. Ничего не скопировано."); return; }
    }
    size_t nFiles = 0;
    for (auto& it : items) if (!it.dir) ++nFiles;
    c.info(fmt("Найдено файлов: %zu, папок: %zu, объём: %s.", nFiles, items.size() - nFiles, Bytes(total).c_str()));
    // фильтр «только документы и фото»: папки создаются по мере надобности, пустых не будет
    size_t nFiltered = 0;
    uint64_t filteredBytes = 0;
    if (o.onlyDocs && !single) {
        std::vector<Item> keep;
        for (auto& it : items) {
            if (it.dir) continue;
            if (IsDocOrPhoto(it.rel)) keep.push_back(it);
            else { ++nFiltered; filteredBytes += it.size; }
        }
        items.swap(keep);
        total -= filteredBytes;
        nFiles = items.size();
        c.info(fmt("Только документы и фото: копируется %zu файлов (%s); остальные пропущены: %zu (%s).", nFiles, Bytes(total).c_str(), nFiltered, Bytes(filteredBytes).c_str()));
    }
    // порядок: сначала папки, затем файлы по важности (документы → фото → прочее → видео → программы), внутри — мелкие вперёд
    if (o.priority && !single) {
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            if (a.dir != b.dir) return a.dir;
            if (a.dir) return false;
            int pa = RescuePriority(a.rel), pb = RescuePriority(b.rel);
            return pa != pb ? pa < pb : a.size < b.size;
        });
        c.info("Порядок: сначала документы и почта, затем фото, прочее, видео, программы; внутри группы — мелкие файлы вперёд.");
    }
    for (auto& pr : problems) c.warn(pr.rel + " — " + pr.text);
    if (!links.empty()) c.info(fmt("Ссылок на папки (junction/symlink) пропущено: %zu — они ведут в другие папки; список — в отчёте.", links.size()));
    if (!sysSkipped.empty()) c.info(fmt("Служебных файлов тома пропущено: %zu (файл подкачки, гибернации, System Volume Information).", sysSkipped.size()));

    // 2. место в приёмнике
    if (!MkDirLong(dstBase)) { c.error("Не удалось создать папку в приёмнике: " + dstBase + " — " + ErrMsg(GetLastError())); return; }
    ULARGE_INTEGER fr{};
    if (GetDiskFreeSpaceExW(WRaw(dstBase.back() == '\\' ? dstBase : dstBase + "\\").c_str(), &fr, nullptr, nullptr) && fr.QuadPart < total) {
        std::string q = fmt("В приёмнике свободно %s, а скопировать нужно %s.\n\nВсё не поместится: копирование остановится, когда место закончится.\nПродолжить?",
                            Bytes(fr.QuadPart).c_str(), Bytes(total).c_str());
        if (!UiConfirm(W(q), 1)) { c.warn("Отменено: в приёмнике мало места."); return; }
    }

    // 3. копирование
    uint8_t* buf = (uint8_t*)VirtualAlloc(nullptr, p.block, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);   // выровнен по странице (нужно для чтения без кэша)
    if (!buf) { c.error("Не хватает памяти для буфера копирования."); return; }
    std::vector<std::string> manifest;
    std::vector<Partial> partials;
    size_t nFull = 0, nSame = 0, idx = 0;
    uint64_t done = 0, goodBytes = 0, badBytes = 0;
    int dirFail = 0;
    bool stopped = false, noSpace = false;
    ULONGLONG lastProg = 0;
    std::string relPrefix = single ? "" : LeafName(o.src) + "\\";   // пути в манифесте — от папки-приёмника
    for (auto& it : items) {
        if (c.cancelled()) { stopped = true; break; }
        std::string dp = JoinPath(dstBase, it.rel);
        if (it.dir) {
            if (!MkDirLong(dp)) { ++dirFail; failed.push_back({it.rel + "\\", "папка не создаётся в приёмнике: " + ErrMsg(GetLastError())}); }
            continue;
        }
        ++idx;
        if (o.onlyDocs && !single) {   // папки не создавались заранее
            size_t k = dp.find_last_of('\\');
            if (k != std::string::npos && !MkDirLong(dp.substr(0, k))) {
                failed.push_back({it.rel, "папка не создаётся в приёмнике: " + ErrMsg(GetLastError())});
                done += it.size;
                continue;
            }
        }
        std::string sp = JoinPath(srcBase, it.rel), tp = dp + ".wrpart";
        auto prog = [&](uint64_t fileDone) {
            ULONGLONG now = GetTickCount64();
            if (now - lastProg < 400) return;
            lastProg = now;
            uint64_t all = done + fileDone;
            int pct = total ? (int)(all * 100 / total) : 100;
            Logger::I().progress(fmt("Копирование: %d%% — %s из %s, файл %zu из %zu", pct, Bytes(all).c_str(), Bytes(total).c_str(), idx, nFiles));
        };
        prog(0);
        if (!o.overwrite) {
            WIN32_FILE_ATTRIBUTE_DATA ad{};
            if (GetFileAttributesExW(LongPath(dp).c_str(), GetFileExInfoStandard, &ad) && !(ad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                (((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow) == it.size && SameTime(ad.ftLastWriteTime, it.wt)) {
                ++nSame;
                done += it.size;
                c.detail("Уже скопирован (тот же размер и дата): " + it.rel);
                continue;
            }
        }
        Reader rd(c, timeoutMs);
        DWORD e = 0;
        if (!rd.open(LongPath(sp), e)) {
            failed.push_back({it.rel, "не открывается: " + ErrMsg(e)});
            c.warn("Не скопирован: " + it.rel + " — не открывается: " + ErrMsg(e));
            done += it.size;
            continue;
        }
        Writer wr;
        if (!wr.open(LongPath(tp), e)) {
            failed.push_back({it.rel, "не создаётся в приёмнике: " + ErrMsg(e)});
            c.warn("Не скопирован: " + it.rel + " — не создаётся в приёмнике: " + ErrMsg(e));
            done += it.size;
            if (DiskFull(e)) { noSpace = true; break; }
            continue;
        }
        ReadFn rfn = [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return rd.read(off, b, len, got, er); };
        WriteFn wfn = [&](uint64_t, const uint8_t* b, size_t len, uint32_t& er) { return wr.write(b, len, er); };
        CopyResult r = CopyStream(it.size, rfn, wfn, p, buf, prog);
        rd.close();
        if (r.cancelled) { wr.close(); DeleteFileW(LongPath(tp).c_str()); stopped = true; break; }
        if (r.writeFailed) {
            wr.close();
            DeleteFileW(LongPath(tp).c_str());
            failed.push_back({it.rel, "ошибка записи в приёмник: " + ErrMsg(r.writeErr)});
            c.warn("Не скопирован: " + it.rel + " — ошибка записи в приёмник: " + ErrMsg(r.writeErr));
            done += it.size;
            if (DiskFull(r.writeErr)) { noSpace = true; break; }
            continue;
        }
        if (!wr.finish(it.ct, it.at, it.wt)) c.warn("Приёмник не подтвердил запись на диск (FlushFileBuffers): " + it.rel);
        goodBytes += r.good;
        badBytes += r.bad;
        // сверка: копия перечитывается с диска приёмника (без кэша) и сравнивается по SHA-256
        bool vOk = true;
        std::string vReason;
        if (o.verify) {
            Reader vr(c, timeoutMs);
            std::string vsha;
            uint32_t ve = 0;
            DWORD oe = 0;
            if (!vr.open(LongPath(tp), oe)) { vOk = false; vReason = "копия не открывается для сверки: " + ErrMsg(oe); }
            else {
                int st = HashStream(it.size, [&](uint64_t off, uint8_t* b, size_t len, size_t& got, uint32_t& er) { return vr.read(off, b, len, got, er); },
                                    p.block, buf, vsha, ve);
                vr.close();
                if (st == kReadCancelled) { DeleteFileW(LongPath(tp).c_str()); stopped = true; break; }
                if (st != kReadOk) { vOk = false; vReason = "копия не читается при сверке: " + (ve ? ErrMsg(ve) : std::string("короче, чем записано")); }
                else if (vsha != r.sha) { vOk = false; vReason = "SHA-256 копии не совпадает с прочитанным"; }
            }
        }
        // на место: копия получает настоящее имя
        std::wstring dpl = LongPath(dp);
        if (GetFileAttributesW(dpl.c_str()) != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(dpl.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!MoveFileExW(LongPath(tp).c_str(), dpl.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DWORD me = GetLastError();
            failed.push_back({it.rel, "копия записана как " + it.rel + ".wrpart, переименовать не удалось: " + ErrMsg(me)});
            c.warn("Копия оставлена как .wrpart: " + it.rel + " — " + ErrMsg(me));
            done += it.size;
            continue;
        }
        DWORD keep = it.attr & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE);
        SetFileAttributesW(dpl.c_str(), keep ? keep : FILE_ATTRIBUTE_NORMAL);
        manifest.push_back(ManifestLine(r.sha, relPrefix + it.rel));
        done += it.size;
        if (!vOk) {
            verifyBad.push_back({it.rel, vReason});
            c.error("Сверка не прошла: " + it.rel + " — " + vReason + ". Приёмник может быть неисправен.");
        }
        if (r.partial()) {
            c.warn(fmt("Частично: %s — не прочитано %s (%zu диапаз.), на их месте нули%s", it.rel.c_str(), Bytes(r.bad).c_str(), r.badRanges.size(),
                       r.limitHit ? "; лимит нечитаемого на файл — остаток не читался" : ""));
            c.detail("Нечитаемые диапазоны " + it.rel + ": " + RangesText(r.badRanges, 50) + "; последняя ошибка: " + ErrMsg(r.lastErr));
            partials.push_back({it.rel, r});
        } else {
            if (vOk) ++nFull;
            c.detail("Скопирован: " + it.rel + " — SHA-256 " + r.sha);
        }
    }
    VirtualFree(buf, 0, MEM_RELEASE);

    // 4. отчёт, манифест SHA-256, карта нечитаемых диапазонов — в папку-приёмник (и копия отчёта — в папку отчётов)
    ULONGLONG sec = (GetTickCount64() - t0) / 1000;
    std::string st = Stamp(), base = JoinPath(o.dst, "WinRepair_Rescue_" + st);
    size_t nFail = failed.size() - (size_t)dirFail;
    std::string rep;
    auto Add = [&](const std::string& line) { rep += Tr(line) + "\r\n"; };
    Add(std::string(kAppName) + " " + kAppVersion + " — спасение данных: копирование с пропуском ошибок чтения");
    Add("Дата: " + NiceNow() + "; время работы: " + fmt("%llu мин %llu с", (unsigned long long)(sec / 60), (unsigned long long)(sec % 60)));
    Add("Источник (только чтение): " + o.src);
    Add("Приёмник: " + dstBase);
    Add(fmt("Параметры: блок 1 МБ, деление до 4 КБ, повторов %d, таймаут чтения %d с, лимит нечитаемого на файл: %s, сверка копии: %s.",
          p.retries, (int)(timeoutMs / 1000), p.maxBadPerFile ? Bytes(p.maxBadPerFile).c_str() : "без лимита", o.verify ? "да" : "нет"));
    if (o.priority && !single) Add("Порядок: сначала документы и почта, затем фото, прочее, видео, программы; внутри группы — мелкие файлы вперёд.");
    if (nFiltered) Add(fmt("Только документы и фото: остальные файлы не копировались — %zu (%s).", nFiltered, Bytes(filteredBytes).c_str()));
    if (stopped) Add("ВНИМАНИЕ: работа остановлена пользователем — скопировано не всё. Повторный запуск продолжит с того же места.");
    if (noSpace) Add("ВНИМАНИЕ: в приёмнике закончилось место — скопировано не всё.");
    Add("");
    Add(fmt("Файлов: %zu. Скопировано полностью: %zu. Частично (нечитаемое заменено нулями): %zu. Не скопировано: %zu. Уже были в приёмнике: %zu. Сверка не прошла: %zu.",
          nFiles, nFull, partials.size(), nFail, nSame, verifyBad.size()));
    Add("Объём: " + Bytes(total) + "; прочитано " + Bytes(goodBytes) + ", не прочитано (нули) " + Bytes(badBytes) + ".");
    Add("Контрольные суммы SHA-256 всех копий — в файле " + base + ".sha256 (формат sha256sum; проверить один файл: certutil -hashfile <файл> SHA256).");
    if (!partials.empty()) {
        Add("");
        Add("== Частично скопированные: нечитаемые места заполнены нулями (смещение в файле + длина в байтах) ==");
        for (auto& x : partials)
            Add(x.rel + " — не прочитано " + Bytes(x.r.bad) + (x.r.limitHit ? " (лимит: остаток файла не читался)" : "") + ": " + RangesText(x.r.badRanges, 12));
        Add("Полная карта диапазонов — в файле " + base + "_bad.csv. SHA-256 частичных файлов — это сумма копии (с нулями), а не исходного файла.");
        Add("Чтобы ещё раз попробовать прочитать только частичные файлы, удалите их копии в приёмнике и запустите копирование повторно (остальные будут пропущены).");
    }
    if (!verifyBad.empty()) {
        Add("");
        Add("== Сверка копии не прошла (возможна неисправность приёмника) ==");
        for (auto& x : verifyBad) Add(x.rel + " — " + x.text);
    }
    if (!failed.empty()) {
        Add("");
        Add("== Не скопированы ==");
        for (auto& x : failed) Add(x.rel + " — " + x.text);
    }
    if (!problems.empty()) {
        Add("");
        Add("== Папки, список которых не прочитан (файлы в них могли не попасть в копию) ==");
        for (auto& x : problems) Add(x.rel + " — " + x.text);
    }
    if (!links.empty() || !sysSkipped.empty()) {
        Add("");
        Add("== Пропущены намеренно ==");
        for (auto& x : links) Add(x + " — ссылка на другую папку (junction/symlink)");
        for (auto& x : sysSkipped) Add(x + " — служебный файл/папка тома");
    }
    std::string man;
    for (auto& m : manifest) man += m + "\n";
    std::string csv;
    if (!partials.empty()) {
        csv = Tr("Файл;Смещение;Длина;Последняя ошибка") + "\r\n";
        for (auto& x : partials) {
            std::string q = "\"";
            for (char ch : x.rel) { if (ch == '"') q += '"'; q += ch; }
            q += "\"";
            for (auto& g : x.r.badRanges) csv += fmt("%s;%llu;%llu;%u\r\n", q.c_str(), (unsigned long long)g.off, (unsigned long long)g.len, (unsigned)x.r.lastErr);
        }
    }
    bool wrote = WriteText(base + ".txt", rep) && WriteText(base + ".sha256", man, false) && (csv.empty() || WriteText(base + "_bad.csv", csv));
    c.saveText("rescue_report.txt", rep);
    if (!wrote) c.warn("Не удалось записать отчёт в приёмник (" + base + ".txt) — копия отчёта есть в папке отчётов.");

    std::string sum = fmt("Скопировано полностью: %zu, частично: %zu, не скопировано: %zu, уже были: %zu, сверка не прошла: %zu. Прочитано %s, не прочитано %s.",
                          nFull, partials.size(), nFail, nSame, verifyBad.size(), Bytes(goodBytes).c_str(), Bytes(badBytes).c_str());
    if (stopped) c.warn("Остановлено пользователем. " + sum + " Повторный запуск продолжит: уже скопированные файлы будут пропущены.");
    else if (noSpace) c.error("В приёмнике закончилось место. " + sum);
    else if (!partials.empty() || nFail || !verifyBad.empty() || !problems.empty()) c.warn("Готово с замечаниями. " + sum);
    else c.ok("Готово: все файлы скопированы и сверены. " + sum);
    if (wrote) c.info("Отчёт: " + base + ".txt; контрольные суммы: " + base + ".sha256" + (csv.empty() ? "" : "; карта нечитаемых мест: " + base + "_bad.csv"));
    if (!partials.empty() && goodBytes == 0 && badBytes > 0)
        c.warn("Ничего не прочитано: возможна механическая неисправность диска. Не мучайте диск повторами — обратитесь в лабораторию восстановления данных.");
}

// ---- теневые копии --------------------------------------------------------------------------------------

namespace {

// Объекты ядра \Device: HarddiskVolumeShadowCopyN (запасной путь без vssadmin).
struct UStr { USHORT Length, MaximumLength; PWSTR Buffer; };
struct ObjAttr { ULONG Length; HANDLE RootDirectory; UStr* ObjectName; ULONG Attributes; PVOID SecurityDescriptor, SecurityQualityOfService; };
struct DirInfo { UStr Name, TypeName; };
typedef LONG(WINAPI* NtOpenDir_t)(HANDLE*, ULONG, ObjAttr*);
typedef LONG(WINAPI* NtQueryDir_t)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, ULONG*, ULONG*);
typedef LONG(WINAPI* NtClose_t)(HANDLE);

std::vector<int> KernelShadowNumbers() {
    std::vector<int> out;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    auto open = nt ? (NtOpenDir_t)GetProcAddress(nt, "NtOpenDirectoryObject") : nullptr;
    auto query = nt ? (NtQueryDir_t)GetProcAddress(nt, "NtQueryDirectoryObject") : nullptr;
    auto close = nt ? (NtClose_t)GetProcAddress(nt, "NtClose") : nullptr;
    if (!open || !query || !close) return out;
    wchar_t name[] = L"\\Device";
    UStr us{(USHORT)(wcslen(name) * 2), (USHORT)(wcslen(name) * 2 + 2), name};
    ObjAttr oa{sizeof(ObjAttr), nullptr, &us, 0x40 /*OBJ_CASE_INSENSITIVE*/, nullptr, nullptr};
    HANDLE dir = nullptr;
    if (open(&dir, 0x0001 /*DIRECTORY_QUERY*/, &oa) < 0) return out;
    std::vector<uint8_t> buf(64 * 1024);
    ULONG ctx = 0, ret = 0;
    bool first = true;
    for (int guard = 0; guard < 10000; ++guard) {
        // 0 — всё прочитано, 0x105 (STATUS_MORE_ENTRIES) — есть ещё, остальное (в т. ч. «записей больше нет») — конец
        LONG st = query(dir, buf.data(), (ULONG)buf.size(), FALSE, first ? TRUE : FALSE, &ctx, &ret);
        first = false;
        if (st != 0 && st != 0x105) break;
        for (auto* di = (DirInfo*)buf.data(); di->Name.Buffer; ++di) {
            std::wstring n(di->Name.Buffer, di->Name.Length / 2);
            const std::wstring pre = L"HarddiskVolumeShadowCopy";
            if (n.compare(0, pre.size(), pre) == 0) out.push_back(_wtoi(n.c_str() + pre.size()));
        }
        if (st == 0) break;
    }
    close(dir);
    return out;
}
// Серийный номер NTFS/FAT из загрузочного сектора тома или снимка — чтобы найти букву исходного тома.
uint32_t BootSerial(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    std::vector<uint8_t> b(4096);
    DWORD n = 0;
    uint32_t serial = 0;
    if (ReadFile(h, b.data(), 4096, &n, nullptr) && n >= 512) {
        if (!memcmp(&b[3], "NTFS    ", 8)) serial = (uint32_t)(b[0x48] | b[0x49] << 8 | b[0x4A] << 16 | (uint32_t)b[0x4B] << 24);
        else if (!memcmp(&b[0x52], "FAT32   ", 8)) serial = (uint32_t)(b[0x43] | b[0x44] << 8 | b[0x45] << 16 | (uint32_t)b[0x46] << 24);
    }
    CloseHandle(h);
    return serial;
}
char LetterBySerial(uint32_t serial) {
    if (!serial) return 0;
    DWORD mask = GetLogicalDrives();
    UINT em = SetErrorMode(SEM_FAILCRITICALERRORS);
    char found = 0;
    for (int i = 2; i < 26 && !found; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[4] = {(wchar_t)(L'A' + i), L':', L'\\', 0};
        DWORD sn = 0;
        if (GetVolumeInformationW(root, nullptr, 0, &sn, nullptr, nullptr, nullptr, 0) && sn == serial) found = (char)('A' + i);
    }
    SetErrorMode(em);
    return found;
}
struct Link { std::string path, device, title; };
std::vector<Link> g_links;
std::mutex g_linkMx;

}  // namespace

bool IsShadowPath(const std::string& p) {
    const std::string pre = "\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy";
    return p.size() >= pre.size() && !_strnicmp(p.c_str(), pre.c_str(), pre.size());
}

std::vector<ShadowCopy> ShadowList(std::string& note) {
    std::vector<ShadowCopy> out;
    // 1) vssadmin list shadows: даты и буквы томов (разбор — src/core/vss_parse.h)
    std::string vss = SysTool("vssadmin.exe");
    ProcResult r = RunProcess("\"" + vss + "\" list shadows", "", nullptr, nullptr, 60);
    if (r.started)
        for (const vss::Entry& e : vss::Parse(r.output)) {
            ShadowCopy sc;
            sc.device = e.device;
            sc.number = e.number;
            sc.letter = e.letter;
            sc.created = e.created;
            out.push_back(sc);
        }
    // 2) запасной путь: объекты ядра (vssadmin нет или служба теневого копирования не запущена — WinPE/WinRE)
    if (out.empty()) {
        for (int n : KernelShadowNumbers()) {
            ShadowCopy s;
            s.number = n;
            s.device = fmt("\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy%d\\", n);
            std::wstring dev = WRaw(s.device.substr(0, s.device.size() - 1));
            s.letter = LetterBySerial(BootSerial(dev));
            out.push_back(s);
        }
        if (!out.empty()) note = "Даты снимков неизвестны (нет vssadmin или служба теневого копирования не запущена): чем больше номер снимка, тем он новее.";
    }
    // проверка: снимок открывается (в WinPE часть снимков офлайн-диска может быть недоступна)
    std::vector<ShadowCopy> ok;
    for (auto& s : out) {
        DWORD a = GetFileAttributesW(WRaw(s.device).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ok.push_back(s);
    }
    if (ok.size() < out.size() && note.empty()) note = fmt("Не открылись снимки: %zu (нужны права администратора).", out.size() - ok.size());
    std::sort(ok.begin(), ok.end(), [](const ShadowCopy& a, const ShadowCopy& b) { return a.letter != b.letter ? a.letter < b.letter : a.number > b.number; });
    if (ok.empty() && note.empty())
        note = "Теневых копий нет: защита системы выключена, место под снимки закончилось, снимки удалены (так делают вирусы-шифровальщики) или Windows их не показывает (WinPE). Проверьте «Защита системы» и облако / резервные копии.";
    return ok;
}

bool ShadowLink(const ShadowCopy& s, std::string& linkPath, std::string& err) {
    wchar_t tmp[MAX_PATH] = L"", lng[MAX_PATH] = L"";
    GetTempPathW(MAX_PATH, tmp);
    if (GetLongPathNameW(tmp, lng, MAX_PATH)) wcscpy(tmp, lng);   // без коротких имён 8.3: путь из окна выбора папки — длинный
    std::string base = U(tmp) + "WinRepair_Shadows";
    CreateDirectoryW(WRaw(base).c_str(), nullptr);
    linkPath = base + "\\" + (s.letter ? std::string(1, s.letter) : std::string("X")) + fmt("_snapshot%d", s.number);
    std::string title = Tr("Снимок") + " " + (s.letter ? std::string(1, s.letter) + ":" : Tr("тома без буквы")) + " — " +
                        (s.created.empty() ? Tr(fmt("снимок %d", s.number)) : s.created);
    std::lock_guard<std::mutex> lk(g_linkMx);
    for (auto& l : g_links) if (l.path == linkPath || l.device == s.device) { linkPath = l.path; return true; }   // уже открыт
    DWORD a = GetFileAttributesW(WRaw(linkPath).c_str());
    if (!(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !CreateSymbolicLinkW(WRaw(linkPath).c_str(), WRaw(s.device).c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY)) {
        // В WinPE папка временных файлов — на диске X: в памяти, там ссылки не создаются («Неверная функция»).
        // Тогда снимок открывается по пути устройства (GLOBALROOT, HarddiskVolumeShadowCopyN) — его понимают
        // копирование с проверкой и встроенный офлайн-проводник.
        err = ErrMsg(GetLastError());
        linkPath = s.device;
    }
    g_links.push_back({linkPath, s.device, title});
    return true;
}

void ShadowUnlinkAll() {
    std::lock_guard<std::mutex> lk(g_linkMx);
    for (auto& l : g_links)
        if (l.path != l.device) RemoveDirectoryW(WRaw(l.path).c_str());   // у ссылки-папки удаляется только ссылка
    g_links.clear();
}

std::vector<std::pair<std::string, std::string>> ShadowLinks() {
    std::lock_guard<std::mutex> lk(g_linkMx);
    std::vector<std::pair<std::string, std::string>> v;
    for (auto& l : g_links) v.push_back({l.path, l.title});
    return v;
}

std::string ShadowResolve(const std::string& p) {
    std::lock_guard<std::mutex> lk(g_linkMx);
    for (auto& l : g_links) {
        if (l.path == l.device) continue;   // снимок без ссылки: путь уже в самом снимке
        size_t n = l.path.size();
        if (p.size() >= n && !_strnicmp(p.c_str(), l.path.c_str(), n) && (p.size() == n || p[n] == '\\')) {
            std::string rest = p.size() > n + 1 ? p.substr(n + 1) : "";
            return l.device + rest;   // device оканчивается на '\'
        }
    }
    return p;
}

}  // namespace wr
