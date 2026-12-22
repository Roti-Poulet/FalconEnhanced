#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mod_entity.hpp"
#include "falcon/world/xp_orb.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace falcon {

// Every block of the world that is not what the generator makes: the player's changes, and where water has flowed. The terrain itself is not stored, only
// this difference: a world is its seed plus its edits, and a chunk that is made again (after it was out of range for long, or after the game was
// closed) gets its edits put back at once, from any thread.
//
// The edits live in region files beside the save (editsDirectory), 32 x 32 chunks each, and only the regions holding a chunk changed since the last save
// are written: an autosave costs what the player did since the last one, not the age of the world. A save from before those files (version 1, which kept
// every edit inside falcon_save.dat) is read by fromNbt and written again in the new form when the world is loaded.
class WorldEdits {
public:
    void set(int x, int y, int z, Block block);
    // The block an edit left at (x, y, z), or `fallback` when that cell was never edited.
    [[nodiscard]] Block get(int x, int y, int z, Block fallback) const;
    // Puts the edits of the chunk into it (the chunk is not shared with anyone yet, or its owner is the caller).
    void applyTo(ChunkPos pos, Chunk& chunk) const;
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t chunkCount() const;
    // Changed since the last toNbt() or fromNbt().
    [[nodiscard]] bool changed() const;

    // The version 1 form: every edit in one compound, a palette of block names ("oak_log[axis=y]") and, per chunk, an int array of (position, palette
    // index) pairs. Kept to read old saves (and to make one in a test); the game writes the region files now.
    [[nodiscard]] NbtTag toNbt(const BlockRegistry& registry);
    // Replaces the edits with what `tag` holds; false if it is not what toNbt() writes (a block name this game does not know is skipped). Every chunk
    // is then marked as needing a save, so a world ported from version 1 gets its region files written at once.
    bool fromNbt(const NbtTag& tag, const BlockRegistry& registry);

    // Writes the region files of the regions that hold a chunk changed since the last save (or load); "" or what went wrong. Everything else is left
    // on disk as it is, so writing a world costs what changed, not what the world holds.
    [[nodiscard]] std::string saveRegions(const std::filesystem::path& directory, const BlockRegistry& registry);
    // Replaces the edits with the region files of `directory` (none: there are no edits). A file that cannot be read is logged and skipped.
    bool loadRegions(const std::filesystem::path& directory, const BlockRegistry& registry, std::string& error);

private:
    // Reads one region file into chunks_ (the mutex is held).
    bool loadRegionFile(const std::filesystem::path& file, const BlockRegistry& registry);

    mutable std::mutex mutex_;
    // chunk -> (local position: x | z << 4 | (y - kMinY) << 8) -> the block's state
    std::unordered_map<ChunkPos, std::unordered_map<std::uint32_t, std::uint16_t>, ChunkPosHash> chunks_;
    // The chunks changed since they were last written to a region file (and all of them after a load from version 1).
    std::unordered_set<ChunkPos, ChunkPosHash> dirty_;
    bool changed_ = false;
};

// A status effect on the player as it is saved: the game's id without its namespace, the ticks it had left, its level and the HUD's two flags.
struct SavedEffect {
    std::string id;
    int duration = 0;
    int amplifier = 0;
    bool showIcon = true;
    bool ambient = false;
};

// What of the player is kept.
struct SavedPlayer {
    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f, pitch = 0.0f;
    bool flying = false;
    float health = 20.0f;
    int food = 20;
    float saturation = 5.0f;
    int level = 0;
    float progress = 0.0f;
    int selectedSlot = 0;
    int gameType = -1;  // -1: not stored
    // Player.getEnchantmentSeed / setEnchantmentSeed: the seed an enchanting table's three offers are made from. It belongs to the
    // world (the game keeps it on the player), and changes each time an offer is used. 0 with hasEnchantmentSeed false: a save made
    // before there was one.
    int enchantmentSeed = 0;
    bool hasEnchantmentSeed = false;
    std::vector<std::pair<int, ItemStack>> inventory;  // (slot, stack) of the non-empty slots
    std::vector<SavedEffect> effects;                 // the effects that were running (a save from before effects has none)
};

