// Спасение данных: разбор вывода «vssadmin list shadows» (теневые копии томов).
// Текст — на языке Windows, поэтому разбор идёт по устойчивым признакам, а не по словам:
//   строка с датой и временем       — дата набора снимков (берётся текст после первого «: »);
//   «(C:)\\?\Volume{…}»              — исходный том (буква в скобках; у тома без буквы её нет);
//   «\\?\GLOBALROOT\Device\…CopyN»  — сам снимок (на нём запись закрывается).
// Без зависимостей от Windows, проверяется в tests/test_verify.cpp.
#pragma once
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace wr {
namespace vss {

struct Entry {
    std::string device;    // \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN\ (с '\' в конце)
    int number = 0;
    char letter = 0;
    std::string created;
};

inline bool HasDateTime(const std::string& l) {   // есть дата (цифры с . / -) и время (h:mm)
    bool date = false, time = false;
    for (size_t i = 0; i + 4 < l.size(); ++i) {
        auto d = [&](size_t k) { return k < l.size() && isdigit((unsigned char)l[k]); };
        auto sep = [&](size_t k) { return k < l.size() && (l[k] == '.' || l[k] == '/' || l[k] == '-'); };
        if (d(i) && (sep(i + 1) || (d(i + 1) && sep(i + 2))) && (d(i + 2) || d(i + 3))) date = true;
        if (d(i) && l[i + 1] == ':' && d(i + 2) && d(i + 3)) time = true;
    }
    return date && time;
}

inline std::vector<Entry> Parse(const std::string& o) {
    static const char kDev[] = "\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy";
    std::vector<Entry> out;
    std::string created;
    char letter = 0;
    size_t p = 0;
    while (p < o.size()) {
        size_t e = o.find('\n', p);
        if (e == std::string::npos) e = o.size();
        std::string line = o.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t g = line.find(kDev);
        if (g != std::string::npos) {
            Entry s;
            s.device = line.substr(g);
            size_t sp = s.device.find_first_of(" \t");
            if (sp != std::string::npos) s.device.resize(sp);
            s.number = atoi(s.device.c_str() + strlen(kDev));
            if (s.device.back() != '\\') s.device += "\\";
            s.letter = letter;
            s.created = created;
            out.push_back(s);
            letter = 0;
        } else if (line.find("\\\\?\\Volume{") != std::string::npos) {
            size_t k = line.find(":)");
            letter = (k != std::string::npos && k >= 2 && line[k - 2] == '(' && isalpha((unsigned char)line[k - 1])) ? (char)toupper((unsigned char)line[k - 1]) : 0;
        } else if (HasDateTime(line)) {
            size_t k = line.find(": ");
            created = k != std::string::npos ? line.substr(k + 2) : line;
            while (!created.empty() && created.front() == ' ') created.erase(created.begin());
        }
    }
    return out;
}

}  // namespace vss
}  // namespace wr
