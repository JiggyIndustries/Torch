#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BK64 {

inline std::vector<bool> LongestRisingRun(const std::vector<uint32_t>& offsets) {
    std::vector<size_t> tails;
    std::vector<size_t> prev(offsets.size(), SIZE_MAX);
    for (size_t i = 0; i < offsets.size(); i++) {
        auto pos = std::upper_bound(tails.begin(), tails.end(), offsets[i],
                                    [&](uint32_t value, size_t index) { return value < offsets[index]; });
        if (pos != tails.begin()) {
            prev[i] = *(pos - 1);
        }
        if (pos == tails.end()) {
            tails.push_back(i);
        } else {
            *pos = i;
        }
    }
    std::vector<bool> run(offsets.size(), false);
    for (size_t i = tails.empty() ? SIZE_MAX : tails.back(); i != SIZE_MAX; i = prev[i]) {
        run[i] = true;
    }
    return run;
}

class SlotSizer {
  public:
    SlotSizer(const std::vector<uint32_t>& offsets, uint32_t dataStart, size_t romSize)
        : mStray(offsets.size(), false), mAllOffsets(offsets), mDataStart(dataStart), mRomSize(romSize) {
        // One asset moved past the rest would make every entry after it stray.
        uint32_t high = 0;
        for (size_t i = 0; i < offsets.size(); i++) {
            mStray[i] = offsets[i] < high;
            high = std::max(high, offsets[i]);
        }
        const std::vector<bool> run = LongestRisingRun(offsets);
        if (std::count(run.begin(), run.end(), false) < std::count(mStray.begin(), mStray.end(), true)) {
            for (size_t i = 0; i < offsets.size(); i++) {
                mStray[i] = !run[i];
            }
        }

        mBoundaries.reserve(offsets.size());
        for (size_t i = 0; i < offsets.size(); i++) {
            if (mStray[i]) {
                mStrayCount++;
            } else {
                mBoundaries.push_back(offsets[i]);
            }
        }
        std::sort(mBoundaries.begin(), mBoundaries.end());
        mBoundaries.erase(std::unique(mBoundaries.begin(), mBoundaries.end()), mBoundaries.end());
        mRegionEnd = mBoundaries.empty() ? 0 : mBoundaries.back();
        std::sort(mAllOffsets.begin(), mAllOffsets.end());
        mAllOffsets.erase(std::unique(mAllOffsets.begin(), mAllOffsets.end()), mAllOffsets.end());
    }

    uint32_t operator()(uint32_t off) const {
        if (off > mRegionEnd) {
            const auto next = std::upper_bound(mAllOffsets.begin(), mAllOffsets.end(), off);
            return SizeWithinRom(off, next != mAllOffsets.end() ? *next : UINT32_MAX);
        }
        if (off == mRegionEnd) {
            return 0;
        }
        const auto next = std::upper_bound(mBoundaries.begin(), mBoundaries.end(), off);
        return SizeWithinRom(off, std::min(next != mBoundaries.end() ? *next : mRegionEnd, mRegionEnd));
    }

    bool IsStray(size_t index) const {
        return index < mStray.size() && mStray[index];
    }

    size_t StrayCount() const {
        return mStrayCount;
    }

    uint32_t RegionEnd() const {
        return mRegionEnd;
    }

  private:
    uint32_t SizeWithinRom(uint32_t off, uint32_t end) const {
        if (end <= off) {
            return 0;
        }
        const uint64_t start = static_cast<uint64_t>(mDataStart) + off;
        if (start >= mRomSize) {
            return 0;
        }
        return static_cast<uint32_t>(std::min<uint64_t>(end - off, mRomSize - start));
    }

    std::vector<uint32_t> mBoundaries;
    std::vector<bool> mStray;
    std::vector<uint32_t> mAllOffsets;
    size_t mStrayCount = 0;
    uint32_t mRegionEnd = 0;
    uint32_t mDataStart;
    size_t mRomSize;
};

} // namespace BK64
