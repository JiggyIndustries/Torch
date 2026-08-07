#include "BTAudioFactory.h"

#include "Companion.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TorchUtils.h"

#include <unordered_map>

namespace BT64 {

namespace {

// Every sequence in the ROM uses 384 ticks per quarter note.
constexpr uint32_t kExpectedDivision = 0x180;
// The game's Seq has room for 32 tracks: its per-track arrays, and the bits of validTracks.
constexpr uint32_t kMaxTracks = 32;
// Rare's meta events carry no length byte, so end-of-track is two bytes.
constexpr uint8_t kMetaPrefix = 0xFF;
constexpr uint8_t kEndOfTrack = 0x2F;
// libultra's compressed-MIDI codes: AL_CMIDI_BLOCK_CODE and the two loop markers.
constexpr uint8_t kBlockCode = 0xFE;
constexpr uint8_t kLoopStart = 0x2E;
constexpr uint8_t kLoopEnd = 0x2D;
constexpr uint8_t kSetTempo = 0x51;
// A loop end reads its six bytes straight off the track pointer, so it is the one
// event the back-reference layer never covers.
constexpr uint32_t kLoopEndBytes = 6;

/**
 * libultra's `__getTrackByte`, byte for byte.
 *
 * A 0xFE in the track introduces `FE hi lo len`: the next `len` bytes come from
 * `hi<<8|lo` bytes before the marker, after which reading resumes past it. 0xFE 0xFE
 * is an escaped literal 0xFE. There is one backup pointer, so references do not nest:
 * while one is running, 0xFE is ordinary data.
 */
class TrackReader {
  public:
    TrackReader(const uint8_t* data, size_t size, uint32_t start, uint32_t end)
        : mData(data), mSize(size), mLoc(start), mEnd(end) {
    }

    bool Failed() const {
        return mFailed;
    }
    // True once the track's bytes are spent and no reference is running.
    bool AtEnd() const {
        return mBackupLen == 0 && mLoc == mEnd;
    }
    uint32_t Loc() const {
        return mLoc;
    }
    bool InBlock() const {
        return mBackupLen != 0;
    }

    uint8_t Byte() {
        if (mBackupLen != 0) {
            const uint8_t byte = At(mBackup);
            mBackup++;
            mBackupLen--;
            return byte;
        }
        uint8_t byte = At(mLoc);
        mLoc++;
        if (byte != kBlockCode) {
            return byte;
        }
        const uint8_t next = At(mLoc);
        mLoc++;
        if (next == kBlockCode) {
            return kBlockCode; // escaped literal
        }
        const uint32_t hi = next;
        const uint32_t lo = At(mLoc);
        mLoc++;
        const uint32_t len = At(mLoc);
        mLoc++;
        const uint32_t back = (hi << 8) | lo;
        // curLoc has advanced past all four code bytes, hence the extra 4.
        if (len == 0 || back + 4 > mLoc) {
            mFailed = true;
            return 0;
        }
        mBackup = mLoc - (back + 4);
        mBackupLen = len;
        byte = At(mBackup);
        mBackup++;
        mBackupLen--;
        return byte;
    }

    uint32_t VarLen() {
        uint32_t value = Byte();
        if (value & 0x80) {
            value &= 0x7F;
            uint8_t c;
            do {
                c = Byte();
                value = (value << 7) + (c & 0x7F);
            } while ((c & 0x80) && !mFailed);
        }
        return value;
    }

    // The loop-end payload is read off the raw pointer, bypassing the block layer.
    const uint8_t* TakeRaw(uint32_t count) {
        if (mBackupLen != 0 || mLoc + count > mSize) {
            mFailed = true;
            return nullptr;
        }
        const uint8_t* at = mData + mLoc;
        mLoc += count;
        return at;
    }

  private:
    uint8_t At(uint32_t at) {
        if (at >= mSize) {
            mFailed = true;
            return 0;
        }
        return mData[at];
    }

