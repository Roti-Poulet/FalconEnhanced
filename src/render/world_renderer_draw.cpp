#include "falcon/gfx/gfx_backend.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/jvm/vm.hpp"
#include "falcon/util/log.hpp"
#include "world_renderer_internal.hpp"

#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_position.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// WorldRenderer: drawing a frame (visibility, the sections, the sky, the selection and the cracks, held things).

namespace falcon {

void WorldRenderer::measureGpu(bool begin) {
    if (gl::GetQueryObjectui64v == nullptr || gl::BeginQuery == nullptr) return;  // (OpenGL 3.1: no timer queries, the F3 GPU time stays 0)
    if (!gpuTiming_ && !measuring_ && queriesInFlight_ == 0) return;  // (queries already started are still collected)
    if (begin) {
        if (queriesInFlight_ < 3 && gpuTiming_) {
            gl::BeginQuery(gl::TIME_ELAPSED, queries_[queryWrite_]);
            measuring_ = true;
        }
        return;
    }
    if (measuring_) {
        gl::EndQuery(gl::TIME_ELAPSED);
        measuring_ = false;
        queryWrite_ = (queryWrite_ + 1) % 3;
        ++queriesInFlight_;
    }
    // Collect the oldest measurement if the GPU is done with it.
    while (queriesInFlight_ > 0) {
        const int oldest = ((queryWrite_ - queriesInFlight_) % 3 + 3) % 3;
        gl::GLint available = 0;
        gl::GetQueryObjectiv(queries_[oldest], gl::QUERY_RESULT_AVAILABLE, &available);
        if (available == 0) break;
        gl::GLuint64 nanoseconds = 0;
        gl::GetQueryObjectui64v(queries_[oldest], gl::QUERY_RESULT, &nanoseconds);
        const double ms = static_cast<double>(nanoseconds) / 1.0e6;
        gpuMillis_ = gpuMillis_ == 0.0 ? ms : gpuMillis_ * 0.9 + ms * 0.1;
        --queriesInFlight_;
    }
}

float WorldRenderer::farPlaneFor(int radiusChunks, double cameraY) {
    const float across = static_cast<float>(radiusChunks + 4) * 16.0f * 1.5f;  // (what it was before the height counted)
    const float acrossToTheEdge = static_cast<float>(radiusChunks + 3) * 16.0f;  // (the farthest section column that is drawn, to its far corner)
    const double vertical = std::max(std::fabs(cameraY - static_cast<double>(kMinY)), std::fabs(cameraY - static_cast<double>(kMaxY)));
    const float diagonal = std::hypot(acrossToTheEdge, static_cast<float>(vertical)) + 16.0f;
    return std::max({256.0f, across, diagonal});
}

void WorldRenderer::render(const Camera& camera, int framebufferWidth, int framebufferHeight, int renderDistance, const std::function<void()>& afterOpaque) {
    measureGpu(true);
    models_.animate(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() * 20.0);  // water, lava and fire move
    const float aspect = static_cast<float>(framebufferWidth) / static_cast<float>(std::max(1, framebufferHeight));
    const float farPlane = farPlaneFor(drawRadius(renderDistance), camera.y);
    // The near plane follows the far one, but only from high above the world, which is where the far plane grows with the
    // camera's height: the depth buffer's precision at 300 blocks is about (300^2 / (near * 2^24)), so with the 5 cm near
    // plane of the ground it falls to a fifth of a block and two surfaces a snow layer apart (0.125 blocks) fight — the
    // z-fighting seen from high up. Up there nothing can be within 12 cm of the eye either, so raising the near plane costs
    // nothing that is visible; on the ground it stays 5 cm, so nothing that was drawn before is clipped now.
    const float nearPlane = camera.y > 256.0 ? std::clamp(farPlane / 4096.0f, 0.05f, 0.25f) : 0.05f;
    const Matrix4f view = cameraView(camera);
    const Matrix4f viewProj = perspective(camera.fov, aspect, nearPlane, farPlane) * view;
    lastViewProj_ = viewProj;
    lastFarPlane_ = farPlane;
    const auto checkWorldGl = [](const char* where) {
        if (std::getenv("FALCON_GL_CHECK") == nullptr) return;
        if (const gl::GLenum error = gl::GetError(); error != 0) falcon::log::line("[world] OpenGL error 0x%04X after %s\n", error, where);
    };

    // The sky: a gradient from the horizon haze to the blue overhead, drawn behind everything. With the sky off (the Sky page, and the Highest FPS Test) nothing above the
    // horizon is drawn at all: the world is drawn over the clear colour. Without LODs or a shader pack (the common path) it is drawn AFTER the opaque
    // terrain with the depth test on instead, so the pixels the terrain covers never shade it (only the visible sky is drawn).
    const bool lodsOn = lod_ != nullptr && lodSettings_.enabled;
    // (every path without a shader pack: the sky shader is not cheap, and on a card without multi-draw it was run on every pixel of the screen)
    const bool deferSky = skyVisible_ && !lodsOn && iris_ == nullptr;
    const auto drawSky = [&] {
    if (skyVisible_ && !(iris_ != nullptr && iris_->active() && iris_->drawSky(framebufferWidth, framebufferHeight))) {
    sky_.use();
    const float tanHalf = std::tan(camera.fov * 0.5f * 0.017453292f);
    gl::Uniform3f(skyRight_, view.m[0], view.m[4], view.m[8]);
    gl::Uniform3f(skyUp_, view.m[1], view.m[5], view.m[9]);
    gl::Uniform3f(skyForward_, -view.m[2], -view.m[6], -view.m[10]);
    gl::Uniform2f(skyTan_, tanHalf * aspect, tanHalf);
    if (underwater_) {  // no sky from under water: the whole view is the water's fog colour, with no sun, moon or stars
        gl::Uniform3f(skyHorizon_, waterFogColor_[0], waterFogColor_[1], waterFogColor_[2]);
        gl::Uniform3f(skyZenith_, waterFogColor_[0], waterFogColor_[1], waterFogColor_[2]);
        gl::Uniform3f(skySunDir_, 0.0f, 0.0f, 0.0f);
        gl::Uniform2f(skyAngle_, 0.0f, 1.0f);
        gl::Uniform1f(skyStars_, 0.0f);
        gl::Uniform4f(skyGlow_, 0.0f, 0.0f, 0.0f, 0.0f);
        gl::Uniform1f(skyMoon_, 0.0f);
    } else {
        gl::Uniform3f(skyHorizon_, skyState_.horizon[0], skyState_.horizon[1], skyState_.horizon[2]);
        gl::Uniform3f(skyZenith_, skyState_.zenith[0], skyState_.zenith[1], skyState_.zenith[2]);
        gl::Uniform3f(skySunDir_, skyState_.sunDir[0], skyState_.sunDir[1], skyState_.sunDir[2]);
        gl::Uniform2f(skyAngle_, skyState_.sinAngle, skyState_.cosAngle);
        gl::Uniform1f(skyStars_, skyStarsOn_ ? skyState_.stars : 0.0f);
        gl::Uniform4f(skyGlow_, skyState_.glow[0], skyState_.glow[1], skyState_.glow[2], skyState_.glow[3]);
        gl::Uniform1f(skyMoon_, skyState_.moonPhase);
    }
    celestial_.bind(0);  // the sun and the moon
    gl::Uniform1i(skyCelestial_, 0);
    gl::BindVertexArray(emptyVao_);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    }
    };
    const bool skyAfterLods = skyVisible_ && lodsOn && iris_ == nullptr;
    if (!deferSky && !skyAfterLods) {
        gl::Disable(gl::DEPTH_TEST);
        gl::Disable(gl::CULL_FACE);
        gl::Disable(gl::BLEND);
        drawSky();
    }

    // The sun and the moon of a pack that draws them itself (gbuffers_skytextured): the same two
    // squares the game's sky draws, through the pack's program, so its composite chain has them.
    if (skyVisible_ && !underwater_ && iris_ != nullptr && iris_->skyTexturedActive()) {
        ensurePackCelestial();
        iris_->drawSkyTextured(packSun_.id(), packMoon_.id(), skyState_.sunDir, packMoonSlot_);
    }

    // The clouds: the game's own cloud picture read as cells (CloudRenderer), each 12 by 4 by 12 blocks, laid 192 blocks up and drifting 0.6 blocks a
    // second. A cell shows the top or bottom face the camera can see and the side faces that look at it, shaded as the game shades them (top 1,
    // bottom 0.7, north and south 0.8, west and east 0.9); "Fast" draws one flat face a cell, the colour of a top. They are drawn over the sky and
    // under the terrain and the LODs, which are drawn over them wherever they are nearer, so a mountain cuts them off.
    //
    // The game keeps its cloud mesh in a buffer and only rebuilds it when the camera's cell changes; this client builds the cells out to the Cloud
    // Distance option each frame, capped at 64 chunks so that the CPU cost stays small (the alpha fade hides the shorter reach).
    std::vector<IrisCloudVertex> packCloudVertices;
    bool cloudCellsBegun = false;  // (the cell quads are put in the sprite buffer now and drawn below, once the depths of the world are known)
    // (a pack can turn the clouds off in shaders.properties: "clouds=off")
    const bool packWantsClouds = iris_ == nullptr || iris_->packSwitch("clouds");
    if (cloudsOn_ && packWantsClouds && cloudTexture_.id() != 0) {
        const float worldFogEnd = static_cast<float>(drawRadius(renderDistance)) * 16.0f;
        const float fogEnd = underwater_ ? waterFogEnd_ : std::min(envFogEnd_, worldFogEnd);
        const float y = 192.0f - static_cast<float>(camera.y);  // (cloudHeight: the game's cloud level, made camera-relative like every sprite)
        const float period = 3072.0f;
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const auto fog = underwater_ ? std::array<float, 3>{waterFogColor_[0], waterFogColor_[1], waterFogColor_[2]}
                                     : std::array<float, 3>{skyState_.horizon[0], skyState_.horizon[1], skyState_.horizon[2]};
        // A pack with gbuffers_clouds draws the cloud quads itself (this is where its clouds, shadows and fog come from); the game with no pack draws
        // the cells.
        const bool packClouds = iris_ != nullptr && iris_->cloudsActive();
        if (packClouds) {
            const float reach = std::max(64.0f, std::min(static_cast<float>(cloudDistance_) * 16.0f, fogEnd + 16.0f));
            const float shift = std::fmod(static_cast<float>(seconds) * 0.6f, period);  // (0.6 blocks a second, the game's drift)
            const auto pushCloud = [&](const std::array<float, 3>& p0, const std::array<float, 3>& p1, const std::array<float, 3>& p2,
                                       const std::array<float, 3>& p3, float u0, float v0, float u1, float v1,
                                       const std::array<float, 3>& tint, const std::array<float, 3>& normal) {
                const IrisCloudVertex quad[4] = {
                    {{p0[0], p0[1], p0[2]}, {u0, v0}, {normal[0], normal[1], normal[2]}, {tint[0], tint[1], tint[2], 0.85f}, {1.0f, 1.0f}},
                    {{p1[0], p1[1], p1[2]}, {u1, v0}, {normal[0], normal[1], normal[2]}, {tint[0], tint[1], tint[2], 0.85f}, {1.0f, 1.0f}},
                    {{p2[0], p2[1], p2[2]}, {u1, v1}, {normal[0], normal[1], normal[2]}, {tint[0], tint[1], tint[2], 0.85f}, {1.0f, 1.0f}},
                    {{p3[0], p3[1], p3[2]}, {u0, v1}, {normal[0], normal[1], normal[2]}, {tint[0], tint[1], tint[2], 0.85f}, {1.0f, 1.0f}},
                };
                for (const int corner : {0, 1, 2, 0, 2, 3}) packCloudVertices.push_back(quad[corner]);
            };
            const float cx = static_cast<float>(camera.x), cz = static_cast<float>(camera.z);
            const float x0 = camera.x - reach, x1 = camera.x + reach, z0 = camera.z - reach, z1 = camera.z + reach;
            for (float x = std::floor((x0 - shift) / period) * period + shift; x < x1; x += period) {
                for (float z = std::floor(z0 / period) * period; z < z1; z += period) {
                    const float wax = std::max(x, x0), wbx = std::min(x + period, x1);
                    const float waz = std::max(z, z0), wbz = std::min(z + period, z1);
                    const float ua = (wax - x) / period, ub = (wbx - x) / period;
                    const float va = (waz - z) / period, vb = (wbz - z) / period;
                    const float xa = wax - cx, xb = wbx - cx, za = waz - cz, zb = wbz - cz;
                    pushCloud({xa, y, za}, {xa, y, zb}, {xb, y, zb}, {xb, y, za}, ua, va, ub, vb, {1.0f, 1.0f, 1.0f}, {0.0f, 1.0f, 0.0f});
                    if (cloudsThick_) pushCloud({xa, y - 4.0f, za}, {xb, y - 4.0f, za}, {xb, y - 4.0f, zb}, {xa, y - 4.0f, zb}, ua, va, ub, vb, {0.82f, 0.82f, 0.86f}, {0.0f, -1.0f, 0.0f});
                }
            }
        } else if (cloudPlain_.id() != 0 && !cloudCells_.empty() && cloudMapWidth_ > 0 && cloudMapHeight_ > 0) {
            // CloudRenderer.prepare: the grid has drifted, and is wound into the map; its corner follows the camera. The cells are the circle of
            // Cloud Distance around the camera's cell.
            const int chunks = std::clamp(cloudDistance_, 2, 64);
            const int radius = static_cast<int>(std::ceil(static_cast<double>(chunks) * 16.0 / 12.0));
            const int w = cloudMapWidth_, h = cloudMapHeight_;
            const double periodX = static_cast<double>(w) * 12.0, periodZ = static_cast<double>(h) * 12.0;
            double gx = static_cast<double>(camera.x) + std::fmod(seconds * 0.6, periodX);
            gx -= std::floor(gx / periodX) * periodX;
            double gz = static_cast<double>(camera.z) + 3.96;  // (CloudRenderer's own offset: the grid's corner does not sit on the camera)
            gz -= std::floor(gz / periodZ) * periodZ;
            const int cellX = static_cast<int>(std::floor(gx / 12.0));
            const int cellZ = static_cast<int>(std::floor(gz / 12.0));
            const float offX = static_cast<float>(gx - static_cast<double>(cellX) * 12.0);
            const float offZ = static_cast<float>(gz - static_cast<double>(cellZ) * 12.0);
            const float cloudY = 192.0f - static_cast<float>(camera.y);
            const bool belowClouds = cloudY > 0.0f;          // (the camera under the layer: its undersides show)
            const bool aboveClouds = cloudY + 4.0f < 0.0f;   // (over it: its tops)
            const float fogOut = static_cast<float>(radius) * 12.0f;
            const Frustum cloudFrustum = extractFrustum(viewProj);  // (a cell wholly outside the view draws nothing: skip it on the CPU as well)
            // The cell grid wraps every w by h: the base cell's index is reduced once, and a relative lookup wraps with one
            // subtract or add (the radius is at most 86 cells, far less than the 256-cell map), never an integer division.
            const unsigned char* cells = cloudCells_.data();
            const int baseX = ((cellX % w) + w) % w;
            const int baseZ = ((cellZ % h) + h) % h;
            // The cells that have a face to draw (circle of Cloud Distance round the camera's cell, the faces that are not hidden)
            // depend only on the base cell and the options. They are gathered once there and kept until the camera crosses into
            // another cloud cell (or an option or the map changes), not walked again every frame.
            if (cloudCacheSource_ != cells || cloudCacheW_ != w || cloudCacheH_ != h || cloudCacheBaseX_ != baseX || cloudCacheBaseZ_ != baseZ ||
                cloudCacheRadius_ != radius || cloudCacheThick_ != cloudsThick_ || cloudCacheBelow_ != belowClouds || cloudCacheAbove_ != aboveClouds) {
                cloudCacheSource_ = cells;
                cloudCacheW_ = w;
                cloudCacheH_ = h;
                cloudCacheBaseX_ = baseX;
                cloudCacheBaseZ_ = baseZ;
                cloudCacheRadius_ = radius;
                cloudCacheThick_ = cloudsThick_;
                cloudCacheBelow_ = belowClouds;
                cloudCacheAbove_ = aboveClouds;
                cloudCache_.clear();
                const auto cloudAt = [=](int rx, int rz) {
                    int mx = baseX + rx;
                    if (mx >= w) mx -= w;
                    else if (mx < 0) mx += w;
                    int mz = baseZ + rz;
                    if (mz >= h) mz -= h;
                    else if (mz < 0) mz += h;
                    return cells[static_cast<std::size_t>(mz) * static_cast<std::size_t>(w) + static_cast<std::size_t>(mx)] != 0;
                };
                const auto gather = [&](int rx, int rz) {
                    if (!cloudAt(rx, rz)) return;
                    unsigned mask = 0;
                    if (!cloudsThick_) {  // "Fast": one flat face a cell, seen from below (a down face is culled from above)
                        if (!aboveClouds) mask |= 1u;
                    } else {
                        if (!belowClouds) mask |= 1u << 1;
                        if (!aboveClouds) mask |= 1u;
                        const bool north = !cloudAt(rx, rz - 1), south = !cloudAt(rx, rz + 1);
                        const bool west = !cloudAt(rx - 1, rz), east = !cloudAt(rx + 1, rz);
                        if (north && rz > 0) mask |= 1u << 2;
                        if (south && rz < 0) mask |= 1u << 3;
                        if (west && rx > 0) mask |= 1u << 4;
                        if (east && rx < 0) mask |= 1u << 5;
                    }
                    const std::uint8_t extra = cloudsThick_ && std::abs(rx) <= 1 && std::abs(rz) <= 1 ? 0x3Fu : 0u;
                    if (mask != 0 || extra != 0) cloudCache_.push_back(CloudCell{static_cast<std::int16_t>(rx), static_cast<std::int16_t>(rz), static_cast<std::uint8_t>(mask), extra});
                };
                for (int i = 0; i <= 2 * radius; ++i) {
                    for (int j = -i; j <= i; ++j) {
                        const int k = i - std::abs(j);
                        if (k < 0 || k > radius) continue;
                        if (j * j + k * k > radius * radius) continue;
                        if (k != 0) gather(j, -k);
                        gather(j, k);
                    }
                }
            }
            // The corners of each face in a cell's own space (CloudRenderer's vertex table), and the game's shade for it.
            static constexpr float kFaces[6][4][3] = {
                {{1, 0, 0}, {1, 0, 1}, {0, 0, 1}, {0, 0, 0}},  // down
                {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},  // up
                {{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}},  // north
                {{1, 0, 1}, {1, 1, 1}, {0, 1, 1}, {0, 0, 1}},  // south
                {{0, 0, 1}, {0, 1, 1}, {0, 1, 0}, {0, 0, 0}},  // west
                {{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}},  // east
            };
            static constexpr float kShade[6] = {0.7f, 1.0f, 0.8f, 0.8f, 0.9f, 0.9f};
            sprites_.begin(viewProj, fog, {1.0e9f, 1.0e9f + 1.0f}, cloudPlain_, nullptr, lightmapTex_);  // (the fade is in the alpha of each face, not the colour)
            cloudCellsBegun = true;
            for (const CloudCell& c : cloudCache_) {
                const float ox = static_cast<float>(c.rx) * 12.0f - offX;
                const float oz = static_cast<float>(c.rz) * 12.0f - offZ;
                if (!cloudFrustum.mayContain({ox, cloudY, oz}, {ox + 12.0f, cloudY + 4.0f, oz + 12.0f})) continue;
                const float dy = cloudY + 2.0f;
                const float alpha = 1.0f - std::clamp(std::sqrt(ox * ox + dy * dy + oz * oz) / fogOut, 0.0f, 1.0f);
                if (alpha < 0.02f) continue;
                for (int dir = 0; dir < 6; ++dir) {
                    if ((c.faces & (1u << dir)) == 0) continue;
                    const float shade = kShade[dir];
                    std::array<std::array<float, 3>, 4> p;
                    for (int i = 0; i < 4; ++i) p[static_cast<std::size_t>(i)] = {ox + kFaces[dir][i][0] * 12.0f, cloudY + kFaces[dir][i][1] * 4.0f, oz + kFaces[dir][i][2] * 12.0f};
                    sprites_.quad(p[0], p[1], p[2], p[3], 0.0f, 0.0f, 1.0f, 1.0f, {shade, shade, shade}, alpha);
                }
                for (int dir = 0; dir < 6; ++dir) {
                    if ((c.extra & (1u << dir)) == 0) continue;
                    const float shade = kShade[dir];
                    std::array<std::array<float, 3>, 4> p;
                    for (int i = 0; i < 4; ++i) p[static_cast<std::size_t>(i)] = {ox + kFaces[dir][i][0] * 12.0f, cloudY + kFaces[dir][i][1] * 4.0f, oz + kFaces[dir][i][2] * 12.0f};
                    sprites_.quad(p[0], p[1], p[2], p[3], 0.0f, 0.0f, 1.0f, 1.0f, {shade, shade, shade}, alpha);
                }
            }
        }
    }

    // The levels of detail beyond the loaded chunks, in a pass of their own; then the depth is cleared, so the chunks are drawn over them whatever the LODs predicted.
    if (lodsOn) {
        const std::array<float, 3> fogColor = underwater_ ? waterFogColor_ : skyState_.horizon;
        const std::array<float, 2> envFog = underwater_ ? std::array<float, 2>{waterFogStart_, waterFogEnd_} : std::array<float, 2>{envFogStart_, envFogEnd_};
        models_.uploadPending();  // the pictures the LODs use may be new
        if (lightmapStale()) updateLightmap();  // (the chunks below want it the same way)
        // (The chunks that are drawn: the circle of the render distance, and a ring round it while a zoom is up, see drawable(); the LODs are left out of as much of it as is really there.)
        lod_->render(view, camera.fov, aspect, camera.x, camera.y, camera.z, renderDistance, fogColor, envFog, lightmapTex_, drawRadius(renderDistance), playerChunkX_.load(), playerChunkZ_.load(),
                     chunkCircleReady(zoomReach_ > 0 ? renderDistance + 2 : renderDistance));
        if (skyAfterLods) {
            gl::Enable(gl::DEPTH_TEST);
            gl::DepthFunc(gl::LEQUAL);
            gl::DepthMask(gl::FALSE_);
            gl::Disable(gl::CULL_FACE);
            gl::Disable(gl::BLEND);
            drawSky();
        }
        gl::DepthMask(1);
        gl::Clear(gl::DEPTH_BUFFER_BIT);
    }

    // The cloud cells, now that what is already drawn is at its own distance: they are tested against it (a mountain in front of them cuts them off) and write depth
    // themselves, so the terrain drawn below does not paint over the ones that are nearer than it. (With the deferred sky they are drawn after the opaque pass, below.)
    if (cloudCellsBegun && !deferSky) {
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(gl::LEQUAL);
        sprites_.end(true);
    }

    // The blocks. The state is a lambda because the entities are drawn between the opaque and the see-through blocks (the game's
    // order): the entity renderers use their own shaders, and the item ones borrow the world shader, so the world has to be set up again
    // after them before the water is blended over what is behind it.
    const float fogEnd = static_cast<float>(drawRadius(renderDistance)) * 16.0f;  // (a zoom's chunks reach further, and the haze with them)
    const auto bindTerrainState = [&](const TerrainUniforms& u) {
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(gl::LEQUAL);
        gl::Enable(gl::CULL_FACE);
        gl::CullFace(gl::BACK);
        gl::FrontFace(gl::CCW);
        gl::UniformMatrix4fv(u.viewProj, 1, 0, viewProj.m.data());
        if (underwater_) {
            gl::Uniform3f(u.fogColor, waterFogColor_[0], waterFogColor_[1], waterFogColor_[2]);
            gl::Uniform2f(u.envFog, waterFogStart_, waterFogEnd_ > waterFogStart_ ? 1.0f / (waterFogEnd_ - waterFogStart_) : 0.0f);
        } else {
            gl::Uniform3f(u.fogColor, skyState_.horizon[0], skyState_.horizon[1], skyState_.horizon[2]);
            gl::Uniform2f(u.envFog, envFogStart_, envFogEnd_ > envFogStart_ ? 1.0f / (envFogEnd_ - envFogStart_) : 0.0f);  // (the dimension's own fog, if it has one)
        }
        if (lodsOn) {  // the haze belongs to the far end of the LODs, not to the edge of the chunks
            const auto [lodFogStart, lodFogEnd] = LodRenderer::fogRange(lodSettings_.radiusChunks, drawRadius(renderDistance));
            gl::Uniform2f(u.fogRange, lodFogStart, lodFogEnd > lodFogStart ? 1.0f / (lodFogEnd - lodFogStart) : 0.0f);
        } else {
            gl::Uniform2f(u.fogRange, fogEnd * 0.6f, 1.0f / (fogEnd * 0.4f));
        }
        models_.uploadPending();  // pictures the workers have loaded since the last frame
        models_.bindTextures(0);
        gl::Uniform1i(u.tex, 0);
        // The carried light (texture unit 1), relative to the camera like every position in the shader.
        gl::ActiveTexture(gl::TEXTURE1);
        gl::BindTexture(gl::TEXTURE_3D, heldLightTex_);
        gl::ActiveTexture(gl::TEXTURE0);
        gl::Uniform1i(u.heldLight, 1);
        gl::Uniform1f(u.heldOn, heldLightLevel_ > 0 ? 1.0f : 0.0f);
        gl::Uniform3f(u.heldOrigin, static_cast<float>(heldLightX_ - kHeldLightSize / 2 - camera.x), static_cast<float>(heldLightY_ - kHeldLightSize / 2 - camera.y),
                      static_cast<float>(heldLightZ_ - kHeldLightSize / 2 - camera.z));

        // The light map picture (texture unit 2); made again only when the Brightness option changed.
        if (lightmapStale()) updateLightmap();
        gl::ActiveTexture(gl::TEXTURE0 + 2);
        gl::BindTexture(gl::TEXTURE_2D, lightmapTex_);
        gl::ActiveTexture(gl::TEXTURE0);
        gl::Uniform1i(u.lightmap, 2);
        // The End portals' two textures (units 3 and 4) and the game time that scrolls their layers.
        if (endSky_.id() != 0 && endPortal_.id() != 0) {
            gl::ActiveTexture(gl::TEXTURE0 + 3);
            gl::BindTexture(gl::TEXTURE_2D, endSky_.id());
            gl::ActiveTexture(gl::TEXTURE0 + 4);
            gl::BindTexture(gl::TEXTURE_2D, endPortal_.id());
            gl::ActiveTexture(gl::TEXTURE0);
            gl::Uniform1i(u.endSky, 3);
            gl::Uniform1i(u.endPortal, 4);
        }
        gl::Uniform1f(u.endTime, endPortalTime_);
        gl::Uniform1f(u.endPortalLayer, static_cast<float>(endPortalLayer_));
        gl::Uniform1f(u.endGatewayLayer, static_cast<float>(endGatewayLayer_));
        gl::Uniform1f(u.instanced, 0.0f);
        if (u.alphaCut >= 0) gl::Uniform1f(u.alphaCut, 0.0f);  // (the discard-free variant has no such uniform)
        gl::Uniform1f(u.gamma, brightness_);
        gl::Uniform1f(u.fade, 1.0f);
    };
    ensureVariantPrograms();  // (the first frame: the discard-free and depth-only variants the passes below use)
    world_.use();
    bindTerrainState(uni_);

    const Frustum frustum = extractFrustum(viewProj);
    lastViewProj_ = viewProj;
    lastFrustum_ = frustum;
    lastCameraPos_ = {camera.x, camera.y, camera.z};
    const float reach = (static_cast<float>(drawRadius(renderDistance)) + 1.0f) * 16.0f + 16.0f;
    visible_.clear();
    // Inside solid rock there is no air to walk out of, and the game then draws everything in view (as the game itself does: it turns its
    // own cave culling off when the camera is inside a solid block).
    bool occlusionNow = useOcclusion_;
    if (occlusionNow) {
        const Block eyeBlock = level_.block(static_cast<int>(std::floor(camera.x)), static_cast<int>(std::floor(camera.y)), static_cast<int>(std::floor(camera.z)));
        if (blockRegistry().state(eyeBlock).has(kStateOpaqueCube)) occlusionNow = false;
    }
    if (occlusionNow) collectVisibleByTraversal(camera, frustum, reach);
    else collectVisibleByScan(camera, frustum, reach);
    // A section wholly beyond the end of the fog is drawn as the fog colour over its entire area: the sky at the same pixel is that
    // same colour (uHorizon), so leaving it out changes nothing. The fog of every terrain fragment is the larger of the render
    // distance's and the medium's, so it is 1 from the smaller of their ends on. Vertex distances are interpolated across a quad
    // (>= the true distance, Euclidean length being convex), so a box whose nearest point is past that end is wholly fogged.
    {
        float terrainFogEnd = fogEnd;
        if (lodsOn) terrainFogEnd = LodRenderer::fogRange(lodSettings_.radiusChunks, drawRadius(renderDistance)).second;
        const float fullFog = std::min(terrainFogEnd, underwater_ ? waterFogEnd_ : envFogEnd_);
        const float fullFog2 = fullFog * fullFog;
        const auto nearestAxis = [](float lo, float hi) {
            if (lo > 0.0f) return lo;
            if (hi < 0.0f) return -hi;
            return 0.0f;
        };
        visible_.erase(std::remove_if(visible_.begin(), visible_.end(),
                                      [&](const VisibleSection& v) {
                                          const float dx = nearestAxis(v.ox, v.ox + 16.0f);
                                          const float dy = nearestAxis(v.oy, v.oy + 16.0f);
                                          const float dz = nearestAxis(v.oz, v.oz + 16.0f);
                                          return dx * dx + dy * dy + dz * dz > fullFog2;
                                      }),
                       visible_.end());
    }
    if (occlusionNow) {  // (draw the nearest sections first, so the depth test rejects the hidden pixels of the ones behind)
        std::sort(visible_.begin(), visible_.end(), [](const VisibleSection& a, const VisibleSection& b) { return a.distance2 < b.distance2; });
    }
    visibleChunksValid_ = false;  // isChunkVisible() builds the set from visible_ when it is first asked
    // Water and the like are drawn farthest first (they blend over what is behind them).
    translucentOrder_.clear();
    for (const VisibleSection& v : visible_) {
        if (v.section->translucentVertices > 0) translucentOrder_.push_back(&v);
    }
    if (occlusionNow) {  // (the scan leaves visible_ sorted by distance already, the traversal only roughly)
        std::sort(translucentOrder_.begin(), translucentOrder_.end(), [](const VisibleSection* a, const VisibleSection* b) { return a->distance2 > b->distance2; });
    } else {
        std::reverse(translucentOrder_.begin(), translucentOrder_.end());
    }

    std::size_t quads = 0, quadsOpaque = 0, quadsCutout = 0, quadsTranslucent = 0;
    int drawCalls = 0;
    int drawCommands = 0;
    // A section's quads are kept in order of the way they face, and the directions that turn away from the camera are not drawn: the
    // camera sees the east side of a quad only from the east of its plane, and so on (with a block of margin for plants that are
    // shifted and quads that sit inside their block). Back faces were thrown away after the vertex work before; now they cost nothing.
    // `emit(first, length)` gets each run of vertices (in the section's part) that is to be drawn.
    static const bool everything = std::getenv("FALCON_NO_FACING_CULL") != nullptr;  // (for checking that the picture is the same without it)
    const auto forEachRun = [&](const VisibleSection& v, const std::array<int, kFacingGroups>& groups, const auto& emit) {
        bool seen[kFacingGroups];
        for (int g = 0; g < kFacingGroups; ++g) {
            const int face = kFacingGroupFace[g];
            seen[g] = everything || face == kFacingGroups - 1 ||
                      (face == 0 ? v.ox < 1.0f : face == 1 ? v.ox > -17.0f : face == 2 ? v.oy < 1.0f : face == 3 ? v.oy > -17.0f : face == 4 ? v.oz < 1.0f : v.oz > -17.0f);
        }
        std::uint32_t offset = 0, runStart = 0, runLength = 0;
        const auto flush = [&] {
            if (runLength == 0) return;
            emit(runStart, runLength);
            runLength = 0;
        };
        for (int g = 0; g < kFacingGroups; ++g) {
            const auto count = static_cast<std::uint32_t>(groups[static_cast<std::size_t>(g)]);
            if (count == 0) continue;
            if (seen[g]) {
                if (runLength == 0) runStart = offset;
                runLength += count;
            } else {
                flush();
            }
            offset += count;
        }
        flush();
    };

    // Drawing the opaque part, the cutout part (leaves, plants, glass: texels with less than half alpha are discarded - the game's own
    // threshold for its cutout terrain, RenderPipelines ALPHA_CUTOUT_THRESHOLD_CUTOUT_TERRAIN, which the mip levels' alpha is made to agree
    // with) and then water and other see-through blocks, back to front, blended and without writing depth. Their faces are seen from both
    // sides (the underside of the sea surface): the mesher makes that surface a second, reversed quad, so back faces stay culled.
    // The portal variant of the world shader only for a frame that shows a portal (OpenGL: Vulkan and Direct3D have their own shaders).
    const bool endPortal = glApi_ && std::any_of(visible_.begin(), visible_.end(), [](const VisibleSection& v) { return v.section->hasEndPortal; });
    if (endPortal != portalBound_) {
        selectWorldPrograms(endPortal);
        world_.use();
        bindTerrainState(uni_);
    }
    gl::Uniform1f(uni_.gamma, brightness_);
    gl::Uniform1f(uni_.fade, 1.0f);
    if (chunkFadeSeconds_ > 0.0f) {  // a section that has just been built fades in, and while any does, the sections are drawn one at a time (each with its own fade)
        const double nowFade = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const float step = lastFrameSeconds_ > 0.0 ? static_cast<float>(std::min(0.1, nowFade - lastFrameSeconds_)) / chunkFadeSeconds_ : 0.0f;
        for (auto& entry : sections_) {
            GpuSection& section = entry.second;
            if (!section.fadeSeen) {
                section.fadeSeen = true;
                section.fade = 0.0f;  // (its first frame: it appears out of nothing)
            } else if (section.fade < 1.0f) {
                section.fade = std::min(1.0f, section.fade + step);
            }
        }
    }
    // While the Chunk Fade is on, the sections that are mid-fade are left out of the multi-draw batch and drawn one by one afterwards (see below): everything else keeps the
    // fast path.
    // The face groups visible from the camera (the groups of directions that turn away are not drawn; the section's vertices
    // are kept with the visible groups first, reordered only when the camera crosses one of its planes).
    static const bool everyFacing = std::getenv("FALCON_NO_FACING_CULL") != nullptr;
    const auto facingMaskOf = [&](const VisibleSection& v) {
        unsigned mask = 0;
        for (int g = 0; g < kFacingGroups; ++g) {
            const int face = kFacingGroupFace[g];
            const bool seen = everyFacing || face == kFacingGroups - 1 ||
                              (face == 0 ? v.ox < 1.0f : face == 1 ? v.ox > -17.0f : face == 2 ? v.oy < 1.0f : face == 3 ? v.oy > -17.0f : face == 4 ? v.oz < 1.0f : v.oz > -17.0f);
            if (seen) mask |= 1u << g;
        }
        return mask;
    };
    std::vector<MeshVertex> reorderScratch;
    const auto reorderSection = [&](GpuSection& s, unsigned mask, bool mergeParts) {
        const int total = s.opaqueVertices + s.cutoutVertices;
        if (total <= 0 || static_cast<int>(s.cpuVerts.size()) < total) {
            s.facingMask = mask;
            return;
        }
        // Direct3D 9: no rewriting in place while the camera moves (see uploadMesh: it sends most of the arena to the card again). The section is
        // drawn whole, and the card culls the back faces.
        if (gfxActiveApi() == GraphicsApi::Direct3D9) {
            s.visibleOpaqueVertices = s.opaqueVertices;
            s.visibleCutoutVertices = s.cutoutVertices;
            s.facingMask = mask;
            return;
        }
        reorderScratch.resize(static_cast<std::size_t>(total));
        const auto groupStart = [](const std::array<int, kFacingGroups>& groups, int g) {
            int sum = 0;
            for (int i = 0; i < g; ++i) sum += groups[static_cast<std::size_t>(i)];
            return sum;
        };
        int to = 0;
        const auto copyGroups = [&](int base, const std::array<int, kFacingGroups>& groups, int want, int& visibleOut) {
            for (int g = 0; g < kFacingGroups; ++g) {
                if (((mask >> g) & 1u) != static_cast<unsigned>(want)) continue;
                const int count = groups[static_cast<std::size_t>(g)];
                if (count <= 0) continue;
                std::memcpy(reorderScratch.data() + to, s.cpuVerts.data() + base + groupStart(groups, g), static_cast<std::size_t>(count) * sizeof(MeshVertex));
                to += count;
                if (want == 1) visibleOut += count;
            }
        };
        if (mergeParts) {  // (one draw holds the visible opaque and cutout vertices together: their visible parts come first)
            s.visibleOpaqueVertices = 0;
            s.visibleCutoutVertices = 0;
            copyGroups(0, s.opaqueGroups, 1, s.visibleOpaqueVertices);
            copyGroups(s.opaqueVertices, s.cutoutGroups, 1, s.visibleCutoutVertices);
            int hidden = 0;
            copyGroups(0, s.opaqueGroups, 0, hidden);
            copyGroups(s.opaqueVertices, s.cutoutGroups, 0, hidden);
        } else {
            s.visibleOpaqueVertices = 0;
            s.visibleCutoutVertices = 0;
            copyGroups(0, s.opaqueGroups, 1, s.visibleOpaqueVertices);
            copyGroups(0, s.opaqueGroups, 0, s.visibleOpaqueVertices);
            copyGroups(s.opaqueVertices, s.cutoutGroups, 1, s.visibleCutoutVertices);
            copyGroups(s.opaqueVertices, s.cutoutGroups, 0, s.visibleCutoutVertices);
        }
        gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
        gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(s.arenaBase) * static_cast<gl::GLintptr>(sizeof(MeshVertex)),
                          static_cast<gl::GLsizeiptr>(total) * static_cast<gl::GLsizeiptr>(sizeof(MeshVertex)), reorderScratch.data());
        s.facingMask = mask;
    };
    // A shader pack's own programs over the chunks: its shadow map first, then the gbuffers the pack
    // shades from. The game's world shader is left out (the pack replaces it), and one section is
    // drawn at a time because the pack is told where it is.
    if (iris_ != nullptr && iris_->geometryActive()) {
        gl::BindVertexArray(arenaVao_);
        const auto drawSection = [&](const VisibleSection& v, bool translucent) {
            iris_->setChunkOffset(v.ox, v.oy, v.oz);
            if (translucent) {
                if (v.section->translucentVertices == 0) return;
                drawArenaElements(v.section->translucentVertices / 4 * 6, static_cast<gl::GLint>(v.section->arenaBase) + v.section->opaqueVertices + v.section->cutoutVertices, arenaBuffer_);
                return;
            }
            const int vertices = v.section->opaqueVertices + v.section->cutoutVertices;
            if (vertices == 0) return;
            drawArenaElements(static_cast<gl::GLsizei>(vertices / 4 * 6), static_cast<gl::GLint>(v.section->arenaBase), arenaBuffer_);
        };

        // The shadow map: every visible section, both faces of a wall casting into it. A pack may
        // switch its shadow program off (shaders.properties), and then none of this runs.
        iris_->beginShadow();
        if (iris_->useShadow(false)) {
            for (const VisibleSection& v : visible_) {
                if (v.section->opaqueVertices + v.section->cutoutVertices == 0) continue;
                // (a section outside the shadow box would be clipped away: not drawn at all)
                if (!iris_->shadowCasterVisible(v.ox, v.oy, v.oz)) continue;
                drawSection(v, false);
            }
            iris_->copyShadowOpaqueDepth();
            if (iris_->useShadow(true)) {
                for (const VisibleSection* v : translucentOrder_) {
                    if (!iris_->shadowCasterVisible(v->ox, v->oy, v->oz)) continue;
                    drawSection(*v, true);
                }
            }
        }
        iris_->endShadow();

        // The picture: colortex0 and the scene depth, through gbuffers_terrain and gbuffers_water.
        iris_->beginGeometry(framebufferWidth, framebufferHeight,
                            BlockAtlasLayers{models_.tileSize(), static_cast<int>(models_.layerCount()),
                                            [this](int layer) { return models_.layerImage(static_cast<std::uint16_t>(layer)); }},
                            lightmapTex_);
        gl::BindVertexArray(arenaVao_);
        iris_->useTerrain(false);
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthFunc(gl::LEQUAL);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::BLEND);
        gl::Enable(gl::CULL_FACE);
        gl::CullFace(gl::BACK);
        for (const VisibleSection& v : visible_) drawSection(v, false);
        // The pack's clouds go over the opaque world (they read its depth and shadows) and before
        // deferred, so the pack's own post chain treats them like the rest of the gbuffers.
        if (!packCloudVertices.empty()) iris_->drawClouds(cloudTexture_.id(), packCloudVertices.data(), packCloudVertices.size());
        if (afterOpaque) afterOpaque();  // the entities, part of the opaque gbuffers the deferred passes see
        // deferred: after every opaque gbuffer (entities included) and before the translucent layer,
        // as Iris runs it; depthtex1 is the opaque depth while the water writes its own.
        iris_->runDeferred();
        gl::BindVertexArray(arenaVao_);
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        if (iris_->useTerrain(true)) {
            gl::Enable(gl::CULL_FACE);  // (the underside of the sea surface is already a reversed quad in the mesh)
            gl::DepthMask(gl::FALSE_);  // (as Iris: what is behind the water stays visible through it)
            for (const VisibleSection* v : translucentOrder_) drawSection(*v, true);
        }
        iris_->endGeometry();
        checkWorldGl("iris endGeometry");
        gl::BindVertexArray(0);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::BLEND);
        gl::Enable(gl::CULL_FACE);
    } else if (useMultiDraw_) {
        // Every pass's commands are made first and sent to the GPU in one go; then each pass is one call.
        // Each visible section's vertices are kept with the groups that face the camera first (reordered only when the camera
        // crosses one of the section's planes), so the whole opaque part and the whole cutout part are one command each.
        for (const VisibleSection& v : visible_) {
            const unsigned mask = facingMaskOf(v);
            if (v.section->facingMask != mask) reorderSection(*const_cast<GpuSection*>(v.section), mask, false);
        }
        commands_.clear();
        commandOffsets_.clear();
        const auto add = [&](const VisibleSection& v, std::uint32_t indexCount, std::int32_t baseVertex, float fade, float alphaCut) {
            commands_.push_back({indexCount, 1u, 0u, baseVertex, static_cast<std::uint32_t>(commands_.size())});
            commandOffsets_.push_back(v.ox);
            commandOffsets_.push_back(v.oy);
            commandOffsets_.push_back(v.oz);
            commandOffsets_.push_back(fade);
            commandOffsets_.push_back(alphaCut);
        };
        for (const VisibleSection& v : visible_) {
            if (v.section->visibleOpaqueVertices == 0 || v.section->fade < 1.0f) continue;  // (a section that is fading is drawn apart)
            add(v, static_cast<std::uint32_t>(v.section->visibleOpaqueVertices / 4 * 6), static_cast<std::int32_t>(v.section->arenaBase), 1.0f, 0.0f);
            quads += static_cast<std::size_t>(v.section->visibleOpaqueVertices / 4);
            quadsOpaque += static_cast<std::size_t>(v.section->visibleOpaqueVertices / 4);
        }
        const std::size_t cutoutBegin = commands_.size();
        for (const VisibleSection& v : visible_) {
            if (v.section->visibleCutoutVertices == 0 || v.section->fade < 1.0f) continue;
            add(v, static_cast<std::uint32_t>(v.section->visibleCutoutVertices / 4 * 6),
                static_cast<std::int32_t>(v.section->arenaBase + static_cast<std::uint32_t>(v.section->opaqueVertices)), 1.0f, 0.5f);
            quads += static_cast<std::size_t>(v.section->visibleCutoutVertices / 4);
            quadsCutout += static_cast<std::size_t>(v.section->visibleCutoutVertices / 4);
        }
        const std::size_t translucentBegin = commands_.size();
        for (const VisibleSection* v : translucentOrder_) {
            if (v->section->fade < 1.0f) continue;
            add(*v, static_cast<std::uint32_t>(v->section->translucentVertices / 4 * 6),
                static_cast<std::int32_t>(v->section->arenaBase) + v->section->opaqueVertices + v->section->cutoutVertices, 1.0f, 0.01f);
            quads += static_cast<std::size_t>(v->section->translucentVertices / 4);
            quadsTranslucent += static_cast<std::size_t>(v->section->translucentVertices / 4);
        }
        const std::size_t fadingBegin = commands_.size();
        const bool fadeBatched = !(iris_ != nullptr && iris_->geometryActive());
        if (fadeBatched) {
            // The sections that are still fading in are drawn after everything else, blended over it (as one batch now: their fade
            // and alpha-test threshold travel with each command instead of one draw and uniform change per section).
            for (const VisibleSection& v : visible_) {
                if (v.section->fade >= 1.0f) continue;
                const float fade = v.section->fade;
                if (v.section->visibleOpaqueVertices > 0) {
                    add(v, static_cast<std::uint32_t>(v.section->visibleOpaqueVertices / 4 * 6), static_cast<std::int32_t>(v.section->arenaBase), fade, 0.0f);
                }
                if (v.section->visibleCutoutVertices > 0) {
                    add(v, static_cast<std::uint32_t>(v.section->visibleCutoutVertices / 4 * 6),
                        static_cast<std::int32_t>(v.section->arenaBase + static_cast<std::uint32_t>(v.section->opaqueVertices)), fade, 0.5f);
                }
                if (v.section->translucentVertices > 0) {
                    add(v, static_cast<std::uint32_t>(v.section->translucentVertices / 4 * 6),
                        static_cast<std::int32_t>(v.section->arenaBase) + v.section->opaqueVertices + v.section->cutoutVertices, fade, 0.01f);
                }
            }
        }
        drawCommands = static_cast<int>(commands_.size());
        // Into the buffers: made anew each frame (the old contents are let go of, so the GPU is never waited for).
        const auto upload = [](gl::GLenum target, gl::GLuint buffer, std::size_t& capacity, const void* data, std::size_t bytes) {
            gl::BindBuffer(target, buffer);
            if (bytes > capacity) capacity = std::max<std::size_t>(bytes + bytes / 2, 64u * 1024u);
            gl::BufferData(target, static_cast<gl::GLsizeiptr>(capacity), nullptr, gl::STREAM_DRAW);
            if (bytes > 0) gl::BufferSubData(target, 0, static_cast<gl::GLsizeiptr>(bytes), data);
        };
        upload(gl::DRAW_INDIRECT_BUFFER, commandBuffer_, commandBufferCapacity_, commands_.data(), commands_.size() * sizeof(IndirectCommand));
        upload(gl::ARRAY_BUFFER, offsetBuffer_, offsetBufferCapacity_, commandOffsets_.data(), commandOffsets_.size() * sizeof(float));
        const auto drawRange = [&](std::size_t begin, std::size_t end) {
            if (end <= begin) return;
            gl::MultiDrawElementsIndirect(gl::TRIANGLES, gl::UNSIGNED_INT, reinterpret_cast<const void*>(begin * sizeof(IndirectCommand)), static_cast<gl::GLsizei>(end - begin),
                                          static_cast<gl::GLsizei>(sizeof(IndirectCommand)));
            ++drawCalls;
        };
        gl::BindVertexArray(arenaVaoInstanced_);
        if (solidReady_) {
            // The opaque pass in the discard-free variant: with no discard in the shader the card keeps early-Z, which the alpha
            // test would otherwise take away from the whole pass (measured: 4.74 ms of world pass with the alpha-tested program,
            // 3.56 ms with this one, on a canopy scene of 94 sections). The cutout pass keeps the alpha test.
            worldSolid_.use();
            bindTerrainState(uniSolid_);
            gl::BindVertexArray(arenaVaoInstanced_);
            gl::Uniform1f(uniSolid_.instanced, 1.0f);
            drawRange(0, cutoutBegin);
            if (deferSky) {
                gl::Enable(gl::DEPTH_TEST);
                gl::DepthFunc(gl::LEQUAL);
                gl::DepthMask(gl::FALSE_);
                gl::Disable(gl::CULL_FACE);
                gl::Disable(gl::BLEND);
                drawSky();
                if (cloudCellsBegun) {
                    gl::Enable(gl::DEPTH_TEST);
                    gl::DepthFunc(gl::LEQUAL);
                    sprites_.end(true);
                }
                gl::DepthMask(gl::TRUE_);
                gl::BindVertexArray(arenaVaoInstanced_);
            }
            world_.use();
            bindTerrainState(uni_);
            gl::BindVertexArray(arenaVaoInstanced_);
            gl::Uniform1f(uni_.instanced, 1.0f);
            gl::Uniform1f(uni_.alphaCut, 0.5f);
            drawRange(cutoutBegin, translucentBegin);
        } else {
            gl::Uniform1f(uni_.instanced, 1.0f);
            gl::Uniform1f(uni_.alphaCut, 0.0f);
            drawRange(0, cutoutBegin);
            if (deferSky) {
                gl::Enable(gl::DEPTH_TEST);
                gl::DepthFunc(gl::LEQUAL);
                gl::DepthMask(gl::FALSE_);
                gl::Disable(gl::CULL_FACE);
                gl::Disable(gl::BLEND);
                drawSky();
                if (cloudCellsBegun) {
                    gl::Enable(gl::DEPTH_TEST);
                    gl::DepthFunc(gl::LEQUAL);
                    sprites_.end(true);
                }
                gl::DepthMask(gl::TRUE_);
                world_.use();
                bindTerrainState(uni_);
                gl::BindVertexArray(arenaVaoInstanced_);
                gl::Uniform1f(uni_.instanced, 1.0f);
            }
            gl::Uniform1f(uni_.alphaCut, 0.5f);
            drawRange(cutoutBegin, translucentBegin);
        }
        if (afterOpaque) {
            afterOpaque();
            world_.use();  // (the entities leave their own shader bound: the water is drawn with the terrain's)
            bindTerrainState(uni_);
            gl::BindVertexArray(arenaVaoInstanced_);
            gl::Uniform1f(uni_.instanced, 1.0f);
        }
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        gl::DepthMask(gl::FALSE_);
        gl::Uniform1f(uni_.alphaCut, 0.01f);
        drawRange(translucentBegin, fadingBegin);
        if (fadingBegin < commands_.size()) {  // (the fading sections: still blended, depth test on, depth writes off, each command's own fade and alpha test)
            gl::Uniform1f(uni_.instanced, 1.0f);
            drawRange(fadingBegin, commands_.size());
        }
        gl::Uniform1f(uni_.instanced, 0.0f);
    } else {
        // One section at a time: its place as a uniform, then a draw for each run. The opaque pass and the cutout pass's
        // colour step use the discard-free variant exactly as the batch above does (see there).
        gl::BindVertexArray(arenaVao_);  // (every section's mesh lives in the one arena buffer: the vertex array is bound once)
        if (combineOpaqueCutout_) {
            // Direct3D 9 has no multi-draw and is slow at a draw call per run: each section's visible opaque and cutout
            // vertices are put first (reordered only when the camera crosses one of its planes) and drawn in one alpha-tested
            // call (opaque texels are opaque, so the threshold leaves them be), then its translucent part in one more.
            for (const VisibleSection& v : visible_) {
                const unsigned mask = facingMaskOf(v);
                if (v.section->facingMask != mask) reorderSection(*const_cast<GpuSection*>(v.section), mask, true);
            }
            world_.use();
            bindTerrainState(uni_);
            gl::BindVertexArray(arenaVao_);
            gl::Uniform1f(uni_.alphaCut, 0.5f);
            const auto drawWhole = [&](const VisibleSection& v) {
                const int visibleVertices = v.section->visibleOpaqueVertices + v.section->visibleCutoutVertices;
                if (visibleVertices == 0) return;
                gl::Uniform3f(uni_.offset, v.ox, v.oy, v.oz);
                const bool fadingIn = v.section->fade < 1.0f;
                if (fadingIn) {
                    gl::Uniform1f(uni_.fade, v.section->fade);
                    gl::Enable(gl::BLEND);
                    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
                }
                drawArenaElements(static_cast<gl::GLsizei>(visibleVertices / 4 * 6), static_cast<gl::GLint>(v.section->arenaBase), arenaBuffer_);
                quads += static_cast<std::size_t>(visibleVertices / 4);
                quadsOpaque += static_cast<std::size_t>(v.section->visibleOpaqueVertices / 4);
                quadsCutout += static_cast<std::size_t>(v.section->visibleCutoutVertices / 4);
                ++drawCalls;
                ++drawCommands;
                if (fadingIn) {
                    gl::Uniform1f(uni_.fade, 1.0f);
                    gl::Disable(gl::BLEND);
                }
            };
            // The sections that are fading in blend over what is behind them, so they come after the sky.
            for (const VisibleSection& v : visible_) {
                if (!deferSky || v.section->fade >= 1.0f) drawWhole(v);
            }
            if (deferSky) {
                gl::Enable(gl::DEPTH_TEST);
                gl::DepthFunc(gl::LEQUAL);
                gl::DepthMask(gl::FALSE_);
                gl::Disable(gl::CULL_FACE);
                gl::Disable(gl::BLEND);
                drawSky();
                if (cloudCellsBegun) {
                    gl::Enable(gl::DEPTH_TEST);
                    gl::DepthFunc(gl::LEQUAL);
                    sprites_.end(true);
                }
                gl::DepthMask(gl::TRUE_);
                world_.use();
                bindTerrainState(uni_);
                gl::BindVertexArray(arenaVao_);
                gl::Uniform1f(uni_.alphaCut, 0.5f);
                for (const VisibleSection& v : visible_) {
                    if (v.section->fade < 1.0f) drawWhole(v);
                }
            }
        } else {
            const TerrainUniforms* opaqueU = &uni_;
            const auto drawRuns = [&](const VisibleSection& v, const TerrainUniforms& u, const std::array<int, kFacingGroups>& groups, std::uint32_t base) {
                gl::Uniform3f(u.offset, v.ox, v.oy, v.oz);
                const bool fadingIn = v.section->fade < 1.0f;
                if (fadingIn) {
                    gl::Uniform1f(u.fade, v.section->fade);
                    gl::Enable(gl::BLEND);
                    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
                }
                forEachRun(v, groups, [&](std::uint32_t first, std::uint32_t length) {
                    drawArenaElements(static_cast<gl::GLsizei>(length / 4 * 6), static_cast<gl::GLint>(base + first), arenaBuffer_);
                    quads += length / 4;
                    ++drawCalls;
                    ++drawCommands;
                });
                if (fadingIn) {
                    gl::Uniform1f(u.fade, 1.0f);
                    gl::Disable(gl::BLEND);
                }
            };
            // With the deferred sky, the sections that are fading in wait for it: they blend over what is behind them.
            const auto passes = [&](bool fadingTurn) {
                const auto mine = [&](const VisibleSection& v) { return !deferSky || (v.section->fade < 1.0f) == fadingTurn; };
                if (solidReady_) {
                    worldSolid_.use();
                    bindTerrainState(uniSolid_);
                    gl::BindVertexArray(arenaVao_);
                    opaqueU = &uniSolid_;
                } else {
                    world_.use();
                    bindTerrainState(uni_);
                    gl::BindVertexArray(arenaVao_);
                    gl::Uniform1f(uni_.alphaCut, 0.0f);
                }
                for (const VisibleSection& v : visible_) {  // opaque, nearest first: hidden pixels are rejected early
                    if (v.section->opaqueVertices != 0 && mine(v)) drawRuns(v, *opaqueU, v.section->opaqueGroups, v.section->arenaBase);
                }
                // The cutout pass keeps its alpha test (a leaf pixel has to be thrown away, not blended): its program is bound again
                // here, since the opaque pass above drew with the discard-free one.
                world_.use();
                bindTerrainState(uni_);
                gl::BindVertexArray(arenaVao_);
                gl::Uniform1f(uni_.alphaCut, 0.5f);
                for (const VisibleSection& v : visible_) {
                    if (v.section->cutoutVertices != 0 && mine(v))
                        drawRuns(v, uni_, v.section->cutoutGroups, v.section->arenaBase + static_cast<std::uint32_t>(v.section->opaqueVertices));
                }
            };
            passes(false);
            if (deferSky) {
                gl::Enable(gl::DEPTH_TEST);
                gl::DepthFunc(gl::LEQUAL);
                gl::DepthMask(gl::FALSE_);
                gl::Disable(gl::CULL_FACE);
                gl::Disable(gl::BLEND);
                drawSky();
                if (cloudCellsBegun) {
                    gl::Enable(gl::DEPTH_TEST);
                    gl::DepthFunc(gl::LEQUAL);
                    sprites_.end(true);
                }
                gl::DepthMask(gl::TRUE_);
                if (std::any_of(visible_.begin(), visible_.end(), [](const VisibleSection& v) { return v.section->fade < 1.0f; })) passes(true);
                world_.use();
                bindTerrainState(uni_);
                gl::BindVertexArray(arenaVao_);
            }
        }
        if (afterOpaque) {
            afterOpaque();
            world_.use();
            bindTerrainState(uni_);
            gl::BindVertexArray(arenaVao_);
        }
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        gl::DepthMask(gl::FALSE_);
        gl::Uniform1f(uni_.alphaCut, 0.01f);
        for (const VisibleSection* v : translucentOrder_) {
            gl::Uniform3f(uni_.offset, v->ox, v->oy, v->oz);
            drawArenaElements(v->section->translucentVertices / 4 * 6, static_cast<gl::GLint>(v->section->arenaBase) + v->section->opaqueVertices + v->section->cutoutVertices, arenaBuffer_);
            quads += static_cast<std::size_t>(v->section->translucentVertices / 4);
            ++drawCalls;
            ++drawCommands;
        }
    }
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(0);

    // The rain or the snow, and a flash of lightning: quads over the world, tested against it (a drop behind a wall is hidden) and blended into it.
    // Drawn after the terrain, so they never appear through it. (The bits a broken block throws are the particle engine's, drawn by the session after this.)
    {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const float dt = lastFrameSeconds_ > 0.0 ? static_cast<float>(std::min(0.1, now - lastFrameSeconds_)) : 0.0f;
        lastFrameSeconds_ = now;
        const std::array<float, 3> fogColor = underwater_ ? waterFogColor_ : skyState_.horizon;
        const std::array<float, 2> fogRange = underwater_ ? std::array<float, 2>{waterFogStart_, waterFogEnd_} : std::array<float, 2>{envFogStart_, envFogEnd_};
        // The picture the precipitation is drawn with: the game's own streaks, or its flakes where the biome under the camera is below the snow line.
        const Texture2D& weatherTexture = snow_ && snowTexture_.id() != 0 ? snowTexture_ : rainTexture_;
        const bool packWantsRain = iris_ == nullptr || iris_->packSwitch("rain");  // (shaders.properties' "rain=off")
        const bool precipOn = packWantsRain && rainLevel_ > 0.02f && weatherTexture.id() != 0 && !underwater_;
        const bool boltOn = boltSecondsLeft_ > 0.0 && !underwater_;
        if (!shadows_.empty()) {  // the soft shadow under each mob, on the ground at its feet (drawn by the sprite shader's own blob: no picture is that)
            sprites_.begin(viewProj, fogColor, fogRange, cloudTexture_, nullptr, lightmapTex_);
            for (const std::array<double, 4>& s : shadows_) {
                // (a mob's position is the base of the block it stands on, and its feet are one above that: the shadow lies just over the ground's top face)
                const float sx = static_cast<float>(s[0] - camera.x), sy = static_cast<float>(s[1] - camera.y) + 0.02f, sz = static_cast<float>(s[2] - camera.z);
                const float w = static_cast<float>(s[3]);
                sprites_.quad({sx - w, sy, sz - w}, {sx - w, sy, sz + w}, {sx + w, sy, sz + w}, {sx + w, sy, sz - w}, 0.0f, 0.0f, 1.0f, 1.0f, {0.0f, 0.0f, 0.0f}, 0.65f, -2.0f);
            }
            sprites_.end();
            checkWorldGl("mob shadows");
        }
        shadows_.clear();  // (the session adds them again next frame; nothing is kept when none was drawn)
        if (precipOn || boltOn) {
            const std::array<float, 3> right = {view.m[0], view.m[4], view.m[8]};
            // A pack with gbuffers_weather (or _lightning) draws them itself: the quads go through its
            // program, so its deferred passes see the rain and a bolt lights the world it falls on.
            const bool packWeather = precipOn && packDraws(IrisObject::Weather);
            const bool packBolt = boltOn && packDraws(IrisObject::Lightning);
            std::vector<IrisCloudVertex> weatherVerts;
            std::vector<IrisCloudVertex> boltVerts;
            // The standard stream for a quad the sprite pass would otherwise take.
            const auto streamQuad = [](std::vector<IrisCloudVertex>& out, const std::array<float, 3>& p0, const std::array<float, 3>& p1,
                                       const std::array<float, 3>& p2, const std::array<float, 3>& p3, float u0, float v0, float u1, float v1,
                                       const std::array<float, 3>& tint, float alpha) {
                const IrisCloudVertex quad[4] = {
                    {{p0[0], p0[1], p0[2]}, {u0, v0}, {0.0f, 0.0f, 1.0f}, {tint[0], tint[1], tint[2], alpha}, {1.0f, 1.0f}},
                    {{p1[0], p1[1], p1[2]}, {u1, v0}, {0.0f, 0.0f, 1.0f}, {tint[0], tint[1], tint[2], alpha}, {1.0f, 1.0f}},
                    {{p2[0], p2[1], p2[2]}, {u1, v1}, {0.0f, 0.0f, 1.0f}, {tint[0], tint[1], tint[2], alpha}, {1.0f, 1.0f}},
                    {{p3[0], p3[1], p3[2]}, {u0, v1}, {0.0f, 0.0f, 1.0f}, {tint[0], tint[1], tint[2], alpha}, {1.0f, 1.0f}},
                };
                for (const int corner : {0, 1, 2, 0, 2, 3}) out.push_back(quad[corner]);
            };
            const bool gamePass = (precipOn && !packWeather) || (boltOn && !packBolt);
            if (gamePass) {
                sprites_.begin(viewProj, fogColor, fogRange, precipOn || (boltOn && weatherTexture.id() != 0) ? weatherTexture : cloudTexture_, &models_.pictures(), lightmapTex_);
            }
            if (precipOn) {  // the drops (or the flakes) round the player, out to the Weather Radius: thin streaks that fall, each in its own place
                const auto hash = [](unsigned n) {
                    n = (n ^ 61u) ^ (n >> 16);
                    n *= 9u;
                    n = n ^ (n >> 4);
                    n *= 0x27d4eb2du;
                    n = n ^ (n >> 15);
                    return static_cast<float>(n & 0xFFFFu) / 65535.0f;
                };
                const float rainReach = static_cast<float>(std::max(3, rainRadius_));
                // As many drops as the rain is strong: the level ramps from 0 to 1 over a second, so the drizzle of the first ticks is a
                // handful of streaks and the storm is all of them.
                const int drops = static_cast<int>((rainReach * rainReach * 2.2f + 40.0f) * rainLevel_);
                // Snow falls slowly and drifts sideways; the rain comes down fast and straight.
                const float fallSpeed = snow_ ? 4.0f : 16.0f;
                const float height = snow_ ? 0.35f : 0.9f;
                const float width = snow_ ? 0.09f : 0.055f;
                for (int i = 0; i < drops; ++i) {
                    const float angle = hash(static_cast<unsigned>(i) * 3u + 1u) * 6.2831853f;
                    const float radius = std::sqrt(hash(static_cast<unsigned>(i) * 3u + 2u)) * rainReach;
                    const float x = static_cast<float>(camera.x) + std::cos(angle) * radius;
                    const float z = static_cast<float>(camera.z) + std::sin(angle) * radius;
                    const float drift = snow_ ? std::sin(static_cast<float>(now) * 1.7f + static_cast<float>(i)) * 0.4f : 0.0f;
                    const float fall = std::fmod(hash(static_cast<unsigned>(i) * 3u + 3u) * 24.0f + static_cast<float>(now) * fallSpeed, 24.0f);
                    const float y = static_cast<float>(camera.y) + 12.0f - fall;
                    const float cx = x - static_cast<float>(camera.x) + drift, cz = z - static_cast<float>(camera.z);
                    const std::array<float, 3> a = {cx - right[0] * width, y - static_cast<float>(camera.y), cz - right[2] * width};
                    const std::array<float, 3> bq = {cx - right[0] * width, y - static_cast<float>(camera.y) - height, cz - right[2] * width};
                    const std::array<float, 3> c = {cx + right[0] * width, y - static_cast<float>(camera.y) - height, cz + right[2] * width};
                    const std::array<float, 3> d = {cx + right[0] * width, y - static_cast<float>(camera.y), cz + right[2] * width};
                    const float u0 = static_cast<float>(i % 8) * 0.125f;
                    const std::array<float, 3> tint = snow_ ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : std::array<float, 3>{0.75f, 0.8f, 0.95f};
                    if (packWeather) {
                        streamQuad(weatherVerts, a, bq, c, d, u0, 0.0f, u0 + 0.125f, 1.0f, tint, 0.4f * rainLevel_);
                    } else {
                        sprites_.quad(a, bq, c, d, u0, 0.0f, u0 + 0.125f, 1.0f, tint, 0.4f * rainLevel_);
                    }
                }
            }
            if (boltOn) {  // a bolt: a bright streak from where it struck up into the cloud, fading out with the flash
                // Seconds left, back in ticks and over the length of a flash: 1 on the frame of the strike, down to 0 as it goes out.
                const double leftTicks = boltSecondsLeft_ * 20.0;
                const float t = std::clamp(static_cast<float>(leftTicks / static_cast<double>(weather::kFlashTicks)), 0.0f, 1.0f);
                boltSecondsLeft_ = std::max(0.0, boltSecondsLeft_ - static_cast<double>(dt));
                const float bx = static_cast<float>(boltX_ - camera.x), by = static_cast<float>(boltY_ - camera.y), bz = static_cast<float>(boltZ_ - camera.z);
                const float jitter = std::sin(static_cast<float>(now) * 40.0f) * 0.6f;  // (it flickers, as the game's bolt does)
                for (int i = 0; i < 3; ++i) {
                    const float w = 0.35f - 0.1f * static_cast<float>(i);
                    const float lean = jitter * static_cast<float>(i) / 3.0f;
                    const std::array<float, 3> a = {bx - right[0] * w + lean, by, bz - right[2] * w};
                    const std::array<float, 3> bq = {bx - right[0] * w + lean, by + 80.0f, bz - right[2] * w};
                    const std::array<float, 3> c = {bx + right[0] * w + lean, by + 80.0f, bz + right[2] * w};
                    const std::array<float, 3> d = {bx + right[0] * w + lean, by, bz + right[2] * w};
                    if (packBolt) {
                        streamQuad(boltVerts, a, bq, c, d, 0.0f, 0.0f, 0.125f, 1.0f, {1.0f, 1.0f, 1.0f}, 0.85f * t);
                    } else {
                        sprites_.quad(a, bq, c, d, 0.0f, 0.0f, 0.125f, 1.0f, {1.0f, 1.0f, 1.0f}, 0.85f * t);
                    }
                }
            }
            if (gamePass) sprites_.end();
            // (over the world the game has already drawn: the pack's program reads depthtex0 and lights them the way it lights the rain)
            if (!weatherVerts.empty()) {
                gl::Enable(gl::DEPTH_TEST);
                gl::DepthFunc(gl::LEQUAL);
                gl::DepthMask(gl::FALSE_);
                drawPackObjects(IrisObject::Weather, weatherTexture.id() != 0 ? weatherTexture.id() : cloudTexture_.id(), weatherVerts.data(), weatherVerts.size());
            }
            if (!boltVerts.empty()) {
                gl::Enable(gl::DEPTH_TEST);
                gl::DepthFunc(gl::LEQUAL);
                gl::DepthMask(gl::FALSE_);
                drawPackObjects(IrisObject::Lightning, cloudTexture_.id(), boltVerts.data(), boltVerts.size());
            }
            gl::DepthMask(gl::TRUE_);
            checkWorldGl("rain/bolt");
        }
    }

    static const bool checkErrors = std::getenv("FALCON_GL_CHECK") != nullptr;  // (a debugging aid: reports the first OpenGL error the world drawing causes)
    if (checkErrors) {
        static bool reported = false;
        if (const gl::GLenum error = gl::GetError(); error != 0 && !reported) {
            reported = true;
            falcon::log::line("OpenGL error 0x%04X after drawing the world (%s)\n", error, useMultiDraw_ ? "multi-draw" : "one draw per section");
        }
    }
    stats_.sectionsDrawn = static_cast<int>(visible_.size());
    stats_.drawCalls = drawCalls;
    stats_.drawCommands = drawCommands;
    stats_.occlusionCulling = occlusionNow;
    stats_.multiDraw = useMultiDraw_;
    stats_.quadsDrawn = quads;
    stats_.quadsOpaque = quadsOpaque;
    stats_.quadsCutout = quadsCutout;
    stats_.quadsTranslucent = quadsTranslucent;
    // The GPU timer covers this pass; endFrame() closes it after the outline too.
}

