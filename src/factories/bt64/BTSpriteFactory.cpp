#include "BTSpriteFactory.h"

#include "Companion.h"
#include "factories/banjo/BanjoModel.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TorchUtils.h"
#include <algorithm>

namespace BT64 {

namespace {

constexpr uint32_t kHeaderSize = 0x1C;      // through the three block offsets
constexpr uint32_t kFrameEntrySize = 0x0C;
constexpr uint32_t kGlyphTableStart = 0x0C;
constexpr uint32_t kGlyphEntrySize = 0x08;
// A frame count this large isn't a count at all; the asset is a bare texture.
constexpr uint32_t kRawChunkMarker = 0x100;
// The asset table's type for a glyph table: the fonts font.c loads.
constexpr uint32_t kGlyphTableType = 0x8;

uint32_t Align8(uint32_t v) {
    return (v + 7) & ~7u;
}

/** One palette's bytes, by format code: func_800AF614 loads 16 colors for CI4 and 256 for CI8. */
uint32_t TlutBytes(int16_t format) {
    switch (format) {
        case 0x01:
            return 0x20; // CI4, 16 colors
        case 0x04:
            return 0x200; // CI8, 256 colors
        default:
            return 0;
    }
}

/** The format codes, named as sprite.c's AF614_SPRITE_* flags. */
const char* FormatName(int16_t format) {
    switch (format) {
        case 0x01:
            return "CI4";
        case 0x04:
            return "CI8";
        case 0x20:
            return "I4";
        case 0x40:
            return "I8";
        case 0x80:
            return "IA4";
        case 0x100:
            return "IA8";
        case 0x200:
            return "IA16";
        case 0x400:
            return "RGBA16";
        case 0x800:
            return "RGBA32";
        default:
            return nullptr;
    }
}

/** The TEXTURE factory's name for a tile's fmt and siz. */
const char* TileFormatName(uint32_t fmt, uint32_t siz) {
    switch ((fmt << 2) | siz) {
        case (0 << 2) | 2:
            return "RGBA16";
        case (0 << 2) | 3:
            return "RGBA32";
        case (2 << 2) | 0:
            return "CI4";
        case (2 << 2) | 1:
            return "CI8";
        case (3 << 2) | 0:
            return "IA4";
        case (3 << 2) | 1:
            return "IA8";
        case (3 << 2) | 2:
            return "IA16";
        case (4 << 2) | 0:
            return "I4";
        case (4 << 2) | 1:
            return "I8";
        default:
            return nullptr;
    }
}

/** Adds a texture for mods to replace, with its palette as <symbol>_TLUT. A shared palette keeps its first name. */
void AddTexture(const std::string& symbol, uint32_t offset, const char* format, uint32_t width, uint32_t height,
                uint32_t tlutOffset = 0, uint32_t colors = 0) {
    YAML::Node tex;
    if (colors != 0) {
        std::string tlutSymbol = symbol + "_TLUT";
        YAML::Node tlut;
        tlut["type"] = "TEXTURE";
        tlut["offset"] = tlutOffset;
        tlut["format"] = "TLUT";
        tlut["ctype"] = "u16";
        tlut["colors"] = static_cast<int>(colors);
        tlut["symbol"] = tlutSymbol;
        if (auto found = Companion::Instance->AddAsset(tlut); found.has_value()) {
            tlutSymbol = GetSafeNode<std::string>(found.value(), "symbol", tlutSymbol);
        }
        tex["tlut_symbol"] = tlutSymbol;
    }
    tex["type"] = "TEXTURE";
    tex["offset"] = offset;
    tex["format"] = format;
    tex["ctype"] = "u16";
    tex["width"] = static_cast<int>(width);
    tex["height"] = static_cast<int>(height);
    tex["symbol"] = symbol;
    Companion::Instance->AddAsset(tex);
}

/**
 * Emits each image a billboard's frames load as <sprite>_<frame>_<chunk>. An image an earlier frame loaded keeps
 * that name.
 */
void EmitSpriteChunks(const std::string& symbol, const BTSpriteData& sprite) {
    // The RDP's commands, the same in every microcode, so not in GBIOpcode's tables.
    constexpr uint8_t opLoadTlut = 0xF0;
    constexpr uint8_t opSetTileSize = 0xF2;
    constexpr uint8_t opLoadBlock = 0xF3;
    constexpr uint8_t opSetTile = 0xF5;
    constexpr uint8_t opSetTImg = 0xFD;
    const uint8_t opEndDL = Banjo::GBIOpcode("G_ENDDL");
    const auto& words = sprite.mDLWords;
    const uint32_t pixels = static_cast<uint32_t>(sprite.mPixelsOffset);

    for (size_t f = 0; f < sprite.mFrames.size(); f++) {
        uint32_t image = 0;
        uint32_t loaded = 0;
        uint32_t palette = 0;
        uint32_t colors = 0;
        uint32_t fmt = 0;
        uint32_t siz = 0;
        int chunk = 0;
        for (size_t i = static_cast<size_t>(sprite.mFrames[f].unk4) * 2; i + 1 < words.size(); i += 2) {
            const uint32_t w0 = words[i];
            const uint32_t w1 = words[i + 1];
            const uint8_t op = w0 >> 24;
            const uint32_t tile = (w1 >> 24) & 7;
            if (op == opEndDL) {
                break;
            }
            if (op == opSetTImg) {
                image = w1;
            } else if (op == opLoadTlut) {
                palette = image;
                colors = ((w1 >> 14) & 0x3FF) + 1;
            } else if (op == opLoadBlock) {
                loaded = image;
            } else if (op == opSetTile && tile == 0) {
                fmt = (w0 >> 21) & 7;
                siz = (w0 >> 19) & 3;
            } else if (op == opSetTileSize && tile == 0 && loaded != 0) {
                const char* format = TileFormatName(fmt, siz);
                if ((loaded >> 24) == Banjo::kTexSegment && format != nullptr) {
                    AddTexture(symbol + "_" + std::to_string(f) + "_" + std::to_string(chunk),
                               pixels + (loaded & 0xFFFFFF), format, ((w1 >> 12) & 0xFFF) / 4 + 1, (w1 & 0xFFF) / 4 + 1,
                               pixels + (palette & 0xFFFFFF), fmt == 2 ? colors : 0);
                }
                loaded = 0;
                chunk++;
            }
        }
    }
}

/**
 * Emits each frame of a sprite with no display list as <sprite>_<frame>_0, the sprite's width by height, with the
 * palette unk6 bytes past the image (func_800AF614).
 */
void EmitFrames(const std::string& symbol, const BTSpriteData& sprite) {
    const char* format = FormatName(sprite.mFormat);
    if (format == nullptr || sprite.mWidth <= 0 || sprite.mHeight <= 0) {
        return;
    }
    const uint32_t pixels = static_cast<uint32_t>(sprite.mPixelsOffset);
    for (size_t f = 0; f < sprite.mFrames.size(); f++) {
        const BTSpriteFrame& frame = sprite.mFrames[f];
        AddTexture(symbol + "_" + std::to_string(f) + "_0", pixels + frame.pixelOffset, format, sprite.mWidth,
                   sprite.mHeight, pixels + frame.pixelOffset + frame.unk6, sprite.mTlutBytes / 2);
    }
}

/**
 * Emits each glyph of a glyph table as <font>_<glyph>, its whole w by h image; the font code draws x by y of it. A
 * palettized font is left out, since the palette is the font's.
 */
void EmitGlyphs(const std::string& symbol, const BTSpriteData& font, uint32_t dataStart) {
    const char* format = FormatName(font.mFormat);
    if (format == nullptr || font.mTlutBytes != 0) {
        return;
    }
    for (size_t i = 0; i < font.mGlyphs.size(); i++) {
        const BTGlyph& g = font.mGlyphs[i];
        if (g.w == 0 || g.h == 0 || g.size == 0) {
            continue;
        }
        AddTexture(symbol + "_" + std::to_string(i), dataStart + g.offset, format, g.w, g.h);
    }
}

std::vector<uint8_t> ReadBytes(LUS::BinaryReader& reader, uint32_t from, uint32_t to) {
    std::vector<uint8_t> out;
    if (to <= from) {
        return out;
    }
    out.resize(to - from);
    reader.Seek(from, LUS::SeekOffsetType::Start);
    for (uint32_t i = 0; i < to - from; i++) {
        out[i] = reader.ReadUByte();
    }
    return out;
}

} // namespace

ExportResult BTSpriteCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                          YAML::Node& node, std::string* replacement) {
    const auto sprite = std::static_pointer_cast<BTSpriteData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    const char* kindName = "billboard";
    switch (sprite->mKind) {
        case BTSpriteKind::PixelsOnly:
            kindName = "pixels-only";
            break;
        case BTSpriteKind::GlyphTable:
            kindName = "glyph table";
            break;
        case BTSpriteKind::RawChunk:
            kindName = "raw texture";
            break;
        default:
            break;
    }

    const char* fmt = FormatName(sprite->mFormat);
    write << "// " << symbol << ": " << kindName << ", " << (fmt != nullptr ? fmt : "?") << ", "
          << sprite->mFrames.size() << " frames, " << sprite->mGlyphs.size() << " glyphs, " << sprite->mWidth << "x"
          << sprite->mHeight << ", " << sprite->mDLWords.size() / 2 << " gfx commands\n\n";
    return offset;
}