    const uint8_t* mData;
    size_t mSize;
    uint32_t mLoc;
    uint32_t mEnd;
    uint32_t mBackup = 0;
    uint32_t mBackupLen = 0;
    bool mFailed = false;
};

} // namespace

namespace {

/**
 * Decode one track, expanding the back-references, and append its events.
 *
 * Returns false if the walk does not land exactly on the track's last byte, which is
 * how a wrong event width shows up: it drifts and then reads a status that isn't one.
 */
bool DecodeTrack(const uint8_t* data, size_t size, uint32_t start, uint32_t end, uint32_t track,
                 std::vector<BTAudioEvent>& out) {
    TrackReader r(data, size, start, end);
    // Where each event began, for the loop ends that point back at one. Only events
    // outside a reference have a position; the rest cannot be targets.
    std::unordered_map<uint32_t, uint32_t> eventAt;
    const uint32_t first = static_cast<uint32_t>(out.size());
    uint8_t status = 0;

    while (!r.Failed()) {
        if (r.AtEnd()) {
            return false; // ran out without an end-of-track
        }
        if (!r.InBlock()) {
            eventAt[r.Loc()] = static_cast<uint32_t>(out.size()) - first;
        }

        BTAudioEvent event{};
        event.delta = r.VarLen();
        const uint8_t byte = r.Byte();

        if (byte == kMetaPrefix) {
            const uint8_t kind = r.Byte();
            if (kind == kSetTempo) {
                event.kind = static_cast<uint8_t>(BTAudioEventKind::Tempo);
                const uint32_t b1 = r.Byte(), b2 = r.Byte(), b3 = r.Byte();
                event.aux = (b1 << 16) | (b2 << 8) | b3;
            } else if (kind == kEndOfTrack) {
                event.kind = static_cast<uint8_t>(BTAudioEventKind::End);
                out.push_back(event);
                return !r.Failed() && r.AtEnd();
            } else if (kind == kLoopStart) {
                event.kind = static_cast<uint8_t>(BTAudioEventKind::LoopStart);
                const uint32_t hi = r.Byte();
                event.aux = (hi << 8) + r.Byte();
            } else if (kind == kLoopEnd) {
                event.kind = static_cast<uint8_t>(BTAudioEventKind::LoopEnd);
                const uint8_t* raw = r.TakeRaw(kLoopEndBytes);
                if (raw == nullptr) {
                    return false;
                }
                event.loopCt = raw[0];
                event.curLpCt = raw[1];
                const uint32_t offset =
                    (static_cast<uint32_t>(raw[2]) << 24) | (static_cast<uint32_t>(raw[3]) << 16) |
                    (static_cast<uint32_t>(raw[4]) << 8) | static_cast<uint32_t>(raw[5]);
                // The player jumps back from the end of the event.
                const auto found = offset <= r.Loc() ? eventAt.find(r.Loc() - offset) : eventAt.end();
                event.aux = found == eventAt.end() ? kBTAudioNoLoopTarget : found->second;
            } else {
                return false; // libultra handles no other meta type
            }
            status = 0; // running status is not carried across a meta event
            out.push_back(event);
            continue;
        }

        event.kind = static_cast<uint8_t>(BTAudioEventKind::Midi);
        if (byte & 0x80) {
            status = byte & 0xF0;
            event.ctrl = r.Byte();
        } else {
            if (status == 0) {
                return false; // running status with nothing to run from
            }
            event.ctrl = byte;
        }
        event.status = status;
        event.chan = static_cast<uint8_t>(track);
        if (status != 0xC0 && status != 0xD0) {
            event.value = r.Byte();
            if (status == 0x90) {
                event.duration = r.VarLen(); // a note-on carries its duration
            }
        }
        out.push_back(event);
    }
    return false;
}

} // namespace

ExportResult BTAudioCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                         YAML::Node& node, std::string* replacement) {
    const auto seq = std::static_pointer_cast<BTAudioData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    size_t live = 0;
    for (const auto& t : seq->mTracks) {
        live += t.present ? 1 : 0;
    }
    write << "// " << symbol << ": sequence, division " << seq->mDivision << ", " << live << " of "
          << seq->mTracks.size() << " tracks, " << seq->mEvents.size() << " events\n\n";
    return offset;
}