// A painting or an item frame hung on a block of a dimension: what it is, the block it was put down against, which way it looks, and
// what a frame holds. (A painting's entity is in the middle of what it covers, which is worked out from the block again when it is read.)
struct SavedHanging {
    std::string kind;     // "painting", "item_frame" or "glow_item_frame"
    std::string variant;  // a painting's picture ("kebab"); empty for a frame
    int x = 0, y = 0, z = 0;  // the block it was put down in: a painting's bottom left corner, or the cell in front of a frame's wall
    int facing = 0;       // 0 south, 1 west, 2 north, 3 east: the way it looks (Direction's 2D data value)
    int rotation = 0;     // a frame's item, in eighths of a turn
    ItemStack item;       // what a frame holds (empty for a painting)
};

// A boat that was put down in a dimension: what it is (its item/entity name, "oak_boat"), where, which way it points and how it was moving.
struct SavedBoat {
    std::string type;
    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    float deltaRotation = 0.0f;
};

// A minecart that was put down in a dimension: what it is ("minecart", "chest_minecart"), where, which way it points and how it was moving.
// The rail it stands on is read from the blocks again when it is loaded (it is part of the world's edits).
struct SavedMinecart {
    std::string type;
    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f;
    double vx = 0.0, vy = 0.0, vz = 0.0;
};

// A mod's own data for a world (falcon/game/mod_player.hpp is the player's half of the mod API): by mod id, a small key/value store of strings. It is
// saved with the world, in the file of the dimension it belongs to, so that what a mod has put down or how far it has got survives a reload. What a mod
// keeps between runs is not this: that stays in <game dir>/config/<modid>.json.
using ModWorldData = std::map<std::string, std::map<std::string, std::string>>;

// The shape a save writes the mod data in, so that a later Falcon can read it differently: 1 is a compound of mod ids, each a compound of key -> string.
// A save from before any of it has no "modData" at all, which reads as "nothing kept".
inline constexpr int kModDataVersion = 1;

// The caps on that data, so that one mod cannot make a world's save big: how many mods may keep data in one world, how long a mod id, a key and a value
// may be, how many keys one mod may hold and how many bytes of keys and values together. A store never grows past them, and what a file carries past
// them is left out as it is read.
inline constexpr std::size_t kMaxModDataMods = 64;
inline constexpr std::size_t kMaxModDataModIdBytes = 64;
inline constexpr std::size_t kMaxModDataKeys = 256;
inline constexpr std::size_t kMaxModDataKeyBytes = 96;
inline constexpr std::size_t kMaxModDataValueBytes = 2048;
inline constexpr std::size_t kMaxModDataBytes = 16 * 1024;

// One world's mod data while the world is open: what a mod writes to (through a host function) and what the save reads. The caps above are enforced
// here, so a mod that writes in a loop cannot grow a save without end.
class ModWorldStore {
public:
    // What set() did: a host function turns it into its own answer (ok, a refused value, a cap that was hit).
    enum class Result : std::uint8_t { Ok, Refused, Full };

    [[nodiscard]] const ModWorldData& data() const { return data_; }
    // A mod's value for a key; null when it has kept none.
    [[nodiscard]] const std::string* get(const std::string& mod, const std::string& key) const;
    [[nodiscard]] std::string value(const std::string& mod, const std::string& key, std::string fallback = {}) const;
    // Stores a value, replacing the one there was: Refused for an empty or too long mod id, key or value, Full for a mod that is already as big as it
    // may be (or for one more mod than a world holds).
    Result set(const std::string& mod, const std::string& key, std::string value);
    bool remove(const std::string& mod, const std::string& key);  // true if there was one
    // Everything one mod kept: a mod that starts the world over.
    void clear(const std::string& mod);
    [[nodiscard]] std::vector<std::string> keys(const std::string& mod) const;  // in order
    [[nodiscard]] std::size_t size(const std::string& mod) const;               // how many keys it has
    [[nodiscard]] std::size_t bytes(const std::string& mod) const;              // what its keys and values take
    [[nodiscard]] bool empty() const { return data_.empty(); }

    // The save's own form, and back: the store a dimension keeps when the player travels away from it, and the one a save is read into. What comes
    // back is put in through set(), so a file with more than a mod may hold is cut down to the caps rather than loaded whole.
    void load(const ModWorldData& data);

private:
    ModWorldData data_;
};

