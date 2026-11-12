#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include <factories/BaseFactory.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace BT64 {

/**
 * The first asset of the shared texture bank.
 *
 * Models whose texture section sets the external flag carry no pixels; their
 * texture entries hold an index into this bank instead, so the bank asset for
 * entry `n` is `kTextureBankBase + n` (db/tex.c).
 */
constexpr uint32_t kTextureBankBase = 0x1EF6;
constexpr uint32_t kTextureBankEnd = 0x3226;

/**
 * What a referencing model says a bank texture is.
 *
 * The asset is only pixel data, so format and dimensions come from the models that use
 * it: a 0x820 payload could be 64x64 CI4 or 32x128 CI4. No asset is described two ways.
 */
/** One animated texture: `frameCount` whole textures of `frameSize` bytes, back to back. */
struct BTAnimatedFrames {
    uint16_t frameSize = 0;
    uint16_t frameCount = 0;
};

struct BTBankTextureInfo {
    uint16_t type = 0;
    uint8_t width = 0;
    uint8_t height = 0;
    BTAnimatedFrames frames{}; // animated textures only
};

/**
 * Which of a model's texture entries its animated-texture section drives, by entry index.
 * Slot k is the texture the display list loads through segment 0x0F - k, down to 0x09 for
 * the seventh slot, and the entry is the one whose data that load lands in. `entryStarts`
 * gives each entry's offset in the block segment 2 points at.
 */
std::unordered_map<uint32_t, BTAnimatedFrames> FindAnimatedTextures(const uint8_t* data, size_t size,
                                                                    const std::vector<uint32_t>& entryStarts);

/**
 * The height of one frame of an animated texture: its palette, the image, and under
 * 0x8000 its mip strip fill `frameSize`. The entry's declared height is usually not the
 * frame's. 0 when the frame isn't whole rows.
 */
uint32_t AnimatedFrameHeight(uint16_t type, uint8_t width, uint16_t frameSize);

/**
 * One texture out of the shared bank, emitted as `bk64` emits a model's textures: the
 * image under the asset's name, its palette beside it as `_TLUT`.
 *
 * Two resources cannot share an offset (`Companion::AddAsset` dedupes a same-type
 * collision and errors on a different-type one), and a CI palette starts at byte 0 of
 * the payload. So for CI this resource is the palette and the image is a sub-asset past
 * it; for the direct-color formats this resource is the image.
 *
 * A 0x8000-flagged asset carries the texture's smaller mip levels past the declared
 * image: one G_LOADBLOCK loads them with the base, and the tiles modelRender.c sets from
 * the model header's unkA bits address them. The image's resource keeps the base's
 * dimensions and runs on through the levels, as `bk64` ships a mipmapped model texture.
 *
 * An animated asset is a run of frames, each a whole texture. Frame 0 takes the names
 * above and frame K adds `_frame_K` to each.
 */
class BTTextureData : public IParsedData {
  public:
    uint32_t mBankIndex = 0;
    BTBankTextureInfo mInfo{};
    bool mDescribed = false; // no model described it: the payload ships raw
    bool mIsPalette = false; // this resource is the CI palette, not the image
    uint32_t mWidth = 0;     // as written: the palette is colors x 1
    uint32_t mHeight = 0;
    std::vector<uint8_t> mData;
};

/**
 * Records what each external texture entry of a model says about the bank asset it
 * points at. Reads the model's texture section, and for animated textures its
 * animated-texture section and display list. `bankSizes` holds each bank asset's
 * inflated size, which lays out the block the entries index into.
 */
void CollectBankTextures(const uint8_t* data, size_t size, const std::vector<uint32_t>& bankSizes,
                         std::unordered_map<uint32_t, BTBankTextureInfo>& out);

class BTTextureBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTTextureCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTTextureFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTTextureCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTTextureBinaryExporter) };
    }
};

} // namespace BT64
