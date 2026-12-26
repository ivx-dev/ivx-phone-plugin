// Apache-2.0, with parts ported from TrailCurrentGodwit hmi/src/phonebook.cpp at c63285a4e21ef073a00bd27c37c37ab3ef57e051
// (what was taken: see Vcard.hh), under the MIT licence (also in NOTICE):
//
//   Copyright (c) 2026 TrailCurrent Open Source
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
//   Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#include "impl/Vcard.hh"

#include <algorithm>
#include <cctype>
#include <set>

namespace phone::vcard {
namespace {

struct Prop { std::string name, params, value; };  // name and params upper case, params as written ("TYPE=CELL;TYPE=VOICE")
using Card = std::vector<Prop>;

std::string upper(std::string s) {
    for (auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

std::string simplified(const std::string& s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (c == ' ' || c == '\t') { space = !out.empty(); continue; }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

void replace_all(std::string& s, const std::string& a, const std::string& b) {
    for (size_t at = 0; (at = s.find(a, at)) != std::string::npos; at += b.size()) s.replace(at, a.size(), b);
}

std::string unescape(std::string v) {
    replace_all(v, "\\n", " ");
    replace_all(v, "\\N", " ");
    replace_all(v, "\\,", ",");
    replace_all(v, "\\;", ";");
    replace_all(v, "\\\\", "\\");
    return trim(v);
}

std::vector<std::string> split(const std::string& s, char by) {
    std::vector<std::string> out;
    size_t from = 0;
    for (size_t at; (at = s.find(by, from)) != std::string::npos; from = at + 1) out.push_back(s.substr(from, at - from));
    out.push_back(s.substr(from));
    return out;
}

std::vector<Card> cards(std::string text) {
    replace_all(text, "\r\n", "\n");
    replace_all(text, "\n ", "");   // unfolded
    replace_all(text, "\n\t", "");
    std::vector<Card> out;
    Card card;
    for (const auto& line : split(text, '\n')) {
        const auto u = upper(line);
        if (u == "BEGIN:VCARD") { card.clear(); continue; }
        if (u == "END:VCARD") { out.push_back(card); continue; }
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const auto k = line.substr(0, colon);
        const auto semi = k.find(';');
        card.push_back({upper(semi == std::string::npos ? k : k.substr(0, semi)),
                        semi == std::string::npos ? std::string() : upper(k.substr(semi + 1)), unescape(line.substr(colon + 1))});
    }
    return out;
}

std::string field(const Card& c, const std::string& name) {
    for (const auto& p : c) if (p.name == name && !p.value.empty()) return p.value;
    return {};
}

// FN, or "Given Family" from N when FN is empty
std::string name_of(const Card& c) {
    const auto fn = field(c, "FN");
    if (!fn.empty()) return fn;
    const auto n = split(field(c, "N"), ';');
    return simplified((n.size() > 1 ? n[1] : "") + " " + (n.empty() ? "" : n[0]));
}

std::string label_of(const std::string& params) {
    if (params.find("CELL") != std::string::npos) return "mobile";
    if (params.find("HOME") != std::string::npos) return "home";
    if (params.find("WORK") != std::string::npos) return "work";
    return "other";
}

std::vector<Number> numbers_of(const Card& c) {
    std::vector<Number> out;
    for (const auto& p : c)
        if (p.name == "TEL" && !p.value.empty()) out.push_back({label_of(p.params), p.value});
    // The mobile number first, as Godwit takes it for the one to call
    std::stable_partition(out.begin(), out.end(), [](const Number& n) { return n.label == "mobile"; });
    return out;
}

}  // namespace

std::string key(const std::string& number) {
    std::string digits;
    for (char c : number) if (std::isdigit(static_cast<unsigned char>(c))) digits += c;
    return digits.size() > 10 ? digits.substr(digits.size() - 10) : digits;
}

std::vector<Contact> contacts(const std::string& text) {
    const auto all = cards(text);
    std::vector<Contact> out;
    std::set<std::string> seen;
    // The first card is the phone owner's own
    for (size_t i = 1; i < all.size(); ++i) {
        auto numbers = numbers_of(all[i]);
        if (numbers.empty()) continue;
        auto name = name_of(all[i]);
        if (name.empty()) name = numbers.front().number;
        if (!seen.insert(name + "\n" + key(numbers.front().number)).second) continue;
        if (numbers.size() > 4) numbers.resize(4);
        out.push_back({name, numbers});
    }
    std::stable_sort(out.begin(), out.end(), [](const Contact& a, const Contact& b) { return upper(a.name) < upper(b.name); });
    return out;
}

std::vector<Recent> recents(const std::string& text, size_t most) {
    std::vector<Recent> out;
    for (const auto& c : cards(text)) {
        std::string params, stamp;
        bool typed = false;
        for (const auto& p : c) {
            if (p.name != "X-IRMC-CALL-DATETIME") continue;
            typed = true;
            params = p.params;
            stamp = p.value;
        }
        const auto numbers = numbers_of(c);
        if (numbers.empty() || !typed) continue;
        Recent r;
        r.kind = params.find("MISSED") != std::string::npos ? Kind::Missed
               : params.find("DIALED") != std::string::npos ? Kind::Out : Kind::In;
        r.number = numbers.front().number;
        r.name = name_of(c);
        std::tm tm{};
        if (stamp.size() >= 15 && strptime(stamp.substr(0, 15).c_str(), "%Y%m%dT%H%M%S", &tm)) {
            tm.tm_isdst = -1;
            r.when = stamp.back() == 'Z' ? timegm(&tm) : std::mktime(&tm);
        }
        out.push_back(r);
        if (out.size() == most) break;
    }
    return out;
}

}  // namespace phone::vcard
