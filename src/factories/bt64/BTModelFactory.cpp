#include "BTModelFactory.h"

#include "BTTextureFactory.h"
#include "Companion.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TorchUtils.h"
#include <algorithm>
#include <bit>

namespace BT64 {

namespace {

constexpr uint32_t kTexHeaderSize = 0x08;
constexpr uint32_t kTexEntrySize = 0x08; // Kazooie used 0x10
// Set in the texture section header when the payload lives outside the model.
constexpr uint16_t kTexExternalFlag = 0x0100;
// Kazooie's animated-texture list is four 8-byte slots. Tooie's is seven: the game
// copies all 56 bytes (core2/anim/animtexturecache.c).
constexpr uint32_t kAnimTextureSlots = 7;
constexpr uint32_t kAnimTextureSectionSize = 56;
// `DbVpl`'s header, ahead of its table of entry offsets.
constexpr uint32_t kVplHeaderSize = 0x30;
constexpr uint32_t kVplBlockSize = 20;
// The most entries any DbVpl in the ROM declares is 11; the cap only guards a bad read.
constexpr uint32_t kMaxVplEntries = 64;

/** `count` clamped to however many `stride`-byte elements fit before `end`. */
uint32_t Fits(uint32_t start, uint32_t end, uint32_t stride, uint32_t count) {
    if (start >= end || stride == 0) {
        return 0;
    }
    return std::min<uint32_t>(count, (end - start) / stride);
}

/**
 * The byte ranges the parse claims, so whatever is left can be kept where it was.
 *
 * Every section records what it consumed; the complement is the residual, so the
 * resource holds the whole payload.
 */
class Claimed {
  public:
    void Add(uint32_t start, uint32_t end) {
        if (end > start) {
            mRanges.emplace_back(start, end);
        }
    }

    /** The parts of [0, size) nothing claimed, in order. */
    std::vector<std::pair<uint32_t, uint32_t>> Gaps(uint32_t size) const {
        std::vector<std::pair<uint32_t, uint32_t>> ranges = mRanges;
        std::sort(ranges.begin(), ranges.end());
        std::vector<std::pair<uint32_t, uint32_t>> gaps;
        uint32_t at = 0;
        for (const auto& [start, end] : ranges) {
            if (start > at) {
                gaps.emplace_back(at, std::min(start, size));
            }
            at = std::max(at, std::min(end, size));
        }
        if (at < size) {
            gaps.emplace_back(at, size);
        }
        return gaps;
    }

