#pragma once

// Pure parsing, filtering, and tail-capping helpers for Bedrock Content Log files.
// No Windows or game dependencies, so unit tests run standalone.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace content_log_parse {

struct Line {
    std::string time;
    std::string tag;
    std::string level;
    std::string message;
    std::string raw;
};

inline std::string to_lower(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

inline std::string trim_copy(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return std::string(s);
}

// Parse a Bedrock Content Log line such as:
//   "12:34:56[UI][error]-Some error message"
//   "12:34:56[Scripting][inform] Hello world"
// Falls back cleanly to raw line in `message` if the format does not match.
inline Line parse_line(const std::string& raw_line)
{
    Line out;
    out.raw = raw_line;
    while (!out.raw.empty() && (out.raw.back() == '\r' || out.raw.back() == ' '))
        out.raw.pop_back();

    std::string_view sv = out.raw;
    const std::size_t b1 = sv.find('[');
    if (b1 == std::string_view::npos)
    {
        out.message = out.raw;
        return out;
    }

    const std::size_t e1 = sv.find(']', b1 + 1);
    if (e1 == std::string_view::npos)
    {
        out.message = out.raw;
        return out;
    }

    // Time prefix before the first '[' (e.g. "12:34:56").
    out.time = trim_copy(sv.substr(0, b1));
    out.tag = trim_copy(sv.substr(b1 + 1, e1 - b1 - 1));

    std::string_view rest = sv.substr(e1 + 1);
    if (!rest.empty() && rest.front() == '[')
    {
        const std::size_t e2 = rest.find(']', 1);
        if (e2 != std::string_view::npos)
        {
            out.level = trim_copy(rest.substr(1, e2 - 1));
            rest = rest.substr(e2 + 1);
        }
    }

    if (!rest.empty() && (rest.front() == '-' || rest.front() == ':'))
        rest.remove_prefix(1);
    out.message = trim_copy(rest);
    return out;
}

inline bool matches(const Line& line, const std::string& filter, const std::string& tag, const std::string& level)
{
    if (!tag.empty())
    {
        if (to_lower(line.tag).find(to_lower(tag)) == std::string::npos)
            return false;
    }
    if (!level.empty())
    {
        if (to_lower(line.level) != to_lower(level))
            return false;
    }
    if (!filter.empty())
    {
        if (line.raw.find(filter) == std::string::npos)
            return false;
    }
    return true;
}

inline std::vector<Line> parse_and_filter(const std::string& text, const std::string& filter = {},
                                          const std::string& tag = {}, const std::string& level = {})
{
    std::vector<Line> lines;
    std::size_t start = 0;
    while (start < text.size())
    {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos)
            end = text.size();
        Line parsed = parse_line(text.substr(start, end - start));
        if (!parsed.raw.empty() && matches(parsed, filter, tag, level))
            lines.push_back(std::move(parsed));
        start = end + 1;
    }
    return lines;
}

// Keep at most max_kb * 1024 bytes from the end of `text`, aligned to a line boundary.
// When max_kb <= 0, returns `text` unchanged.
inline std::string cap_tail_bytes(const std::string& text, int max_kb)
{
    if (max_kb <= 0)
        return text;
    const std::size_t limit = static_cast<std::size_t>(max_kb) * 1024;
    if (text.size() <= limit)
        return text;
    std::size_t start = text.size() - limit;
    const std::size_t nl = text.find('\n', start);
    if (nl != std::string::npos && nl + 1 < text.size())
        start = nl + 1;
    return text.substr(start);
}

} // namespace content_log_parse
