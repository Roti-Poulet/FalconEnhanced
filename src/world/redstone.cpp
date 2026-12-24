#include "falcon/world/redstone.hpp"

#include "falcon/world/dispenser.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <initializer_list>
#include <limits>

namespace falcon {

namespace {

constexpr int kE = 0, kW = 1, kU = 2, kD = 3, kS = 4, kN = 5;  // the Face order: +X, -X, +Y, -Y, +Z, -Z
constexpr double kPi = 3.14159265358979323846;
constexpr int kDx[6] = {1, -1, 0, 0, 0, 0}, kDy[6] = {0, 0, 1, -1, 0, 0}, kDz[6] = {0, 0, 0, 0, 1, -1};
constexpr const char* kFaceName[6] = {"east", "west", "up", "down", "south", "north"};
constexpr int kHorizontal[4] = {kN, kE, kS, kW};
// A horizontal face turned 90° clockwise / counter-clockwise (north -> east -> south -> west -> north).
constexpr int kRightTurn[6] = {kS, kN, 0, 0, kW, kE};   // index by face: E->S, W->N, S->W, N->E
constexpr int kLeftTurn[6] = {kN, kS, 0, 0, kE, kW};    // E->N, W->S, S->E, N->W
int opp(int face) { return face ^ 1; }

// Holds the world's batch open for as long as it lives (see Redstone::Host::beginBatch).
struct BatchScope {
    const std::function<void()>& end;
    BatchScope(const std::function<void()>& begin, const std::function<void()>& endFn) : end(endFn) {
        if (begin) begin();
    }
    ~BatchScope() {
        if (end) end();
    }
    BatchScope(const BatchScope&) = delete;
    BatchScope& operator=(const BatchScope&) = delete;
};

// The six directions as offsets, three ways: one cell along `face` from a place, `n` cells along it, and the face a one-cell offset is.
std::array<int, 3> unit(int face) { return {kDx[face], kDy[face], kDz[face]}; }
std::array<int, 3> step(const std::array<int, 3>& from, int face, int n) {
    return {from[0] + kDx[face] * n, from[1] + kDy[face] * n, from[2] + kDz[face] * n};
}
int faceOfVector(const std::array<int, 3>& v) {
    for (int d = 0; d < 6; ++d) {
        if (kDx[d] == v[0] && kDy[d] == v[1] && kDz[d] == v[2]) return d;
    }
    return -1;
}

bool startsWith(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }
bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// The sound family of a door, trapdoor or gate by what it is made of: "block.wooden_door.open", "block.iron_trapdoor.close", "block.fence_gate.open" ...
std::string openSound(const std::string& name, const char* what, bool open) {
    std::string family = "wooden";
    if (name.find("iron") != std::string::npos) family = "iron";
    else if (name.find("copper") != std::string::npos) family = "copper";
    else if (startsWith(name, "bamboo")) family = "bamboo_wood";
    else if (startsWith(name, "cherry")) family = "cherry_wood";
    else if (startsWith(name, "crimson") || startsWith(name, "warped")) family = "nether_wood";
    std::string kind = what;
    if (kind == "fence_gate") return std::string("block.") + (family == "wooden" ? "" : family + "_") + "fence_gate." + (open ? "open" : "close");
    return "block." + family + "_" + kind + (open ? ".open" : ".close");
}

// ---------------------------------------------------------------------------------------------------------------
// The note block's instrument.
//
// NoteBlockInstrument is a property of the *block*, not of its states: the game sets it where each block is defined (Blocks' static
// initialiser, and the lambdas that build a dyed family), so it is not in the exported data and has to be a table here. This is that
// assignment read out of 26.3's Blocks.class. The stairs, slabs and walls are left out because the game builds them by copying the block
// they are made of (Properties.ofFullCopy), so their name is stripped back to it below; the dyed families are built by one properties
// function each, and the instrument that function sets is the one given here (wool and carpet a guitar, stained glass and its panes a hat,
// terracotta and concrete a bass drum, concrete powder a snare); the four copper blocks are the trumpet of their weathering, from the
// lambda that switches on WeatheringCopper.WeatherState. Anything not named is the harp, which is the game's default.
struct InstrumentTable {
    std::map<std::string_view, std::string_view> byName;

    InstrumentTable() {
        add("banjo",
            "hay_block ");
        add("basedrum",
            "andesite basalt bedrock blackstone blast_furnace brain_coral_block bricks bubble_coral_block calcite "
            "chiseled_nether_bricks chiseled_quartz_block chiseled_red_sandstone chiseled_resin_bricks "
            "chiseled_sandstone chiseled_stone_bricks cinnabar coal_block coal_ore cobblestone cracked_nether_bricks "
            "cracked_stone_bricks creaking_heart crimson_nylium crying_obsidian cut_red_sandstone cut_sandstone "
            "dark_prismarine dead_brain_coral dead_brain_coral_block dead_brain_coral_fan dead_brain_coral_wall_fan "
            "dead_bubble_coral dead_bubble_coral_block dead_bubble_coral_fan dead_bubble_coral_wall_fan "
            "dead_fire_coral dead_fire_coral_block dead_fire_coral_fan dead_fire_coral_wall_fan dead_horn_coral "
            "dead_horn_coral_block dead_horn_coral_fan dead_horn_coral_wall_fan dead_tube_coral dead_tube_coral_block "
            "dead_tube_coral_fan dead_tube_coral_wall_fan deepslate diamond_ore diorite dispenser dripstone_block "
            "dropper emerald_ore enchanting_table end_portal_frame end_stone end_stone_bricks ender_chest "
            "fire_coral_block furnace gold_ore granite horn_coral_block iron_ore lapis_ore magma_block "
            "mossy_cobblestone mossy_stone_bricks mud_bricks nether_brick_fence nether_bricks nether_gold_ore "
            "nether_quartz_ore netherrack observer obsidian petrified_oak_slab pointed_dripstone polished_andesite "
            "polished_basalt polished_blackstone_pressure_plate polished_diorite polished_granite prismarine "
            "prismarine_bricks purpur_block purpur_pillar quartz_block quartz_pillar raw_copper_block raw_gold_block "
            "raw_iron_block red_nether_bricks red_sandstone redstone_ore reinforced_deepslate resin_block "
            "resin_bricks respawn_anchor sandstone smoker smooth_quartz smooth_red_sandstone smooth_sandstone "
            "smooth_stone spawner stone stone_bricks stone_pressure_plate stonecutter sulfur sulfur_spike terracotta "
            "trial_spawner tube_coral_block tuff vault warped_nylium ");
        add("bass",
            "acacia_door acacia_fence acacia_fence_gate acacia_hanging_sign acacia_planks acacia_pressure_plate "
            "acacia_shelf acacia_sign acacia_trapdoor acacia_wall_hanging_sign acacia_wall_sign acacia_wood "
            "bamboo_door bamboo_fence bamboo_fence_gate bamboo_hanging_sign bamboo_mosaic bamboo_planks "
            "bamboo_pressure_plate bamboo_shelf bamboo_sign bamboo_trapdoor bamboo_wall_hanging_sign bamboo_wall_sign "
            "barrel bee_nest beehive birch_door birch_fence birch_fence_gate birch_hanging_sign birch_planks "
            "birch_pressure_plate birch_shelf birch_sign birch_trapdoor birch_wall_hanging_sign birch_wall_sign "
            "birch_wood bookshelf brown_mushroom_block campfire cartography_table cherry_door cherry_fence "
            "cherry_fence_gate cherry_hanging_sign cherry_planks cherry_pressure_plate cherry_shelf cherry_sign "
            "cherry_trapdoor cherry_wall_hanging_sign cherry_wall_sign cherry_wood chest chiseled_bookshelf composter "
            "crafting_table crimson_door crimson_fence crimson_fence_gate crimson_hanging_sign crimson_hyphae "
            "crimson_planks crimson_pressure_plate crimson_shelf crimson_sign crimson_trapdoor "
            "crimson_wall_hanging_sign crimson_wall_sign dark_oak_door dark_oak_fence dark_oak_fence_gate "
            "dark_oak_hanging_sign dark_oak_planks dark_oak_pressure_plate dark_oak_shelf dark_oak_sign "
            "dark_oak_trapdoor dark_oak_wall_hanging_sign dark_oak_wall_sign dark_oak_wood daylight_detector "
            "fletching_table jukebox jungle_door jungle_fence jungle_fence_gate jungle_hanging_sign jungle_planks "
            "jungle_pressure_plate jungle_shelf jungle_sign jungle_trapdoor jungle_wall_hanging_sign jungle_wall_sign "
            "jungle_wood lectern loom mangrove_door mangrove_fence mangrove_fence_gate mangrove_hanging_sign "
            "mangrove_planks mangrove_pressure_plate mangrove_roots mangrove_shelf mangrove_sign mangrove_trapdoor "
            "mangrove_wall_hanging_sign mangrove_wall_sign mangrove_wood mushroom_stem note_block oak_door oak_fence "
            "oak_fence_gate oak_hanging_sign oak_planks oak_pressure_plate oak_shelf oak_sign oak_trapdoor "
            "oak_wall_hanging_sign oak_wall_sign oak_wood pale_oak_door pale_oak_fence pale_oak_fence_gate "
            "pale_oak_hanging_sign pale_oak_planks pale_oak_pressure_plate pale_oak_shelf pale_oak_sign "
            "pale_oak_trapdoor pale_oak_wall_hanging_sign pale_oak_wall_sign pale_oak_wood poplar_door poplar_fence "
            "poplar_fence_gate poplar_hanging_sign poplar_planks poplar_pressure_plate poplar_shelf poplar_sign "
            "poplar_trapdoor poplar_wall_hanging_sign poplar_wall_sign poplar_wood red_mushroom_block smithing_table "
            "soul_campfire spruce_door spruce_fence spruce_fence_gate spruce_hanging_sign spruce_planks "
            "spruce_pressure_plate spruce_shelf spruce_sign spruce_trapdoor spruce_wall_hanging_sign spruce_wall_sign "
            "spruce_wood stripped_acacia_wood stripped_birch_wood stripped_cherry_wood stripped_crimson_hyphae "
            "stripped_dark_oak_wood stripped_jungle_wood stripped_oak_wood stripped_pale_oak_wood "
            "stripped_poplar_wood stripped_spruce_wood stripped_warped_hyphae trapped_chest warped_door warped_fence "
            "warped_fence_gate warped_hanging_sign warped_hyphae warped_planks warped_pressure_plate warped_shelf "
            "warped_sign warped_trapdoor warped_wall_hanging_sign warped_wall_sign ");
        add("bell",
            "gold_block ");
        add("bit",
            "emerald_block ");
        add("chime",
            "packed_ice ");
        add("cow_bell",
            "soul_sand ");
        add("creeper",
            "creeper_head ");
        add("custom_head",
            "player_head ");
        add("didgeridoo",
            "pumpkin ");
        add("dragon",
            "dragon_head ");
        add("flute",
            "clay ");
        add("hat",
            "beacon conduit glass glass_pane sea_lantern ");
        add("iron_xylophone",
            "iron_block ");
        add("piglin",
            "piglin_head ");
        add("pling",
            "glowstone ");
        add("skeleton",
            "skeleton_skull ");
        add("snare",
            "gravel heavy_core red_sand sand suspicious_gravel suspicious_sand ");
        add("wither_skeleton",
            "wither_skeleton_skull ");
        add("xylophone",
            "bone_block ");
        add("zombie",
            "zombie_head ");
    }

    void add(const char* instrument, const char* names) {
        std::string_view rest(names);
        while (!rest.empty()) {
            const std::size_t space = rest.find(' ');
            const std::string_view name = rest.substr(0, space);
            if (!name.empty()) byName.emplace(name, instrument);
            if (space == std::string_view::npos) break;
            rest.remove_prefix(space + 1);
        }
    }

