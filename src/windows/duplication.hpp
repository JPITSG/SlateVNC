#pragma once
#include <cstdint>

namespace slate {
enum class DesktopCopy { Skip, Full, Regions };

// An acquisition may report only the pointer, even before the first
// desktop presentation. Only a mapped full image can establish a base
// for later dirty and move rectangles.
constexpr DesktopCopy desktopCopy(bool ready, std::int64_t lastPresentTime, unsigned metadataBytes) {
    if (!lastPresentTime) return DesktopCopy::Skip;
    if (!ready || !metadataBytes || metadataBytes > 262144) return DesktopCopy::Full;
    return DesktopCopy::Regions;
}
} // namespace slate
