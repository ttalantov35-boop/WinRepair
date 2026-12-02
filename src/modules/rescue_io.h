// Спасение данных: общий слой ввода-вывода для модулей B и C (том, диск, файлы).
// Чтение только на чтение (GENERIC_READ), без кэша Windows, асинхронно с таймаутом (CancelIoEx):
// одна плохая зона не блокирует работу. Буфер выравнивается внутри — вызывающему не нужно думать
// о кратности сектору. Возвращает коды rescue::ReadStatus (src/core/rescue_copy.h).
#pragma once
#include "../win/app.h"
#include "../core/rescue_copy.h"
#include <winioctl.h>

namespace wr {
namespace rio {

// "\\?\" — пути длиннее 260 символов; "\\.\X:" (том) — как есть.
inline std::wstring LongPath(const std::string& p) {
    std::wstring w = WRaw(p);
    if (w.compare(0, 4, L"\\\\?\\") == 0 || w.compare(0, 4, L"\\\\.\\") == 0) return w;
    if (w.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + w.substr(2);
    return L"\\\\?\\" + w;
}
inline bool IsDriveRoot(const std::string& p) { return p.size() == 3 && p[1] == ':' && p[2] == '\\'; }
inline bool MkDirLong(const std::string& p) {
    if (IsDriveRoot(p)) return GetFileAttributesW(WRaw(p).c_str()) != INVALID_FILE_ATTRIBUTES;
    std::wstring lp = LongPath(p);
    if (CreateDirectoryW(lp.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return true;
    if (GetLastError() != ERROR_PATH_NOT_FOUND) return false;
    size_t k = p.find_last_of('\\');
    if (k == std::string::npos || k < 3) return false;
    if (!MkDirLong(p.substr(0, k))) return false;
    return CreateDirectoryW(lp.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}
inline bool DiskFull(DWORD e) { return e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL; }

// Чтение файла или устройства с таймаутом. Любые смещение, длина и адрес буфера: внутри — выровненный буфер.
class Reader {
public:
    Reader(const Ctx& c, DWORD timeoutMs, uint32_t align = 4096) : c_(c), timeoutMs_(timeoutMs), align_(align < 512 ? 512 : align) {}
    ~Reader() {
        close();
        if (bounce_) VirtualFree(bounce_, 0, MEM_RELEASE);
    }
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // device = true — том или диск ("\\.\X:", "\\.\PhysicalDriveN"): всегда без кэша.
    bool open(const std::wstring& path, DWORD& err, bool device = false) {
        close();
        path_ = path;
        h_ = raw(true, device);
        unbuffered_ = h_ != INVALID_HANDLE_VALUE;
        if (!unbuffered_ && !device) h_ = raw(false, device);   // ФС без чтения мимо кэша (сеть и т. п.)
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
    HANDLE handle() const { return h_; }
    int timeouts = 0;

    int read(uint64_t off, uint8_t* buf, size_t len, size_t& got, uint32_t& err) {
        got = 0;
        err = 0;
        if (!len) return rescue::kReadOk;
        uint64_t a = unbuffered_ ? off / align_ * align_ : off;
        uint64_t head = off - a;
        size_t want = (size_t)(unbuffered_ ? (head + len + align_ - 1) / align_ * align_ : len);
        if (want > cap_) {
            if (bounce_) VirtualFree(bounce_, 0, MEM_RELEASE);
            cap_ = (want + 65535) & ~(size_t)65535;
            bounce_ = (uint8_t*)VirtualAlloc(nullptr, cap_, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!bounce_) { cap_ = 0; err = ERROR_NOT_ENOUGH_MEMORY; return rescue::kReadError; }
        }
        DWORD n = 0;
        int s = rawRead(a, bounce_, (DWORD)want, n, err);
        if (s != rescue::kReadOk) return s;
        got = n > head ? std::min((size_t)(n - head), len) : 0;
        if (got) memcpy(buf, bounce_ + head, got);
        return rescue::kReadOk;
    }

private:
    HANDLE raw(bool noBuffering, bool device) {
        DWORD fl = FILE_FLAG_OVERLAPPED | (device ? 0 : FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN) | (noBuffering ? FILE_FLAG_NO_BUFFERING : 0);
        return CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, fl, nullptr);
    }
    int rawRead(uint64_t off, uint8_t* buf, DWORD want, DWORD& n, uint32_t& err) {
        OVERLAPPED ov{};
        ov.Offset = (DWORD)off;
        ov.OffsetHigh = (DWORD)(off >> 32);
        ov.hEvent = ev_;
        ResetEvent(ev_);
        n = 0;
        if (!ReadFile(h_, buf, want, nullptr, &ov)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF) return rescue::kReadOk;
            if (e != ERROR_IO_PENDING) { err = e; return rescue::kReadError; }
            ULONGLONG t0 = GetTickCount64();
            while (WaitForSingleObject(ev_, 200) == WAIT_TIMEOUT) {
                bool stop = c_.cancelled();
                if (stop || GetTickCount64() - t0 >= timeoutMs_) {
                    CancelIoEx(h_, &ov);
                    GetOverlappedResult(h_, &ov, &n, TRUE);   // дождаться отмены: OVERLAPPED на стеке
                    n = 0;
                    if (stop) { err = ERROR_OPERATION_ABORTED; return rescue::kReadCancelled; }
                    ++timeouts;
                    err = WAIT_TIMEOUT;
                    return rescue::kReadTimeout;
                }
            }
        }
        if (!GetOverlappedResult(h_, &ov, &n, TRUE)) {
            DWORD e = GetLastError();
            n = 0;
            if (e == ERROR_HANDLE_EOF) return rescue::kReadOk;
            err = e;
            return rescue::kReadError;
        }
        return rescue::kReadOk;
    }
    const Ctx& c_;
    DWORD timeoutMs_;
    uint32_t align_;
    std::wstring path_;
    HANDLE h_ = INVALID_HANDLE_VALUE, ev_ = nullptr;
    bool unbuffered_ = false;
    uint8_t* bounce_ = nullptr;
    size_t cap_ = 0;
};

// Запись подряд во временный файл приёмника.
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
    // Сбросить на диск, выставить время (FILETIME; 0 — не менять) и закрыть.
    bool finish(uint64_t ctime, uint64_t atime, uint64_t mtime) {
        bool ok = FlushFileBuffers(h_) != FALSE;
        auto ft = [](uint64_t v) { FILETIME f; f.dwLowDateTime = (DWORD)v; f.dwHighDateTime = (DWORD)(v >> 32); return f; };
        FILETIME c = ft(ctime), a = ft(atime), m = ft(mtime);
        SetFileTime(h_, ctime ? &c : nullptr, atime ? &a : nullptr, mtime ? &m : nullptr);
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

// Размер тома или диска в байтах (по устройству, а не по загрузочному сектору — он может быть испорчен). 0 — не удалось.
inline uint64_t DeviceLength(HANDLE h) {
    GET_LENGTH_INFORMATION li{};
    DWORD ret = 0;
    if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &li, sizeof li, &ret, nullptr)) return (uint64_t)li.Length.QuadPart;
    return 0;
}

// Носитель тома — SSD? 1 — да (или включён TRIM), 0 — нет (вращающийся диск), -1 — не удалось узнать.
inline int VolumeIsSsd(char letter) {
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = (wchar_t)letter;
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int res = -1;
    STORAGE_PROPERTY_QUERY q{};
    q.QueryType = PropertyStandardQuery;
    DWORD ret = 0;
    DEVICE_TRIM_DESCRIPTOR trim{};
    q.PropertyId = StorageDeviceTrimProperty;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &trim, sizeof trim, &ret, nullptr) && ret >= sizeof trim && trim.TrimEnabled) res = 1;
    if (res < 0) {
        DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &sp, sizeof sp, &ret, nullptr) && ret >= sizeof sp) res = sp.IncursSeekPenalty ? 0 : 1;
    }
    CloseHandle(h);
    return res;
}

}  // namespace rio
}  // namespace wr
