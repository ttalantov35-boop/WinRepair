// Драйвер из малого дампа ядра (Minidump\*.dmp, PAGEDU64, триаж-дамп) без отладчика: список загруженных модулей
// с адресами, адрес сбоя из параметров кода остановки, место остановки (RIP), адрес исключения и стек вызовов.
// Модуль, в чей диапазон адресов попадает адрес сбоя или стек, — кандидат в виновники (как в BlueScreenView).
// Только 64-разрядные дампы; для 32-разрядных и полных дампов — только заголовок (core/dumpheader.h).
#pragma once
#include "dumpheader.h"

#include <algorithm>
#include <string>
#include <vector>

namespace wr {

struct KDumpModule {
    std::string name;            // как в дампе: «nvlddmkm.sys»
    uint64_t base = 0, size = 0;
    uint32_t timestamp = 0;      // время сборки файла (TimeDateStamp)
};

struct KDumpCandidate {
    std::string name;            // имя модуля
    std::string how;             // «адрес сбоя в параметре», «место остановки», «адрес исключения», «стек вызовов»
    bool core = false;           // ядро Windows (ntoskrnl, hal): само по себе не виновник — смотрят следующий модуль
};

struct KDumpCrash {
    bool ok = false;             // список модулей прочитан
    bool addrs = false;          // адреса модулей правдоподобны — можно искать виновника
    std::string error;
    DumpInfo hdr;
    std::vector<KDumpModule> modules;
    std::vector<KDumpCandidate> cands;   // по убыванию значимости, без повторов
    uint64_t rip = 0, excAddr = 0;
    // первый кандидат не из ядра Windows (или ядро, если других нет)
    const KDumpCandidate* culprit() const {
        for (const auto& c : cands) if (!c.core) return &c;
        return cands.empty() ? nullptr : &cands[0];
    }
};

namespace kdump {

inline std::string Lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

inline bool IsCoreModule(const std::string& name) {
    std::string n = Lower(name);
    for (const char* c : {"ntoskrnl.exe", "ntkrnlmp.exe", "ntkrnlpa.exe", "ntkrpamp.exe", "ntkrla57.exe", "hal.dll", "halmacpi.dll", "halacpi.dll",
                          "halaacpi.dll", "kdcom.dll", "kd.dll"})
        if (n == c) return true;
    return false;
}

// Какой параметр кода остановки содержит адрес кода, на котором произошёл сбой (0 — нет такого).
inline int AddressParam(uint32_t code) {
    switch (code) {
        case 0x0A: case 0xD1: case 0xC5: case 0xD3: return 4;   // IRQL_NOT_LESS_OR_EQUAL, DRIVER_IRQL_NOT_LESS_OR_EQUAL …
        case 0x1E: case 0x7E: case 0x8E: case 0x3B: case 0x116: case 0x1000007E: case 0x1000008E: case 0x1000001E: return 2;
        case 0x50: case 0xD5: case 0xD6: case 0xBE: case 0xFC: case 0xCD: return 3;
        case 0xCE: case 0xCB: return 0;
    }
    return 0;
}

inline bool KernelAddr(uint64_t a) { return a >= 0xFFFF800000000000ull && a != ~0ull; }

inline std::string Utf16ToUtf8(const uint8_t* p, size_t chars) {
    std::string o;
    for (size_t i = 0; i < chars; ++i) {
        uint32_t c = (uint32_t)(p[2 * i] | (p[2 * i + 1] << 8));
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < chars) {
            uint32_t d = (uint32_t)(p[2 * i + 2] | (p[2 * i + 3] << 8));
            if (d >= 0xDC00 && d <= 0xDFFF) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); ++i; }
        }
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
        else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    }
    return o;
}

inline bool PlausibleName(const std::string& s) {
    if (s.empty() || s.size() > 255) return false;
    for (unsigned char c : s) if (c < 0x20) return false;
    return s.find('.') != std::string::npos;
}

}  // namespace kdump

