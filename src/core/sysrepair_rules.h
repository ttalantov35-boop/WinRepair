// Правила окна «Раздел EFI / Пуск / Печать / Проверка памяти»: что лежит на разделе EFI (ESP) и что из этого можно перенести, когда раздел
// переполнен (обновление откатывается с 0x800f0922), результаты проверки памяти Windows (журнал System,
// MemoryDiagnostics-Results), пороги свободного места. Без Windows API — проверяется тестами.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace wr {
namespace sysrep {

inline std::string Lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// Что это за элемент раздела EFI (путь от корня раздела, через «\»).
enum class EspKind { Windows, OtherOs, Vendor, Other };

inline EspKind EspClassify(const std::string& rel) {
    std::string r = Lower(rel);
    while (!r.empty() && r[0] == '\\') r.erase(0, 1);
    if (r.rfind("efi\\microsoft", 0) == 0 || r == "efi\\boot" || r.rfind("efi\\boot\\", 0) == 0) return EspKind::Windows;
    if (r == "efi" || r == "system volume information" || r == "boot" || r.rfind("boot\\", 0) == 0 || r == "bootmgr" || r == "bootmgr.efi" ||
        r == "recovery" || r.rfind("recovery\\", 0) == 0 || r == "bootnxt" || r == "bootsect.bak") return EspKind::Windows;
    if (r.rfind("efi\\", 0) == 0) {
        std::string v = r.substr(4);
        size_t s = v.find('\\');
        std::string top = s == std::string::npos ? v : v.substr(0, s);
        static const char* os[] = {"ubuntu", "debian", "fedora", "redhat", "centos", "opensuse", "suse", "arch", "manjaro", "mint", "linuxmint",
                                   "pop", "elementary", "kali", "gentoo", "nixos", "void", "zorin", "grub", "refind", "systemd", "linux", "clover",
                                   "opencore", "oc", "apple", "freebsd", "proxmox", "alt", "astra", "redos", "rosa"};
        for (const char* o : os) if (top == o) return EspKind::OtherOs;
        if (top.size() > 4 && top.compare(top.size() - 4, 4, ".efi") == 0) return EspKind::Other;   // файл прямо в EFI
        return EspKind::Vendor;
    }
    return EspKind::Other;   // файлы и папки в корне раздела, кроме EFI
}

inline bool EspMovable(EspKind k) { return k == EspKind::Vendor || k == EspKind::Other; }

// Свободное место на ESP: 2 — мало (обновление может откатиться с 0x800f0922), 1 — на пределе, 0 — достаточно.
// Microsoft называет проблемным 10 МБ и меньше.
inline int EspSpaceLevel(uint64_t freeBytes) {
    const uint64_t MB = 1024ull * 1024ull;
    if (freeBytes <= 10 * MB) return 2;
    if (freeBytes < 20 * MB) return 1;
    return 0;
}

// Проверка памяти Windows: 1201/1101 — ошибок нет, 1202/1102 — найдены ошибки оборудования, 0 — другое событие.
inline int MemDiagVerdict(unsigned id) {
    if (id == 1201 || id == 1101) return 1;
    if (id == 1202 || id == 1102) return -1;
    return 0;
}

// Имя для папки копии: «EFI\HP\BIOS» → «EFI_HP_BIOS».
inline std::string SafeName(const std::string& rel) {
    std::string o;
    for (char c : rel) o += (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') ? '_' : c;
    while (!o.empty() && o[0] == '_') o.erase(0, 1);
    if (o.size() > 60) o.resize(60);
    return o.empty() ? std::string("item") : o;
}

}  // namespace sysrep
}  // namespace wr
