#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The graphics APIs the game can be told to draw with (Video Settings > Video > Graphics API). There is no "Default": the player picks one.
//
// This enum and the table in graphics_api.cpp are the *only* places that know the list: the setting screen's cycle, the options file, the tooltips and the
// start-up choice all iterate over it. Adding an API is: a value here, a row in the table there, a backend file under gfx/ registered in gfx_device.cpp,
// and (for a translated API) its HLSL in the shader layer.
enum class GraphicsApi : unsigned char {
    OpenGL,      // OpenGL 3.3 core and up (4.5 where the driver has it: multi-draw indirect)
    OpenGL31,    // OpenGL 3.1 core, the lowest the renderers are made to run on (no multi-draw, no depth-only prepass)
    Vulkan,      // Vulkan 1.3 (the existing renderer in src/vulkan/, brought in under the GfxDevice interface)
    Direct3D11,  // Direct3D 11 (Windows): GLSL translated to HLSL 5.0
    Direct3D9,   // Direct3D 9 (Windows, Windows 7 era cards): GLSL translated to HLSL 3.0 / shader model 3.0
    Direct3D12,  // Direct3D 12 (Windows): the Direct3D 11 renderer over a Direct3D 12 device and command queue (D3D11On12)
    Software,    // the CPU (src/software/): what is left when no graphics API works, Windows 2000 and Linux included
};
inline constexpr int kGraphicsApiCount = 7;

// "opengl", "opengl31", "vulkan", "d3d11", "d3d9", "d3d12": how the choice is kept in the options file.
[[nodiscard]] std::string_view graphicsApiId(GraphicsApi api);
// The reverse; `fallback` for anything that is not an id.
[[nodiscard]] GraphicsApi parseGraphicsApi(std::string_view id, GraphicsApi fallback = GraphicsApi::OpenGL);
// The game's translation key of its name ("options.graphicsApi.opengl"), as the setting button shows it.
[[nodiscard]] std::string_view graphicsApiTranslationKey(GraphicsApi api);
// The name to show when a build was made without the language files (the window title bar of a test, a crash report).
[[nodiscard]] std::string_view graphicsApiName(GraphicsApi api);
// The API's own version a device of this kind would have to meet ("OpenGL 3.3 core or newer", "Vulkan 1.3").
[[nodiscard]] std::string_view graphicsApiRequirement(GraphicsApi api);
// Whether this API is a choice on this operating system at all (D3D only on Windows).
[[nodiscard]] bool graphicsApiFitsPlatform(GraphicsApi api);

// Whether this build can actually draw the game with the API (its backend is compiled in).
[[nodiscard]] bool graphicsApiCompiled(GraphicsApi api);
// Whether this build can draw the game with the API. (Whether *this PC* can is found when the window is made: see gfxBackendUsable.)
[[nodiscard]] bool graphicsApiRenders(GraphicsApi api);
// What the game really draws with for a choice: the API itself when it can render, otherwise OpenGL. `note` (may be null) is set to a
// one-line explanation when the two differ, empty otherwise.
[[nodiscard]] GraphicsApi effectiveGraphicsApi(GraphicsApi requested, std::string* note = nullptr);
// The wording of the setting's tooltip for an API, including (for one that cannot render yet) that OpenGL is used instead.
[[nodiscard]] std::string graphicsApiTooltip(GraphicsApi api);
// The choices this OS offers, in the order the setting cycles through them.
[[nodiscard]] std::vector<GraphicsApi> graphicsApiChoices();

}  // namespace falcon
