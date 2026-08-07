#include "BTSoundfontFactory.h"

#include "Companion.h"
#include "factories/banjo/BanjoSoundfont.h"
#include "spdlog/spdlog.h"
#include "utils/TorchUtils.h"

#include <algorithm>
#include <map>
#include <iomanip>
#include <sstream>
#include <string>

namespace BT64 {

namespace {
constexpr uint32_t kHeaderSize = 8;
constexpr uint32_t kInstrumentSize = 18;
constexpr uint32_t kSoundSize = 216;
constexpr size_t kLoopStateCount = 16;
constexpr size_t kBookCoefficients = 64;
constexpr int32_t kExpectedOrder = 2;
constexpr int32_t kExpectedPredictors = 4;
constexpr uint32_t kLoopForever = 0xFFFFFFFF;
constexpr uint32_t kFramesToSamples = 16;
constexpr uint32_t kFrameBytes = 9;

uint32_t Align4(uint32_t v) {
    return (v + 3) & ~3u;
}

BTSoundfontInstrument ReadInstrument(LUS::BinaryReader& reader) {
    BTSoundfontInstrument inst;
    inst.volume = reader.ReadUByte();
    inst.pan = reader.ReadUByte();
    inst.priority = reader.ReadUByte();
    inst.flags = reader.ReadUByte();
    inst.tremType = reader.ReadUByte();
    inst.tremRate = reader.ReadUByte();
    inst.tremDepth = reader.ReadUByte();
    inst.tremDelay = reader.ReadUByte();
    inst.vibType = reader.ReadUByte();
    inst.vibRate = reader.ReadUByte();
    inst.vibDepth = reader.ReadUByte();
    inst.vibDelay = reader.ReadUByte();
    inst.bendRange = reader.ReadInt16();
    inst.soundCount = reader.ReadInt16();
    inst.firstSound = reader.ReadUInt16();
    return inst;
}

struct RawSound {
    BTSoundfontSound sound;
    uint32_t base;
    int32_t len;
};

RawSound ReadSound(LUS::BinaryReader& reader) {
    RawSound raw{};
    auto& s = raw.sound;
    s.envelope = Banjo::ReadEnvelope(reader);
    reader.ReadUInt16();
    s.keyMap = Banjo::ReadKeyMap(reader);
    reader.ReadUInt16();
    raw.base = reader.ReadUInt32();
    raw.len = reader.ReadInt32(); // the game plays 9 * (len / 9) bytes of it (n_alLoadParam, n_adpcm.c)
    s.loop = Banjo::ReadLoop(reader, kLoopStateCount);
    s.book.order = reader.ReadInt32();
    s.book.book = Banjo::ReadBookCoefficients(reader, kBookCoefficients);
    s.book.npredictors = reader.ReadInt32();
    s.samplePan = reader.ReadUByte();
    s.sampleVolume = reader.ReadUByte();
    s.flags = reader.ReadUByte();
    reader.ReadUByte(); // pad
    return raw;
}

void Verify(const BTSoundfontData& sf, const std::vector<RawSound>& raws, uint32_t tblSize,
            const std::string& symbol) {
    uint32_t expected = 0;
    for (size_t i = 0; i < sf.mInstruments.size(); i++) {
        const auto& inst = sf.mInstruments[i];
        if (inst.firstSound != expected) {
            SPDLOG_WARN("[BT64::Soundfont] {}: instrument {} starts at sound {}, expected {}", symbol, i,
                        inst.firstSound, expected);
        }
        expected += inst.soundCount;
    }

    uint32_t badOrder = 0, badPredictors = 0, badLoop = 0, outOfRange = 0;
    for (size_t i = 0; i < sf.mSounds.size(); i++) {
        const auto& s = sf.mSounds[i];
        if (s.book.order != kExpectedOrder) {
            badOrder++;
        }
        if (s.book.npredictors != kExpectedPredictors) {
            badPredictors++;
        }
        if (s.loop.count != 0 && s.loop.count != kLoopForever) {
            badLoop++;
        }
        const int64_t end = static_cast<int64_t>(raws[i].base) + raws[i].len;
        if (raws[i].len < 0 || end > tblSize) {
            outOfRange++;
            continue;
        }
        if (s.loop.count != 0) {
            const uint32_t samples = (static_cast<uint32_t>(raws[i].len) / kFrameBytes) * kFramesToSamples;
            if (s.loop.start >= s.loop.end || s.loop.end > samples + kFramesToSamples) {
                SPDLOG_WARN("[BT64::Soundfont] {}: sound {} loops {}..{} outside its {} samples", symbol, i,
                            s.loop.start, s.loop.end, samples);
            }
        }
    }
    if (badOrder) {
        SPDLOG_WARN("[BT64::Soundfont] {}: {} sounds have an ADPCM order other than {}", symbol, badOrder,
                    kExpectedOrder);
    }
    if (badPredictors) {
        SPDLOG_WARN("[BT64::Soundfont] {}: {} sounds declare other than {} predictors", symbol, badPredictors,
                    kExpectedPredictors);
    }
    if (badLoop) {
        SPDLOG_WARN("[BT64::Soundfont] {}: {} sounds have a loop count that is neither 0 nor -1", symbol, badLoop);
    }
    if (outOfRange) {
        SPDLOG_ERROR("[BT64::Soundfont] {}: {} sounds point outside the sample blob", symbol, outOfRange);
    }

    std::vector<std::pair<uint32_t, uint32_t>> spans;
    spans.reserve(sf.mSamples.size());
    for (const auto& sample : sf.mSamples) {
        spans.emplace_back(sample.base, static_cast<uint32_t>(sample.data.size()));
    }
    std::sort(spans.begin(), spans.end());
    uint32_t reach = 0, overlaps = 0, gapBytes = 0;
    for (const auto& [off, len] : spans) {
        if (off < reach) {
            overlaps++;
        } else {
            gapBytes += off - reach;
        }
        reach = std::max(reach, off + len);
    }
    if (overlaps) {
        SPDLOG_WARN("[BT64::Soundfont] {}: {} sample ranges overlap", symbol, overlaps);
    }
    if (reach != tblSize) {
        SPDLOG_WARN("[BT64::Soundfont] {}: samples reach 0x{:X} of a 0x{:X} blob", symbol, reach, tblSize);
    }
    SPDLOG_INFO("[BT64::Soundfont] {}: {} instruments, {} sounds, {} distinct samples, {} bytes of alignment padding",
                symbol, sf.mInstruments.size(), sf.mSounds.size(), sf.mSamples.size(), gapBytes);
}
} // namespace

std::optional<std::shared_ptr<IParsedData>> BTSoundfontFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    const auto ctlOffset = GetSafeNode<uint32_t>(node, "offset");
    const auto ctlSize = GetSafeNode<uint32_t>(node, "size");
    const auto tblOffset = GetSafeNode<uint32_t>(node, "tbl_offset");
    const auto tblSize = GetSafeNode<uint32_t>(node, "tbl_size");

