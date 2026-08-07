#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include "factories/banjo/BanjoSoundfont.h"
#include <factories/BaseFactory.h>
#include <cstdint>
#include <vector>

namespace BT64 {

struct BTSoundfontSound {
    Banjo::SoundfontEnvelope envelope;
    Banjo::SoundfontKeyMap keyMap;
    uint32_t sampleIndex = 0;
    Banjo::SoundfontLoop loop;
    Banjo::SoundfontBook book;
    uint8_t samplePan = 0;
    uint8_t sampleVolume = 0;
    uint8_t flags = 0;
};

struct BTSoundfontInstrument {
    uint8_t volume = 0;
    uint8_t pan = 0;
    uint8_t priority = 0;
    uint8_t flags = 0;
    uint8_t tremType = 0, tremRate = 0, tremDepth = 0, tremDelay = 0;
    uint8_t vibType = 0, vibRate = 0, vibDepth = 0, vibDelay = 0;
    int16_t bendRange = 0;
    int16_t soundCount = 0;
    uint16_t firstSound = 0; // the game does not read this
};

struct BTSoundfontSample {
    uint32_t base = 0;
    std::vector<uint8_t> data;
};

class BTSoundfontData : public IParsedData {
  public:
    uint32_t mSampleRate = 0;
    std::vector<BTSoundfontInstrument> mInstruments;
    std::vector<BTSoundfontSound> mSounds;
    std::vector<BTSoundfontSample> mSamples;
    std::vector<uint8_t> mTail;
};

class BTSoundfontBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTSoundfontCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTSoundfontFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTSoundfontCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTSoundfontBinaryExporter) };
    }
};

} // namespace BT64
