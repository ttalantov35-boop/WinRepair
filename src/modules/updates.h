// Обновления Windows (окно «Обновления Windows», вкладка «2 Не загружается»): установленные пакеты, удаление, журнал установки,
// отложенные операции и пауза обновлений. Для текущей и офлайн-Windows.
// Список пакетов читается из реестра CBS (не зависит от языка вывода DISM); удаление — DISM /Remove-Package
// (/Online или /Image); пауза — значения SOFTWARE\Microsoft\WindowsUpdate\UX\Settings (перед правкой — копия).
#pragma once
#include "../win/app.h"
#include "../core/wucodes.h"

namespace wr {

struct UpdPkg {
    std::string name;          // имя пакета CBS (Package_for_…)
    std::string kb;            // KB5044285 или ""
    std::string release;       // releaseType из манифеста (Security Update, Update…)
    std::string version;       // версия из имени пакета (у накопительных — номер сборки)
    UpdKind kind = UpdKind::Other;
    uint32_t state = 0;        // CurrentState
    unsigned long long installed = 0;   // FILETIME установки (InstallTimeHigh/Low), 0 — неизвестно
    bool removable = false;
    std::string whyNot;        // почему удалить нельзя (если !removable)
};

struct UpdEvent {
    std::string time, title, code;
    unsigned id = 0;
    bool ok = false;           // 19 — установлено, 20 — ошибка
};

struct UpdStatus {
    bool pendingXml = false;       // %WinDir%\WinSxS\pending.xml
    bool rebootPending = false;    // CBS\RebootPending
    bool packagesPending = false;  // CBS\PackagesPending
    std::string pausedUntil;       // PauseUpdatesExpiryTime (UTC, ISO), "" — пауза не задана
};

bool UpdatesScan(const Target& t, std::vector<UpdPkg>& out, std::string& err);                           // только чтение
bool UpdatesHistory(const Target& t, int days, std::vector<UpdEvent>& out, std::string& err);             // журнал System
UpdStatus UpdatesStatus(const Target& t);

bool UpdateRemove(Ctx& c, const std::string& package, std::string& err);   // DISM /Remove-Package
bool UpdatesPause(Ctx& c, int days, std::string& err);                     // days = 0 — снять паузу

}  // namespace wr