    if (static_cast<size_t>(ctlOffset) + ctlSize > buffer.size() ||
        static_cast<size_t>(tblOffset) + tblSize > buffer.size()) {
        SPDLOG_ERROR("[BT64::Soundfont] {}: ctl or tbl runs past the end of the ROM", symbol);
        return std::nullopt;
    }

    LUS::BinaryReader reader(buffer.data() + ctlOffset, ctlSize);
    reader.SetEndianness(Torch::Endianness::Big);

    auto sf = std::make_shared<BTSoundfontData>();
    const int16_t instrumentCount = reader.ReadInt16();
    reader.ReadUInt16(); // zero on the retail bank
    sf->mSampleRate = reader.ReadUInt32();

    if (instrumentCount <= 0 || kHeaderSize + instrumentCount * kInstrumentSize > ctlSize) {
        SPDLOG_ERROR("[BT64::Soundfont] {}: {} instruments doesn't fit a 0x{:X}-byte ctl", symbol, instrumentCount,
                     ctlSize);
        return std::nullopt;
    }

    sf->mInstruments.reserve(instrumentCount);
    for (int32_t i = 0; i < instrumentCount; i++) {
        sf->mInstruments.push_back(ReadInstrument(reader));
    }

    // The game computes this exact expression at core2 0x800E93CC.
    const uint32_t soundBase = Align4(kHeaderSize + instrumentCount * kInstrumentSize);
    // The game starts an instrument's sounds at the sum of the counts before it (func_800E9438,
    // core2/1EC2350.c), so all the counts together are the number of sounds.
    uint32_t soundCount = 0;
    for (size_t i = 0; i < sf->mInstruments.size(); i++) {
        const int16_t count = sf->mInstruments[i].soundCount;
        if (count < 0) {
            SPDLOG_ERROR("[BT64::Soundfont] {}: instrument {} has {} sounds", symbol, i, count);
            return std::nullopt;
        }
        soundCount += count;
    }
    if (soundBase + soundCount * kSoundSize > ctlSize) {
        SPDLOG_ERROR("[BT64::Soundfont] {}: {} sounds from 0x{:X} overruns a 0x{:X}-byte ctl", symbol, soundCount,
                     soundBase, ctlSize);
        return std::nullopt;
    }