void WorldRenderer::setGrid(const SectionKey& key, const GpuSection* section, std::uint64_t visibility) {
    if (key.y < 0 || key.y >= kSectionCount) return;
    const std::size_t cell = gridIndex(key.x, key.y, key.z);
    gridSection_[cell] = section;
    gridVisibility_[cell] = visibility;
}

// While a zoom is up, a chunk beyond the render distance is drawn only if the zoom's cone holds it: the ring of chunks round the cone is there so that the light and the faces
// at the cone's edge have their neighbours, and is not complete itself (it would show as dark slivers along the cone's sides).
bool WorldRenderer::drawable(int chunkX, int chunkZ) const {
    const int dx = chunkX - playerChunkX_.load(), dz = chunkZ - playerChunkZ_.load();
    if (zoomReach_ <= 0) {
        // With LODs the chunks end exactly where the LODs begin: a ring of chunks beyond the render distance (there for the light, the mesh of the chunks inside it) was drawn on top of
        // its LOD, and its translucent sea showed the LOD's sea under it, a lighter band round the chunks.
        if (lod_ == nullptr || !lodSettings_.enabled) return true;
        const int r = std::max(lastRadius_, 0);
        return dx * dx + dz * dz <= r * r;
    }
    const int r = std::max(lastRadius_, 0) + 2;
    return dx * dx + dz * dz <= r * r || inZoom(ChunkPos{chunkX, chunkZ}, false);
}

