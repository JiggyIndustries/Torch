#pragma once

#include "utils/Decompressor.h"
#include <cstdint>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace LUS {
class BinaryWriter;
}

/**
 * Shared plumbing for the Banjo asset tables.
 *
 * Kazooie and Tooie disagree on how a table entry is packed and on what the type
 * field means, but the rest is the same: both ship one flat table of assets addressed
 * by index, both pull the payloads through zlib, and both need a manifest so the
 * runtime can turn an asset ID back into an archive path. That part lives here, and
 * BKAssetFactory and BTAssetFactory hold what differs.
 */
namespace Banjo {

/** One asset to warm the decompressor cache with. */
struct DecompJob {
    uint32_t offset; // absolute ROM offset
    uint32_t size;   // compressed size
};

/**
 * Decode every job once, in parallel, so the serial parse that follows mostly hits
 * an already-populated cache. Failures are swallowed: the serial pass reports them
 * with the context needed to make sense of them.
 */
void PrewarmDecompressor(const std::vector<uint8_t>& buffer, const std::vector<DecompJob>& jobs, CompressionType type);

/**
 * The asset table's header-file line: an __OTR__ path string in archive mode, a
 * plain extern otherwise.
 *
 * @param ctype element type of the emitted array, e.g. "BKAssetTableEntry"
 */
void WriteAssetTableHeader(std::ostream& write, const std::string& symbol, const char* ctype,
                           const std::string* replacement);

/**
 * Append the ID-to-path manifest to an asset table's archive blob.
 *
 * Layout: u32 payloadSize, u32 count, then per entry u32 assetId, s32 pathLen,
 * char path[pathLen]. Empty slots are carried as a zero-length path so the runtime
 * can tell "nothing here" apart from "not in the manifest".
 *
 * @param replacement the table's archive path; its directory becomes the prefix
 * @param tableWords if any, follow the entries as u32 count, u32 word[count]
 */
void WriteAssetManifest(LUS::BinaryWriter& writer, const std::unordered_map<uint32_t, std::string>& symbolMap,
                        const std::vector<uint32_t>& emptySlotIds, const std::string* replacement,
                        const std::vector<uint32_t>& tableWords = {});

} // namespace Banjo