    reader.Seek(soundBase, LUS::SeekOffsetType::Start);
    std::vector<RawSound> raws;
    raws.reserve(soundCount);
    for (uint32_t i = 0; i < soundCount; i++) {
        raws.push_back(ReadSound(reader));
    }

    std::map<std::pair<uint32_t, int32_t>, uint32_t> seen;
    for (auto& raw : raws) {
        const auto key = std::make_pair(raw.base, raw.len);
        auto it = seen.find(key);
        if (it == seen.end()) {
            const uint32_t index = static_cast<uint32_t>(sf->mSamples.size());
            BTSoundfontSample sample;
            sample.base = raw.base;
            if (raw.len >= 0 && static_cast<int64_t>(raw.base) + raw.len <= tblSize) {
                const auto begin = buffer.begin() + tblOffset + raw.base;
                sample.data.assign(begin, begin + raw.len);
            }
            sf->mSamples.push_back(std::move(sample));
            it = seen.emplace(key, index).first;
        }
        raw.sound.sampleIndex = it->second;
        sf->mSounds.push_back(std::move(raw.sound));
    }

    const uint32_t consumed = soundBase + soundCount * kSoundSize;
    sf->mTail.assign(buffer.begin() + ctlOffset + consumed, buffer.begin() + ctlOffset + ctlSize);

    Verify(*sf, raws, tblSize, symbol);
    return sf;
}

ExportResult BTSoundfontCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                             std::string& entryName, YAML::Node& node, std::string* replacement) {
    const auto sf = std::static_pointer_cast<BTSoundfontData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    write << "// " << symbol << ": " << sf->mInstruments.size() << " instruments, " << sf->mSounds.size()
          << " sounds, " << sf->mSamples.size() << " samples at " << sf->mSampleRate << " Hz\n\n";
    return offset;
}

namespace {

std::string Hex(uint64_t value, int width) {
    std::stringstream stream;
    stream << std::uppercase << std::setfill('0') << std::setw(width) << std::hex << value;
    return stream.str();
}

struct SoundNaming {
    std::string sfxPath = "sfx";
    std::string instPath = "instruments";
    std::string samplePath = "samples";
    int64_t sfxBase = -1;
    std::map<uint32_t, std::string> names;
};

SoundNaming ReadNaming(YAML::Node& node) {
    SoundNaming naming;
    naming.sfxPath = GetSafeNode<std::string>(node, "sfx_path", naming.sfxPath);
    naming.instPath = GetSafeNode<std::string>(node, "inst_path", naming.instPath);
    naming.samplePath = GetSafeNode<std::string>(node, "sample_path", naming.samplePath);
    if (node["sfx_base"]) {
        naming.sfxBase = node["sfx_base"].as<int64_t>();
    }
    if (node["sfx_names"]) {
        for (const auto& entry : node["sfx_names"]) {
            naming.names[entry.first.as<uint32_t>()] = entry.second.as<std::string>();
        }
    }
    return naming;
}

std::string PathForSound(const SoundNaming& naming, const BTSoundfontData& sf, size_t instIndex, size_t soundIndex,
                         size_t soundCount, uint32_t globalIndex) {
    if (instIndex == 0) {
        const uint32_t id =
            static_cast<uint32_t>(naming.sfxBase >= 0 ? naming.sfxBase + static_cast<int64_t>(soundIndex)
                                                      : static_cast<int64_t>(soundIndex));
        const auto it = naming.names.find(id);
        return naming.sfxPath + "/" + Hex(id, 3) + "_" + (it != naming.names.end() ? it->second : "UNNAMED");
    }

    const std::string path = naming.instPath + "/program" + std::to_string(instIndex);
    if (soundCount <= 1) {
        return path;
    }
    const auto& km = sf.mSounds[globalIndex].keyMap;
    return path + "_keys" + std::to_string(static_cast<int>(km.keyMin)) + "-" +
           std::to_string(static_cast<int>(km.keyMax));
}

void WriteSampleResource(const BTSoundfontSample& sample, const std::string& path) {
    LUS::BinaryWriter writer;
    BaseExporter::WriteHeader(writer, Torch::ResourceType::BTSample, 0);
    writer.Write(sample.base);
    writer.Write(static_cast<uint32_t>(sample.data.size()));
    if (!sample.data.empty()) {
        writer.Write(reinterpret_cast<char*>(const_cast<uint8_t*>(sample.data.data())), sample.data.size());
    }
    std::stringstream stream;
    writer.Finish(stream);
    const std::string blob = stream.str();
    Companion::Instance->RegisterCompanionFile(path, std::vector<char>(blob.begin(), blob.end()));
}

void WriteSoundResource(const BTSoundfontSound& sound, const std::string& path, const std::string& samplePath) {
    LUS::BinaryWriter writer;
    BaseExporter::WriteHeader(writer, Torch::ResourceType::BTSound, 0);

    writer.Write(sound.samplePan);
    writer.Write(sound.sampleVolume);
    writer.Write(sound.flags);
    Banjo::WriteEnvelope(writer, sound.envelope);
    Banjo::WriteKeyMap(writer, sound.keyMap);
    Banjo::WriteLoop(writer, sound.loop);
    Banjo::WriteBook(writer, sound.book);
    writer.Write(samplePath);

    std::stringstream stream;
    writer.Finish(stream);
    const std::string blob = stream.str();
    Companion::Instance->RegisterCompanionFile(path, std::vector<char>(blob.begin(), blob.end()));
}

} // namespace

