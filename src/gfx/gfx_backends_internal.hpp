#pragma once

// The registration entry points of the backends this build links, which gfx/gfx_backend.cpp calls once at start-up (registerBuiltInGfxBackends).
// Each backend file defines its own; the #ifdefs are the build's, not an API's.

namespace falcon {

void registerOpenGlBackends();
void registerSoftwareBackend();
#ifdef FALCON_HAS_VULKAN
void registerVulkanBackend();
#endif
#ifdef FALCON_HAS_D3D11
void registerD3D11Backend();
#endif
#ifdef FALCON_HAS_D3D9
void registerD3D9Backend();
#endif
#ifdef FALCON_HAS_D3D12
void registerD3D12Backend();
#endif

}  // namespace falcon
