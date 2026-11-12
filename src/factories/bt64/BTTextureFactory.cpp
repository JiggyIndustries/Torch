#include "BTTextureFactory.h"

#include "Companion.h"
#include "factories/banjo/BanjoModel.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TextureUtils.h"
#include "utils/TorchUtils.h"

namespace BT64 {

namespace {

constexpr uint32_t kTexHeaderSize = 0x08;
constexpr uint32_t kTexEntrySize = 0x08;
constexpr uint16_t kTexExternalFlag = 0x0100;

uint32_t BeU32(const uint8_t* d, size_t p) {
    return (static_cast<uint32_t>(d[p]) << 24) | (static_cast<uint32_t>(d[p + 1]) << 16) |
           (static_cast<uint32_t>(d[p + 2]) << 8) | static_cast<uint32_t>(d[p + 3]);
}

uint16_t BeU16(const uint8_t* d, size_t p) {
    return static_cast<uint16_t>((static_cast<uint32_t>(d[p]) << 8) | d[p + 1]);
}

/** Torch's TextureType for one of Banjo's format codes. */
TextureType TorchTextureType(uint16_t type) {
    switch (type & 0x00FF) {
        case 0x01:
            return TextureType::Palette4bpp;
        case 0x02:
            return TextureType::Palette8bpp;
        case 0x04:
            return TextureType::RGBA16bpp;
        case 0x08:
            return TextureType::RGBA32bpp;
        case 0x10:
            return TextureType::GrayscaleAlpha8bpp;
        default:
            return TextureType::Error;
    }
}

constexpr uint32_t kHeaderDisplayList = 0x0C;
constexpr uint32_t kHeaderAnimatedTexture = 0x2C;
constexpr uint32_t kAnimatedSlotSize = 8; // u16 frameSize, u16 frameCount, f32 frameRate
constexpr uint32_t kAnimatedSlots = 7;

} // namespace

std::unordered_map<uint32_t, BTAnimatedFrames> FindAnimatedTextures(const uint8_t* data, size_t size,
                                                                    const std::vector<uint32_t>& entryStarts) {
    std::unordered_map<uint32_t, BTAnimatedFrames> out;
    if (data == nullptr || size < Banjo::kTooieModelHeaderSize) {
        return out;
    }
    const uint32_t slots = BeU32(data, kHeaderAnimatedTexture);
    const uint32_t gfx = BeU32(data, kHeaderDisplayList);
    if (slots == 0 || gfx == 0 || gfx + 8 > size) {
        return out;
    }
    const uint32_t commands = BeU32(data, gfx);
    for (uint32_t k = 0; k < commands && gfx + 16 + k * 8 <= size; k++) {
        const uint32_t w0 = BeU32(data, gfx + 8 + k * 8);
        const uint32_t w1 = BeU32(data, gfx + 12 + k * 8);
        const uint32_t segment = w1 >> 24;
        // modelRender_draw points segment 0x0F - k at slot k's current frame, so the
        // seven slots take segments 0x0F down to 0x09.
        if ((w0 >> 24) != 0xFD || segment <= 0x0F - kAnimatedSlots || segment > 0x0F) {
            continue; // only a G_SETTIMG through an animated-texture segment
        }
        const uint32_t slot = 0x0F - segment;
        if (slot >= kAnimatedSlots || slots + slot * kAnimatedSlotSize + 4 > size) {
            continue;
        }
        const BTAnimatedFrames frames{ BeU16(data, slots + slot * kAnimatedSlotSize),
                                       BeU16(data, slots + slot * kAnimatedSlotSize + 2) };
        if (frames.frameSize == 0 || frames.frameCount == 0) {
            continue;
        }
        const uint32_t offset = w1 & 0x00FFFFFF;
        int64_t entry = -1;
        for (size_t i = 0; i < entryStarts.size(); i++) {
            if (entryStarts[i] <= offset && (entry < 0 || entryStarts[i] >= entryStarts[entry])) {
                entry = static_cast<int64_t>(i);
            }
        }
        if (entry >= 0) {
            out[static_cast<uint32_t>(entry)] = frames;
        }
    }
    return out;
}

uint32_t AnimatedFrameHeight(uint16_t type, uint8_t width, uint16_t frameSize) {
    const uint32_t tlutBytes = Banjo::TextureTlutColors(type) * 2u;
    const uint32_t twoRows = Banjo::TextureByteSize(type, width, 2) - tlutBytes;
    if (twoRows == 0 || frameSize <= tlutBytes) {
        return 0;
    }
    // A mip strip is half the image again, so a flagged frame is 1.5 images long.
    const uint32_t pixels = frameSize - tlutBytes;
    const uint32_t num = (type & 0x8000) != 0 ? pixels * 4 : pixels * 2;
    const uint32_t den = (type & 0x8000) != 0 ? twoRows * 3 : twoRows;
    return num % den == 0 ? num / den : 0;
}

void CollectBankTextures(const uint8_t* data, size_t size, const std::vector<uint32_t>& bankSizes,
                         std::unordered_map<uint32_t, BTBankTextureInfo>& out) {
    if (data == nullptr || size < Banjo::kTooieModelHeaderSize ||
        static_cast<int32_t>(BeU32(data, 0)) != Banjo::kModelMagic) {
        return;
    }
    const uint32_t texOffset = BeU16(data, 8);
    if (texOffset == 0 || texOffset + kTexHeaderSize > size) {
        return;
    }
    const uint16_t count = BeU16(data, texOffset + 4);
    const uint16_t flags = BeU16(data, texOffset + 6);
    if ((flags & kTexExternalFlag) == 0) {
        return; // the model carries its pixels; nothing here points at the bank
    }
    if (texOffset + kTexHeaderSize + static_cast<size_t>(count) * kTexEntrySize > size) {
        return;
    }
    // dbtex_entrypoint_0 lays the bank assets end to end in entry order.
    std::vector<uint32_t> starts(count);
    uint32_t at = 0;
    for (uint16_t i = 0; i < count; i++) {
        starts[i] = at;
        const uint32_t bankIndex = BeU32(data, texOffset + kTexHeaderSize + static_cast<size_t>(i) * kTexEntrySize);
        at += bankIndex < bankSizes.size() ? bankSizes[bankIndex] : 0;
    }
    const auto animated = FindAnimatedTextures(data, size, starts);

    for (uint16_t i = 0; i < count; i++) {
        const size_t entry = texOffset + kTexHeaderSize + static_cast<size_t>(i) * kTexEntrySize;
        BTBankTextureInfo info{};
        const uint32_t bankIndex = BeU32(data, entry);
        info.type = BeU16(data, entry + 4);
        info.width = data[entry + 6];
        info.height = data[entry + 7];
        if (Banjo::TextureFormatName(info.type) == nullptr || info.width == 0 || info.height == 0) {
            continue;
        }
        if (const auto it = animated.find(i); it != animated.end()) {
            info.frames = it->second;
        }
        out.emplace(bankIndex, info);
    }
}

ExportResult BTTextureCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    const auto tex = std::static_pointer_cast<BTTextureData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    write << "// " << symbol << ": bank texture " << tex->mBankIndex << ", " << tex->mData.size() << " bytes";
    if (tex->mDescribed) {
        const char* format = Banjo::TextureFormatName(tex->mInfo.type);
        write << ", " << (tex->mIsPalette ? "palette for " : "") << static_cast<int>(tex->mInfo.width) << "x"
              << static_cast<int>(tex->mInfo.height) << " " << (format != nullptr ? format : "?");
    }
    write << "\n\n";
    return offset;
}

