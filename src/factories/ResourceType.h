#pragma once

namespace Torch {

enum class ResourceType {
    // Not set
    None = 0x00000000,

    // Common
    Archive = 0x4F415243,      // OARC (UNUSED)
    DisplayList = 0x4F444C54,  // ODLT
    Vertex = 0x4F565458,       // OVTX
    Matrix = 0x4F4D5458,       // OMTX
    Float = 0x4F464C54,        // OFLT
    Array = 0x4F415252,        // OARR
    Blob = 0x4F424C42,         // OBLB
    Texture = 0x4F544558,      // OTEX
    Lights = 0x46669697,       // LGTS
    Vec3f = 0x56433346,        // VC3F
    Vec3s = 0x56433353,        // VC3S
    GenericArray = 0x47415252, // GARR
    AssetArray = 0x41415252,   // AARR
    Viewport = 0x4F565054,     // OVPT

    // BK64
    BKSprite = 0x424B5350,         // BKSP
    BKAnimation = 0x424B414E,      // BKAN
    BKModel = 0x424B4D4F,          // BKMO
    BKDemoInput = 0x424B4449,      // BKDI
    BKDialog = 0x424B444C,         // BKDL
    BKMap = 0x424B4D50,            // BKMP
    BKGruntyQuestion = 0x424B4751, // BKGQ
    BKQuizQuestion = 0x424B5151,   // BKQQ
    BKSound = 0x424B534E,          // BKSN
    BKSoundBank = 0x424B5342,      // BKSB
    BKMusic = 0x424B4D55,          // BKMU

    // BT64
    BTQuizQuestion = 0x42545151, // BTQQ
    BTModel = 0x42544D4F,        // BTMO
    BTSprite = 0x42545350,       // BTSP
    BTAudio = 0x42544155,        // BTAU
    BTTexture = 0x42545458,      // BTTX
    BTSetup = 0x42545345,        // BTSE
    BTScript = 0x42545343,       // BTSC
    BTSoundfont = 0x42545346,    // BTSF
    BTSound = 0x4254534E,        // BTSN
    BTSample = 0x4254534D,       // BTSM
    BTPalette = 0x4254504C,      // BTPL
};
} // namespace Torch