ExportResult BTSpriteBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                            std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto s = std::static_pointer_cast<BTSpriteData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTSprite, 0);

    writer.Write(static_cast<uint32_t>(s->mKind));
    writer.Write(static_cast<uint32_t>(s->mFrameCount));
    writer.Write(static_cast<uint32_t>(static_cast<uint16_t>(s->mFormat)));
    writer.Write(s->mUnk4);
    writer.Write(s->mUnk6);
    writer.Write(s->mWidth);
    writer.Write(s->mHeight);
    writer.Write(s->mUnkC);
    writer.Write(s->mUnkE);
    writer.Write(s->mUnk10_28);
    writer.Write(s->mUnk10_25);
    writer.Write(s->mUnk10_23);
    writer.Write(s->mUnk10_21);
    writer.Write(s->mUnk10_16);
    writer.Write(s->mPixelsOffset);
    writer.Write(s->mVtxOffset);
    writer.Write(s->mDlOffset);
    writer.Write(s->mTlutBytes);

    writer.Write(static_cast<uint32_t>(s->mFrames.size()));
    for (const auto& f : s->mFrames) {
        writer.Write(f.unk0);
        writer.Write(f.unk2);
        writer.Write(f.unk4);
        writer.Write(f.unk6);
        writer.Write(f.pixelOffset);
        writer.Write(f.pixelSize);
    }

    writer.Write(static_cast<uint32_t>(s->mGlyphs.size()));
    for (const auto& g : s->mGlyphs) {
        writer.Write(g.w);
        writer.Write(g.h);
        writer.Write(g.x);
        writer.Write(g.y);
        writer.Write(g.offset);
        writer.Write(g.size);
    }

    writer.Write(static_cast<uint32_t>(s->mPixels.size()));
    if (!s->mPixels.empty()) {
        writer.Write(reinterpret_cast<char*>(const_cast<uint8_t*>(s->mPixels.data())), s->mPixels.size());
    }

    writer.Write(static_cast<uint32_t>(s->mVertices.size()));
    for (const auto& v : s->mVertices) {
        for (const int16_t ob : v.ob) {
            writer.Write(ob);
        }
        writer.Write(v.flag);
        for (const int16_t tc : v.tc) {
            writer.Write(tc);
        }
        for (const uint8_t cn : v.cn) {
            writer.Write(cn);
        }
    }

    writer.Write(static_cast<uint32_t>(s->mDLWords.size()));
    for (const uint32_t word : s->mDLWords) {
        writer.Write(word);
    }

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTSpriteFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    reader.SetEndianness(Torch::Endianness::Big);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    const uint32_t size = static_cast<uint32_t>(segment.size);
    auto sprite = std::make_shared<BTSpriteData>();

    if (size < 4) {
        SPDLOG_ERROR("[BT64::Sprite] {}: only {} bytes", symbol, size);
        return std::nullopt;
    }

    // A frame count past 0x100 means the field isn't a count: the asset is one texture
    // with no header. The game has no test for this; the function that loads an asset
    // decides how to read it.
    if (reader.ReadUInt16() > kRawChunkMarker) {
        sprite->mKind = BTSpriteKind::RawChunk;
        sprite->mPixels = ReadBytes(reader, 0, size);
        return sprite;
    }

    reader.Seek(0, LUS::SeekOffsetType::Start);
    sprite->mFrameCount = reader.ReadInt16();
    sprite->mFormat = reader.ReadInt16();
    sprite->mUnk4 = reader.ReadInt16();
    sprite->mUnk6 = reader.ReadInt16();
    sprite->mWidth = reader.ReadInt16();
    sprite->mHeight = reader.ReadInt16();

    if (FormatName(sprite->mFormat) == nullptr || sprite->mFrameCount <= 0) {
        SPDLOG_WARN("[BT64::Sprite] {}: format 0x{:X} with {} frames isn't a sprite; keeping the bytes", symbol,
                    static_cast<uint16_t>(sprite->mFormat), sprite->mFrameCount);
        sprite->mKind = BTSpriteKind::RawChunk;
        sprite->mPixels = ReadBytes(reader, 0, size);
        return sprite;
    }

    const uint32_t frames = static_cast<uint32_t>(sprite->mFrameCount);
    sprite->mTlutBytes = TlutBytes(sprite->mFormat);

    // A glyph table is the asset table's type 8. The font code overlays
    // unkStruct800B0D58 on one: no animation frames, just a run of variable-sized
    // glyphs, and one s32 at 0x08 for the offset of the pixel data. A sprite has its
    // width in that word's upper half, so a glyph table reads as zero wide.
    const bool zeroWidth = sprite->mWidth == 0;
    const bool glyphTable = node["bt_type"] ? GetSafeNode<uint32_t>(node, "bt_type") == kGlyphTableType : zeroWidth;
    if (glyphTable != zeroWidth) {
        SPDLOG_WARN("[BT64::Sprite] {}: the asset table says {} glyph table, but the width at 0x08 is {}", symbol,
                    glyphTable ? "a" : "no", sprite->mWidth);
    }
    if (glyphTable) {
        sprite->mKind = BTSpriteKind::GlyphTable;
        sprite->mWidth = 0;
        sprite->mHeight = 0;
        reader.Seek(0x08, LUS::SeekOffsetType::Start);
        sprite->mPixelsOffset = reader.ReadInt32();
        const uint32_t dataStart = static_cast<uint32_t>(sprite->mPixelsOffset);
        const uint32_t tableEnd = Align8(kGlyphTableStart + frames * kGlyphEntrySize);
        if (dataStart != tableEnd || dataStart > size) {
            SPDLOG_WARN("[BT64::Sprite] {}: glyph data starts at 0x{:X}, expected 0x{:X}", symbol, dataStart, tableEnd);
        }

        reader.Seek(kGlyphTableStart, LUS::SeekOffsetType::Start);
        for (uint32_t i = 0; i < frames && reader.GetBaseAddress() + kGlyphEntrySize <= size; i++) {
            BTGlyph g{};
            g.w = reader.ReadUByte();
            g.h = reader.ReadUByte();
            g.x = reader.ReadUByte();
            g.y = reader.ReadUByte();
            g.offset = reader.ReadUInt32();
            sprite->mGlyphs.push_back(g);
        }
        const uint32_t pixelBytes = size > dataStart ? size - dataStart : 0;
        for (size_t i = 0; i < sprite->mGlyphs.size(); i++) {
            const uint32_t next = (i + 1 < sprite->mGlyphs.size()) ? sprite->mGlyphs[i + 1].offset : pixelBytes;
            sprite->mGlyphs[i].size = next > sprite->mGlyphs[i].offset ? next - sprite->mGlyphs[i].offset : 0;
        }
        sprite->mPixels = ReadBytes(reader, dataStart, size);
        EmitGlyphs(symbol, *sprite, dataStart);
        return sprite;
    }

    sprite->mUnkC = reader.ReadInt16();
    sprite->mUnkE = reader.ReadInt16();
    const uint16_t unk10 = reader.ReadUInt16();
    sprite->mUnk10_28 = static_cast<uint8_t>(unk10 >> 12);
    sprite->mUnk10_25 = static_cast<uint8_t>((unk10 >> 9) & 0x7);
    sprite->mUnk10_23 = static_cast<uint8_t>((unk10 >> 7) & 0x3);
    sprite->mUnk10_21 = static_cast<uint8_t>((unk10 >> 5) & 0x3);
    sprite->mUnk10_16 = static_cast<uint8_t>(unk10 & 0x1F);
    // func_800AF5D8 takes the word's lower half as an s16.
    sprite->mPixelsOffset = reader.ReadInt16();
    sprite->mVtxOffset = reader.ReadUInt32();
    sprite->mDlOffset = reader.ReadUInt32();

    // A negative offset wraps past any asset size, so the bounds check below rejects it.
    const uint32_t pixelsOffset = static_cast<uint32_t>(sprite->mPixelsOffset);
    const uint32_t expectPixels = Align8(kHeaderSize + frames * kFrameEntrySize);
    if (pixelsOffset != expectPixels) {
        SPDLOG_WARN("[BT64::Sprite] {}: pixels start at 0x{:X}, expected 0x{:X} after {} frame entries", symbol,
                    pixelsOffset, expectPixels, frames);
    }
    if (pixelsOffset > size) {
        SPDLOG_ERROR("[BT64::Sprite] {}: pixel offset 0x{:X} past the asset", symbol, pixelsOffset);
        return std::nullopt;
    }

    reader.Seek(kHeaderSize, LUS::SeekOffsetType::Start);
    for (uint32_t i = 0; i < frames && reader.GetBaseAddress() + kFrameEntrySize <= size; i++) {
        BTSpriteFrame f{};
        f.unk0 = reader.ReadInt16();
        f.unk2 = reader.ReadInt16();
        f.unk4 = reader.ReadInt16();
        f.unk6 = reader.ReadInt16();
        f.pixelOffset = reader.ReadInt32();
        sprite->mFrames.push_back(f);
    }

    // A CI frame's palette is at its image plus unk6, so a sprite can hold one per
    // frame. The first frame's leads the pixel block.
    if (sprite->mTlutBytes != 0 && !sprite->mFrames.empty() &&
        sprite->mFrames[0].pixelOffset + sprite->mFrames[0].unk6 != 0) {
        SPDLOG_WARN("[BT64::Sprite] {}: the first frame's palette is {} bytes into the pixel block, not at its start",
                    symbol, sprite->mFrames[0].pixelOffset + sprite->mFrames[0].unk6);
    }

    // Neither a vertex block nor a display list: the pixels run to the end. The game
    // has no test for this either: a caller that only loads the frames as textures
    // (func_800AF614) never reads the two offsets.
    const bool hasGeometry = sprite->mVtxOffset != 0 || sprite->mDlOffset != 0;
    const uint32_t pixelEnd = hasGeometry ? std::min(sprite->mVtxOffset, size) : size;
    sprite->mKind = hasGeometry ? BTSpriteKind::Billboard : BTSpriteKind::PixelsOnly;

    const uint32_t pixelBytes = pixelEnd > pixelsOffset ? pixelEnd - pixelsOffset : 0;
    for (size_t i = 0; i < sprite->mFrames.size(); i++) {
        const int64_t here = sprite->mFrames[i].pixelOffset;
        const int64_t next =
            (i + 1 < sprite->mFrames.size()) ? int64_t{ sprite->mFrames[i + 1].pixelOffset } : int64_t{ pixelBytes };
        sprite->mFrames[i].pixelSize = next > here ? static_cast<uint32_t>(next - here) : 0;
    }
    sprite->mPixels = ReadBytes(reader, pixelsOffset, pixelEnd);

    if (!hasGeometry) {
        EmitFrames(symbol, *sprite);
        return sprite;
    }

    if (!(pixelsOffset <= sprite->mVtxOffset && sprite->mVtxOffset <= sprite->mDlOffset && sprite->mDlOffset <= size)) {
        SPDLOG_WARN("[BT64::Sprite] {}: block offsets 0x{:X}/0x{:X}/0x{:X} out of order for a {}-byte asset", symbol,
                    pixelsOffset, sprite->mVtxOffset, sprite->mDlOffset, size);
        return sprite;
    }

    const uint32_t vtxBytes = sprite->mDlOffset - sprite->mVtxOffset;
    if (vtxBytes % sizeof(VtxRaw) != 0) {
        SPDLOG_WARN("[BT64::Sprite] {}: 0x{:X}-byte vertex block isn't whole Vtx", symbol, vtxBytes);
    }
    reader.Seek(sprite->mVtxOffset, LUS::SeekOffsetType::Start);
    for (uint32_t i = 0; i < vtxBytes / sizeof(VtxRaw); i++) {
        VtxRaw v{};
        for (int16_t& ob : v.ob) {
            ob = reader.ReadInt16();
        }
        v.flag = reader.ReadUInt16();
        for (int16_t& tc : v.tc) {
            tc = reader.ReadInt16();
        }
        for (uint8_t& cn : v.cn) {
            cn = reader.ReadUByte();
        }
        sprite->mVertices.push_back(v);
    }

    reader.Seek(sprite->mDlOffset, LUS::SeekOffsetType::Start);
    const uint32_t dlBytes = size - sprite->mDlOffset;
    for (uint32_t i = 0; i + 4 <= dlBytes; i += 4) {
        sprite->mDLWords.push_back(reader.ReadUInt32());
    }

    // Every display list here ends in G_ENDDL; anything else means we sliced it wrong.
    if (sprite->mDLWords.size() >= 2) {
        const uint8_t lastOp = sprite->mDLWords[sprite->mDLWords.size() - 2] >> 24;
        if (lastOp != Banjo::GBIOpcode("G_ENDDL")) {
            SPDLOG_WARN("[BT64::Sprite] {}: display list ends on opcode 0x{:02X}, not G_ENDDL", symbol, lastOp);
        }
    }

    EmitSpriteChunks(symbol, *sprite);
    return sprite;
}

} // namespace BT64
