// Обновления Windows: платформонезависимая часть (покрыта тестами tests/test_core.cpp).
//  * классификация пакетов CBS (SOFTWARE\Microsoft\Windows\CurrentVersion\Component Based Servicing\Packages);
//  * состояние пакета (CurrentState) текстом;
//  * KB и тип обновления из манифеста %WinDir%\servicing\Packages\<пакет>.mum;
//  * поля EventData событий Microsoft-Windows-WindowsUpdateClient (19 — установлено, 20 — ошибка);
//  * расшифровка частых кодов ошибок Центра обновления.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include "textutil.h"

namespace wr {

// ---- состояние пакета CBS (CurrentState) -------------------------------------------------------------------
inline const char* CbsStateText(uint32_t s) {
    switch (s) {
        case 0x00: return "отсутствует";
        case 0x05: return "ожидает удаления";
        case 0x10: return "разрешается";
        case 0x20: return "разрешён";
        case 0x30: return "подготавливается";
        case 0x40: return "подготовлен";
        case 0x50: return "заменён более новым";
        case 0x60: return "ожидает установки (после перезагрузки)";
        case 0x65: return "установлен частично";
        case 0x70: return "установлен";
        case 0x80: return "постоянный (не удаляется)";
        default: return "неизвестно";
    }
}

// ---- классификация по имени пакета ------------------------------------------------------------------------
enum class UpdKind { Lcu, Ssu, DotNet, Kb, Feature, Other };

inline bool UpdTopLevel(const std::string& name) { return name.rfind("Package_for_", 0) == 0; }   // Package_1_for_… — части пакета
inline UpdKind UpdKindOf(const std::string& name) {
    if (name.find("RollupFix") != std::string::npos) return UpdKind::Lcu;
    if (name.find("ServicingStack") != std::string::npos) return UpdKind::Ssu;
    if (name.find("DotNetRollup") != std::string::npos) return UpdKind::DotNet;
    if (name.rfind("Package_for_KB", 0) == 0) return UpdKind::Kb;
    if (name.find("FeaturePack") != std::string::npos || name.find("FeatureUpdate") != std::string::npos) return UpdKind::Feature;
    return UpdKind::Other;
}
inline const char* UpdKindText(UpdKind k) {
    switch (k) {
        case UpdKind::Lcu: return "накопительное (LCU)";
        case UpdKind::Ssu: return "стек обслуживания (SSU)";
        case UpdKind::DotNet: return ".NET Framework";
        case UpdKind::Kb: return "обновление";
        case UpdKind::Feature: return "пакет функций";
        default: return "пакет";
    }
}
// "Package_for_KB5034441~31bf3856ad364e35~amd64~~10.0.1.0" -> "KB5034441"; иначе "".
inline std::string UpdKbFromName(const std::string& name) {
    size_t p = name.find("KB");
    if (p == std::string::npos) return "";
    size_t e = p + 2;
    while (e < name.size() && name[e] >= '0' && name[e] <= '9') ++e;
    return e - p >= 8 ? name.substr(p, e - p) : "";   // KB + не меньше 6 цифр
}
// Версия из имени (последний сегмент после «~»): "…~~22621.4317.1.12" -> "22621.4317.1.12".
inline std::string UpdVersionFromName(const std::string& name) {
    size_t p = name.rfind('~');
    return p == std::string::npos ? "" : name.substr(p + 1);
}

// Значение атрибута attr у первого элемента <tag …> в XML-тексте манифеста (без разбора XML целиком).
inline std::string XmlAttr(const std::string& xml, const std::string& tag, const std::string& attr) {
    size_t p = 0;
    std::string open = "<" + tag;
    while ((p = xml.find(open, p)) != std::string::npos) {
        size_t after = p + open.size();
        if (after < xml.size() && (xml[after] == ' ' || xml[after] == '\t' || xml[after] == '\r' || xml[after] == '\n')) break;
        p = after;
    }
    if (p == std::string::npos) return "";
    size_t end = xml.find('>', p);
    std::string el = xml.substr(p, end == std::string::npos ? std::string::npos : end - p);
    for (char q : {'"', '\''}) {
        std::string key = " " + attr + "=" + q;
        size_t a = el.find(key);
        if (a == std::string::npos) { key = "\n" + attr + "=" + q; a = el.find(key); }
        if (a == std::string::npos) { key = "\t" + attr + "=" + q; a = el.find(key); }
        if (a == std::string::npos) continue;
        a += key.size();
        size_t b = el.find(q, a);
        if (b != std::string::npos) return el.substr(a, b - a);
    }
    return "";
}
inline const char* UpdReleaseTypeText(const std::string& rt) {
    std::string l = toLowerUtf8(rt);
    if (l == "security update") return "обновление безопасности";
    if (l == "update") return "обновление";
    if (l == "hotfix") return "исправление";
    if (l == "service pack") return "пакет обновлений";
    if (l == "feature pack") return "пакет функций";
    if (l == "language pack") return "языковой пакет";
    return "";
}

// Значение <Data Name='name'>…</Data> из XML события.
inline std::string EventDataValue(const std::string& xml, const std::string& name) {
    for (char q : {'\'', '"'}) {
        std::string key = std::string("<Data Name=") + q + name + q + ">";
        size_t a = xml.find(key);
        if (a == std::string::npos) continue;
        a += key.size();
        size_t b = xml.find("</Data>", a);
        if (b == std::string::npos) return "";
        return xml.substr(a, b - a);
    }
    return "";
}

// ---- коды ошибок Центра обновления / обслуживания ---------------------------------------------------------
struct WuCode { uint32_t code; const char* ru; const char* en; };
inline const WuCode* WuCodeTable(size_t& n) {
    static const WuCode t[] = {
        {0x80070002, "файл не найден — повреждён кэш загрузок: «Сброс Центра обновления», затем повторить", "file not found — the download cache is damaged: \"Reset Windows Update\", then retry"},
        {0x80070003, "путь не найден — повреждён кэш загрузок: «Сброс Центра обновления»", "path not found — the download cache is damaged: \"Reset Windows Update\""},
        {0x80070005, "отказано в доступе — права на папки обновлений или антивирус", "access denied — permissions on the update folders or an antivirus"},
        {0x8007000D, "данные повреждены — «Сброс Центра обновления», затем DISM /RestoreHealth", "the data is corrupted — \"Reset Windows Update\", then DISM /RestoreHealth"},
        {0x80070020, "файл занят другой программой (часто антивирус) — повторить в режиме чистой загрузки", "a file is in use by another program (often an antivirus) — retry in a clean boot"},
        {0x80070070, "недостаточно места на диске", "not enough disk space"},
        {0x80070422, "служба Центра обновления отключена — включите службы wuauserv, BITS", "the Windows Update service is disabled — enable the wuauserv and BITS services"},
        {0x80070643, "ошибка установщика: часто .NET или обновление среды WinRE, когда раздел восстановления мал", "installer error: often .NET or a WinRE update when the recovery partition is too small"},
        {0x80070BC2, "нужна перезагрузка, чтобы завершить установку", "a restart is required to finish the installation"},
        {0x80073701, "в хранилище компонентов отсутствуют сборки — DISM /RestoreHealth", "assemblies are missing from the component store — DISM /RestoreHealth"},
        {0x80073712, "хранилище компонентов повреждено — DISM /RestoreHealth (при ошибке — с /Source)", "the component store is corrupted — DISM /RestoreHealth (with /Source if it fails)"},
        {0x8007371B, "транзакция компонентов не завершена (отсутствуют файлы) — DISM /RestoreHealth", "the component transaction is incomplete (files missing) — DISM /RestoreHealth"},
        {0x800F081F, "нет источника файлов для восстановления — DISM /RestoreHealth /Source с образом той же версии", "no source for repair files — DISM /RestoreHealth /Source with an image of the same version"},
        {0x800F0831, "нет предыдущего пакета (манифест) — установить предыдущее накопительное обновление или DISM /RestoreHealth", "a previous package (manifest) is missing — install the previous cumulative update or run DISM /RestoreHealth"},
        {0x800F0845, "сбой при установке; часто откат на этапе загрузки — удалить последнее обновление и повторить", "installation failure, often a rollback during boot — uninstall the last update and retry"},
        {0x800F0922, "не удалось применить: мало места в системном разделе (System Reserved / ESP), VPN или повреждение — проверить разделы и повторить", "could not apply: not enough space in the system partition (System Reserved / ESP), a VPN or damage — check the partitions and retry"},
        {0x800F0988, "нужна очистка хранилища компонентов — DISM /StartComponentCleanup", "the component store needs cleanup — DISM /StartComponentCleanup"},
        {0x80240017, "обновление не подходит для этой системы", "the update is not applicable to this system"},
        {0x80240034, "загрузка обновления не удалась — «Сброс Центра обновления»", "the update download failed — \"Reset Windows Update\""},
        {0x8024402C, "нет связи с сервером обновлений: прокси или DNS", "no connection to the update server: proxy or DNS"},
        {0x8024401C, "истекло время ожидания сервера обновлений — сеть", "the update server timed out — network"},
        {0x8024A105, "сбой агента Центра обновления — перезагрузка или «Сброс Центра обновления»", "Windows Update agent failure — restart or \"Reset Windows Update\""},
        {0x80072EE2, "нет связи с сервером обновлений (тайм-аут) — сеть, прокси, брандмауэр", "no connection to the update server (timeout) — network, proxy, firewall"},
        {0x80072EFE, "соединение с сервером обновлений разорвано — сеть, прокси, антивирус", "the connection to the update server was dropped — network, proxy, antivirus"},
        {0xC1900101, "ошибка драйвера при обновлении версии Windows — обновить драйверы, отключить лишние устройства", "a driver error during the Windows version upgrade — update drivers, disconnect extra devices"},
        {0xC1900208, "несовместимая программа блокирует обновление версии — удалить её", "an incompatible program blocks the version upgrade — uninstall it"},
    };
    n = sizeof t / sizeof t[0];
    return t;
}
inline bool ParseHexCode32(std::string s, uint32_t& out) {
    s = trim(s);
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    if (s.empty() || s.size() > 8) return false;
    uint32_t v = 0;
    for (char c : s) {
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    out = v;
    return true;
}
// "0x800f0922" -> пояснение; "" если код неизвестен или не разобран.
inline std::string ExplainWuCode(const std::string& code, bool en = false) {
    uint32_t c = 0;
    if (!ParseHexCode32(code, c)) return "";
    size_t n;
    const WuCode* t = WuCodeTable(n);
    for (size_t i = 0; i < n; ++i) if (t[i].code == c) return en ? t[i].en : t[i].ru;
    return "";
}

}  // namespace wr