// The sections that may be seen, found by scanning every one with a mesh: those within the render distance and inside the view frustum,
// nearest first.
void WorldRenderer::collectVisibleByScan(const Camera& camera, const Frustum& frustum, float reach) {
    for (const auto& [key, section] : sections_) {
        const float ox = static_cast<float>(key.x * 16 - camera.x);
        const float oy = static_cast<float>(kMinY + key.y * 16 - camera.y);
        const float oz = static_cast<float>(key.z * 16 - camera.z);
        const float cx = ox + 8.0f;
        const float cz = oz + 8.0f;
        const float horizontal2 = cx * cx + cz * cz;
        if (horizontal2 > reach * reach) continue;  // beyond the render distance
        if (!drawable(key.x, key.z)) continue;
        if (!frustum.mayContain({ox, oy, oz}, {ox + 16.0f, oy + 16.0f, oz + 16.0f})) continue;
        const float cy = oy + 8.0f;
        visible_.push_back({&section, ox, oy, oz, horizontal2 + cy * cy, key.x, key.z});
    }
    std::sort(visible_.begin(), visible_.end(), [](const VisibleSection& a, const VisibleSection& b) { return a.distance2 < b.distance2; });
}

// The sections that may be seen, found by walking from the camera's own section through the faces that connect. A section is reached
// through one of its faces and left through another that the mesher found connected to it (the camera's own section lets everything out);
// a walk never turns back on a direction it has already moved in, which is what stops the view from going round corners it cannot. Sections
// are reached in order of their distance (in steps), so the list comes out roughly nearest first.
void WorldRenderer::collectVisibleByTraversal(const Camera& camera, const Frustum& frustum, float reach) {
    static constexpr int kDx[6] = {-1, 1, 0, 0, 0, 0};  // west, east, down, up, north, south: the opposite of face f is f ^ 1
    static constexpr int kDy[6] = {0, 0, -1, 1, 0, 0};
    static constexpr int kDz[6] = {0, 0, 0, 0, -1, 1};
    const int cameraChunkX = chunkOf(static_cast<int>(std::floor(camera.x)));
    const int cameraChunkZ = chunkOf(static_cast<int>(std::floor(camera.z)));
    const int cameraSection = std::clamp(sectionOf(static_cast<int>(std::floor(camera.y))), 0, kSectionCount - 1);
    const float reach2 = reach * reach;

    if (++traversalStamp_ == 0) {  // (the counter wrapped: forget every old mark)
        std::fill(gridStamp_.begin(), gridStamp_.end(), 0u);
        traversalStamp_ = 1;
    }
    if (gridIncoming_.empty()) {
        gridIncoming_.assign(gridStamp_.size(), 0);
        gridTravelled_.assign(gridStamp_.size(), 0);
    }
    traversal_.clear();
    const double cameraY = camera.y;
    if (cameraY >= static_cast<double>(kMaxY) || cameraY < static_cast<double>(kMinY)) {
        // A camera above the world (or below it) is in no section: the walk cannot start in the one it is nearest to, which may be nowhere near the view (from 600 blocks up and looking
        // ahead, the section straight below is far outside it, and the walk died there: every chunk went, the LODs stayed). The game does the same as this: it starts from the top
        // layer (the bottom one) wherever it is in view and in range, each entered from the open side.
        const bool above = cameraY >= static_cast<double>(kMaxY);
        const int layer = above ? kSectionCount - 1 : 0;
        const int rangeChunks = static_cast<int>(std::ceil(reach / 16.0f)) + 1;
        std::vector<std::pair<float, TraversalNode>> seeds;
        for (int dz = -rangeChunks; dz <= rangeChunks; ++dz) {
            for (int dx = -rangeChunks; dx <= rangeChunks; ++dx) {
                const int nx = cameraChunkX + dx, nz = cameraChunkZ + dz;
                const float cx = static_cast<float>(nx * 16 + 8) - static_cast<float>(camera.x);
                const float cz = static_cast<float>(nz * 16 + 8) - static_cast<float>(camera.z);
                if (cx * cx + cz * cz > reach2) continue;
                const float ox = static_cast<float>(nx * 16 - camera.x);
                const float oy = static_cast<float>(kMinY + layer * 16 - camera.y);
                const float oz = static_cast<float>(nz * 16 - camera.z);
                if (!frustum.mayContain({ox, oy, oz}, {ox + 16.0f, oy + 16.0f, oz + 16.0f})) continue;
                const auto cell = static_cast<std::uint32_t>(gridIndex(nx, layer, nz));
                seeds.push_back({cx * cx + cz * cz, {cell, nx, nz, static_cast<std::int8_t>(layer), false}});
            }
        }
        std::sort(seeds.begin(), seeds.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [distance, node] : seeds) {
            gridStamp_[node.cell] = traversalStamp_;
            gridIncoming_[node.cell] = static_cast<std::uint8_t>(above ? 1u << 3 : 1u << 2);  // (it was entered through its top face, or its bottom one)
            gridTravelled_[node.cell] = static_cast<std::uint8_t>(above ? 1u << 2 : 1u << 3);  // (moving down, or up)
            traversal_.push_back(node);
        }
    } else {
        const std::uint32_t startCell = static_cast<std::uint32_t>(gridIndex(cameraChunkX, cameraSection, cameraChunkZ));
        gridStamp_[startCell] = traversalStamp_;
        gridIncoming_[startCell] = 0;
        gridTravelled_[startCell] = 0;
        traversal_.push_back({startCell, cameraChunkX, cameraChunkZ, static_cast<std::int8_t>(cameraSection), true});
    }

    for (std::size_t head = 0; head < traversal_.size(); ++head) {
        const TraversalNode node = traversal_[head];
        // A section that has a mesh, and is in view, is drawn.
        if (const GpuSection* section = gridSection_[node.cell]; section != nullptr && drawable(node.x, node.z)) {
            const float ox = static_cast<float>(node.x * 16 - camera.x);
            const float oy = static_cast<float>(kMinY + node.y * 16 - camera.y);
            const float oz = static_cast<float>(node.z * 16 - camera.z);
            if (!node.entry || frustum.mayContain({ox, oy, oz}, {ox + 16.0f, oy + 16.0f, oz + 16.0f})) {  // (the others passed when they were reached)
                const float cx = ox + 8.0f, cy = oy + 8.0f, cz = oz + 8.0f;
                visible_.push_back({section, ox, oy, oz, cx * cx + cy * cy + cz * cz, node.x, node.z});
            }
        }
        // Which faces it can be left through.
        const unsigned travelled = gridTravelled_[node.cell];
        unsigned outgoing = 0x3F;
        if (!node.entry) {
            outgoing = 0;
            const std::uint64_t connections = gridVisibility_[node.cell];
            const unsigned incoming = gridIncoming_[node.cell];
            for (int a = 0; a < 6; ++a) {
                if ((incoming >> a & 1u) != 0) outgoing |= static_cast<unsigned>(connections >> (a * 6)) & 0x3Fu;
            }
        }
        for (int f = 0; f < 6; ++f) {
            if ((travelled >> (f ^ 1) & 1u) != 0) outgoing &= ~(1u << f);  // (never back the way it came)
        }
        for (int f = 0; f < 6; ++f) {
            if ((outgoing >> f & 1u) == 0) continue;
            const int ny = node.y + kDy[f];
            if (ny < 0 || ny >= kSectionCount) continue;
            const int nx = node.x + kDx[f];
            const int nz = node.z + kDz[f];
            const float cx = static_cast<float>(nx * 16 + 8) - static_cast<float>(camera.x);
            const float cz = static_cast<float>(nz * 16 + 8) - static_cast<float>(camera.z);
            if (cx * cx + cz * cz > reach2) continue;  // beyond the render distance
            const auto cell = static_cast<std::uint32_t>(gridIndex(nx, ny, nz));
            const unsigned enteredThrough = 1u << (f ^ 1);
            const unsigned moved = travelled | (1u << f);
            if (gridStamp_[cell] == traversalStamp_) {  // reached before (and not yet left): it may also be entered this way
                gridIncoming_[cell] = static_cast<std::uint8_t>(gridIncoming_[cell] | enteredThrough);
                gridTravelled_[cell] = static_cast<std::uint8_t>(gridTravelled_[cell] & moved);
            } else {
                gridStamp_[cell] = traversalStamp_;
                // Only the sections in view are walked (and so only they cost anything). That loses nothing that can be seen: a ray through
                // the view crosses a chain of sections that all touch the view, and the walk can follow it, one face at a time.
                const float ox = static_cast<float>(nx * 16 - camera.x);
                const float oy = static_cast<float>(kMinY + ny * 16 - camera.y);
                const float oz = static_cast<float>(nz * 16 - camera.z);
                if (!frustum.mayContain({ox, oy, oz}, {ox + 16.0f, oy + 16.0f, oz + 16.0f})) {
                    gridIncoming_[cell] = 0;
                    continue;
                }
                gridIncoming_[cell] = static_cast<std::uint8_t>(enteredThrough);
                gridTravelled_[cell] = static_cast<std::uint8_t>(moved);
                traversal_.push_back({cell, nx, nz, static_cast<std::int8_t>(ny), false});
            }
        }
    }
}

