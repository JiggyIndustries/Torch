#pragma once

#include "factories/BaseFactory.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace BT64 {

/**
 * One asset-table entry.
 *
 * Tooie packs an entry into a single big-endian u32 rather than Kazooie's eight
 * bytes. The game reads it through three bitfields (AssetEntry in
 * core2/assetcache.c):
 *
 *   bits 31-6  byte offset of the asset from the start of the data region
 *   bits 5-4   flags; the game tests only bit 0, set when the asset is BTZIP compressed
 *   bits 3-0   asset type (see BTType); type 4 marks an empty slot
 *
 * An asset's size is the gap to the next entry's offset, so the final entry is a
 * terminator with no data.
 */
typedef struct BTAssetInfo {
    uint32_t index;
    uint32_t offset; // byte offset from the start of the asset data region
    uint32_t size;   // gap to the next entry, 0 for empty slots
    uint8_t flags;   // 2 bits
    uint8_t type;    // 4 bits

    bool IsCompressed() const {
        return (flags & 0x1) != 0;
    }
    uint8_t Type() const {
        return type;
    }
    bool IsEmpty() const {
        return Type() == 4 || size == 0;
    }
} BTAssetInfo;

class BTAssetData : public IParsedData {
  public:
    std::vector<BTAssetInfo> mAssetTableInfo;
    std::unordered_map<uint32_t, std::string> mSymbolMap;
    // Live slots whose payload inflates to zero bytes: the unfilled demo slots. They get
    // no resource, and the manifest records them as empty with the type-4 slots.
    std::vector<uint32_t> mEmptyPayloads;

    BTAssetData(std::vector<BTAssetInfo> assetTableInfo, std::unordered_map<uint32_t, std::string> symbolMap,
                std::vector<uint32_t> emptyPayloads)
        : mAssetTableInfo(std::move(assetTableInfo)), mSymbolMap(std::move(symbolMap)),
          mEmptyPayloads(std::move(emptyPayloads)) {
    }
};

class BTAssetHeaderExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTAssetBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTAssetCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTAssetFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Header, BTAssetHeaderExporter) REGISTER(Binary, BTAssetBinaryExporter)
                     REGISTER(Code, BTAssetCodeExporter) };
    }
};

} // namespace BT64
