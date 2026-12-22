#pragma once

#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/xp_orb.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

class ResourceManager;

// How a mob stands and moves this frame.
struct MobPose {
    std::array<double, 3> position{};  // the feet, in world coordinates
    float bodyYaw = 0.0f;              // degrees
    float headYaw = 0.0f;              // the head's turn against the body, degrees
    float headPitch = 0.0f;            // degrees, positive looks down
    float walkPosition = 0.0f;         // the walk cycle and how hard the legs swing (0..1)
    float walkSpeed = 0.0f;
    double ageTicks = 0.0;
    // An armor stand: its flags (1 small, 4 has arms, 8 no base plate) and the pose of head, body, left arm, right arm, left leg and right leg in degrees (x, y, z); the defaults are what the
    // game gives a stand that was not posed.
    int standFlags = 0;
    std::array<std::array<float, 3>, 6> standPose{{{0, 0, 0}, {0, 0, 0}, {-10, 0, -10}, {-10, 0, 10}, {-1, 0, -1}, {1, 0, 1}}};
    std::array<float, 3> light{1.0f, 1.0f, 1.0f};  // the light colour where the mob stands
    int skyLight = 15;                            // the sky and block light there (0..15): what a pack's
    int blockLight = 0;                           // gbuffers_entities program reads as the light map
    float hurt = 0.0f;   // 0..1: how red the mob is from a blow (it fades in half a second)
    float death = 0.0f;  // ticks since it died (0: alive): it falls over on its side
    float flapTime = 0.0f;  // the Ender Dragon's wing beat (EnderDragon.flapTime, eased from oFlapTime)
    float swell = 0.0f;  // a creeper about to go off: how far its fuse has come, 0..1
    // An animal that has not grown up: its own model and picture (<model>_baby) and half the size (AgeableMob's 0.5).
    bool baby = false;
    float scale = 1.0f;
    bool tamed = false;                 // a tamed wolf wears the game's tame picture
    bool sheared = false;               // a shorn sheep has no fleece to draw
    std::uint32_t woolColor = 0xF9FFFE;  // the dye a sheep's fleece is tinted with (DyeColor's white until it is dyed)
    // A boat: how far each paddle has rowed (radians, AbstractBoat.getRowingTime), left then right; 0 for a paddle at rest.
    std::array<float, 2> paddleRowing{};
    // A boat that has just been hit rocks about its length by this many degrees (AbstractBoatRenderer's hurtTime shake).
    float boatShake = 0.0f;
    // What it wears, head, chest, legs, feet: the item's name ("iron_helmet"), "" for an empty slot. Drawn as the mob's own armour layers (the
    // game's "minecraft:<model>#helmet" ... in entity-models.json) in the body's pose, with the game's armour pictures
    // (textures/entity/equipment/humanoid/iron). What it holds in its hand is **not** drawn: the mob renderer has no item-model path (docs/GAMEPLAY.md).
    std::array<std::string, 4> armor;
    // What it holds in its main hand (the item's name, "" for nothing): a skeleton's bow, a zombie's sword, an armored stand's item. The renderer
    // reports where the main arm is (MobHands) and the caller draws the item there with HandRenderer::renderItemInHand.
    std::string mainHand;
};

// Where a mob's arms are this frame (the same 4x4 column-major form BodyHands carries), so a held item can be put in the hand.
struct MobHands {
    std::array<double, 16> right{};
    std::array<double, 16> left{};
    bool valid = false;
};

