#pragma once

// Small things the parts of WorldRenderer share (world_renderer*.cpp).
#include "falcon/gfx/gl.hpp"
#include "falcon/world/mesher.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace falcon {

// Which of the new ways of doing things are on. Each can be turned off with an environment variable, to compare the picture and the speed.
inline bool optionOff(const char* name) { return std::getenv(name) != nullptr; }

// Draws the quads of an arena section: `count` indices out of the shared index list, every vertex index taken from `baseVertex` on.
// On 3.2 and newer (or with ARB_draw_elements_base_vertex) that is glDrawElementsBaseVertex. OpenGL 3.1 has neither, so the vertex array's
// pointers are moved to where the section's vertices start (the buffer is bound first: the attribute calls read the ARRAY_BUFFER binding) and
// the shared list is drawn from its start, which is the same thing one draw at a time.
inline void drawArenaElements(gl::GLsizei count, gl::GLint baseVertex, gl::GLuint vertexBuffer) {
    if (gl::DrawElementsBaseVertex != nullptr) {
        gl::DrawElementsBaseVertex(gl::TRIANGLES, count, gl::UNSIGNED_INT, nullptr, baseVertex);
        return;
    }
    gl::BindBuffer(gl::ARRAY_BUFFER, vertexBuffer);
    const auto at = [&](std::size_t offset) {
        return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(baseVertex) * sizeof(MeshVertex) + offset);
    };
    gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(MeshVertex), at(0));
    gl::VertexAttribPointer(1, 2, gl::SHORT, 0, sizeof(MeshVertex), at(8));
    gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, 1, sizeof(MeshVertex), at(12));
    gl::VertexAttribPointer(3, 4, gl::UNSIGNED_BYTE, 1, sizeof(MeshVertex), at(16));
    gl::VertexAttribPointer(4, 1, gl::SHORT, 0, sizeof(MeshVertex), at(6));
    gl::VertexAttribPointer(5, 1, gl::UNSIGNED_BYTE, 1, sizeof(MeshVertex), at(18));
    gl::VertexAttribPointer(6, 1, gl::UNSIGNED_BYTE, 0, sizeof(MeshVertex), at(19));
    gl::DrawElements(gl::TRIANGLES, count, gl::UNSIGNED_INT, nullptr);
}

// The attribute layout of a MeshVertex for the vertex array and array buffer that are bound.
inline void bindVertexLayout() {
    // x, y, z, layer (4 shorts), u, v (2 shorts), tint + shade (4 normalised bytes), sky + block light + face (4 bytes)
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(MeshVertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::SHORT, 0, sizeof(MeshVertex), reinterpret_cast<const void*>(8));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, 1, sizeof(MeshVertex), reinterpret_cast<const void*>(12));
    gl::EnableVertexAttribArray(3);
    gl::VertexAttribPointer(3, 4, gl::UNSIGNED_BYTE, 1, sizeof(MeshVertex), reinterpret_cast<const void*>(16));
    // The two a shader pack reads from the same stream: the texture layer, and the face the quad
    // lies square to (its normal, for the pack's own lighting).
    gl::EnableVertexAttribArray(4);
    gl::VertexAttribPointer(4, 1, gl::SHORT, 0, sizeof(MeshVertex), reinterpret_cast<const void*>(6));
    gl::EnableVertexAttribArray(5);
    gl::VertexAttribPointer(5, 1, gl::UNSIGNED_BYTE, 1, sizeof(MeshVertex), reinterpret_cast<const void*>(18));
    gl::EnableVertexAttribArray(6);
    gl::VertexAttribPointer(6, 1, gl::UNSIGNED_BYTE, 0, sizeof(MeshVertex), reinterpret_cast<const void*>(19));
    // Attribute 7 (the pack's mc_Entity id) is not part of MeshVertex any more: it is a buffer of its own that only the
    // Iris pass binds (see WorldRenderer::uploadMesh and the Iris draw). The common vertex is 20 bytes.
}


// The most quads one section's mesh may hold (the shared index list covers this many).
inline constexpr std::size_t kMaxQuadsPerSection = 4096 * 12;

// The plains sky: pale haze at the horizon, blue overhead (the game's daytime colours).
inline constexpr float kHorizon[3] = {0.753f, 0.847f, 1.0f};

inline constexpr float kZenith[3] = {0.471f, 0.655f, 1.0f};

