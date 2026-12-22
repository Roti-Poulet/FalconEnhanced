#pragma once

// A world's LOD columns on disk. The LOD fill (WorldRenderer) generates the chunks of the "Real Terrain Distance" ring,
// keeps their compact summary and drops the chunk; this is where those summaries go, so a place is generated once and
// only once: the next time the player comes near it the columns are read back instead of being made again. That is the
// Distant Horizons model (its LOD database), with the same purpose: the near and middle field is the real terrain for
// nothing but a file read.
//
// The layout is deliberately dull: a region is 16 x 16 chunks and one file, `<world>/lod/r.<x>.<z>.lod`, holding a small
// header, a fixed index of the region's chunks (present or not) and then the raw bytes of each summary — the very struct
// the chunk workers make, its pictures already resolved — so a read is a memcpy and there is no parsing to get wrong. The
// whole folder is a cache: delete it and the only thing lost is the generation it held, so nothing here is versioned
// against the world save; the one thing it does check is the size of the struct and a format number.

#include "falcon/worldgen/lod_real.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace falcon::world {

class LodStore {
public:
    static constexpr int kRegionChunks = 16;  // a region is 16 x 16 chunks, like a chunk is 16 x 16 blocks
    static constexpr std::uint32_t kMagic = 0x444F4C46u;  // "FLOD"
    static constexpr std::uint32_t kFormat = 2;  // (2: LodRealColumn carries canopyCoverage)
    static constexpr std::uint32_t kSummaryBytes = static_cast<std::uint32_t>(sizeof(worldgen::LodChunkSummary));
    // The folder is a cache, so it is kept under a ceiling: the oldest region files go first (512 MB is about twelve 32-chunk
    // rings, or one 96-chunk ring; anything dropped comes back as a background fill, exactly as it did the first time).
    static constexpr std::uintmax_t kMaxBytes = 512ull * 1024ull * 1024ull;

    // `<world>/lod`. Reading works from the moment it is opened; writing only when `writable` (a test run does not fill the
    // player's world folder). Returns false and sets `error` if the folder cannot be made.
    bool open(const std::filesystem::path& worldDirectory, bool writable, std::string& error);
    void setWritable(bool writable) { writable_ = writable; }
    [[nodiscard]] bool readable() const { return !directory_.empty(); }
    [[nodiscard]] bool writable() const { return writable_; }
    [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }
    void close();  // write what is still pending (on the calling thread) and forget the folder

    // The summary stored for this chunk, or null. A summary still waiting to be written is newer than the file and wins.
    [[nodiscard]] std::shared_ptr<const worldgen::LodChunkSummary> read(ChunkPos pos) const;
    // Every summary of the chunk's region, in one file read: a region is 256 chunks, and reading them a chunk at a time
    // costs an open and an index parse each (the fill asks for hundreds a second). `hadFile` says whether the region had a
    // file at all. A region is a unit here so that a caller can keep its summaries and not ask again.
    [[nodiscard]] std::vector<std::shared_ptr<const worldgen::LodChunkSummary>> readRegionOf(ChunkPos pos, bool& hadFile) const;
    // (For a caller that wants to name a region itself.)
    [[nodiscard]] static std::pair<int, int> regionOfChunk(ChunkPos pos) { return {pos.x >> 4, pos.z >> 4}; }
    // Keep this summary to be written. The newest one for a chunk wins.
    void write(ChunkPos pos, std::shared_ptr<const worldgen::LodChunkSummary> summary);

    [[nodiscard]] std::size_t pendingRegions() const { return dirty_.size(); }
    [[nodiscard]] std::size_t pendingChunks() const;

    struct RegionWrite {
        std::filesystem::path path;
        std::string bytes;
        int chunks = 0;
    };
    // The bytes of one dirty region's whole file (existing entries merged in), or nothing when nothing is dirty. The
    // bytes are made on the calling thread; writeRegionFile() does the IO, so a worker may do it.
    [[nodiscard]] std::optional<RegionWrite> takeRegion();
    static bool writeRegionFile(const RegionWrite& region);

    struct Stats {
        long reads = 0;    // region files opened
        long hits = 0;     // summaries found
        long writes = 0;   // summaries kept for writing
        long regions = 0;  // region files written
    };
    [[nodiscard]] Stats stats() const { return stats_; }

private:
    struct RegionKey {
        int x = 0, z = 0;
        bool operator<(const RegionKey& other) const { return x != other.x ? x < other.x : z < other.z; }
    };
    struct Pending {
        std::map<int, std::shared_ptr<const worldgen::LodChunkSummary>> chunks;  // local index (lx + 16 * lz)
        bool seeded = false;  // the file's own entries have been read into `chunks` (so a write replaces the whole region)
    };
    [[nodiscard]] static RegionKey regionOf(ChunkPos pos);
    [[nodiscard]] static int localOf(ChunkPos pos);
    [[nodiscard]] std::filesystem::path pathOf(const RegionKey& region) const;
    [[nodiscard]] std::shared_ptr<const worldgen::LodChunkSummary> readFromFile(const RegionKey& region, int local) const;
    void seedFromFile(const RegionKey& region, Pending& pending) const;  // (every entry already in the region's file)
    void trimFolder() const;  // keep the cache under kMaxBytes: the oldest region files go first

    std::filesystem::path directory_;
    bool writable_ = false;
    std::map<RegionKey, Pending> dirty_;
    mutable Stats stats_;
};

}  // namespace falcon::world
