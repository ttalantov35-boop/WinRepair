// Диагностика профилей пользователей (платформонезависимая часть, покрыта тестами tests/test_core.cpp).
// Источник данных — ключи SOFTWARE\Microsoft\Windows NT\CurrentVersion\ProfileList\<SID>[.bak] и файлы NTUSER.DAT.
// Типовые поломки:
//   * «Вход во временный профиль»: Windows не смогла загрузить профиль, переименовала его ключ в <SID>.bak
//     и создала новый <SID> с путём C:\Users\TEMP (схема и порядок исправления — как в статье Microsoft KB947215);
//   * путь профиля указывает на несуществующую папку (папку переименовали / перенесли);
//   * куст NTUSER.DAT отсутствует, пустой или повреждён (сигнатура / контрольная сумма заголовка).
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "textutil.h"

namespace wr {

// ---- заголовок куста реестра (base block «regf», первые 4096 байт файла) ------------------------------------
enum class HiveHdr { Ok, Missing, Empty, Short, BadSignature, BadChecksum, Dirty, Locked, Unreadable };

// Контрольная сумма base block: XOR первых 127 двойных слов (0x000–0x1FB), хранится по смещению 0x1FC.
inline uint32_t RegfChecksum(const uint8_t* p) {
    uint32_t x = 0;
    for (int i = 0; i < 127; ++i) {
        uint32_t d = (uint32_t)p[i * 4] | ((uint32_t)p[i * 4 + 1] << 8) | ((uint32_t)p[i * 4 + 2] << 16) | ((uint32_t)p[i * 4 + 3] << 24);
        x ^= d;
    }
    if (x == 0) x = 1;
    else if (x == 0xFFFFFFFFu) x = 0xFFFFFFFEu;
    return x;
}
inline uint32_t RegfRd32(const uint8_t* p, size_t o) {
    return (uint32_t)p[o] | ((uint32_t)p[o + 1] << 8) | ((uint32_t)p[o + 2] << 16) | ((uint32_t)p[o + 3] << 24);
}
// p — начало файла, n — сколько байт прочитано (нужно не меньше 512). Размер файла 0 → Empty.
inline HiveHdr CheckRegfHeader(const uint8_t* p, size_t n) {
    if (n == 0) return HiveHdr::Empty;
    if (n < 512) return HiveHdr::Short;
    if (memcmp(p, "regf", 4) != 0) return HiveHdr::BadSignature;
    if (RegfChecksum(p) != RegfRd32(p, 0x1FC)) return HiveHdr::BadChecksum;
    if (RegfRd32(p, 4) != RegfRd32(p, 8)) return HiveHdr::Dirty;   // последняя запись не завершена: нужны LOG-файлы
    return HiveHdr::Ok;
}
inline bool HiveHdrBroken(HiveHdr h) {
    return h == HiveHdr::Missing || h == HiveHdr::Empty || h == HiveHdr::Short || h == HiveHdr::BadSignature || h == HiveHdr::BadChecksum;
}
inline const char* HiveHdrText(HiveHdr h) {
    switch (h) {
        case HiveHdr::Ok: return "в норме";
        case HiveHdr::Missing: return "нет файла";
        case HiveHdr::Empty: return "пустой файл (0 байт)";
        case HiveHdr::Short: return "обрезан";
        case HiveHdr::BadSignature: return "повреждён (нет сигнатуры regf)";
        case HiveHdr::BadChecksum: return "повреждён (контрольная сумма)";
        case HiveHdr::Dirty: return "записан не полностью (восстановится из LOG)";
        case HiveHdr::Locked: return "используется (профиль загружен)";
        default: return "не читается";
    }
}

// ---- ключи ProfileList ---------------------------------------------------------------------------------
inline bool IsBakKey(const std::string& k) { return k.size() > 4 && toLowerUtf8(k.substr(k.size() - 4)) == ".bak"; }
inline std::string BaseSid(const std::string& k) { return IsBakKey(k) ? k.substr(0, k.size() - 4) : k; }
// Профили людей: локальные/доменные (S-1-5-21-…) и Azure AD / Entra ID (S-1-12-1-…). Системные (S-1-5-18/19/20) не показываем.
inline bool IsUserSid(const std::string& sid) { return sid.rfind("S-1-5-21-", 0) == 0 || sid.rfind("S-1-12-1-", 0) == 0; }

inline std::string LastComponent(const std::string& p) {
    std::string s = p;
    while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    size_t k = s.find_last_of("\\/");
    return k == std::string::npos ? s : s.substr(k + 1);
}
inline std::string ParentPath(const std::string& p) {
    std::string s = p;
    while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    size_t k = s.find_last_of("\\/");
    return k == std::string::npos ? "" : s.substr(0, k);
}
// Временный профиль: папка TEMP или TEMP.<домен/ПК>[.NNN].
inline bool IsTempPath(const std::string& p) {
    std::string l = toLowerUtf8(LastComponent(p));
    return l == "temp" || l.rfind("temp.", 0) == 0;
}

// Путь из реестра → путь в этом сеансе. %SystemDrive% → буква системы; для офлайн-Windows буква диска в пути
// (C:\Users\…) заменяется буквой тома, на котором эта Windows видна сейчас (в WinPE это часто D: или E:).
// Профили на другом томе (редко) офлайн по такой схеме не находятся — тогда пометка «папка не найдена».
inline std::string MapProfilePath(const std::string& imagePath, char sysLetter, bool online) {
    std::string p = imagePath;
    std::string l = toLowerUtf8(p);
    const std::string tok = "%systemdrive%";
    if (l.compare(0, tok.size(), tok) == 0) p = std::string(1, sysLetter) + ":" + p.substr(tok.size());
    else if (!online && p.size() >= 2 && p[1] == ':' && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'))) p[0] = sysLetter;
    return p;
}

// Сведения об одном ключе ProfileList (заполняет модуль profiles.cpp).
struct ProfileEntry {
    bool present = false;
    std::string key;             // имя ключа: SID или SID.bak
    std::string imagePath;       // ProfileImagePath как в реестре
    std::string localPath;       // путь в этом сеансе (MapProfilePath)
    uint32_t state = 0, refCount = 0;
    bool haveState = false, haveRef = false;
    bool folderExists = false;
    HiveHdr ntuser = HiveHdr::Missing;
    unsigned long long ntuserSize = 0;
    unsigned long long lastLoad = 0;   // FILETIME (LocalProfileLoadTimeHigh/Low), 0 — неизвестно
};
// Запись пригодна для входа: папка есть, не TEMP, куст не повреждён (Dirty/Locked допустимы).
inline bool ProfileUsable(const ProfileEntry& e) {
    return e.present && e.folderExists && !IsTempPath(e.imagePath) && !HiveHdrBroken(e.ntuser) && e.ntuser != HiveHdr::Unreadable;
}

enum class ProfFix { None, KeepBak, KeepMain, RenameBak, ResetCounters };

struct ProfileDiag {
    int sev = 0;                          // 0 — в норме, 1 — замечание, 2 — проблема
    std::vector<std::string> problems;    // что не так (по строке)
    ProfFix fix = ProfFix::None;          // что сделает «Исправить запись профиля»
    std::string fixPlan;                  // описание исправления для подтверждения
    std::string advice;                   // рекомендованный следующий шаг, если записью не исправить
};

// Анализ пары ключей одного SID: main = <SID>, bak = <SID>.bak (любой может отсутствовать).
// online — профили работающей Windows (счётчик ссылок у вошедшего пользователя — норма).
inline ProfileDiag AnalyzeProfile(const ProfileEntry& main, const ProfileEntry& bak, bool online) {
    ProfileDiag d;
    auto bad = [&](const std::string& s) { d.problems.push_back(s); d.sev = 2; };
    auto warn = [&](const std::string& s) { d.problems.push_back(s); if (d.sev < 1) d.sev = 1; };

    if (main.present && bak.present) {
        bad("Две записи профиля: «" + main.key + "» и «" + bak.key + "» — типичная причина входа во временный профиль");
        bool mu = ProfileUsable(main), bu = ProfileUsable(bak);
        if (bu && (!mu || IsTempPath(main.imagePath))) {
            d.fix = ProfFix::KeepBak;
            d.fixPlan = "Удалить запись «" + main.key + "» (" + main.imagePath + "), переименовать «" + bak.key + "» в «" + main.key +
                        "» (" + bak.imagePath + ") и сбросить State/RefCount.";
        } else if (mu && !bu) {
            d.fix = ProfFix::KeepMain;
            d.fixPlan = "Удалить лишнюю запись «" + bak.key + "» (" + bak.imagePath + ") и сбросить State/RefCount у «" + main.key + "».";
        } else if (mu && bu) {
            // обе выглядят рабочими: Windows переименовывает в .bak исходный профиль — по схеме Microsoft оставляем его
            d.fix = ProfFix::KeepBak;
            d.fixPlan = "Обе папки выглядят рабочими. По схеме Microsoft исходный профиль — запись .bak: удалить «" + main.key + "» (" +
                        main.imagePath + "), переименовать «" + bak.key + "» в «" + main.key + "» (" + bak.imagePath + ") и сбросить State/RefCount.";
        } else {
            d.advice = "Ни одна из записей не указывает на рабочую папку с целым NTUSER.DAT. Исправьте путь («Изменить путь…») или пересоздайте профиль с переносом данных.";
        }
    } else if (bak.present) {
        bad("Есть только запись «" + bak.key + "» — Windows не найдёт профиль и создаст временный");
        if (ProfileUsable(bak)) {
            d.fix = ProfFix::RenameBak;
            d.fixPlan = "Переименовать «" + bak.key + "» в «" + BaseSid(bak.key) + "» и сбросить State/RefCount.";
        } else d.advice = "Папка этой записи не найдена или NTUSER.DAT повреждён: исправьте путь или пересоздайте профиль.";
    }

    const ProfileEntry& e = (main.present && !(d.fix == ProfFix::KeepBak || d.fix == ProfFix::RenameBak)) ? main : bak.present ? bak : main;
    if (e.present) {
        if (IsTempPath(e.imagePath)) bad("Путь профиля указывает на временную папку: " + e.imagePath);
        else if (!e.folderExists) bad("Папка профиля не найдена: " + e.localPath);
        else if (e.ntuser == HiveHdr::Missing) bad("В папке профиля нет NTUSER.DAT — профиль не загрузится");
        else if (HiveHdrBroken(e.ntuser)) bad(std::string("NTUSER.DAT ") + HiveHdrText(e.ntuser));
        else if (e.ntuser == HiveHdr::Dirty) warn(std::string("NTUSER.DAT ") + HiveHdrText(e.ntuser));
        else if (e.ntuser == HiveHdr::Unreadable) warn("NTUSER.DAT не удалось прочитать (нет доступа?)");
        if (!online && e.haveRef && e.refCount > 0 && d.problems.empty()) {
            warn(fmt("Счётчик ссылок RefCount = %u в неработающей системе (остался после сбоя)", e.refCount));
            if (d.fix == ProfFix::None) { d.fix = ProfFix::ResetCounters; d.fixPlan = "Сбросить State и RefCount у «" + e.key + "»."; }
        }
        if (d.fix == ProfFix::None && d.advice.empty() && d.sev == 2) {
            if (!e.folderExists && !IsTempPath(e.imagePath)) d.advice = "Укажите правильную папку профиля («Изменить путь…»).";
            else if (HiveHdrBroken(e.ntuser)) d.advice = "Куст профиля не восстановить правкой реестра: «Пересоздать профиль…» (старая папка сохранится), затем «Перенести данные…».";
            else if (IsTempPath(e.imagePath)) d.advice = "Укажите настоящую папку профиля («Изменить путь…») или пересоздайте профиль.";
        }
    }
    return d;
}

// Папки пользователя, которые переносятся из старого профиля в новый (данные, без настроек программ).
inline const std::vector<const char*>& ProfileDataFolders() {
    static const std::vector<const char*> v = {"Desktop", "Documents", "Downloads", "Pictures", "Music", "Videos",
                                               "Favorites", "Links", "Contacts", "Saved Games", "Searches"};
    return v;
}

}  // namespace wr
