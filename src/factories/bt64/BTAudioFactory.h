#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include <factories/BaseFactory.h>
#include <cstdint>
#include <vector>

namespace BT64 {

/**
 * One track of a sequence.
 *
 * A zero offset in the table marks a slot the sequence doesn't use; the slot is
 * kept so track numbering stays aligned with what the game expects.
 */
struct BTAudioTrack {
    uint32_t index;
    uint32_t offset; // into the asset, 0 when the slot is empty
    uint32_t size;   // to the next live track, or the end of the asset
    bool present;
    uint32_t eventCount; // decoded events, 0 on an empty slot
};

/** What an event carries beyond its delta. */
enum class BTAudioEventKind : uint8_t {
    Midi = 0,      // status/chan/ctrl/value, plus a duration when it is a note-on
    Tempo = 1,     // aux is microseconds per quarter note
    LoopStart = 2, // aux is its two bytes as one big-endian value, which the player does not use
    LoopEnd = 3,   // loopCt and curLpCt, aux the event looped back to
    End = 4,       // FF 2F
};

/** One decoded event. The back-reference layer is gone by this point. */
struct BTAudioEvent {
    uint32_t delta;    // ticks since the previous event on this track
    uint8_t kind;      // BTAudioEventKind
    uint8_t status;    // the status byte & 0xF0, running status resolved; 0 on a meta event
    uint8_t chan;      // the track's index: the game takes the channel from the track, not the status byte
    uint8_t ctrl;      // first data byte
    uint8_t value;     // second data byte, 0 when the status takes only one
    uint8_t loopCt;    // loop end: what curLpCt goes back to once it reaches 0
    uint8_t curLpCt;   // loop end: loops left, 0xFF to loop forever
    uint32_t duration; // ticks a note-on lasts
    uint32_t aux;      // tempo / loop start value / loop target, by kind
};

/** A loop end whose offset does not land on an event boundary. */
constexpr uint32_t kBTAudioNoLoopTarget = 0xFFFFFFFF;

/**
 * A Banjo-Tooie music sequence: Rare's container around libultra's compressed MIDI.
 *
 *   u32 division        ticks per quarter note, 384 on every sequence in the ROM
 *   u32 trackCount
 *   u32 trackOffsets[trackCount]
 *   per track: compressed-MIDI events, closed by FF 2F
 *
 * The event encoding is libultra's ALCSeq, not plain MIDI (`alCSeqNew`,
 * `__getTrackByte`). It differs in three ways: a note-on carries a varlen duration
 * instead of a matching note-off, meta events carry no length byte, and 0xFE
 * introduces a back-reference (`FE hi lo len`) that replays `len` bytes from
 * `hi<<8|lo` earlier in the track. 0xFE 0xFE escapes a literal 0xFE. References do
 * not nest: inside one, 0xFE is ordinary data.
 *
 * The binary carries the header as values and the events as the ROM's bytes, which the
 * game's player reads. Track offsets count from the start of the sequence. The factory
 * still expands the references into decoded events: a track that doesn't decode to its
 * last byte is a misread.
 */
class BTAudioData : public IParsedData {
  public:
    std::vector<uint8_t> mBuffer;
    uint32_t mDivision = 0;
    std::vector<BTAudioTrack> mTracks;
    std::vector<BTAudioEvent> mEvents; // every track's events, back to back
};

class BTAudioBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTAudioCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTAudioFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTAudioCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTAudioBinaryExporter) };
    }
};

} // namespace BT64
