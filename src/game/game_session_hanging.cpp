#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <random>

// GameSession: the paintings and item frames hung on the blocks of a world of this computer. A picture or a frame is put on a wall face
// the player looks at (PaintingItem.useOn / ItemFrameItem.useOn); a right click on a frame puts an item in it or turns what is in it, a
// left click takes the item out or breaks what it hangs on, and both are saved with the dimension they are in, as boats are.

namespace falcon {

using namespace session;

namespace {

namespace fs = std::filesystem;

// The way a picture on this face of a block looks (-1 for a floor or a ceiling: the renderers turn a picture about the vertical only).
int facingOfFace(int face) {
    switch (face) {
        case kEast: return 3;
        case kWest: return 1;
        case kSouth: return 0;
        case kNorth: return 2;
        default: return -1;
    }
}

bool isFrameItem(const std::string& name) { return name == "item_frame" || name == "glow_item_frame"; }

// Where the line from `origin` along `direction` first enters `box`, within `reach` (a slab test). False when it misses. (The same
// test game_session_boats.cpp makes for a boat.)
bool rayEntersAabb(const std::array<double, 3>& origin, const std::array<double, 3>& direction, const Aabb& box, double reach, double& distance) {
    double tMin = 0.0, tMax = reach;
    for (int a = 0; a < 3; ++a) {
        const double o = origin[static_cast<std::size_t>(a)], d = direction[static_cast<std::size_t>(a)];
        const double lo = box.min(a), hi = box.max(a);
        if (std::abs(d) < 1.0e-12) {
            if (o < lo || o > hi) return false;
            continue;
        }
        double t1 = (lo - o) / d, t2 = (hi - o) / d;
        if (t1 > t2) std::swap(t1, t2);
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        if (tMin > tMax) return false;
    }
    if (tMin < 0.0 || tMin > reach) return false;
    distance = tMin;
    return true;
}

}  // namespace

// The box a painting or a frame fills: as wide and as high as what it covers, a sixteenth of a block thick against the wall.
Aabb GameSession::localHangingBox(const LocalHanging& cell) const {
    const PaintingPlacement place = placePainting(cell.x, cell.y, cell.z, cell.facing, cell.frame ? 1 : cell.width, cell.frame ? 1 : cell.height);
    const double halfWidth = cell.frame ? 0.375 : cell.width / 2.0;  // (a frame's box is 12 pixels square)
    const double halfHeight = cell.frame ? 0.375 : cell.height / 2.0;
    const int f = ((cell.facing % kHangingFacings) + kHangingFacings) % kHangingFacings;
    const bool acrossX = kFacingStep[f][0] != 0;  // (a picture on a wall to its west or east is thin in x)
    const double hx = acrossX ? 0.03125 : halfWidth;
    const double hz = acrossX ? halfWidth : 0.03125;
    return {place.middle[0] - hx, place.middle[1] - halfHeight, place.middle[2] - hz, place.middle[0] + hx, place.middle[1] + halfHeight, place.middle[2] + hz};
}

// The game's painting variants: one JSON file for each in data/minecraft/painting_variant, with the picture's name and its size. Read
// once; the order is the files' own (a run shuffles its own copy).
const std::vector<PaintingVariant>& GameSession::paintingVariants() {
    if (paintingVariantsTried_) return paintingVariants_;
    paintingVariantsTried_ = true;
    const fs::path root = dataRoot_ / "data" / "minecraft" / "painting_variant";
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".json") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& file : files) {
        std::ifstream in(file);
        if (!in) continue;
        const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
        if (doc.is_discarded() || !doc.is_object()) continue;
        PaintingVariant variant;
        if (doc.contains("asset_id") && doc["asset_id"].is_string()) variant.asset = doc["asset_id"].get<std::string>();
        if (variant.asset.compare(0, 10, "minecraft:") == 0) variant.asset.erase(0, 10);
        if (doc.contains("width") && doc["width"].is_number_integer()) variant.width = doc["width"].get<int>();
        if (doc.contains("height") && doc["height"].is_number_integer()) variant.height = doc["height"].get<int>();
        if (!variant.asset.empty()) paintingVariants_.push_back(std::move(variant));
    }
    if (paintingVariants_.empty()) falcon::log::line("no painting variants in %s: paintings cannot be put down\n", root.string().c_str());
    return paintingVariants_;
}

