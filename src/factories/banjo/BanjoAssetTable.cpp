#include "BanjoAssetTable.h"
#include "Companion.h"
#include "spdlog/spdlog.h"
#include <algorithm>
#include <thread>

namespace Banjo {

void PrewarmDecompressor(const std::vector<uint8_t>& buffer, const std::vector<DecompJob>& jobs, CompressionType type) {
    if (jobs.empty()) {
        return;
    }

    // Torch already runs us on a worker thread, so leave a core for the parent.
    const unsigned int hwThreads = std::thread::hardware_concurrency();
    const size_t numThreads = hwThreads > 1 ? hwThreads - 1 : 1u;
    SPDLOG_INFO("Pre-decompressing {} assets using {} threads", jobs.size(), numThreads);

    auto decompRange = [&](size_t start, size_t end) {
        for (size_t j = start; j < end; j++) {
            try {
                Decompressor::Decode(buffer, jobs[j].offset, type, jobs[j].size);
            } catch (...) {}
        }
    };

    std::vector<std::thread> threads;
    const size_t chunk = (jobs.size() + numThreads - 1) / numThreads;
    for (size_t t = 0; t < numThreads; t++) {
        const size_t s = t * chunk;
        const size_t e = std::min(s + chunk, jobs.size());
        if (s < e) {
            threads.emplace_back(decompRange, s, e);
        }
    }
    for (auto& t : threads) {
        t.join();
    }
    SPDLOG_INFO("Pre-decompression complete");
}

void WriteAssetTableHeader(std::ostream& write, const std::string& symbol, const char* ctype,
                           const std::string* replacement) {
    if (Companion::Instance->IsOTRMode()) {
        write << "static const ALIGN_ASSET(2) char " << symbol << "[] = \"__OTR__" << (*replacement) << "\";\n\n";
        return;
    }

    write << "extern " << ctype << " " << symbol << "[];\n";
}

void WriteAssetManifest(LUS::BinaryWriter& writer, const std::unordered_map<uint32_t, std::string>& symbolMap,
                        const std::vector<uint32_t>& emptySlotIds, const std::string* replacement,
                        const std::vector<uint32_t>& tableWords) {
    // Pull the o2r path prefix off the table's replacement path, e.g.
    // "assets/aBKAssetTable" -> "assets/"
    std::string prefix;
    if (replacement != nullptr) {
        const auto lastSlash = replacement->rfind('/');
        if (lastSlash != std::string::npos) {
            prefix = replacement->substr(0, lastSlash + 1);
        }
    }

    std::vector<std::pair<uint32_t, std::string>> entries;
    entries.reserve(symbolMap.size() + emptySlotIds.size());
    size_t payloadSize = 4;

    for (const auto& [id, symbol] : symbolMap) {
        std::string fullPath = prefix + symbol;
        payloadSize += 4 + 4 + fullPath.size();
        entries.emplace_back(id, std::move(fullPath));
    }
    for (const uint32_t id : emptySlotIds) {
        payloadSize += 4 + 4; // id + zero-length path
        entries.emplace_back(id, std::string());
    }
    if (!tableWords.empty()) {
        payloadSize += 4 + 4 * tableWords.size();
    }

    writer.Write(static_cast<uint32_t>(payloadSize));
    writer.Write(static_cast<uint32_t>(entries.size()));
    for (const auto& [id, fullPath] : entries) {
        writer.Write(id);
        writer.Write(fullPath);
    }
    if (!tableWords.empty()) {
        writer.Write(static_cast<uint32_t>(tableWords.size()));
        for (const uint32_t word : tableWords) {
            writer.Write(word);
        }
    }
}

} // namespace Banjo