    [[nodiscard]] std::string_view of(std::string_view name) const {
        for (int strip = 0; strip < 4; ++strip) {  // (a stair, a slab and a wall of a block copy its instrument)
            if (const auto it = byName.find(name); it != byName.end()) return it->second;
            static constexpr const char* kSuffix[3] = {"_stairs", "_slab", "_wall"};
            bool stripped = false;
            for (const char* suffix : kSuffix) {
                const std::size_t n = std::char_traits<char>::length(suffix);
                if (name.size() > n && name.compare(name.size() - n, n, suffix) == 0) {
                    name = name.substr(0, name.size() - n);
                    stripped = true;
                    break;
                }
            }
            if (!stripped) break;
        }
        // The dyed families, whose properties the game builds one function at a time.
        const auto ends = [&](const char* suffix) {
            const std::size_t n = std::char_traits<char>::length(suffix);
            return name.size() >= n && name.compare(name.size() - n, n, suffix) == 0;
        };
        if (ends("_wool") || ends("_wool_stairs") || ends("_wool_slab") || ends("_carpet")) return "guitar";
        if (ends("_stained_glass") || ends("_stained_glass_pane")) return "hat";
        if (ends("_terracotta") || ends("_glazed_terracotta") || ends("_concrete")) return "basedrum";
        if (ends("_concrete_powder")) return "snare";
        if (name == "copper_block") return "trumpet";
        if (name == "exposed_copper") return "trumpet_exposed";
        if (name == "weathered_copper") return "trumpet_weathered";
        if (name == "oxidized_copper") return "trumpet_oxidized";
        return "harp";
    }
};

[[nodiscard]] const InstrumentTable& instruments() {
    static const InstrumentTable table;
    return table;
}

// NoteBlockInstrument.worksAboveNoteBlock: the ones that are not an ordinary block -- the seven mob heads, which sound from the block above a
// note block rather than below it, and the custom head, whose sound is the skull's own.
[[nodiscard]] bool instrumentWorksAbove(std::string_view instrument) {
    return instrument == "zombie" || instrument == "skeleton" || instrument == "creeper" || instrument == "dragon" || instrument == "wither_skeleton" ||
           instrument == "piglin" || instrument == "custom_head";
}

}  // namespace

Redstone::Redstone(const Level& level, Host host, std::uint32_t seed, std::shared_ptr<const BlockBehaviours> behaviours)
    : level_(level), registry_(blockRegistry()), behaviours_(std::move(behaviours)), host_(std::move(host)), rng_(seed) {
    kinds_.assign(registry_.blocks().size(), kNone);
    for (std::size_t i = 0; i < kinds_.size(); ++i) {
        const std::string& n = registry_.blocks()[i].name;
        Kind k = kNone;
        if (n == "redstone_wire") {
            k = kWire;
            wireIndex_ = static_cast<int>(i);
        } else if (n == "redstone_torch") k = kTorch;
        else if (n == "redstone_wall_torch") k = kWallTorch;
        else if (n == "lever") k = kLever;
        else if (n == "stone_button" || n == "polished_blackstone_button") k = kStoneButton;
        else if (endsWith(n, "_button")) k = kWoodButton;
        else if (n == "stone_pressure_plate" || n == "polished_blackstone_pressure_plate") k = kStonePlate;
        else if (n == "light_weighted_pressure_plate") k = kLightPlate;
        else if (n == "heavy_weighted_pressure_plate") k = kHeavyPlate;
        else if (endsWith(n, "_pressure_plate") && n.find("weighted") == std::string::npos) k = kWoodPlate;
        else if (n == "redstone_lamp") k = kLamp;
        else if (n == "redstone_block") k = kRedstoneBlock;
        else if (n == "repeater") k = kRepeater;
        else if (n == "comparator") k = kComparator;
        else if (n == "piston" || endsWith(n, "_piston")) k = kPiston;  // ("piston" itself does not end with "_piston": it was never a piston)
        else if (n == "observer") k = kObserver;
        else if (n == "daylight_detector") k = kDaylight;
        else if (n == "target") k = kTarget;
        else if (n == "iron_door") k = kIronDoor;
        else if (endsWith(n, "_door")) k = kDoor;
        else if (n == "iron_trapdoor") k = kIronTrapdoor;
        else if (endsWith(n, "_trapdoor")) k = kTrapdoor;
        else if (endsWith(n, "_fence_gate")) k = kGate;
        else if (n == "tnt") k = kTnt;
        else if (n == "detector_rail") k = kDetectorRail;
        else if (n == "powered_rail" || n == "activator_rail") k = kRail;
        else if (n == "note_block") k = kNoteBlock;
        else if (n == "dispenser" || n == "dropper") k = kDispenser;
        else if (n == "crafter") k = kCrafter;
        else if (n == "lectern") k = kLectern;
        else if (n == "tripwire") k = kTripwire;
        else if (n == "tripwire_hook") k = kTripwireHook;
        else if (n == "sculk_sensor") k = kSculkSensor;
        else if (n == "calibrated_sculk_sensor") k = kCalibratedSculkSensor;
        else if (n == "jukebox") k = kJukebox;
        else if (n == "lightning_rod") k = kLightningRod;
        else if (n == "trapped_chest") k = kTrappedChest;
        else if (endsWith(n, "copper_bulb")) k = kCopperBulb;  // (copper, exposed, weathered, oxidized and the four waxed ones together)
        kinds_[i] = k;
    }
}

int Redstone::faceOf(Block b, const char* property) const {
    const std::string_view v = registry_.get(b, property);
    for (int f = 0; f < 6; ++f) {
        if (v == kFaceName[f]) return f;
    }
    return -1;
}

bool Redstone::sturdy(Block b) const {
    // A block a mod registered says whether anything may rest on it (a leaf-like block does not, though it is a cube).
    if (behaviours_) {
        if (const ModBlockBehaviour* mod = behaviours_->modBlock(registry_.state(b).block); mod != nullptr) return mod->supportsAttachments;
    }
    const StateInfo& s = registry_.state(b);
    return s.has(kStateFullCollision) || s.has(kStateOpaqueCube);
}

// A solid block (not the block of redstone, not a machine part) carries power through itself.
bool Redstone::conductor(Block b) const {
    // A block a mod registered says whether power runs through it (a machine may not, or may).
    if (behaviours_) {
        if (const ModBlockBehaviour* mod = behaviours_->modBlock(registry_.state(b).block); mod != nullptr) return mod->conductsRedstone;
    }
    const Kind k = kindOf(b);
    return registry_.state(b).has(kStateOpaqueCube) && k != kRedstoneBlock && k != kObserver;
}

// The direction from a lever or button to the block it stands on is the opposite of this (FaceAttachedHorizontalDirectionalBlock.getConnectedDirection).
int Redstone::attachedFace(Block b) const {
    const std::string_view face = registry_.get(b, "face");
    if (face == "floor") return kU;
    if (face == "ceiling") return kD;
    return faceOf(b);
}

// What the block at (x, y, z) gives to a neighbour that lies the other way from `dir` (dir points from that neighbour to this block); `direct` is the strong
// kind that a solid block passes on to the blocks round it.
int Redstone::emitted(Block b, int x, int y, int z, int dir, bool direct) const {
    switch (kindOf(b)) {
        case kRedstoneBlock: return direct ? 0 : 15;
        case kWire: {
            // RedStoneWireBlock.getSignal and its getDirectSignal, which the bytecode makes the same call: dust gives what it has to the
            // block below it (any side but down is 0 only when the wire does not run that way), and the block it lies on passes that on as
            // the strong signal -- so a wire resting on a block does power that block, while a wire never powers the block above it or one
            // it does not run into.
            if (!wiresGivePower_ || dir == kD) return 0;
            const int power = std::atoi(std::string(registry_.get(b, "power")).c_str());
            if (power == 0) return 0;
            if (dir == kU) return power;
            return registry_.get(b, kFaceName[opp(dir)]) != "none" ? power : 0;  // dust gives power along the lines it points
        }
        case kLever:
        case kStoneButton:
        case kWoodButton:
            if (!isTrue(b, "powered")) return 0;
            return !direct ? 15 : (attachedFace(b) == dir ? 15 : 0);
        case kStonePlate:
        case kWoodPlate:
            if (!isTrue(b, "powered")) return 0;
            return !direct ? 15 : (dir == kU ? 15 : 0);
        case kLightPlate:
        case kHeavyPlate: {
            // BasePressurePlateBlock: ownSignal is the weight that stands on the plate, and the one strong signal goes down to the block
            // it stands on (getDirectSignal answers only to side UP). A weighted plate holds its weight in `power`, not a `powered` flag.
            const int power = std::atoi(std::string(registry_.get(b, "power")).c_str());
            return direct ? (dir == kU ? power : 0) : power;
        }
        case kDaylight:
        case kTarget:
            // DaylightDetectorBlock and TargetBlock are signal sources with an ownSignal and no getDirectSignal of their own: a weak signal
            // to every neighbour, and nothing strong through a block.
            return direct ? 0 : std::atoi(std::string(registry_.get(b, "power")).c_str());
        case kDetectorRail:
            // DetectorRailBlock: the rail gives 15 to every neighbour while a minecart stands on it (the cart's own tick sets the
            // property, see GameSession::pressDetectorRail), and one strong 15 down to the block it is laid on.
            if (!isTrue(b, "powered")) return 0;
            return direct ? (dir == kU ? 15 : 0) : 15;
        case kTorch:
            // RedstoneTorchBlock: it gives a weak 15 to every neighbour but the block it stands on, and one strong 15 to the block
            // above it (which is the block a torch hung from a ceiling is attached to; a standing torch holds nothing up and its own
            // power with it). Taking the strong power for the block it stands on instead would feed the torch its own signal: the
            // torch reads the block it stands on for its input, so it would switch itself off, on, off, for ever.
            if (!isTrue(b, "lit")) return 0;
            return direct ? (dir == kD ? 15 : 0) : (dir != kU ? 15 : 0);
        case kWallTorch:
            // RedstoneWallTorchBlock: the same (a wall torch hung from a ceiling is the case that matters, its `facing` being down).
            if (!isTrue(b, "lit")) return 0;
            return direct ? (dir == kD ? 15 : 0) : (faceOf(b) != dir ? 15 : 0);
        case kRepeater:
        case kObserver:
            return isTrue(b, "powered") && faceOf(b) == dir ? 15 : 0;
        case kComparator: {
            // ComparatorBlock: it gives out what its block entity holds as its output (ComparatorBlockEntity.getOutputSignal), which
            // changes only on its own two-tick tick -- the outcome of comparing the rear against the sides is worked out there, in
            // comparatorOutput. `facing` is the side the input comes from, as on a repeater (DiodeBlock.getInputSignal reads
            // pos.relative(FACING)), so the output leaves on the opposite face, where the reading block's `dir` is FACING itself.
            const int f = faceOf(b);
            if (f < 0 || dir != f) return 0;
            const auto it = comparatorOut_.find(std::array<int, 3>{x, y, z});
            return it == comparatorOut_.end() ? 0 : it->second;
        }
        case kTripwireHook:
            // TripWireHookBlock: a hook on a whole line gives fifteen to every neighbour, and fifteen as its one strong signal towards the
            // string it points down (a hook has no getDirectSignal of its own; this is getSignal plus getDirectSignal as the class reads them).
            if (!isTrue(b, "powered")) return 0;
            return direct ? (dir == faceOf(b) ? 15 : 0) : 15;
        case kSculkSensor:
            // SculkSensorBlock: ownSignal is the `power` the vibration left (how near it happened), and the one strong signal goes up.
            return direct ? (dir == kU ? std::atoi(std::string(registry_.get(b, "power")).c_str()) : 0)
                          : std::atoi(std::string(registry_.get(b, "power")).c_str());
        case kCalibratedSculkSensor:
            // CalibratedSculkSensorBlock.getSignal: the same, except that it gives nothing to the block behind it -- the side its calibration arrives on.
            // (`dir` is the direction a signal is read in, from the block that reads to the block it reads, the way Level.getSignal takes it: `dir` is the
            // sensor's FACING when the reader stands opposite the vane, which is the cell behind it.) The one face that still answers strongly is the top.
            if (dir == faceOf(b)) return 0;
            return direct ? (dir == kU ? std::atoi(std::string(registry_.get(b, "power")).c_str()) : 0)
                          : std::atoi(std::string(registry_.get(b, "power")).c_str());
        case kLightningRod:
            // LightningRodBlock: fifteen all round for the eight ticks after a bolt, fifteen strong the way the rod points.
            if (!isTrue(b, "powered")) return 0;
            return direct ? (dir == faceOf(b) ? 15 : 0) : 15;
        case kJukebox:
            // JukeboxBlock.ownSignal: fifteen while the record in it plays. (The game asks its block entity whether the song is running; here the
            // `has_record` state is what stands for it, since a record in Falcon's jukebox always plays until it is taken out.)
            return direct ? 0 : (isTrue(b, "has_record") ? 15 : 0);
        case kTrappedChest: {
            // TrappedChestBlock: ownSignal is how many things have the chest open (ChesterBlockEntity.getOpenCount, capped at fifteen), and its
            // one strong signal goes up, to the block the chest stands under -- which is what a trapped chest is for.
            const int open = host_.containerOpeners ? std::clamp(host_.containerOpeners(x, y, z), 0, 15) : 0;
            return direct ? (dir == kU ? open : 0) : open;
        }
        default: return 0;
    }
}

int Redstone::directSignalTo(int x, int y, int z) const {
    int best = 0;
    for (int d = 0; d < 6; ++d) {
        const int nx = x + kDx[d], ny = y + kDy[d], nz = z + kDz[d];
        best = std::max(best, emitted(block(nx, ny, nz), nx, ny, nz, d, true));
    }
    return best;
}

int Redstone::signalAt(int x, int y, int z, int dir) const {  // Level.getSignal(pos, dir)
    const Block b = block(x, y, z);
    const int own = emitted(b, x, y, z, dir, false);
    return conductor(b) ? std::max(own, directSignalTo(x, y, z)) : own;
}

int Redstone::bestNeighborSignal(int x, int y, int z) const {
    int best = 0;
    for (int d = 0; d < 6; ++d) best = std::max(best, signalAt(x + kDx[d], y + kDy[d], z + kDz[d], d));
    return best;
}

bool Redstone::hasNeighborSignal(int x, int y, int z) const {
    for (int d = 0; d < 6; ++d) {
        if (signalAt(x + kDx[d], y + kDy[d], z + kDz[d], d) > 0) return true;
    }
    return false;
}

// PistonBaseBlock.getNeighborSignal, read from the bytecode:
//
//    for (Direction dir : values()) if (dir != pistonFace && level.hasSignal(pos.relative(dir), dir)) return true;
//    if (level.hasSignal(pos, DOWN)) return true;
//    BlockPos above = pos.above();
//    for (Direction dir : values()) if (dir != DOWN && level.hasSignal(above.relative(dir), dir)) return true;
//    return false;
//
// So the piston reads its own six neighbours except the side it pushes out of, the block of itself towards the bottom (its own signal, which
// is nothing), and then the six neighbours of the block above it except the one below that (which is the piston itself). That is the whole of
// quasi-connectivity: the four blocks diagonally above, the block two above (read as if the block above were asking upwards), and the block
// above itself, which the first loop has already read whenever the piston does not face up. The earlier reading of this was a plain
// hasNeighborSignal of the block above, which is the same set plus the piston's own cell: it lacked only the facing skip.
bool Redstone::pistonSignal(int x, int y, int z, int facing) const {
    for (int d = 0; d < 6; ++d) {
        if (d == facing) continue;  // (a signal at the block it pushes into does not power a piston)
        if (signalAt(x + kDx[d], y + kDy[d], z + kDz[d], d) > 0) return true;
    }
    // (hasSignal(pos, DOWN) reads a piston's own signal downward, which no piston has: it is left out.)
    for (int d = 0; d < 6; ++d) {
        if (d == kD) continue;
        if (signalAt(x + kDx[d], y + 1 + kDy[d], z + kDz[d], d) > 0) return true;
    }
    return false;
}

// RedStoneWireBlock.calculateTargetStrength: the strongest signal given to it by anything but dust, or the strongest dust next to it (also up and down a step) less one.
int Redstone::wireTargetStrength(int x, int y, int z) const {
    wiresGivePower_ = false;
    const int fromOthers = bestNeighborSignal(x, y, z);
    wiresGivePower_ = true;
    int fromDust = 0;
    const auto wirePower = [&](Block b) { return kindOf(b) == kWire ? std::atoi(std::string(registry_.get(b, "power")).c_str()) : 0; };
    if (fromOthers < 15) {
        const bool aboveBlocks = conductor(block(x, y + 1, z));
        for (const int d : kHorizontal) {
            const int sx = x + kDx[d], sz = z + kDz[d];
            const Block side = block(sx, y, sz);
            fromDust = std::max(fromDust, wirePower(side));
            if (conductor(side) && !aboveBlocks) fromDust = std::max(fromDust, wirePower(block(sx, y + 1, sz)));
            else if (!conductor(side)) fromDust = std::max(fromDust, wirePower(block(sx, y - 1, sz)));
        }
    }
    return std::max(fromOthers, fromDust - 1);
}

// RedStoneWireBlock.shouldConnectTo, which is BlockBehaviour.shouldRedstoneWireConnectTo for most blocks: a signal source, in any direction.
// Dust runs to dust, to a repeater that points along it (either end), to an observer that faces it, to a comparator, and to the blocks that
// are signal sources -- levers, buttons, plates, torches, a block of redstone, a detector rail, a daylight detector, a target block. It does
// not run to a dispenser, a crafter or a piston: those are only blocks that a signal alongside them powers, and the game draws the dust
// straight past them.
bool Redstone::connectsTo(Block b, int dir) const {
    switch (kindOf(b)) {
        case kWire: return true;
        case kRepeater: return dir >= 0 && (faceOf(b) == dir || opp(faceOf(b)) == dir);
        case kComparator: return dir >= 0;
        case kObserver: return dir >= 0 && faceOf(b) == dir;
        case kLever:
        case kStoneButton:
        case kWoodButton:
        case kStonePlate:
        case kWoodPlate:
        case kLightPlate:
        case kHeavyPlate:
        case kTorch:
        case kWallTorch:
        case kRedstoneBlock:
        case kDetectorRail:
        case kDaylight:
        case kTarget:
        case kTripwireHook:
        case kSculkSensor:
        case kCalibratedSculkSensor:
        case kLightningRod:
        case kJukebox:
        case kTrappedChest: return dir >= 0;  // (isSignalSource: dust connects to what gives power of its own)
        // (a copper bulb is not one: it gives no signal at all, only an analog value to a comparator; and neither is a piece of string.)
        default: return false;
    }
}

int Redstone::connectingSide(int x, int y, int z, int dir, bool canConnectUp) const {
    const int sx = x + kDx[dir], sz = z + kDz[dir];
    const Block side = block(sx, y, sz);
    if (canConnectUp) {
        const bool footing = endsWith(registry_.type(side).name, "_trapdoor") || sturdy(side);
        if (footing && connectsTo(block(sx, y + 1, sz), -1) && kindOf(block(sx, y + 1, sz)) == kWire) return sturdy(side) ? 2 : 1;
    }
    if (connectsTo(side, dir) || (!conductor(side) && kindOf(block(sx, y - 1, sz)) == kWire)) return 1;
    return 0;
}

// RedStoneWireBlock.getConnectionState: the four sides (none, side, up), with a straight line drawn through when it is only connected at one end.
Block Redstone::wireState(int x, int y, int z, Block current) const {
    const bool canConnectUp = !conductor(block(x, y + 1, z));
    int c[6] = {0, 0, 0, 0, 0, 0};
    for (const int d : kHorizontal) c[d] = connectingSide(x, y, z, d, canConnectUp);
    const bool wasDot = registry_.get(current, "north") == "none" && registry_.get(current, "east") == "none" && registry_.get(current, "south") == "none" && registry_.get(current, "west") == "none";
    const bool dotNow = !c[kN] && !c[kE] && !c[kS] && !c[kW];
    if (!(wasDot && dotNow)) {
        const bool n = c[kN] != 0, s = c[kS] != 0, e = c[kE] != 0, w = c[kW] != 0;
        const bool noNS = !n && !s, noEW = !e && !w;
        if (!w && noNS) c[kW] = 1;
        if (!e && noNS) c[kE] = 1;
        if (!n && noEW) c[kN] = 1;
        if (!s && noEW) c[kS] = 1;
    }
    Block state = current;
    static constexpr const char* kValue[3] = {"none", "side", "up"};
    for (const int d : kHorizontal) state = registry_.with(state, kFaceName[d], kValue[c[d]]);
    return state;
}

int Redstone::repeaterInput(int x, int y, int z, Block b) const {
    const int dir = faceOf(b);
    if (dir < 0) return 0;
    const int px = x + kDx[dir], py = y + kDy[dir], pz = z + kDz[dir];
    const int signal = signalAt(px, py, pz, dir);
    if (signal >= 15) return signal;
    const Block source = block(px, py, pz);
    return std::max(signal, kindOf(source) == kWire ? std::atoi(std::string(registry_.get(source, "power")).c_str()) : 0);
}

// PistonBaseBlock.isPushable, read from the bytecode:
//
//    if (y outside the world) return false;
//    if (state.isAir()) return true;
//    if ((state.is(PISTON) || state.is(STICKY_PISTON)) && state.getValue(EXTENDED)) return false;
//    if (state.getDestroySpeed(level, pos) == -1.0F) return false;
//    switch (state.getPistonPushReaction()) {
//       case IMMOVEABLE: return false;                // obsidian, an anvil, a piston, a chest: never moved
//       case POPPED:     return allowDestroy;          // a torch, a rail, dust, water: broken when the move reaches it
//       case PUSH:       return pushDirection == direction;  // glazed terracotta: pushed the way it faces, never pulled or dragged sideways
//       default:         return !state.hasBlockEntity();
//    }
//
// `allowDestroy` is false while the resolver looks for the run of blocks to move and true while it looks at the cell the run moves into, so a
// POPPED block is a wall for the first and a thing to break for the second.
bool Redstone::pistonPushable(Block b, int y, int pushDir, bool allowDestroy, int direction) const {
    if (y < kMinY || y >= kMaxY) return false;
    if (registry_.isAir(b)) return true;
    const StateInfo& s = registry_.state(b);
    const std::string& name = registry_.type(b).name;
    if ((name == "piston" || name == "sticky_piston") && isTrue(b, "extended")) return false;
    if (s.hardness < 0.0f) return false;
    switch (s.push) {
        case 2: return false;                 // IMMOVEABLE
        case 1: return allowDestroy;          // POPPED
        case 4: return pushDir == direction;  // PUSH
        default: return !s.has(kStateBlockEntity);
    }
}

// PistonStructureResolver.isSticky: the two blocks that stick to what is beside them.
bool Redstone::stickyBlock(Block b) const {
    const std::string& name = registry_.type(b).name;
    return name == "slime_block" || name == "honey_block";
}

// PistonStructureResolver.canStickToEachOther: slime and honey do not stick to each other (a slime block beside a honey block breaks the
// structure there), and either of them sticks to any other block -- that is how a slime block carries the ordinary blocks lying against its
// sides. Two blocks that are neither of them sticky do not stick.
bool Redstone::sticksTogether(Block a, Block b) const {
    const std::string& an = registry_.type(a).name;
    const std::string& bn = registry_.type(b).name;
    if ((an == "honey_block" && bn == "slime_block") || (an == "slime_block" && bn == "honey_block")) return false;
    return stickyBlock(a) || stickyBlock(b);
}

// PistonStructureResolver.addBlockLine, read from the bytecode:
//
//    state = getBlockState(pos);
//    if (state.isAir()) return true;
//    if (!isPushable(state, level, pos, pushDirection, false, dir)) return true;   // a wall: the line simply ends here
//    if (pos.equals(pistonPos)) return true;
//    if (toPush.contains(pos)) return true;
//    i = 1; if (i + toPush.size() > 12) return false;
//    while (isSticky(state)) {                       // a run of sticky blocks lying behind `pos`, the way the line came
//       back = pos.relative(dir.getOpposite(), i); prev = state; state = getBlockState(back);
//       if (state.isAir() || !canStickToEachOther(prev, state) || !isPushable(state, level, back, pushDirection, false, pushDirection.getOpposite()) ||
//           back.equals(pistonPos)) break;
//       ++i; if (i + toPush.size() > 12) return false;
//    }
//    for (j = i - 1; j >= 0; --j) toPush.add(pos.relative(dir.getOpposite(), j));   // far end of the run first
//    while (true) {                                  // then on along dir, through every block the line is made of
//       cur = pos.relative(dir, k);
//       idx = toPush.indexOf(cur);
//       if (idx > -1) { reorderListAtCollision(n, idx); branch the run that was joined; return true; }
//       state = getBlockState(cur);
//       if (state.isAir()) return true;
//       if (!isPushable(state, level, cur, pushDirection, true, pushDirection) || cur.equals(pistonPos)) return false;
//       if (state.getPistonPushReaction() == POPPED) { toDestroy.add(cur); return true; }
//       if (toPush.size() >= 12) return false;
//       toPush.add(cur); ++n; ++k;
//    }
//
// The line walks outward along `dir`, which is the way the structure moves, so the cells it walks are both the blocks that move and the cells
// they move into -- the run ends at the first air, which is the one free cell beyond it. That is why there is no separate check of the
// destinations: a run that cannot give way simply fails here.
bool Redstone::addBlockLine(PushStructure& out, std::array<int, 3> pos, std::array<int, 3> dir, int pushDir, std::array<int, 3> pistonPos, bool extending) const {
    const Block first = block(pos[0], pos[1], pos[2]);
    if (registry_.isAir(first)) return true;
    const int dirFace = faceOfVector(dir);
    if (dirFace < 0) return false;
    if (!pistonPushable(first, pos[1], pushDir, false, dirFace)) return true;
    if (pos == pistonPos) return true;
    if (std::find(out.move.begin(), out.move.end(), pos) != out.move.end()) return true;
    std::size_t run = 1;
    if (run + out.move.size() > 12) return false;
    if (stickyBlock(first)) {
        Block prev = first;
        while (stickyBlock(prev)) {  // (the loop re-checks the block it read last: the chain is made of sticky blocks only)
            const std::array<int, 3> back = step(pos, opp(dirFace), static_cast<int>(run));
            const Block b = block(back[0], back[1], back[2]);
            if (registry_.isAir(b)) break;
            if (!sticksTogether(b, prev)) break;
            if (!pistonPushable(b, back[1], pushDir, false, opp(pushDir))) break;
            if (back == pistonPos) break;
            ++run;
            if (run + out.move.size() > 12) return false;
            prev = b;
        }
    }
    for (std::size_t j = run; j-- > 0;) out.move.push_back(step(pos, opp(dirFace), static_cast<int>(j)));
    std::size_t added = run;
    std::size_t ahead = 1;
    while (true) {
        const std::array<int, 3> cur = step(pos, dirFace, static_cast<int>(ahead));
        const auto found = std::find(out.move.begin(), out.move.end(), cur);
        if (found != out.move.end()) {
            // The line has run into a run that is already part of the structure: the two are one structure, and its order has to be fixed up
            // (reorderListAtCollision) before the run it joined is branched out as well.
            reorderAtCollision(out, static_cast<std::size_t>(found - out.move.begin()), added);
            for (std::size_t t = 0; t <= static_cast<std::size_t>(found - out.move.begin()) + added && t < out.move.size(); ++t) {
                const std::array<int, 3> cell = out.move[t];
                const Block b = block(cell[0], cell[1], cell[2]);
                if (stickyBlock(b) && !addBranchingBlocks(out, cell, pushDir, pistonPos, extending)) return false;
            }
            return true;
        }
        const Block b = block(cur[0], cur[1], cur[2]);
        if (registry_.isAir(b)) return true;
        if (!pistonPushable(b, cur[1], pushDir, true, pushDir) || cur == pistonPos) return false;
        if (registry_.state(b).push == 1) {  // POPPED: broken by the move, and the run ends there
            out.destroy.push_back(cur);
            return true;
        }
        if (out.move.size() >= 12) return false;  // (twelve blocks is the game's limit; the ones it breaks are not counted)
        out.move.push_back(cur);
        ++added;
        ++ahead;
    }
}

// NoteBlock.setInstrument, read from the bytecode: the block above the note block first, and if that one is a mob head (worksAboveNoteBlock) the
// instrument is the head's -- that is how a note block under a zombie head imitates a zombie. Otherwise it is the block below, except that a head
// under a note block is a harp (a head only works above one).
std::string Redstone::noteInstrument(int x, int y, int z) const {
    const std::string_view above = instruments().of(registry_.type(block(x, y + 1, z)).name);
    if (instrumentWorksAbove(above)) return std::string(above);
    const std::string_view below = instruments().of(registry_.type(block(x, y - 1, z)).name);
    return std::string(instrumentWorksAbove(below) ? std::string_view("harp") : below);
}

// PistonStructureResolver.addBranchingBlocks: every block stuck to one side of a sticky block, off the axis the structure is moving along (so
// beside, above and below it), is a run of its own, walked the same way. The block under a slime block is one of them: the game drags it too.
bool Redstone::addBranchingBlocks(PushStructure& out, std::array<int, 3> pos, int pushDir, std::array<int, 3> pistonPos, bool extending) const {
    const Block state = block(pos[0], pos[1], pos[2]);
    for (int d = 0; d < 6; ++d) {
        if (d / 2 == pushDir / 2) continue;  // (the push axis: those are the cells the structure itself moves through)
        const std::array<int, 3> side = step(pos, d, 1);
        const Block b = block(side[0], side[1], side[2]);
        if (!sticksTogether(b, state)) continue;
        if (!addBlockLine(out, side, unit(d), pushDir, pistonPos, extending)) return false;
    }
    return true;
}

// PistonStructureResolver.reorderListAtCollision: what lay before the collision, then the run that has just been added, then what lay between
// them.
void Redstone::reorderAtCollision(PushStructure& out, std::size_t at, std::size_t added) const {
    if (added > out.move.size() || at > out.move.size() - added) return;
    std::vector<std::array<int, 3>> head(out.move.begin(), out.move.begin() + static_cast<std::ptrdiff_t>(at));
    std::vector<std::array<int, 3>> run(out.move.end() - static_cast<std::ptrdiff_t>(added), out.move.end());
    std::vector<std::array<int, 3>> middle(out.move.begin() + static_cast<std::ptrdiff_t>(at), out.move.end() - static_cast<std::ptrdiff_t>(added));
    out.move.clear();
    out.move.insert(out.move.end(), head.begin(), head.end());
    out.move.insert(out.move.end(), run.begin(), run.end());
    out.move.insert(out.move.end(), middle.begin(), middle.end());
}

// PistonStructureResolver.resolve: the whole structure a piston moves, or nothing at all. `out.move` comes back far end first for each run, the
// runs ending nearest the piston; the caller writes it in that order, so nothing is written over a block that still has to move.
bool Redstone::resolvePush(int x, int y, int z, int facing, bool extending, PushStructure& out) const {
    out.move.clear();
    out.destroy.clear();
    if (facing < 0) return false;
    const int pushDir = extending ? facing : opp(facing);  // the way the whole structure goes
    const std::array<int, 3> pistonPos = {x, y, z};
    // (a retracting piston holds the block in front of its head, so its structure starts one cell further out)
    const std::array<int, 3> startPos = step(pistonPos, facing, extending ? 1 : 2);
    const Block start = block(startPos[0], startPos[1], startPos[2]);
    if (!pistonPushable(start, startPos[1], pushDir, false, facing)) {
        // A single block the move breaks (a torch against the piston's face) is broken where it stands and the piston comes out anyway.
        if (extending && registry_.state(start).push == 1) {
            out.destroy.push_back(startPos);
            return true;
        }
        return false;
    }
    if (!addBlockLine(out, startPos, unit(pushDir), pushDir, pistonPos, extending)) return false;
    for (std::size_t i = 0; i < out.move.size(); ++i) {  // (the list grows as the branching of a sticky block adds to it)
        const std::array<int, 3> cell = out.move[i];
        const Block b = block(cell[0], cell[1], cell[2]);
        if (stickyBlock(b) && !addBranchingBlocks(out, cell, pushDir, pistonPos, extending)) return false;
    }
    return true;
}

// ComparatorBlock: the input on the side its facing points at (DiodeBlock.getInputSignal reads pos.relative(FACING), which is the side
// a placed comparator has its two torches on). A block entity with an analog value of its own -- a chest, hopper or furnace by how full
// it is, a lectern by the page it is open at, a sculk sensor by the frequency it last heard -- is read here and only here: a wire or a
// repeater beside a chest is not powered by it. getInputSignal takes a plain fifteen as it is and only asks for the analog value below
// that, which is why a sensor answering a signal and a frequency at once gives the signal.
int Redstone::comparatorRear(int x, int y, int z, Block b) const {
    const int f = faceOf(b);
    if (f < 0) return 0;
    const int bx = x + kDx[f], by = y + kDy[f], bz = z + kDz[f];
    const int back = signalAt(bx, by, bz, f);
    if (back >= 15) return back;
    int analog = 0;
    const Block source = block(bx, by, bz);
    if (kindOf(source) == kSculkSensor || kindOf(source) == kCalibratedSculkSensor) {
        // SculkSensorBlock.getAnalogOutputSignal (which a calibrated sensor inherits unchanged): the frequency of the vibration it last heard, which is
        // the frequency itself and not the signal the vibration left, and nothing while the sensor is not active.
        if (registry_.get(source, "sculk_sensor_phase") == "active") {
            const auto held = sensorFrequency_.find(std::array<int, 3>{bx, by, bz});
            analog = held == sensorFrequency_.end() ? 0 : held->second;
        }
    } else if (host_.analogSignal) {
        analog = std::clamp(host_.analogSignal(bx, by, bz), 0, 15);
    }
    return std::max(back, analog);
}

// DiodeBlock.getAlternateSignal: the two blocks across the input, each read for the signal it gives the comparator. (Whether the game
// reads them any differently once the rear is a solid block that is powered strongly is not certain here; this reads them the same
// either way, which is the plain reading of getSignal.)
int Redstone::comparatorSides(int x, int y, int z, Block b) const {
    const int f = faceOf(b);
    if (f < 0 || f == kU || f == kD) return 0;  // (a comparator is always horizontal)
    const int l = kLeftTurn[f], r = kRightTurn[f];
    return std::max(signalAt(x + kDx[l], y + kDy[l], z + kDz[l], l), signalAt(x + kDx[r], y + kDy[r], z + kDz[r], r));
}

// What the comparator should now hold as its output: the rear against the sides, compared, or the rear less the sides.
int Redstone::comparatorOutput(int x, int y, int z, Block b) const {
    const int back = comparatorRear(x, y, z, b);
    const int side = comparatorSides(x, y, z, b);
    if (registry_.get(b, "mode") == "subtract") return std::max(0, back - side);
    return back >= side ? back : 0;
}

int Redstone::storedComparator(int x, int y, int z) const {
    const auto it = comparatorOut_.find(std::array<int, 3>{x, y, z});
    return it == comparatorOut_.end() ? 0 : it->second;
}

// RepeaterBlock.isLocked: a repeater beside another repeater or a comparator that points into it, while that one is powered, holds its
// output where it is and stops listening to its own input.
bool Redstone::repeaterLocked(int x, int y, int z, Block b) const {
    const int f = faceOf(b);
    if (f < 0 || f == kU || f == kD) return false;
    for (const int d : {kLeftTurn[f], kRightTurn[f]}) {
        const Block side = block(x + kDx[d], y + kDy[d], z + kDz[d]);
        const Kind k = kindOf(side);
        if (k != kRepeater && k != kComparator) continue;
        // Its facing is the side its own input comes from, so it points into the repeater when that is the way out to it.
        if (faceOf(side) == d && isTrue(side, "powered")) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// The tripwire: a hook at each end of a line of string.

// TripWireBlock.getStateForPlacement and updateShape, with TripWireBlock.shouldConnectTo: a piece of string runs to the piece beside it and to
// a hook that points back at it (a hook's `facing` is the way it looks, away from the wall it is on), and to nothing else.
Block Redstone::tripwireState(int x, int y, int z, Block current) const {
    Block state = current;
    for (const int d : kHorizontal) {
        const int sx = x + kDx[d], sz = z + kDz[d];
        const Block side = block(sx, y, sz);
        bool connect = kindOf(side) == kTripwire;
        if (kindOf(side) == kTripwireHook) connect = faceOf(side) == opp(d);
        state = registry_.with(state, kFaceName[d], connect ? "true" : "false");
    }
    return state;
}

// TripWireBlock.checkPressed: a string is powered while anything lies in it that does not ignore block triggers -- the player, a mob, an item
// dropped on it (an arrow or a boat does trigger one in the game too). The game looks at its shape (a low one while the line is attached, a
// half-high one while it hangs loose) and asks every entity in it; it then keeps a ten-tick tick going while something is there and a
// one-tick one to see the last one out. This looks every tick instead, as the pressure plates here do, which reaches the same state a tick
// earlier and never needs the tick to be kept alive.
void Redstone::tripwireCheck(int x, int y, int z) {
    const Block b = block(x, y, z);
    if (kindOf(b) != kTripwire) {
        tripwires_.erase({x, y, z});
        return;
    }
    const Aabb box = isTrue(b, "attached")
                         ? Aabb{x + 0.0, y + 0.0625, z + 0.0, x + 1.0, y + 0.15625, z + 1.0}  // (TripWireBlock.SHAPE_ATTACHED: 1/16 to 2.5/16)
                         : Aabb{x + 0.0, y + 0.0, z + 0.0, x + 1.0, y + 0.5, z + 1.0};        // (SHAPE_NOT_ATTACHED: nought to a half)
    const bool inside = host_.entityInside && host_.entityInside(box, true);
    if (inside == isTrue(b, "powered")) return;
    const Block next = registry_.with(b, "powered", inside ? "true" : "false");
    host_.setBlock(x, y, z, next);
    tripwireSource(x, y, z, next);
}

// TripWireBlock.updateSource: the string at (x, y, z) has changed, so the hook at either end of its line (the game only looks south and west,
// because those are the two ends a changed string can be at) works the line out again.
void Redstone::tripwireSource(int x, int y, int z, Block source) {
    for (const int d : {kS, kW}) {
        for (int i = 1; i < 42; ++i) {
            const int tx = x + kDx[d] * i, tz = z + kDz[d] * i;
            const Block t = block(tx, y, tz);
            if (kindOf(t) == kTripwireHook) {
                if (faceOf(t) == opp(d)) hookState(tx, y, tz, i, source);
                break;
            }
            if (kindOf(t) != kTripwire) break;  // (the line ends at the first hole)
        }
    }
}

// TripWireHookBlock.calculateState, read from the bytecode:
//
//    Direction direction = state.getValue(FACING);
//    boolean attached = true;                 // (!isBeingDestroyed; nothing here destroys a hook while it works the line out)
//    int wireDistance = 0;
//    for (int i = 1; i < 42; i++) {
//       BlockState at = level.getBlockState(pos.relative(direction, i));
//       if (at.is(TRIPWIRE_HOOK)) { if (at.getValue(FACING) == direction.getOpposite()) wireDistance = i; break; }
//       if (!at.is(TRIPWIRE) && i != wireSource) { states[i] = null; attached = false; continue; }
//       if (i == wireSource) at = Objects.requireNonNullElse(stateAtSource, at);
//       boolean armed = !at.getValue(DISARMED), on = at.getValue(POWERED);
//       powered |= armed && on;
//       states[i] = at;
//       if (i == wireSource) { level.scheduleTick(pos, block, 10); attached = attached && armed; }
//    }
//    attached = attached && wireDistance > 1;      // (a hook pointing at another hook with nothing between them is not attached)
//    powered = powered && attached;
//    ...
//
// The line is attached when every cell from this hook to the other one is string, none of it is disarmed, and there is a hook at the far end.
// It is powered when an armed piece of string on it is powered. Both hooks and every string on the line are then told the two answers.
void Redstone::hookState(int hx, int hy, int hz, int wireSource, Block source) {
    const Block hb = block(hx, hy, hz);
    if (kindOf(hb) != kTripwireHook) {
        hooks_.erase({hx, hy, hz});
        return;
    }
    const int facing = faceOf(hb);
    if (facing < 0) return;
    const bool wasAttached = isTrue(hb, "attached");
    bool attached = true;
    bool powered = false;
    int wireDist = 0;
    std::array<bool, 42> isString{};
    for (int i = 1; i < 42; ++i) {
        const int tx = hx + kDx[facing] * i, tz = hz + kDz[facing] * i;
        const Block t = block(tx, hy, tz);
        if (kindOf(t) == kTripwireHook) {
            if (faceOf(t) == opp(facing)) wireDist = i;  // (a hook at the far end that points back down the line)
            break;
        }
        if (kindOf(t) != kTripwire && i != wireSource) {
            attached = false;
            continue;
        }
        const Block at = i == wireSource ? source : t;  // (the string the caller saw, which is what the game reads that tick)
        const bool armed = !isTrue(at, "disarmed");
        powered = powered || (armed && isTrue(at, "powered"));
        isString[i] = kindOf(at) == kTripwire;
        // The game only asks a *changed* piece of string whether it is armed (its line is not walked again on any other update, so the
        // answer stays); this Redstone walks the line whenever the hook is looked at, so the rule is applied to every piece on it. A piece
        // of string that was sheared (or set) disarmed keeps the line from being attached either way.
        attached = attached && armed;
        if (i == wireSource) schedule(hx, hy, hz, 10);  // (RECHECK_PERIOD: the hook walks its line again ten ticks later)
    }
    attached = attached && wireDist > 1;
    powered = powered && attached;
    const int blockIndex = registry_.state(hb).block;
    Block next = registry_.defaultState(blockIndex);
    next = registry_.with(next, "attached", attached ? "true" : "false");
    next = registry_.with(next, "powered", powered ? "true" : "false");
    // (a write of the state a block already has would come back here for ever: the block change that follows it looks every hook up again,
    // and this hook while it is still working its line out -- so the click is decided on what that block actually held)
    const auto writeAndClick = [&](int wx, int wy, int wz, Block want) {
        const Block have = block(wx, wy, wz);
        if (have == want) return;
        host_.setBlock(wx, wy, wz, want);
        hookSound(wx, wy, wz, attached, powered, isTrue(have, "attached"), isTrue(have, "powered"));
    };
    if (wireDist > 0) {
        const int ox = hx + kDx[facing] * wireDist, oz = hz + kDz[facing] * wireDist;
        writeAndClick(ox, hy, oz, registry_.with(next, "facing", kFaceName[opp(facing)]));
        if (kindOf(block(hx, hy, hz)) != kTripwireHook) return;  // (TripWireHookBlock.onRemoved: the hook is gone)
    }
    writeAndClick(hx, hy, hz, registry_.with(next, "facing", kFaceName[facing]));
    if (wasAttached == attached) return;
    // The strings on the line draw themselves low and tight while the line is attached and loose and half-high while it hangs. (Every piece
    // found from this hook, not only those short of the far hook: when the far hook was taken away there is no far hook any more, and the
    // strings are still the ones this hook's walk found.)
    for (int i = 1; i < 42; ++i) {
        if (!isString[i]) continue;
        const int tx = hx + kDx[facing] * i, tz = hz + kDz[facing] * i;
        const Block t = block(tx, hy, tz);
        if (kindOf(t) != kTripwire && kindOf(t) != kTripwireHook) continue;
        const Block want = registry_.with(t, "attached", attached ? "true" : "false");
        if (t != want) host_.setBlock(tx, hy, tz, want);
    }
}

// TripWireBlock.playerWillDestroy: a player breaking a piece of string with shears in the main hand cuts it instead of pulling it down -- the piece is
// written DISARMED, and the line that runs through it is no longer a whole line (so its hooks let go and stop giving a signal). In the game this runs
// as the block is being destroyed, a moment before the block goes, and it is the level's own break path that calls it (ServerPlayerGameMode.destroyBlock,
// which the creative instant break goes through too). The shears wear nothing and the string drops as usual.
void Redstone::playerWillDestroy(int x, int y, int z, bool shears) {
    if (!shears) return;
    const Block b = block(x, y, z);
    if (kindOf(b) != kTripwire || isTrue(b, "disarmed")) return;
    Block next = registry_.with(b, "disarmed", "true");
    host_.setBlock(x, y, z, next);
    vibrate(x, y, z, vibration::shear);
}

// TripWireHookBlock.emitState: the clicks of a line. Raising it makes a click and letting go of it another; laying a string between two hooks
// attaches them (a thunk) and breaking one lets the other go (a rattling twang, whose pitch the game randomises through a division).
void Redstone::hookSound(int x, int y, int z, bool attached, bool powered, bool wasAttached, bool wasPowered) {
    if (powered && !wasPowered) {
        snd("block.tripwire.click_on", 0.4f, 0.6f, x, y, z);
        vibrate(x, y, z, vibration::blockActivate);
    } else if (!powered && wasPowered) {
        snd("block.tripwire.click_off", 0.4f, 0.5f, x, y, z);
        vibrate(x, y, z, vibration::blockDeactivate);
    } else if (attached && !wasAttached) {
        snd("block.tripwire.attach", 0.4f, 0.7f, x, y, z);
        vibrate(x, y, z, vibration::blockAttach);
    } else if (!attached && wasAttached) {
        const float jitter = 0.9f + static_cast<float>(rng_() % 1000) / 5000.0f;  // (0.9 to 1.1, as the game's 0.2f random does)
        snd("block.tripwire.detach", 0.4f, 1.2f / jitter, x, y, z);
        vibrate(x, y, z, vibration::blockDetach);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The sculk sensor: vibrations.

// SculkSensorBlock.activate, which CalibratedSculkSensorBlock does not change (only getActiveTicks): the sensor turns active with this power for
// thirty ticks (ten, for a calibrated one), remembers the frequency of what it heard (its comparator reads that while it is active) and puts its own
// tick out for that long. The sound is the clicking of its tendrils, which never plays under water. An amethyst block beside it rings as well.
void Redstone::sensorActivate(int x, int y, int z, int power, int frequency) {
    const Block b = block(x, y, z);
    const Kind kind = kindOf(b);
    if ((kind != kSculkSensor && kind != kCalibratedSculkSensor) || registry_.get(b, "sculk_sensor_phase") != "inactive") return;  // (canActivate)
    sensorFrequency_[std::array<int, 3>{x, y, z}] = frequency;
    // (the tick is put out before the block is written, so that the block change that follows does not take the power away again as an
    // orphaned change would -- SculkSensorBlock.onPlace clears a power that has no tick behind it)
    schedule(x, y, z, sensorActiveTicks(b));  // (getActiveTicks: 30, or 10 for the calibrated sensor)
    Block next = registry_.with(b, "sculk_sensor_phase", "active");
    next = registry_.with(next, "power", std::to_string(power));
    host_.setBlock(x, y, z, next);
    // SculkSensorBlock.activate's tryResonateVibration, which the block runs after it writes itself (so a sensor that just went active does not hear its
    // own amethyst: it cannot take a vibration any more).
    for (int d = 0; d < 6; ++d) resonate(x + kDx[d], y + kDy[d], z + kDz[d], frequency);
    if (!isTrue(b, "waterlogged")) snd("block.sculk_sensor.clicking", 1.0f, 0.8f + static_cast<float>(rng_() % 1000) / 5000.0f, x, y, z);
}

// SculkSensorBlock.tryResonateVibration: a block in BlockTags.VIBRATION_RESONATORS (the amethyst block, and it alone) rings at the frequency of the
// vibration the sensor heard -- "block.amethyst_block.resonate" at the amethyst, pitched by NoteBlock.getPitchFromNote of the note RESONANCE_PITCH_BEND
// gives that frequency -- and the ring is itself a game event of that frequency raised where the amethyst is (GameEvent.RESONATE_1 to RESONATE_15, whose
// own frequency is its number), so that another sensor can hear it. A vibration stopped by wool never gets here (it never reached the sensor).
void Redstone::resonate(int x, int y, int z, int frequency) {
    if (frequency < 1 || frequency > 15) return;  // (a frequency past the fifteen the pitch table and the resonance events cover would fault in the game too)
    const Block b = block(x, y, z);
    if (registry_.type(b).name != "amethyst_block") return;
    // RESONANCE_PITCH_BEND: the note each frequency rings at, through NoteBlock.getPitchFromNote (2^((note - 12) / 12)).
    static constexpr int kNote[16] = {0, 0, 2, 4, 6, 7, 9, 10, 12, 14, 15, 18, 19, 21, 22, 24};
    snd("block.amethyst_block.resonate", 1.0f, static_cast<float>(std::pow(2.0, (kNote[frequency] - 12) / 12.0)), x, y, z);
    vibrate(x, y, z, frequency);
}

// VibrationSystem.Listener.isOccluded's predicate, BlockTags.OCCLUDES_VIBRATION_SIGNALS: the sixteen kinds of wool.
bool Redstone::occludesVibration(Block b) const { return endsWith(registry_.type(b).name, "_wool"); }

// VibrationSystem.Listener.isOccluded, read from the bytecode:
//
//    Vec3 from = new Vec3(floor(a.x) + 0.5, floor(a.y) + 0.5, floor(a.z) + 0.5);   // the middle of the block the event happened in
//    Vec3 to = new Vec3(floor(b.x) + 0.5, floor(b.y) + 0.5, floor(b.z) + 0.5);     // the middle of the sensor's block
//    for (Direction dir : Direction.values()) {
//       Vec3 start = from.relative(dir, 1.0E-5);
//       if (level.isBlockInLine(new ClipBlockStateContext(start, to, state -> state.is(OCCLUDES_VIBRATION_SIGNALS))).getType() == BLOCK) return true;
//    }
//    return false;
//
// The six rays are the same line nudged a ten-thousandth of a block each way: a line drawn between two block centres runs exactly through the edge or
// the corner of the cells it passes when the two blocks are diagonal to each other, and BlockGetter.traverseBlocks (a cell-by-cell walk, ties broken
// towards y and then z) then visits only one of the cells that meet there. Six nudges visit every cell the line could be said to be in, and one wool
// block on any of them is enough to stop the vibration. This is the same walk: from the block the event happened in, cell by cell, to the sensor's.
bool Redstone::vibrationOccluded(int fx, int fy, int fz, int tx, int ty, int tz) const {
    constexpr double kDelta = 9.999999747378752e-6;  // ((double) 1.0E-5f, the offset the game nudges each ray by)
    for (int ray = 0; ray < 6; ++ray) {
        // (the walk is the same whichever way along the line it is made, and the nudge only matters where the line meets a cell edge, so it is put on
        // the event's end and both ends are taken at the middle of their block)
        const double fromX = static_cast<double>(fx) + 0.5 + kDx[ray] * kDelta;
        const double fromY = static_cast<double>(fy) + 0.5 + kDy[ray] * kDelta;
        const double fromZ = static_cast<double>(fz) + 0.5 + kDz[ray] * kDelta;
        const double toX = static_cast<double>(tx) + 0.5, toY = static_cast<double>(ty) + 0.5, toZ = static_cast<double>(tz) + 0.5;
        int ix = static_cast<int>(std::floor(fromX)), iy = static_cast<int>(std::floor(fromY)), iz = static_cast<int>(std::floor(fromZ));
        const double sx = toX - fromX, sy = toY - fromY, sz = toZ - fromZ;
        const int signX = (sx > 0.0) - (sx < 0.0), signY = (sy > 0.0) - (sy < 0.0), signZ = (sz > 0.0) - (sz < 0.0);
        const double stepX = signX != 0 ? 1.0 / std::fabs(sx) : std::numeric_limits<double>::max();
        const double stepY = signY != 0 ? 1.0 / std::fabs(sy) : std::numeric_limits<double>::max();
        const double stepZ = signZ != 0 ? 1.0 / std::fabs(sz) : std::numeric_limits<double>::max();
        const double fracX = fromX - std::floor(fromX), fracY = fromY - std::floor(fromY), fracZ = fromZ - std::floor(fromZ);
        double nextX = stepX * (signX > 0 ? 1.0 - fracX : fracX);
        double nextY = stepY * (signY > 0 ? 1.0 - fracY : fracY);
        double nextZ = stepZ * (signZ > 0 ? 1.0 - fracZ : fracZ);
        if (occludesVibration(block(ix, iy, iz))) return true;
        // (walk while any of the three is still inside the line: the nearest boundary is crossed each time, x before y before z on a tie)
        while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
            if (nextX < nextY && nextX < nextZ) {
                ix += signX;
                nextX += stepX;
            } else if (nextY < nextZ) {
                iy += signY;
                nextY += stepY;
            } else {
                iz += signZ;
                nextZ += stepZ;
            }
            if (occludesVibration(block(ix, iy, iz))) return true;
        }
    }
    return false;
}

// A vibration, as VibrationSystem hears it: every sculk sensor within its listener radius of the event (VibrationUser.getListenerRadius: eight blocks for
// a sculk sensor, sixteen for a calibrated one, Euclidean on the two block positions) that is inactive and not already listening to something takes it,
// remembers its frequency, and turns active floor(distance) ticks later -- one tick to be chosen out of the selector, then one tick for each block the
// vibration travels -- with getRedstoneStrengthForDistance: fifteen at nothing away down to one at the rim of its radius.
//
// A wool block between the event and the sensor stops it (vibrationOccluded), and a calibrated sensor only takes a vibration of the frequency its back
// face is being given by redstone (CalibratedSculkSensorBlockEntity$VibrationUser.canReceiveVibration).
//
// Not modelled: a player who is sneaking or a spectator (isValidVibration), whose step a sensor would not hear.
void Redstone::vibrate(int x, int y, int z, int frequency) {
    if (frequency <= 0 || sensors_.empty()) return;
    for (const std::array<int, 3>& p : sensors_) {
        if (!level_.isLoaded(p[0], p[2])) continue;
        const Block b = block(p[0], p[1], p[2]);
        const Kind kind = kindOf(b);
        if (kind != kSculkSensor && kind != kCalibratedSculkSensor) continue;
        if (registry_.get(b, "sculk_sensor_phase") != "inactive") continue;      // (canActivate/canReceiveVibration)
        if (sensorFlight_.find(p) != sensorFlight_.end()) continue;             // (its listener is already holding a vibration)
        const double dx = p[0] - x, dy = p[1] - y, dz = p[2] - z;
        const double away = dx * dx + dy * dy + dz * dz;                         // (BlockPos.distSqr, on whole block positions)
        const int radius = sensorRadius(b);
        if (away > static_cast<double>(radius * radius)) continue;              // (the listener's own radius)
        const double distance = std::sqrt(away);
        // (a block placed on or broken off the sensor itself is not heard by it: canReceiveVibration refuses those two at its own position)
        if (away == 0.0 && (frequency == vibration::blockPlace || frequency == vibration::blockDestroy)) continue;
        if (kind == kCalibratedSculkSensor) {
            // CalibratedSculkSensorBlockEntity$VibrationUser.canReceiveVibration: the redstone arriving at the sensor's back face (the cell opposite its
            // facing) is the frequency it listens for -- level.getSignal(back, opposite facing), read the way Level.getSignal reads, from the asker to the
            // block asked, which here is from the sensor back to the cell behind it -- and while nothing arrives it listens to every frequency.
            const int facing = faceOf(b);
            const int back = facing < 0 ? 0 : signalAt(p[0] - kDx[facing], p[1] - kDy[facing], p[2] - kDz[facing], opp(facing));
            if (back != 0 && back != frequency) continue;
        }
        // (isOccluded: a wool block on the line between the two blocks, tested from the event's own middle)
        if (vibrationOccluded(x, y, z, p[0], p[1], p[2])) continue;
        const int power = std::max(1, 15 - static_cast<int>(std::floor(15.0 / radius * distance)));
        const long long travel = std::max<long long>(1, static_cast<long long>(std::floor(distance)));
        sensorFlight_[p] = Vibration{time_ + travel, power, frequency};
    }
}

// LightningRodBlock.onLightningStrike: the rod gives fifteen for eight ticks, then lets go of it.
void Redstone::lightningStrike(int x, int y, int z) {
    const Block b = block(x, y, z);
    if (kindOf(b) != kLightningRod) return;
    host_.setBlock(x, y, z, registry_.with(b, "powered", "true"));
    schedule(x, y, z, 8);  // (its own tick takes the power away; a rod already waiting for that tick keeps its place in the queue)
}

// ---------------------------------------------------------------------------------------------------------------
// Work

void Redstone::schedule(int x, int y, int z, int delay) {
    const std::array<int, 3> pos = {x, y, z};
    if (!scheduled_.insert(pos).second) return;
    due_.emplace(time_ + std::max(delay, 1), pos);
}

void Redstone::enqueue(int x, int y, int z) {
    if (y < kMinY || y >= kMaxY) return;
    // A wall against a runaway: a build that changes a block as it is looked at fills this list faster than it drains, and
    // then the whole frame (and every frame after it) goes into working out the same few blocks. The game caps the depth of
    // its own neighbour-update chain for the same reason. Past this many waiting, the rest is left out; the next block change
    // anywhere near them asks for them again.
    if (queue_.size() >= kMaxQueued) return;
    const std::array<int, 3> pos = {x, y, z};
    if (queued_.insert(pos).second) queue_.push_back(pos);
}

void Redstone::process() {
    if (processing_) return;
    processing_ = true;
    // Every block this pass changes is remeshed once, at the end, not once per change; and no wire network is "worked out" from an earlier pass.
    const BatchScope batch(host_.beginBatch, host_.endBatch);
    wireSettled_.clear();
    std::size_t head = 0;
    int budget = 40000;
    while (head < queue_.size() && budget-- > 0) {
        const std::array<int, 3> pos = queue_[head++];
        queued_.erase(pos);
        evaluate(pos[0], pos[1], pos[2]);
        if (head > 4096 && head * 2 > queue_.size()) {  // (the front of the list that is done goes)
            queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(head));
            head = 0;
        }
    }
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(head));
    wireSettled_.clear();
    processing_ = false;
}

void Redstone::enqueueAround(int x, int y, int z) {
    // What is near looks at itself again: the block, its neighbours, and theirs (a powered solid block gives its power to the blocks
    // next to it).
    enqueue(x, y, z);
    for (int d = 0; d < 6; ++d) {
        enqueue(x + kDx[d], y + kDy[d], z + kDz[d]);
        for (int e = 0; e < 6; ++e) enqueue(x + kDx[d] + kDx[e], y + kDy[d] + kDy[e], z + kDz[d] + kDz[e]);
    }
}

bool Redstone::passiveKind(Kind k) {
    switch (k) {
        case kLamp:
        case kDoor:
        case kIronDoor:
        case kTrapdoor:
        case kIronTrapdoor:
        case kGate:
        case kTnt:
        case kDispenser:
        case kCrafter:
        case kNoteBlock:
        case kCopperBulb: return true;
        default: return false;
    }
}

void Redstone::invalidateWires(int x, int y, int z) {
    if (wireSettled_.empty()) return;
    // The blocks a wire reads are at most two steps from it, the same reach enqueueAround looks again at.
    wireSettled_.erase({x, y, z});
    for (int d = 0; d < 6; ++d) {
        wireSettled_.erase({x + kDx[d], y + kDy[d], z + kDz[d]});
        for (int e = 0; e < 6; ++e) wireSettled_.erase({x + kDx[d] + kDx[e], y + kDy[d] + kDy[e], z + kDz[d] + kDz[e]});
    }
}

void Redstone::blockChanged(int x, int y, int z, const Block* previous) {
    {
        const bool ownWrite = applyingWire_ && applyingAt_[0] == x && applyingAt_[1] == y && applyingAt_[2] == z;
        const bool passive = previous != nullptr && passiveKind(kindOf(*previous)) && passiveKind(kindOf(block(x, y, z)));
        if (!ownWrite && !passive) invalidateWires(x, y, z);
    }
    // An observer looking at the block sees it change.
    for (int d = 0; d < 6; ++d) {
        const int ox = x + kDx[d], oy = y + kDy[d], oz = z + kDz[d];
        const Block ob = block(ox, oy, oz);
        if (kindOf(ob) == kObserver && faceOf(ob) == opp(d) && !isTrue(ob, "powered")) schedule(ox, oy, oz, 2);
    }
    // A tripwire line runs up to forty-two blocks, far past the neighbours the queue below looks at, and nothing tells this Redstone that a
    // block was taken away (the game has Block.affectNeighborsAfterRemoval for that). So a hook whose line the change lies on is asked to walk
    // the line again here -- a string broken somewhere in the middle is how the hook at the other end learns of it.
    if (!hooks_.empty()) {
        std::vector<std::array<int, 3>> reached;
        for (const std::array<int, 3>& h : hooks_) {
            const Block hb = block(h[0], h[1], h[2]);
            if (kindOf(hb) != kTripwireHook) {
                reached.push_back(h);  // (gone: hookState drops it from the list)
                continue;
            }
            if (y != h[1]) continue;
            const int facing = faceOf(hb);
            if (facing < 0) continue;
            const int dx = x - h[0], dz = z - h[2];
            const int along = dx * kDx[facing] + dz * kDz[facing];
            if (along <= 0 || along > 41) continue;
            if ((kDx[facing] != 0 && dz != 0) || (kDz[facing] != 0 && dx != 0)) continue;  // (not on the hook's own line)
            reached.push_back(h);
        }
        for (const std::array<int, 3>& h : reached) hookState(h[0], h[1], h[2], -1, Block::Air);
    }
    // What is near looks at itself again: the block, its neighbours, and theirs (a powered solid block gives its power to the blocks next to it).
    enqueueAround(x, y, z);
    process();
}

void Redstone::setOpen(int x, int y, int z, Block b, bool open, bool powered, bool sound) {
    const Kind k = kindOf(b);
    const std::string& name = registry_.type(b).name;
    if (sound && isTrue(b, "open") != open) {
        const char* what = (k == kDoor || k == kIronDoor) ? "door" : (k == kTrapdoor || k == kIronTrapdoor) ? "trapdoor" : "fence_gate";
        snd(openSound(name, what, open), 1.0f, 0.9f + static_cast<float>(rng_() % 1000) / 10000.0f, x, y, z);
        vibrate(x, y, z, open ? vibration::blockOpen : vibration::blockClose);
    }
    const auto apply = [&](Block from) { return registry_.with(registry_.with(from, "open", open ? "true" : "false"), "powered", powered ? "true" : "false"); };
    host_.setBlock(x, y, z, apply(b));
    if (k == kDoor || k == kIronDoor) {  // a door is two blocks that open together
        const int oy = registry_.get(b, "half") == "lower" ? y + 1 : y - 1;
        const Block other = block(x, oy, z);
        if (registry_.state(other).block == registry_.state(b).block) host_.setBlock(x, oy, z, apply(other));
    }
}

void Redstone::press(int x, int y, int z, Block b, bool on) {
    const Kind k = kindOf(b);
    host_.setBlock(x, y, z, registry_.with(b, "powered", on ? "true" : "false"));
    if (k == kStoneButton || k == kWoodButton) {
        snd(std::string("block.") + (k == kStoneButton ? "stone" : "wooden") + "_button.click_" + (on ? "on" : "off"), 0.3f, on ? 0.6f : 0.5f, x, y, z);
        vibrate(x, y, z, on ? vibration::blockActivate : vibration::blockDeactivate);
        if (on) schedule(x, y, z, k == kStoneButton ? 20 : 30);
    } else {
        snd(std::string("block.") + (k == kStonePlate ? "stone" : "wooden") + "_pressure_plate.click_" + (on ? "on" : "off"), 0.3f, on ? 0.6f : 0.5f, x, y, z);
    }
}

// PressurePlateBlock: pressed while something stands on it (a stone plate only feels what lives, a wooden one items too).
void Redstone::plateCheck(int x, int y, int z) {
    const Block b = block(x, y, z);
    const Kind k = kindOf(b);
    if (k != kStonePlate && k != kWoodPlate) {
        if (k != kLightPlate && k != kHeavyPlate) plates_.erase({x, y, z});
        else weightedPlateCheck(x, y, z);
        return;
    }
    const Aabb box{x + 0.0625, static_cast<double>(y), z + 0.0625, x + 0.9375, y + 0.25, z + 0.9375};
    const bool inside = host_.entityInside && host_.entityInside(box, k == kWoodPlate);
    const bool pressed = isTrue(b, "powered");
    if (inside != pressed) press(x, y, z, b, inside);
}

// WeightedPressurePlateBlock.getSignalStrength: the entities standing on the plate, capped at its own weight (15 for gold, 150 for iron), as
// that count against the weight, times fifteen, rounded up. One entity is 1 on a light plate and still 1 on a heavy one, and it takes ten on
// the heavy plate to give 1. The plate holds it in `power`, and the click is the metal one.
void Redstone::weightedPlateCheck(int x, int y, int z) {
    const Block b = block(x, y, z);
    const int weight = maxWeight(b);
    if (weight <= 0) return;
    const Aabb box{x + 0.0625, static_cast<double>(y), z + 0.0625, x + 0.9375, y + 0.25, z + 0.9375};
    const int count = host_.entityCount ? std::min(host_.entityCount(box), weight) : 0;
    const int power = count > 0 ? static_cast<int>(std::ceil(static_cast<float>(count) / static_cast<float>(weight) * 15.0f)) : 0;
    const int held = std::atoi(std::string(registry_.get(b, "power")).c_str());
    if (power == held) return;
    host_.setBlock(x, y, z, registry_.with(b, "power", std::to_string(power)));
    // BasePressurePlateBlock.checkPressed clicks on the way from nothing to something and off the way back (it keeps its 10-tick tick for the
    // sound; this checks every tick instead, which reaches the same state a tick earlier).
    const int after = std::atoi(std::string(registry_.get(block(x, y, z), "power")).c_str());
    if ((held == 0) != (after == 0)) {
        snd(std::string("block.metal_pressure_plate.click_") + (after > 0 ? "on" : "off"), 0.3f, after > 0 ? 0.75f : 0.65f, x, y, z);
    }
}

// DaylightDetectorBlock.updateSignalStrength, read from the bytecode:
//
//    int brightness = level.getEffectiveSkyBrightness(pos);          // max(0, getBrightness(SKY, pos) - getSkyDarken())
//    float sunAngle = environmentAttributes().getValue(SUN_ANGLE, pos) * 0.017453292F;
//    if (state.getValue(INVERTED)) brightness = 15 - brightness;
//    else if (brightness > 0) {
//       float f = sunAngle < PI ? 0.0F : (float)(Math.PI * 2);
//       sunAngle += (f - sunAngle) * 0.2F;
//       brightness = Math.round((float)brightness * Mth.cos((double)sunAngle));
//    }
//    brightness = Mth.clamp(brightness, 0, 15);
//    if (state.getValue(POWER) != brightness) level.setBlockAndUpdate(pos, state.setValue(POWER, brightness));
//
// The detector runs this every twenty game ticks (its block entity's ticker, and only in a dimension that has sky light) and when a player
// turns it over. The sun's angle is dragged a fifth of the way towards 0 or towards a full turn, so the reading follows the sun across the
// day rather than the light level alone.
void Redstone::daylightCheck(int x, int y, int z) {
    const Block b = block(x, y, z);
    if (kindOf(b) != kDaylight) {
        detectors_.erase({x, y, z});
        return;
    }
    if (!host_.sky) return;
    const SkyState sky = host_.sky(x, y, z);
    if (sky.light < 0) return;  // (a dimension without a sky: the game never even builds the detector's ticker there)
    int brightness = std::max(0, sky.light - sky.darken);
    double angle = sky.sunAngle * 0.017453292519943295;
    if (isTrue(b, "inverted")) {
        brightness = 15 - brightness;
    } else if (brightness > 0) {
        const double turn = angle < kPi ? 0.0 : 2.0 * kPi;
        angle += (turn - angle) * 0.2;
        brightness = static_cast<int>(std::lround(static_cast<float>(brightness) * static_cast<float>(std::cos(angle))));
    }
    brightness = std::clamp(brightness, 0, 15);
    if (std::atoi(std::string(registry_.get(b, "power")).c_str()) != brightness) {
        host_.setBlock(x, y, z, registry_.with(b, "power", std::to_string(brightness)));
    }
}

bool Redstone::solveWireNetwork(int sx, int sy, int sz) {
    constexpr std::size_t kMaxNetwork = 8192;
    if (!sturdy(block(sx, sy - 1, sz))) return false;  // (a wire without a floor is broken by the single-wire path)
    struct Node {
        int x, y, z;
        Block b;
        int ext;
        int power;
        std::vector<int> reads;  // the wires this one takes its dust power from (RedStoneWireBlock.calculateTargetStrength)
    };
    std::vector<Node> nodes;
    std::map<std::array<int, 3>, int> index;
    std::vector<int> pending;
    const auto addNode = [&](int x, int y, int z) -> int {
        const std::array<int, 3> key = {x, y, z};
        if (const auto found = index.find(key); found != index.end()) return found->second;
        const Block b = block(x, y, z);
        if (kindOf(b) != kWire || !sturdy(block(x, y - 1, z))) return -1;
        const int i = static_cast<int>(nodes.size());
        nodes.push_back(Node{x, y, z, b, 0, 0, {}});
        index.emplace(key, i);
        pending.push_back(i);
        return i;
    };
    addNode(sx, sy, sz);
    while (!pending.empty()) {
        if (nodes.size() > kMaxNetwork) return false;
        const int i = pending.back();
        pending.pop_back();
        const int x = nodes[static_cast<std::size_t>(i)].x, y = nodes[static_cast<std::size_t>(i)].y, z = nodes[static_cast<std::size_t>(i)].z;
        const bool aboveBlocks = conductor(block(x, y + 1, z));
        std::vector<int> reads;
        const auto read = [&](int px, int py, int pz) {
            const int j = addNode(px, py, pz);
            if (j >= 0) reads.push_back(j);
        };
        for (const int d : kHorizontal) {
            const int nx = x + kDx[d], nz = z + kDz[d];
            const Block side = block(nx, y, nz);
            read(nx, y, nz);
            if (conductor(side) && !aboveBlocks) read(nx, y + 1, nz);
            else if (!conductor(side)) read(nx, y - 1, nz);
        }
        nodes[static_cast<std::size_t>(i)].reads = std::move(reads);
    }
    // What the blocks round each wire give it (dust gives nothing here: wiresGivePower_ is off), then the dust spreads, one level less a block,
    // from the strongest first.
    wiresGivePower_ = false;
    for (Node& n : nodes) {
        n.ext = bestNeighborSignal(n.x, n.y, n.z);
        n.power = n.ext;
    }
    wiresGivePower_ = true;
    std::vector<std::vector<int>> readers(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        for (const int j : nodes[i].reads) readers[static_cast<std::size_t>(j)].push_back(static_cast<int>(i));
    }
    std::array<std::vector<int>, 16> level;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].power > 0) level[static_cast<std::size_t>(std::min(15, nodes[i].power))].push_back(static_cast<int>(i));
    }
    for (int p = 15; p >= 2; --p) {
        for (std::size_t k = 0; k < level[static_cast<std::size_t>(p)].size(); ++k) {
            const int i = level[static_cast<std::size_t>(p)][k];
            if (nodes[static_cast<std::size_t>(i)].power != p) continue;  // (raised since it was put here)
            for (const int w : readers[static_cast<std::size_t>(i)]) {
                if (nodes[static_cast<std::size_t>(w)].power < p - 1) {
                    nodes[static_cast<std::size_t>(w)].power = p - 1;
                    level[static_cast<std::size_t>(p - 1)].push_back(w);
                }
            }
        }
    }
    // Written once each. They count as worked out before the first is written, so that the changes they make to one another queue nothing more.
    for (const Node& n : nodes) wireSettled_.insert(std::array<int, 3>{n.x, n.y, n.z});
    for (const Node& n : nodes) {
        const Block current = block(n.x, n.y, n.z);  // (an earlier write may have changed what stands here)
        if (kindOf(current) != kWire) continue;
        const Block next = registry_.with(wireState(n.x, n.y, n.z, current), "power", std::to_string(n.power));
        if (next == current) continue;
        applyingWire_ = true;
        applyingAt_ = {n.x, n.y, n.z};
        host_.setBlock(n.x, n.y, n.z, next);
        applyingWire_ = false;
    }
    return true;
}

