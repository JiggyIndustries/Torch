#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <zlib.h>
#include "bt_unzip.h"

namespace BT64 {

static const char* zlibResultName(int result) {
    switch (result) {
        case Z_OK:
            return "Z_OK";
        case Z_STREAM_END:
            return "Z_STREAM_END";
        case Z_NEED_DICT:
            return "Z_NEED_DICT";
        case Z_ERRNO:
            return "Z_ERRNO";
        case Z_STREAM_ERROR:
            return "Z_STREAM_ERROR";
        case Z_DATA_ERROR:
            return "Z_DATA_ERROR";
        case Z_MEM_ERROR:
            return "Z_MEM_ERROR";
        case Z_BUF_ERROR:
            return "Z_BUF_ERROR";
        case Z_VERSION_ERROR:
            return "Z_VERSION_ERROR";
        default:
            return "UNKNOWN";
    }
}

/**
 * Implementation of bt_unzip as declared in bt_unzip.h
 */
uint8_t* bt_unzip(const uint8_t* in_buffer, uint32_t* size) {
    if (*size < 3) {
        throw std::runtime_error("Input buffer too small");
    }

    // The header rounds up to a multiple of 16, so it is an upper bound on the real
    // decompressed size rather than an exact figure. Allocate to it and report what
    // inflate produced.
    const uint32_t capacity = ((static_cast<uint32_t>(in_buffer[0]) << 8) | static_cast<uint32_t>(in_buffer[1])) * 16;

    if (capacity == 0) {
        *size = 0;
        return static_cast<uint8_t*>(malloc(1));
    }

    if (capacity > 8 * 1024 * 1024) {
        throw std::runtime_error("BTZIP expected size too large: " + std::to_string(capacity) +
                                 " bytes (compressed: " + std::to_string(*size) + ")");
    }

    auto* out_buffer = static_cast<uint8_t*>(malloc(capacity));
    memset(out_buffer, 0, capacity);

    z_stream stream;
    stream.zalloc = Z_NULL;
    stream.zfree = Z_NULL;
    stream.opaque = Z_NULL;
    stream.avail_in = static_cast<uInt>(*size - 2);
    stream.next_in = const_cast<Bytef*>(in_buffer + 2);
    stream.avail_out = static_cast<uInt>(capacity);
    stream.next_out = out_buffer;

    int result = inflateInit2(&stream, -15);
    if (result != Z_OK) {
        free(out_buffer);
        throw std::runtime_error(std::string("Failed to initialize zlib: ") + zlibResultName(result) +
                                 (stream.msg ? std::string(" (") + stream.msg + ")" : ""));
    }

    result = inflate(&stream, Z_FINISH);

    // Z_BUF_ERROR with the input drained means the stream ended without a final block
    // marker, which still leaves us the full payload.
    const bool success = (result == Z_STREAM_END) || (result == Z_BUF_ERROR && stream.avail_in == 0);
    const uint32_t produced = static_cast<uint32_t>(stream.total_out);

    inflateEnd(&stream);

    if (!success) {
        free(out_buffer);
        throw std::runtime_error(std::string("Decompression failed: ") + zlibResultName(result) +
                                 " compressed=" + std::to_string(*size) + " capacity=" + std::to_string(capacity) +
                                 " produced=" + std::to_string(produced));
    }

    // The header rounds up to 16, so anything more than 15 bytes short means we
    // decoded the wrong thing.
    if (produced + 16 <= capacity) {
        free(out_buffer);
        throw std::runtime_error("Decompressed size (" + std::to_string(produced) + ") falls short of the header's " +
                                 std::to_string(capacity) + " bytes");
    }

    *size = produced;
    return out_buffer;
}

} // namespace BT64