// Whether a block is one a picture may hang over: air, or what a block put down would replace (Painting.survives).
bool GameSession::canHangOver(int x, int y, int z) const {
    if (y < kMinY || y >= kMaxY) return false;
    const Block block = renderer_.level().block(x, y, z);
    return registry_->isAir(block) || registry_->state(block).has(kStateReplaceable);
}

// Whether another painting or frame already covers this cell (two hangings may not share one).
bool GameSession::hangingCovers(int x, int y, int z) const {
    for (const LocalHanging& other : localHangings_) {
        const PaintingPlacement place = placePainting(other.x, other.y, other.z, other.facing, other.frame ? 1 : other.width, other.frame ? 1 : other.height);
        for (const std::array<int, 3>& cell : place.cells) {
            if (cell[0] == x && cell[1] == y && cell[2] == z) return true;
        }
    }
    return false;
}

// PaintingItem.useOn / ItemFrameItem.useOn: on the wall face the player looks at (the block behind it must be one, not air or a plant).
// A painting takes the first of the game's variants shuffled into a new order that fits at the clicked place, as Painting.create's
// selectMotive does; a frame is one cell, which must be free and empty of blocks.
bool GameSession::placeHanging(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || !target_) return false;
    const std::string& name = stack.type().name;
    const bool painting = name == "painting";
    if (!painting && !isFrameItem(name)) return false;
    const int facing = facingOfFace(target_->face);
    if (facing < 0) return false;  // a picture hangs on a wall, not on a floor or a ceiling
    const std::array<int, 3> at = target_->placePosition();
    if (at[1] < kMinY || at[1] >= kMaxY) return false;
    const Block wall = renderer_.level().block(target_->x, target_->y, target_->z);
    if (registry_->isAir(wall) || registry_->state(wall).has(kStateReplaceable)) return false;
    const std::array<double, 3> soundAt = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    if (painting) {
        std::vector<PaintingVariant> variants = paintingVariants();
        if (variants.empty()) return false;
        std::shuffle(variants.begin(), variants.end(), rng_);  // (Painting.create: Collections.shuffle of every variant, the first that fits)
        for (const PaintingVariant& variant : variants) {
            const PaintingPlacement place = placePainting(at[0], at[1], at[2], facing, variant.width, variant.height);
            bool fits = true;
            for (const std::array<int, 3>& cell : place.cells) {
                if (!canHangOver(cell[0], cell[1], cell[2]) || hangingCovers(cell[0], cell[1], cell[2])) {
                    fits = false;
                    break;
                }
            }
            if (!fits) continue;
            LocalHanging placed;
            placed.variant = variant.asset;
            placed.width = variant.width;
            placed.height = variant.height;
            placed.x = at[0];
            placed.y = at[1];
            placed.z = at[2];
            placed.facing = facing;
            placed.id = nextHangingId_++;
            localHangings_.push_back(placed);
            falcon::log::line("hung the painting %s (%dx%d) at %d %d %d\n", variant.asset.c_str(), variant.width, variant.height, at[0], at[1], at[2]);
            playWorldSound("entity.painting.place", SoundSource::Neutral, 1.0f, 1.0f, &soundAt);
            if (!creative()) {
                stack.shrink(1);
                if (stack.isEmpty()) stack = ItemStack();
            }
            return true;
        }
        return false;  // (no picture of the game's fits here: nothing is used up)
    }
    if (!canHangOver(at[0], at[1], at[2]) || hangingCovers(at[0], at[1], at[2])) return false;
    LocalHanging placed;
    placed.frame = true;
    placed.glow = name == "glow_item_frame";
    placed.x = at[0];
    placed.y = at[1];
    placed.z = at[2];
    placed.facing = facing;
    placed.id = nextHangingId_++;
    localHangings_.push_back(placed);
    falcon::log::line("hung a%s item frame at %d %d %d\n", placed.glow ? " glow" : "n", at[0], at[1], at[2]);
    playWorldSound("entity.item_frame.place", SoundSource::Neutral, 1.0f, 1.0f, &soundAt);
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