// The light map as a 16 x 16 picture: for every sky light level (across) and block light level (down), what the shader's lightColor
// works out (the game's own light map, with the overworld's daytime values). The filter blends the levels between, as in the game.
void WorldRenderer::updateLightmap() {
    if (lightmapTex_ == 0) return;
    float texels[16 * 16 * 4];
    for (int b = 0; b < 16; ++b) {
        for (int s = 0; s < 16; ++s) {
            const float sky = static_cast<float>(s) / 15.0f;
            const float blk = static_cast<float>(b) / 15.0f;
            const float blockBrightness = (blk / (4.0f - 3.0f * blk)) * 1.4f;
            const float skyBrightness = sky / (4.0f - 3.0f * sky) * skyState_.skyLightFactor;  // (the night does not take levels off: it dims the sky light)
            const float parabolic = (2.0f * blk - 1.0f) * (2.0f * blk - 1.0f);
            const float tint = 0.9f * parabolic;  // mix(vec3(1, 0.84705883, 0.54901963), vec3(1), tint)
            const float mixed[3] = {1.0f, 0.84705883f + (1.0f - 0.84705883f) * tint, 0.54901963f + (1.0f - 0.54901963f) * tint};
            float color[3];
            for (int c = 0; c < 3; ++c) color[c] = std::clamp(skyState_.ambient[c] + skyState_.skyLightColor[c] * skyBrightness + mixed[c] * blockBrightness, 0.0f, 1.0f);
            const float m = std::max({color[0], color[1], color[2]});
            if (m > 0.0f) {
                const float inverted = 1.0f - m;
                const float lift = (1.0f - inverted * inverted * inverted * inverted) / m;
                for (float& c : color) c = c + (c * lift - c) * brightness_;
            }
            // Night vision pulls every level toward full, so that even a cave and a moonless night are lit (a simplification of what the effect's screen pass does);
            // blindness and darkness then keep only `effectDim_` of it.
            if (effectNightVision_ > 0.0f) {
                for (float& c : color) c += (1.0f - c) * effectNightVision_;
            }
            if (effectDim_ < 1.0f) {
                for (float& c : color) c *= effectDim_;
            }
            float* texel = &texels[(b * 16 + s) * 4];
            texel[0] = color[0];
            texel[1] = color[1];
            texel[2] = color[2];
            texel[3] = 1.0f;
        }
    }
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTex_);
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA16F), 16, 16, 0, gl::RGBA, gl::FLOAT, texels);
    gl::ActiveTexture(gl::TEXTURE0);
    lightmapBrightness_ = brightness_;
    lightmapNightVision_ = effectNightVision_;
    lightmapDim_ = effectDim_;
    lightmapSky_ = {skyState_.skyLightFactor, skyState_.skyLightColor[0], skyState_.skyLightColor[1], skyState_.skyLightColor[2],
                    skyState_.ambient[0], skyState_.ambient[1], skyState_.ambient[2]};
}