void Redstone::evaluate(int x, int y, int z) {
    const Block b = block(x, y, z);
    const Kind k = kindOf(b);
    // A comparator's held output belongs to the block that stood there: it goes when another block takes its place (the game's block
    // entity goes with the block).
    if (k != kComparator && !comparatorOut_.empty()) comparatorOut_.erase({x, y, z});
    switch (k) {
        case kWire: {
            if (wireSettled_.count(std::array<int, 3>{x, y, z}) != 0) return;  // (its network was worked out in this pass and nothing near it has changed since)
            if (solveWireNetwork(x, y, z)) return;
            if (!sturdy(block(x, y - 1, z))) {  // dust needs a floor
                host_.setBlock(x, y, z, Block::Air);
                if (const auto item = itemRegistry().find("redstone"); item && host_.drop) host_.drop(ItemStack(*item, 1), x + 0.5, y + 0.3, z + 0.5);
                return;
            }
            const int power = wireTargetStrength(x, y, z);
            const Block next = registry_.with(wireState(x, y, z, b), "power", std::to_string(power));
            if (next != b) host_.setBlock(x, y, z, next);
            return;
        }
        case kTorch:
        case kWallTorch: {
            const bool wall = kindOf(b) == kWallTorch;
            const int f = wall ? opp(faceOf(b)) : kD;  // the way to the block it stands on
            const bool input = f >= 0 && signalAt(x + kDx[f], y + kDy[f], z + kDz[f], f) > 0;
            if (isTrue(b, "lit") == input) schedule(x, y, z, 2);
            return;
        }
        case kRepeater: {
            // A locked repeater holds its output where it is and listens to nothing (RepeaterBlock.isLocked, set here as the game
            // sets the property when a diode beside it changes).
            const bool locked = repeaterLocked(x, y, z, b);
            if (locked != isTrue(b, "locked")) host_.setBlock(x, y, z, registry_.with(b, "locked", locked ? "true" : "false"));
            if (locked) return;
            const bool should = repeaterInput(x, y, z, b) > 0;
            const int delay = std::atoi(std::string(registry_.get(b, "delay")).c_str());
            if (isTrue(b, "powered") != should) schedule(x, y, z, std::max(1, delay) * 2);
            return;
        }
        case kComparator: {
            // ComparatorBlock.checkTickOnNeighbor: what it should give out now against the signal it is holding. The change itself
            // waits for the comparator's own two-tick tick, so a change at the rear or a side does not reach the output at once and
            // the output does not flicker while the blocks around it settle.
            if (comparatorOutput(x, y, z, b) != storedComparator(x, y, z)) schedule(x, y, z, 2);
            return;
        }
        case kLamp: {
            const bool lit = isTrue(b, "lit"), should = hasNeighborSignal(x, y, z);
            if (lit && !should) schedule(x, y, z, 4);
            else if (!lit && should) host_.setBlock(x, y, z, registry_.with(b, "lit", "true"));
            return;
        }
        case kDoor:
        case kIronDoor: {
            const bool lower = registry_.get(b, "half") == "lower";
            const bool powered = hasNeighborSignal(x, y, z) || hasNeighborSignal(x, lower ? y + 1 : y - 1, z);
            if (powered != isTrue(b, "powered")) setOpen(x, y, z, b, powered, powered, true);
            return;
        }
        case kTrapdoor:
        case kIronTrapdoor:
        case kGate: {
            const bool powered = hasNeighborSignal(x, y, z);
            if (powered != isTrue(b, "powered")) setOpen(x, y, z, b, powered, powered, true);
            return;
        }
        case kTnt:
            if (hasNeighborSignal(x, y, z)) {
                host_.setBlock(x, y, z, Block::Air);
                vibrate(x, y, z, vibration::primeFuse);
                if (host_.primeTnt) host_.primeTnt(x, y, z);
            }
            return;
        case kDispenser: {
            // DispenserBlock.neighborChanged (which DropperBlock inherits): a signal that has just arrived sets `triggered` and
            // schedules a tick four ticks out -- that tick is the firing (runScheduled below). A signal that stays on changes
            // nothing more, so a held button fires the dispenser once. The block above counts as well, as in the game.
            const bool powered = hasNeighborSignal(x, y, z) || hasNeighborSignal(x, y + 1, z);
            switch (dispenseEdge(powered, isTrue(b, "triggered"))) {
                case DispenseEdge::Fire:
                    host_.setBlock(x, y, z, registry_.with(b, "triggered", "true"));
                    schedule(x, y, z, 4);
                    break;
                case DispenseEdge::Clear: host_.setBlock(x, y, z, registry_.with(b, "triggered", "false")); break;
                case DispenseEdge::None: break;
            }
            return;
        }
        case kCrafter: {
            // CrafterBlock.neighborChanged: the same edge rule a dispenser has -- a pulse that arrives sets `triggered`, schedules the
            // four-tick tick that does the crafting, and a pulse that stays on does nothing more. CrafterBlock reads only its own
            // neighbours (a signal from above does not fire it, unlike a dispenser).
            const bool powered = hasNeighborSignal(x, y, z);
            switch (dispenseEdge(powered, isTrue(b, "triggered"))) {
                case DispenseEdge::Fire:
                    host_.setBlock(x, y, z, registry_.with(b, "triggered", "true"));
                    schedule(x, y, z, 4);
                    break;
                case DispenseEdge::Clear: host_.setBlock(x, y, z, registry_.with(b, "triggered", "false")); break;
                case DispenseEdge::None: break;
            }
            return;
        }
        case kPiston: {
            // PistonBaseBlock.checkIfExtend: the update decides that the piston has to move, and nothing more. The move is the
            // piston's own scheduled tick (its block event), like the torch and the repeater below. Moving it here, inside the
            // update, closes a loop synchronously: a sticky piston holding a block of redstone pushes it away, loses the power,
            // pulls it back and has the power again, all before this function returns, so the queue never drains -- the frame
            // never comes back and the extend and contract sounds fire thousands of times a second (a piston placed beside a
            // block of redstone froze the game this way). One tick of delay turns the loop into the game's ticking clock.
            if (pistonSignal(x, y, z, faceOf(b, "facing")) != isTrue(b, "extended")) schedule(x, y, z, 1);
            return;
        }
        case kRail: {
            // PoweredRailBlock.neighborChanged: the rail is powered while a signal reaches it, and a cart standing on a powered rail is
            // pushed along it (the minecart code reads the same signal for the push; this is the state the model shows and the light of
            // a powered rail). An activator rail does the same for a cart that is ridden.
            const bool on = hasNeighborSignal(x, y, z);
            if (on != isTrue(b, "powered")) host_.setBlock(x, y, z, registry_.with(b, "powered", on ? "true" : "false"));
            return;
        }
        case kNoteBlock: {
            // NoteBlock.updateShape: the instrument is worked out again whenever a block above or below the note block changes, so that a note
            // block moved onto stone sounds like a drum and one onto planks like a bass. Then NoteBlock.neighborChanged: a signal that arrives
            // plays the note once, and one that stays on does not play it again.
            const std::string instrument = noteInstrument(x, y, z);
            Block state = b;
            if (!instrument.empty() && registry_.get(b, "instrument") != instrument) {
                state = registry_.with(b, "instrument", instrument);
                host_.setBlock(x, y, z, state);
            }
            const bool on = hasNeighborSignal(x, y, z);
            if (on != isTrue(b, "powered")) {
                host_.setBlock(x, y, z, registry_.with(state, "powered", on ? "true" : "false"));
                if (on) {
                    // NoteBlock.playNote: a note block that is not being imitated through a mob head plays nothing at all while a block stands
                    // on it (the note has to escape upwards). Then NoteBlock.triggerEvent: the instrument's own event, three blocks loud, at the
                    // pitch NoteBlock.getPitchFromNote gives the note -- a semitone a note above the twelfth -- or plain 1 for an instrument that
                    // cannot be tuned (a mob head). A custom head's sound is the skull's own, which this does not have: it plays nothing.
                    const bool head = instrumentWorksAbove(instrument);
                    if (head || registry_.isAir(block(x, y + 1, z))) {
                        const int note = std::atoi(std::string(registry_.get(b, "note")).c_str());
                        const float pitch = head ? 1.0f : static_cast<float>(std::pow(2.0, (note - 12) / 12.0));
                        if (instrument == "custom_head") return;
                        snd(std::string("block.note_block.") + (head ? "imitate." : "") + (instrument.empty() ? "harp" : instrument), 3.0f, pitch, x, y, z);
                        vibrate(x, y, z, vibration::noteBlockPlay);
                    }
                }
            }
            return;
        }
        case kLever:
        case kStoneButton:
        case kWoodButton: {  // a lever or button needs the block it stands on
            const int connected = attachedFace(b);
            if (connected < 0) return;
            const int f = opp(connected);
            if (!sturdy(block(x + kDx[f], y + kDy[f], z + kDz[f]))) {
                host_.setBlock(x, y, z, Block::Air);
                const Item item = itemRegistry().itemOfBlock(registry_.state(b).block);
                if (item != Item::Air && host_.drop) host_.drop(ItemStack(item, 1), x + 0.5, y + 0.5, z + 0.5);
            }
            return;
        }
        case kStonePlate:
        case kWoodPlate:
        case kLightPlate:
        case kHeavyPlate: plates_.insert({x, y, z}); return;
        case kDaylight:
            // DaylightDetectorBlock: the block entity's ticker reads the sky twenty ticks at a time (see tick()). The detector is put in the list
            // the first time it is looked at, and read once right away so a detector placed in daylight answers before those twenty ticks are up.
            if (detectors_.insert({x, y, z}).second) daylightCheck(x, y, z);
            return;
        case kTarget:
            // TargetBlock has no neighbourChanged of its own: its power comes from what a projectile did to it (projectileHit), and its own
            // scheduled tick is what takes it away again.
            return;
        case kTripwire: {
            // TripWireBlock.updateShape: the pieces of string on either side of it, and the hooks that point at it. onPlace then tells the
            // hooks at its ends that it is there (updateSource), and the line is checked every tick for something lying in it (see tick()).
            const Block next = tripwireState(x, y, z, b);
            if (next != b) host_.setBlock(x, y, z, next);
            tripwires_.insert({x, y, z});
            tripwireSource(x, y, z, next);
            return;
        }
        case kTripwireHook: {
            // TripWireHookBlock.canSurvive: a hook hangs on the wall it points away from, and falls off its own accord when that is gone.
            const int facing = faceOf(b);
            const int wx = x + kDx[facing < 0 ? 0 : opp(facing)], wz = z + kDz[facing < 0 ? 0 : opp(facing)];
            if (facing < 0 || !sturdy(block(wx, y, wz))) {
                host_.setBlock(x, y, z, Block::Air);
                hooks_.erase({x, y, z});
                const Item item = itemRegistry().itemOfBlock(registry_.state(b).block);
                if (item != Item::Air && host_.drop) host_.drop(ItemStack(item, 1), x + 0.5, y + 0.5, z + 0.5);
                return;
            }
            // TripWireHookBlock.calculateState, run whenever the hook or anything near it is looked at -- which is how the hook at the far end
            // of a line learns that the line was broken (the game does that from affectNeighborsAfterRemoval; there is no such call here).
            hooks_.insert({x, y, z});
            hookState(x, y, z, -1, Block::Air);
            return;
        }
        case kSculkSensor:
        case kCalibratedSculkSensor:
            // SculkSensorBlock: the block entity listens to the world's game events (vibrate) and its own phase ticks down (runScheduled). It
            // is remembered here so that an event near it finds it. A sensor put down with power still in it (its block entity kept the state)
            // clears it, as SculkSensorBlock.onPlace does. (A calibrated sensor is the same block with a facing, ten active ticks and sixteen
            // blocks of hearing, and it filters what it hears in vibrate.)
            sensors_.insert({x, y, z});
            if (std::atoi(std::string(registry_.get(b, "power")).c_str()) != 0 && scheduled_.count({x, y, z}) == 0) {
                host_.setBlock(x, y, z, registry_.with(b, "power", "0"));
            }
            return;
        case kCopperBulb: {
            // CopperBulbBlock.checkAndFlip: a signal that arrives flips the bulb -- on from dark, off from lit, which is why two pulses turn it
            // on and off again -- and the signal going away clears `powered` and leaves the light where it is.
            const bool on = hasNeighborSignal(x, y, z);
            if (on == isTrue(b, "powered")) return;
            Block next = b;
            if (!isTrue(b, "powered")) {
                next = registry_.with(next, "lit", isTrue(b, "lit") ? "false" : "true");
                snd(std::string("block.copper_bulb.turn_") + (isTrue(next, "lit") ? "on" : "off"), 1.0f, 1.0f, x, y, z);
            }
            host_.setBlock(x, y, z, registry_.with(next, "powered", on ? "true" : "false"));
            return;
        }
        case kJukebox:
        case kLightningRod:
        case kTrappedChest:
            // Nothing of their own to work out: a jukebox plays until its record is taken out, a rod waits for a bolt (lightningStrike), and a
            // trapped chest answers with what its window's open count is.
            return;
        default: return;
    }
}

