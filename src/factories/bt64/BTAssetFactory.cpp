#include "BTAssetFactory.h"
#include "Companion.h"
#include "factories/banjo/BanjoAssetTable.h"
#include "factories/banjo/BanjoModel.h"
#include "factories/bt64/BTTextureFactory.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include <map>
#include <utility>
#include <yaml-cpp/yaml.h>

namespace BT64 {

// The table's type nibble is the game's classification (core2/asset.c picks a cache
// class by it). Type 6 covers 0x000-0x5DB (animations), type 0 starts at 0x5DC (object
// models) and also covers the background models at 0xB34-0xB49, type 0xA covers
// 0x9F5-0xAFE (map setups), types 2/7/8 are the UI and HUD images, and type 9 holds
// audio sequences.
//
// Type 3 is a catch-all, not a format, so its payload is checked below.
enum BTType : uint8_t {
    kTypeModel = 0x0,
    kTypeSpriteAlt = 0x2,
    kTypeMisc = 0x3,
    kTypeEmpty = 0x4,
    kTypeAnim = 0x6,
    kTypeSprite = 0x7,
    kTypeSpriteUi = 0x8,
    kTypeAudio = 0x9,
    kTypeSetup = 0xA,
};

// Quiz questions. They are stored as plain string tables and the game picks them by
// ID, so the ID ranges are the only thing that separates them: ch/quiz.c draws from
// 0x1910-0x19FF or from 0x1A00-0x1A88, whose questions carry a 0x8E entry, and
// ch/digger/boss.c draws from 0x1C30-0x1C6B.
static constexpr std::pair<uint32_t, uint32_t> kQuizRanges[] = {
    { 0x1910, 0x19FF },
    { 0x1A00, 0x1A88 },
    { 0x1C30, 0x1C6B },
};

static bool IsQuizQuestion(uint32_t index) {
    for (const auto& [lo, hi] : kQuizRanges) {
        if (index >= lo && index <= hi) {
            return true;
        }
    }
    return false;
}

// Attract-mode demo recordings: 104 slots (gl/record.c), and the unfilled ones
// compress to nothing. The payload is a u32 byte length and then 6-byte controller
// samples, and the length word confirms a slot is a demo.
constexpr uint32_t kDemoBandBase = 0xC72;
constexpr uint32_t kDemoBandEnd = 0xCD9;

// Level geometry: ordinary models, kept apart from the object models.
constexpr uint32_t kLevelBandBase = 0x1CF9;
constexpr uint32_t kLevelBandEnd = 0x1DD3;

// The spline system's command stream. gl/spline/Dll.c looks the asset up by level in
// a table, and level 0xD is the only one with an entry.
constexpr uint32_t kScriptIndex = 0xAFF;

// What the asset is, and where it goes in the archive.
struct BTAssetKind {
    const char* factory;
    const char* folder;
};

// Decided by the type nibble and, for the type 3 catch-all, the payload's header.
// `data` may be null when the payload could not be decompressed.
static BTAssetKind ClassifyAsset(const BTAssetInfo& info, const uint8_t* data, size_t size) {
    switch (info.Type()) {
        case kTypeAnim:
            return { "BT64:ANIM", "anim" };
        case kTypeModel:
            // Same factory either way; the band only decides which folder it lands in.
            if (info.index >= kLevelBandBase && info.index <= kLevelBandEnd) {
                return { "BT64:MODEL", "level" };
            }
            return { "BT64:MODEL", "model" };
        case kTypeSpriteAlt:
            return { "BT64:PALETTE", "palette" };
        case kTypeSprite:
        case kTypeSpriteUi:
            return { "BT64:SPRITE", "sprite" };
        case kTypeAudio:
            return { "BT64:AUDIO", "audio" };
        case kTypeSetup:
            return { "BT64:SETUP", "setup" };
        default:
            break;
    }

    // Type 3: dialog if it says so, quiz if the ID says so, a bank texture if it
    // falls in the run the external-texture models index into, else unclassified.
    if (data != nullptr && size >= 3 && data[0] == 0x01 && data[1] == 0x03 && data[2] == 0x00) {
        if (IsQuizQuestion(info.index)) {
            return { "BT64:QUIZQ", "quizq" };
        }
        return { "BT64:DIALOG", "dialog" };
    }
    if (info.index >= kTextureBankBase && info.index <= kTextureBankEnd) {
        return { "BT64:TEXTURE", "texture" };
    }
    // A demo slot's first word is its sample-array length.
    if (info.index >= kDemoBandBase && info.index <= kDemoBandEnd && data != nullptr && size >= 10) {
        const uint32_t declared = (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
                                  (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
        if (declared == size - 4 && declared % 6 == 0) {
            return { "BT64:DEMO", "demo" };
        }
    }
    if (info.index == kScriptIndex) {
        return { "BT64:SCRIPT", "script" };
    }
    return { "BLOB", "bin" };
}

ExportResult BTAssetHeaderExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    Banjo::WriteAssetTableHeader(write, GetSafeNode(node, "symbol", entryName), "BTAssetTableEntry", replacement);
    return std::nullopt;
}

ExportResult BTAssetCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                         YAML::Node& node, std::string* replacement) {
    auto assetTable = std::static_pointer_cast<BTAssetData>(raw);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");
    const auto symbol = GetSafeNode(node, "symbol", entryName);

    write << "BTAssetTableEntry " << symbol << "[] = {\n";

    for (const auto& assetInfo : assetTable->mAssetTableInfo) {
        write << fourSpaceTab << "{ ";
        write << "/* index */ " << assetInfo.index << ", ";
        write << "/* offset */ " << assetInfo.offset << ", ";
        write << "/* compressed */ " << (assetInfo.IsCompressed() ? 1 : 0) << ", ";
        write << "/* type */ " << static_cast<int>(assetInfo.Type());
        write << " },";

        if (assetInfo.IsEmpty()) {
            write << " // empty slot";
        }

        write << "\n";
    }

    write << "};\n\n";

    // count + padding + entries
    const size_t size = 4 + 4 + (assetTable->mAssetTableInfo.size() * 4);

    return offset + size;
}

ExportResult BTAssetBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    auto assetTable = std::static_pointer_cast<BTAssetData>(raw);

