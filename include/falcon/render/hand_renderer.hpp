#pragma once

#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mesher.hpp"

#include <array>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

class WorldRenderer;

// The game's light map colour for a sky and a block light level (0..15) and the Brightness option: what the world's shader multiplies a surface by.
[[nodiscard]] std::array<float, 3> entityLightColor(int sky, int block, float gamma);
// What the sky does to the light of everything drawn apart from the world meshes (its factor and colour, the ambient light): set each frame from the day cycle.
void setEntitySkyLight(float factor, const std::array<float, 3>& color, const std::array<float, 3>& ambient);
// ItemTransform.apply for a model a display shows (a display context's translation in sixteenths, rotation X then Y then Z, and scale), about the
// middle of the model. A display is not held in a hand, so no left-hand mirroring is applied.
[[nodiscard]] Matrix4f itemTransformMatrix(const DisplayTransform& transform);

// What the hand needs to know about the frame.
struct HandFrame {
    int width = 854;
    int height = 480;
    double partialTick = 0.0;
    float yaw = 0.0f;    // the view, degrees
    float pitch = 0.0f;
    bool rightHanded = true;  // which side the main hand is on (the Main Hand option)
    bool sleeve = true;       // the sleeve layer of that arm is shown (Skin Customization)
    int sky = 15;             // light at the player's eyes, 0..15
    int block = 0;
    float brightness = 0.5f;  // the Brightness option
    // The eyes are under water: a pack draws the hand with its gbuffers_hand_water program then.
    bool underwater = false;
    Matrix4f bob = Matrix4f::identity();  // view bobbing (identity when off)
    // The fog of the medium the eyes are in (water): colour, render-distance range, and environment range. Zero start/end means no fog.
    std::array<float, 3> fogColor = {0.0f, 0.0f, 0.0f};
    std::array<float, 2> fogRange = {1.0e9f, 1.0e9f};
    std::array<float, 2> envFog = {1.0e9f, 1.0e9f};
    // An item being eaten or drunk (ItemUseAnimation EAT / DRINK): the hand brings it to the mouth. useDuration is the whole use in ticks (0: not being used) and useRemaining
    // the ticks left, counted as the game does: ticks left - the part of this tick + 1.
    int useDuration = 0;
    float useRemaining = 0.0f;
    bool useOffhand = false;  // the item being used is in the off hand (the off hand shows the eating motion)
    bool sleeveOff = true;    // the sleeve layer of the off arm
    bool preserveDepth = false;
    // A compass points at the world spawn, or at the lodestone it is bound to: where the player stands and looks, and where the
    // spawn is. `dimension` is 0 the Overworld, 1 the Nether, 2 the End (a lodestone in another dimension has no target).
    std::array<double, 3> player{0.0, 0.0, 0.0};
    std::array<double, 3> spawn{0.0, 0.0, 0.0};
    int dimension = 0;
    // The picture of a filled map in the main and in the off hand (GameSession::mapTexture, the pixels the world has filled in):
    // a map is drawn as itself in the hand rather than as the flat parchment its item model is (ItemInHandRenderer.renderMap).
    // Null for a stack that is not a map, or a map nothing has been drawn on yet.
    const Texture2D* mapMain = nullptr;
    const Texture2D* mapOff = nullptr;
};

// The player's hand in first person: the bare arm (from the skin) or the held item at the bottom right (or left) of the
// screen, with the game's equip, swing and sway animations. The numbers are the game's own: the
// arm and item are placed by a chain of translations and rotations that depends on the swing and equip progress.
class HandRenderer {
public:
    HandRenderer(const ResourceManager& resources, BlockModels& models, ItemIcons& icons);
    ~HandRenderer();
    HandRenderer(const HandRenderer&) = delete;
    HandRenderer& operator=(const HandRenderer&) = delete;

    // The fog the camera is in (world_renderer.hpp fogColor() and fogRange()): the items lying in the world, the falling blocks and
    // the TNT fade into it as the world does, and so do the items in a third-person hand. The first-person hand carries its own fog
    // in the HandFrame. Call every frame; no fog by default.
    void setFog(const std::array<float, 3>& color, const std::array<float, 2>& range, const std::array<float, 2>& envFog) {
        fogColor_ = color;
        fogRange_ = range;
        envFog_ = envFog;
    }
    // Once per game tick, with both hands and the view angles.
    void tick(const ItemStack& held, const ItemStack& offhand, float yaw, float pitch);
    // An attack, a block broken or placed: starts the swing of that hand (a swing already past its middle restarts).
    void swing(bool offhand = false);
    // LivingEntity.swinging: a swing of either hand is under way (the game gives a loaded crossbow its held-up pose only when the
    // player is not swinging).
    [[nodiscard]] bool swinging() const { return swinging_; }
    [[nodiscard]] bool swingOffHand() const { return swingOffHand_; }
    // Attacking the air starts the attack cooldown over (the hand dips a little while it recovers).
    void resetAttackStrength() { attackTicker_ = 0; }

    // Draws the hand over the world (clears the depth buffer first). With `offhand` it draws that stack in the other hand instead, with its own
    // swing, equip and use animations (the game's own offhand pass).
    void render(WorldRenderer& world, const HandFrame& frame, const ItemStack* offhand = nullptr);
    // Draws the items lying in the world (ItemEntityRenderer): each bobs and turns slowly, a bigger stack is drawn as a few copies. `viewProj` is the
    // frame's view and projection (the world is drawn relative to the camera, which is at `cam`).
    void renderGroundItems(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<ItemEntity>& items, double partialTick);