void Redstone::runScheduled(int x, int y, int z) {
    const Block b = block(x, y, z);
    switch (kindOf(b)) {
        case kTorch:
        case kWallTorch: {
            const bool wall = kindOf(b) == kWallTorch;
            const int f = wall ? opp(faceOf(b)) : kD;
            const bool input = f >= 0 && signalAt(x + kDx[f], y + kDy[f], z + kDz[f], f) > 0;
            const bool lit = isTrue(b, "lit");
            const std::array<int, 3> pos = {x, y, z};
            if (burned_.erase(pos) != 0) {  // the 160-tick tick a burnt out torch schedules: it lights again if nothing is powering it
                if (!input) host_.setBlock(x, y, z, registry_.with(b, "lit", "true"));
                return;
            }
            if (lit == input) {
                // RedstoneTorchBlock: eight toggles within sixty ticks is a burnout -- the torch fizzes, goes out, and is
                // dark for 160 ticks. A clock built out of torches is meant to stop like this; without it a fast enough
                // one runs for ever (and every flip is a whole neighbour update of its own).
                std::deque<long long>& toggles = torchToggles_[pos];
                while (!toggles.empty() && time_ - toggles.front() > 60) toggles.pop_front();
                toggles.push_back(time_);
                if (toggles.size() >= 8) {
                    toggles.clear();
                    burned_.insert(pos);
                    host_.setBlock(x, y, z, registry_.with(b, "lit", "false"));
                    snd("random.fizz", 0.5f, 1.5f, x, y, z);
                    schedule(x, y, z, 160);
                    return;
                }
                host_.setBlock(x, y, z, registry_.with(b, "lit", lit ? "false" : "true"));
            }
            return;
        }
        case kRepeater: {
            const bool powered = isTrue(b, "powered"), should = repeaterInput(x, y, z, b) > 0;
            const int delay = std::max(1, std::atoi(std::string(registry_.get(b, "delay")).c_str())) * 2;
            if (repeaterLocked(x, y, z, b)) return;  // (locked: its output is held where it is)
            if (powered && !should) {
                host_.setBlock(x, y, z, registry_.with(b, "powered", "false"));
            } else if (!powered) {
                host_.setBlock(x, y, z, registry_.with(b, "powered", "true"));
                if (!should) schedule(x, y, z, delay);
            }
            return;
        }
        case kPiston: {  // the piston's own tick (PistonBaseBlock's block event): it extends or retracts now
            const int facing = faceOf(b, "facing");
            if (facing < 0) return;
            const bool powered = pistonSignal(x, y, z, facing);
            const bool extended = isTrue(b, "extended");
            if (powered == extended) return;  // (the signal went away again while the tick was waiting)
            const int fx = x + kDx[facing], fy = y + kDy[facing], fz = z + kDz[facing];
            const bool sticky = registry_.type(b).name.find("sticky") != std::string::npos;
            const auto sound = [&](const char* event, float volume) {
                if (host_.sound) host_.sound(event, volume, 1.0f, x + 0.5, y + 0.5, z + 0.5);
            };
            const auto pistonHead = registry_.find("piston_head");
            if (!pistonHead) return;
            Block head = registry_.with(*pistonHead, "facing", kFaceName[facing]);
            head = registry_.with(head, "type", sticky ? "sticky" : "normal");
            // The `short` state is never set by the game either: PistonHeadBlock's default has it false and PistonBaseBlock.moveBlocks sets only
            // facing and type. A short head is only a shape PistonMovingBlockEntity.getCollisionRelatedBlockState draws for a retracting moving
            // block, which this Redstone does not have (it moves a structure in one tick), so a head here is a full one. What a moving block would
            // also have done is shove a body standing where a block arrives: nothing here does that, so a body is left inside the block that moved
            // onto it (see the class comment for why the two-tick shove is not ported).
            head = registry_.with(head, "short", "false");
            PushStructure plan;
            // PistonBaseBlock.moveBlocks: every block of the structure goes one cell along, and every cell it leaves behind is cleared --
            // except the one the head stands in, which the head itself fills. The blocks are all read before anything is written (the game
            // keeps them in a map for the same reason), so the cells telescope into each other without a block being lost.
            const int moveDir = powered ? facing : opp(facing);
            const auto moveStructure = [&](const PushStructure& moved) {
                std::vector<Block> blocks;  // (read before anything is written: the cells telescope into each other)
                blocks.reserve(moved.move.size());
                for (const std::array<int, 3>& at : moved.move) blocks.push_back(block(at[0], at[1], at[2]));
                std::set<std::array<int, 3>> filled;
                for (const std::array<int, 3>& at : moved.move) {
                    filled.insert({at[0] + kDx[moveDir], at[1] + kDy[moveDir], at[2] + kDz[moveDir]});
                }
                if (powered) {
                    for (std::size_t i = moved.move.size(); i-- > 0;) {
                        const std::array<int, 3>& at = moved.move[i];
                        host_.setBlock(at[0] + kDx[moveDir], at[1] + kDy[moveDir], at[2] + kDz[moveDir], blocks[i]);
                    }
                } else {
                    for (std::size_t i = 0; i < moved.move.size(); ++i) {
                        const std::array<int, 3>& at = moved.move[i];
                        host_.setBlock(at[0] + kDx[moveDir], at[1] + kDy[moveDir], at[2] + kDz[moveDir], blocks[i]);
                    }
                }
                for (const std::array<int, 3>& at : moved.move) {
                    if (filled.count(at) != 0) continue;  // (a block of the structure moved into it)
                    host_.setBlock(at[0], at[1], at[2], Block::Air);
                }
            };
            if (powered) {
                // PistonStructureResolver: what moves is the whole structure in front of the piston -- the run of blocks it pushes, out
                // through any slime or honey blocks beside it, twelve blocks at most. A block in the way that the game pops (a torch, a
                // rail, dust, a flower, water) is broken as the structure moves into its cell; a block that cannot move at all (obsidian,
                // a chest, another piston) stops the whole move and the piston stays put.
                if (!resolvePush(x, y, z, facing, true, plan)) return;
                for (const std::array<int, 3>& at : plan.destroy) {
                    const Block gone = block(at[0], at[1], at[2]);
                    host_.setBlock(at[0], at[1], at[2], Block::Air);
                    // (Block.dropResources: what a block broken this way gives, which for water and fire is nothing)
                    const Item item = itemRegistry().itemOfBlock(registry_.state(gone).block);
                    if (item != Item::Air && host_.drop) host_.drop(ItemStack(item, 1), at[0] + 0.5, at[1] + 0.5, at[2] + 0.5);
                }
                moveStructure(plan);
                host_.setBlock(fx, fy, fz, head);
                host_.setBlock(x, y, z, registry_.with(b, "extended", "true"));
                sound("block.piston.extend", 0.5f);
            } else {
                const Block front = block(fx, fy, fz);
                const bool hasHead = registry_.state(front).block == registry_.state(*pistonHead).block;
                // PistonBaseBlock.moveBlocks takes the head away before the structure is resolved: the piston's own body must not be part of
                // the run in front of it (a sticky piston pulling its block back would otherwise stop at its own head).
                if (hasHead) host_.setBlock(fx, fy, fz, Block::Air);
                if (hasHead) {
                    // A sticky piston pulls back the structure its head holds (the block in front of the head and whatever is stuck to
                    // the slime and honey blocks in it); a plain one, and one whose structure cannot come, just lets go of the head.
                    if (sticky && resolvePush(x, y, z, facing, false, plan) && !plan.move.empty()) moveStructure(plan);
                }
                host_.setBlock(x, y, z, registry_.with(b, "extended", "false"));
                sound("block.piston.contract", 0.5f);
            }
            return;
        }
        case kComparator: {
            // ComparatorBlock.tick: the output the comparator should be giving out is worked out again now, and if it has changed
            // the blocks that read it look again (nothing in the world changed, so the neighbour update has to be asked for here).
            const std::array<int, 3> pos = {x, y, z};
            const int out = comparatorOutput(x, y, z, b);
            int& held = comparatorOut_[pos];
            const bool changed = held != out;
            held = out;
            // The state's own `powered` flag is the bright torch (ComparatorBlock keeps it with the output).
            if (isTrue(b, "powered") != (out > 0)) host_.setBlock(x, y, z, registry_.with(b, "powered", out > 0 ? "true" : "false"));
            else if (changed) enqueueAround(x, y, z);
            return;
        }
        case kLamp:
            if (isTrue(b, "lit") && !hasNeighborSignal(x, y, z)) host_.setBlock(x, y, z, registry_.with(b, "lit", "false"));
            return;
        case kStoneButton:
        case kWoodButton:
            if (isTrue(b, "powered")) press(x, y, z, b, false);
            return;
        case kObserver:
            if (isTrue(b, "powered")) {
                host_.setBlock(x, y, z, registry_.with(b, "powered", "false"));
            } else {
                host_.setBlock(x, y, z, registry_.with(b, "powered", "true"));
                schedule(x, y, z, 2);
            }
            return;
        case kDispenser:
            // DispenserBlock.tick: the four-tick tick that DispenserBlock.neighborChanged scheduled. It does not look at the
            // power again (a pulse one tick long still fires once), and the item out is the session's to choose and throw.
            if (host_.dispense) host_.dispense(x, y, z);
            return;
        case kCrafter:
            // CrafterBlock.tick (its four-tick delay): the pulse that started it has been and gone, so the craft happens whatever the
            // power is now (a one-tick button crafts once). The grid and what it makes are the block entity's; the session works out the
            // recipe and throws the result out in front (world/block_containers.hpp: craftFromGrid).
            if (host_.craft) host_.craft(x, y, z);
            return;
        case kTarget:
            // TargetBlock.tick: the twenty (an arrow) or eight ticks of output a hit gave it are up, and the block goes back to nothing.
            if (std::atoi(std::string(registry_.get(b, "power")).c_str()) != 0) host_.setBlock(x, y, z, registry_.with(b, "power", "0"));
            return;
        case kSculkSensor:
        case kCalibratedSculkSensor: {
            // SculkSensorBlock.tick: an active sensor deactivates -- cooldown, no power, and a ten-tick tick to go quiet -- and a cooling one
            // goes back to inactive, which is when its tendrils stop clicking. (The calibrated sensor inherits both, and only its active ticks --
            // ten of them -- and its facing differ.)
            const std::string_view phase = registry_.get(b, "sculk_sensor_phase");
            if (phase == "active") {
                Block next = registry_.with(b, "sculk_sensor_phase", "cooldown");
                next = registry_.with(next, "power", "0");
                host_.setBlock(x, y, z, next);
                schedule(x, y, z, 10);  // (COOLDOWN_TICKS)
            } else if (phase == "cooldown") {
                host_.setBlock(x, y, z, registry_.with(b, "sculk_sensor_phase", "inactive"));
                if (!isTrue(b, "waterlogged")) snd("block.sculk_sensor.clicking_stop", 1.0f, 0.8f + static_cast<float>(rng_() % 1000) / 5000.0f, x, y, z);
            }
            return;
        }
        case kLightningRod:
            // LightningRodBlock.tick: the eight ticks a bolt gave the rod are up.
            if (isTrue(b, "powered")) host_.setBlock(x, y, z, registry_.with(b, "powered", "false"));
            return;
        case kTripwireHook:
            // TripWireHookBlock.tick: the ten-tick recheck a string change put out -- the line is walked again, in case something on it was
            // broken without this Redstone being told of it.
            hookState(x, y, z, -1, Block::Air);
            return;
        default: return;
    }
}