ExportResult BTAudioBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto seq = std::static_pointer_cast<BTAudioData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTAudio, 0);

    writer.Write(seq->mDivision);
    writer.Write(static_cast<uint32_t>(seq->mTracks.size()));
    for (const auto& t : seq->mTracks) {
        writer.Write(t.offset);
    }
    const size_t headerSize = 8 + seq->mTracks.size() * 4;
    writer.Write(static_cast<uint32_t>(seq->mBuffer.size() - headerSize));
    writer.Write(reinterpret_cast<char*>(seq->mBuffer.data() + headerSize), seq->mBuffer.size() - headerSize);

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTAudioFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    reader.SetEndianness(Torch::Endianness::Big);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    const uint32_t size = static_cast<uint32_t>(segment.size);

    if (size < 12) {
        SPDLOG_ERROR("[BT64::Audio] {}: only {} bytes", symbol, size);
        return std::nullopt;
    }

    auto seq = std::make_shared<BTAudioData>();
    seq->mBuffer.assign(segment.data, segment.data + size);
    seq->mDivision = reader.ReadUInt32();
    const uint32_t trackCount = reader.ReadUInt32();

    if (seq->mDivision != kExpectedDivision) {
        SPDLOG_WARN("[BT64::Audio] {}: division {} rather than the usual {}", symbol, seq->mDivision,
                    kExpectedDivision);
    }
    if (trackCount == 0 || trackCount > kMaxTracks || 8 + trackCount * 4 > size) {
        SPDLOG_ERROR("[BT64::Audio] {}: {} tracks doesn't fit a {}-byte asset", symbol, trackCount, size);
        return std::nullopt;
    }

    std::vector<uint32_t> offsets(trackCount);
    for (uint32_t i = 0; i < trackCount; i++) {
        offsets[i] = reader.ReadUInt32();
    }

    const uint32_t eventsBase = 8 + trackCount * 4;
    if (offsets[0] != eventsBase) {
        SPDLOG_WARN("[BT64::Audio] {}: first track at 0x{:X}, expected 0x{:X} straight after the table", symbol,
                    offsets[0], eventsBase);
    }

    // A track runs to the next slot that is used; empty slots hold 0 and
    // are kept so the track numbering still lines up.
    for (uint32_t i = 0; i < trackCount; i++) {
        BTAudioTrack track{};
        track.index = i;
        track.offset = offsets[i];
        track.present = offsets[i] != 0;
        if (track.present) {
            uint32_t end = size;
            for (uint32_t j = i + 1; j < trackCount; j++) {
                if (offsets[j] != 0) {
                    end = offsets[j];
                    break;
                }
            }
            if (end < offsets[i] || end > size) {
                SPDLOG_WARN("[BT64::Audio] {}: track {} spans 0x{:X}..0x{:X} in a 0x{:X}-byte asset", symbol, i,
                            offsets[i], end, size);
                end = offsets[i];
            }
            track.size = end - offsets[i];
        }
        seq->mTracks.push_back(track);
    }

    // Decode each live track. A track that doesn't finish on its last byte means an
    // event width is wrong: the walk drifts and then reads a byte that isn't a status.
    for (auto& t : seq->mTracks) {
        if (!t.present || t.size == 0) {
            continue;
        }
        const uint32_t before = static_cast<uint32_t>(seq->mEvents.size());
        if (!DecodeTrack(segment.data, size, t.offset, t.offset + t.size, t.index, seq->mEvents)) {
            SPDLOG_WARN("[BT64::Audio] {}: track {} (0x{:X}..0x{:X}) does not walk to its last byte", symbol,
                        t.index, t.offset, t.offset + t.size);
            seq->mEvents.resize(before);
            continue;
        }
        t.eventCount = static_cast<uint32_t>(seq->mEvents.size()) - before;
    }

    return seq;
}

} // namespace BT64