ExportResult BTSoundfontBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                               std::string& entryName, YAML::Node& node, std::string* replacement) {
    const auto sf = std::static_pointer_cast<BTSoundfontData>(raw);
    const SoundNaming naming = ReadNaming(node);
    const std::string root = Companion::Instance->GetCurrentDirectory();
    const auto qualify = [&root](const std::string& rel) { return root.empty() ? rel : root + "/" + rel; };

    // Samples first, so every sound has a path to name.
    std::vector<std::string> samplePaths;
    samplePaths.reserve(sf->mSamples.size());
    for (size_t i = 0; i < sf->mSamples.size(); i++) {
        const std::string rel = naming.samplePath + "/" + Hex(static_cast<uint32_t>(i), 3);
        WriteSampleResource(sf->mSamples[i], rel);
        samplePaths.push_back(qualify(rel));
    }

    std::vector<std::vector<std::string>> pathsByInstrument(sf->mInstruments.size());
    size_t soundsWritten = 0;
    uint32_t first = 0; // the sum of the counts before this instrument, where its sounds start
    for (size_t i = 0; i < sf->mInstruments.size(); i++) {
        const auto& inst = sf->mInstruments[i];
        auto& paths = pathsByInstrument[i];
        const uint32_t count = static_cast<uint32_t>(inst.soundCount);
        paths.reserve(count);
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t global = first + k;
            if (global >= sf->mSounds.size()) {
                paths.emplace_back();
                continue;
            }
            const std::string rel = PathForSound(naming, *sf, i, k, count, global);
            const auto& sound = sf->mSounds[global];
            WriteSoundResource(sound, rel,
                               sound.sampleIndex < samplePaths.size() ? samplePaths[sound.sampleIndex] : std::string());
            soundsWritten++;
            paths.push_back(qualify(rel));
        }
        first += count;
    }

    LUS::BinaryWriter writer;
    WriteHeader(writer, Torch::ResourceType::BTSoundfont, 0);
    writer.Write(sf->mSampleRate);
    writer.Write(static_cast<uint32_t>(sf->mInstruments.size()));
    for (size_t i = 0; i < sf->mInstruments.size(); i++) {
        const auto& inst = sf->mInstruments[i];
        Banjo::WriteInstrumentModes(writer, inst);
        writer.Write(static_cast<uint32_t>(inst.firstSound));
        writer.Write(static_cast<uint32_t>(pathsByInstrument[i].size()));
        for (const std::string& p : pathsByInstrument[i]) {
            writer.Write(p);
        }
    }
    writer.Write(static_cast<uint32_t>(sf->mTail.size()));
    if (!sf->mTail.empty()) {
        writer.Write(reinterpret_cast<char*>(sf->mTail.data()), sf->mTail.size());
    }

    SPDLOG_INFO("[BT64::Soundfont] '{}': {} sounds and {} samples written under '{}'", entryName, soundsWritten,
                sf->mSamples.size(), root);

    writer.Finish(write);
    return std::nullopt;
}

} // namespace BT64
