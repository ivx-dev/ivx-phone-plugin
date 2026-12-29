// How names are compared, and how long an offer of names stands (apps/PhonePlugin/impl/Names), alone: names_test [CASE] (or
// PHONE_CASE=name). The names are invented. Apache-2.0.
#include "impl/Names.hh"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #c); std::exit(1); } } while (false)

using phone::names::fold;
using phone::names::Offer;
using phone::names::spelled;

namespace {

void found_without_marks_and_case() {
    const std::vector<std::vector<std::string>> one = {
        {"stefan", "Ștefan", "ȘTEFAN", "Ştefan", "S\u0326tefan", "  STEFAN "},   // comma, cedilla, two characters
        {"olmez", "Ölmez", "ÖLMEZ", "O\u0308lmez", "ölmez"},
        {"ilker", "İlker", "ılker", "Ilker"},
        {"strauss", "Strauß", "STRAUẞ", "STRAUSS"},
        {"aegir soren", "Ægir Søren", "ÆGIR  SØREN"},
        {"lukasz dordevic", "Łukasz Đorđević", "łukasz đorđevic"},
        {"thora gudny", "Þóra Guðny"},
        {"nguyen thi huong", "Nguyễn Thị Hương", "NGUYÊ\u0303N THI\u0323 HU\u031BO\u031Bng"},
        {"oeuvre", "Œuvre"},
        {"γιωργοσ", "Γιώργος", "ΓΙΏΡΓΟΣ"},
        {"андреи", "Андрей", "АНДРЕЙ", "Андреи\u0306"},
        {"петр", "Пётр"},
        {"anna maria", "Anna\u00a0Maria"},
    };
    for (const auto& names : one)
        for (const auto& n : names) {
            if (fold(n) != names[0]) std::fprintf(stderr, "%s: %s\n", n.c_str(), fold(n).c_str());
            CHECK(fold(n) == names[0]);
        }
    CHECK(fold("Ann") != fold("Anna") && fold("Ștefan") != fold("Stefana"));
    CHECK(fold("\u0308").empty() && fold(" \u0301 \u0308 ").empty() && fold("Ann \u0301").compare("ann") == 0);
    CHECK(fold("美咲") == "美咲" && fold("Ann \U0001F600") == "ann \U0001F600");   // other writing as it is
}

void marks_tell_apart() {
    for (const auto& [with, without] : std::map<std::string, std::string>{
             {"Ștefan", "Stefan"}, {"Łucja", "Lucja"}, {"Strauß", "Strauss"}, {"Ægir", "Aegir"}, {"Ilgın", "Ilgin"}, {"Пётр", "Петр"}}) {
        CHECK(spelled(with) != spelled(without));
        CHECK(fold(with) == fold(without));
    }
    CHECK(spelled("ȘTEFAN") == spelled("s\u0326tefan") && spelled("Nguyễn") == spelled("Nguye\u0302\u0303n"));
}

void broken_text() {
    // A lone byte, a character cut at the end or in the middle, one written longer than it is, a half of a pair, past the last one
    for (const char* n : {"\xff", "Ann\xc8", "Ann\xe1\xba", "\xe1\xbann", "\xf0\x9f\x98", "\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\x80\x80"}) {
        const std::string f = fold(n);
        CHECK(f.find("\ufffd") != std::string::npos && fold(f) == f);
    }
    CHECK(fold("An\xffn") != fold("Ann") && fold("An\xffna") == "an\ufffdna");
    CHECK(fold(std::string("Ștefan").substr(0, 1)) == "\ufffd");
}

void offer_lasts_two_minutes() {
    const auto t = Offer::Clock::time_point{} + std::chrono::hours(1);
    const std::chrono::seconds s{1};
    Offer o;
    CHECK(!o.covers({"Ann"}, t));
    o.made({"Ann", "Ann Example"}, t);
    CHECK(o.covers({"Ann"}, t + 119 * s) && o.covers({"Ann", "Ann Example"}, t));
    CHECK(!o.covers({"Ann"}, t + 120 * s));                       // the time is over
    CHECK(!o.covers({"Ben"}, t) && !o.covers({"Ann", "Ben"}, t) && !o.covers({}, t));   // not offered
    o.again(t + 100 * s);
    CHECK(o.covers({"Ann"}, t + 219 * s) && !o.covers({"Ann"}, t + 220 * s));
    o.made({"Ben", "Ben Sample"}, t);                             // the last one only
    CHECK(o.covers({"Ben"}, t) && !o.covers({"Ann"}, t));
    o.forget();
    CHECK(!o.covers({"Ben"}, t));
}

}  // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> cases = {
        {"found_without_marks_and_case", found_without_marks_and_case},
        {"marks_tell_apart", marks_tell_apart},
        {"broken_text", broken_text},
        {"offer_lasts_two_minutes", offer_lasts_two_minutes},
    };
    const char* env = std::getenv("PHONE_CASE");
    const std::string only = argc > 1 ? argv[1] : env ? env : "";
    int ran = 0;
    for (const auto& [name, f] : cases) {
        if (!only.empty() && only != name) continue;
        f();
        std::printf("PASS %s\n", name.c_str());
        ++ran;
    }
    if (ran == 0) {
        std::fprintf(stderr, "no case %s\n", only.c_str());
        return 2;
    }
    return 0;
}
