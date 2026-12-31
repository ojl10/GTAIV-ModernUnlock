#pragma once

#include <algorithm>
#include <cstdint>

namespace ModernUnlock {

// Decides how much of its streaming budget the game may use, from how much address space is left.
// The thresholds and speeds are FusionFix's (GPL-3.0), measured by its authors.
class StreamingController {
public:
    struct Level {
        uint32_t roomMB;    // address space that is not in use yet
        uint32_t largestMB; // largest free block
    };
    struct Limits {
        Level critical;
        Level tight;
        Level raise;
    };

    // DXVK moves most textures out of the game's address space, so it gets by with less.
    static constexpr Limits kD3D9{ { 500, 96 }, { 800, 160 }, { 1300, 384 } };
    static constexpr Limits kVulkan{ { 400, 80 }, { 700, 128 }, { 1200, 320 } };
    static constexpr float kMinScale = 0.6f;

    explicit StreamingController(const Limits& limits = kVulkan) : m_limits(limits) {}

    // Call regularly. Returns the share of the normal budget to use, kMinScale .. 1.
    float Update(uint32_t roomMB, uint32_t largestMB, uint64_t nowMs) {
        const auto below = [&](const Level& l) { return roomMB < l.roomMB || largestMB < l.largestMB; };
        if (below(m_limits.tight)) {
            m_roomySinceMs = 0;
            if (m_lastCutMs == 0 || nowMs - m_lastCutMs >= 1000) {
                m_scale = std::max(kMinScale, m_scale - (below(m_limits.critical) ? 0.15f : 0.05f));
                m_lastCutMs = std::max<uint64_t>(nowMs, 1);
            }
        } else if (below(m_limits.raise)) {
            m_roomySinceMs = 0; // neither short nor plenty: stay
        } else if (m_scale < 1.0f) {
            if (m_roomySinceMs == 0) {
                m_roomySinceMs = std::max<uint64_t>(nowMs, 1);
            } else if (nowMs - m_roomySinceMs >= 5000) {
                m_scale = std::min(1.0f, m_scale + 0.025f);
                m_roomySinceMs = std::max<uint64_t>(nowMs, 1);
            }
        }
        return m_scale;
    }

    bool IsShort(uint32_t roomMB, uint32_t largestMB) const {
        return roomMB < m_limits.raise.roomMB || largestMB < m_limits.raise.largestMB;
    }

    float Scale() const { return m_scale; }
    void Reset() { m_scale = 1.0f; m_lastCutMs = m_roomySinceMs = 0; }

private:
    Limits m_limits;
    float m_scale = 1.0f;
    uint64_t m_lastCutMs = 0;
    uint64_t m_roomySinceMs = 0;
};

} // namespace ModernUnlock
