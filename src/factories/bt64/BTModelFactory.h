#pragma once

#include "factories/banjo/BanjoHeaderExporter.h"
#include "factories/banjo/BanjoModel.h"
#include <factories/BaseFactory.h>
#include <cstdint>
#include <utility>
#include <vector>

namespace BT64 {

/**
 * One entry of Tooie's texture list (the decomp's `DbTexEntry`): u32 locator, u16 type,
 * u8 width, u8 height.
 *
 * Tooie halved Kazooie's 16-byte metadata to 8 by dropping the padding words. What
 * the locator means depends on the section's external flag:
 *
 *   inline   - a byte offset into the model's texture block
 *   external - an index into the shared texture bank, whose assets start at
 *              kTextureBankBase; the model carries no pixels
 *
 * The game reads the locator of an external entry (db/tex.c) and nothing else: no code
 * reads the second word, so its three fields are named from the data. The type's low
 * byte is the format, using Kazooie's codes (1=CI4, 2=CI8, 4=RGBA16, 8=RGBA32,
 * 0x10=IA8). Unlike Kazooie, CI4 and CI8 are distinct codes, so bit depth never has to
 * be guessed from the gap to the next texture.
 *
 * Bit 0x8000 marks a mipmapped texture: its smaller levels follow the base image in a
 * strip of the same width and half the height. The display list loads base and strip
 * with one G_LOADBLOCK, and modelRender.c sets the tiles that address the levels from
 * the header's geoType bits (0x2 RGBA16, 0x80 CI8, 0x100 CI4). Torch takes the strip's
 * length from the bank asset's size.
 */
struct BTTexInfo {
    uint32_t locator;    // byte offset when inline, bank index when external
    uint16_t type;
    uint8_t width;
    uint8_t height;
    uint16_t tlutColors;
    bool hasExtraData;   // type bit 0x8000
    uint32_t dataOffset; // inline only: where the pixels start in the texture block
    uint32_t dataSize;   // base image size implied by format and dimensions
};

/** One bone of the skeleton at header 0x18 (the decomp's `DbSkeletonBone`). */
struct BTDbSkeletonBone {
    float position[3];
    int16_t id;
    int16_t parent; // bone index, -1 for the root
};

/** One cell of the collision grid (`CollisionGeo`): its run of triangles. */
struct BTCollisionGeo {
    uint16_t start;
    uint16_t count;
};

struct BTCollisionTri {
    uint16_t vertex[3];
    int16_t unk6;
    uint32_t flags;
};

/**
 * The collision section at header 0x1C (`CollisionList`): a grid of cells over the
 * triangles. `strideY` and `strideZ` are the x and x*y cell counts, and min/max imply
 * `geos.size()` cells.
 */
struct BTCollisionList {
    int16_t min[3];
    int16_t max[3];
    uint16_t strideY;
    uint16_t strideZ;
    int16_t cellSize;
    uint16_t unk16; // pad in `CollisionList`: no code reads it
    std::vector<BTCollisionGeo> geos;
    std::vector<BTCollisionTri> tris;
};

/** The volume section at header 0x14 (`VolumeSet`): boxes, then cylinders, then spheres. */
struct BTVolumeBox {
    int16_t min[3];
    int16_t max[3];
    int16_t position[3];
    uint8_t rotation[3];
    uint8_t id;
    int8_t bone;
    uint8_t pad;
};

struct BTVolumeCylinder {
    int16_t radius;
    int16_t height;
    int16_t position[3];
    uint8_t rotation[3];
    uint8_t id;
    int8_t bone;
    uint8_t pad;
};

struct BTVolumeSphere {
    int16_t radius;
    int16_t position[3];
    uint8_t id;
    int8_t bone;
    uint8_t pad[2];
};

/** One box of the zone section at header 0x20 (`DbZoneBox`). db/zone.c sets `inside` as the game runs. */
struct BTDbZoneBox {
    int16_t min[3];
    int16_t max[3];
    uint8_t inside;
    uint8_t pad;
};

/** One entry of the id section at header 0x24 (`DbIdEntry`): the vertices that carry `id`. */
struct BTDbIdEntry {
    int16_t id;
    std::vector<int16_t> values; // indices into the model's vertices (gl/idmake.c)
};

/**
 * One block of a `DbVpl` (`DbVplBlock`): a grid cell that holds vertices, and its run
 * in the vertex buffer the vp overlay builds. The decomp names none of its fields.
 * Blocks are in cell order, and `firstIndex` chains: each run starts where the one
 * before it ends.
 */
struct BTDbVplBlock {
    int16_t firstIndex;  // `unk0`: where the run starts in that buffer
    uint8_t count;       // `unk2`: its length
    uint8_t unk3;        // 0 in the file; vp/module.c sets it when the block must be redrawn
    int16_t minCoord[3]; // `unk4`, `unkA`: the cell's box, 20 units larger on every side
    int16_t maxCoord[3];
    uint32_t cellIndex;  // `unk10`: ix + iy * yStride + iz * zStride
};

/**
 * One effect of a `DbVpl` (`DbVplEntry`). `id` picks the effect in vp/module.c: 0 is
 * the lights, 100..199 scroll, 200..299 flicker, 500..599 glow, 1200..1699 and
 * 2100..2199 wibble. `ranges` holds one {offset, length} per block into `pairs`, and
 * the pairs are (u8 count, u8 first) runs of that block's vertices.
 */
struct BTDbVplEntry {
    bool hasHeader; // false only if an entry were too short for its range table
    int32_t id;
    uint16_t liveRunCount; // pad in the decomp; the number of ranges with a length
    uint16_t itemTotal;    // pad in the decomp; the sum of every pair's count
    int16_t lo[3];
    int16_t hi[3];
    std::vector<std::pair<uint16_t, uint16_t>> ranges; // one per block; the offsets chain by length
    std::vector<uint8_t> pairs;
    std::vector<uint8_t> tail; // what lies between the last range's end and the next entry
};

/**
 * The section at header 0x34 (`DbVpl`), which the vp overlay reads: the map vertices
 * its effects change, binned into a grid. A vertex's slot in the vp vertex buffer is
 * the low 15 bits of its `flag` (db/vpl.c).
 *
 * The header is 48 bytes and the table of `count` entry offsets follows it, so
 * `blockOffset == 0x30 + count * 4`, and the first entry starts where the blocks end.
 */
struct BTDbVpl {
    uint32_t offset; // where the section starts in the payload
    int16_t min[3];
    int16_t max[3];
    uint16_t yStride;      // `unkC`, `unkE`: the x and x*y cell counts
    uint16_t zStride;
    uint16_t cellCount;    // `unk10`
    uint16_t cellSize;     // pad in the decomp; `scale` is its reciprocal, bit for bit
    float scale;           // takes a world coordinate to a cell coordinate (vp/light.c)
    uint32_t blockOffset;
    uint16_t indexTotal;   // `unk20`: the length of the vp vertex buffer
    uint16_t maxCellCount; // `unk22`: the largest block's count, which sizes the scratch buffer
    uint32_t unk24;        // zero on every one
    uint32_t unk28;        // zero on every one
    uint32_t count;
    std::vector<uint32_t> offsets;
    std::vector<BTDbVplBlock> blocks;
    std::vector<BTDbVplEntry> entries;
};

/**
 * One entry of the section at header 0x3C (`DbShift`). db/shift.c writes a texture
 * coordinate into each of `count` vertices from `vtxIndex` on, from the vertex's pair
 * in `points` and a point its caller passes.
 */
struct BTDbShiftEntry {
    float unk0[2];
    float unk8[2];
    float unk10[2];
    int16_t vtxIndex;
    int16_t count;
    std::vector<float> points; // count pairs
};

struct BTDbShift {
    uint32_t offset;
    std::vector<BTDbShiftEntry> entries;
};

/**
 * The morph section at header 0x40 (`DbMorph`, db/morph.c): entries the game finds by
 * `id` and steps over by `size`, which counts from the entry's first field.
 *
 *   +0x00  s16 count, s16 unk2
 *   per entry:
 *     s16 bone, u8 id, u8 count, s16 vtxStart, s16 vtxCount, s32 size
 *     per target:
 *       s16 count, s16 unk2
 *       count x Vtx_t of deltas
 *       count groups of ascending u16 vertex indices, separated by 0xFFFF and closed
 *       by 0xFFFE, then 0xFFFD where that leaves the offset off a multiple of 4
 *
 * A group names the vertices its delta moves. `vtxCount` is how many vertices the
 * entry's groups name, all flagged 0x4000 in the model's vertex array, and `vtxStart`
 * is at or before the first of them.
 */
struct BTDbMorphVtx {
    int16_t ob[3];
    uint16_t flag;
    int16_t tc[2];
    uint8_t cn[4];
};

struct BTDbMorphTarget {
    std::vector<BTDbMorphVtx> vtx;
    std::vector<std::vector<uint16_t>> groups; // one per vtx; may be empty
};

struct BTDbMorphEntry {
    int16_t bone;
    uint8_t id;
    int16_t vtxStart;
    int16_t vtxCount;
    int32_t size;
    std::vector<BTDbMorphTarget> targets;
};

struct BTDbMorph {
    uint32_t offset;
    bool parsed;        // false keeps the section as its first four words and its bytes
    int16_t unk2;
    std::vector<BTDbMorphEntry> entries;
    uint32_t header[4]; // only when !parsed
    std::vector<uint8_t> data;
};

/**
 * The map's light grid at header 0x30 (`RtSrc` in the decomp's rt/light.h,
 * `DbLightGroup` in db/light.h): the vertices the map's lights color, binned into
 * cells. Five models have one.
 *
 *   +0x00  s16 origin[3], s16 max[3]     in cells
 *   +0x0C  u16 stride_y, u16 stride_z    the x and x*y cell counts
 *   +0x10  u16 cell_count, s16 cell_size
 *   +0x14  s32 vertex_count
 *   +0x18  cell_count x { u16 firstIndex, u16 count }
 *          vertex_count x s16            indices into the model's Vtx[] array
 *
 * The cell runs chain: each `firstIndex` is where the run before it ends, and the last
 * ends on `vertex_count`.
 */
struct BTDbLightGroupCell {
    uint16_t firstIndex;
    uint16_t count;
};

struct BTDbLightGroup {
    uint32_t offset = 0;
    int16_t origin[3]{};
    int16_t max[3]{};
    uint16_t strideY = 0;
    uint16_t strideZ = 0;
    uint16_t cellCount = 0;
    int16_t cellSize = 0;
    std::vector<BTDbLightGroupCell> cells;
    std::vector<int16_t> vertexIndices;
};

/** One vertex's normal, in the table header 0x38 points at right after the Vtx records. */
struct BTVtxNormal {
    int8_t x, y, z; // a unit vector scaled to 127
    uint8_t pad;
};

/** One animated-texture slot. */
struct BTAnimTexture {
    uint16_t frameSize;
    uint16_t frameCount;
    float frameRate;
};

/**
 * One entry of the section at header 0x28 (`DbAnim`, db/anim.c): points that one
 * matrix of the model's `AnimMtxList` moves, and the vertices each point is written to.
 *
 *   s16 unk0, s16 pointCount, s16 normalCount
 *   pointCount x { s16 x, s16 y, s16 z }
 *   normalCount x { s8 nx, s8 ny, s8 nz, u8 pad }   only when `hasNormals`: one per index below
 *   index groups, one per point, each closed by -1, the whole run closed by -2
 */
struct BTDbAnimEntry {
    int16_t unk0; // the matrix db/anim.c asks animMtxList_get for
    int16_t normalCount;
    std::vector<int16_t> points; // pointCount triples, flattened
    std::vector<BTVtxNormal> normals;
    std::vector<std::vector<int16_t>> indexGroups;
};

struct BTDbAnim {
    int16_t hasNormals;
    std::vector<BTDbAnimEntry> entries;
};

/**
 * The 24 bytes ahead of the Vtx[] array (the decomp's `VertexList`). Kazooie's
 * layout differs after the center: Tooie keeps two norms, then the count.
 */
struct BTVtxHeader {
    int16_t minCoord[3];
    int16_t maxCoord[3];
    int16_t centerCoord[3];
    uint16_t localNorm;  // isqrt of the largest |v - center|^2
    uint16_t globalNorm; // isqrt of the largest |v|^2, mostly
    uint16_t count;      // 15 bits
    uint8_t dirty;       // 1 bit: the game sets it when it has changed the vertices from the model's
};

class BTModelData : public IParsedData {
  public:
    Banjo::ModelSections mSections{};