void Redstone::tick() {
    // A tick can change a great many blocks (a piston's structure, a row of lamps, a clock's dust): one remesh per section at the end of it.
    const BatchScope batch(host_.beginBatch, host_.endBatch);
    ++time_;
    while (!due_.empty() && due_.begin()->first <= time_) {
        const std::array<int, 3> pos = due_.begin()->second;
        due_.erase(due_.begin());
        scheduled_.erase(pos);
        if (level_.isLoaded(pos[0], pos[2])) runScheduled(pos[0], pos[1], pos[2]);
    }
    const std::set<std::array<int, 3>> plates = plates_;
    for (const std::array<int, 3>& p : plates) plateCheck(p[0], p[1], p[2]);
    // TripWireBlock.checkPressed, which a string runs while something is in it and one tick after the last thing leaves it: checked every
    // tick here, like the plates above.
    if (!tripwires_.empty()) {
        const std::set<std::array<int, 3>> lines = tripwires_;
        for (const std::array<int, 3>& p : lines) {
            if (level_.isLoaded(p[0], p[2])) tripwireCheck(p[0], p[1], p[2]);
        }
    }
    // SculkSensorBlockEntity's own ticker (VibrationSystem.Ticker): a vibration that has travelled far enough reaches its sensor, which turns
    // active with the power it was given.
    if (!sensorFlight_.empty()) {
        for (auto it = sensorFlight_.begin(); it != sensorFlight_.end();) {
            if (it->second.arrives > time_) {
                ++it;
                continue;
            }
            const std::array<int, 3> at = it->first;
            const Vibration flight = it->second;
            it = sensorFlight_.erase(it);
            if (level_.isLoaded(at[0], at[2])) sensorActivate(at[0], at[1], at[2], flight.power, flight.frequency);
        }
    }
    // DaylightDetectorBlock's block entity ticks once every twenty game ticks (gameTime % 20 == 0), which is what reads the sky again.
    if (time_ % 20 == 0) {
        const std::set<std::array<int, 3>> detectors = detectors_;
        for (const std::array<int, 3>& p : detectors) {
            if (level_.isLoaded(p[0], p[2])) daylightCheck(p[0], p[1], p[2]);
        }
    }
    process();
}

