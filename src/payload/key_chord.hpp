#pragma once

// Pure key chord parser (e.g. "ctrl+a", "shift+tab", "ctrl+shift+s").
// No Windows or game dependencies, so unit tests run standalone.

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace key_chord {

inline std::string normalize_part(std::string_view part)
{
    while (!part.empty() && std::isspace(static_cast<unsigned char>(part.front())))
        part.remove_prefix(1);
    while (!part.empty() && std::isspace(static_cast<unsigned char>(part.back())))
        part.remove_suffix(1);
    std::string out;
    out.reserve(part.size());
    for (unsigned char c : part)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

// Split a key or chord spec on '+'. Returns an empty vector for invalid chord
// syntax (empty string, leading/trailing '+', empty segment like "ctrl++a").
// A spec without '+' is one key and is returned unchanged, so " " stays the space key;
// a literal single "+" is returned as {"+"}.
inline std::vector<std::string> split(const std::string& spec)
{
    if (spec.empty())
        return {};
    if (spec == "+" || spec.find('+') == std::string::npos)
        return {spec};

    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true)
    {
        const std::size_t plus = spec.find('+', start);
        const std::string_view raw =
            plus == std::string::npos ? std::string_view(spec).substr(start)
                                      : std::string_view(spec).substr(start, plus - start);
        std::string part = normalize_part(raw);
        if (part.empty())
            return {};
        parts.push_back(std::move(part));
        if (plus == std::string::npos)
            break;
        start = plus + 1;
    }
    return parts;
}

} // namespace key_chord