// d/n — весь файл малого дампа.
inline KDumpCrash ParseKernelMinidump(const uint8_t* d, size_t n) {
    KDumpCrash r;
    r.hdr = parseDumpHeader(d, n);
    if (!r.hdr.ok) { r.error = r.hdr.error; return r; }
    if (!r.hdr.is64) { r.error = "32-разрядный дамп: список драйверов не разбирается"; return r; }
    auto u32 = [&](size_t o) -> uint32_t { return o + 4 <= n ? (uint32_t)(d[o] | (d[o + 1] << 8) | ((uint32_t)d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24)) : 0u; };
    auto u64 = [&](size_t o) -> uint64_t { return (uint64_t)u32(o) | ((uint64_t)u32(o + 4) << 32); };
    const size_t T = 0x2000;   // TRIAGE_DUMP64 сразу за заголовком DUMP_HEADER64
    if (n < T + 0x60) { r.error = "Нет данных малого дампа (это не minidump)"; return r; }
    uint32_t ctxOff = u32(T + 0x0C), excOff = u32(T + 0x10), stackOff = u32(T + 0x28), stackSize = u32(T + 0x2C);
    uint32_t drvOff = u32(T + 0x30), drvCount = u32(T + 0x34);
    uint64_t top = u64(T + 0x48);
    if (drvCount == 0 || drvCount > 4096 || drvOff < T || (uint64_t)drvOff + (uint64_t)drvCount * 0x90 > n) {
        r.error = "Список драйверов в дампе не найден (это не малый дамп или формат не распознан)";
        return r;
    }
    // DUMP_DRIVER_ENTRY64: ULONG DriverNameOffset; ULONG pad; KLDR_DATA_TABLE_ENTRY64 (DllBase +0x30, SizeOfImage +0x40, TimeDateStamp +0x80)
    size_t goodAddr = 0;
    for (uint32_t i = 0; i < drvCount; ++i) {
        size_t e = drvOff + (size_t)i * 0x90;
        uint32_t no = u32(e);
        if (no == 0 || (uint64_t)no + 4 > n) continue;
        uint32_t len = u32(no);   // DUMP_STRING: длина в символах, затем UTF-16
        std::string name;
        if (len > 0 && len < 512 && (uint64_t)no + 4 + (uint64_t)len * 2 <= n) name = kdump::Utf16ToUtf8(d + no + 4, len);
        if (!kdump::PlausibleName(name) && len > 0 && len % 2 == 0 && len < 1024 && (uint64_t)no + 4 + len <= n) name = kdump::Utf16ToUtf8(d + no + 4, len / 2);   // длина в байтах
        while (!name.empty() && name.back() == '\0') name.pop_back();
        if (!kdump::PlausibleName(name)) continue;
        size_t bs = name.find_last_of('\\');
        if (bs != std::string::npos) name = name.substr(bs + 1);
        KDumpModule m;
        m.name = name;
        m.base = u64(e + 8 + 0x30);
        m.size = u32(e + 8 + 0x40);
        m.timestamp = u32(e + 8 + 0x80);
        if (kdump::KernelAddr(m.base) && m.size > 0 && m.size < 0x40000000) ++goodAddr;
        r.modules.push_back(m);
    }
    if (r.modules.empty()) { r.error = "Имена драйверов в дампе не прочитаны"; return r; }
    r.ok = true;
    r.addrs = goodAddr * 10 >= r.modules.size() * 8;
    if (!r.addrs) return r;

    auto modAt = [&](uint64_t a) -> const KDumpModule* {
        if (!kdump::KernelAddr(a)) return nullptr;
        for (const auto& m : r.modules)
            if (a >= m.base && a - m.base < m.size) return &m;
        return nullptr;
    };
    auto add = [&](const KDumpModule* m, const char* how) {
        if (!m) return;
        for (const auto& c : r.cands) if (kdump::Lower(c.name) == kdump::Lower(m->name)) return;
        r.cands.push_back({m->name, how, kdump::IsCoreModule(m->name)});
    };
    int ap = kdump::AddressParam(r.hdr.bugcheck);
    if (ap) add(modAt(r.hdr.param[ap - 1]), "адрес сбоя в параметре кода остановки");
    if (excOff && (uint64_t)excOff + 0x18 <= n) { r.excAddr = u64(excOff + 0x10); add(modAt(r.excAddr), "адрес исключения"); }
    if (ctxOff && (uint64_t)ctxOff + 0x100 <= n) { r.rip = u64(ctxOff + 0xF8); add(modAt(r.rip), "место остановки (RIP)"); }
    if (!ap)
        for (int i = 0; i < 4; ++i) add(modAt(r.hdr.param[i]), "адрес в параметре кода остановки");
    if (stackOff && stackSize && stackSize <= 0x40000 && (uint64_t)stackOff + stackSize <= n) {
        (void)top;
        for (size_t o = 0; o + 8 <= stackSize; o += 8) add(modAt(u64(stackOff + o)), "стек вызовов");
    }
    return r;
}

}  // namespace wr
