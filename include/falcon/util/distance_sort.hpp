#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace falcon {

// Below this many entries a comparison sort is as quick; above it the radix sort pulls ahead (about four times as quick at 5500 sections).
inline constexpr std::size_t kRadixSortFrom = 2048;

// Sorts `items` by their `distance2` (never negative), nearest first: what the renderer does to the visible sections every frame.
// `scratch` is only working space, kept by the caller so that no frame has to allocate.
template <typename T>
void sortByDistance(std::vector<T>& items, std::vector<T>& scratch) {
    const std::size_t count = items.size();
    if (count < kRadixSortFrom) {
        std::sort(items.begin(), items.end(), [](const T& a, const T& b) { return a.distance2 < b.distance2; });
        return;
    }
    // The bits of a float that is not negative sort as the number does. Key and index are sorted alone (8 bytes, not a whole entry).
    struct Entry {
        std::uint32_t key, index;
    };
    thread_local std::vector<Entry> from, to;
    from.resize(count);
    to.resize(count);
    std::array<std::array<std::uint32_t, 256>, 4> histogram{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto key = std::bit_cast<std::uint32_t>(items[i].distance2);
        from[i] = {key, static_cast<std::uint32_t>(i)};
        for (std::size_t byte = 0; byte < 4; ++byte) ++histogram[byte][(key >> (8 * byte)) & 255];
    }
    for (std::size_t byte = 0; byte < 4; ++byte) {
        std::uint32_t next = 0;
        for (std::uint32_t& slot : histogram[byte]) {
            const std::uint32_t here = slot;
            slot = next;
            next += here;
        }
        for (const Entry& e : from) to[histogram[byte][(e.key >> (8 * byte)) & 255]++] = e;
        from.swap(to);
    }
    scratch.resize(count);
    for (std::size_t i = 0; i < count; ++i) scratch[i] = items[from[i].index];
    items.swap(scratch);
}

}  // namespace falcon