// TargetBlock.getRedstoneStrength: how near the middle of the face the hit was -- the two axes across that face, each half a block from its
// middle at the rim and nothing at the middle, so 15 dead centre and 1 at the edge. Then updateRedstoneOutput: twenty ticks of it from an arrow,
// eight from anything else, and a hit while that tick is already running leaves the block as it is (it does not start the count again).
void Redstone::projectileHit(int x, int y, int z, double hitX, double hitY, double hitZ, int face, bool arrow) {
    const Block b = block(x, y, z);
    if (kindOf(b) != kTarget || face < 0 || face > 5) return;
    const auto frac = [](double v) { return v - std::floor(v); };
    const double dx = std::fabs(frac(hitX) - 0.5), dy = std::fabs(frac(hitY) - 0.5), dz = std::fabs(frac(hitZ) - 0.5);
    const double across = face / 2 == kU / 2 ? std::max(dx, dz) : face / 2 == kS / 2 ? std::max(dx, dy) : std::max(dy, dz);
    const int strength = std::max(1, static_cast<int>(std::ceil(15.0 * std::clamp((0.5 - across) / 0.5, 0.0, 1.0))));
    if (scheduled_.count({x, y, z}) != 0) return;  // (LevelTickAccess.hasScheduledTick: a hit does not restart the count)
    host_.setBlock(x, y, z, registry_.with(b, "power", std::to_string(strength)));
    schedule(x, y, z, arrow ? 20 : 8);
}