bool WorldRenderer::lightmapSkyChanged() const {
    const std::array<float, 7> now = {skyState_.skyLightFactor, skyState_.skyLightColor[0], skyState_.skyLightColor[1], skyState_.skyLightColor[2],
                                      skyState_.ambient[0], skyState_.ambient[1], skyState_.ambient[2]};
    for (std::size_t i = 0; i < now.size(); ++i) {
        if (std::abs(now[i] - lightmapSky_[i]) > 0.004f) return true;
    }
    return false;
}

void WorldRenderer::drawSelection(const Camera& camera, int framebufferWidth, int framebufferHeight, int x, int y, int z) {
    const float aspect = static_cast<float>(framebufferWidth) / static_cast<float>(std::max(1, framebufferHeight));
    const float farPlane = farPlaneFor(std::max(lastRadius_, zoomReach_), camera.y);
    const Matrix4f viewProj = perspective(camera.fov, aspect, 0.05f, farPlane) * cameraView(camera);
    // The lines round the block's OUTLINE shape (a torch's small post, a slab's half block, a fence's posts and rails), shifted the
    // way the block is drawn when it is a plant, and a hair bigger so the block's own faces do not hide them.
    const Block block = level_.block(x, y, z);
    const OutlineShape& outline = blockOutlines().shape(block);
    if (outline.edges.empty()) return;
    double offsetX = 0.0, offsetZ = 0.0;
    if (blockRegistry().state(block).has(kStateHasOffset)) {
        const std::array<double, 2> offset = blockOffset(x, z);
        offsetX = offset[0];
        offsetZ = offset[1];
    }
    float center[3] = {0.5f, 0.5f, 0.5f};  // the middle of the shape: the lines are pushed away from it
    if (!outline.boxes.empty()) {
        float lo[3] = {9.0f, 9.0f, 9.0f}, hi[3] = {-9.0f, -9.0f, -9.0f};
        for (const Aabb& b : outline.boxes) {
            lo[0] = std::min(lo[0], static_cast<float>(b.minX));
            lo[1] = std::min(lo[1], static_cast<float>(b.minY));
            lo[2] = std::min(lo[2], static_cast<float>(b.minZ));
            hi[0] = std::max(hi[0], static_cast<float>(b.maxX));
            hi[1] = std::max(hi[1], static_cast<float>(b.maxY));
            hi[2] = std::max(hi[2], static_cast<float>(b.maxZ));
        }
        for (int a = 0; a < 3; ++a) center[a] = (lo[a] + hi[a]) * 0.5f;
    }
    constexpr float e = 0.003f;
    std::vector<float> lines;
    lines.reserve(outline.edges.size() * 14);
    const double origin[3] = {x - camera.x + offsetX, y - camera.y, z - camera.z + offsetZ};
    for (const std::array<float, 6>& edge : outline.edges) {
        for (int end = 0; end < 2; ++end) {
            for (int a = 0; a < 3; ++a) {
                const float p = edge[static_cast<std::size_t>(end * 3 + a)];
                const float pushed = p > center[a] + 1.0e-4f ? p + e : p < center[a] - 1.0e-4f ? p - e : p;
                lines.push_back(static_cast<float>(origin[a] + static_cast<double>(pushed)));
            }
            for (const float c : {0.0f, 0.0f, 0.0f, 0.6f}) lines.push_back(c);  // (the outline is black, a little see-through)
        }
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    // A pack with gbuffers_line draws the outline itself (its own colour and thickness, from at_color).
    if (packDraws(IrisObject::Line)) {
        std::vector<IrisCloudVertex> stream;
        stream.reserve(lines.size() / 7);
        for (std::size_t i = 0; i + 6 < lines.size(); i += 7) {
            IrisCloudVertex point{};
            point.position[0] = lines[i];
            point.position[1] = lines[i + 1];
            point.position[2] = lines[i + 2];
            point.normal[0] = 0.0f;
            point.normal[1] = 0.0f;
            point.normal[2] = 1.0f;
            for (int c = 0; c < 4; ++c) point.color[c] = lines[i + 3 + static_cast<std::size_t>(c)];
            point.light[0] = point.light[1] = 1.0f;
            stream.push_back(point);
        }
        if (drawPackObjects(IrisObject::Line, 0, stream.data(), stream.size(), -1, gl::LINES)) {
            gl::Disable(gl::BLEND);
            return;
        }
    }
    lines_.use();
    gl::UniformMatrix4fv(lineViewProj_, 1, 0, viewProj.m.data());
    gl::BindVertexArray(lineVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, lineVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(lines.size() * sizeof(float)), lines.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::LINES, 0, static_cast<gl::GLsizei>(lines.size() / 7));
    gl::BindVertexArray(0);
    gl::Disable(gl::BLEND);
}

void WorldRenderer::drawDebugLines(const Camera& camera, int framebufferWidth, int framebufferHeight, const std::vector<DebugLine>& lines) {
    if (lines.empty()) return;
    const float aspect = static_cast<float>(framebufferWidth) / static_cast<float>(std::max(1, framebufferHeight));
    const float farPlane = farPlaneFor(std::max(lastRadius_, zoomReach_), camera.y);
    const Matrix4f viewProj = perspective(camera.fov, aspect, 0.05f, farPlane) * cameraView(camera);
    // The size of a pixel at one block from the eyes, for the lines that are more than a pixel wide.
    const float pixel = 2.0f * std::tan(camera.fov * 0.5f * 0.017453292f) / static_cast<float>(std::max(1, framebufferHeight));
    // Per kind: plain lines, strips, and each of those for the ones that are not hidden by the world and the ones that are.
    std::vector<float> thin[2], strips[2];
    const auto vertex = [](std::vector<float>& out, const float p[3], const DebugLine& l) {
        out.insert(out.end(), {p[0], p[1], p[2], l.r, l.g, l.b, l.a});
    };
    for (const DebugLine& l : lines) {
        const float a[3] = {static_cast<float>(l.ax - camera.x), static_cast<float>(l.ay - camera.y), static_cast<float>(l.az - camera.z)};
        const float b[3] = {static_cast<float>(l.bx - camera.x), static_cast<float>(l.by - camera.y), static_cast<float>(l.bz - camera.z)};
        const int pass = l.onTop ? 1 : 0;
        if (l.width <= 1.0f) {
            vertex(thin[pass], a, l);
            vertex(thin[pass], b, l);
            continue;
        }
        // A strip across the line, square to the way it is seen: a side vector from the line and the direction to its middle. Its width follows the distance (a pixel wide on the screen
        // at either end), so a line that runs past the eyes is cut in pieces until a piece is short against its distance.
        const std::function<void(const std::array<float, 3>&, const std::array<float, 3>&, int)> strip = [&](const std::array<float, 3>& pa, const std::array<float, 3>& pb, int depth) {
            const float d[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
            const float m[3] = {(pa[0] + pb[0]) * 0.5f, (pa[1] + pb[1]) * 0.5f, (pa[2] + pb[2]) * 0.5f};
            const float lengthOf = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const float distanceOf = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            if (depth < 9 && lengthOf > 0.5f * distanceOf && lengthOf > 0.25f) {
                const std::array<float, 3> mid = {m[0], m[1], m[2]};
                strip(pa, mid, depth + 1);
                strip(mid, pb, depth + 1);
                return;
            }
            float n[3] = {d[1] * m[2] - d[2] * m[1], d[2] * m[0] - d[0] * m[2], d[0] * m[1] - d[1] * m[0]};
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length < 1.0e-6f) return;  // (a line seen end on)
            for (float& c : n) c /= length;
            const auto half = [&](const std::array<float, 3>& q) { return 0.5f * l.width * pixel * std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]); };
            const float ha = half(pa), hb = half(pb);
            const float a0[3] = {pa[0] - n[0] * ha, pa[1] - n[1] * ha, pa[2] - n[2] * ha}, a1[3] = {pa[0] + n[0] * ha, pa[1] + n[1] * ha, pa[2] + n[2] * ha};
            const float b0[3] = {pb[0] - n[0] * hb, pb[1] - n[1] * hb, pb[2] - n[2] * hb}, b1[3] = {pb[0] + n[0] * hb, pb[1] + n[1] * hb, pb[2] + n[2] * hb};
            for (const float* q : {a0, a1, b1, a0, b1, b0}) vertex(strips[pass], q, l);
        };
        strip({a[0], a[1], a[2]}, {b[0], b[1], b[2]}, 0);
    }
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::Disable(gl::CULL_FACE);  // (a strip faces either way)
    gl::DepthMask(gl::FALSE_);
    // A pack with gbuffers_line draws the debug lines itself, as it draws the selection outline.
    if (packDraws(IrisObject::Line)) {
        const auto toStream = [](const std::vector<float>& data) {
            std::vector<IrisCloudVertex> out;
            out.reserve(data.size() / 7);
            for (std::size_t i = 0; i + 6 < data.size(); i += 7) {
                IrisCloudVertex point{};
                point.position[0] = data[i];
                point.position[1] = data[i + 1];
                point.position[2] = data[i + 2];
                point.normal[2] = 1.0f;
                for (int c = 0; c < 4; ++c) point.color[c] = data[i + 3 + static_cast<std::size_t>(c)];
                point.light[0] = point.light[1] = 1.0f;
                out.push_back(point);
            }
            return out;
        };
        bool drawn = true;
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 0) gl::Enable(gl::DEPTH_TEST);
            else gl::Disable(gl::DEPTH_TEST);
            if (!strips[pass].empty()) {
                const std::vector<IrisCloudVertex> stream = toStream(strips[pass]);
                drawn = drawPackObjects(IrisObject::Line, 0, stream.data(), stream.size(), -1, gl::TRIANGLES) && drawn;
            }
            if (!thin[pass].empty()) {
                const std::vector<IrisCloudVertex> stream = toStream(thin[pass]);
                drawn = drawPackObjects(IrisObject::Line, 0, stream.data(), stream.size(), -1, gl::LINES) && drawn;
            }
        }
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::BLEND);
        if (drawn) return;
    }
    lines_.use();
    gl::UniformMatrix4fv(lineViewProj_, 1, 0, viewProj.m.data());
    gl::BindVertexArray(lineVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, lineVbo_);
    const auto draw = [&](const std::vector<float>& data, gl::GLenum mode) {
        if (data.empty()) return;
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(data.size() * sizeof(float)), data.data(), gl::STREAM_DRAW);
        gl::DrawArrays(mode, 0, static_cast<gl::GLsizei>(data.size() / 7));
    };
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 0) gl::Enable(gl::DEPTH_TEST);
        else gl::Disable(gl::DEPTH_TEST);
        draw(strips[pass], gl::TRIANGLES);
        draw(thin[pass], gl::LINES);
    }
    gl::BindVertexArray(0);
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