// Puts the three lists of a mesh into one vertex array (opaque, cutout, translucent) and counts each. A mesh is never
// longer than the shared index list can address. The opaque and cutout quads are put in order of the way they face (east, west, up, down,
// south, north, then the ones at other angles) and each direction counted, so that the draw can leave out the directions that turn away
// from the camera: a face seen from behind is thrown away by the back-face culling anyway, after the vertex work has been done.
template <typename Result>
void packMesh(Result& result, SectionMesh&& mesh) {
    std::size_t room = kMaxQuadsPerSection * 4;
    const auto take = [&](std::vector<MeshVertex>& list, const std::vector<std::uint16_t>& ids, bool haveIds) {
        const std::size_t n = std::min(list.size(), room) / 4 * 4;
        result.vertices.insert(result.vertices.end(), list.begin(), list.begin() + static_cast<std::ptrdiff_t>(n));
        if (haveIds) result.entityIds.insert(result.entityIds.end(), ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(n));
        room -= n;
        return static_cast<int>(n);
    };
    const auto takeSorted = [&](std::vector<MeshVertex>& list, const std::vector<std::uint8_t>& faces, const std::vector<std::uint16_t>& ids,
                                std::array<int, kFacingGroups>& groups) {
        const std::size_t quads = list.size() / 4;
        const bool tagged = faces.size() == quads;
        const bool haveIds = ids.size() == list.size();
        std::array<std::size_t, kFacingGroups> count{};
        const auto groupOf = [](std::size_t face) {  // (kFaceCount: the quads at other angles)
            const std::size_t f = std::min<std::size_t>(face, kFacingGroups - 1);
            for (std::size_t g = 0; g < kFacingGroups; ++g) {
                if (static_cast<std::size_t>(kFacingGroupFace[g]) == f) return g;
            }
            return static_cast<std::size_t>(kFacingGroups - 1);
        };
        for (std::size_t q = 0; q < quads; ++q) ++count[tagged ? groupOf(faces[q]) : groupOf(kFaceCount)];
        std::array<std::size_t, kFacingGroups> next{};
        std::size_t at = 0;
        for (std::size_t g = 0; g < kFacingGroups; ++g) {
            next[g] = at;
            at += count[g];
        }
        // Reused by the thread from one section to the next (the pack stage was allocating two of these per mesh).
        // Reused by the thread from one section to the next. Through thread_local pointers: MinGW emulates thread-local
        // storage and runs a thread_local constructor on one thread only, so a plain vector there is garbage on every
        // other worker (see density.cpp threadEvaluator).
        static thread_local std::vector<MeshVertex>* sortedPtr = nullptr;
        static thread_local std::vector<std::uint16_t>* sortedIdsPtr = nullptr;
        if (sortedPtr == nullptr) { sortedPtr = new std::vector<MeshVertex>(); sortedIdsPtr = new std::vector<std::uint16_t>(); }
        std::vector<MeshVertex>& sorted = *sortedPtr;
        std::vector<std::uint16_t>& sortedIds = *sortedIdsPtr;
        sorted.resize(list.size());
        sortedIds.resize(list.size());
        for (std::size_t q = 0; q < quads; ++q) {
            const std::size_t g = tagged ? groupOf(faces[q]) : groupOf(kFaceCount);
            const std::size_t to = next[g]++ * 4;
            const int tag = kFacingGroupFace[g];
            const auto face = static_cast<std::uint8_t>(tag < kFaceCount ? tag + 1 : 0);  // (the shader's carried-light lookup)
            for (std::size_t i = 0; i < 4; ++i) {
                sorted[to + i] = list[q * 4 + i];
                sorted[to + i].face = face;
                if (haveIds) sortedIds[to + i] = ids[q * 4 + i];
            }
        }
        const int taken = take(sorted, sortedIds, haveIds);
        // (If the list was cut short at the end, the last directions lose their share.)
        std::size_t left = static_cast<std::size_t>(taken);
        for (std::size_t g = 0; g < kFacingGroups; ++g) {
            const std::size_t verts = std::min(count[g] * 4, left);
            groups[g] = static_cast<int>(verts);
            left -= verts;
        }
        return taken;
    };
    result.vertices.reserve(mesh.vertexCount());
    result.entityIds.reserve(mesh.vertexCount());
    result.opaqueVertices = takeSorted(mesh.opaque, mesh.opaqueFace, mesh.opaqueIds, result.opaqueGroups);
    result.cutoutVertices = takeSorted(mesh.cutout, mesh.cutoutFace, mesh.cutoutIds, result.cutoutGroups);
    result.translucentVertices = take(mesh.translucent, mesh.translucentIds, mesh.translucentIds.size() == mesh.translucent.size());
}

}  // namespace falcon
