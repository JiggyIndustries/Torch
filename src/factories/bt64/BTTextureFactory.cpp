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

} // namespace

void CollectBankTextures(const uint8_t* data, size_t size, std::unordered_map<uint32_t, BTBankTextureInfo>& out) {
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