void WorldRenderer::drawModGeometry(const Camera& camera, int framebufferWidth, int framebufferHeight, const std::vector<jvm::WorldSubmit>& submits) {
    if (submits.empty()) return;
    std::vector<DebugLine> lines;
    std::vector<float> triangles[2];  // x y z r g b a, camera-relative: the ones the world hides (pass 0), and the ones it does not (pass 1)
    for (const jvm::WorldSubmit& s : submits) {
        const std::size_t count = s.vertices.size() / 9;
        const int pass = (s.state & 1) != 0 ? 0 : 1;  // (bit 0: the depth test; without it the geometry is drawn over everything)
        const auto at = [&](std::size_t i) { return s.vertices.data() + i * 9; };
        if (s.topology == 0) {
            const bool strip = (s.state & 16) != 0;
            for (std::size_t i = 0; i + 1 < count; i += strip ? 1 : 2) {
                const float* a = at(i);
                const float* b = at(i + 1);
                DebugLine l{static_cast<double>(a[0]) + camera.x, static_cast<double>(a[1]) + camera.y, static_cast<double>(a[2]) + camera.z,
                            static_cast<double>(b[0]) + camera.x, static_cast<double>(b[1]) + camera.y, static_cast<double>(b[2]) + camera.z, a[3], a[4], a[5], a[6]};
                l.width = s.lineWidth;
                l.onTop = pass == 1;
                lines.push_back(l);
            }
            continue;
        }
        const auto push = [&](std::size_t i) {
            const float* v = at(i);
            triangles[pass].insert(triangles[pass].end(), {v[0], v[1], v[2], v[3], v[4], v[5], v[6]});
        };
        if (s.topology == 2) {  // quads: two triangles each
            for (std::size_t i = 0; i + 3 < count; i += 4) {
                for (const std::size_t k : {0u, 1u, 2u, 0u, 2u, 3u}) push(i + k);
            }
        } else {
            for (std::size_t i = 0; i + 2 < count; i += 3) {
                for (const std::size_t k : {0u, 1u, 2u}) push(i + k);
            }
        }
    }
    if (!triangles[0].empty() || !triangles[1].empty()) {
        const float aspect = static_cast<float>(framebufferWidth) / static_cast<float>(std::max(1, framebufferHeight));
        const float farPlane = farPlaneFor(std::max(lastRadius_, zoomReach_), camera.y);
        const Matrix4f viewProj = perspective(camera.fov, aspect, 0.05f, farPlane) * cameraView(camera);
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        gl::Disable(gl::CULL_FACE);  // (the mods' faces are drawn from either side)
        gl::DepthMask(gl::FALSE_);
        lines_.use();
        gl::UniformMatrix4fv(lineViewProj_, 1, 0, viewProj.m.data());
        gl::BindVertexArray(lineVao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, lineVbo_);
        for (int pass = 0; pass < 2; ++pass) {
            if (triangles[pass].empty()) continue;
            if (pass == 0) gl::Enable(gl::DEPTH_TEST);
            else gl::Disable(gl::DEPTH_TEST);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(triangles[pass].size() * sizeof(float)), triangles[pass].data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(triangles[pass].size() / 7));
        }
        gl::BindVertexArray(0);
        gl::Enable(gl::DEPTH_TEST);
        gl::Enable(gl::CULL_FACE);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::BLEND);
    }
    drawDebugLines(camera, framebufferWidth, framebufferHeight, lines);
}

