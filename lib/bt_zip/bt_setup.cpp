#include "bt_setup.h"

#include <cstring>

namespace BT64 {

namespace {

// X-Scale's CIC-NUS-6105 challenge/response, the same tables emulators use.
const uint8_t kLut0[0x10] = { 0x4, 0x7, 0xa, 0x7, 0xe, 0x5, 0xe, 0x1, 0xc, 0xf, 0x8, 0xf, 0x6, 0x3, 0x6, 0x9 };
const uint8_t kLut1[0x10] = { 0x4, 0x1, 0xa, 0x7, 0xe, 0x5, 0xe, 0x1, 0xc, 0x9, 0x8, 0x5, 0x6, 0x3, 0xc, 0x9 };

constexpr uint32_t kSeedBias = 0x955;
constexpr size_t kKeyLength = 14;
constexpr size_t kChallengeBytes = 16;
constexpr size_t kNibbles = kChallengeBytes * 2;

void Cic6105(const uint8_t* chl, uint8_t* rsp, size_t len) {
    uint8_t key = 0xb;
    const uint8_t* lut = kLut0;
    for (size_t i = 0; i < len; i++) {
        rsp[i] = (key + 5 * chl[i]) & 0xf;
        key = lut[rsp[i]];
        const int sgn = (rsp[i] >> 3) & 0x1;
        const int mag = ((sgn == 1) ? ~rsp[i] : rsp[i]) & 0x7;
        int mod = (mag % 3 == 1) ? sgn : 1 - sgn;
        if (lut == kLut1 && (rsp[i] == 0x1 || rsp[i] == 0x9)) {
            mod = 1;
        }
        if (lut == kLut1 && (rsp[i] == 0xb || rsp[i] == 0xe)) {
            mod = 0;
        }
        lut = (mod == 1) ? kLut1 : kLut0;
    }
}

uint16_t RotR16(uint16_t v, unsigned n) {
    n &= 15;
    return static_cast<uint16_t>((v >> n) | (v << (16 - n)));
}

} // namespace

void bt_setup_key(uint32_t assetIndex, uint8_t out[kKeyLength]) {
    const uint16_t seed = static_cast<uint16_t>(assetIndex - kSeedBias);

    // The challenge the game writes into PIF RAM at 0x30: seven rotations of the
    // seed on even bytes, zero on the odd ones, and 0x02 in the command slot.
    uint8_t challenge[kChallengeBytes] = {};
    for (unsigned j = 0; j < 7; j++) {
        challenge[2 * j] = static_cast<uint8_t>(RotR16(seed, 2 * j) & 0xFF);
        challenge[2 * j + 1] = 0;
    }
    challenge[14] = 0;
    challenge[15] = 2;

    uint8_t nibbles[kNibbles];
    for (size_t i = 0; i < kChallengeBytes; i++) {
        nibbles[i * 2] = (challenge[i] >> 4) & 0xF;
        nibbles[i * 2 + 1] = challenge[i] & 0xF;
    }

    uint8_t response[kNibbles] = {};
    Cic6105(nibbles, response, kNibbles);

    for (size_t i = 0; i < kKeyLength; i++) {
        out[i] = static_cast<uint8_t>((response[i * 2] << 4) | response[i * 2 + 1]);
    }
}

std::vector<uint8_t> bt_decrypt_setup(const uint8_t* data, size_t size, uint32_t assetIndex) {
    uint8_t key[kKeyLength];
    bt_setup_key(assetIndex, key);

    std::vector<uint8_t> out(size);
    for (size_t i = 0; i < size; i++) {
        out[i] = static_cast<uint8_t>(data[i] ^ key[i % kKeyLength]);
    }
    return out;
}

} // namespace BT64
