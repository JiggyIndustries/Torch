#include "CorruptedJiggies.h"
#include "BKByteUtils.h"
#include "Companion.h"
#include "ConfigFactory.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TorchUtils.h"
#include <algorithm>
#include <bk_zip/bk_unzip.h>
#include <yaml-cpp/yaml.h>

namespace BK64 {

// The Corrupted Jiggies loads ids from 0x1600 out of chunks of one slot (v2.0's blob_80707BF0), and
// keeps the chunks' ends in a table in its code. Lighthouse keeps 0x1600-0x17FF for other regions'
// assets, so they're emitted from 0x1800.
static constexpr uint32_t kRomhackAssetBase = 0x1800;
static constexpr size_t kMinChunks = 16; // v1 has 51, v2.0 68

static uint32_t DecodeChunkEnd(uint16_t word) {
    const uint16_t bits = word ^ 0xB7DC;
    return static_cast<uint16_t>((bits << 5) | (bits >> 11)) << 4;
}

// Undoes the XOR chain over a chunk's first and last 0x40 halfwords. The first halfword only seeds
// the key, and takes the rzip magic the hack leaves out.
static void DescrambleChunk(std::vector<uint8_t>& chunk) {
    const size_t halves = chunk.size() / 2;
    const size_t count = chunk.size() >= 0x104 ? 0x40 : chunk.size() / 4;
    const auto rotr3 = [](uint16_t word) { return static_cast<uint16_t>((word >> 3) | (word << 13)); };
    uint16_t key = rotr3(ReadU16BE(chunk.data()) ^ 0xAE41);
    const auto step = [&](size_t i) {
        const uint16_t word = ReadU16BE(chunk.data() + i * 2);
        const uint16_t plain = word ^ key;
        chunk[i * 2] = plain >> 8;
        chunk[i * 2 + 1] = plain & 0xFF;
        key = rotr3(word);
    };
    for (size_t i = 1; i < count; i++) {
        step(i);
    }
    for (size_t i = halves - count; i < halves; i++) {
        step(i);
    }
    chunk[0] = 0x11;
    chunk[1] = 0x72;
}

// The slot's bytes from `start` to `end`, unscrambled and inflated, or nullptr.
static uint8_t* DecodeChunk(const uint8_t* slot, uint32_t start, uint32_t end, uint32_t& outSize) {
    std::vector<uint8_t> chunk(slot + start, slot + end);
    DescrambleChunk(chunk);
    outSize = static_cast<uint32_t>(chunk.size());
    try {
        return bk_unzip(chunk.data(), &outSize);
    } catch (const std::exception&) { return nullptr; }
}

// The first run of rising ends in the code whose first chunk decodes. It can run on past the table
// into data that happens to rise.
static std::vector<uint32_t> FindChunkEnds(const std::vector<uint8_t>& code, const uint8_t* slot, uint32_t slotSize) {
    for (size_t at = 0; at + 2 <= code.size(); at += 2) {
        std::vector<uint32_t> ends;
        for (size_t p = at; p + 2 <= code.size(); p += 2) {
            const uint32_t end = DecodeChunkEnd(ReadU16BE(code.data() + p));
            if (end > slotSize || end <= (ends.empty() ? 0 : ends.back())) {
                break;
            }
            ends.push_back(end);
        }
        uint32_t size = 0;
        if (ends.size() >= kMinChunks) {
            if (uint8_t* first = DecodeChunk(slot, 0, ends[0], size)) {
                free(first);
                return ends;
            }
        }
    }
    return {};
}

bool EmitCorruptedJiggiesAssets(const std::vector<uint8_t>& rom, uint32_t slotStart, uint32_t slotSize) {
    if (slotSize == 0) {
        return false;
    }
    const uint8_t* slot = rom.data() + slotStart;
    const std::vector<uint32_t> ends = FindChunkEnds(GetCustomCode(rom), slot, slotSize);
    if (ends.empty()) {
        return false;
    }

    size_t i = 0;
    for (uint32_t start = 0; i < ends.size(); start = ends[i++]) {
        uint32_t size = 0;
        uint8_t* data = DecodeChunk(slot, start, ends[i], size);
        if (data == nullptr) {
            break;
        }
        // Two chunks are 16 zero bytes.
        if (std::all_of(data, data + size, [](uint8_t b) { return b == 0; })) {
            free(data);
            continue;
        }
        Decompressor::Cache(slotStart + start, data, size);

        const uint32_t id = kRomhackAssetBase + static_cast<uint32_t>(i);
        YAML::Node node;
        std::string folder = "anim";
        node["type"] = "BK64:ANIM";
        if (data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 11) {
            folder = "model";
            node["type"] = "BK64:MODEL";
            node["asset_id"] = id;
        } else if (data[0] == 1 && data[1] == 1) {
            folder = "setup";
            node["type"] = "BK64:MAP";
        }
        const std::string symbol = folder + "/ASSET_" + Torch::to_hex(id, false) + "_UNNAMED";
        node["offset"] = slotStart + start;
        node["symbol"] = symbol;
        try {
            Companion::Instance->AddSubFileAsset(node, symbol, CompressionType::BKZIP, ends[i] - start);
        } catch (const std::exception& e) {
            SPDLOG_ERROR("[CorruptedJiggies] skipping asset 0x{:X}: {}", 0x1600 + i, e.what());
        }
    }
    SPDLOG_INFO("[CorruptedJiggies] {} chunks in slot 0x{:X}", i, kCorruptedJiggiesSlot);
    return true;
}

} // namespace BK64
