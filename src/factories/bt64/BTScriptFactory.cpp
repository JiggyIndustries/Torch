#include "BTScriptFactory.h"

#include "Companion.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TorchUtils.h"

namespace BT64 {

ExportResult BTScriptCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                          std::string& entryName, YAML::Node& node, std::string* replacement) {
    const auto script = std::static_pointer_cast<BTScriptData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    write << "// " << symbol << ": " << script->mData.size() << " bytes of front-end presentation script\n\n";
    return offset;
}

ExportResult BTScriptBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                            std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto script = std::static_pointer_cast<BTScriptData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTScript, 0);

    writer.Write(static_cast<uint32_t>(script->mData.size()));
    writer.Write(reinterpret_cast<char*>(script->mData.data()), script->mData.size());

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTScriptFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    const auto size = static_cast<uint32_t>(segment.size);

    if (size == 0) {
        SPDLOG_ERROR("[BT64::Script] {}: empty payload", symbol);
        return std::nullopt;
    }

    auto script = std::make_shared<BTScriptData>();
    script->mData.assign(segment.data, segment.data + size);

    return script;
}

} // namespace BT64
