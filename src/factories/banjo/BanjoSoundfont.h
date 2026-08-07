#pragma once

#include <binarytools/BinaryReader.h>
#include <binarytools/BinaryWriter.h>

#include <cstdint>
#include <vector>

namespace Banjo {

struct SoundfontEnvelope {
    int32_t attackTime = 0;
    int32_t decayTime = 0;
    int32_t releaseTime = 0;
    uint8_t attackVolume = 0;
    uint8_t decayVolume = 0;
};

struct SoundfontKeyMap {
    uint8_t velocityMin = 0;
    uint8_t velocityMax = 0;
    uint8_t keyMin = 0;
    uint8_t keyMax = 0;
    uint8_t keyBase = 0;
    int8_t detune = 0;
};

struct SoundfontLoop {
    uint32_t start = 0;
    uint32_t end = 0;
    uint32_t count = 0;
    std::vector<int16_t> state;
};

struct SoundfontBook {
    int32_t order = 0;
    int32_t npredictors = 0;
    std::vector<int16_t> book;
};

// Readers

inline SoundfontEnvelope ReadEnvelope(LUS::BinaryReader& reader) {
    SoundfontEnvelope env;
    env.attackTime = reader.ReadInt32();
    env.decayTime = reader.ReadInt32();
    env.releaseTime = reader.ReadInt32();
    env.attackVolume = reader.ReadUByte();
    env.decayVolume = reader.ReadUByte();
    return env;
}

inline SoundfontKeyMap ReadKeyMap(LUS::BinaryReader& reader) {
    SoundfontKeyMap km;
    km.velocityMin = reader.ReadUByte();
    km.velocityMax = reader.ReadUByte();
    km.keyMin = reader.ReadUByte();
    km.keyMax = reader.ReadUByte();
    km.keyBase = reader.ReadUByte();
    km.detune = static_cast<int8_t>(reader.ReadUByte());
    return km;
}

inline SoundfontLoop ReadLoop(LUS::BinaryReader& reader, size_t stateCount) {
    SoundfontLoop loop;
    loop.start = reader.ReadUInt32();
    loop.end = reader.ReadUInt32();
    loop.count = reader.ReadUInt32();
    loop.state.reserve(stateCount);
    for (size_t i = 0; i < stateCount; i++) {
        loop.state.push_back(reader.ReadInt16());
    }
    return loop;
}

inline std::vector<int16_t> ReadBookCoefficients(LUS::BinaryReader& reader, size_t count) {
    std::vector<int16_t> book;
    book.reserve(count);
    for (size_t i = 0; i < count; i++) {
        book.push_back(reader.ReadInt16());
    }
    return book;
}

// Writers

inline void WriteEnvelope(LUS::BinaryWriter& writer, const SoundfontEnvelope& env) {
    writer.Write(env.attackTime);
    writer.Write(env.decayTime);
    writer.Write(env.releaseTime);
    writer.Write(env.attackVolume);
    writer.Write(env.decayVolume);
}

inline void WriteKeyMap(LUS::BinaryWriter& writer, const SoundfontKeyMap& km) {
    writer.Write(km.velocityMin);
    writer.Write(km.velocityMax);
    writer.Write(km.keyMin);
    writer.Write(km.keyMax);
    writer.Write(km.keyBase);
    writer.Write(static_cast<uint8_t>(km.detune));
}

inline void WriteLoop(LUS::BinaryWriter& writer, const SoundfontLoop& loop) {
    writer.Write(loop.start);
    writer.Write(loop.end);
    writer.Write(loop.count);
    writer.Write(static_cast<uint32_t>(loop.state.size()));
    for (const int16_t v : loop.state) {
        writer.Write(v);
    }
}

inline void WriteBook(LUS::BinaryWriter& writer, const SoundfontBook& book) {
    writer.Write(book.order);
    writer.Write(book.npredictors);
    writer.Write(static_cast<uint32_t>(book.book.size()));
    for (const int16_t v : book.book) {
        writer.Write(v);
    }
}

template <typename Instrument> void WriteInstrumentModes(LUS::BinaryWriter& writer, const Instrument& inst) {
    writer.Write(inst.volume);
    writer.Write(inst.pan);
    writer.Write(inst.priority);
    writer.Write(inst.flags);
    writer.Write(inst.tremType);
    writer.Write(inst.tremRate);
    writer.Write(inst.tremDepth);
    writer.Write(inst.tremDelay);
    writer.Write(inst.vibType);
    writer.Write(inst.vibRate);
    writer.Write(inst.vibDepth);
    writer.Write(inst.vibDelay);
    writer.Write(inst.bendRange);
}

} // namespace Banjo
