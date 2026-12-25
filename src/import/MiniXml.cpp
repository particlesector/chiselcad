#include "MiniXml.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <system_error>
#include <utility>

namespace chisel::io {

namespace {

std::string decodeEntities(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        if (s[i] == '&') {
            if (s.compare(i, 5, "&amp;") == 0) {
                out += '&';
                i += 5;
                continue;
            }
            if (s.compare(i, 4, "&lt;") == 0) {
                out += '<';
                i += 4;
                continue;
            }
            if (s.compare(i, 4, "&gt;") == 0) {
                out += '>';
                i += 4;
                continue;
            }
            if (s.compare(i, 6, "&quot;") == 0) {
                out += '"';
                i += 6;
                continue;
            }
            if (s.compare(i, 6, "&apos;") == 0) {
                out += '\'';
                i += 6;
                continue;
            }
            // By its number, e.g. "&#10;" or "&#xA;" for the line breaks that some
            // programs write into SVG paths. Others than ASCII never matter here.
            if (s.compare(i, 2, "&#") == 0) {
                const bool hex = i + 2 < s.size() && (s[i + 2] == 'x' || s[i + 2] == 'X');
                const char* begin = s.data() + i + (hex ? 3 : 2);
                unsigned code = 0;
                const auto [end, ec] =
                    std::from_chars(begin, s.data() + s.size(), code, hex ? 16 : 10);
                if (ec == std::errc{} && end != s.data() + s.size() && *end == ';' && code < 128) {
                    out += static_cast<char>(code);
                    i = static_cast<std::size_t>(end - s.data()) + 1;
                    continue;
                }
            }
        }
        out += s[i++];
    }
    return out;
}

std::string trim(const std::string& s) {
    std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    std::size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// The '>' that ends the tag or declaration at `pos`: not one inside a quoted value, nor
// one inside the "[...]" of a <!DOCTYPE>.
std::size_t findTagEnd(const std::string& src, std::size_t pos) {
    char quote = 0;
    bool inBrackets = false;
    const bool isDeclaration = src.compare(pos, 2, "<!") == 0;
    for (; pos < src.size(); ++pos) {
        const char c = src[pos];
        if (quote) {
            if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (isDeclaration && (c == '[' || c == ']')) {
            inBrackets = c == '[';
        } else if (c == '>' && !inBrackets) {
            return pos;
        }
    }
    return std::string::npos;
}

} // namespace

std::vector<XmlEvent> tokenizeXml(const std::string& src) {
    std::vector<XmlEvent> events;
    std::size_t i = 0;
    while (i < src.size()) {
        std::size_t lt = src.find('<', i);
        if (lt == std::string::npos) {
            std::string text = trim(src.substr(i));
            if (!text.empty())
                events.push_back({XmlEvent::Kind::Text, "", {}, decodeEntities(text)});
            break;
        }
        if (lt > i) {
            std::string text = trim(src.substr(i, lt - i));
            if (!text.empty())
                events.push_back({XmlEvent::Kind::Text, "", {}, decodeEntities(text)});
        }
        if (src.compare(lt, 4, "<!--") == 0) {
            std::size_t end = src.find("-->", lt);
            i = (end == std::string::npos) ? src.size() : end + 3;
            continue;
        }
        if (src.compare(lt, 9, "<![CDATA[") == 0) {
            const std::size_t end = std::min(src.find("]]>", lt), src.size());
            std::string text = trim(src.substr(lt + 9, end - lt - 9));
            if (!text.empty())
                events.push_back({XmlEvent::Kind::Text, "", {}, std::move(text)});
            i = std::min(end + 3, src.size());
            continue;
        }
        if (src.compare(lt, 2, "<?") == 0) {
            const std::size_t end = src.find("?>", lt);
            i = (end == std::string::npos) ? src.size() : end + 2;
            continue;
        }
        const std::size_t end = findTagEnd(src, lt);
        if (end != std::string::npos && src[lt + 1] == '!') {
            i = end + 1;
            continue;
        }
        if (end == std::string::npos)
            break;

        if (lt + 1 < src.size() && src[lt + 1] == '/') {
            std::string tag = trim(src.substr(lt + 2, end - lt - 2));
            events.push_back({XmlEvent::Kind::End, tag, {}, ""});
            i = end + 1;
            continue;
        }

        std::string body = src.substr(lt + 1, end - lt - 1);
        bool selfClose = !body.empty() && body.back() == '/';
        if (selfClose)
            body.pop_back();

        std::size_t p = 0;
        while (p < body.size() && !std::isspace(static_cast<unsigned char>(body[p])))
            ++p;
        XmlEvent ev;
        ev.kind = XmlEvent::Kind::Start;
        ev.tag = body.substr(0, p);

        while (p < body.size()) {
            while (p < body.size() && std::isspace(static_cast<unsigned char>(body[p])))
                ++p;
            std::size_t nameStart = p;
            while (p < body.size() && body[p] != '=' &&
                   !std::isspace(static_cast<unsigned char>(body[p])))
                ++p;
            if (p == nameStart)
                break;
            std::string name = body.substr(nameStart, p - nameStart);
            while (p < body.size() && std::isspace(static_cast<unsigned char>(body[p])))
                ++p;
            if (p >= body.size() || body[p] != '=')
                continue; // valueless attribute — skip
            ++p;
            while (p < body.size() && std::isspace(static_cast<unsigned char>(body[p])))
                ++p;
            if (p >= body.size())
                break;
            char quote = body[p];
            if (quote != '"' && quote != '\'')
                break;
            ++p;
            std::size_t valStart = p;
            while (p < body.size() && body[p] != quote)
                ++p;
            std::string value = body.substr(valStart, p - valStart);
            if (p < body.size())
                ++p;
            ev.attrs[name] = decodeEntities(value);
        }
        events.push_back(ev);
        if (selfClose)
            events.push_back({XmlEvent::Kind::End, ev.tag, {}, ""});
        i = end + 1;
    }
    return events;
}

} // namespace chisel::io
