#include "BTSetupFactory.h"

#include "Companion.h"
#include "spdlog/spdlog.h"
#include "utils/Decompressor.h"
#include "utils/TorchUtils.h"
#include <bt_zip/bt_setup.h>
#include <bt_zip/bt_unzip.h>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <stdexcept>

namespace BT64 {

namespace {

// Field widths inside a chunk-0x06 camera node (func_80800000_cadbio): f32[3] for 0x03
// to 0x05, f32[2] for 0x06 and 0x07, an s16 for 0x0A, and one f32 or s32 for each of
// the others.
const std::unordered_map<uint8_t, uint32_t> kCameraNodeFieldWidth = {
    { 0x02, 4 },  { 0x03, 12 }, { 0x04, 12 }, { 0x05, 12 }, { 0x06, 8 },  { 0x07, 8 },
    { 0x08, 4 },  { 0x09, 4 },  { 0x0A, 2 },  { 0x0B, 4 },  { 0x0C, 4 },  { 0x0D, 4 },
    { 0x0E, 4 },  { 0x0F, 4 },  { 0x10, 4 },  { 0x11, 4 },  { 0x12, 4 },  { 0x13, 4 },
};

constexpr uint32_t kNodePropSize = 20;
constexpr uint32_t kPropSize = 12;

/** Big-endian cursor over the decoded payload. */
struct Cur {
    const uint8_t* d;
    uint32_t n, p = 0;