    uint32_t mSize = 0; // the payload's length: ASSET_66A's ends inside its last geo command
    bool mHasVtx = false;
    BTVtxHeader mVtxHeader{};
    uint16_t mVtxCount = 0;
    std::vector<BTVtxNormal> mVtxNormals;

    bool mHasDL = false;
    uint32_t mDLCount = 0;
    uint32_t mDLUnk = 0;
    uint32_t mGfxSubListCount = 0;
    std::vector<uint32_t> mRawDLWords;

    std::vector<BTTexInfo> mTexInfos;
    uint32_t mTexDataSize = 0;      // as declared by the section header
    bool mTexturesExternal = false; // the payload isn't in this model
    std::vector<uint8_t> mRawTexData;

    // The geo layout's commands in tree order, each with its decoded body (`Banjo::GeoCommand`).
    // Only opcodes no model uses keep an undecoded body.
    std::vector<Banjo::GeoCommand> mGeoCommands;
    uint32_t mGeoOffset = 0;

    bool mHasSkeleton = false;
    float mTranslationScale = 0.0f; // `DbSkeleton.translationScale`
    std::vector<BTDbSkeletonBone> mBones;

    bool mHasCollision = false;
    BTCollisionList mCollision{};

    bool mHasVolumes = false;
    int16_t mVolumeUnk6 = 0; // pad in `VolumeSet`
    std::vector<BTVolumeBox> mVolumeBoxes;
    std::vector<BTVolumeCylinder> mVolumeCylinders;
    std::vector<BTVolumeSphere> mVolumeSpheres;

    bool mHasZone = false;
    std::vector<BTDbZoneBox> mZoneBoxes;

    std::vector<BTDbIdEntry> mIdEntries;

    bool mHasDbAnim = false;
    BTDbAnim mDbAnim{};

    std::vector<BTAnimTexture> mAnimTextures;

    bool mHasVpl = false;
    BTDbVpl mVpl{};

    bool mHasMorph = false;
    BTDbMorph mMorph{};

    bool mHasShift = false;
    BTDbShift mShift{};

    bool mHasLightGroup = false;
    BTDbLightGroup mLightGroup{};

    // Every payload byte no parsed section claims, kept at the offset it was found at,
    // so the resource holds the whole payload. What is left is alignment bytes and
    // bytes no structure refers to.
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> mResidual;
};

class BTModelBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTModelCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTModelFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTModelCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTModelBinaryExporter) };
    }
    bool HasModdedDependencies() override {
        return true;
    }
};

} // namespace BT64
