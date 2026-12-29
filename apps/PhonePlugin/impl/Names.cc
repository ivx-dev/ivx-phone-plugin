// Apache-2.0
#include "impl/Names.hh"

#include "impl/NamesTable.hh"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <sstream>

namespace phone::names {
namespace {

constexpr char32_t kBroken = 0xFFFD;

// The character at `at`, which moves past it; a byte that begins none is one broken character
char32_t next(const std::string& s, size_t& at) {
    const auto byte = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned char first = byte(at++);
    if (first < 0x80) return first;
    const size_t more = first >= 0xC2 && first <= 0xDF ? 1 : (first & 0xF0) == 0xE0 ? 2 : first >= 0xF0 && first <= 0xF4 ? 3 : 0;
    if (more == 0 || s.size() - at < more) return kBroken;
    char32_t c = first & (0x3F >> more);
    for (size_t i = 0; i < more; ++i) {
        if ((byte(at + i) & 0xC0) != 0x80) return kBroken;
        c = c << 6 | (byte(at + i) & 0x3F);
    }
    // Longer than it need be, a half of a pair, or past the last one
    if ((more == 2 && c < 0x800) || (more == 3 && c < 0x10000) || (c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) return kBroken;
    at += more;
    return c;
}

// The combining marks of Latin, Greek and Cyrillic. Not those of other scripts, where they can be the vowels of a name.
bool mark(char32_t c) {
    return (c >= 0x0300 && c <= 0x036F) || (c >= 0x0483 && c <= 0x0487) || (c >= 0x1AB0 && c <= 0x1AFF) ||
           (c >= 0x1DC0 && c <= 0x1DFF) || (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE20 && c <= 0xFE2F);
}

std::string without_marks(const std::string& s) {
    std::string out;
    for (size_t at = 0; at < s.size();) {
        const size_t from = at;
        if (!mark(next(s, at))) out.append(s, from, at - from);
    }
    return out;
}

}  // namespace

std::string spelled(const std::string& name) {
    std::string flat;
    for (size_t at = 0; at < name.size();) {
        const size_t from = at;
        const char32_t c = next(name, at);
        if (c < 0x80) {
            flat += char(c >= 'A' && c <= 'Z' ? c + 32 : c);
        } else if (c == kBroken) {
            flat += "\357\277\275";
        } else {
            const auto* l = std::lower_bound(std::begin(kLetters), std::end(kLetters), c, [](const Letter& a, char32_t b) { return a.letter < b; });
            if (l != std::end(kLetters) && l->letter == c) flat += l->apart;
            else flat.append(name, from, at - from);
        }
    }
    std::istringstream in(flat);
    std::string out, word;
    while (in >> word) out += (out.empty() ? "" : " ") + word;
    return out;
}

std::string fold(const std::string& name) {
    // Spelled once more for its spaces: a word of marks alone is no word
    return spelled(without_marks(spelled(name)));
}

bool Offer::covers(const std::vector<std::string>& names, Clock::time_point now) const {
    return !names.empty() && now - at_ < Lasts &&
           std::all_of(names.begin(), names.end(), [&](const std::string& n) { return std::find(names_.begin(), names_.end(), n) != names_.end(); });
}

}  // namespace phone::names
