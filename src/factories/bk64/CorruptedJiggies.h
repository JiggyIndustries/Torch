#pragma once

#include <cstdint>
#include <vector>

namespace BK64 {

constexpr uint32_t kCorruptedJiggiesSlot = 0x1A5;

bool EmitCorruptedJiggiesAssets(const std::vector<uint8_t>& rom, uint32_t slotStart, uint32_t slotSize);

} // namespace BK64
