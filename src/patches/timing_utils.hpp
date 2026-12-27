#pragma once

#include <cmath>
#include <cstdint>

namespace ModernUnlock::TimingUtils {

// Accumulates sub-millisecond fractional remainders from `cvttss2si eax, xmm0` truncation
// and returns whole-millisecond carry ticks once the accumulated fraction reaches >= 1.0 ms.
inline int32_t AccumulateCarry(float& remainder, float floatMs, int32_t truncatedMs) {
    if (!std::isfinite(remainder)) {
        remainder = 0.0f;
    }

    // Guard against NaN, Inf, negative deltas, or huge values that would cause UB on float->int32 cast.
    if (!std::isfinite(floatMs) || floatMs < 0.0f || floatMs > 1000000.0f) {
        return 0;
    }

    if (truncatedMs != static_cast<int32_t>(floatMs)) {
        return 0;
    }

    remainder += (floatMs - static_cast<float>(truncatedMs));
    if (!std::isfinite(remainder)) {
        remainder = 0.0f;
        return 0;
    }

    const int32_t carry = static_cast<int32_t>(remainder);
    remainder -= static_cast<float>(carry);
    return carry;
}

} // namespace ModernUnlock::TimingUtils
