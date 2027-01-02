// When a lost phone is paged again (CON-T01): at once, then after growing pauses (1, 2, 4 ... to 60 units), each counted
// from the end of the page before, for ten minutes (600 units). Then only a new begin() pages it again: the next start, the
// adapter back, or a person's asking. Whether a phone may be paged now is the caller's to say. The rules alone, with the
// caller's clock: the tests make their own. Apache-2.0.
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace phone {

class Paging {
public:
    static constexpr uint64_t First = 1, Longest = 60, Lasts = 600;   // units

    explicit Paging(uint64_t unit_ms = 1000) : unit_(unit_ms ? unit_ms : 1000) {}

    // A series anew: the phone is due now
    void begin(const std::string& id, uint64_t now) { series_[id] = {now, First * unit_, now + Lasts * unit_, false}; }
    void stop(const std::string& id) { series_.erase(id); }
    void clear() { series_.clear(); }
    bool has(const std::string& id) const { return series_.count(id); }

    // The phones to page now. Each then waits for paged().
    std::vector<std::string> due(uint64_t now) {
        std::vector<std::string> out;
        for (auto& [id, s] : series_)
            if (!s.out && s.at <= now) {
                s.out = true;
                out.push_back(id);
            }
        return out;
    }
    // A page did not bring the phone (or none was made): the next one, unless the series is over
    void paged(const std::string& id, uint64_t now) {
        const auto it = series_.find(id);
        if (it == series_.end() || !it->second.out) return;
        Series& s = it->second;
        s.at = now + s.pause;
        s.pause = std::min(2 * s.pause, Longest * unit_);
        s.out = false;
        if (s.at > s.end) series_.erase(it);
    }
    // When the next one is due; none: nothing waits for a time
    std::optional<uint64_t> next() const {
        std::optional<uint64_t> first;
        for (const auto& [id, s] : series_)
            if (!s.out && (!first || s.at < *first)) first = s.at;
        return first;
    }

private:
    struct Series {
        uint64_t at, pause, end;
        bool out;   // being paged
    };
    uint64_t unit_;
    std::map<std::string, Series> series_;
};

}  // namespace phone
