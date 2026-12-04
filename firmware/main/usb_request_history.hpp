#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <vector>

namespace watch {

// The USB protocol accepts unique 32-bit IDs in any order. A polling client
// normally sends consecutive IDs, which require only a single inclusive range.
class UsbRequestHistory {
    static constexpr size_t MAX_RANGES = 2048;
    struct Range { uint32_t first, last; };
    std::vector<Range> ranges_;

public:
    bool remember(uint32_t id)
    {
        auto next = std::lower_bound(ranges_.begin(), ranges_.end(), id,
            [](const Range &range, uint32_t value) { return range.last < value; });
        if (next != ranges_.end() && next->first <= id) {
            return false;
        }
        const bool joins_next = next != ranges_.end() && next->first - id == 1;
        if (next != ranges_.begin() && id - std::prev(next)->last == 1) {
            auto &previous = *std::prev(next);
            previous.last = joins_next ? next->last : id;
            if (joins_next) {
                ranges_.erase(next);
            }
        } else if (joins_next) {
            next->first = id;
        } else {
            if (ranges_.size() >= MAX_RANGES) {
                const auto index = static_cast<size_t>(std::distance(ranges_.begin(), next));
                ranges_.erase(ranges_.begin());
                next = ranges_.begin() + (index > 0 ? index - 1 : 0);
            }
            ranges_.insert(next, {id, id});
        }
        return true;
    }

    void clear() { std::vector<Range>{}.swap(ranges_); }
};

} // namespace watch
