#include "BTPaletteFactory.h"

#include "Companion.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"

namespace BT64 {

ExportResult BTPaletteCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    const auto palette = std::static_pointer_cast<BTPaletteData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    size_t used = 0;
    for (const auto& color : palette->mColors) {
        if (color.r != 0 || color.g != 0 || color.b != 0) {
            used++;
        }
    }
    write << "// " << symbol << ": " << kPaletteEntries << " colors, " << used << " non-black\n\n";
    return offset;
}

ExportResult BTPaletteBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                             std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto palette = std::static_pointer_cast<BTPaletteData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTPalette, 0);

    writer.Write(kPaletteEntries);
    for (const auto& color : palette->mColors) {
        writer.Write(color.r);
        writer.Write(color.g);
        writer.Write(color.b);
        writer.Write(color.a);
    }

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTPaletteFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    reader.SetEndianness(Torch::Endianness::Big);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    if (segment.size != kPaletteBytes) {
        SPDLOG_ERROR("[BT64::Palette] {}: {} bytes, expected {}", symbol, segment.size, kPaletteBytes);
        return std::nullopt;
    }

    auto palette = std::make_shared<BTPaletteData>();
    palette->mColors.reserve(kPaletteEntries);
    for (uint32_t i = 0; i < kPaletteEntries; i++) {
        BTColor color{};
        color.a = reader.ReadUByte();
        color.b = reader.ReadUByte();
        color.g = reader.ReadUByte();
        color.r = reader.ReadUByte();
        palette->mColors.push_back(color);
    }

    return palette;
}

} // namespace BT64