// The hanging under the crosshair (its id, or -1): its box is as wide as what it covers and a sixteenth thick against the wall, so a
// click lands on it rather than on the block behind.
int GameSession::localHangingUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int best = -1;
    double bestDistance = maxDistance + 1.0e-6;  // (a picture's back face is the wall's own face: a click straight on is as far as the block)
    for (const LocalHanging& hanging : localHangings_) {
        double hit = 0.0;
        if (rayEntersAabb(eye, look, localHangingBox(hanging), bestDistance, hit) && hit <= bestDistance) {
            bestDistance = hit;
            best = hanging.id;
        }
    }
    if (best >= 0 && distance != nullptr) *distance = bestDistance;
    return best;
}

GameSession::LocalHanging* GameSession::localHanging(int id) {
    for (LocalHanging& hanging : localHangings_) {
        if (hanging.id == id) return &hanging;
    }
    return nullptr;
}

// Player.attack on a hanging entity. An ItemFrame gives up what it holds to a blow (ItemFrame.dropItem) and, empty, breaks; a painting
// and an empty frame break and drop themselves (Painting.hurtServer). A creative player's blow is an instabuild one: it takes the item
// and the frame in one go.
void GameSession::hitLocalHanging(int id) {
    LocalHanging* hanging = localHanging(id);
    if (hanging == nullptr) return;
    const PaintingPlacement place = placePainting(hanging->x, hanging->y, hanging->z, hanging->facing, hanging->frame ? 1 : hanging->width, hanging->frame ? 1 : hanging->height);
    const std::array<double, 3> where = place.middle;
    if (!hanging->frame) {
        playWorldSound("entity.painting.break", SoundSource::Neutral, 1.0f, 1.0f, &where);
        breakLocalHanging(id, true);
        return;
    }
    if (!hanging->item.isEmpty()) {
        playWorldSound("entity.item_frame.remove_item", SoundSource::Neutral, 1.0f, 1.0f, &where);
        itemEntities_.spawn(hanging->item, where[0], where[1] - 0.125, where[2], (randomFloat() - 0.5) * 0.2, 0.1, (randomFloat() - 0.5) * 0.2, 10, randomFloat() * 6.2831855f);
        hanging->item = ItemStack();
        hanging->rotation = 0;
        if (!creative()) return;
    }
    playWorldSound("entity.item_frame.break", SoundSource::Neutral, 1.0f, 1.0f, &where);
    breakLocalHanging(id, true);
}

void GameSession::breakLocalHanging(int id, bool drop) {
    for (auto it = localHangings_.begin(); it != localHangings_.end(); ++it) {
        if (it->id != id) continue;
        const LocalHanging& hanging = *it;
        if (drop && gameRuleOn("entity_drops")) {
            const char* itemName = hanging.frame ? (hanging.glow ? "glow_item_frame" : "item_frame") : "painting";
            if (const auto item = itemRegistry().find(itemName); item && *item != Item::Air) {
                const PaintingPlacement place = placePainting(hanging.x, hanging.y, hanging.z, hanging.facing, hanging.frame ? 1 : hanging.width, hanging.frame ? 1 : hanging.height);
                itemEntities_.spawn(ItemStack(*item, 1), place.middle[0], place.middle[1] - 0.125, place.middle[2], (randomFloat() - 0.5) * 0.2, 0.1, (randomFloat() - 0.5) * 0.2, 10,
                                    randomFloat() * 6.2831855f);
            }
        }
        localHangings_.erase(it);
        return;
    }
}