ExportResult BTTextureBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                             std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto tex = std::static_pointer_cast<BTTextureData>(raw);

    // A described bank texture is written with the shared TextureFactory's magic and
    // layout, so a replacement texture can take its place. Only the ones no model
    // describes keep the bank's shape.
    if (tex->mDescribed) {
        WriteHeader(writer, Torch::ResourceType::Texture, 0);
        const TextureType type =
            tex->mIsPalette ? TextureType::RGBA16bpp : TorchTextureType(tex->mInfo.type);
        writer.Write(static_cast<uint32_t>(type));
        writer.Write(tex->mWidth);
        writer.Write(tex->mHeight);
        writer.Write(static_cast<uint32_t>(tex->mData.size()));
        if (!tex->mData.empty()) {
            writer.Write(reinterpret_cast<char*>(tex->mData.data()), tex->mData.size());
        }
        writer.Finish(write);
        return std::nullopt;
    }

    WriteHeader(writer, Torch::ResourceType::BTTexture, 0);
    writer.Write(tex->mBankIndex);
    writer.Write(static_cast<uint32_t>(tex->mData.size()));
    if (!tex->mData.empty()) {
        writer.Write(reinterpret_cast<char*>(tex->mData.data()), tex->mData.size());
    }
    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTTextureFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    auto tex = std::make_shared<BTTextureData>();
    tex->mBankIndex = GetSafeNode<uint32_t>(node, "bank_index", 0);

    if (segment.size == 0) {
        SPDLOG_WARN("[BT64::Texture] {}: empty payload", symbol);
        return tex;
    }

    if (!node["bank_type"]) {
        // No model describes it, so there is no shape to give it. Keep the bytes.
        tex->mData.assign(segment.data, segment.data + segment.size);
        return tex;
    }

    tex->mDescribed = true;
    tex->mInfo.type = static_cast<uint16_t>(GetSafeNode<uint32_t>(node, "bank_type"));
    tex->mInfo.width = static_cast<uint8_t>(GetSafeNode<uint32_t>(node, "bank_width"));
    tex->mInfo.height = static_cast<uint8_t>(GetSafeNode<uint32_t>(node, "bank_height"));

    const uint16_t colors = Banjo::TextureTlutColors(tex->mInfo.type);
    const uint32_t tlutBytes = colors * 2u;
    const char* format = Banjo::TextureFormatName(tex->mInfo.type);

    const auto frameSize = static_cast<uint16_t>(GetSafeNode<uint32_t>(node, "bank_frame_size", 0));
    const uint32_t frameCount = GetSafeNode<uint32_t>(node, "bank_frame_count", 0);
    const uint32_t frameHeight =
        frameCount != 0 ? AnimatedFrameHeight(tex->mInfo.type, tex->mInfo.width, frameSize) : 0;
    if (frameCount != 0 && frameHeight == 0) {
        SPDLOG_WARN("[BT64::Texture] {}: {}-byte frames are not whole {}-wide rows", symbol, frameSize,
                    tex->mInfo.width);
    }
    if (frameHeight != 0) {
        // A frame's image runs to the end of the frame, mip levels included.
        const bool strip = (tex->mInfo.type & 0x8000) != 0;
        const uint32_t frameImage = frameSize - tlutBytes;
        const std::string imageSymbol =
            tlutBytes != 0 ? GetSafeNode<std::string>(node, "image_symbol", symbol + "_IMG") : symbol;

        // Frame 0 is this resource: the palette for CI, the image otherwise.
        tex->mIsPalette = tlutBytes != 0;
        tex->mWidth = tlutBytes != 0 ? colors : tex->mInfo.width;
        tex->mHeight = tlutBytes != 0 ? 1 : frameHeight;
        tex->mData.assign(segment.data,
                          segment.data + std::min<size_t>(tlutBytes != 0 ? tlutBytes : frameImage, segment.size));

        for (uint32_t k = 0; k < frameCount && static_cast<size_t>(k + 1) * frameSize <= segment.size; k++) {
            const uint32_t base = k * frameSize;
            const std::string frame = k == 0 ? imageSymbol : imageSymbol + "_frame_" + std::to_string(k);
            const std::string palette = k == 0 ? symbol : frame + "_TLUT";
            if (tlutBytes != 0 && k != 0) {
                YAML::Node tlut;
                tlut["type"] = "TEXTURE";
                tlut["offset"] = base;
                tlut["format"] = "TLUT";
                tlut["ctype"] = "u16";
                tlut["colors"] = static_cast<int>(colors);
                tlut["symbol"] = palette;
                Companion::Instance->AddAsset(tlut);
            }
            if (tlutBytes != 0 || k != 0) {
                YAML::Node image;
                image["type"] = "TEXTURE";
                image["offset"] = base + tlutBytes;
                image["format"] = format;
                image["ctype"] = "u16";
                image["width"] = static_cast<int>(tex->mInfo.width);
                image["height"] = static_cast<int>(frameHeight);
                image["symbol"] = frame;
                if (tlutBytes != 0) {
                    image["tlut_symbol"] = palette;
                }
                if (strip) {
                    image["size"] = frameImage;
                }
                Companion::Instance->AddAsset(image);
            }
        }
        return tex;
    }

    // Bit 0x8000 on the type marks a texture that carries its smaller mip levels after
    // the base image, in rows of the same width. One G_LOADBLOCK loads them with the
    // base, and the tiles modelRender.c sets from the model header's unkA bits address
    // them. Nothing stores the strip's height, so the image's resource runs on to the end
    // of the bank asset, as `bk64` sizes a mipmapped model texture. A tail that doesn't
    // fill whole rows is logged.
    const uint32_t imageBytes =
        Banjo::TextureByteSize(tex->mInfo.type, tex->mInfo.width, tex->mInfo.height) - tlutBytes;
    const uint32_t rowBytes = tex->mInfo.height != 0 ? imageBytes / tex->mInfo.height : 0;
    const size_t imageEnd = static_cast<size_t>(tlutBytes) + imageBytes;
    uint32_t extraRows = 0;
    if (segment.size > imageEnd && rowBytes != 0) {
        const size_t tail = segment.size - imageEnd;
        if (tail % rowBytes == 0) {
            extraRows = static_cast<uint32_t>(tail / rowBytes);
        } else {
            SPDLOG_WARN("[BT64::Texture] {}: {} tail bytes past the {}x{} image don't fill whole {}-byte rows",
                        symbol, tail, tex->mInfo.width, tex->mInfo.height, rowBytes);
        }
    }

    if (tlutBytes == 0) {
        // Direct-color: this resource is the image.
        tex->mWidth = tex->mInfo.width;
        tex->mHeight = tex->mInfo.height;
        tex->mData.assign(segment.data, segment.data + segment.size);
        return tex;
    }

    // CI: the palette is at byte 0, so this resource is the palette. The image goes out
    // under the bank asset's name, past the palette.
    tex->mIsPalette = true;
    tex->mWidth = colors;
    tex->mHeight = 1;
    tex->mData.assign(segment.data, segment.data + std::min<size_t>(tlutBytes, segment.size));

    if (tlutBytes < segment.size) {
        const auto imageSymbol = GetSafeNode<std::string>(node, "image_symbol", symbol + "_IMG");
        YAML::Node image;
        image["type"] = "TEXTURE";
        image["offset"] = tlutBytes;
        image["format"] = format;
        image["ctype"] = "u16";
        image["width"] = static_cast<int>(tex->mInfo.width);
        image["height"] = static_cast<int>(tex->mInfo.height);
        image["symbol"] = imageSymbol;
        image["tlut_symbol"] = symbol;
        if (extraRows != 0) {
            image["size"] = static_cast<uint32_t>(segment.size - tlutBytes);
        }
        Companion::Instance->AddAsset(image);
    }

    return tex;
}

} // namespace BT64
