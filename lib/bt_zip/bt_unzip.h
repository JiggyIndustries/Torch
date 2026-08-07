#ifndef BT_UNZIP_H
#define BT_UNZIP_H

#include <cstdint>

namespace BT64 {

/**
 * Decompresses a buffer with a Banjo-Tooie header format.
 *
 * Tooie drops Kazooie's 0x1172 magic and the 32-bit length. A compressed asset is
 * a big-endian u16 holding the decompressed size divided by 16 (rounded up),
 * immediately followed by a raw deflate stream. The game's decompressor skips the
 * two bytes and hands the rest to inflate (core2/inflate.c).
 *
 * @param in_buffer Input compressed data, starting at the u16 size header
 * @param size Size of the buffer (input as compressed size, output as decompressed size)
 * @return Decompressed data, allocated with malloc; caller owns it
 * @throws std::runtime_error if decompression fails
 */
uint8_t* bt_unzip(const uint8_t* in_buffer, uint32_t* size);

} // namespace BT64

#endif // BT_UNZIP_H
