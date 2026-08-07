#pragma once

#include <binarytools/BinaryReader.h>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "Companion.h"

/**
 * Model structures Kazooie and Tooie hold in common.
 *
 * The 0x38 model header, the vertex-list header, the display-list section and the
 * geo-layout command walk are byte-for-byte the same in both games; only the
 * texture header and the microcode differ (Tooie halved the per-texture metadata
 * and moved to F3DEX2). The shared parts live here, and each game's factory holds
 * what differs.
 */
namespace Banjo {

constexpr int32_t kModelMagic = 0xB;
// Kazooie's header is BKModelBin, 0x38, ending in the f32 the decomp calls unk34.
// Tooie's `ModelBin` is 0x50.
constexpr uint32_t kModelHeaderSize = 0x38;
constexpr uint32_t kTooieModelHeaderSize = 0x50;
constexpr uint32_t kVtxHeaderSize = 0x18;
constexpr uint32_t kN64VtxSize = 16;
constexpr uint32_t kGfxHeaderSize = 0x8;
constexpr uint32_t kGfxCmdSize = 0x8;

// Segments a model addresses its sections through.
constexpr uint32_t kVtxSegment = 1;
constexpr uint32_t kTexSegment = 2;

// Segment 3 is not the model. `modelRender_draw` points it at a global render-mode
// table (`rendermode_table_opa` / `_xlu`) before running the model's display lists, so
// a G_DL through it selects a render mode and returns. Segment 7 is a second global
// list. See the Kazooie decomp's `core2/modelRender.c`.
constexpr uint32_t kRenderModeSegment = 3;
constexpr uint32_t kGlobalDLSegment = 7;

// Torch registers the model's display-list data under segment 3 for its GFX
// exporter. The game maps nothing there: no model addresses its display lists by
// segment.
constexpr uint32_t kDLSegment = 3;

/** Opcode number for a GBI command under the ROM's configured microcode. */
uint8_t GBIOpcode(const char* command);

/**
 * The 0x38 header at the start of every model, after the magic.
 * Offsets are from the start of the model.
 */
struct ModelSections {
    uint32_t geoLayout = 0;
    int16_t textureSetup = 0;
    int16_t geoType = 0;
    uint32_t displayList = 0;
    uint32_t vertexSetup = 0;
    uint32_t unkHitbox = 0;
    uint32_t animationSetup = 0;
    uint32_t collisionSetup = 0;
    uint32_t unk20 = 0;
    uint32_t effectsSetup = 0;
    uint32_t unk28 = 0;
    uint32_t animatedTexture = 0;
    // Kazooie splits 0x30 into u16 triCount / u16 vertCount. Tooie uses the whole
    // word as a section offset: the map's light grid (`RtSrc` in the decomp's
    // rt/light.h, `DbLightGroup` in db/light.h).
    uint16_t triCount = 0;
    uint16_t vertCount = 0;
    uint32_t section30 = 0;

    // Past Kazooie's 0x38.
    // Only Tooie fills these in; ReadModelSections stops at 0x34 when the caller
    // asks for Kazooie's header size. The decomp's `ModelBin` calls every one of
    // them `unk` plus its offset; the comments name the struct each accessor in
    // core2/model/modelbin.c returns.
    uint32_t section34 = 0; // `DbVpl`. Kazooie has an f32 here.
    // The vertex normals, one s8[4] per vertex (db/vtxnormal.c). They sit right after
    // the Vtx records, inside the vertex list's span, so this offset must not bound a
    // section.
    uint32_t section38 = 0;
    uint32_t section3C = 0; // `DbShift`
    uint32_t section40 = 0; // `DbMorph`
    // `ModelBin` has four pad bytes here, and no code reads them. They hold the counts
    // Kazooie keeps at 0x30: the triangles the display list draws, and `VertexList`'s
    // count.
    uint16_t tooieTriCount = 0;
    uint16_t tooieVtxCount = 0;
    float unk48 = 0.0f;  // a round value, most often 100.0
    uint32_t unk4C = 0;  // zero on every model