// A right click on a frame: ItemFrame.interact puts the held item in when the frame is empty (one of the stack: the creative player keeps
// the rest) and turns what is in it an eighth of a turn otherwise, with the sound of each.
void GameSession::interactLocalHanging(int id, bool offhand) {
    LocalHanging* hanging = localHanging(id);
    if (hanging == nullptr || !hanging->frame) return;
    const PaintingPlacement place = placePainting(hanging->x, hanging->y, hanging->z, hanging->facing, 1, 1);
    const std::array<double, 3> where = place.middle;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (hanging->item.isEmpty()) {
        if (held.isEmpty()) return;
        hanging->item = held.copyWithCount(1);
        hanging->rotation = 0;
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        falcon::log::line("put %s in the item frame at %d %d %d\n", hanging->item.type().name.c_str(), hanging->x, hanging->y, hanging->z);
        playWorldSound("entity.item_frame.add_item", SoundSource::Neutral, 1.0f, 1.0f, &where);
        return;
    }
    hanging->rotation = (hanging->rotation + 1) & 7;
    falcon::log::line("turned the item in the frame at %d %d %d to %d/8\n", hanging->x, hanging->y, hanging->z, hanging->rotation);
    playWorldSound("entity.item_frame.rotate_item", SoundSource::Neutral, 1.0f, 1.0f, &where);
}

// HangingEntity.tick: a picture or a frame whose wall is gone, or that a block or another hanging was put into, falls down and drops.
void GameSession::tickLocalHangings() {
    if (localHangings_.empty()) return;
    for (auto it = localHangings_.begin(); it != localHangings_.end();) {
        const LocalHanging hanging = *it;  // (a copy: the one in the list is gone before its drop is put in the world)
        // A picture in a chunk that is not loaded is not looked at: the blocks around it read as air and it would fall down.
        if (renderer_.level().chunk(ChunkPos{chunkOf(hanging.x), chunkOf(hanging.z)}) == nullptr) {
            ++it;
            continue;
        }
        const PaintingPlacement place = placePainting(hanging.x, hanging.y, hanging.z, hanging.facing, hanging.frame ? 1 : hanging.width, hanging.frame ? 1 : hanging.height);
        const int f = ((hanging.facing % kHangingFacings) + kHangingFacings) % kHangingFacings;
        const int dx = kFacingStep[f][0], dz = kFacingStep[f][1];
        bool survives = true;
        for (const std::array<int, 3>& cell : place.cells) {
            const Block wall = renderer_.level().block(cell[0] - dx, cell[1], cell[2] - dz);
            if (registry_->isAir(wall) || !canHangOver(cell[0], cell[1], cell[2])) {
                survives = false;
                break;
            }
        }
        if (survives) {
            ++it;
            continue;
        }
        it = localHangings_.erase(it);
        playWorldSound(hanging.frame ? "entity.item_frame.break" : "entity.painting.break", SoundSource::Neutral, 1.0f, 1.0f, &place.middle);
        if (!gameRuleOn("entity_drops")) continue;
        const auto drop = [&](const ItemStack& stack) {
            if (stack.isEmpty()) return;
            itemEntities_.spawn(stack, place.middle[0], place.middle[1] - 0.125, place.middle[2], 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
        };
        const char* itemName = hanging.frame ? (hanging.glow ? "glow_item_frame" : "item_frame") : "painting";
        if (const auto item = itemRegistry().find(itemName); item && *item != Item::Air) drop(ItemStack(*item, 1));
        if (hanging.frame) drop(hanging.item);  // what the frame held comes out too
    }
}

// The paintings and item frames of the dimension the player is in, drawn with the same renderers a server's are (MobRenderer): the
// picture of a painting, or a frame with the picture of what it holds. A glow frame's item is drawn at full brightness, as the game's
// ItemFrameRenderer does (packed light 0xF000F0: sky and block both 15).
void GameSession::renderLocalHangings(const std::array<double, 3>& camPos) {
    if (remote_ || !mobs_ || localHangings_.empty()) return;
    const Matrix4f viewProj = renderer_.viewProjection();
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    for (const LocalHanging& hanging : localHangings_) {
        const PaintingPlacement place = placePainting(hanging.x, hanging.y, hanging.z, hanging.facing, hanging.frame ? 1 : hanging.width, hanging.frame ? 1 : hanging.height);
        const std::array<double, 3>& middle = place.middle;
        const int cx = chunkOf(static_cast<int>(std::floor(middle[0])));
        const int cz = chunkOf(static_cast<int>(std::floor(middle[2])));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = middle[0] - camPos[0], dz = middle[2] - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(middle[0])), static_cast<int>(std::floor(middle[1])), static_cast<int>(std::floor(middle[2])), sky, block);
        const std::array<float, 3> light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        const float yaw = static_cast<float>(hanging.facing) * 90.0f;
        if (!hanging.frame) {
            mobs_->renderPainting(viewProj, camPos, hanging.variant, hanging.width, hanging.height, middle, yaw, light);
            continue;
        }
        const Texture2D* icon = nullptr;
        if (!hanging.item.isEmpty()) {  // the picture of the item, made the first time it is seen
            if (hanging.item.type().name == "filled_map" && hanging.item.mapId >= 0) {
                // ItemFrameRenderer draws a map as the map itself (the picture the world has filled in), not as the map item's icon.
                icon = mapTexture(hanging.item.mapId);
            } else {
                const int key = static_cast<int>(hanging.item.item);
                auto found = frameIcons_.find(key);
                if (found == frameIcons_.end()) {
                    // (no owner: a frame's item is never in the state the player holding one is in — the game resolves a
                    // frame's contents with no entity)
                    const Image picture = itemIcons_.renderInWorld(hanging.item, 32);
                    found = frameIcons_.emplace(key, picture.empty() ? nullptr : std::make_unique<Texture2D>(picture, FilterMode::Nearest)).first;
                }
                icon = found->second.get();
            }
        }
        const std::array<float, 3> itemLight = entityLightColor(15, 15, static_cast<float>(services_.options.gamma));
        mobs_->renderItemFrame(viewProj, camPos, hanging.glow, middle, yaw, icon, hanging.rotation, light, hanging.glow && icon != nullptr ? &itemLight : nullptr);
    }
}

