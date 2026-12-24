#include "falcon/gfx/graphics_api.hpp"

#include "falcon/gfx/gfx_backend.hpp"

#include <vector>

namespace falcon {

namespace {

struct ApiRow {
    GraphicsApi api;
    std::string_view id;
    std::string_view translationKey;
    std::string_view name;
    std::string_view requirement;
    bool windowsOnly;
    std::string_view tooltip;
};

// The one table. The order is the order the Graphics API setting cycles through.
constexpr ApiRow kApis[] = {
    {GraphicsApi::OpenGL, "opengl", "options.graphicsApi.opengl", "Prefer OpenGL", "OpenGL 3.3 core or newer", false,
     "\n\nThe default, and the only renderer that runs shader packs (their GLSL is compiled while the game runs)."},
    {GraphicsApi::OpenGL31, "opengl31", "options.graphicsApi.opengl31", "Prefer OpenGL 3.1", "OpenGL 3.1 core", false,
     "\n\nFor very old drivers that stop at OpenGL 3.1: no multi-draw (sections are drawn one by one), so slower than OpenGL on a modern driver."},
    {GraphicsApi::Vulkan, "vulkan", "options.graphicsApi.vulkan", "Prefer Vulkan (Experimental)", "Vulkan 1.3", false,
     "\n\nNeeds a graphics card and driver with Vulkan 1.3. When this PC has none, or Vulkan does not start, the game draws with OpenGL instead "
     "(the log says why)."},
    {GraphicsApi::Direct3D11, "d3d11", "options.graphicsApi.d3d11", "Prefer Direct3D 11", "Direct3D 11", true,
     "\n\nThe game's shaders are translated to HLSL when the game starts. When Direct3D 11 cannot start, the game draws with OpenGL instead."},
    {GraphicsApi::Direct3D9, "d3d9", "options.graphicsApi.d3d9", "Prefer Direct3D 9", "Direct3D 9 (shader model 2.0)", true,
     "\n\nFor cards of the Windows 7 era that have no Direct3D 11 driver. Shader packs need OpenGL."},
    {GraphicsApi::Direct3D12, "d3d12", "options.graphicsApi.d3d12", "Prefer Direct3D 12", "Direct3D 12 (feature level 11_0)", true,
     "\n\nRuns the Direct3D 11 renderer on a Direct3D 12 device and command queue (D3D11On12). When Direct3D 12 cannot start, the game draws with OpenGL instead."},
    {GraphicsApi::Software, "software", "options.graphicsApi.software", "Software (CPU)", "no graphics card at all", false,
     "\n\nThe processor draws everything: slow, meant for PCs where neither OpenGL nor Direct3D works (it is then chosen by itself). No shader packs."},
};

[[nodiscard]] const ApiRow* rowOf(GraphicsApi api) {
    for (const ApiRow& row : kApis) {
        if (row.api == api) return &row;
    }
    return nullptr;
}

}  // namespace

std::string_view graphicsApiId(GraphicsApi api) {
    const ApiRow* row = rowOf(api);
    return row != nullptr ? row->id : "opengl";
}

GraphicsApi parseGraphicsApi(std::string_view id, GraphicsApi fallback) {
    for (const ApiRow& row : kApis) {
        if (row.id == id) return row.api;
    }
    if (id == "default") return fallback;  // (a word the setting used to offer; it is not a choice any more)
    return fallback;
}

std::string_view graphicsApiTranslationKey(GraphicsApi api) {
    const ApiRow* row = rowOf(api);
    return row != nullptr ? row->translationKey : "options.graphicsApi.opengl";
}

std::string_view graphicsApiName(GraphicsApi api) {
    const ApiRow* row = rowOf(api);
    return row != nullptr ? row->name : "OpenGL";
}

std::string_view graphicsApiRequirement(GraphicsApi api) {
    const ApiRow* row = rowOf(api);
    return row != nullptr ? row->requirement : std::string_view{};
}

bool graphicsApiFitsPlatform(GraphicsApi api) {
    const ApiRow* row = rowOf(api);
    if (row == nullptr) return false;
#ifdef _WIN32
    return true;
#else
    return !row->windowsOnly;
#endif
}

bool graphicsApiCompiled(GraphicsApi api) { return gfxBackendCompiled(api); }

bool graphicsApiRenders(GraphicsApi api) { return graphicsApiCompiled(api); }


GraphicsApi effectiveGraphicsApi(GraphicsApi requested, std::string* note) {
    if (graphicsApiRenders(requested)) {
        if (note != nullptr) note->clear();
        return requested;
    }
    if (note != nullptr) {
        *note = "this build has no " + std::string(graphicsApiId(requested)) + " renderer: drawing with opengl";
    }
    return GraphicsApi::OpenGL;
}

std::string graphicsApiTooltip(GraphicsApi api) {
    std::string text = "Which graphics API to use for rendering. Takes effect the next time the game starts.";
    const ApiRow* row = rowOf(api);
    if (row == nullptr) return text;
    if (!graphicsApiCompiled(api)) {
        text += "\n\nThis build has no " + std::string(graphicsApiId(api)) + " renderer, so the game draws with OpenGL (your choice is remembered).";
    } else {
        text += std::string(row->tooltip) + "\n\nNeeds " + std::string(row->requirement) + ".";
    }
    return text;
}

std::vector<GraphicsApi> graphicsApiChoices() {
    std::vector<GraphicsApi> choices;
    for (const ApiRow& row : kApis) {
        if (graphicsApiFitsPlatform(row.api)) choices.push_back(row.api);
    }
    return choices;
}

}  // namespace falcon
