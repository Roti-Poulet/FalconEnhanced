#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace falcon {

// The runs of vertices to draw out of a list stored group after group (`groups`: the number of vertices of each), of which only the groups marked in `seen` must
// be drawn. Two runs with no more than `gapLimit` hidden vertices between them are drawn as one: the card throws those back faces away for less than one more
// draw command costs. `emit(first, count)` gets each run.
template <std::size_t N, typename Emit>
void forEachVisibleRun(const std::array<int, N>& groups, const std::array<bool, N>& seen, std::uint32_t gapLimit, Emit&& emit) {
    std::uint32_t offset = 0, start = 0, length = 0, hidden = 0;
    for (std::size_t g = 0; g < N; ++g) {
        const auto count = static_cast<std::uint32_t>(groups[g]);
        if (count == 0) continue;
        if (!seen[g]) {
            hidden += count;
        } else {
            if (length != 0 && hidden <= gapLimit) {
                length += hidden + count;
            } else {
                if (length != 0) emit(start, length);
                start = offset;
                length = count;
            }
            hidden = 0;
        }
        offset += count;
    }
    if (length != 0) emit(start, length);
}

}  // namespace falcon
