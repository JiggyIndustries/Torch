#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include <factories/BaseFactory.h>
#include <cstdint>
#include <vector>

namespace BT64 {

constexpr uint32_t kPaletteBytes = 2048;
// The game reads the asset as one table of words, indexed by a vertex's flag & 0x1FF.
constexpr uint32_t kPaletteEntries = 512;

/**
 * One entry, named after the rgba[4] the game unpacks it into (db/palette.c). The entry
 * is a big-endian word and rgba[0] is its low byte, so the file holds a, b, g, r.
 * rgba[0..2] scale a vertex's red, green and blue; nothing uses rgba[3] as a color.
 */
struct BTColor {
    uint8_t r, g, b, a;
};

class BTPaletteData : public IParsedData {
  public:
    // kPaletteEntries entries, in table order.
    std::vector<BTColor> mColors;
};

class BTPaletteBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTPaletteCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTPaletteFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTPaletteCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTPaletteBinaryExporter) };
    }
};

} // namespace BT64