  private:
    std::vector<std::pair<uint32_t, uint32_t>> mRanges;
};

/** One inline texture at `base`: its palette, if any, then its image and any mip levels after it. */
void EmitInlineTexture(const std::string& texSymbol, uint32_t base, uint32_t tlutBytes, const BTTexInfo& tex,
                       const char* format, uint32_t height, uint32_t imageBytes) {
    if (tlutBytes > 0) {
        YAML::Node tlut;
        tlut["type"] = "TEXTURE";
        tlut["offset"] = base;
        tlut["format"] = "TLUT";
        tlut["ctype"] = "u16";
        tlut["colors"] = static_cast<int>(tex.tlutColors);
        tlut["symbol"] = texSymbol + "_TLUT";
        Companion::Instance->AddAsset(tlut);
    }

    YAML::Node image;
    image["type"] = "TEXTURE";
    image["offset"] = base + tlutBytes;
    image["format"] = format;
    image["ctype"] = "u16";
    image["width"] = static_cast<int>(tex.width);
    image["height"] = static_cast<int>(height);
    image["symbol"] = texSymbol;
    if (tlutBytes > 0) {
        image["tlut_symbol"] = texSymbol + "_TLUT";
    }
    if (imageBytes > Banjo::TextureByteSize(tex.type, tex.width, height) - tlutBytes) {
        image["size"] = imageBytes;
    }
    Companion::Instance->AddAsset(image);
}

/**
 * Emits each texture inside a model as a resource, as `bk64` does.
 *
 * The model resource already carries the whole pixel block, so rendering does not use
 * these. They are what a modder replaces a single texture through.
 *
 * `texDataStart` is where the pixel block begins in the decompressed model (segment 2),
 * and a texture's `dataOffset` is relative to it. A CI texture's palette comes first and
 * goes out as a `_TLUT` resource. A mipmapped texture's resource runs on through its
 * levels, as in `bk64`. An animated texture is a run of whole textures, one per frame:
 * frame 0 keeps the names and frame K adds `_frame_K`.
 */
void EmitInlineTextures(const std::string& symbol, uint32_t texDataStart, uint32_t texDataBytes,
                        const BTModelData& model, const std::unordered_map<uint32_t, BTAnimatedFrames>& animated) {
    for (size_t i = 0; i < model.mTexInfos.size(); i++) {
        const auto& tex = model.mTexInfos[i];
        const char* format = Banjo::TextureFormatName(tex.type);
        const auto frames = animated.find(static_cast<uint32_t>(i));
        const uint32_t frameHeight =
            frames != animated.end() ? AnimatedFrameHeight(tex.type, tex.width, frames->second.frameSize) : 0;
        if (format == nullptr || (tex.dataSize == 0 && frameHeight == 0)) {
            continue; // unrecognized, or a zero dimension
        }
        const uint32_t tlutBytes = tex.tlutColors * 2;
        const uint32_t frameCount = frameHeight != 0 ? frames->second.frameCount : 1;
        const uint32_t frameSize = frameHeight != 0 ? frames->second.frameSize : tex.dataSize;
        const uint32_t height = frameHeight != 0 ? frameHeight : tex.height;

        // An animated frame's size already holds its mip levels. A still texture's levels
        // are half its image again, up to the next texture or the end of the block.
        uint32_t imageBytes = frameSize - tlutBytes;
        if (frameHeight == 0 && tex.hasExtraData) {
            uint32_t dataEnd = texDataBytes;
            for (const auto& other : model.mTexInfos) {
                if (other.dataOffset > tex.dataOffset && other.dataOffset < dataEnd) {
                    dataEnd = other.dataOffset;
                }
            }
            const uint32_t imageStart = tex.dataOffset + tlutBytes;
            const uint32_t room = dataEnd > imageStart ? dataEnd - imageStart : 0;
            imageBytes = std::max(imageBytes, std::min(imageBytes + imageBytes / 2, room));
        }

        for (uint32_t k = 0; k < frameCount; k++) {
            if (tex.dataOffset + (k + 1) * frameSize > texDataBytes) {
                break; // the block doesn't hold it
            }
            const std::string texSymbol =
                symbol + "_tex_" + std::to_string(i) + (k != 0 ? "_frame_" + std::to_string(k) : "");
            EmitInlineTexture(texSymbol, texDataStart + tex.dataOffset + k * frameSize, tlutBytes, tex, format, height,
                              imageBytes);
        }
    }
}

void ReadTextureSection(const uint8_t* data, LUS::BinaryReader& reader, const std::string& symbol, uint32_t texOffset,
                        uint32_t modelEnd, uint32_t fileOffset, BTModelData& model) {
    reader.Seek(texOffset, LUS::SeekOffsetType::Start);
    model.mTexDataSize = reader.ReadUInt32();
    const uint16_t count = reader.ReadUInt16();
    const uint16_t flags = reader.ReadUInt16();

    const uint32_t metaEnd = texOffset + kTexHeaderSize + count * kTexEntrySize;
    // Segment 2 addresses the texture payload, which starts past the metadata.
    Companion::Instance->SetCompressedSegment(Banjo::kTexSegment, fileOffset, metaEnd);

    if (metaEnd > modelEnd) {
        SPDLOG_WARN("[BT64::Model] {}: texture list of {} runs past the model; skipping", symbol, count);
        return;
    }

    const bool external = (flags & kTexExternalFlag) != 0;
    uint32_t running = 0;
    for (uint16_t i = 0; i < count; i++) {
        BTTexInfo tex{};
        tex.locator = reader.ReadUInt32();
        tex.type = reader.ReadUInt16();
        tex.width = reader.ReadUByte();
        tex.height = reader.ReadUByte();
        tex.tlutColors = Banjo::TextureTlutColors(tex.type);
        tex.hasExtraData = (tex.type & 0x8000) != 0;
        // An inline entry's locator is its byte offset in the pixel block.
        tex.dataOffset = external ? 0 : tex.locator;
        tex.dataSize = Banjo::TextureByteSize(tex.type, tex.width, tex.height);

        // A zero height means the animated-texture section sizes the texture: `ASSET_917`'s
        // two 32x0 RGBA32 entries are 8 frames of 32x32 each. The raw block below carries
        // every frame.
        if (tex.dataSize == 0) {
            const char* fmt = Banjo::TextureFormatName(tex.type);
            SPDLOG_DEBUG("[BT64::Model] {}: texture {} is {}x{} {}; sized by the animated-texture section", symbol, i,
                         tex.width, tex.height, fmt != nullptr ? fmt : "an unrecognized format");
        }
        running += tex.dataSize;
        model.mTexInfos.push_back(tex);
    }

    // The declared size covers the payload plus its padding, so it should never be
    // smaller than what the entries add up to.
    if (running > model.mTexDataSize) {
        SPDLOG_WARN("[BT64::Model] {}: textures total 0x{:X} but the header declares 0x{:X}", symbol, running,
                    model.mTexDataSize);
    }

    // db/tex.c copies the textures in from the shared bank when the flag is set, and
    // otherwise the pixels follow the entries.
    const uint32_t available = modelEnd > metaEnd ? modelEnd - metaEnd : 0;
    model.mTexturesExternal = external;
    if (!external && available < running) {
        SPDLOG_WARN("[BT64::Model] {}: textures total 0x{:X} with 0x{:X} bytes after the list and no external flag",
                    symbol, running, available);
    }

    if (!model.mTexturesExternal && running > 0) {
        const uint32_t take = std::min(model.mTexDataSize, available);
        reader.Seek(metaEnd, LUS::SeekOffsetType::Start);
        model.mRawTexData.resize(take);
        for (uint32_t i = 0; i < take; i++) {
            model.mRawTexData[i] = reader.ReadUByte();
        }
        std::vector<uint32_t> starts;
        for (const auto& tex : model.mTexInfos) {
            starts.push_back(tex.dataOffset);
        }
        EmitInlineTextures(symbol, metaEnd, take, model, FindAnimatedTextures(data, modelEnd, starts));
    }
}

/**
 * Reads the geo layout as a command tree (`Banjo::GeoCommand` has the layouts).
 *
 * A command's `next_offset` is the stride to the next sibling and spans the command's
 * children, and a zero closes a sublist rather than the section.
 */
void ReadGeoLayout(const uint8_t* data, uint32_t size, const std::string& symbol, uint32_t geoOffset,
                   uint32_t sectionEnd, BTModelData& model, Claimed& claimed) {
    bool unknown = false;
    model.mGeoOffset = geoOffset;
    model.mGeoCommands = Banjo::WalkGeoLayout(data, size, geoOffset, &unknown);
    if (unknown) {
        SPDLOG_DEBUG("[BT64::Model] {}: geo layout has a command the walk cannot size", symbol);
    }

    // Claims [from, to) when every byte of it is zero, and says whether it did.
    auto claimZero = [&](uint32_t from, uint32_t to) {
        for (uint32_t i = from; i < to; i++) {
            if (data[i] != 0) {
                return false;
            }
        }
        claimed.Add(from, to);
        return true;
    };

    // Each command claims the bytes its fields cover, and the padding after them only
    // where it is zero. Padding that is not zero, and bytes no command reaches, go to the
    // residual.
    for (const auto& cmd : model.mGeoCommands) {
        const uint32_t start = geoOffset + cmd.offset;
        if (start >= sectionEnd) {
            continue;
        }
        const uint32_t fieldsEnd = std::min(start + cmd.fields, sectionEnd);
        const uint32_t padEnd = std::min(start + cmd.size, sectionEnd);

        // The slots past the end of a 0x16 or 0x18 list follow the padding's rule. The
        // game reads none of them; one that is not zero is left to the residual and logged.
        uint32_t at = start;
        for (const auto& [slotsFrom, slotsTo] : cmd.unreadSlots) {
            const uint32_t from = std::min(start + slotsFrom, padEnd);
            const uint32_t to = std::min(start + slotsTo, padEnd);
            claimed.Add(at, std::min(from, fieldsEnd));
            if (!claimZero(from, to)) {
                SPDLOG_WARN("[BT64::Model] {}: geo command {:#x} at {:#x} has a slot past its list's end that is "
                            "not zero",
                            symbol, cmd.opcode, cmd.offset);
            }
            at = to;
        }
        claimed.Add(at, fieldsEnd);
        claimZero(std::max(at, fieldsEnd), padEnd);
    }
}

BTVtxHeader ReadVtxHeader(LUS::BinaryReader& reader) {
    BTVtxHeader h{};
    for (int i = 0; i < 3; i++) {
        h.minCoord[i] = reader.ReadInt16();
    }
    for (int i = 0; i < 3; i++) {
        h.maxCoord[i] = reader.ReadInt16();
    }
    for (int i = 0; i < 3; i++) {
        h.centerCoord[i] = reader.ReadInt16();
    }
    h.localNorm = reader.ReadUInt16();
    h.globalNorm = reader.ReadUInt16();
    const uint16_t word = reader.ReadUInt16();
    h.count = word >> 1;
    h.dirty = word & 1;
    return h;
}

/** A count the decomp declares s16, as a loop bound. */
uint32_t Count(int16_t count) {
    return count > 0 ? static_cast<uint32_t>(count) : 0;
}

void ReadSkeleton(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    model.mHasSkeleton = true;
    model.mTranslationScale = reader.ReadFloat();
    const uint32_t boneCount = Fits(offset + 8, sectionEnd, 16, Count(reader.ReadInt16()));
    reader.ReadUInt16(); // pad
    for (uint32_t i = 0; i < boneCount; i++) {
        BTDbSkeletonBone bone{};
        bone.position[0] = reader.ReadFloat();
        bone.position[1] = reader.ReadFloat();
        bone.position[2] = reader.ReadFloat();
        bone.id = reader.ReadInt16();
        bone.parent = reader.ReadInt16();
        model.mBones.push_back(bone);
    }
}

/**
 * Reads the `CollisionList` at `offset` and returns where it ends, 8-byte aligned.
 *
 * The header is checked: the cells min/max imply number `geo_count`, and the
 * strides are the x and x*y counts. A list that fails that, or does not fit, is left
 * unread and `offset` comes back.
 */
uint32_t ReadCollision(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, const std::string& symbol,
                       BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    BTCollisionList list{};
    for (int i = 0; i < 3; i++) {
        list.min[i] = reader.ReadInt16();
    }
    for (int i = 0; i < 3; i++) {
        list.max[i] = reader.ReadInt16();
    }
    list.strideY = reader.ReadUInt16();
    list.strideZ = reader.ReadUInt16();
    const uint32_t geoCount = reader.ReadUInt16();
    list.cellSize = reader.ReadInt16();
    const uint32_t triCount = reader.ReadUInt16();
    list.unk16 = reader.ReadUInt16();

    const int32_t nx = list.max[0] - list.min[0] + 1;
    const int32_t ny = list.max[1] - list.min[1] + 1;
    const int32_t nz = list.max[2] - list.min[2] + 1;
    const bool checks = nx > 0 && ny > 0 && nz > 0 && static_cast<uint32_t>(nx * ny * nz) == geoCount &&
                        list.strideY == static_cast<uint32_t>(nx) && list.strideZ == static_cast<uint32_t>(nx * ny);
    const uint32_t need = 0x18 + geoCount * 4 + triCount * 12;
    if (!checks || offset + need > sectionEnd) {
        SPDLOG_WARN("[BT64::Model] {}: the collision list at 0x{:X} does not check out; leaving it raw", symbol,
                    offset);
        return offset;
    }

    list.geos.reserve(geoCount);
    for (uint32_t i = 0; i < geoCount; i++) {
        BTCollisionGeo geo{};
        geo.start = reader.ReadUInt16();
        geo.count = reader.ReadUInt16();
        list.geos.push_back(geo);
    }
    list.tris.reserve(triCount);
    for (uint32_t i = 0; i < triCount; i++) {
        BTCollisionTri tri{};
        tri.vertex[0] = reader.ReadUInt16();
        tri.vertex[1] = reader.ReadUInt16();
        tri.vertex[2] = reader.ReadUInt16();
        tri.unk6 = reader.ReadInt16();
        tri.flags = reader.ReadUInt32();
        list.tris.push_back(tri);
    }
    model.mCollision = std::move(list);
    model.mHasCollision = true;
    return offset + ((need + 7u) & ~7u);
}

void ReadVolumes(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    model.mHasVolumes = true;
    const uint32_t boxCount = Count(reader.ReadInt16());
    const uint32_t cylinderCount = Count(reader.ReadInt16());
    const uint32_t sphereCount = Count(reader.ReadInt16());
    model.mVolumeUnk6 = reader.ReadInt16();

    const uint32_t boxes = Fits(offset + 8, sectionEnd, 24, boxCount);
    const uint32_t cylinders = Fits(offset + 8 + boxes * 24, sectionEnd, 16, cylinderCount);
    const uint32_t spheres = Fits(offset + 8 + boxes * 24 + cylinders * 16, sectionEnd, 12, sphereCount);

    for (uint32_t i = 0; i < boxes; i++) {
        BTVolumeBox e{};
        for (int k = 0; k < 3; k++) {
            e.min[k] = reader.ReadInt16();
        }
        for (int k = 0; k < 3; k++) {
            e.max[k] = reader.ReadInt16();
        }
        for (int k = 0; k < 3; k++) {
            e.position[k] = reader.ReadInt16();
        }
        for (int k = 0; k < 3; k++) {
            e.rotation[k] = reader.ReadUByte();
        }
        e.id = reader.ReadUByte();
        e.bone = static_cast<int8_t>(reader.ReadUByte());
        e.pad = reader.ReadUByte();
        model.mVolumeBoxes.push_back(e);
    }
    for (uint32_t i = 0; i < cylinders; i++) {
        BTVolumeCylinder e{};
        e.radius = reader.ReadInt16();
        e.height = reader.ReadInt16();
        for (int k = 0; k < 3; k++) {
            e.position[k] = reader.ReadInt16();
        }
        for (int k = 0; k < 3; k++) {
            e.rotation[k] = reader.ReadUByte();
        }
        e.id = reader.ReadUByte();
        e.bone = static_cast<int8_t>(reader.ReadUByte());
        e.pad = reader.ReadUByte();
        model.mVolumeCylinders.push_back(e);
    }
    for (uint32_t i = 0; i < spheres; i++) {
        BTVolumeSphere e{};
        e.radius = reader.ReadInt16();
        for (int k = 0; k < 3; k++) {
            e.position[k] = reader.ReadInt16();
        }
        e.id = reader.ReadUByte();
        e.bone = static_cast<int8_t>(reader.ReadUByte());
        e.pad[0] = reader.ReadUByte();
        e.pad[1] = reader.ReadUByte();
        model.mVolumeSpheres.push_back(e);
    }
}

void ReadZone(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    model.mHasZone = true;
    const uint32_t count = Fits(offset + 2, sectionEnd, 14, reader.ReadUByte());
    reader.ReadUByte(); // pad
    for (uint32_t i = 0; i < count; i++) {
        BTDbZoneBox e{};
        for (int k = 0; k < 3; k++) {
            e.min[k] = reader.ReadInt16();
        }
        for (int k = 0; k < 3; k++) {
            e.max[k] = reader.ReadInt16();
        }
        e.inside = reader.ReadUByte();
        e.pad = reader.ReadUByte();
        model.mZoneBoxes.push_back(e);
    }
}

/**
 * The light grid at header 0x30. Returns false if the header fails the collision list's
 * check or the arrays do not fit, either of which means this is not that section.
 */
bool ReadLightGroup(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, BTDbLightGroup& out) {
    if (offset + 0x18 > sectionEnd) {
        return false;
    }
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    out.offset = offset;
    for (int i = 0; i < 3; i++) {
        out.origin[i] = reader.ReadInt16();
    }
    for (int i = 0; i < 3; i++) {
        out.max[i] = reader.ReadInt16();
    }
    out.strideY = reader.ReadUInt16();
    out.strideZ = reader.ReadUInt16();
    out.cellCount = reader.ReadUInt16();
    out.cellSize = reader.ReadInt16();
    const uint32_t vertexCount = reader.ReadUInt32();

    // The same check the collision list's header passes: the cells the bounds imply
    // have to be the strides and the total.
    const int32_t nx = out.max[0] - out.origin[0] + 1;
    const int32_t ny = out.max[1] - out.origin[1] + 1;
    const int32_t nz = out.max[2] - out.origin[2] + 1;
    if (nx < 1 || ny < 1 || nz < 1 || out.strideY != nx || out.strideZ != nx * ny ||
        out.cellCount != nx * ny * nz) {
        return false;
    }
    if (offset + 0x18 + out.cellCount * 4 + vertexCount * 2 > sectionEnd) {
        return false;
    }

    out.cells.reserve(out.cellCount);
    uint32_t run = 0;
    for (uint16_t i = 0; i < out.cellCount; i++) {
        BTDbLightGroupCell cell{};
        cell.firstIndex = reader.ReadUInt16();
        cell.count = reader.ReadUInt16();
        // The runs are contiguous and in order; if they aren't, the layout is wrong.
        if (cell.firstIndex != run) {
            return false;
        }
        run += cell.count;
        out.cells.push_back(cell);
    }
    if (run != vertexCount) {
        return false;
    }

    out.vertexIndices.reserve(vertexCount);
    for (uint32_t i = 0; i < vertexCount; i++) {
        out.vertexIndices.push_back(reader.ReadInt16());
    }
    return true;
}

void ReadIds(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    const uint32_t count = Count(reader.ReadInt16());
    for (uint32_t i = 0; i < count; i++) {
        if (reader.GetBaseAddress() + 4 > sectionEnd) {
            break;
        }
        BTDbIdEntry entry{};
        entry.id = reader.ReadInt16();
        const uint32_t valueCount = Count(reader.ReadInt16());
        if (reader.GetBaseAddress() + valueCount * 2 > sectionEnd) {
            break;
        }
        for (uint32_t j = 0; j < valueCount; j++) {
            entry.values.push_back(reader.ReadInt16());
        }
        model.mIdEntries.push_back(entry);
    }
}

void ReadAnimTextures(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, uint32_t fileOffset,
                      uint32_t texDataStart, BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    const uint32_t slots = std::min<uint32_t>(kAnimTextureSlots, (sectionEnd - offset) / 8);
    for (uint32_t i = 0; i < slots; i++) {
        BTAnimTexture t{};
        t.frameSize = reader.ReadUInt16();
        t.frameCount = reader.ReadUInt16();
        t.frameRate = reader.ReadFloat();
        // Frame 0 of an animated texture is addressed through its slot's segment.
        if (t.frameSize != 0) {
            Companion::Instance->SetCompressedSegment(15 - i, fileOffset, texDataStart);
        }
        model.mAnimTextures.push_back(t);
    }
}

std::vector<BTVtxNormal> ReadNormals(LUS::BinaryReader& reader, uint32_t count) {
    std::vector<BTVtxNormal> normals(count);
    for (auto& n : normals) {
        n.x = reader.ReadInt8();
        n.y = reader.ReadInt8();
        n.z = reader.ReadInt8();
        n.pad = reader.ReadUByte();
    }
    return normals;
}

// `DbAnim`: hasNormals and an entry count, then per entry a point count and a normal
// count, the points' coordinate triples, the normals when the section has them, and
// groups of vertex indices. -1 closes a group and -2 closes the entry; the section as a
// whole is padded to 8 bytes.
void ReadDbAnim(LUS::BinaryReader& reader, uint32_t offset, uint32_t sectionEnd, const std::string& symbol,
                BTModelData& model) {
    reader.Seek(offset, LUS::SeekOffsetType::Start);
    model.mHasDbAnim = true;
    model.mDbAnim.hasNormals = reader.ReadInt16();
    const uint32_t entryCount = Count(reader.ReadInt16());

    const auto remaining = [&]() -> uint32_t {
        const uint32_t at = reader.GetBaseAddress();
        return at < sectionEnd ? sectionEnd - at : 0;
    };

    for (uint32_t i = 0; i < entryCount; i++) {
        if (remaining() < 6) {
            SPDLOG_WARN("[BT64::Model] {}: DbAnim entry {} of {} runs past the section", symbol, i + 1, entryCount);
            break;
        }
        BTDbAnimEntry entry{};
        entry.unk0 = reader.ReadInt16();
        const int16_t pointCount = reader.ReadInt16();
        entry.normalCount = reader.ReadInt16();
        const uint32_t points = Fits(reader.GetBaseAddress(), sectionEnd, 6, Count(pointCount));

        entry.points.reserve(points * 3);
        for (uint32_t k = 0; k < points * 3; k++) {
            entry.points.push_back(reader.ReadInt16());
        }

        if (model.mDbAnim.hasNormals != 0) {
            entry.normals =
                ReadNormals(reader, Fits(reader.GetBaseAddress(), sectionEnd, 4, Count(entry.normalCount)));
        }

        std::vector<int16_t> group;
        bool closed = false;
        while (remaining() >= 2) {
            const int16_t v = reader.ReadInt16();
            if (v == -2) {
                closed = true;
                break;
            }
            if (v == -1) {
                entry.indexGroups.push_back(std::move(group));
                group.clear();
                continue;
            }
            group.push_back(v);
        }
        if (!group.empty()) {
            entry.indexGroups.push_back(std::move(group));
        }
        if (model.mDbAnim.hasNormals != 0) {
            size_t indices = 0;
            for (const auto& g : entry.indexGroups) {
                indices += g.size();
            }
            if (indices != entry.normals.size()) {
                SPDLOG_WARN("[BT64::Model] {}: DbAnim entry {} has {} normals for {} vertex indices", symbol, i + 1,
                            entry.normals.size(), indices);
            }
        }
        model.mDbAnim.entries.push_back(std::move(entry));
        if (!closed) {
            SPDLOG_WARN("[BT64::Model] {}: DbAnim entry {} ended without its terminator", symbol, i + 1);
            break;
        }
    }
}

/**
 * Reads the `DbVpl` at `p`, which may run to `end`, and returns where it stops, or `p`
 * when the bytes there do not check out as one.
 *
 * The header passes the collision list's check. The table of entry offsets
 * follows the 48-byte header, the blocks follow the table, and the first entry starts
 * where the blocks end. Each entry runs to the next one's offset and the last to `end`.
 */
uint32_t ReadVpl(const uint8_t* data, uint32_t p, uint32_t end, BTDbVpl& vpl) {
    if (p + kVplHeaderSize > end) {
        return p;
    }

    auto beU16 = [&](uint32_t o) { return static_cast<uint16_t>((data[o] << 8) | data[o + 1]); };
    auto beS16 = [&](uint32_t o) { return static_cast<int16_t>(beU16(o)); };
    auto beU32 = [&](uint32_t o) {
        return (static_cast<uint32_t>(data[o]) << 24) | (static_cast<uint32_t>(data[o + 1]) << 16) |
               (static_cast<uint32_t>(data[o + 2]) << 8) | static_cast<uint32_t>(data[o + 3]);
    };

    vpl.offset = p;
    for (int i = 0; i < 3; i++) {
        vpl.min[i] = beS16(p + i * 2);
        vpl.max[i] = beS16(p + 6 + i * 2);
    }
    vpl.yStride = beU16(p + 0x0C);
    vpl.zStride = beU16(p + 0x0E);
    vpl.cellCount = beU16(p + 0x10);
    vpl.cellSize = beU16(p + 0x12);

    const int32_t nx = vpl.max[0] - vpl.min[0] + 1;
    const int32_t ny = vpl.max[1] - vpl.min[1] + 1;
    const int32_t nz = vpl.max[2] - vpl.min[2] + 1;
    if (nx <= 0 || ny <= 0 || nz <= 0 || static_cast<uint32_t>(nx * ny * nz) != vpl.cellCount ||
        vpl.yStride != static_cast<uint32_t>(nx) || vpl.zStride != static_cast<uint32_t>(nx * ny)) {
        return p;
    }

    const uint32_t blockCount = beU32(p + 0x14);
    vpl.scale = std::bit_cast<float>(beU32(p + 0x18));
    vpl.blockOffset = beU32(p + 0x1C);
    vpl.indexTotal = beU16(p + 0x20);
    vpl.maxCellCount = beU16(p + 0x22);
    vpl.unk24 = beU32(p + 0x24);
    vpl.unk28 = beU32(p + 0x28);
    vpl.count = beU32(p + 0x2C);
    // One with no entries does nothing in the game (vp/module.c returns before reading
    // further), and only its header is read here.
    if (vpl.count == 0 && blockCount == 0) {
        return p + kVplHeaderSize;
    }
    if (vpl.count == 0 || vpl.count > kMaxVplEntries || vpl.blockOffset != kVplHeaderSize + vpl.count * 4) {
        return p;
    }
    vpl.offsets.reserve(vpl.count);
    for (uint32_t i = 0; i < vpl.count; i++) {
        vpl.offsets.push_back(beU32(p + kVplHeaderSize + i * 4));
    }

    if (blockCount == 0 || vpl.offsets[0] != vpl.blockOffset + blockCount * kVplBlockSize ||
        p + vpl.offsets[0] > end) {
        return p;
    }
    for (uint32_t i = 1; i < vpl.count; i++) {
        if (vpl.offsets[i] < vpl.offsets[i - 1] || p + vpl.offsets[i] > end) {
            return p;
        }
    }

    vpl.blocks.reserve(blockCount);
    for (uint32_t i = 0; i < blockCount; i++) {
        const uint32_t q = p + vpl.blockOffset + i * kVplBlockSize;
        BTDbVplBlock block{};
        block.firstIndex = beS16(q);
        block.count = data[q + 2];
        block.unk3 = data[q + 3];
        for (int k = 0; k < 3; k++) {
            block.minCoord[k] = beS16(q + 4 + k * 2);
            block.maxCoord[k] = beS16(q + 10 + k * 2);
        }
        block.cellIndex = beU32(q + 16);
        vpl.blocks.push_back(block);
    }

    // An entry opens with a 20-byte header and one range per block. The ranges chain by
    // their lengths from 0, and `liveRunCount` is how many of them have a length.
    for (uint32_t i = 0; i < vpl.count; i++) {
        const uint32_t from = p + vpl.offsets[i];
        const uint32_t to = (i + 1 < vpl.count) ? p + vpl.offsets[i + 1] : end;

        BTDbVplEntry entry{};
        uint32_t body = from;
        if (from + 0x14 + blockCount * 4u <= to) {
            entry.hasHeader = true;
            entry.id = static_cast<int32_t>(beU32(from));
            entry.liveRunCount = beU16(from + 4);
            entry.itemTotal = beU16(from + 6);
            for (int k = 0; k < 3; k++) {
                entry.lo[k] = beS16(from + 8 + k * 2);
                entry.hi[k] = beS16(from + 14 + k * 2);
            }
            entry.ranges.reserve(blockCount);
            uint32_t chain = 0;
            uint32_t live = 0;
            for (uint32_t k = 0; k < blockCount; k++) {
                const uint32_t q = from + 0x14 + k * 4;
                const uint16_t rangeOffset = beU16(q);
                const uint16_t rangeLength = beU16(q + 2);
                if (rangeOffset != chain) {
                    entry.hasHeader = false; // no ROM instance breaks the chain
                    break;
                }
                chain = rangeOffset + rangeLength;
                live += rangeLength ? 1 : 0;
                entry.ranges.emplace_back(rangeOffset, rangeLength);
            }
            const uint32_t dataStart = from + 0x14 + blockCount * 4u;
            if (entry.hasHeader && dataStart + chain <= to && live == entry.liveRunCount) {
                body = dataStart + chain;
                entry.pairs.assign(data + dataStart, data + body);
                entry.tail.assign(data + body, data + to);
            } else {
                entry.hasHeader = false;
                entry.ranges.clear();
            }
        }
        if (!entry.hasHeader) {
            entry.tail.assign(data + from, data + to);
        }
        vpl.entries.push_back(std::move(entry));
    }
    return end;
}

void WriteNormals(LUS::BinaryWriter& writer, const std::vector<BTVtxNormal>& normals) {
    writer.Write(static_cast<uint32_t>(normals.size()));
    for (const auto& n : normals) {
        writer.Write(n.x);
        writer.Write(n.y);
        writer.Write(n.z);
        writer.Write(n.pad);
    }
}

} // namespace

ExportResult BTModelCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                         YAML::Node& node, std::string* replacement) {
    const auto model = std::static_pointer_cast<BTModelData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    write << "// " << symbol << ": geoType 0x" << std::hex << model->mSections.geoType << std::dec << ", "
          << model->mTexInfos.size() << " textures" << (model->mTexturesExternal ? " (external)" : "") << ", "
          << model->mDLCount << " gfx commands, " << model->mVtxCount << " vertices, "
          << model->mGeoCommands.size() << " geo commands\n\n";

    return offset;
}

