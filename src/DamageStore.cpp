// See DamageStore.h.
#include "DamageStore.h"
#include "InternalsPlugin.hpp"
#include <atomic>

namespace
{
    const int kSlots = 256;
    // Bit 16 = have a sample; bits 0-15 = 8 dents x 2 bits.
    std::atomic<unsigned> g_slot[kSlots];
}

void DamageStore::OnTelemetry(const TelemInfoV01& info)
{
    if (info.mID < 0 || info.mID >= kSlots) return;
    unsigned v = 0x10000u;
    for (int i = 0; i < 8; ++i)
    {
        unsigned d = info.mDentSeverity[i];
        if (d > 2) d = 2;
        v |= d << (i * 2);
    }
    if (g_slot[info.mID].load(std::memory_order_relaxed) != v)
        g_slot[info.mID].store(v, std::memory_order_relaxed);
}

bool DamageStore::Get(long id, unsigned char dents[8])
{
    if (id < 0 || id >= kSlots) return false;
    const unsigned v = g_slot[id].load(std::memory_order_relaxed);
    if (!(v & 0x10000u)) return false;
    for (int i = 0; i < 8; ++i) dents[i] = static_cast<unsigned char>((v >> (i * 2)) & 3u);
    return true;
}

void DamageStore::Clear()
{
    for (int i = 0; i < kSlots; ++i) g_slot[i].store(0, std::memory_order_relaxed);
}