bool Redstone::use(int x, int y, int z) {
    const Block b = block(x, y, z);
    switch (kindOf(b)) {
        case kLever: {
            const bool on = !isTrue(b, "powered");
            host_.setBlock(x, y, z, registry_.with(b, "powered", on ? "true" : "false"));
            snd("block.lever.click", 0.3f, on ? 0.6f : 0.5f, x, y, z);
            return true;
        }
        case kDaylight: {
            // DaylightDetectorBlock.useWithoutItem: a hand turns it over, and it reads the sky again at once with the other side up.
            host_.setBlock(x, y, z, registry_.with(b, "inverted", isTrue(b, "inverted") ? "false" : "true"));
            daylightCheck(x, y, z);
            return true;
        }
        case kStoneButton:
        case kWoodButton:
            if (!isTrue(b, "powered")) press(x, y, z, b, true);
            return true;
        case kDoor:
        case kTrapdoor:
        case kGate: setOpen(x, y, z, b, !isTrue(b, "open"), isTrue(b, "powered"), true); return true;
        case kComparator: {
            // Right-click toggles the comparator between "compare" and "subtract" mode.
            const bool subtract = registry_.get(b, "mode") == "subtract";
            host_.setBlock(x, y, z, registry_.with(b, "mode", subtract ? "compare" : "subtract"));
            snd("block.comparator.click", 0.3f, subtract ? 0.5f : 0.6f, x, y, z);
            return true;
        }
        default: return false;  // (an iron door or trapdoor only answers to power)
    }
}

}  // namespace falcon
