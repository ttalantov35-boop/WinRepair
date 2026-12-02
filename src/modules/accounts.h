// Управление локальными учётными записями (окно «Учётные записи», вкладка «6 Доступ и откат»).
// Текущая Windows — системный API учётных записей (NetUser*/NetLocalGroup*, netapi32 загружается динамически):
//   включить/отключить, разблокировать, добавить/убрать из «Администраторов», «пароль не истекает», создать администратора, задать пароль.
// Офлайн-Windows — через SAM (sampwd.*): список с признаком «администратор», включить/отключить/разблокировать (копия куста SAM).
// Защита: нельзя отключить или убрать из администраторов последнего включённого администратора и учётную запись,
// под которой выполнен вход. Пароли не пишутся в журнал.
#pragma once
#include "../win/app.h"

namespace wr {

struct LocalAccount {
    std::string name, fullName, comment, sid;
    unsigned rid = 0;
    bool disabled = false, locked = false, noExpire = false, admin = false;
    bool builtinAdmin = false, guest = false, service = false;   // service: DefaultAccount, WDAGUtilityAccount
    bool microsoft = false;    // офлайн: похоже на учётную запись Microsoft
    int hasPassword = -1;      // офлайн: 1/0; онлайн: -1 (неизвестно)
    unsigned long long lastLogon = 0;   // FILETIME, 0 — не входили / неизвестно
    int logons = -1;
    bool current = false;      // онлайн: вход выполнен под ней
    std::vector<std::string> groups;   // онлайн: локальные группы
};

bool AccountsList(const Target& t, std::vector<LocalAccount>& out, std::string& err);

enum class AcctOp { Enable, Disable, Unlock, AdminAdd, AdminRemove, NoExpireOn, NoExpireOff };
const char* AcctOpText(AcctOp op);           // «включить», «отключить», …
bool AcctOpOfflineOk(AcctOp op);             // доступна ли операция для офлайн-Windows

bool AccountApply(Ctx& c, const std::string& name, unsigned rid, AcctOp op, std::string& err);
// Только для текущей Windows. Пароль передаётся по значению и затирается после использования; в журнал не пишется.
bool AccountCreateAdmin(Ctx& c, const std::string& name, const std::string& fullName, std::string password, bool noExpire, std::string& err);
bool AccountSetPassword(Ctx& c, const std::string& name, std::string password, std::string& err);
// Удалить локальную учётную запись (только текущая Windows, NetUserDel). Не удаляются: встроенные (RID 500/501/503/504),
// текущая и последний включённый администратор. Папка профиля и данные НЕ удаляются — путь возвращается в profileDir.
bool AccountDelete(Ctx& c, const std::string& name, unsigned rid, std::string& err);
std::string AccountProfileDir(const std::string& sid);   // ProfileImagePath из ProfileList работающей Windows или ""

}  // namespace wr
