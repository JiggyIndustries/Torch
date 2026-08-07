#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include <factories/BaseFactory.h>
#include <factories/VtxFactory.h>
#include <cstdint>
#include <vector>

namespace BT64 {

/**
 * Which shape a sprite asset takes. A glyph table is the asset table's type 8, which
 * the font code loads. The header tells the rest apart, because the game has no test
 * for them and leaves the reading to the caller: a frame count above 0x100 marks a bare
 * texture, no vertex or display-list offset marks pixels only, and anything else is a
 * billboard.
 */
enum class BTSpriteKind : uint32_t {
    Billboard = 0,  // frames + pixels + a quad and display list per frame
    PixelsOnly = 1, // as above but with neither vertices nor a display list
    GlyphTable = 2, // variable-width glyphs, e.g. a font
    RawChunk = 3,   // the whole asset is one texture
};

/**
 * One animation frame. pixelOffset is the frame's image in the pixel block, and unk6
 * is its palette as an offset from that image (func_800AF614 in sprite.c).
 */
struct BTSpriteFrame {
    int16_t unk0;
    int16_t unk2;
    int16_t unk4;
    int16_t unk6;
    int32_t pixelOffset;
    uint32_t pixelSize; // gap to the next frame, derived
};

/**
 * One glyph of a glyph table, named as the decomp's B62CCGlyph: w and h are the stored
 * image, x and y the part of it drawn.
 */
struct BTGlyph {
    uint8_t w;
    uint8_t h;
    uint8_t x;
    uint8_t y;
    uint32_t offset;
    uint32_t size; // gap to the next glyph, derived
};

class BTSpriteData : public IParsedData {
  public:
    BTSpriteKind mKind = BTSpriteKind::Billboard;

    int16_t mFrameCount = 0;
    int16_t mFormat = 0;
    int16_t mUnk4 = 0;
    int16_t mUnk6 = 0;
    int16_t mWidth = 0;
    int16_t mHeight = 0;
    int16_t mUnkC = 0;
    int16_t mUnkE = 0;

    // The upper half of the word at 0x10, from the top: four bitfields the prop code
    // animates a sprite by (gspropprop_entrypoint_2), then five bits the decomp leaves
    // in its padding. The number is the field's lowest bit in the word.
    uint8_t mUnk10_28 = 0; // 4 bits
    uint8_t mUnk10_25 = 0; // 3 bits
    uint8_t mUnk10_23 = 0; // 2 bits
    uint8_t mUnk10_21 = 0; // 2 bits
    uint8_t mUnk10_16 = 0; // 5 bits

    // The word's lower half, an s16, for a sprite; the s32 at 0x08 for a glyph table.
    int32_t mPixelsOffset = 0;
    uint32_t mVtxOffset = 0;
    uint32_t mDlOffset = 0;

    std::vector<BTSpriteFrame> mFrames;
    std::vector<BTGlyph> mGlyphs;

    uint32_t mTlutBytes = 0;          // one palette's size, by format; each frame points at one
    std::vector<uint8_t> mPixels;     // the whole pixel block, palettes included
    std::vector<VtxRaw> mVertices;    // the frames' quads
    std::vector<uint32_t> mDLWords;   // raw gfx command words
};

class BTSpriteBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTSpriteCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTSpriteFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTSpriteCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTSpriteBinaryExporter) };
    }
};

} // namespace BT64