std::vector<SavedHanging> GameSession::savedHangings() const {
    std::vector<SavedHanging> out;
    out.reserve(localHangings_.size());
    for (const LocalHanging& hanging : localHangings_) {
        SavedHanging saved;
        saved.kind = hanging.frame ? (hanging.glow ? "glow_item_frame" : "item_frame") : "painting";
        saved.variant = hanging.variant;
        saved.x = hanging.x;
        saved.y = hanging.y;
        saved.z = hanging.z;
        saved.facing = hanging.facing;
        saved.rotation = hanging.rotation;
        saved.item = hanging.item;
        out.push_back(std::move(saved));
    }
    return out;
}

void GameSession::loadHangings(const std::vector<SavedHanging>& hangings) {
    localHangings_.clear();
    nextHangingId_ = 1;
    for (const SavedHanging& saved : hangings) {
        LocalHanging hanging;
        if (saved.kind == "painting") {
            if (saved.variant.empty()) continue;
            hanging.variant = saved.variant;
            for (const PaintingVariant& variant : paintingVariants()) {  // (its size is the variant's, as it was when it was put down)
                if (variant.asset != saved.variant) continue;
                hanging.width = variant.width;
                hanging.height = variant.height;
                break;
            }
        } else if (isFrameItem(saved.kind)) {
            hanging.frame = true;
            hanging.glow = saved.kind == "glow_item_frame";
        } else {
            continue;
        }
        hanging.x = saved.x;
        hanging.y = saved.y;
        hanging.z = saved.z;
        hanging.facing = ((saved.facing % kHangingFacings) + kHangingFacings) % kHangingFacings;
        hanging.rotation = saved.rotation & 7;
        hanging.item = saved.item;
        hanging.id = nextHangingId_++;
        localHangings_.push_back(std::move(hanging));
    }
    if (!localHangings_.empty()) falcon::log::line("the save has %zu pictures and frames hung\n", localHangings_.size());
}

}  // namespace falcon
