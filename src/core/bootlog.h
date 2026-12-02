// Журнал загрузки Windows (Windows\ntbtlog.txt; включается параметром BCD bootlog). Каждая загрузка дописывает
// заголовок «Microsoft (R) Windows (R) …», дату и строки «Loaded driver …» / «Did not load driver …» (в русской
// Windows — «Загружен драйвер …» / «Не загружен драйвер …»). Если Windows зависает при загрузке, последний
// загруженный драйвер последней загрузки — первый подозреваемый.
#pragma once
#include <string>
#include <vector>

namespace wr {

struct BootLogInfo {
    bool present = false;
    int sessions = 0;
    std::string date;                       // строка даты последней загрузки, как в журнале
    size_t loaded = 0;
    std::string last;                       // последний загруженный драйвер (имя файла)
    std::vector<std::string> notLoaded;     // не загружены в последней загрузке (обычно это нормально)
};

namespace bootlog {

inline std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
inline std::string LowerAscii(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}
inline bool EndsWith(const std::string& s, const char* e) {
    size_t n = std::char_traits<char>::length(e);
    return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}

}  // namespace bootlog

// text — содержимое ntbtlog.txt в UTF-8.
inline BootLogInfo ParseBootLog(const std::string& text) {
    BootLogInfo r;
    BootLogInfo cur;
    bool any = false, wantDate = false;
    size_t p = 0;
    while (p <= text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        std::string line = bootlog::Trim(text.substr(p, e - p));
        p = e + 1;
        if (line.empty()) continue;
        std::string l = bootlog::LowerAscii(line);
        if (l.find("microsoft (r) windows") != std::string::npos) {   // начало новой загрузки
            if (any) r = cur;
            cur = BootLogInfo();
            cur.sessions = r.sessions + 1;
            any = true;
            wantDate = true;
            continue;
        }
        if (wantDate) {
            wantDate = false;
            if (line.find('\\') == std::string::npos && line.find(':') != std::string::npos) { cur.date = line; continue; }
        }
        size_t bs = line.find('\\');
        if (bs == std::string::npos) continue;
        std::string path = bootlog::Trim(line.substr(bs)), pl = bootlog::LowerAscii(path);
        if (!bootlog::EndsWith(pl, ".sys") && !bootlog::EndsWith(pl, ".dll") && !bootlog::EndsWith(pl, ".exe")) continue;
        std::string head = bootlog::LowerAscii(line.substr(0, bs));
        bool notLoaded = head.find("not") != std::string::npos || head.find("\xD0\xBD\xD0\xB5 ") != std::string::npos ||   // «не »
                         head.find("\xD0\x9D\xD0\xB5 ") != std::string::npos;                                             // «Не »
        if (!any) { any = true; cur.sessions = 1; }
        std::string leaf = path.substr(path.find_last_of('\\') + 1);
        if (notLoaded) cur.notLoaded.push_back(leaf);
        else { ++cur.loaded; cur.last = leaf; }
    }
    if (any) r = cur;
    r.present = any;
    return r;
}

}  // namespace wr