    /** Every non-zero section offset, for working out where a section ends. */
    std::vector<uint32_t> Offsets() const;
};

/**
 * Reads the magic plus the section table. Returns false if the magic is wrong.
 *
 * `headerSize` decides how far past 0x34 to keep reading: Kazooie's 0x38 stops after
 * the word at 0x34, Tooie's 0x50 picks up the rest of its header.
 */
bool ReadModelSections(LUS::BinaryReader& reader, ModelSections& out,
                       uint32_t headerSize = kModelHeaderSize);

/**
 * Where the region starting at `start` runs out: the nearest section that begins
 * after it, or the end of the model.
 */
uint32_t SectionEnd(const ModelSections& sections, uint32_t start, uint32_t modelEnd);

/** The raw display-list section plus the offsets its sub-lists begin at. */
struct DisplayListScan {
    uint32_t count = 0; // command count from the section header
    uint32_t unk = 0;   // second header word
    std::vector<uint32_t> words;
    std::set<uint32_t> subListOffsets;
};

/**
 * Reads the display-list section and works out where each sub-list starts: after
 * every G_ENDDL, and at any G_DL jump target inside the section.
 *
 * The reader must already be positioned on the section header.
 */
DisplayListScan ScanDisplayLists(LUS::BinaryReader& reader, const std::string& symbol);

/** One past the highest vertex slot a G_VTX through segment 1 fills. */
uint32_t MaxVertexReferenced(const std::vector<uint32_t>& words);

/**
 * One geo-layout command: where it sits, what it is, how far it reaches, and its
 * decoded body.
 *
 * Every command opens with `GeoCmd`'s `u32 cmd, s32 next_offset`. The body is the struct
 * the opcode's handler reads in the Tooie decomp's `src/core2/model/modelRender.c`, and
 * the members below take its field names. A field the decomp leaves unnamed is listed
 * under the member's name:
 *
 * | opcode | struct | body |
 * |---|---|---|
 * | `0x00` UNK0     | `GeoCmd0`        | `s16 branch_offset, s16 do_pitch_rotate, f32 position[3]` |
 * | `0x01` SORT     | `GeoCmdSort`     | `f32 point_1[3], f32 point_2[3], s8 anim_mtx_id, u8 flags, s16 branch_offset_1, s32 branch_offset_2` |
 * | `0x02` BONE     | `GeoCmdBone`     | `u8 branch_offset, s8 anim_mtx_id, u16 unkBoneInfo` |
 * | `0x03` LOADDL   | `GeoCmdLoadDL`   | `s16 gfx_index, u16 triCount` |
 * | `0x08` LOD      | `GeoCmdLod`      | `f32 max, f32 min, f32 position[3], s32 branch_offset` |
 * | `0x0A` REFPOINT | `GeoCmdRefPoint` | `s16 index, s16 anim_mtx_id, f32 point[3]` |
 * | `0x0C` SELECTOR | `GeoCmdSelector` | `s16 branch_offset_count, s16 index, s32 branch_offsets[]` |
 * | `0x0D` DRAWDIST | `GeoCmdDrawDist` | `s16 min[3], s16 max[3], s16 branch_offset, s16 unk16` |
 * | `0x0F` CAMERA   | `GeoCmdCamera`   | `s16 branch_offset, u8 count, u8 flags, u8 unkC, u8 id_list[count]` |
 * | `0x10` TEXWRAP  | `GeoCmdTexWrap`  | `s32 mode` |
 * | `0x11`          | `GeoCmd11`       | `s16 gfx_index, s16 firstVertex, s16 vertexCount, s16 unk6` |
 * | `0x16`          | `GeoCmdSkinning` | `s16 gfx_index[]` |
 * | `0x18`          | `GeoCmd12`       | `s16 gfx_index[6], s16 lastLoadCount[6], s16 firstLoadCount[6], s16 firstVertex, s16 unk26` |
 *
 * A branch offset is relative to the start of its command. `unkBoneInfo`, `triCount`
 * and `unk16` are not in the decomp's structs, and no handler reads them.
 *
 * CAMERA draws its branch when the camera is in none (`flags` 0x01) or in one (`flags`
 * 0x02) of the model's `DbZone` boxes that `id_list` names. `unkC`, when it is not 0, is
 * passed to `_glzone_entrypoint_3` as the branch is drawn.
 *
 * The handlers of 0x16 and 0x18 call `gfx_index[0]` and then each slot after it up to
 * the first zero. They read no slot past that zero.
 *
 * | opcode | body | what pins it |
 * |---|---|---|
 * | `0x11` | `u16 dlCommandOffset, u16 firstVertex, u16 vertexCount, u16 unk6` | offset is a sub-list start 5187/5187; ranges ascend in 307/307 models and no sub-list loads outside its own command's range |
 * | `0x16` | `u16 dlCommandOffset[8]` | slot 0 a sub-list start 683/683; slot 1 live on 3, each the next sub-list; slots 2+ zero on all 683 |
 * | `0x18` | `u16 dlCommandOffset[6], u16 lastLoadCount[6], u16 firstLoadCount[6], u16 firstVertex, u16 unk26` | offsets are sub-list starts 1977/1977 (slot 1 on 15, always the next); the counts equal the two G_VTX loads of that sub-list — every referenced sub-list has exactly two, contiguous, starting at `firstVertex` |
 *
 * `0x11`/`0x18`'s `firstVertex` values partition the vertex array: they strictly
 * ascend through every model, every pure-draw model starts at 0, and the loads of a
 * command's sub-list never leave its own range — the range is transform ownership,
 * not the load window, which is why the two disagree on the models that share
 * vertices across commands. `unk6` and `unk26` are 0/1 flag words (371 and 39 set)
 * whose meaning nothing establishes.
 */
struct GeoCommand {
    uint32_t offset;    // relative to the start of the geo section
    uint32_t opcode;    // `GeoCmd.cmd`
    int32_t nextOffset; // the stride to the next sibling, 0 on the last
    uint32_t size;      // the command's bytes, padded to 8
    uint32_t fields;    // what the decoded fields cover; `size - fields` is the padding