    bool done() const {
        return p >= n;
    }
    uint8_t peek() const {
        return p < n ? d[p] : 0xFF;
    }
    uint8_t u8() {
        need(1);
        return d[p++];
    }
    uint16_t u16() {
        need(2);
        const uint16_t v = static_cast<uint16_t>((d[p] << 8) | d[p + 1]);
        p += 2;
        return v;
    }
    int32_t s32() {
        need(4);
        const int32_t v = (d[p] << 24) | (d[p + 1] << 16) | (d[p + 2] << 8) | d[p + 3];
        p += 4;
        return v;
    }
    float f32() {
        const int32_t v = s32();
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    }
    std::vector<uint8_t> take(uint32_t k) {
        need(k);
        std::vector<uint8_t> out(d + p, d + p + k);
        p += k;
        return out;
    }
    void need(uint32_t k) const {
        if (p + k > n) {
            throw std::runtime_error("setup payload ran out");
        }
    }
};

uint16_t BE16(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t BE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

/** The decomp's `Prop`: BK's `NodeProp`, at BK's bit positions up to `+0x10`. */
BTNodeProp ReadNodeProp(const std::vector<uint8_t>& b) {
    const uint16_t w6 = BE16(&b[6]);
    const uint32_t wC = BE32(&b[12]);
    BTNodeProp np{};
    for (int i = 0; i < 3; i++) {
        np.position[i] = static_cast<int16_t>(BE16(&b[i * 2]));
    }
    np.radius = static_cast<uint16_t>(w6 >> 7);
    np.category = static_cast<uint8_t>((w6 >> 1) & 0x3F);
    np.propId = BE16(&b[8]);
    np.unkA = b[10];
    np.unkB = b[11];
    np.flagOrRotation = static_cast<uint16_t>(wC >> 23);
    np.scale = wC & 0x7FFFFF;
    const uint32_t w10 = BE32(&b[16]);
    np.nodeId = static_cast<uint16_t>(w10 >> 21);
    np.nextNodeId = static_cast<uint16_t>((w10 >> 10) & 0x7FF);
    np.unk10_9 = static_cast<uint8_t>((w10 >> 9) & 1);
    np.unk10_8 = static_cast<uint8_t>((w10 >> 8) & 1);
    np.unk10_7 = static_cast<uint8_t>((w10 >> 7) & 1);
    np.unk10_6 = static_cast<uint8_t>((w10 >> 6) & 1);
    np.unk10_5 = static_cast<uint8_t>((w10 >> 5) & 1);
    np.unk10_4 = static_cast<uint8_t>((w10 >> 4) & 1);
    np.unk10_3 = static_cast<uint8_t>((w10 >> 2) & 3);
    np.unk10_1 = static_cast<uint8_t>(w10 & 3);
    return np;
}

/** The decomp's `GlSplineNode`: an f32 and four words of bit-fields. */
BTGlSplineNode ReadGlSplineNode(const std::vector<uint8_t>& b) {
    const uint32_t w0 = BE32(&b[0]);
    const uint32_t w4 = BE32(&b[4]);
    const uint32_t w8 = BE32(&b[8]);
    const uint32_t wC = BE32(&b[12]);
    const uint32_t w10 = BE32(&b[16]);
    BTGlSplineNode sn{};
    std::memcpy(&sn.t, &w0, 4);
    sn.targetId = static_cast<uint16_t>(w4 >> 21);
    sn.unk4_20 = static_cast<uint8_t>((w4 >> 20) & 1);
    sn.speedClass = static_cast<uint8_t>((w4 >> 18) & 3);
    sn.segFlags = static_cast<uint8_t>((w4 >> 16) & 3);
    sn.pitch = static_cast<uint16_t>((w4 >> 7) & 0x1FF);
    sn.unk4_4 = static_cast<uint8_t>((w4 >> 4) & 7);
    sn.type = static_cast<uint8_t>((w4 >> 1) & 7);
    sn.animSeq = static_cast<uint16_t>(w8 >> 22);
    sn.animTime = static_cast<uint16_t>((w8 >> 11) & 0x7FF);
    sn.setAnim = static_cast<uint8_t>((w8 >> 10) & 1);
    sn.unk8_9 = static_cast<uint8_t>((w8 >> 9) & 1);
    sn.unk8_8 = static_cast<uint8_t>((w8 >> 8) & 1);
    sn.unk8_0 = static_cast<uint8_t>(w8);
    sn.yaw = static_cast<uint16_t>(wC >> 23);
    sn.unkC_12 = static_cast<uint16_t>((wC >> 12) & 0x7FF);
    sn.value = static_cast<uint16_t>((wC >> 1) & 0x7FF);
    sn.isEvent = static_cast<uint8_t>(wC & 1);
    sn.id = static_cast<uint16_t>(w10 >> 21);
    sn.unk10_9 = static_cast<uint16_t>((w10 >> 9) & 0xFFF);
    sn.unk10_8 = static_cast<uint8_t>((w10 >> 8) & 1);
    sn.unk10_7 = static_cast<uint8_t>((w10 >> 7) & 1);
    sn.unk10_1 = static_cast<uint8_t>((w10 >> 1) & 0x3F);
    sn.unk10_0 = static_cast<uint8_t>(w10 & 1);
    return sn;
}

/** A 20-byte record: a `Prop`, or a `GlSplineNode` when bit 0 of the halfword at `+0x06` is set. */
BTSetupNode ReadNode(Cur& c) {
    const std::vector<uint8_t> b = c.take(kNodePropSize);
    if (BE16(&b[6]) & 1) {
        return ReadGlSplineNode(b);
    }
    return ReadNodeProp(b);
}

/**
 * BK's 12-byte `Prop` union. The flag word at `+0x0A` picks the variant, and each one
 * reads `word0` differently, so only the chosen variant's fields are filled.
 */
BTProp ReadProp(Cur& c) {
    const std::vector<uint8_t> b = c.take(kPropSize);
    const uint32_t w0 = BE32(&b[0]);
    const uint16_t flags = BE16(&b[10]);
    BTProp pr{};
    for (int i = 0; i < 3; i++) {
        pr.position[i] = static_cast<int16_t>(BE16(&b[4 + i * 2]));
    }
    pr.unk8_5 = static_cast<uint8_t>((flags >> 5) & 1);
    pr.unk8_4 = static_cast<uint8_t>((flags >> 4) & 1);
    pr.unk8_3 = static_cast<uint8_t>((flags >> 3) & 1);
    pr.unk8_2 = static_cast<uint8_t>((flags >> 2) & 1);
    pr.kind = (flags & 1) ? 2 : (((flags >> 1) & 1) ? 1 : 0);
    if (pr.kind != 1) { // marker and sprite share the frame fields
        pr.frame = static_cast<uint16_t>((flags >> 11) & 0x1F);
        pr.unk8_10 = static_cast<uint16_t>((flags >> 6) & 0x1F);
    }
    if (pr.kind == 1) { // ModelProp
        pr.id = static_cast<uint16_t>((w0 >> 20) & 0xFFF);
        pr.pad0_19 = static_cast<uint16_t>((w0 >> 16) & 0xF);
        pr.yaw = static_cast<uint8_t>(w0 >> 8);
        pr.roll = static_cast<uint8_t>(w0);
        pr.scale = static_cast<uint8_t>(flags >> 8);
        pr.padB_7 = static_cast<uint8_t>((flags >> 6) & 3);
    } else if (pr.kind == 0) { // SpriteProp
        pr.id = static_cast<uint16_t>((w0 >> 20) & 0xFFF);
        pr.unk0_19 = static_cast<uint8_t>((w0 >> 19) & 1);
        pr.rgbRemove[0] = static_cast<uint8_t>((w0 >> 16) & 7);
        pr.rgbRemove[1] = static_cast<uint8_t>((w0 >> 13) & 7);
        pr.rgbRemove[2] = static_cast<uint8_t>((w0 >> 10) & 7);
        pr.scale = static_cast<uint8_t>((w0 >> 2) & 0xFF);
        pr.isMirrored = static_cast<uint8_t>((w0 >> 1) & 1);
        pr.pad0_0 = static_cast<uint8_t>(w0 & 1);
    }
    // The marker variant's word0 is the runtime marker pointer, NULL in the file.
    return pr;
}


/** A marker-prefixed field block, closed by 0x00. */
std::vector<BTSetupField> ReadFields(Cur& c, const std::unordered_map<uint8_t, uint32_t>& widths, const char* what) {
    std::vector<BTSetupField> out;
    while (true) {
        const uint8_t m = c.u8();
        if (m == 0x00) {
            return out;
        }
        const auto it = widths.find(m);
        if (it == widths.end()) {
            throw std::runtime_error(std::string(what) + ": unknown marker");
        }
        BTSetupField f{ m, static_cast<uint8_t>(it->second == 2 ? 2 : 4), {} };
        for (uint32_t i = 0; i < it->second / f.elementSize; i++) {
            f.values.push_back(f.elementSize == 4 ? c.s32() : static_cast<int16_t>(c.u16()));
        }
        out.push_back(std::move(f));
    }
}

// BK's cube section, unchanged in Tooie.
void ReadCubeSection(Cur& c, BTSetupData& s, const std::string& symbol) {
    if (c.u8() != 0x01) {
        throw std::runtime_error("cube section inner marker");
    }
    for (int i = 0; i < 3; i++) {
        s.mCubeMin[i] = c.s32();
    }
    for (int i = 0; i < 3; i++) {
        s.mCubeMax[i] = c.s32();
    }
    s.mHasCubes = true;
    for (int32_t x = s.mCubeMin[0]; x <= s.mCubeMax[0]; x++) {
        for (int32_t y = s.mCubeMin[1]; y <= s.mCubeMax[1]; y++) {
            for (int32_t z = s.mCubeMin[2]; z <= s.mCubeMax[2]; z++) {
                BTSetupCube cube{ x, y, z };
                for (bool run = true; run;) {
                    const uint8_t m = c.u8();
                    switch (m) {
                        case 0x01:
                            run = false; // per-cube terminator
                            break;
                        case 0x00:
                            c.take(24); // padding: two groups of three words
                            break;
                        case 0x02:
                            c.take(12); // one group of three words
                            break;
                        case 0x03: {
                            cube.layout |= kCubeHasLists;
                            const uint8_t kind = c.peek();
                            if (kind == 0x0A) {
                                cube.layout |= kCubeNodeMarker;
                                c.u8();
                                cube.nodePropCount = c.u8();
                                if (c.peek() == 0x0B) {
                                    cube.layout |= kCubeNodeData;
                                    c.u8();
                                    for (uint8_t i = 0; i < cube.nodePropCount; i++) {
                                        cube.nodeProps.push_back(ReadNode(c));
                                    }
                                }
                                // The marker is expected with a count above zero and only then.
                                if (((cube.layout & kCubeNodeData) != 0) != (cube.nodePropCount > 0)) {
                                    SPDLOG_WARN("[BT64::Setup] {}: a cube's 0x0A list counts {} and has {} data marker",
                                                symbol, static_cast<uint32_t>(cube.nodePropCount),
                                                (cube.layout & kCubeNodeData) ? "a" : "no");
                                }
                            } else if (kind == 0x06) {
                                cube.layout |= kCubeOtherMarker;
                                c.u8();
                                const uint8_t count = c.u8();
                                if (count > 0) {
                                    c.u8(); // data marker, 0x07
                                }
                                for (uint8_t i = 0; i < count; i++) {
                                    cube.otherNodes.push_back(c.take(kPropSize));
                                }
                            }
                            if (c.peek() == 0x08) {
                                cube.layout |= kCubePropMarker;
                                c.u8();
                                cube.propCount = c.u8();
                                if (c.peek() == 0x09) {
                                    cube.layout |= kCubePropData;
                                    c.u8();
                                    for (uint8_t i = 0; i < cube.propCount; i++) {
                                        cube.props.push_back(ReadProp(c));
                                    }
                                }
                                if (((cube.layout & kCubePropData) != 0) != (cube.propCount > 0)) {
                                    SPDLOG_WARN("[BT64::Setup] {}: a cube's 0x08 list counts {} and has {} data marker",
                                                symbol, static_cast<uint32_t>(cube.propCount),
                                                (cube.layout & kCubePropData) ? "a" : "no");
                                }
                            }
                            break;
                        }
                        default:
                            throw std::runtime_error("cube marker");
                    }
                }
                s.mCubes.push_back(std::move(cube));
            }
        }
    }
    if (c.peek() == 0x00) {
        c.u8(); // section end
    }
}

// Chunk 0x06: the camera node list.
void ReadCameraNodes(Cur& c, BTSetupData& s) {
    if (c.peek() == 0x14) { // optional
        c.u8();
        s.mHasUnk14 = true;
        s.mUnk14 = c.s32();
    }
    while (c.peek() == 0x01) {
        c.u8();
        BTSetupCameraNode n;
        n.slot = c.s32();
        n.fields = ReadFields(c, kCameraNodeFieldWidth, "camera node");
        s.mCameraNodes.push_back(std::move(n));
    }
    if (c.u8() != 0x00) {
        throw std::runtime_error("camera node list not closed");
    }
}

// Chunk 0x07: the file-level pair of prop lists, under the markers BK uses per cube
// (0x0A the NodeProps, 0x08 the Props) with an s32 count instead of BK's u8. Either list
// may be missing (func_80800230_gccubeDll).
void ReadRecords(Cur& c, BTSetupData& s, const std::string& symbol) {
    if (c.peek() == 0x0A) {
        c.u8();
        s.mHasNodeProps = true;
        s.mNodePropCount = c.s32();
        for (int32_t i = 0; i < s.mNodePropCount; i++) {
            s.mNodeProps.push_back(ReadNode(c));
        }
    } else {
        SPDLOG_WARN("[BT64::Setup] {}: chunk 07 has no 0x0A list", symbol);
    }
    if (c.peek() == 0x08) {
        c.u8();
        s.mHasProps = true;
        s.mPropCount = c.s32();
        for (int32_t i = 0; i < s.mPropCount; i++) {
            s.mProps.push_back(ReadProp(c));
        }
    }
    if (s.mNodePropCount < 0 || s.mPropCount < 0) {
        SPDLOG_WARN("[BT64::Setup] {}: chunk 07 has a negative count: {} and {}", symbol, s.mNodePropCount,
                    s.mPropCount);
    }
    if (c.peek() == 0x01) {
        c.u8(); // list terminator
    }
}

// The `04 s32[3]` that follows several of the light list's markers.
void ReadLightWords(Cur& c, int32_t out[3]) {
    if (c.u8() != 0x04) {
        throw std::runtime_error("light list 04 marker");
    }
    for (int i = 0; i < 3; i++) {
        out[i] = c.s32();
    }
}

// Chunk 0x04: the light list, record by record (gclightsDll_entrypoint_2). A light is
// BK's lighting entry plus Tooie's trailing 0x07 byte; a 0x00 closes the list.
void ReadLights(Cur& c, BTSetupData& s) {
    std::vector<BTSetupLightRecord> list;
    for (uint8_t m = c.u8(); m != 0x00; m = c.u8()) {
        BTSetupLightRecord r{};
        r.marker = m;
        switch (m) {
            case 0x01:
                if (c.u8() != 0x02) {
                    throw std::runtime_error("light position marker");
                }
                for (int i = 0; i < 3; i++) {
                    r.position[i] = c.f32();
                }
                if (c.u8() != 0x03) {
                    throw std::runtime_error("light range marker");
                }
                for (int i = 0; i < 2; i++) {
                    r.range[i] = c.f32();
                }
                ReadLightWords(c, r.color);
                if (c.peek() == 0x07) {
                    c.u8();
                    r.hasState = true;
                    r.state = c.u8();
                }
                break;
            case 0x05:
                ReadLightWords(c, r.ambient);
                break;
            case 0x06:
                ReadLightWords(c, r.unk6);
                break;
            case 0x08:
                break; // a light id taken and left blank
            case 0x09:
                if (c.u8() != 0x02) {
                    throw std::runtime_error("light direction marker");
                }
                for (int i = 0; i < 3; i++) {
                    r.direction[i] = c.f32();
                }
                ReadLightWords(c, r.dirColor);
                break;
            case 0x0A:
                ReadLightWords(c, r.unkA);
                break;
            default:
                throw std::runtime_error("light list marker");
        }
        list.push_back(r);
    }
    s.mLightLists.push_back(std::move(list));
}

void WriteNodeProp(LUS::BinaryWriter& writer, const BTNodeProp& np) {
    for (int i = 0; i < 3; i++) {
        writer.Write(np.position[i]);
    }
    writer.Write(np.radius);
    writer.Write(np.category);
    writer.Write(np.propId);
    writer.Write(np.unkA);
    writer.Write(np.unkB);
    writer.Write(np.flagOrRotation);
    writer.Write(np.scale);
    writer.Write(np.nodeId);
    writer.Write(np.nextNodeId);
    writer.Write(np.unk10_9);
    writer.Write(np.unk10_8);
    writer.Write(np.unk10_7);
    writer.Write(np.unk10_6);
    writer.Write(np.unk10_5);
    writer.Write(np.unk10_4);
    writer.Write(np.unk10_3);
    writer.Write(np.unk10_1);
}

void WriteGlSplineNode(LUS::BinaryWriter& writer, const BTGlSplineNode& sn) {
    writer.Write(sn.t);
    writer.Write(sn.targetId);
    writer.Write(sn.unk4_20);
    writer.Write(sn.speedClass);
    writer.Write(sn.segFlags);
    writer.Write(sn.pitch);
    writer.Write(sn.unk4_4);
    writer.Write(sn.type);
    writer.Write(sn.animSeq);
    writer.Write(sn.animTime);
    writer.Write(sn.setAnim);
    writer.Write(sn.unk8_9);
    writer.Write(sn.unk8_8);
    writer.Write(sn.unk8_0);
    writer.Write(sn.yaw);
    writer.Write(sn.unkC_12);
    writer.Write(sn.value);
    writer.Write(sn.isEvent);
    writer.Write(sn.id);
    writer.Write(sn.unk10_9);
    writer.Write(sn.unk10_8);
    writer.Write(sn.unk10_7);
    writer.Write(sn.unk10_1);
    writer.Write(sn.unk10_0);
}

// The record's bit 0 of `+0x06` goes first: 0 and a Prop follows, 1 and a GlSplineNode.
void WriteNode(LUS::BinaryWriter& writer, const BTSetupNode& node) {
    if (const auto* sn = std::get_if<BTGlSplineNode>(&node)) {
        writer.Write(static_cast<uint8_t>(1));
        WriteGlSplineNode(writer, *sn);
    } else {
        writer.Write(static_cast<uint8_t>(0));
        WriteNodeProp(writer, std::get<BTNodeProp>(node));
    }
}

void WriteProp(LUS::BinaryWriter& writer, const BTProp& pr) {
    writer.Write(pr.kind);
    for (int i = 0; i < 3; i++) {
        writer.Write(pr.position[i]);
    }
    writer.Write(pr.unk8_5);
    writer.Write(pr.unk8_4);
    writer.Write(pr.unk8_3);
    writer.Write(pr.unk8_2);
    writer.Write(pr.id);
    writer.Write(pr.scale);
    writer.Write(pr.yaw);
    writer.Write(pr.roll);
    writer.Write(pr.padB_7);
    for (int i = 0; i < 3; i++) {
        writer.Write(pr.rgbRemove[i]);
    }
    writer.Write(pr.isMirrored);
    writer.Write(pr.unk0_19);
    writer.Write(pr.pad0_0);
    writer.Write(pr.frame);
    writer.Write(pr.unk8_10);
    writer.Write(pr.pad0_19);
}

void WriteFields(LUS::BinaryWriter& writer, const std::vector<BTSetupField>& fields) {
    writer.Write(static_cast<uint32_t>(fields.size()));
    for (const auto& f : fields) {
        writer.Write(f.marker);
        writer.Write(static_cast<uint32_t>(f.values.size()));
        for (const int32_t v : f.values) {
            if (f.elementSize == 2) {
                writer.Write(static_cast<int16_t>(v));
            } else {
                writer.Write(v);
            }
        }
    }
}

// The marker, then the members that marker has.
void WriteLightRecord(LUS::BinaryWriter& writer, const BTSetupLightRecord& r) {
    writer.Write(r.marker);
    switch (r.marker) {
        case 0x01:
            for (int i = 0; i < 3; i++) {
                writer.Write(r.position[i]);
            }
            for (int i = 0; i < 2; i++) {
                writer.Write(r.range[i]);
            }
            for (int i = 0; i < 3; i++) {
                writer.Write(r.color[i]);
            }
            writer.Write(static_cast<uint32_t>(r.hasState ? 1 : 0));
            writer.Write(r.state);
            break;
        case 0x05:
            for (int i = 0; i < 3; i++) {
                writer.Write(r.ambient[i]);
            }
            break;
        case 0x06:
            for (int i = 0; i < 3; i++) {
                writer.Write(r.unk6[i]);
            }
            break;
        case 0x09:
            for (int i = 0; i < 3; i++) {
                writer.Write(r.direction[i]);
            }
            for (int i = 0; i < 3; i++) {
                writer.Write(r.dirColor[i]);
            }
            break;
        case 0x0A:
            for (int i = 0; i < 3; i++) {
                writer.Write(r.unkA[i]);
            }
            break;
        default:
            break; // 0x08 has none
    }
}

} // namespace

ExportResult BTSetupCodeExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw, std::string& entryName,
                                         YAML::Node& node, std::string* replacement) {
    const auto setup = std::static_pointer_cast<BTSetupData>(raw);
    const auto symbol = GetSafeNode(node, "symbol", entryName);
    const auto offset = GetSafeNode<uint32_t>(node, "offset");

    size_t lights = 0;
    for (const auto& list : setup->mLightLists) {
        for (const auto& r : list) {
            lights += r.marker == 0x01 ? 1 : 0;
        }
    }

    write << "// " << symbol << ": map setup, " << setup->mCameraNodes.size() << " camera nodes, "
          << setup->mCubes.size() << " cubes, " << setup->mNodeProps.size() << " node props, " << lights
          << " lights\n\n";
    return offset;
}

ExportResult BTSetupBinaryExporter::Export(std::ostream& write, std::shared_ptr<IParsedData> raw,
                                           std::string& entryName, YAML::Node& node, std::string* replacement) {
    auto writer = LUS::BinaryWriter();
    const auto s = std::static_pointer_cast<BTSetupData>(raw);

    WriteHeader(writer, Torch::ResourceType::BTSetup, 0);

    writer.Write(static_cast<uint32_t>(s->mChunkOrder.size()));
    for (const uint8_t t : s->mChunkOrder) {
        writer.Write(t);
    }

    writer.Write(static_cast<uint32_t>(s->mHasCubes ? 1 : 0));
    for (int i = 0; i < 3; i++) {
        writer.Write(s->mCubeMin[i]);
    }
    for (int i = 0; i < 3; i++) {
        writer.Write(s->mCubeMax[i]);
    }
    writer.Write(static_cast<uint32_t>(s->mCubes.size()));
    for (const auto& cube : s->mCubes) {
        writer.Write(cube.x);
        writer.Write(cube.y);
        writer.Write(cube.z);
        writer.Write(cube.layout);
        // A list's records are there only behind its data marker.
        writer.Write(static_cast<uint32_t>(cube.nodePropCount));
        for (const auto& np : cube.nodeProps) {
            WriteNode(writer, np);
        }
        writer.Write(static_cast<uint32_t>(cube.otherNodes.size()));
        for (const auto& on : cube.otherNodes) {
            writer.Write(reinterpret_cast<char*>(const_cast<uint8_t*>(on.data())), on.size());
        }
        writer.Write(static_cast<uint32_t>(cube.propCount));
        for (const auto& pr : cube.props) {
            WriteProp(writer, pr);
        }
    }

    writer.Write(static_cast<uint32_t>(s->mHasUnk14 ? 1 : 0));
    writer.Write(s->mUnk14);
    writer.Write(static_cast<uint32_t>(s->mCameraNodes.size()));
    for (const auto& n : s->mCameraNodes) {
        writer.Write(n.slot);
        WriteFields(writer, n.fields);
    }

    writer.Write(static_cast<uint32_t>(s->mHasNodeProps ? 1 : 0));
    writer.Write(s->mNodePropCount);
    for (const auto& np : s->mNodeProps) {
        WriteNode(writer, np);
    }
    writer.Write(static_cast<uint32_t>(s->mHasProps ? 1 : 0));
    writer.Write(s->mPropCount);
    for (const auto& pr : s->mProps) {
        WriteProp(writer, pr);
    }

    writer.Write(static_cast<uint32_t>(s->mLightLists.size()));
    for (const auto& list : s->mLightLists) {
        writer.Write(static_cast<uint32_t>(list.size()));
        for (const auto& r : list) {
            WriteLightRecord(writer, r);
        }
    }

    writer.Write(static_cast<uint32_t>(s->mTrailing.size()));
    for (const uint8_t t : s->mTrailing) {
        writer.Write(t);
    }

    writer.Finish(write);
    return std::nullopt;
}

std::optional<std::shared_ptr<IParsedData>> BTSetupFactory::parse(std::vector<uint8_t>& buffer, YAML::Node& node) {
    // The bytes arrive undecoded: a setup file is encrypted before it is compressed, so
    // the generic decompressor can't read it.
    auto [_, segment] = Decompressor::AutoDecode(node, buffer);

    const auto symbol = GetSafeNode<std::string>(node, "symbol");
    const auto assetIndex = GetSafeNode<uint32_t>(node, "bt_index");
    const uint32_t size = static_cast<uint32_t>(segment.size);

    if (size < 4) {
        SPDLOG_ERROR("[BT64::Setup] {}: only {} bytes", symbol, size);
        return std::nullopt;
    }

    const std::vector<uint8_t> plain = bt_decrypt_setup(segment.data, size, assetIndex);

    // What's underneath is an ordinary BTZIP blob.
    uint32_t inflatedSize = size;
    uint8_t* inflated = nullptr;
    try {
        inflated = bt_unzip(plain.data(), &inflatedSize);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("[BT64::Setup] {}: decrypted but wouldn't inflate: {}", symbol, e.what());
        return std::nullopt;
    }

    std::vector<uint8_t> data(inflated, inflated + inflatedSize);
    free(inflated);

    auto setup = std::make_shared<BTSetupData>();
    Cur c{ data.data(), inflatedSize };

    try {
        while (!c.done()) {
            const uint8_t chunk = c.u8();
            setup->mChunkOrder.push_back(chunk);
            if (chunk == 0x00) {
                break; // end of file
            }
            switch (chunk) {
                case 0x01:
                    ReadCubeSection(c, *setup, symbol);
                    break;
                case 0x02:
                case 0x05:
                    break; // carry nothing
                case 0x03:
                    // No code in the game reads this chunk: its loop has no branch for it.
                    if (c.peek() == 0x00) {
                        c.u8(); // camera node list, empty in every Tooie file
                    } else {
                        throw std::runtime_error("non-empty camera list");
                    }
                    break;
                case 0x04:
                    ReadLights(c, *setup);
                    break;
                case 0x06:
                    ReadCameraNodes(c, *setup);
                    break;
                case 0x07:
                    ReadRecords(c, *setup, symbol);
                    break;
                default:
                    throw std::runtime_error("unknown chunk");
            }
        }
        // The game's loop ends at the 0x00. What follows it is kept unchanged.
        setup->mTrailing = c.take(inflatedSize - c.p);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("[BT64::Setup] {}: {} at 0x{:X} of 0x{:X}", symbol, e.what(), c.p, inflatedSize);
        return std::nullopt;
    }

    return setup;
}

} // namespace BT64
