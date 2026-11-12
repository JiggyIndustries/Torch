#pragma once

#include "factories/BaseFactory.h"
#include "factories/banjo/BanjoHeaderExporter.h"
#include <cstdint>
#include <variant>
#include <vector>

namespace BT64 {

/**
 * Map setups: the level placement data.
 *
 * Encrypted with the CIC-6105 key and then BTZIP'd, and this factory undoes both. Inside
 * is Banjo-Kazooie's map format: the same chunked container, cube section, and per-cube
 * and per-prop markers. Tooie adds chunks `0x06` and `0x07`, which carry most of the data.
 *
 * The chunk orders in the ROM, each ended by the 00 that stops the game's loop
 * (`gsworldDll_entrypoint_0`):
 *
 *     06 07 04 05 00      Tooie's layout
 *     01 06 04 05 00
 *     01 03 04 05 00      BK's cube layout, with one more 00 after the end
 *     01 03 04 00
 *
 * | chunk | what |
 * |---|---|
 * | `0x01` | BK cube section: `01` marker, `s32 from[3]`, `s32 to[3]`, then a cube per grid cell |
 * | `0x02` | carries nothing |
 * | `0x03` | BK camera node list, `03 00` in the seven files that have it. No code in the game reads it |
 * | `0x04` | the light list (`gclightsDll_entrypoint_2`): records, `0x00` closes it |
 * | `0x05` | carries nothing |
 * | `0x06` | the camera node list (`cadbio_entrypoint_0`): optional `14 s32`, then `01 s32 slot` + fields, `0x00` each |
 * | `0x07` | optional `0a s32 n` + n 20-byte records, optional `08 s32 m` + m 12-byte records, `01` closes |
 *
 * The light list's records:
 *
 * | marker | what |
 * |---|---|
 * | `0x01` | a light: `02 f32[3]` position, `03 f32[2]` range, `04 s32[3]` color, optional `07 u8` state |
 * | `0x05` | `04 s32[3]` ambient |
 * | `0x06` | `04 s32[3]` |
 * | `0x08` | nothing: it takes the next light id, and the load blanks that light |
 * | `0x09` | `02 f32[3]` direction, `04 s32[3]` dirColor |
 * | `0x0A` | `04 s32[3]`, read and dropped |
 *
 * Chunk `0x07`'s two record arrays are Banjo-Kazooie's structs under BK's markers:
 * `code7AF80_initCubeFromFile` reads `0x0A` as a list of 20-byte `NodeProp` and `0x08` as
 * a list of 12-byte `Prop`. Tooie moves both out of the per-cube lists into one
 * file-level pair, with the same widths and markers.
 */
struct BTSetupField {
    uint8_t marker;
    uint8_t elementSize; // 4, or 2 for camera node field 0x0A
    std::vector<int32_t> values;
};

/**
 * The decomp's `Prop` (`include/common.h`), 20 bytes: Banjo-Kazooie's `NodeProp`. A
 * 20-byte record is a `Prop` when bit 0 of the halfword at `+0x06` is clear, and a
 * `BTGlSplineNode` when it is set.
 *
 * Two places where Tooie departs from BK's struct: BK pads the byte at `+0x0B` and Tooie
 * reads it, and BK splits the word at `+0x10` into two 12-bit fields where Tooie has two
 * 11-bit fields and ten flag bits below them. Both are carried under BK's naming style.
 *
 * The word at `+0x10` is BK's node-id / next-node pair. `gccubesearch_entrypoint_17`
 * finds a node by comparing `word >> 21` against the sought id, and the chain walker
 * (`func_80108CF4`, `core2/actorspawn.c`) feeds bits 20..10 back to that finder, passing
 * over the `BTGlSplineNode` records on the way. `glsplineDll_entrypoint_0` builds the
 * paths from the same chains. A next id of 1024 (bit 20 alone) finds no node and ends the
 * chain.
 */
struct BTNodeProp {
    int16_t position[3];
    uint16_t radius;         // 9 bits
    uint8_t category;        // 6 bits: BK's `bit6`; most chain links point at category 8
    uint16_t propId;         // `PropID`, under 0x800
    uint8_t unkA;            // BK's `unkA`; `core2/triggerprop.c` compares it with a trigger type, 0..6
    uint8_t unkB;            // padding in BK; category 5: which condition the warp tests (`gcsectionskip_entrypoint_1`)
    uint16_t flagOrRotation; // 9 bits, degrees; in categories 7, 9 and 12 a height / 5
    uint32_t scale;          // 23 bits
    uint16_t nodeId;         // +0x10 bits 31..21: per-file node id; the game's finder compares `word >> 21`
    uint16_t nextNodeId;     // bits 20..10: id of the next node in this file's chain; 0 = none
    uint8_t unk10_9;         // 1 bit. Category 7: collision tests on; category 12: propId is a case code
    uint8_t unk10_8;         // 1 bit. The load sets it (`gspropsDll_entrypoint_3`); `gs/propmarker.c` tests it
    uint8_t unk10_7;         // 1 bit. A trigger tests a diamond around it, not a square (`core2/triggerprop.c`)
    uint8_t unk10_6;         // 1 bit. Category 7: the volume is cut out of its group, not added to it
    uint8_t unk10_5;         // 1 bit. Categories 7, 9 and 12: the volume's radius is five times `radius`
    uint8_t unk10_4;         // 1 bit. Category 6: the spawned actor's `unk74_6`
    uint8_t unk10_3;         // bits 3..2. Category 6: the spawned actor's `unk7A_6`
    uint8_t unk10_1;         // bits 1..0. Categories 9 and 12: the volume's kind; category 6: bit 1 is the
                             // spawned actor's `unk70_0`
};

/**
 * The decomp's `GlSplineNode` (`include/gl/spline/funcs.h`): a 20-byte record with bit 0
 * of the halfword at `+0x06` set. `glsplineDll_entrypoint_0` copies these out of the
 * cubes as the nodes a path's
 * follower passes (`glsplinenode_entrypoint_1`). The members are the first view of each
 * of the struct's unions; its other views read the same bits.
 */
struct BTGlSplineNode {
    float t;
    uint16_t targetId;  // +0x04 bits 31..21
    uint8_t unk4_20;    // 1 bit
    uint8_t speedClass; // 2 bits
    uint8_t segFlags;   // 2 bits
    uint16_t pitch;     // 9 bits
    uint8_t unk4_4;     // 3 bits
    uint8_t type;       // 3 bits
    uint16_t animSeq;   // +0x08 bits 31..22
    uint16_t animTime;  // 11 bits
    uint8_t setAnim;    // 1 bit
    uint8_t unk8_9;     // 1 bit
    uint8_t unk8_8;     // 1 bit
    uint8_t unk8_0;     // 8 bits; the load writes the path's index over it
    uint16_t yaw;       // +0x0C bits 31..23
    uint16_t unkC_12;   // 11 bits
    uint16_t value;     // 11 bits
    uint8_t isEvent;    // 1 bit
    uint16_t id;        // +0x10 bits 31..21: the node id, at `BTNodeProp::nodeId`'s bits
    uint16_t unk10_9;   // 12 bits; the chain code reads the top 11 as a Prop's next node id
    uint8_t unk10_8;    // 1 bit
    uint8_t unk10_7;    // 1 bit
    uint8_t unk10_1;    // 6 bits
    uint8_t unk10_0;    // 1 bit
};

// A 20-byte record of a `0x0A` list: a `Prop` or a `GlSplineNode`, by bit 0 of `+0x06`.
using BTSetupNode = std::variant<BTNodeProp, BTGlSplineNode>;

/**
 * The decomp's `PropPropRecord` (`include/gs/propprop.h`): Banjo-Kazooie's 12-byte `Prop`
 * union. Bit 0 of the flag word selects the marker variant, bit 1 the model one, and
 * neither the sprite one.
 */
struct BTProp {
    uint8_t kind; // 0 sprite, 1 model, 2 marker
    int16_t position[3];
    uint8_t unk8_5, unk8_4, unk8_3, unk8_2; // the shared flag bits above the discriminator
    uint16_t id;                            // index into `gs/proplookup.c`'s model or sprite table; 0 on a marker
    uint8_t scale;                          // model: flags 15..8;  sprite: word0 9..2
    uint8_t yaw, roll;                      // model only
    uint8_t padB_7;                         // model only: flags 7..6
    uint8_t rgbRemove[3], isMirrored, unk0_19, pad0_0; // sprite only
    uint16_t frame, unk8_10;                // sprite and marker only
    uint16_t pad0_19;                       // model only: word0 19..16
};

// The markers a cube's entry carries. A list's marker can be there with a count of zero.
// The game looks for a list's data marker whatever the count, and reads the records only
// behind it (`func_808000B8_gccubeDll`).
enum BTSetupCubeLayout : uint8_t {
    kCubeHasLists = 1 << 0,    // 0x03
    kCubeNodeMarker = 1 << 1,  // 0x0A, NodeProps
    kCubeOtherMarker = 1 << 2, // 0x06, the 12-byte nodes
    kCubePropMarker = 1 << 3,  // 0x08, Props
    kCubeNodeData = 1 << 4,    // 0x0B, the data marker of 0x0A
    kCubePropData = 1 << 5,    // 0x09, the data marker of 0x08
};

struct BTSetupCube {
    int32_t x, y, z;
    uint8_t layout = 0;        // BTSetupCubeLayout
    uint8_t nodePropCount = 0; // the u8 counts of the 0x0A and 0x08 lists
    uint8_t propCount = 0;
    std::vector<BTSetupNode> nodeProps;
    // BK's `OtherNode`, the 12-byte list a cube may carry under marker `0x06`. Kept as
    // bytes: no Tooie cube has one, and no code in the game reads it.
    std::vector<std::vector<uint8_t>> otherNodes;
    std::vector<BTProp> props;
};

struct BTSetupCameraNode {
    int32_t slot; // which slot of the list the node takes (`cadbmgrDll_entrypoint_2`)
    std::vector<BTSetupField> fields;
};

// One record of the light list. Its marker says which of the members it has.
struct BTSetupLightRecord {
    uint8_t marker;
    float position[3];   // 0x01
    float range[2];      // 0x01
    int32_t color[3];    // 0x01
    bool hasState;       // 0x01
    uint8_t state;       // Tooie's trailing 0x07 byte
    int32_t ambient[3];  // 0x05
    int32_t unk6[3];     // 0x06
    float direction[3];  // 0x09
    int32_t dirColor[3]; // 0x09
    int32_t unkA[3];     // 0x0A
};

class BTSetupData : public IParsedData {
  public:
    std::vector<uint8_t> mChunkOrder;
    bool mHasCubes = false;
    int32_t mCubeMin[3] = { 0, 0, 0 };
    int32_t mCubeMax[3] = { 0, 0, 0 };
    std::vector<BTSetupCube> mCubes;
    // The `14 s32` that may open chunk 0x06: the highest slot a camera node may take.
    // `cadbio_entrypoint_0` takes 0x7D when the word is not there, and
    // `cadbmgrDll_entrypoint_0` makes room for one more slot than the value.
    bool mHasUnk14 = false;
    int32_t mUnk14 = 0;
    std::vector<BTSetupCameraNode> mCameraNodes;
    // Chunk 0x07's two lists, with the file's s32 counts. The game reads no record when a
    // count is negative.
    bool mHasNodeProps = false;
    int32_t mNodePropCount = 0;
    std::vector<BTSetupNode> mNodeProps;
    bool mHasProps = false;
    int32_t mPropCount = 0;
    std::vector<BTProp> mProps;
    std::vector<std::vector<BTSetupLightRecord>> mLightLists; // one per chunk 0x04
    // What follows the 0x00 that ends the game's chunk loop. No code in the game reads it.
    std::vector<uint8_t> mTrailing;
};

class BTSetupBinaryExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTSetupCodeExporter : public BaseExporter {
    ExportResult Export(std::ostream& write, std::shared_ptr<IParsedData> data, std::string& entryName,
                        YAML::Node& node, std::string* replacement) override;
};

class BTSetupFactory : public BaseFactory {
  public:
    std::optional<std::shared_ptr<IParsedData>> parse(std::vector<uint8_t>& buffer, YAML::Node& data) override;
    inline std::unordered_map<ExportType, std::shared_ptr<BaseExporter>> GetExporters() override {
        return { REGISTER(Code, BTSetupCodeExporter) REGISTER(Header, Banjo::BanjoHeaderExporter)
                     REGISTER(Binary, BTSetupBinaryExporter) };
    }
};

} // namespace BT64