    // Draws an item in the hand of a player seen from outside (ItemInHandLayer): `arm` is the arm's place in the camera-relative world (PlayerBodyRenderer's BodyHands); the item is
    // turned a quarter and a half over, moved to the palm and then placed as its own model says for the third-person view. `properties` is the use state of that player's hand
    // (a bow drawn, a crossbow wound up, a shield raised): empty for a player whose state is not known here, which draws the item at rest.
    void renderItemInHand(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& arm, bool left, int sky, int block,
                          const ItemModelProperties& properties = {});

    // Draws the blocks that fall and the TNT that burns (FallingBlockRenderer, TntRenderer): a whole block, the TNT swelling and flashing white at the end.
    void renderBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<FallingBlock>& falling, const std::vector<PrimedTnt>& tnt, const std::array<double, 3>& cam,
                             double partialTick);

    // ---- display entities (world/display.hpp): the same models, placed by the display rather than by a hand ----
    // What an ItemDisplayRenderer or a BlockDisplayRenderer draws, in the model's own 0..1 space.
    struct DisplayModel {
        std::vector<MeshVertex> vertices;
        DisplayTransform transform;  // how the display context holds an item (not used for a block)
        bool empty = true;
    };
    // The item's model resolved for a display context ("ground", "fixed", "head", "gui", "thirdperson_righthand", ...; the value a display's
    // ItemDisplayContext names): the same vertices a held item of it uses, and the display transform that context gives them (ItemTransform).
    DisplayModel displayModel(const ItemStack& stack, const std::string& context);
    // A block state as a BlockDisplayRenderer draws it: the state's own model (so stairs, slabs and turned logs are right, not the item's), with
    // the tint of the biome at (x, y, z), in the state's own 0..1 space. Empty for air and for what only exists as a fluid here.
    DisplayModel blockDisplayModel(Block state, int x, int y, int z);

    // For tests: the progress values the animation has now (the main hand unless `offhand` is asked).
    [[nodiscard]] float swingProgress(double partialTick, bool offhand = false) const;
    [[nodiscard]] float equipProgress(double partialTick, bool offhand = false) const;

private:
    struct HeldModel {
        std::vector<MeshVertex> vertices;  // in the model's own 0..1 space
        DisplayTransform firstRight, firstLeft;
        DisplayTransform ground;      // lying in the world
        DisplayTransform thirdRight;  // in the right hand of the player seen from outside
        DisplayTransform thirdLeft;   // and in the left
        // Every context the model file says something about, by its name ("fixed", "head", "gui", ...): what an item display asks for.
        std::map<std::string, DisplayTransform> display;
        bool empty = true;
    };
    const HeldModel& modelFor(const ItemStack& stack, const ItemModelProperties& properties = {});
    HeldModel buildHeldModel(const ItemStack& stack, const ItemModelProperties& properties, const std::string& resolveContext = "firstperson_righthand");
    const std::vector<ModelQuad>& blockQuads(Block state);
    void drawArm(WorldRenderer& world, const HandFrame& frame, float side, float swing, float equip, float swayX, float swayY, bool sleeve);
    // The parchment a map in the hand is drawn on (textures/map/map_background_checkerboard.png, the map's border with its
    // checkerboard showing through what has not been drawn): null when the game has none.
    const Texture2D* mapBackground();

    BlockModels& models_;
    ItemIcons& icons_;
    bool slim_ = false;
    Texture2D skin_;
public:
    // The arm in a skin of the player's own (wide arms: the hand is drawn with the wide arm).
    void setSkin(const Image& skin) { skin_ = Texture2D(skin, FilterMode::Nearest); }
private:
    ShaderProgram armShader_;
    gl::GLint uProj_ = -1, uLight_ = -1, uSkin_ = -1;
    gl::GLint uFogColor_ = -1, uFogRange_ = -1, uEnvFog_ = -1;
    gl::GLuint armVao_ = 0, armVbo_ = 0;
    std::unordered_map<std::string, HeldModel> heldModels_;
    std::unique_ptr<Texture2D> mapBackground_;  // the parchment a held map is drawn on, loaded the first time one is seen
    bool mapBackgroundTried_ = false;
    std::unordered_map<std::string, DisplayModel> displayModels_;  // the same models, resolved for a display context
    // The quads of a block state's model, as a display draws it (a plain cube's six faces made into quads too), tint index and layer kept so that
    // each display of it can be tinted for where it stands.
    std::unordered_map<std::uint16_t, std::vector<ModelQuad>> blockQuads_;
    std::optional<EntityPart> tridentEntity_;  // the held trident's entity model (the game draws it with code)
    std::array<float, 3> fogColor_ = {0.0f, 0.0f, 0.0f};
    std::array<float, 2> fogRange_ = {1.0e9f, 1.0e9f};
    std::array<float, 2> envFog_ = {1.0e9f, 1.0e9f};

    // The animation state, as the game's.
    ItemStack shown_;                 // the stack being drawn (the old one until it has been lowered)
    ItemStack shownOffhand_;          // the same for the off hand
    float mainHandHeight_ = 0.0f, oMainHandHeight_ = 0.0f;
    float offHandHeight_ = 0.0f, oOffHandHeight_ = 0.0f;
    bool swinging_ = false;
    bool swingOffHand_ = false;       // the arm that is swinging (the game has one swing at a time)
    int swingTime_ = 0;
    float attackAnim_ = 0.0f, oAttackAnim_ = 0.0f;
    float xBob_ = 0.0f, yBob_ = 0.0f, xBobO_ = 0.0f, yBobO_ = 0.0f;
    int attackTicker_ = 100;
    bool started_ = false;
    ItemStack held_;
    ItemStack heldOffhand_;
};

}  // namespace falcon
