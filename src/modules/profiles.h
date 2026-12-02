// Профили пользователей: диагностика и восстановление (окно «Профили пользователей», вкладка «4 Windows сбоит»).
// Работает для текущей и офлайн-Windows. Перед любым изменением реестра сохраняется копия:
//   офлайн — куст SOFTWARE целиком (Hives().load), онлайн — ветка ProfileList в .reg; права папки — icacls /save;
//   переименованная папка профиля записывается как «карантин». Всё возвращается кнопкой «Отменить изменения сеанса».
#pragma once
#include "../win/app.h"
#include "../core/profilecheck.h"

namespace wr {

struct ProfileRow {
    std::string sid;          // базовый SID (без .bak); у папки без записи — пусто
    std::string name;         // имя для показа (имя папки профиля)
    ProfileEntry main, bak;   // ключи <SID> и <SID>.bak
    ProfileDiag diag;
    bool orphan = false;      // папка в Users\ с NTUSER.DAT, на которую не ссылается ни одна запись
    bool current = false;     // онлайн: профиль вошедшего сейчас пользователя
    std::string folder;       // рабочая папка профиля в этом сеансе (для переноса данных, открытия, прав)
    // запись, которая останется рабочей после исправления (её путь, куст и счётчики показываются в окне)
    const ProfileEntry& eff() const {
        if (orphan) return main;
        return (diag.fix == ProfFix::KeepBak || diag.fix == ProfFix::RenameBak || !main.present) ? bak : main;
    }
};

// Прочитать профили цели (только чтение). Для офлайн-Windows загружается куст SOFTWARE (копия делается автоматически).
bool ProfilesScan(const Target& t, std::vector<ProfileRow>& out, std::string& err);

// Операции (запускаются заданием UiStartJob; каждая заново читает реестр, пишет ход в журнал и AuditChange).
bool ProfileFixKey(Ctx& c, const std::string& sid, std::string& err);                          // .bak / временный профиль / счётчики
bool ProfileSetPath(Ctx& c, const std::string& sid, const std::string& folderName, std::string& err);   // ProfileImagePath → <папка Users>\folderName
bool ProfileFixAcl(Ctx& c, const std::string& sid, std::string& err);                          // владелец и полный доступ пользователя к папке профиля
bool ProfileRecreate(Ctx& c, const std::string& sid, std::string& err);                        // папка → <имя>.old_<время>, запись профиля удаляется
bool ProfileMigrate(Ctx& c, const std::string& srcDir, const std::string& dstDir, std::string& err);   // копирование папок данных (без замены)

// Папки в <Users> цели, пригодные как папка профиля (есть NTUSER.DAT): имена.
std::vector<std::string> ProfileCandidateFolders(const Target& t);
std::string ProfilesUsersDir(const Target& t);   // "D:\Users\" цели

}  // namespace wr