    // Where the command branches. An opcode with one child stores it in `branchOffset`;
    // SORT has two, and SELECTOR a counted list.
    int32_t branchOffset = 0;
    int32_t branchOffset1 = 0;          // 0x01
    int32_t branchOffset2 = 0;          // 0x01
    int16_t branchOffsetCount = 0;      // 0x0C
    std::vector<int32_t> branchOffsets; // 0x0C

    float position[3] = {}; // 0x00, 0x08
    float point1[3] = {};   // 0x01
    float point2[3] = {};   // 0x01
    float point[3] = {};    // 0x0A
    float maxDistance = 0;  // 0x08: `GeoCmdLod.max`
    float minDistance = 0;  // 0x08: `GeoCmdLod.min`
    int16_t min[3] = {};    // 0x0D
    int16_t max[3] = {};    // 0x0D

    int16_t animMtxId = 0;     // 0x01, 0x02: an s8. 0x0A: an s16, -1 for `AnimMtxList.unk10`
    int16_t index = 0;         // 0x0A, 0x0C
    int16_t doPitchRotate = 0; // 0x00: the handler applies the pitch rotation when this is 0
    int32_t mode = 0;          // 0x10
    uint8_t flags = 0;         // 0x01, 0x0F
    uint8_t count = 0;         // 0x0F
    uint8_t unkC = 0;          // 0x0F
    uint16_t triCount = 0;     // 0x03
    uint16_t unkBoneInfo = 0;  // 0x02
    int16_t unk16 = 0;         // 0x0D

    // The display lists the drawing commands call, each an index into the display-list
    // section's `Gfx` array. 0x03 and 0x11 have one; 0x16 and 0x18 have the list their
    // handlers walk, without the zero that ends it.
    std::vector<int16_t> gfxIndex;

    // 0x11 and 0x18 hand runs of vertices, each with a matrix, to `func_8010F070` when
    // bit 0 of `unk6` / `unk26` is set, and to the draw's per-vertex callback. 0x11 hands
    // over `vertexCount` vertices from `firstVertex` with the top of the matrix stack.
    // 0x18 hands over, for each entry of its list, `firstLoadCount` vertices with the top
    // of the stack and then `lastLoadCount` with the matrix under it; the first run
    // starts at `firstVertex` and each later one where the run before it ended.
    int16_t firstVertex = 0;        // 0x11 `unkA`, 0x18 `unk2C`
    int16_t vertexCount = 0;        // 0x11 `unkC`
    int16_t lastLoadCount[6] = {};  // 0x18 `unk14`: its sub-list's second G_VTX load count
    int16_t firstLoadCount[6] = {}; // 0x18 `unk20`: its sub-list's first G_VTX load count
    int16_t unk6 = 0;               // 0x11 `unkE`
    int16_t unk26 = 0;              // 0x18 `unk2E`

    // The slots past the end of a 0x16 or 0x18 list, as [from, to) from the start of the
    // command. No handler reads them, and they are zero on every command in the ROM.
    std::vector<std::pair<uint32_t, uint32_t>> unreadSlots;

    // 0x0F: `count` indices into the model's `DbZone` boxes.
    std::vector<uint8_t> idList;

    // Only opcodes no model uses keep an undecoded body.
    std::vector<uint8_t> body;
};

/**
 * Walks a geo layout as a tree (`modelRender_executeGeoCmds`).
 *
 * `nextOffset` is the stride to the next *sibling* and spans the command's children, so
 * advancing by it skips whole subtrees; a `nextOffset` of 0 closes a sublist rather than
 * the section.
 *
 * The opcodes are the 25 entries of the game's handler table, 0x00..0x18 (`D_8012306C`
 * in modelRender.c).
 *
 * `unknownOpcode` is set when a command cannot be sized, which stops that branch.
 */
std::vector<GeoCommand> WalkGeoLayout(const uint8_t* data, uint32_t size, uint32_t base,
                                      bool* unknownOpcode = nullptr);

/** Bytes a texture occupies, TLUT included. 0 when the type isn't recognized. */
uint32_t TextureByteSize(uint16_t type, uint32_t width, uint32_t height);

/** "CI4", "RGBA16", ... or nullptr when the type isn't recognized. */
const char* TextureFormatName(uint16_t type);

/** Palette entry count: 0x10 for CI4, 0x100 for CI8, 0 for direct-color formats. */
uint16_t TextureTlutColors(uint16_t type);

} // namespace Banjo
