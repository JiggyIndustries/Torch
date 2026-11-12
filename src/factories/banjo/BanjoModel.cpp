#include "BanjoModel.h"

#include "spdlog/spdlog.h"
#include "utils/TorchUtils.h"
#include <algorithm>
#include <bit>

namespace Banjo {

namespace {

const std::unordered_map<std::string, uint8_t> kF3DTable = {
    { "G_VTX", 0x04 },     { "G_DL", 0x06 },      { "G_MTX", 0x01 },   { "G_ENDDL", 0xB8 },
    { "G_SETTIMG", 0xFD }, { "G_MOVEMEM", 0x03 }, { "G_TRI2", 0xB1 },  { "G_QUAD", 0xB5 },
};

const std::unordered_map<std::string, uint8_t> kF3DExTable = {
    { "G_VTX", 0x04 },     { "G_DL", 0x06 },      { "G_MTX", 0x01 },   { "G_ENDDL", 0xB8 },
    { "G_SETTIMG", 0xFD }, { "G_MOVEMEM", 0x03 }, { "G_TRI2", 0xB1 },  { "G_QUAD", 0xB5 },
};

const std::unordered_map<std::string, uint8_t> kF3DEx2Table = {
    { "G_VTX", 0x01 },     { "G_DL", 0xDE },      { "G_MTX", 0xDA },   { "G_ENDDL", 0xDF },
    { "G_SETTIMG", 0xFD }, { "G_MOVEMEM", 0xDC }, { "G_TRI2", 0x06 },  { "G_QUAD", 0x07 },
};

const std::unordered_map<std::string, uint8_t>& CurrentTable() {
    switch (Companion::Instance->GetGBIVersion()) {
        case GBIVersion::f3dex2:
            return kF3DEx2Table;
        case GBIVersion::f3dex:
        case GBIVersion::f3dexb:
            return kF3DExTable;
        default:
            return kF3DTable;
    }
}

} // namespace

uint8_t GBIOpcode(const char* command) {
    return CurrentTable().at(command);
}

std::vector<uint32_t> ModelSections::Offsets() const {
    std::vector<uint32_t> out;
    // section38 is left out: the normals it addresses sit inside the vertex list's span.
    for (const uint32_t v : { geoLayout, static_cast<uint32_t>(textureSetup), displayList, vertexSetup, unkHitbox,
                              animationSetup, collisionSetup, unk20, effectsSetup, unk28, animatedTexture, section30,
                              section34, section3C, section40 }) {
        if (v != 0) {
            out.push_back(v);
        }
    }
    return out;
}

bool ReadModelSections(LUS::BinaryReader& reader, ModelSections& out, uint32_t headerSize) {
    if (reader.ReadInt32() != kModelMagic) {
        return false;
    }
    /* 0x04 */ out.geoLayout = reader.ReadUInt32();
    /* 0x08 */ out.textureSetup = reader.ReadInt16();
    /* 0x0A */ out.geoType = reader.ReadInt16();
    /* 0x0C */ out.displayList = reader.ReadUInt32();
    /* 0x10 */ out.vertexSetup = reader.ReadUInt32();
    /* 0x14 */ out.unkHitbox = reader.ReadUInt32();
    /* 0x18 */ out.animationSetup = reader.ReadUInt32();
    /* 0x1C */ out.collisionSetup = reader.ReadUInt32();
    /* 0x20 */ out.unk20 = reader.ReadUInt32();
    /* 0x24 */ out.effectsSetup = reader.ReadUInt32();
    /* 0x28 */ out.unk28 = reader.ReadUInt32();
    /* 0x2C */ out.animatedTexture = reader.ReadUInt32();
    /* 0x30 */ const uint32_t word30 = reader.ReadUInt32();
    out.triCount = static_cast<uint16_t>(word30 >> 16);
    out.vertCount = static_cast<uint16_t>(word30 & 0xFFFF);
    if (headerSize <= 0x34) {
        return true; // Kazooie: the two counts are the reading that applies
    }
    out.section30 = word30;
    /* 0x34 */ out.section34 = reader.ReadUInt32();
    if (headerSize < kTooieModelHeaderSize) {
        return true;
    }
    /* 0x38 */ out.section38 = reader.ReadUInt32();
    /* 0x3C */ out.section3C = reader.ReadUInt32();
    /* 0x40 */ out.section40 = reader.ReadUInt32();
    /* 0x44 */ out.tooieTriCount = reader.ReadUInt16();
    /* 0x46 */ out.tooieVtxCount = reader.ReadUInt16();
    /* 0x48 */ out.unk48 = reader.ReadFloat();
    /* 0x4C */ out.unk4C = reader.ReadUInt32();
    return true;
}

uint32_t SectionEnd(const ModelSections& sections, uint32_t start, uint32_t modelEnd) {
    uint32_t end = modelEnd;
    for (const uint32_t candidate : sections.Offsets()) {
        if (candidate > start && candidate < end) {
            end = candidate;
        }
    }
    return end;
}

DisplayListScan ScanDisplayLists(LUS::BinaryReader& reader, const std::string& symbol) {
    DisplayListScan scan;
    scan.count = reader.ReadUInt32();
    scan.unk = reader.ReadUInt32();

    const uint8_t endDlOp = GBIOpcode("G_ENDDL");
    const uint8_t dlOp = GBIOpcode("G_DL");
    const uint32_t sectionBytes = scan.count * kGfxCmdSize;

    if (scan.count > 0) {
        scan.subListOffsets.emplace(0u);
    }
    scan.words.reserve(scan.count * 2);

    uint32_t offset = 0;
    while (offset < sectionBytes) {
        const uint32_t w0 = reader.ReadUInt32();
        const uint32_t w1 = reader.ReadUInt32();
        scan.words.push_back(w0);
        scan.words.push_back(w1);
        offset += kGfxCmdSize;
        const uint8_t opCode = w0 >> 24;

        if (opCode == endDlOp && offset != sectionBytes) {
            scan.subListOffsets.emplace(offset);
        }
        // A G_DL is not a sub-list boundary. It goes through segment 3 or 7, and neither
        // is the model (`kRenderModeSegment`), so the call selects a render mode and
        // returns. Sub-lists come from G_ENDDL alone.
        if (opCode == dlOp) {
            const uint32_t segment = SEGMENT_NUMBER(w1);
            if (segment != kRenderModeSegment && segment != kGlobalDLSegment) {
                SPDLOG_WARN("[Banjo] {} G_DL through segment {}, which is neither global list", symbol, segment);
            }
        }
    }
    return scan;
}

uint32_t MaxVertexReferenced(const std::vector<uint32_t>& words) {
    const uint8_t vtxOp = GBIOpcode("G_VTX");
    const bool isF3DEx2 = Companion::Instance->GetGBIVersion() == GBIVersion::f3dex2;
    uint32_t highest = 0;

    for (size_t i = 0; i + 1 < words.size(); i += 2) {
        const uint32_t w0 = words[i];
        const uint32_t w1 = words[i + 1];
        if (static_cast<uint8_t>(w0 >> 24) != vtxOp || SEGMENT_NUMBER(w1) != kVtxSegment) {
            continue;
        }
        // F3DEX2 puts the load count in bits 12-19; F3DEX in bits 10-15.
        const uint32_t n = isF3DEx2 ? ((w0 >> 12) & 0xFF) : ((w0 >> 10) & 0x3F);
        const uint32_t end = SEGMENT_OFFSET(w1) / kN64VtxSize + n;
        highest = std::max(highest, end);
    }
    return highest;
}

namespace {

uint32_t BeU32(const uint8_t* d, uint32_t p) {
    return (static_cast<uint32_t>(d[p]) << 24) | (static_cast<uint32_t>(d[p + 1]) << 16) |
           (static_cast<uint32_t>(d[p + 2]) << 8) | static_cast<uint32_t>(d[p + 3]);
}

uint16_t BeU16(const uint8_t* d, uint32_t p) {
    return static_cast<uint16_t>((static_cast<uint32_t>(d[p]) << 8) | d[p + 1]);
}

float BeF32(const uint8_t* d, uint32_t p) {
    return std::bit_cast<float>(BeU32(d, p));
}

/** Sections are 8-byte aligned throughout Tooie, geo commands included. */
uint32_t Align8(uint32_t v) {
    return (v + 7u) & ~7u;
}

/**
 * Decodes a command's fields and the offsets of the children it branches to (layouts in
 * `GeoCommand`). Returns false when the opcode can't be sized.
 *
 * `cmd.fields` is what the decoded fields cover. The caller pads it to 8 for the stride,
 * so `size - fields` is the padding. A command whose slots run past that sets `cmd.size`.
 */
bool GeoCommandShape(const uint8_t* d, uint32_t size, uint32_t p, uint32_t opcode, GeoCommand& cmd,
                     std::vector<int32_t>& children) {
    const uint32_t body = p + 8;
    auto room = [&](uint32_t n) { return body + n <= size; };
    auto s16 = [&](uint32_t at) { return static_cast<int16_t>(BeU16(d, at)); };
    auto s32 = [&](uint32_t at) { return static_cast<int32_t>(BeU32(d, at)); };
    // No model uses 0x05, 0x06, 0x07, 0x0E, 0x12, 0x15 or 0x17. The decomp's structs
    // size them and say where they branch; their bodies are kept whole rather than split
    // into fields.
    auto keepBody = [&](uint32_t n) { cmd.body.assign(d + body, d + body + n); };
    // `GeoCmd12.gfx_index` has six slots, and the file gives a 0x16 six as well.
    constexpr uint32_t kListSlots = 6;

    switch (opcode) {
        case 0x00: // UNK0
            if (!room(16)) {
                return false;
            }
            cmd.branchOffset = s16(body);
            cmd.doPitchRotate = s16(body + 2);
            for (int i = 0; i < 3; i++) {
                cmd.position[i] = BeF32(d, body + 4 + i * 4);
            }
            children.push_back(cmd.branchOffset);
            cmd.fields = 24;
            return true;
        case 0x01: // SORT
            if (!room(32)) {
                return false;
            }
            for (int i = 0; i < 3; i++) {
                cmd.point1[i] = BeF32(d, body + i * 4);
                cmd.point2[i] = BeF32(d, body + 12 + i * 4);
            }
            cmd.animMtxId = static_cast<int8_t>(d[body + 24]);
            cmd.flags = d[body + 25];
            cmd.branchOffset1 = s16(body + 26);
            cmd.branchOffset2 = s32(body + 28);
            children.push_back(cmd.branchOffset1);
            children.push_back(cmd.branchOffset2);
            cmd.fields = 40;
            return true;
        case 0x02: // BONE
            if (!room(4)) {
                return false;
            }
            cmd.branchOffset = d[body];
            cmd.animMtxId = static_cast<int8_t>(d[body + 1]);
            cmd.unkBoneInfo = BeU16(d, body + 2);
            children.push_back(cmd.branchOffset);
            cmd.fields = 12;
            return true;
        case 0x03: // LOADDL
            if (!room(4)) {
                return false;
            }
            cmd.gfxIndex.push_back(s16(body));
            cmd.triCount = BeU16(d, body + 2);
            cmd.fields = 12;
            return true;
        case 0x10: // TEXWRAP
            if (!room(4)) {
                return false;
            }
            cmd.mode = s32(body);
            cmd.fields = 12;
            return true;
        // The game's handlers for these are empty: the header is all it reads.
        case 0x04:
        case 0x09:
        case 0x0B:
        case 0x13:
        case 0x14:
            cmd.fields = 8;
            return true;
        case 0x06: // CALL: `GeoCmdCall`'s s32 branch_offset
            if (!room(4)) {
                return false;
            }
            cmd.branchOffset = s32(body);
            keepBody(4);
            children.push_back(cmd.branchOffset);
            cmd.fields = 12;
            return true;
        case 0x07: // LOADDL2
            if (!room(4)) {
                return false;
            }
            keepBody(4);
            cmd.fields = 12;
            return true;
        case 0x05: { // SKINNING: a run of u16 display-list offsets, closed by 0
            uint32_t n = 2;
            while (body + n + 2 <= size) {
                const uint16_t v = BeU16(d, body + n);
                n += 2;
                if (v == 0) {
                    break;
                }
            }
            keepBody(n);
            cmd.fields = 8 + n;
            return true;
        }
        case 0x08: // LOD
            if (!room(24)) {
                return false;
            }
            cmd.maxDistance = BeF32(d, body);
            cmd.minDistance = BeF32(d, body + 4);
            for (int i = 0; i < 3; i++) {
                cmd.position[i] = BeF32(d, body + 8 + i * 4);
            }
            cmd.branchOffset = s32(body + 20);
            children.push_back(cmd.branchOffset);
            cmd.fields = 32;
            return true;
        case 0x0A: // REFPOINT
            if (!room(16)) {
                return false;
            }
            cmd.index = s16(body);
            cmd.animMtxId = s16(body + 2);
            for (int i = 0; i < 3; i++) {
                cmd.point[i] = BeF32(d, body + 4 + i * 4);
            }
            cmd.fields = 24;
            return true;
        case 0x0C: { // SELECTOR
            if (!room(4)) {
                return false;
            }
            cmd.branchOffsetCount = s16(body);
            // The handler loops while `i < branch_offset_count`, so a negative count
            // reads no offsets.
            const uint32_t n = cmd.branchOffsetCount > 0 ? cmd.branchOffsetCount : 0;
            if (!room(4 + n * 4)) {
                return false;
            }
            cmd.index = s16(body + 2);
            for (uint32_t i = 0; i < n; i++) {
                cmd.branchOffsets.push_back(s32(body + 4 + i * 4));
                children.push_back(cmd.branchOffsets.back());
            }
            cmd.fields = 12 + n * 4;
            return true;
        }
        case 0x0D: // DRAWDIST
            if (!room(16)) {
                return false;
            }
            for (int i = 0; i < 3; i++) {
                cmd.min[i] = s16(body + i * 2);
                cmd.max[i] = s16(body + 6 + i * 2);
            }
            cmd.branchOffset = s16(body + 12);
            cmd.unk16 = s16(body + 14);
            children.push_back(cmd.branchOffset);
            cmd.fields = 24;
            return true;
        case 0x0E: // UNKE: `GeoCmdE`, its s16 branch_offset at 0x10
            if (!room(12)) {
                return false;
            }
            cmd.branchOffset = s16(body + 8);
            keepBody(12);
            children.push_back(cmd.branchOffset);
            cmd.fields = 20;
            return true;
        case 0x0F: { // CAMERA: `id_list` is `count` bytes
            if (!room(5)) {
                return false;
            }
            cmd.branchOffset = s16(body);
            cmd.count = d[body + 2];
            cmd.flags = d[body + 3];
            cmd.unkC = d[body + 4];
            if (!room(5u + cmd.count)) {
                return false;
            }
            cmd.idList.assign(d + body + 5, d + body + 5 + cmd.count);
            children.push_back(cmd.branchOffset);
            cmd.fields = 13 + cmd.count;
            return true;
        }
        case 0x11:
            if (!room(8)) {
                return false;
            }
            cmd.gfxIndex.push_back(s16(body));
            cmd.firstVertex = s16(body + 2);
            cmd.vertexCount = s16(body + 4);
            cmd.unk6 = s16(body + 6);
            cmd.fields = 16;
            return true;
        case 0x12: // `GeoCmd12`, the struct 0x18 has
            if (!room(40)) {
                return false;
            }
            keepBody(40);
            cmd.fields = 48;
            return true;
        case 0x15: { // `GeoCmd15`: s16 count, s16 unkA, then `count` four-byte entries
            if (!room(4)) {
                return false;
            }
            const int16_t count = s16(body);
            const uint32_t n = 4 + (count > 0 ? count : 0) * 4u;
            if (!room(n)) {
                return false;
            }
            keepBody(n);
            cmd.fields = 8 + n;
            return true;
        }
        case 0x17: // `GeoCmd17`
            if (!room(8)) {
                return false;
            }
            keepBody(8);
            cmd.fields = 16;
            return true;
        case 0x16: {
            if (!room(2)) {
                return false;
            }
            // Slot 0, then each slot after it up to the first zero: the handler's do-while.
            uint32_t n = 0;
            do {
                cmd.gfxIndex.push_back(s16(body + n * 2));
                n++;
            } while (room(n * 2 + 2) && BeU16(d, body + n * 2) != 0);
            // The fields are the list and the zero that ends it, when the file has one.
            cmd.fields = 8 + n * 2 + (room(n * 2 + 2) ? 2 : 0);
            const uint32_t slotsEnd = 8 + kListSlots * 2;
            if (cmd.fields < slotsEnd) {
                cmd.unreadSlots.emplace_back(cmd.fields, slotsEnd);
                cmd.size = Align8(slotsEnd);
            }
            return true;
        }
        case 0x18: {
            if (!room(40)) {
                return false;
            }
            // The same do-while, over the six slots the struct has.
            uint32_t n = 0;
            do {
                cmd.gfxIndex.push_back(s16(body + n * 2));
                n++;
            } while (n < kListSlots && BeU16(d, body + n * 2) != 0);
            for (uint32_t i = 0; i < n; i++) {
                cmd.lastLoadCount[i] = s16(body + 12 + i * 2);
                cmd.firstLoadCount[i] = s16(body + 24 + i * 2);
            }
            cmd.firstVertex = s16(body + 36);
            cmd.unk26 = s16(body + 38);
            // The zero that ends the list is read; the slots after it are not, and
            // neither are the counts of the slots the list does not use.
            if (n + 1 < kListSlots) {
                cmd.unreadSlots.emplace_back(8 + (n + 1) * 2, 8 + kListSlots * 2);
            }
            if (n < kListSlots) {
                cmd.unreadSlots.emplace_back(20 + n * 2, 20 + kListSlots * 2);
                cmd.unreadSlots.emplace_back(32 + n * 2, 32 + kListSlots * 2);
            }
            cmd.fields = 48;
            return true;
        }
        default:
            return false;
    }
}

} // namespace

std::vector<GeoCommand> WalkGeoLayout(const uint8_t* data, uint32_t size, uint32_t base, bool* unknownOpcode) {
    std::vector<GeoCommand> out;
    if (unknownOpcode != nullptr) {
        *unknownOpcode = false;
    }
    if (base + 8 > size) {
        return out;
    }

    // Offsets already visited, so a shared subtree is walked once rather than forever.
    std::unordered_map<uint32_t, bool> seen;
    std::vector<uint32_t> stack{ 0 };
    // A corrupt section could otherwise spin; no model comes close to this.
    constexpr uint32_t kMaxCommands = 200000;
    uint32_t guard = 0;

    while (!stack.empty() && guard < kMaxCommands) {
        guard++;
        const uint32_t local = stack.back();
        const uint32_t p = base + local;
        if (p > size || size - p < 8) {
            stack.pop_back();
            continue;
        }
        const uint32_t opcode = BeU32(data, p);
        const int32_t nextOffset = static_cast<int32_t>(BeU32(data, p + 4));

        // The offsets are signed, as the game's are; adding one as unsigned wraps to the
        // same place.
        stack.back() += static_cast<uint32_t>(nextOffset);
        if (nextOffset == 0) {
            stack.pop_back(); // end of this sublist, not of the section
        }
        if (seen.count(local) != 0) {
            continue;
        }

        GeoCommand cmd{};
        cmd.offset = local;
        cmd.opcode = opcode;
        cmd.nextOffset = nextOffset;
        std::vector<int32_t> children;
        if (!GeoCommandShape(data, size, p, opcode, cmd, children)) {
            if (unknownOpcode != nullptr) {
                *unknownOpcode = true;
            }
            continue;
        }
        cmd.size = std::max(cmd.size, Align8(cmd.fields));
        seen[local] = true;
        out.push_back(std::move(cmd));
        for (const int32_t child : children) {
            if (child != 0) {
                stack.push_back(local + static_cast<uint32_t>(child));
            }
        }
    }
    return out;
}

uint32_t TextureByteSize(uint16_t type, uint32_t width, uint32_t height) {
    switch (type & 0x00FF) {
        case 0x01:
            return 0x20 + width * height / 2; // CI4, 16-entry TLUT
        case 0x02:
            return 0x200 + width * height; // CI8, 256-entry TLUT
        case 0x04:
            return width * height * 2; // RGBA16
        case 0x08:
            return width * height * 4; // RGBA32
        case 0x10:
            return width * height; // IA8
        default:
            return 0;
    }
}

const char* TextureFormatName(uint16_t type) {
    switch (type & 0x00FF) {
        case 0x01:
            return "CI4";
        case 0x02:
            return "CI8";
        case 0x04:
            return "RGBA16";
        case 0x08:
            return "RGBA32";
        case 0x10:
            return "IA8";
        default:
            return nullptr;
    }
}

uint16_t TextureTlutColors(uint16_t type) {
    switch (type & 0x00FF) {
        case 0x01:
            return 0x10;
        case 0x02:
            return 0x100;
        default:
            return 0;
    }
}

} // namespace Banjo
