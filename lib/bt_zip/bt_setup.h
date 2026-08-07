#ifndef BT_SETUP_H
#define BT_SETUP_H

#include <cstdint>
#include <vector>

namespace BT64 {

/**
 * Undo the encryption Banjo-Tooie puts on its map setup files.
 *
 * The loader (gldbDll entrypoint_0) derives a seed from the asset's index,
 * turns it into a 16-byte PIF challenge, and hands that to the CIC-NUS-6105
 * security chip. The 16-byte response comes back as the cipher key, and the file
 * is a plain repeating-key XOR against its first 14 bytes:
 *
 *     seed        = assetIndex - 0x955
 *     challenge   = { rotr16(seed, 2j) & 0xFF, 0 } for j in 0..6, then 0x00, 0x02
 *     key         = cic6105(challenge)[0..13]
 *     plain[i]    = cipher[i] ^ key[i % 14]
 *
 * What comes out is an ordinary BTZIP blob, so the caller inflates it as usual.
 *
 * @param assetIndex the file's index in the asset table
 */
std::vector<uint8_t> bt_decrypt_setup(const uint8_t* data, size_t size, uint32_t assetIndex);

/** The 14-byte key for an asset index, exposed for tests and diagnostics. */
void bt_setup_key(uint32_t assetIndex, uint8_t out[14]);

} // namespace BT64

#endif // BT_SETUP_H