// The mobs of a server, drawn from the game's own models (entity-models.json) and pictures (textures/entity): the mob types in the table of mob_renderer.cpp (about fifty of
// them, the ones people meet), each with the model and picture the game gives it, and the way its parts move: a biped swings arms and legs (a zombie holds its arms out), a
// quadruped its four legs, the rest only turn their head. A type that is not in the table is not drawn. A model and its picture are loaded the first time a mob of that type is
// seen.
class MobRenderer {
public:
    // Null (and `error`) when the shader cannot be made.
    [[nodiscard]] static std::unique_ptr<MobRenderer> create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string& error);
    ~MobRenderer();
    MobRenderer(const MobRenderer&) = delete;
    MobRenderer& operator=(const MobRenderer&) = delete;

    // Whether mobs of this type ("zombie", without the namespace) can be drawn.
    [[nodiscard]] static bool supports(const std::string& type);
    [[nodiscard]] static std::vector<std::string> supportedTypes();
    // The box of a type in blocks (width and depth, height); false for a type that is not in the table.
    [[nodiscard]] static bool sizeOf(const std::string& type, float& width, float& height);
    // Whether a mob of this type can be hit (everything but arrows in the air).
    [[nodiscard]] static bool attackable(const std::string& type);

    // Draws a mob into the frame that was just drawn; `viewProj` is that frame's view and projection, `cam` where its camera is. Nothing happens for a type that is not supported
    // or whose files are missing.
    void render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& type, const MobPose& pose,
                const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog, MobHands* hands = nullptr);
    // One box of a model a mod supplied (world/mod_entity.hpp's ModModelPart, turned into an EntityPart by modEntityPart): drawn the way a mob's own
    // parts are, at `position` (the feet), turned by `yaw` (degrees, 0 faces south) and sized by `scale`, with its picture and its tint. `light` is
    // the colour where it stands, and `hurt` (0..1) the red of a blow just taken. A model of several boxes is several calls, one per picture and tint;
    // a picture that is not there is the caller's business, not this one's.
    void renderModPart(const Matrix4f& viewProj, const std::array<double, 3>& cam, const EntityPart& part, const Texture2D& texture, const std::array<double, 3>& position, float yaw,
                       float scale, const std::array<float, 3>& tint, const std::array<float, 3>& light, float hurt, const std::array<float, 3>& fogColor,
                       const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);
    // An item frame: its wooden frame (the glow one has a different back) with the picture of what is in it, turned by `rotation` eighths of a turn; `position` is where the entity is
    // (the middle of the frame's plane), `yaw` the way it faces (0 is south). `icon` may be null for an empty frame. `itemLight` (null: the frame's own light) is the light the item
    // is drawn with: a glow item frame draws what it holds at full brightness (ItemFrameRenderer's 0xF000F0).
    void renderItemFrame(const Matrix4f& viewProj, const std::array<double, 3>& cam, bool glow, const std::array<double, 3>& position, float yaw, const Texture2D* icon, int rotation,
                         const std::array<float, 3>& light, const std::array<float, 3>* itemLight = nullptr);
    // A painting: the picture ("kebab": textures/painting/kebab.png) on a square of widthBlocks x heightBlocks, its middle at `position`, facing `yaw` (0 is south).
    void renderPainting(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& name, int widthBlocks, int heightBlocks, const std::array<double, 3>& position, float yaw,
                        const std::array<float, 3>& light);
    // The flames a burning mob wears (FlameFeatureRenderer): a fan of the game's own fire pictures in front of it and facing the camera, one layer above the last, each a little
    // narrower and a little nearer. `position` is the mob's feet and `width`/`height` its box; `worldTick` plays the fire animation, which is the same for every burning mob.
    // Nothing is drawn when the game's fire pictures are missing.
    void renderFlame(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, float width, float height, long long worldTick,
                     const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);
    // A fishing hook (FishingHookRenderer): the game's ball a quarter of a block across, white over its middle and red below it, and
    // the line from the rod's tip (`lineFrom`) to it. `position` is the bobber's middle in the world and `light` the colour where it floats.
    void renderFishingHook(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, const std::array<double, 3>& lineFrom,
                           const std::array<float, 3>& light);
    // The experience orbs (ExperienceOrbRenderer): a camera-facing sprite of the game's sixteen-picture sheet, a third of a block across,
    // drawn at full brightness with the pulse of its age. Positions are drawn between ticks with `partialTick`.
    void renderExperienceOrbs(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<XpOrb>& orbs, double partialTick,
                              const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog);

    // The pack whose gbuffers_entities program draws a mob's model instead of this renderer's own
    // shader (nullptr: the game's shader). Set when a pack is loaded, cleared when it is turned off.
    void setPack(IrisPipeline* pipeline) { pack_ = pipeline; }

private:
    MobRenderer() = default;
    struct Loaded {
        bool ok = false;
        EntityPart model;
        std::optional<EntityPart> wool;  // a sheep's fleece, a second model on top
        std::optional<EntityPart> small;  // an armor stand's small model
        std::array<std::optional<EntityPart>, 4> armorLayers;  // head, chest, legs, feet: the model's own armour layers, read when first worn
        std::array<bool, 4> armorTried{};
        std::unique_ptr<Texture2D> texture, woolTexture;
        std::unique_ptr<Texture2D> tameTexture;  // a tamed wolf's own picture (its variant's tame asset)
        char kind = 's';
        float scale = 1.0f;
    };
    // The model and picture of a type, or of a baby of it ("<model>_baby", drawn at half the size).
    Loaded& load(const std::string& type, bool baby);
    // One of the armour layers of a model (the game's "minecraft:<model>#helmet" ...), read the first time a mob of that type wears that piece.
    // Null when the game's model file has no such layer.
    const EntityPart* armorLayer(Loaded& loaded, const std::string& type, std::size_t piece, const std::string& armorItem);
    // The picture of an armour layer ("humanoid"/"humanoid_leggings") for a material ("iron"); null when the game has none.
    const Texture2D* armorTexture(const std::string& layer, const std::string& material);

    const ResourceManager* resources_ = nullptr;
    std::filesystem::path dataDir_;
    IrisPipeline* pack_ = nullptr;
    std::map<std::string, Loaded> loaded_;
    struct FrameFace {
        std::array<std::array<float, 5>, 4> v;  // x, y, z (in sixteenths, 0..16 across the block the frame is in) and u, v (0..1)
        bool back = false;                      // the picture of the back panel rather than the wood
    };
    struct FrameModel {
        bool tried = false, ok = false;
        std::vector<FrameFace> faces;
        std::unique_ptr<Texture2D> wood, back;
    };
    void loadFrame(FrameModel& frame, bool glow);
    FrameModel plainFrame_, glowFrame_;
    std::map<std::string, std::unique_ptr<Texture2D>> paintingTextures_;  // by file name; null for one the game does not have
    std::array<std::unique_ptr<Texture2D>, 2> fireTextures_;              // the game's two fire pictures (block/fire_0 and block/fire_1): the flames of a burning mob
    bool fireTried_ = false;
    std::unique_ptr<Texture2D> hookTexture_;  // a white pixel, for the bobber's and the line's faces (they are coloured by uTint, not by a picture)
    std::unique_ptr<Texture2D> orbTexture_;   // the game's textures/entity/experience/experience_orb.png: sixteen pictures of one orb
    bool orbTried_ = false;
    std::map<std::string, std::unique_ptr<Texture2D>> armorTextures_;  // "humanoid/iron" ...: the pictures of the armour pieces, by file
    ShaderProgram shader_;
    gl::GLint uProj_ = -1, uLight_ = -1, uSkin_ = -1, uTint_ = -1, uHurt_ = -1;
    gl::GLint uFogColor_ = -1, uFogRange_ = -1, uEnvFog_ = -1;
    gl::GLuint vao_ = 0, vbo_ = 0;
};

}  // namespace falcon
