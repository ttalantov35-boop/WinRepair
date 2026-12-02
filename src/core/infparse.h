// Разбор INF пакета драйвера (Windows\INF\oem*.inf — копия исходного INF из хранилища драйверов): поставщик, класс
// устройств, версия и службы (драйверы), которые пакет ставит директивой AddService. Текст — UTF-8.
#pragma once
#include <map>
#include <string>
#include <vector>

namespace wr {

struct InfInfo {
    std::string provider, cls, classGuid, driverVer, catalog;
    std::vector<std::string> services;   // имена из AddService, без повторов
};

namespace inf {

inline std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
inline std::string Lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}
// Значение без кавычек и комментария «; …» (точка с запятой внутри кавычек не комментарий).
inline std::string Value(const std::string& v) {
    std::string o;
    bool q = false;
    for (char c : v) {
        if (c == '"') { q = !q; continue; }
        if (c == ';' && !q) break;
        o += c;
    }
    return Trim(o);
}
// Первое поле списка «a, b, c».
inline std::string First(const std::string& v) {
    std::string s = Value(v);
    size_t c = s.find(',');
    return Trim(c == std::string::npos ? s : s.substr(0, c));
}

}  // namespace inf

inline InfInfo ParseInf(const std::string& text) {
    InfInfo r;
    std::map<std::string, std::string> strings;   // [Strings] — без учёта регистра ключа
    std::map<std::string, std::string> version;
    std::vector<std::string> addService;
    std::string sec;
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        std::string line = inf::Trim(text.substr(p, e - p));
        p = e + 1;
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            size_t c = line.find(']');
            sec = inf::Lower(inf::Trim(line.substr(1, c == std::string::npos ? std::string::npos : c - 1)));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = inf::Lower(inf::Trim(line.substr(0, eq))), val = line.substr(eq + 1);
        if (!key.empty() && key.front() == '"' && key.back() == '"' && key.size() >= 2) key = key.substr(1, key.size() - 2);
        if (sec == "strings") { if (!strings.count(key)) strings[key] = inf::Value(val); }
        else if (sec == "version") version[key] = val;
        else if (key == "addservice") addService.push_back(inf::First(val));
    }
    auto expand = [&](std::string v) {
        for (int guard = 0; guard < 8; ++guard) {
            size_t a = v.find('%');
            if (a == std::string::npos) break;
            size_t b = v.find('%', a + 1);
            if (b == std::string::npos) break;
            auto it = strings.find(inf::Lower(v.substr(a + 1, b - a - 1)));
            v = v.substr(0, a) + (it == strings.end() ? v.substr(a + 1, b - a - 1) : it->second) + v.substr(b + 1);
        }
        return inf::Trim(v);
    };
    auto ver = [&](const char* k) { auto it = version.find(k); return it == version.end() ? std::string() : expand(inf::Value(it->second)); };
    r.provider = ver("provider");
    r.cls = ver("class");
    r.classGuid = inf::Lower(ver("classguid"));
    r.driverVer = ver("driverver");
    r.catalog = ver("catalogfile");
    if (r.catalog.empty()) r.catalog = ver("catalogfile.nt");
    if (r.catalog.empty()) r.catalog = ver("catalogfile.ntamd64");
    for (auto& s : addService) {
        std::string n = expand(s);
        if (n.empty()) continue;
        bool dup = false;
        for (const auto& x : r.services) if (inf::Lower(x) == inf::Lower(n)) dup = true;
        if (!dup) r.services.push_back(n);
    }
    return r;
}

}  // namespace wr