void WorldRenderer::setBreakImages(const std::vector<Image>& stages) {
    breakTextures_.clear();
    for (const Image& image : stages) breakTextures_.emplace_back(image, FilterMode::Nearest);
}

// The crumbling layer: the block's own shape drawn again with destroy_stage_N, blended as (DST_COLOR, SRC_COLOR) so a grey picture leaves the
// block as it is and the dark cracks darken it. It lies a hair off the faces. (The game uses the block's model quads; this uses the outline boxes, which
// are the same for a full block and close for the rest.)
void WorldRenderer::drawBreakOverlay(const Camera& camera, int framebufferWidth, int framebufferHeight, int x, int y, int z, int stage) {
    if (stage < 0 || static_cast<std::size_t>(stage) >= breakTextures_.size()) return;
    const Block block = level_.block(x, y, z);
    const OutlineShape& outline = blockOutlines().shape(block);
    if (outline.boxes.empty()) return;
    const float aspect = static_cast<float>(framebufferWidth) / static_cast<float>(std::max(1, framebufferHeight));
    const float farPlane = farPlaneFor(std::max(lastRadius_, zoomReach_), camera.y);
    const Matrix4f viewProj = perspective(camera.fov, aspect, 0.05f, farPlane) * cameraView(camera);
    double offsetX = 0.0, offsetZ = 0.0;
    if (blockRegistry().state(block).has(kStateHasOffset)) {
        const std::array<double, 2> offset = blockOffset(x, z);
        offsetX = offset[0];
        offsetZ = offset[1];
    }
    const double ox = x - camera.x + offsetX, oy = y - camera.y, oz = z - camera.z + offsetZ;
    constexpr double e = 0.002;
    std::vector<float> v;
    v.reserve(outline.boxes.size() * 6 * 6 * 5);
    const auto vertex = [&](double px, double py, double pz, double u, double w) {
        for (const double value : {ox + px, oy + py, oz + pz, u, w}) v.push_back(static_cast<float>(value));
    };
    const auto quad = [&](const std::array<std::array<double, 5>, 4>& q) {
        for (const int i : {0, 1, 2, 0, 2, 3}) vertex(q[static_cast<std::size_t>(i)][0], q[static_cast<std::size_t>(i)][1], q[static_cast<std::size_t>(i)][2], q[static_cast<std::size_t>(i)][3], q[static_cast<std::size_t>(i)][4]);
    };
    for (const Aabb& b : outline.boxes) {
        const double x0 = b.minX - e, x1 = b.maxX + e, y0 = b.minY - e, y1 = b.maxY + e, z0 = b.minZ - e, z1 = b.maxZ + e;
        // (u, v) follow the block's own cell, so a half block shows half of the picture.
        quad({{{x1, y0, z0, z0, 1 - y0}, {x1, y1, z0, z0, 1 - y1}, {x1, y1, z1, z1, 1 - y1}, {x1, y0, z1, z1, 1 - y0}}});  // east
        quad({{{x0, y0, z1, z1, 1 - y0}, {x0, y1, z1, z1, 1 - y1}, {x0, y1, z0, z0, 1 - y1}, {x0, y0, z0, z0, 1 - y0}}});  // west
        quad({{{x0, y1, z0, x0, z0}, {x0, y1, z1, x0, z1}, {x1, y1, z1, x1, z1}, {x1, y1, z0, x1, z0}}});                  // up
        quad({{{x0, y0, z1, x0, z1}, {x0, y0, z0, x0, z0}, {x1, y0, z0, x1, z0}, {x1, y0, z1, x1, z1}}});                  // down
        quad({{{x1, y0, z1, x1, 1 - y0}, {x1, y1, z1, x1, 1 - y1}, {x0, y1, z1, x0, 1 - y1}, {x0, y0, z1, x0, 1 - y0}}});  // south
        quad({{{x0, y0, z0, x0, 1 - y0}, {x0, y1, z0, x0, 1 - y1}, {x1, y1, z0, x1, 1 - y1}, {x1, y0, z0, x1, 1 - y0}}});  // north
    }
    // A pack with gbuffers_damagedblock draws the cracks itself: the block's faces with the stage's
    // picture as its `texture`, so its deferred passes see what is being broken.
    if (packDraws(IrisObject::DamagedBlock)) {
        std::vector<IrisCloudVertex> stream;
        stream.reserve(v.size() / 5);
        for (std::size_t i = 0; i + 4 < v.size(); i += 5) {
            IrisCloudVertex point{};
            point.position[0] = v[i];
            point.position[1] = v[i + 1];
            point.position[2] = v[i + 2];
            point.uv[0] = v[i + 3];
            point.uv[1] = v[i + 4];
            point.normal[2] = 1.0f;
            point.color[0] = point.color[1] = point.color[2] = point.color[3] = 1.0f;
            point.light[0] = point.light[1] = 1.0f;
            stream.push_back(point);
        }
        gl::Enable(gl::DEPTH_TEST);
        gl::DepthMask(gl::FALSE_);
        if (drawPackObjects(IrisObject::DamagedBlock, breakTextures_[static_cast<std::size_t>(stage)].id(), stream.data(), stream.size())) {
            gl::DepthMask(gl::TRUE_);
            gl::Disable(gl::BLEND);
            return;
        }
        gl::DepthMask(gl::TRUE_);
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthMask(gl::FALSE_);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::DST_COLOR, gl::SRC_COLOR, gl::ONE, gl::ZERO);
    cracks_.use();
    gl::UniformMatrix4fv(crackViewProj_, 1, 0, viewProj.m.data());
    breakTextures_[static_cast<std::size_t>(stage)].bind(0);
    gl::Uniform1i(crackTex_, 0);
    gl::BindVertexArray(crackVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, crackVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(v.size() * sizeof(float)), v.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(v.size() / 5));
    gl::BindVertexArray(0);
    gl::Disable(gl::BLEND);
    gl::DepthMask(gl::TRUE_);
}

