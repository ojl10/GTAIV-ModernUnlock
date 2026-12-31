#include "runtime/memory_watch.hpp"

#include <atomic>

namespace ModernUnlock::MemoryWatch {

namespace {
std::atomic<uint32_t> g_free{ 0 };
std::atomic<uint32_t> g_largest{ 0 };
std::atomic<uint32_t> g_room{ 0 };
}

VasSnapshot Refresh() {
    const VasSnapshot snap = QueryProcessVas();
    g_free.store(static_cast<uint32_t>(snap.totalFreeMB), std::memory_order_relaxed);
    g_largest.store(static_cast<uint32_t>(snap.largestFreeBlockMB), std::memory_order_relaxed);
    g_room.store(static_cast<uint32_t>(snap.roomMB), std::memory_order_relaxed);
    return snap;
}

VasSnapshot Last() {
    return { g_free.load(std::memory_order_relaxed), g_largest.load(std::memory_order_relaxed),
             g_room.load(std::memory_order_relaxed) };
}

} // namespace ModernUnlock::MemoryWatch
