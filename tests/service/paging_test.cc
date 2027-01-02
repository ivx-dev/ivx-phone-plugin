// When a lost phone is paged again (apps/PhonePlugin/impl/Paging.hh), with a clock of the test's: paging_test [CASE]
// (or PHONE_CASE=name). CON-T01: a retry with growing pauses. Apache-2.0.
#include "impl/Paging.hh"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #c); std::exit(1); } } while (false)

using phone::Paging;

namespace {

// The seconds at which a phone that never answers is paged, each page ending at once
std::vector<uint64_t> paged_at(Paging& p, uint64_t from, uint64_t to) {
    std::vector<uint64_t> out;
    for (uint64_t t = from; t <= to; t += 1000)
        for (const auto& id : p.due(t)) {
            out.push_back((t - from) / 1000);
            p.paged(id, t);
        }
    return out;
}

// 1, 2, 4 ... to 60 s, for ten minutes, then no more
void growing_pauses_for_ten_minutes() {
    Paging p;
    p.begin("a", 5000);
    const auto at = paged_at(p, 5000, 5000 + 3600 * 1000);
    CHECK((std::vector<uint64_t>(at.begin(), at.begin() + 9) == std::vector<uint64_t>{0, 1, 3, 7, 15, 31, 63, 123, 183}));
    CHECK(at.back() == 543 && at.size() == 15);   // the next would be at 603 s
    CHECK(!p.has("a") && !p.next());
}

// A pause counts from the page's end: nothing is due while it is out
void a_page_out_is_not_due_again() {
    Paging p;
    p.begin("a", 0);
    CHECK(p.due(0).size() == 1 && p.due(100000).empty() && !p.next());
    p.paged("a", 30000);
    CHECK(p.next() == 31000u && p.due(30999).empty() && p.due(31000).size() == 1);
}

// Asked anew (a start, the adapter back, a person): from the beginning. Stopped: never
void begun_anew_and_stopped() {
    Paging p;
    p.begin("a", 0);
    paged_at(p, 0, 3600 * 1000);
    p.begin("a", 7200 * 1000);
    CHECK((paged_at(p, 7200 * 1000, 7208 * 1000) == std::vector<uint64_t>{0, 1, 3, 7}));
    p.stop("a");
    p.paged("a", 7300 * 1000);
    CHECK(!p.has("a") && p.due(9000 * 1000).empty() && !p.next());
}

// Two phones, each its own series
void each_phone_its_own() {
    Paging p(10);   // a unit of the test's
    p.begin("a", 0);
    CHECK(p.due(0) == std::vector<std::string>{"a"});
    p.paged("a", 0);
    p.begin("b", 5);
    CHECK(p.next() == 5u && p.due(5) == std::vector<std::string>{"b"});
    CHECK(p.due(10) == std::vector<std::string>{"a"});
}

}  // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> cases = {
        {"growing_pauses_for_ten_minutes", growing_pauses_for_ten_minutes},
        {"a_page_out_is_not_due_again", a_page_out_is_not_due_again},
        {"begun_anew_and_stopped", begun_anew_and_stopped},
        {"each_phone_its_own", each_phone_its_own},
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
