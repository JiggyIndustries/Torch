#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include <factories/BaseFactory.h>
#include <cstdint>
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
struct BTBankTextureInfo {
    uint16_t type = 0;
    uint8_t width = 0;
    uint8_t height = 0;
};

/**
 * One texture out of the shared bank, emitted as `bk64` emits a model's textures: the
 * image under the asset's name, its palette beside it as `_TLUT`.
 *
 * Two resources cannot share an offset (`Companion::AddAsset` dedupes a same-type
 * collision and errors on a different-type one), and a CI palette starts at byte 0 of
 * the payload. So for CI this resource is the palette and the image is a sub-asset past
 * it; for the direct-color formats this resource is the image.
 *
 * A 0x8000-flagged asset carries a second image past the declared one. It ships as
 * `<image>_IMG2` — same width and format, height derived from the bytes actually
 * present — so the archive keeps every byte of the bank asset.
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
 * points at. Reads only the model's texture section header and its entries.
 */
void CollectBankTextures(const uint8_t* data, size_t size, std::unordered_map<uint32_t, BTBankTextureInfo>& out);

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
