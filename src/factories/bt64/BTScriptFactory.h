#pragma once

#include "factories/BaseFactory.h"
#include "factories/banjo/BanjoHeaderExporter.h"
#include <cstdint>
#include <vector>

namespace BT64 {

/**
 * ASSET_AFF, the spline system's command stream. glsplineDll_entrypoint_2 loads it
 * and glsplinecs_entrypoint_1 runs it.
 *
 * Big-endian u32 words: entries of `header, [time][command][extra...]...` closed by
 * a `0, 2` end record, then `3`, then counter words up to `4`. A command is
 * `tag << 16 | operand`. The end record and both terminators are not stored.
 */
struct BTScriptRecord {
    int32_t time; // the game reads the words as s32
    uint16_t tag;
    uint16_t operand;
    std::vector<uint32_t> extra;
};

struct BTScriptEntry {
    // 0x10005: a record is due once GlSplines.time has run `time` past the entry's start.
    // 0x10006: once the follower's path_t has reached `time / 4000000`.
    uint32_t header;
    std::vector<BTScriptRecord> records;
};

// A word between the 3 and the 4. glsplineDll_entrypoint_2 stores Value() at Index() in
// GlSplines.counters and again in GlSplines.counter_init, and reads no other bit.
struct BTScriptCounter {
    uint32_t word;

    uint8_t Index() const {
        return (word >> 16) & 0x7F;
    }
    uint8_t Value() const {
        return word & 0xFF;
    }
};

class BTScriptData : public IParsedData {
  public:
    std::vector<BTScriptEntry> mEntries;
    std::vector<BTScriptCounter> mCounterInit;
};

class BTScriptBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTScriptCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTScriptFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTScriptCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTScriptBinaryExporter) };
    }
};

} // namespace BT64
