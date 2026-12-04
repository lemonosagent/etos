#include "../main/usb_request_history.hpp"

#include <cassert>
#include <limits>
#include <random>
#include <set>

int main()
{
    watch::UsbRequestHistory history;
    for (uint32_t i = 1; i <= 100000; ++i) {
        assert(history.remember(i));
        assert(!history.remember(i));
    }
    history.clear();
    const auto last = std::numeric_limits<uint32_t>::max();
    for (auto id : {0u, last, 2u, 1u, last - 2, last - 1}) assert(history.remember(id));
    for (auto id : {0u, 1u, 2u, last - 1, last}) assert(!history.remember(id));
    history.clear();
    std::mt19937 generator(17);
    std::set<uint32_t> expected;
    for (unsigned i = 0; i < 20000; ++i) {
        uint32_t id = generator() % 4096;
        assert(history.remember(id) == expected.insert(id).second);
    }
}