ExportResult BTModelBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto model = std::static_pointer_cast<BTModelData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTModel, 0);

    const auto& s = model->mSections;
    writer.Write(s.geoLayout);
    writer.Write(static_cast<uint32_t>(s.textureSetup));
    writer.Write(static_cast<uint32_t>(s.geoType));
    writer.Write(s.displayList);
    writer.Write(s.vertexSetup);
    writer.Write(s.unkHitbox);
    writer.Write(s.animationSetup);
    writer.Write(s.collisionSetup);
    writer.Write(s.unk20);
    writer.Write(s.effectsSetup);
    writer.Write(s.unk28);
    writer.Write(s.animatedTexture);
    writer.Write(s.section30); // one offset, not Kazooie's two counts

    // The rest of Tooie's 0x50 header.
    writer.Write(s.section34);
    writer.Write(s.section38);
    writer.Write(s.section3C);
    writer.Write(s.section40);
    writer.Write(static_cast<uint32_t>(s.tooieTriCount));
    writer.Write(static_cast<uint32_t>(s.tooieVtxCount));
    writer.Write(s.unk48);
    writer.Write(s.unk4C);
    writer.Write(model->mSize);

    // Vertex header + count
    writer.Write(static_cast<uint32_t>(model->mHasVtx ? 1 : 0));
    for (int i = 0; i < 3; i++) {
        writer.Write(model->mVtxHeader.minCoord[i]);
    }
    for (int i = 0; i < 3; i++) {
        writer.Write(model->mVtxHeader.maxCoord[i]);
    }
    for (int i = 0; i < 3; i++) {
        writer.Write(model->mVtxHeader.centerCoord[i]);
    }
    writer.Write(model->mVtxHeader.localNorm);
    writer.Write(model->mVtxHeader.globalNorm);
    writer.Write(model->mVtxHeader.count);
    writer.Write(model->mVtxHeader.dirty);

    WriteNormals(writer, model->mVtxNormals);

    // Display list
    writer.Write(model->mDLCount);
    writer.Write(model->mDLUnk);
    writer.Write(model->mGfxSubListCount);
    writer.Write(static_cast<uint32_t>(model->mRawDLWords.size()));
    for (const uint32_t w : model->mRawDLWords) {
        writer.Write(w);
    }

    // Texture list
    writer.Write(model->mTexDataSize);
    writer.Write(static_cast<uint32_t>(model->mTexturesExternal ? 1 : 0));
    writer.Write(static_cast<uint32_t>(model->mTexInfos.size()));
    for (const auto& tex : model->mTexInfos) {
        writer.Write(tex.locator);
        writer.Write(static_cast<uint32_t>(tex.type));
        writer.Write(static_cast<uint32_t>(tex.hasExtraData ? 1 : 0));
        writer.Write(static_cast<uint32_t>(tex.width));
        writer.Write(static_cast<uint32_t>(tex.height));
        writer.Write(static_cast<uint32_t>(tex.tlutColors));
        writer.Write(tex.dataOffset);
        writer.Write(tex.dataSize);
    }
    writer.Write(static_cast<uint32_t>(model->mRawTexData.size()));
    if (!model->mRawTexData.empty()) {
        writer.Write(reinterpret_cast<char*>(model->mRawTexData.data()), model->mRawTexData.size());
    }

    // Geo layout: the command tree, each command carrying its decoded body.
    //
    // `size` and `fields` are not written, since they follow from the opcode and the
    // body's counts. Each body is written at its file widths and in its file order.
    writer.Write(model->mGeoOffset);
    writer.Write(static_cast<uint32_t>(model->mGeoCommands.size()));
    for (const auto& cmd : model->mGeoCommands) {
        writer.Write(cmd.offset);
        writer.Write(cmd.opcode);
        writer.Write(cmd.nextOffset);

        auto writeBody = [&](const std::vector<uint8_t>& b) {
            if (!b.empty()) {
                writer.Write(reinterpret_cast<char*>(const_cast<uint8_t*>(b.data())), b.size());
            }
        };

        switch (cmd.opcode) {
            case 0x00: // UNK0
                writer.Write(static_cast<int16_t>(cmd.branchOffset));
                writer.Write(cmd.doPitchRotate);
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.position[i]);
                }
                break;
            case 0x01: // SORT
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.point1[i]);
                }
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.point2[i]);
                }
                writer.Write(static_cast<int8_t>(cmd.animMtxId));
                writer.Write(cmd.flags);
                writer.Write(static_cast<int16_t>(cmd.branchOffset1));
                writer.Write(cmd.branchOffset2);
                break;
            case 0x02: // BONE
                writer.Write(static_cast<uint8_t>(cmd.branchOffset));
                writer.Write(static_cast<int8_t>(cmd.animMtxId));
                writer.Write(cmd.unkBoneInfo);
                break;
            case 0x03: // LOADDL
                writer.Write(cmd.gfxIndex[0]);
                writer.Write(cmd.triCount);
                break;
            case 0x08: // LOD
                writer.Write(cmd.maxDistance);
                writer.Write(cmd.minDistance);
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.position[i]);
                }
                writer.Write(cmd.branchOffset);
                break;
            case 0x0A: // REFPOINT
                writer.Write(cmd.index);
                writer.Write(cmd.animMtxId);
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.point[i]);
                }
                break;
            case 0x0C: // SELECTOR: the file's count, then that many offsets
                writer.Write(cmd.branchOffsetCount);
                writer.Write(cmd.index);
                for (const int32_t branchOffset : cmd.branchOffsets) {
                    writer.Write(branchOffset);
                }
                break;
            case 0x0D: // DRAWDIST
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.min[i]);
                }
                for (int i = 0; i < 3; i++) {
                    writer.Write(cmd.max[i]);
                }
                writer.Write(static_cast<int16_t>(cmd.branchOffset));
                writer.Write(cmd.unk16);
                break;
            case 0x0F: // CAMERA: `count` ids follow `unkC`, one byte each
                writer.Write(static_cast<int16_t>(cmd.branchOffset));
                writer.Write(cmd.count);
                writer.Write(cmd.flags);
                writer.Write(cmd.unkC);
                writeBody(cmd.idList);
                break;
            case 0x10: // TEXWRAP
                writer.Write(cmd.mode);
                break;
            case 0x11:
                writer.Write(cmd.gfxIndex[0]);
                writer.Write(cmd.firstVertex);
                writer.Write(cmd.vertexCount);
                writer.Write(cmd.unk6);
                break;
            // 0x16 and 0x18 write the list their handlers walk: a count, then that many
            // slots. The zero that ends the list in the file is not written.
            case 0x16:
                writer.Write(static_cast<uint32_t>(cmd.gfxIndex.size()));
                for (const int16_t gfxIndex : cmd.gfxIndex) {
                    writer.Write(gfxIndex);
                }
                break;
            case 0x18:
                writer.Write(static_cast<uint32_t>(cmd.gfxIndex.size()));
                for (const int16_t gfxIndex : cmd.gfxIndex) {
                    writer.Write(gfxIndex);
                }
                for (size_t i = 0; i < cmd.gfxIndex.size(); i++) {
                    writer.Write(cmd.lastLoadCount[i]);
                }
                for (size_t i = 0; i < cmd.gfxIndex.size(); i++) {
                    writer.Write(cmd.firstLoadCount[i]);
                }
                writer.Write(cmd.firstVertex);
                writer.Write(cmd.unk26);
                break;
            // Opcodes no model uses: the body and its length, not split into fields.
            default:
                writer.Write(static_cast<uint32_t>(cmd.body.size()));
                writeBody(cmd.body);
                break;
        }
    }

    // Skeleton
    writer.Write(static_cast<uint32_t>(model->mHasSkeleton ? 1 : 0));
    writer.Write(model->mTranslationScale);
    writer.Write(static_cast<uint32_t>(model->mBones.size()));
    for (const auto& b : model->mBones) {
        writer.Write(b.position[0]);
        writer.Write(b.position[1]);
        writer.Write(b.position[2]);
        writer.Write(b.id);
        writer.Write(b.parent);
    }

    // Collision
    writer.Write(static_cast<uint32_t>(model->mHasCollision ? 1 : 0));
    const auto& collision = model->mCollision;
    for (int i = 0; i < 3; i++) {
        writer.Write(collision.min[i]);
    }
    for (int i = 0; i < 3; i++) {
        writer.Write(collision.max[i]);
    }
    writer.Write(collision.strideY);
    writer.Write(collision.strideZ);
    writer.Write(collision.cellSize);
    writer.Write(collision.unk16);
    writer.Write(static_cast<uint32_t>(collision.geos.size()));
    for (const auto& g : collision.geos) {
        writer.Write(g.start);
        writer.Write(g.count);
    }
    writer.Write(static_cast<uint32_t>(collision.tris.size()));
    for (const auto& t : collision.tris) {
        writer.Write(t.vertex[0]);
        writer.Write(t.vertex[1]);
        writer.Write(t.vertex[2]);
        writer.Write(t.unk6);
        writer.Write(t.flags);
    }

    // Volumes
    writer.Write(static_cast<uint32_t>(model->mHasVolumes ? 1 : 0));
    writer.Write(model->mVolumeUnk6);
    writer.Write(static_cast<uint32_t>(model->mVolumeBoxes.size()));
    for (const auto& e : model->mVolumeBoxes) {
        for (int k = 0; k < 3; k++) {
            writer.Write(e.min[k]);
        }
        for (int k = 0; k < 3; k++) {
            writer.Write(e.max[k]);
        }
        for (int k = 0; k < 3; k++) {
            writer.Write(e.position[k]);
        }
        for (int k = 0; k < 3; k++) {
            writer.Write(e.rotation[k]);
        }
        writer.Write(e.id);
        writer.Write(static_cast<uint8_t>(e.bone));
    }
    writer.Write(static_cast<uint32_t>(model->mVolumeCylinders.size()));
    for (const auto& e : model->mVolumeCylinders) {
        writer.Write(e.radius);
        writer.Write(e.height);
        for (int k = 0; k < 3; k++) {
            writer.Write(e.position[k]);
        }
        for (int k = 0; k < 3; k++) {
            writer.Write(e.rotation[k]);
        }
        writer.Write(e.id);
        writer.Write(static_cast<uint8_t>(e.bone));
    }
    writer.Write(static_cast<uint32_t>(model->mVolumeSpheres.size()));
    for (const auto& e : model->mVolumeSpheres) {
        writer.Write(e.radius);
        for (int k = 0; k < 3; k++) {
            writer.Write(e.position[k]);
        }
        writer.Write(e.id);
        writer.Write(static_cast<uint8_t>(e.bone));
    }

    // Zone boxes
    writer.Write(static_cast<uint32_t>(model->mHasZone ? 1 : 0));
    writer.Write(static_cast<uint32_t>(model->mZoneBoxes.size()));
    for (const auto& e : model->mZoneBoxes) {
        for (int k = 0; k < 3; k++) {
            writer.Write(e.min[k]);
        }
        for (int k = 0; k < 3; k++) {
            writer.Write(e.max[k]);
        }
        writer.Write(e.inside);
    }

    // Id entries
    writer.Write(static_cast<uint32_t>(model->mIdEntries.size()));
    for (const auto& e : model->mIdEntries) {
        writer.Write(e.id);
        writer.Write(static_cast<uint32_t>(e.values.size()));
        for (const int16_t v : e.values) {
            writer.Write(v);
        }
    }

    // DbAnim
    writer.Write(static_cast<uint32_t>(model->mHasDbAnim ? 1 : 0));
    writer.Write(model->mDbAnim.hasNormals);
    writer.Write(static_cast<uint32_t>(model->mDbAnim.entries.size()));
    for (const auto& e : model->mDbAnim.entries) {
        writer.Write(e.unk0);
        writer.Write(e.normalCount);
        writer.Write(static_cast<uint32_t>(e.points.size()));
        for (const int16_t v : e.points) {
            writer.Write(v);
        }
        WriteNormals(writer, e.normals);
        writer.Write(static_cast<uint32_t>(e.indexGroups.size()));
        for (const auto& g : e.indexGroups) {
            writer.Write(static_cast<uint32_t>(g.size()));
            for (const int16_t v : g) {
                writer.Write(v);
            }
        }
    }

    // Animated textures
    writer.Write(static_cast<uint32_t>(model->mAnimTextures.size()));
    for (const auto& t : model->mAnimTextures) {
        writer.Write(t.frameSize);
        writer.Write(t.frameCount);
        writer.Write(t.frameRate);
    }

    // DbMorph: entries of targets, each target's deltas and the group of vertex indices
    // each one moves. `parsed == 0` is for a section that fails the grammar, which
    // ships as its first four words and its bytes.
    writer.Write(static_cast<uint32_t>(model->mHasMorph ? 1 : 0));
    writer.Write(model->mMorph.offset);
    writer.Write(static_cast<uint32_t>(model->mMorph.parsed ? 1 : 0));
    if (model->mMorph.parsed) {
        const auto& morph = model->mMorph;
        writer.Write(static_cast<int32_t>(morph.unk2));
        writer.Write(static_cast<uint32_t>(morph.entries.size()));
        for (const auto& entry : morph.entries) {
            writer.Write(static_cast<int32_t>(entry.bone));
            writer.Write(static_cast<uint32_t>(entry.id));
            writer.Write(static_cast<int32_t>(entry.vtxStart));
            writer.Write(static_cast<int32_t>(entry.vtxCount));
            writer.Write(entry.size);
            writer.Write(static_cast<uint32_t>(entry.targets.size()));
            for (const auto& target : entry.targets) {
                writer.Write(static_cast<uint32_t>(target.vtx.size()));
                for (const auto& v : target.vtx) {
                    for (int k = 0; k < 3; k++) {
                        writer.Write(v.ob[k]);
                    }
                    writer.Write(v.flag);
                    writer.Write(v.tc[0]);
                    writer.Write(v.tc[1]);
                    for (int k = 0; k < 4; k++) {
                        writer.Write(v.cn[k]);
                    }
                }
                for (const auto& group : target.groups) {
                    writer.Write(static_cast<uint32_t>(group.size()));
                    for (const uint16_t v : group) {
                        writer.Write(v);
                    }
                }
            }
        }
    } else {
        for (const uint32_t w : model->mMorph.header) {
            writer.Write(w);
        }
        writer.Write(static_cast<uint32_t>(model->mMorph.data.size()));
        if (!model->mMorph.data.empty()) {
            writer.Write(reinterpret_cast<char*>(model->mMorph.data.data()), model->mMorph.data.size());
        }
    }

    // DbShift: entries of three float pairs, a vertex range, and a float pair per vertex.
    writer.Write(static_cast<uint32_t>(model->mHasShift ? 1 : 0));
    writer.Write(model->mShift.offset);
    writer.Write(static_cast<uint32_t>(model->mShift.entries.size()));
    for (const auto& ent : model->mShift.entries) {
        for (int k = 0; k < 2; k++) {
            writer.Write(ent.unk0[k]);
        }
        for (int k = 0; k < 2; k++) {
            writer.Write(ent.unk8[k]);
        }
        for (int k = 0; k < 2; k++) {
            writer.Write(ent.unk10[k]);
        }
        writer.Write(ent.vtxIndex);
        writer.Write(ent.count);
        for (const float v : ent.points) {
            writer.Write(v);
        }
    }

    // The light grid: cells, each with a run of vertex indices.
    writer.Write(static_cast<uint32_t>(model->mHasLightGroup ? 1 : 0));
    writer.Write(model->mLightGroup.offset);
    for (int i = 0; i < 3; i++) {
        writer.Write(model->mLightGroup.origin[i]);
    }
    for (int i = 0; i < 3; i++) {
        writer.Write(model->mLightGroup.max[i]);
    }
    writer.Write(model->mLightGroup.strideY);
    writer.Write(model->mLightGroup.strideZ);
    writer.Write(model->mLightGroup.cellSize);
    writer.Write(static_cast<uint32_t>(model->mLightGroup.cells.size()));
    for (const auto& cell : model->mLightGroup.cells) {
        writer.Write(cell.firstIndex);
        writer.Write(cell.count);
    }
    writer.Write(static_cast<uint32_t>(model->mLightGroup.vertexIndices.size()));
    for (const int16_t index : model->mLightGroup.vertexIndices) {
        writer.Write(index);
    }

    // DbVpl: the header, the entry offsets, the entries, then the blocks.
    writer.Write(static_cast<uint32_t>(model->mHasVpl ? 1 : 0));
    if (model->mHasVpl) {
        // Non-const: BinaryWriter's raw-bytes overload takes char*, and a const pointer
        // silently picks a different one that writes a word instead of the payload.
        auto& vpl = model->mVpl;
        writer.Write(vpl.offset);
        for (int i = 0; i < 3; i++) {
            writer.Write(vpl.min[i]);
        }
        for (int i = 0; i < 3; i++) {
            writer.Write(vpl.max[i]);
        }
        writer.Write(vpl.yStride);
        writer.Write(vpl.zStride);
        writer.Write(vpl.cellCount);
        writer.Write(vpl.cellSize);
        writer.Write(vpl.scale);
        writer.Write(vpl.blockOffset);
        writer.Write(static_cast<uint32_t>(vpl.indexTotal));
        writer.Write(static_cast<uint32_t>(vpl.maxCellCount));
        writer.Write(vpl.unk24);
        writer.Write(vpl.unk28);
        writer.Write(vpl.count);
        for (const uint32_t entryOffset : vpl.offsets) {
            writer.Write(entryOffset);
        }
        for (auto& entry : vpl.entries) {
            writer.Write(static_cast<uint32_t>(entry.hasHeader ? 1 : 0));
            writer.Write(entry.id);
            writer.Write(static_cast<uint32_t>(entry.liveRunCount));
            writer.Write(static_cast<uint32_t>(entry.itemTotal));
            for (int k = 0; k < 3; k++) {
                writer.Write(entry.lo[k]);
            }
            for (int k = 0; k < 3; k++) {
                writer.Write(entry.hi[k]);
            }
            writer.Write(static_cast<uint32_t>(entry.ranges.size()));
            for (const auto& [rangeOffset, rangeLength] : entry.ranges) {
                writer.Write(rangeOffset);
                writer.Write(rangeLength);
            }
            writer.Write(static_cast<uint32_t>(entry.pairs.size()));
            if (!entry.pairs.empty()) {
                writer.Write(reinterpret_cast<char*>(entry.pairs.data()), entry.pairs.size());
            }
            writer.Write(static_cast<uint32_t>(entry.tail.size()));
            if (!entry.tail.empty()) {
                writer.Write(reinterpret_cast<char*>(entry.tail.data()), entry.tail.size());
            }
        }
        writer.Write(static_cast<uint32_t>(vpl.blocks.size()));
        for (const auto& block : vpl.blocks) {
            writer.Write(block.firstIndex);
            writer.Write(block.count);
            writer.Write(block.unk3);
            for (int k = 0; k < 3; k++) {
                writer.Write(block.minCoord[k]);
            }
            for (int k = 0; k < 3; k++) {
                writer.Write(block.maxCoord[k]);
            }
            writer.Write(block.cellIndex);
        }
    }

    // Whatever no section claimed, kept at the offset it was found at.
    writer.Write(static_cast<uint32_t>(model->mResidual.size()));
    for (auto& [offset, bytes] : model->mResidual) {
        writer.Write(offset);
        writer.Write(static_cast<uint32_t>(bytes.size()));
        if (!bytes.empty()) {
            writer.Write(reinterpret_cast<char*>(bytes.data()), bytes.size());
        }
    }

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTModelFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);
    LUS::BinaryReader reader(segment.data, segment.size);
    reader.SetEndianness(Torch::Endianness::Big);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    const auto modelOffset = GetSafeNode<uint32_t>(node, "offset"); // 0 for a sub-file asset
    const auto fileOffset = Companion::Instance->GetCurrentVRAM().value().offset;
    const uint32_t modelEnd = static_cast<uint32_t>(segment.size);

    auto model = std::make_shared<BTModelData>();
    model->mSize = modelEnd;
    if (!Banjo::ReadModelSections(reader, model->mSections, Banjo::kTooieModelHeaderSize)) {
        SPDLOG_ERROR("[BT64::Model] {}: bad model magic", symbol);
        return std::nullopt;
    }
    const auto& s = model->mSections;

    // Everything the parse consumes is recorded here, and the rest goes to the residual.
    // Tooie's header runs to 0x50; Kazooie's stops at 0x38.
    Claimed claimed;
    claimed.Add(0, Banjo::kTooieModelHeaderSize);

    if (s.textureSetup != 0 && s.textureSetup + kTexHeaderSize <= modelEnd) {
        ReadTextureSection(segment.data, reader, symbol, s.textureSetup, modelEnd, fileOffset, *model);
        claimed.Add(s.textureSetup, reader.GetBaseAddress());
    }

    if (s.vertexSetup != 0 && s.vertexSetup + Banjo::kVtxHeaderSize <= modelEnd) {
        reader.Seek(s.vertexSetup, LUS::SeekOffsetType::Start);
        model->mHasVtx = true;
        model->mVtxHeader = ReadVtxHeader(reader);
        Companion::Instance->SetCompressedSegment(Banjo::kVtxSegment, fileOffset,
                                                  s.vertexSetup + Banjo::kVtxHeaderSize);

        // The game takes the vertex count from `VertexList`. The header's copy at
        // 0x46 agrees on every model in the ROM.
        const uint32_t vtxStart = s.vertexSetup + Banjo::kVtxHeaderSize;
        model->mVtxCount = model->mVtxHeader.count;
        if (model->mVtxCount != s.tooieVtxCount) {
            SPDLOG_WARN("[BT64::Model] {}: the vertex list counts {} vertices, header 0x46 says {}", symbol,
                        model->mVtxCount, s.tooieVtxCount);
        }
        claimed.Add(s.vertexSetup, vtxStart);

        // One normal per vertex where 0x38 points, right after the records (db/vtxnormal.c).
        if (s.section38 != 0 && s.section38 + model->mVtxCount * 4u <= modelEnd) {
            reader.Seek(s.section38, LUS::SeekOffsetType::Start);
            model->mVtxNormals = ReadNormals(reader, model->mVtxCount);
            claimed.Add(s.section38, reader.GetBaseAddress());
        }
    }

    if (s.displayList != 0 && s.displayList + Banjo::kGfxHeaderSize <= modelEnd) {
        reader.Seek(s.displayList, LUS::SeekOffsetType::Start);
        Companion::Instance->SetCompressedSegment(Banjo::kDLSegment, fileOffset,
                                                  s.displayList + Banjo::kGfxHeaderSize);
        auto scan = Banjo::ScanDisplayLists(reader, symbol);
        model->mHasDL = true;
        model->mDLCount = scan.count;
        model->mDLUnk = scan.unk;
        model->mRawDLWords = std::move(scan.words);
        claimed.Add(s.displayList, reader.GetBaseAddress());

        // The vertex list's count should already cover every load. Warn rather than
        // widen quietly, so a model that disagrees is visible.
        if (model->mHasVtx) {
            const uint32_t needed = Banjo::MaxVertexReferenced(model->mRawDLWords);
            if (needed > model->mVtxCount) {
                SPDLOG_WARN("{}: the display list loads {} vertices, the vertex list counts {}", symbol, needed,
                            model->mVtxCount);
                model->mVtxCount = static_cast<uint16_t>(needed);
            }
        }

        if (model->mHasVtx && model->mVtxCount > 0) {
            YAML::Node vtx;
            vtx["type"] = "VTX";
            vtx["count"] = model->mVtxCount;
            vtx["offset"] = modelOffset + s.vertexSetup + Banjo::kVtxHeaderSize;
            vtx["symbol"] = symbol + "_VTX";
            Companion::Instance->AddAsset(vtx);
            // The Vtx[] array ships in that resource, so it is claimed only once the
            // asset exists.
            const uint32_t vtxStart = s.vertexSetup + Banjo::kVtxHeaderSize;
            claimed.Add(vtxStart, vtxStart + model->mVtxCount * Banjo::kN64VtxSize);
        }

        uint32_t index = 0;
        for (const uint32_t subOffset : scan.subListOffsets) {
            YAML::Node gfx;
            gfx["type"] = "GFX";
            gfx["offset"] = modelOffset + s.displayList + Banjo::kGfxHeaderSize + subOffset;
            gfx["symbol"] = symbol + "_GFX_" + std::to_string(index);
            // The model resource already holds the raw words, and a resource per sub-list
            // would pass the archive's entry limit.
            if (Companion::Instance->GetConfig().exporterType == ExportType::Binary) {
                gfx["no_export"] = true;
            }
            Companion::Instance->AddAsset(gfx);
            index++;
        }
        model->mGfxSubListCount = index;
    }

    if (s.geoLayout != 0 && s.geoLayout + 8 <= modelEnd) {
        const uint32_t geoEnd = Banjo::SectionEnd(s, s.geoLayout, modelEnd);
        ReadGeoLayout(segment.data, modelEnd, symbol, s.geoLayout, geoEnd, *model, claimed);
    }

    // Tooie keeps Kazooie's layouts for the remaining sections, aligned to 8 bytes.
    if (s.unkHitbox != 0 && s.unkHitbox + 8 <= modelEnd) {
        ReadVolumes(reader, s.unkHitbox, Banjo::SectionEnd(s, s.unkHitbox, modelEnd), *model);
        claimed.Add(s.unkHitbox, reader.GetBaseAddress());
    }
    if (s.animationSetup != 0 && s.animationSetup + 8 <= modelEnd) {
        ReadSkeleton(reader, s.animationSetup, Banjo::SectionEnd(s, s.animationSetup, modelEnd), *model);
        claimed.Add(s.animationSetup, reader.GetBaseAddress());
    }
    if (s.collisionSetup != 0 && s.collisionSetup + 0x18 <= modelEnd) {
        const uint32_t end = ReadCollision(reader, s.collisionSetup,
                                           Banjo::SectionEnd(s, s.collisionSetup, modelEnd), symbol, *model);
        claimed.Add(s.collisionSetup, end);
    }
    if (s.unk20 != 0 && s.unk20 + 2 <= modelEnd) {
        ReadZone(reader, s.unk20, Banjo::SectionEnd(s, s.unk20, modelEnd), *model);
        claimed.Add(s.unk20, reader.GetBaseAddress());
    }
    if (s.effectsSetup != 0 && s.effectsSetup + 2 <= modelEnd) {
        ReadIds(reader, s.effectsSetup, Banjo::SectionEnd(s, s.effectsSetup, modelEnd), *model);
        claimed.Add(s.effectsSetup, reader.GetBaseAddress());
    }
    if (s.unk28 != 0 && s.unk28 + 4 <= modelEnd) {
        ReadDbAnim(reader, s.unk28, Banjo::SectionEnd(s, s.unk28, modelEnd), symbol, *model);
        claimed.Add(s.unk28, reader.GetBaseAddress());
    }
    if (s.animatedTexture != 0 && s.animatedTexture + 8 <= modelEnd) {
        const uint32_t texDataStart =
            s.textureSetup + kTexHeaderSize + static_cast<uint32_t>(model->mTexInfos.size()) * kTexEntrySize;
        const uint32_t animTexEnd = Banjo::SectionEnd(s, s.animatedTexture, modelEnd);
        ReadAnimTextures(reader, s.animatedTexture, animTexEnd, fileOffset, texDataStart, *model);
        claimed.Add(s.animatedTexture, std::min(s.animatedTexture + kAnimTextureSectionSize, animTexEnd));
    }

    // DbMorph at header 0x40: see `BTDbMorph` for the layout. A section that does not
    // satisfy the grammar ships as its first four words and its bytes, so nothing is
    // lost.
    if (s.section40 != 0 && s.section40 + 16 <= modelEnd) {
        const uint8_t* d8 = segment.data;
        auto beU16At = [&](uint32_t o) { return static_cast<uint16_t>((d8[o] << 8) | d8[o + 1]); };
        auto beS16At = [&](uint32_t o) { return static_cast<int16_t>(beU16At(o)); };
        auto beU32At = [&](uint32_t o) {
            return (static_cast<uint32_t>(d8[o]) << 24) | (static_cast<uint32_t>(d8[o + 1]) << 16) |
                   (static_cast<uint32_t>(d8[o + 2]) << 8) | d8[o + 3];
        };
        BTDbMorph morph{};
        morph.offset = s.section40;
        const uint16_t entryCount = beU16At(s.section40);
        morph.unk2 = beS16At(s.section40 + 2);
        bool ok = entryCount >= 1;
        uint32_t cursor = s.section40 + 4;
        for (uint16_t e = 0; ok && e < entryCount; e++) {
            if (cursor + 12 > modelEnd) {
                ok = false;
                break;
            }
            BTDbMorphEntry entry{};
            entry.bone = beS16At(cursor);
            entry.id = d8[cursor + 2];
            const uint8_t targetCount = d8[cursor + 3];
            entry.vtxStart = beS16At(cursor + 4);
            entry.vtxCount = beS16At(cursor + 6);
            entry.size = static_cast<int32_t>(beU32At(cursor + 8));
            if (targetCount == 0 || entry.size < 12 || cursor + static_cast<uint32_t>(entry.size) > modelEnd) {
                ok = false;
                break;
            }
            const uint32_t entryEnd = cursor + static_cast<uint32_t>(entry.size);
            cursor += 12;
            for (uint8_t t = 0; t < targetCount; t++) {
                if (cursor + 4 > entryEnd) {
                    ok = false;
                    break;
                }
                BTDbMorphTarget target{};
                const uint16_t count = beU16At(cursor);
                const uint16_t unk2 = beU16At(cursor + 2); // `DbMorphTarget.unk2`: no code reads it
                cursor += 4;
                if (unk2 != 0 || count == 0 || cursor + count * 16u > entryEnd) {
                    ok = false;
                    break;
                }
                for (uint16_t i = 0; i < count; i++) {
                    BTDbMorphVtx vtx{};
                    for (int k = 0; k < 3; k++) {
                        vtx.ob[k] = beS16At(cursor + k * 2);
                    }
                    vtx.flag = beU16At(cursor + 6);
                    vtx.tc[0] = beS16At(cursor + 8);
                    vtx.tc[1] = beS16At(cursor + 10);
                    for (int k = 0; k < 4; k++) {
                        vtx.cn[k] = d8[cursor + 12 + k];
                    }
                    target.vtx.push_back(vtx);
                    cursor += 16;
                }
                // One index group per delta. 0xFFFF separates groups and 0xFFFE closes
                // the target; 0xFFFD then pads the next one to a multiple of 4.
                target.groups.emplace_back();
                bool closed = false;
                while (cursor + 2 <= entryEnd) {
                    const uint16_t v = beU16At(cursor);
                    cursor += 2;
                    if (v == 0xFFFF) {
                        target.groups.emplace_back();
                    } else if (v == 0xFFFE) {
                        closed = true;
                        break;
                    } else if (v == 0xFFFD) {
                        break;
                    } else {
                        target.groups.back().push_back(v);
                    }
                }
                if (closed && (cursor & 3) != 0) {
                    closed = cursor + 2 <= entryEnd && beU16At(cursor) == 0xFFFD;
                    cursor += 2;
                }
                if (!closed || target.groups.size() != count) {
                    ok = false;
                    break;
                }
                entry.targets.push_back(std::move(target));
            }
            ok = ok && cursor == entryEnd;
            morph.entries.push_back(std::move(entry));
        }
        if (ok) {
            morph.parsed = true;
            model->mHasMorph = true;
            model->mMorph = std::move(morph);
            claimed.Add(s.section40, cursor);
        } else {
            reader.Seek(s.section40, LUS::SeekOffsetType::Start);
            BTDbMorph raw{};
            raw.offset = s.section40;
            for (uint32_t& w : raw.header) {
                w = reader.ReadUInt32();
            }
            const uint32_t size = raw.header[3];
            if (size >= 16 && s.section40 + size <= modelEnd) {
                SPDLOG_WARN("[BT64::Model] {}: section 0x40 does not satisfy DbMorph's grammar; carrying it raw",
                            symbol);
                raw.data.assign(d8 + s.section40 + 16, d8 + s.section40 + size);
                model->mHasMorph = true;
                model->mMorph = std::move(raw);
                claimed.Add(s.section40, s.section40 + size);
            }
        }
    }

    // DbShift at header 0x3C: see `BTDbShiftEntry`. A section that fails the grammar is
    // left unclaimed and ships in the residual.
    if (s.section3C != 0 && s.section3C + 4 <= modelEnd) {
        reader.Seek(s.section3C, LUS::SeekOffsetType::Start);
        BTDbShift shift{};
        shift.offset = s.section3C;
        const uint32_t entryCount = reader.ReadUInt32();
        bool ok3c = entryCount > 0 && entryCount < 256;
        for (uint32_t e = 0; ok3c && e < entryCount; e++) {
            if (reader.GetBaseAddress() + 28 > modelEnd) {
                ok3c = false;
                break;
            }
            BTDbShiftEntry ent{};
            for (float* pair : { ent.unk0, ent.unk8, ent.unk10 }) {
                pair[0] = std::bit_cast<float>(reader.ReadUInt32());
                pair[1] = std::bit_cast<float>(reader.ReadUInt32());
            }
            ent.vtxIndex = reader.ReadInt16();
            ent.count = reader.ReadInt16();
            const uint32_t points = Count(ent.count);
            if (reader.GetBaseAddress() + points * 8u > modelEnd) {
                ok3c = false;
                break;
            }
            ent.points.reserve(points * 2u);
            for (uint32_t k = 0; k < points * 2u; k++) {
                ent.points.push_back(std::bit_cast<float>(reader.ReadUInt32()));
            }
            shift.entries.push_back(std::move(ent));
        }
        if (ok3c) {
            const uint32_t end3c = (reader.GetBaseAddress() + 7u) & ~7u;
            model->mHasShift = true;
            model->mShift = std::move(shift);
            claimed.Add(s.section3C, std::min(end3c, modelEnd));
        } else {
            SPDLOG_WARN("[BT64::Model] {}: section 0x3C does not satisfy DbShift's grammar; leaving it raw", symbol);
        }
    }

    if (s.section30 != 0 && s.section30 + 0x18 <= modelEnd) {
        const uint32_t sectionEnd = Banjo::SectionEnd(s, s.section30, modelEnd);
        BTDbLightGroup group{};
        if (ReadLightGroup(reader, s.section30, sectionEnd, group)) {
            model->mHasLightGroup = true;
            model->mLightGroup = std::move(group);
            // The arrays end 8-aligned, and the section owns that padding.
            claimed.Add(s.section30, (reader.GetBaseAddress() + 7u) & ~7u);
        } else {
            SPDLOG_WARN("[BT64::Model] {}: section 0x30 at 0x{:X} does not parse as a light grid", symbol,
                        s.section30);
        }
    }

    // DbVpl at header 0x34. It runs to whatever the parse has claimed next.
    if (s.section34 != 0) {
        uint32_t vplEnd = modelEnd;
        for (const auto& [start, end] : claimed.Gaps(modelEnd)) {
            if (s.section34 >= start && s.section34 < end) {
                vplEnd = end;
            }
        }
        BTDbVpl vpl{};
        const uint32_t consumed = ReadVpl(segment.data, s.section34, vplEnd, vpl);
        if (consumed > s.section34) {
            for (size_t i = 0; i < vpl.entries.size(); i++) {
                if (!vpl.entries[i].hasHeader) {
                    SPDLOG_WARN("[BT64::Model] {}: DbVpl entry {} does not chain; carrying it raw", symbol, i);
                }
            }
            model->mHasVpl = true;
            model->mVpl = std::move(vpl);
            claimed.Add(s.section34, consumed);
        } else {
            SPDLOG_WARN("[BT64::Model] {}: section 0x34 at 0x{:X} does not parse as a DbVpl; leaving it raw", symbol,
                        s.section34);
        }
    }

    // A DbVpl found by its shape in the unclaimed bytes is one header 0x34 does not
    // point at.
    for (const auto& [start, end] : claimed.Gaps(modelEnd)) {
        BTDbVpl stray{};
        const uint32_t at = (start + 7u) & ~7u;
        if (at < end && ReadVpl(segment.data, at, end, stray) > at && stray.count != 0) {
            SPDLOG_WARN("[BT64::Model] {}: a DbVpl at 0x{:X} that header 0x34 does not point at", symbol, at);
        }
    }

    // Whatever still has no owner is kept where it was found.
    for (const auto& [start, end] : claimed.Gaps(modelEnd)) {
        model->mResidual.emplace_back(start, std::vector<uint8_t>(segment.data + start, segment.data + end));
    }

    return model;
}

} // namespace BT64
