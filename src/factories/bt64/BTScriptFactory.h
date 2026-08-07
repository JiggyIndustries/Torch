#pragma once

#include "factories/BaseFactory.h"
#include "factories/banjo/BanjoHeaderExporter.h"
#include <cstdint>
#include <vector>

namespace BT64 {

// This thing is a nuisance. It can only be described as
// a "presentation script" of sorts. It seems to control
// sequencing for the N Cube, Rare logo, Klungo, and Grunty's
// boulder in the boot intro.

// Extracted as a blob for now, TODO: parse this.
class BTScriptData : public IParsedData {
  public:
    std::vector<uint8_t> mData;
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