// One world's own save, <world folder>/falcon_save.dat: the player, the items lying about and the rest of it as NBT, and the block edits in the region
// files of editsDirectory. Version 1 kept everything in this one file; such a save is ported to the new form as it is loaded.
struct WorldSave {
    // 7: the maps of the dimension (their pixels and where they are); 6: the mods' own data for the world, and the mod entities a mod
    // asked to keep; 5: the experience orbs; 4: the minecarts; 3: the paintings and item frames ("hangings"). A save from before one
    // simply has none of it.
    static constexpr int kVersion = 7;
    bool hasPlayer = false;
    SavedPlayer player;
    std::vector<ItemEntity> items;
    std::vector<XpOrb> orbs;       // the experience orbs lying in this dimension (the game keeps them as entities, and saves them)
    std::vector<SavedBoat> boats;  // the boats the player put down in this dimension
    std::vector<SavedMinecart> minecarts;  // the minecarts the player put down in this dimension
    std::vector<SavedHanging> hangings;  // the paintings and item frames hung in this dimension
    std::map<std::string, std::string> gameRules;  // the game rules that differ from their defaults (/gamerule)
    int difficulty = -1;                           // -1: not stored
    std::map<std::string, std::int64_t> stats;     // the statistics ("custom/jump", "mined/stone", ...)
    std::vector<std::string> advancements;         // the advancements that are done ("story/mine_stone")
    ModWorldData modData;                          // what the mods keep for this dimension (a mod that generates a structure, or tracks its own progress)
    std::vector<SavedModEntity> modEntities;       // the mod entities that asked to be saved (world/mod_entity.hpp), in this dimension
    NbtTag mobs;                                   // the mobs and the chunks that had their animals (Mobs::toNbt); type End: none stored
    int dragonState = 0;                           // 0 the Ender Dragon has not been met, 1 it is in the End, 2 it was killed
    int dimension = 0;                             // the dimension the player is in: 0 Overworld, 1 Nether, 2 End
    long long dayTime = -1;                        // the time of day in ticks (world/day_cycle.hpp); -1: not stored (a world from before there was a clock)
    long long gameTime = 0;                        // the ticks the world has run
    // The weather (world/weather.hpp): what ServerLevelData keeps of it. The levels the frame draws are not stored: they ease towards
    // these again from the first tick. `hasWeather` false: a save from before there was weather (a clear sky, and the cycle picks a spell).
    bool hasWeather = false;
    bool weatherRaining = false;
    bool weatherThundering = false;
    int rainTime = 0;          // ticks until the rain turns over
    int thunderTime = 0;       // ticks until the thunder turns over
    int clearWeatherTime = 0;  // ticks of clear sky /weather asked for
    NbtTag containers;                             // what the chests, furnaces ... hold (BlockStorages::toNbt); type End: none stored
    NbtTag maps;                                   // the maps of this dimension (MapStore::toNbt); type End: none stored
    std::vector<std::pair<int, ItemStack>> enderChest;  // (slot, stack) of the player's ender chest
};

// An item stack as NBT ({id, count, damage, name, components}) and back (an item this game does not know gives an empty stack).
[[nodiscard]] NbtTag stackToNbt(const ItemStack& stack);
[[nodiscard]] ItemStack stackFromNbt(const NbtTag& tag);

// Where the block edits of the save `file` are kept: <world folder>/edits, edits_nether or edits_end (one directory for each dimension's save).
[[nodiscard]] std::filesystem::path editsDirectory(const std::filesystem::path& saveFile);

// Writes the save: the file (the NBT part) is written whole beside the old one and then swapped in, the previous copy kept as falcon_save.dat_old, and
// the region files of the changed chunks are written too. Returns "" or what went wrong.
[[nodiscard]] std::string writeWorldSave(const std::filesystem::path& file, const WorldSave& save, WorldEdits& edits, const BlockRegistry& registry);
// Reads it (falling back to the _old copy if the file is damaged). False, with `error` empty, when there is no save yet; false with a message when it
// is unreadable. A save of the older form (version 1) is ported to the new one here, as it is loaded.
[[nodiscard]] bool readWorldSave(const std::filesystem::path& file, WorldSave& save, WorldEdits& edits, const BlockRegistry& registry, std::string& error);

}  // namespace falcon
