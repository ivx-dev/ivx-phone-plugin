// Names compared as they are heard: speech comes without a name's marks and in any case, and phones write a letter with its
// mark as one character or as two. And which names Nina's question has offered. The rules alone: no Theia, no bus, a clock
// that is given (tests/service:names_test). Apache-2.0.
#pragma once

#include <chrono>
#include <string>
#include <utility>
#include <vector>

namespace phone::names {

// Lower case, one space between words, the marks left out: "  ȘTEFAN " is "stefan". For Latin, Greek and Cyrillic; other
// writing stays as it is. A byte that is no UTF-8 becomes U+FFFD: never left out, so it makes no two names one.
std::string fold(const std::string& name);
// The same with the marks kept: tells "Ștefan" from "Stefan", however either is written.
std::string spelled(const std::string& name);

// The names of the last SEVERAL answer: the only ones of which `chosen` is believed. That the person was asked is still the
// model's word; that there was something to ask is not.
class Offer {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds Lasts{120};   // a question and its answer, not a later wish

    void made(std::vector<std::string> names, Clock::time_point now) { names_ = std::move(names); at_ = now; }
    void again(Clock::time_point now) { at_ = now; }    // asked on about the same names
    void forget() { names_.clear(); }
    // All of these were offered, and not too long ago; of none it is false
    bool covers(const std::vector<std::string>& names, Clock::time_point now) const;

private:
    std::vector<std::string> names_;
    Clock::time_point at_{};
};

}  // namespace phone::names
