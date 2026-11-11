#include "BTScriptFactory.h"

#include "Companion.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"

namespace BT64 {

namespace {
constexpr uint32_t kTimeHeader = 0x10005;
constexpr uint32_t kProgressHeader = 0x10006;
constexpr uint32_t kEndCommand = 2;
constexpr uint32_t kEntriesEnd = 3;
constexpr uint32_t kCountersEnd = 4;

// Words a command carries after [time][command] (glsplinecs_entrypoint_1's handlers).
uint32_t ExtraWords(uint16_t tag) {
    switch (tag) {
        case 14:
        case 15:
        case 36:
        case 41:
            return 1;
        case 38:
        case 39:
            return 2;
        default:
            return 0;
    }
}
} // namespace

ExportResult BTScriptCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                          YAML::Node& node, std::string* replacement) {
    const auto script = std::static_pointer_cast<BTScriptData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    size_t records = 0;
    for (const auto& entry : script->mEntries) {
        records += entry.records.size();
    }
    write << "// " << symbol << ": spline script, " << script->mEntries.size() << " entries, " << records
          << " records\n\n";
    return offset;
}

ExportResult BTScriptBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                            std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto script = std::static_pointer_cast<BTScriptData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTScript, 0);

    writer.Write(static_cast<uint32_t>(script->mEntries.size()));
    for (const auto& entry : script->mEntries) {
        writer.Write(entry.header);
        writer.Write(static_cast<uint32_t>(entry.records.size()));
        for (const auto& record : entry.records) {
            writer.Write(record.time);
            writer.Write(record.tag);
            writer.Write(record.operand);
            writer.Write(static_cast<uint32_t>(record.extra.size()));
            for (const uint32_t word : record.extra) {
                writer.Write(word);
            }
        }
    }
    writer.Write(static_cast<uint32_t>(script->mCounterInit.size()));
    for (const auto& counter : script->mCounterInit) {
        writer.Write(counter.word);
    }

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTScriptFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    reader.SetEndianness(Torch::Endianness::Big);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    if (segment.size == 0 || segment.size % 4 != 0) {
        SPDLOG_ERROR("[BT64::Script] {}: {} bytes is not a whole number of words", symbol, segment.size);
        return std::nullopt;
    }

    std::vector<uint32_t> words(segment.size / 4);
    for (auto& word : words) {
        word = reader.ReadUInt32();
    }

    size_t pos = 0;
    auto next = [&]() -> std::optional<uint32_t> {
        if (pos >= words.size()) {
            return std::nullopt;
        }
        return words[pos++];
    };

    auto script = std::make_shared<BTScriptData>();
    while (true) {
        const auto header = next();
        if (!header.has_value()) {
            SPDLOG_ERROR("[BT64::Script] {}: ran out of words before the end-of-entries 3", symbol);
            return std::nullopt;
        }
        if (*header == kEntriesEnd) {
            break;
        }
        if (*header != kTimeHeader && *header != kProgressHeader) {
            SPDLOG_ERROR("[BT64::Script] {}: entry {} opens with 0x{:08X}, not a header", symbol,
                         script->mEntries.size(), *header);
            return std::nullopt;
        }

        BTScriptEntry entry{ *header, {} };
        while (true) {
            const auto time = next();
            const auto command = next();
            if (!command.has_value()) {
                SPDLOG_ERROR("[BT64::Script] {}: entry {} runs off the end", symbol, script->mEntries.size());
                return std::nullopt;
            }
            if (*command == kEndCommand) {
                // glsplineDll_entrypoint_2 finds each entry by the 0, 2 before it.
                if (*time != 0) {
                    SPDLOG_ERROR("[BT64::Script] {}: entry {} ends with time {}, not 0", symbol,
                                 script->mEntries.size(), *time);
                    return std::nullopt;
                }
                break;
            }

            const auto tag = static_cast<uint16_t>(*command >> 16);
            BTScriptRecord record{ static_cast<int32_t>(*time), tag, static_cast<uint16_t>(*command), {} };
            for (uint32_t i = 0; i < ExtraWords(tag); i++) {
                const auto word = next();
                if (!word.has_value()) {
                    SPDLOG_ERROR("[BT64::Script] {}: entry {} runs off the end", symbol, script->mEntries.size());
                    return std::nullopt;
                }
                record.extra.push_back(*word);
            }
            entry.records.push_back(std::move(record));
        }
        script->mEntries.push_back(std::move(entry));
    }

    while (true) {
        const auto word = next();
        if (!word.has_value()) {
            SPDLOG_ERROR("[BT64::Script] {}: ran out of words before the closing 4", symbol);
            return std::nullopt;
        }
        if (*word == kCountersEnd) {
            break;
        }
        const BTScriptCounter counter{ *word };
        if ((*word >> 16) != counter.Index() || (*word & 0xFFFF) != counter.Value()) {
            SPDLOG_WARN("[BT64::Script] {}: counter word 0x{:08X} has bits set outside its index and value", symbol,
                        *word);
        }
        script->mCounterInit.push_back(counter);
    }

    if (pos != words.size()) {
        SPDLOG_ERROR("[BT64::Script] {}: {} words after the closing 4", symbol, words.size() - pos);
        return std::nullopt;
    }

    return script;
}

} // namespace BT64