void WorldRenderer::endFrame() {
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::DepthMask(gl::TRUE_);
    gl::BindVertexArray(0);
    measureGpu(false);
}

bool WorldRenderer::packDraws(IrisObject which) const {
    return iris_ != nullptr && iris_->objectActive(which);
}

bool WorldRenderer::drawPackObjects(IrisObject which, gl::GLuint texture, const IrisCloudVertex* vertices, std::size_t count, int entityId,
                                    gl::GLenum mode) {
    if (iris_ == nullptr || count == 0) return false;
    return iris_->drawObjects(which, texture, vertices, count, entityId, mode);
}

// The standard Iris vertex stream (at_pos/at_uv/at_color/at_normal/at_light) for a model of the game's
// own: a mesh vertex is 1/1024 of a block in the model's space, with its texture layer and the light
// levels of the place it is drawn at.
namespace {
void meshToStream(const Matrix4f& model, const MeshVertex* vertices, std::size_t count, float alpha, std::vector<IrisCloudVertex>& out,
                  const IrisPipeline* pipeline) {
    out.reserve(out.size() + count);
    const float* m = model.m.data();
    for (std::size_t i = 0; i < count; ++i) {
        const MeshVertex& v = vertices[i];
        const float x = static_cast<float>(v.x) * (1.0f / kMeshScale), y = static_cast<float>(v.y) * (1.0f / kMeshScale), z = static_cast<float>(v.z) * (1.0f / kMeshScale);
        IrisCloudVertex point{};
        point.position[0] = m[0] * x + m[4] * y + m[8] * z + m[12];
        point.position[1] = m[1] * x + m[5] * y + m[9] * z + m[13];
        point.position[2] = m[2] * x + m[6] * y + m[10] * z + m[14];
        const auto uv = pipeline->atlasUv(static_cast<float>(v.layer), static_cast<float>(v.u), static_cast<float>(v.v), static_cast<int>(i & 3));
        point.uv[0] = uv[0];
        point.uv[1] = uv[1];
        point.normal[0] = 0.0f;
        point.normal[1] = 1.0f;
        point.normal[2] = 0.0f;
        point.color[0] = static_cast<float>(v.r) * (1.0f / 255.0f) * (static_cast<float>(v.shade) * (1.0f / 255.0f));
        point.color[1] = static_cast<float>(v.g) * (1.0f / 255.0f) * (static_cast<float>(v.shade) * (1.0f / 255.0f));
        point.color[2] = static_cast<float>(v.b) * (1.0f / 255.0f) * (static_cast<float>(v.shade) * (1.0f / 255.0f));
        point.color[3] = alpha;
        point.light[0] = static_cast<float>(v.block & 15) * (1.0f / 15.0f);
        point.light[1] = static_cast<float>(v.sky & 15) * (1.0f / 15.0f);
        out.push_back(point);
    }
}
}  // namespace

void WorldRenderer::drawHeld(const Matrix4f& mvp, const Matrix4f& model, IrisObject packKind, const std::vector<MeshVertex>& vertices,
                             const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog, const TextureArray2D* texture) {
    const std::size_t quads = std::min(vertices.size() / 4, kMaxQuadsPerSection);
    if (quads == 0) return;
    // A pack that draws this kind of geometry itself is handed the model in its own vertex stream:
    // camera-relative, with the atlas coordinates, the tint and the light of the vertices.
    if (packKind != IrisObject::Basic && iris_ != nullptr && iris_->objectActive(packKind)) {
        std::vector<IrisCloudVertex> stream;
        meshToStream(model, vertices.data(), quads * 4, 1.0f, stream, iris_);
        std::vector<IrisCloudVertex> triangles;
        triangles.reserve(quads * 6);
        for (std::size_t q = 0; q < quads; ++q) {
            for (const std::size_t corner : {0u, 1u, 2u, 0u, 2u, 3u}) triangles.push_back(stream[q * 4 + corner]);
        }
        // (the block atlas is what the pack's `texture` is for these: the model's own layer and uv are
        // already turned into atlas coordinates in meshToStream)
        if (iris_->drawObjects(packKind, 0, triangles.data(), triangles.size())) return;
    }
    if (heldVao_ == 0) {
        gl::GenVertexArrays(1, &heldVao_);
        gl::GenBuffers(1, &heldVbo_);
        gl::BindVertexArray(heldVao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, heldVbo_);
        gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
        bindVertexLayout();
    } else {
        gl::BindVertexArray(heldVao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, heldVbo_);
    }
    models_.uploadPending();
    world_.use();
gl::UniformMatrix4fv(uni_.viewProj, 1, 0, mvp.m.data());
    gl::Uniform3f(uni_.offset, 0.0f, 0.0f, 0.0f);
    gl::Uniform3f(uni_.fogColor, fogColor[0], fogColor[1], fogColor[2]);
    gl::Uniform2f(uni_.fogRange, fogRange[0], fogRange[1] > fogRange[0] ? 1.0f / (fogRange[1] - fogRange[0]) : 0.0f);
    gl::Uniform2f(uni_.envFog, envFog[0], envFog[1] > envFog[0] ? 1.0f / (envFog[1] - envFog[0]) : 0.0f);
    gl::Uniform1f(uni_.gamma, brightness_);
    gl::Uniform1f(uni_.alphaCut, 0.1f);
    gl::Uniform1f(uni_.fade, 1.0f);
    if (texture) texture->bind(0);
    else models_.bindTextures(0);
    gl::Uniform1i(uni_.tex, 0);
    gl::Uniform1i(uni_.heldLight, 1);      // (the sampler must not share unit 0 with the block textures, used or not)
    gl::Uniform1f(uni_.heldOn, 0.0f);      // the held item is lit by its own vertices, not by the volume (its positions are model space)

    if (lightmapStale()) updateLightmap();
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTex_);
    gl::ActiveTexture(gl::TEXTURE0);
gl::Uniform1i(uni_.lightmap, 2);
    gl::Uniform1f(uni_.instanced, 0.0f);
    // The array sampler clamps the pack's atlas index to layer zero for a single-layer entity sheet.

    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(quads * 4 * sizeof(MeshVertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawElements(gl::TRIANGLES, static_cast<gl::GLsizei>(quads * 6), gl::UNSIGNED_INT, nullptr);
    gl::BindVertexArray(0);
}

}  // namespace falcon