    WriteHeader(writer, Torch::ResourceType::Blob, 0);

    std::vector<uint32_t> emptySlots;
    for (const auto& assetInfo : assetTable->mAssetTableInfo) {
        if (assetInfo.IsEmpty()) { // real assets are already in mSymbolMap
            emptySlots.push_back(assetInfo.index);
        }
    }
    // Live slots that inflate to nothing count as empty too.
    emptySlots.insert(emptySlots.end(), assetTable->mEmptyPayloads.begin(), assetTable->mEmptyPayloads.end());
    std::vector<uint32_t> tableWords;
    tableWords.reserve(assetTable->mAssetTableInfo.size());
    for (const auto& assetInfo : assetTable->mAssetTableInfo) {
        tableWords.push_back((assetInfo.offset << 6) | (assetInfo.flags << 4) | assetInfo.type);
    }
    Banjo::WriteAssetManifest(writer, assetTable->mSymbolMap, emptySlots, replacement, tableWords);

    writer.Finish(write);
    return OffsetEntry{ 0 };
}

std::optional<std::shared_ptr<IParsedData>> BTAssetFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");
    const bool symbolMapExists = static_cast<bool>(node["symbol_map"]);

    reader.SetEndianness(Torch::Endianness::Big);

    const uint32_t assetCount = reader.ReadUInt32();
    reader.ReadUInt32(); // padding, 0xFFFFFFFF on retail carts

    if (assetCount == 0) {
        throw std::runtime_error("BT asset table declares zero entries");
    }

    // The data region starts right after the last entry.
    const uint32_t dataStartRomOffset = offset + 8 + assetCount * 4;

    std::vector<BTAssetInfo> assetTableInfo;
    assetTableInfo.reserve(assetCount);

    for (uint32_t i = 0; i < assetCount; i++) {
        const uint32_t word = reader.ReadUInt32();
        assetTableInfo.push_back(
            BTAssetInfo{ i, word >> 6, 0, static_cast<uint8_t>((word >> 4) & 0x3), static_cast<uint8_t>(word & 0xF) });
    }

    // An asset runs until the next entry's offset. The last entry is a terminator
    // marking the end of the region, so it has no size.
    for (uint32_t i = 0; i + 1 < assetCount; i++) {
        const uint32_t next = assetTableInfo[i + 1].offset;
        const uint32_t here = assetTableInfo[i].offset;
        assetTableInfo[i].size = next > here ? next - here : 0;
    }

    const uint32_t regionEnd = assetTableInfo.back().offset;
    SPDLOG_INFO("BT asset table: {} entries, data 0x{:X}..0x{:X}", assetCount, dataStartRomOffset,
                dataStartRomOffset + regionEnd);

    if (static_cast<uint64_t>(dataStartRomOffset) + regionEnd > buffer.size()) {
        throw std::runtime_error("BT asset data region runs past the end of the ROM");
    }

    std::vector<Banjo::DecompJob> decompJobs;
    for (uint32_t i = 0; i + 1 < assetCount; i++) {
        const auto& ai = assetTableInfo[i];
        if (ai.IsEmpty() || !ai.IsCompressed() || ai.Type() == kTypeSetup) {
            continue;
        }
        decompJobs.push_back({ dataStartRomOffset + ai.offset, ai.size });
    }
    Banjo::PrewarmDecompressor(buffer, decompJobs, CompressionType::BTZIP);

    std::vector<uint32_t> bankSizes(kTextureBankEnd - kTextureBankBase + 1, 0);
    for (uint32_t i = kTextureBankBase; i <= kTextureBankEnd && i + 1 < assetCount; i++) {
        const auto& ai = assetTableInfo[i];
        if (ai.IsEmpty()) {
            continue;
        }
        if (!ai.IsCompressed()) {
            bankSizes[i - kTextureBankBase] = ai.size;
        } else if (DataChunk* chunk =
                       Decompressor::Decode(buffer, dataStartRomOffset + ai.offset, CompressionType::BTZIP, ai.size)) {
            bankSizes[i - kTextureBankBase] = static_cast<uint32_t>(chunk->size);
        }
    }

    // A bank texture is only pixels. The models that use it carry the format and the
    // dimensions next to the bank index in their external texture entries, and they are
    // collected here so the bank ships as ordinary textures. The prewarm above has
    // already cached the decompressed payloads.
    std::unordered_map<uint32_t, BTBankTextureInfo> bankTextures;
    for (uint32_t i = 0; i + 1 < assetCount; i++) {
        const auto& ai = assetTableInfo[i];
        if (ai.IsEmpty() || ai.Type() != kTypeModel) {
            continue;
        }
        if (ai.IsCompressed()) {
            if (DataChunk* chunk =
                    Decompressor::Decode(buffer, dataStartRomOffset + ai.offset, CompressionType::BTZIP, ai.size)) {
                CollectBankTextures(chunk->data, chunk->size, bankSizes, bankTextures);
            }
        } else {
            CollectBankTextures(buffer.data() + dataStartRomOffset + ai.offset, ai.size, bankSizes, bankTextures);
        }
    }
    SPDLOG_INFO("BT texture bank: {} of {} assets described by a referencing model", bankTextures.size(),
                kTextureBankEnd - kTextureBankBase + 1);

    std::unordered_map<uint32_t, std::string> symbolMap;
    std::map<std::string, size_t> typeCounts;
    size_t emitted = 0;
    size_t rawSetups = 0;
    size_t parseFailures = 0;
    std::vector<uint32_t> emptyPayloads;

    for (uint32_t i = 0; i + 1 < assetCount; i++) {
        const auto& assetInfo = assetTableInfo[i];

        if (assetInfo.IsEmpty()) {
            continue;
        }

        const uint32_t assetOffset = dataStartRomOffset + assetInfo.offset;

        try {
            // The type-3 catch-all is told apart by its payload, which the prewarm
            // has cached.
            const uint8_t* payload = nullptr;
            size_t payloadSize = 0;
            if (assetInfo.Type() == kTypeMisc) {
                if (assetInfo.IsCompressed()) {
                    if (DataChunk* chunk =
                            Decompressor::Decode(buffer, assetOffset, CompressionType::BTZIP, assetInfo.size)) {
                        payload = chunk->data;
                        payloadSize = chunk->size;
                    }
                } else {
                    payload = buffer.data() + assetOffset;
                    payloadSize = assetInfo.size;
                }
            }

            // The unfilled demo slots. Each is eight bytes of BTZIP that inflate to
            // nothing, so there is no resource to make; they are recorded as empty in
            // the manifest along with the type-4 slots.
            if (assetInfo.Type() == kTypeMisc && assetInfo.IsCompressed() && payloadSize == 0) {
                emptyPayloads.push_back(assetInfo.index);
                continue;
            }

            const BTAssetKind kind = ClassifyAsset(assetInfo, payload, payloadSize);

            std::string assetSymbol;
            const std::string assetIndexStr = std::to_string(assetInfo.index);

            if (symbolMapExists && node["symbol_map"][assetIndexStr]) {
                assetSymbol = node["symbol_map"][assetIndexStr].as<std::string>();
            } else {
                std::stringstream assetStream;
                assetStream << kind.folder << "/ASSET_" << std::uppercase << std::hex << assetInfo.index;
                assetSymbol = assetStream.str();
            }

            YAML::Node btAssetNode;
            btAssetNode["offset"] = assetOffset;
            btAssetNode["symbol"] = assetSymbol;
            btAssetNode["type"] = kind.factory;
            btAssetNode["bt_type"] = static_cast<int>(assetInfo.Type());
            if (assetInfo.index >= kTextureBankBase && assetInfo.index <= kTextureBankEnd) {
                const uint32_t bankIndex = assetInfo.index - kTextureBankBase;
                btAssetNode["bank_index"] = bankIndex;
                if (const auto it = bankTextures.find(bankIndex); it != bankTextures.end()) {
                    btAssetNode["bank_type"] = static_cast<uint32_t>(it->second.type);
                    btAssetNode["bank_width"] = static_cast<uint32_t>(it->second.width);
                    btAssetNode["bank_height"] = static_cast<uint32_t>(it->second.height);
                    if (it->second.frames.frameCount != 0) {
                        btAssetNode["bank_frame_size"] = static_cast<uint32_t>(it->second.frames.frameSize);
                        btAssetNode["bank_frame_count"] = static_cast<uint32_t>(it->second.frames.frameCount);
                    }
                    // A CI bank asset starts with its palette, and an asset registered
                    // here addresses byte 0 of the payload, so this entry becomes the
                    // palette. The factory registers the image past it under the asset's
                    // name: the texture and its `_TLUT`, as `bk64` names a model's.
                    if (Banjo::TextureTlutColors(it->second.type) != 0) {
                        btAssetNode["symbol"] = assetSymbol + "_TLUT";
                        btAssetNode["image_symbol"] = assetSymbol;
                    }
                }
            }

            // Setup files are handed over still encrypted; their factory decrypts and
            // inflates them.
            CompressionType compressionType = CompressionType::None;
            if (assetInfo.Type() == kTypeSetup) {
                btAssetNode["size"] = assetInfo.size;
                btAssetNode["bt_index"] = assetInfo.index;
                rawSetups++;
            } else if (assetInfo.IsCompressed()) {
                compressionType = CompressionType::BTZIP;
            } else {
                btAssetNode["size"] = assetInfo.size;
            }

            if (Companion::Instance->AddSubFileAsset(btAssetNode, assetSymbol, compressionType, assetInfo.size)) {
                symbolMap[assetInfo.index] = assetSymbol;
                typeCounts[kind.folder]++;
                emitted++;
            }
        } catch (const std::exception& e) {
            parseFailures++;
            SPDLOG_ERROR("[BTAssetFactory] skipping slot {} (flags={} type=0x{:X} offset=0x{:X} size=0x{:X}): {}",
                         assetInfo.index, assetInfo.flags, assetInfo.type, assetOffset, assetInfo.size, e.what());
        }
    }

    std::string breakdown;
    for (const auto& [folder, count] : typeCounts) {
        breakdown += (breakdown.empty() ? "" : ", ") + folder + "=" + std::to_string(count);
    }
    SPDLOG_WARN("[BTAssetFactory] emitted {} assets ({}), {} map setups decrypted, {} empty payloads, {} failed",
                emitted, breakdown, rawSetups, emptyPayloads.size(), parseFailures);

    return std::make_shared<BTAssetData>(assetTableInfo, symbolMap, emptyPayloads);
}

} // namespace BT64
