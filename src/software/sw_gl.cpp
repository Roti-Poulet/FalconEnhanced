#include "sw_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace falcon::software {
namespace {

using namespace falcon::gl;

constexpr const char* kUniformNames[kUniformCount] = {
    "uProjection", "uView", "uViewProj", "uProj", "uTexture", "uCutoff", "uSky", "uInput", "uInSize", "uBlurDir", "uRadius", "uSkin", "uLight", "uTint", "uHurt",
    "uFogColor", "uFogRange", "uEnvFog", "uOffset", "uCell", "uHoleOrigin", "uHoleRadius2", "uTex", "uLightmap", "uInstanced", "uFade", "uAlphaCut", "uGamma",
    "uHeldLight", "uHeldOrigin", "uHeldOn", "uEndSky", "uEndPortal", "uEndTime", "uEndPortalLayer", "uEndGatewayLayer", "uForward", "uRight", "uUp", "uTan",
    "uHorizon", "uZenith", "uSunDir", "uAngle", "uStars", "uGlow", "uMoon", "uCelestial", "uPicture", "uPictures", "uFullbright"};

struct Shader {
    GLenum type = 0;
    std::string source, log;
    Program program = Program::None;
};
struct ProgramObject {
    Program program = Program::None;
    bool alphaTest = true, lightLut = false;
    std::vector<GLuint> attached;
    std::array<UniformValue, kUniformCount> u{};
    std::string log;
};
struct Attribute {
    bool enabled = false;
    int size = 4;
    GLenum type = FLOAT;
    bool normalized = false;
    int stride = 0;
    std::size_t offset = 0;
    GLuint buffer = 0;
};
struct VertexArray {
    std::array<Attribute, 8> attribs{};
    GLuint elements = 0;
};
struct Framebuffer {
    GLuint color = 0, depth = 0;
};

// Objects by name: name 0 is never handed out; a deleted name's slot stays empty.
template <class T>
struct Names {
    std::vector<std::unique_ptr<T>> all = std::vector<std::unique_ptr<T>>(1);
    GLuint make() {
        all.push_back(std::make_unique<T>());
        return static_cast<GLuint>(all.size() - 1);
    }
    T* get(GLuint id) { return id < all.size() ? all[id].get() : nullptr; }
    void erase(GLuint id) {
        if (id != 0 && id < all.size()) all[id].reset();
    }
    void gen(GLsizei n, GLuint* out) {
        for (GLsizei i = 0; i < n; ++i) out[i] = make();
    }
};

struct State {
    Names<std::vector<std::uint8_t>> buffers;
    Names<Texture> textures;
    Names<VertexArray> vaos;
    Names<Shader> shaders;
    Names<ProgramObject> programs;
    Names<Framebuffer> framebuffers;
    VertexArray defaultVao;
    GLuint vao = 0, program = 0, drawFbo = 0, readFbo = 0;
    GLuint arrayBuffer = 0, copyRead = 0, copyWrite = 0;
    int unit = 0;
    std::array<std::array<GLuint, 4>, 16> bound{};  // [unit][2D, array, 3D, cube]
    bool depthTest = false, cull = false, blend = false, scissorTest = false, depthWrite = true;
    GLenum depthFunc = LESS, cullFace = BACK, frontFace = CCW;
    GLenum srcRgb = ONE, dstRgb = ZERO, srcA = ONE, dstA = ZERO;
    float depthNear = 0, depthFar = 1;
    int viewport[4] = {0, 0, 0, 0}, scissor[4] = {0, 0, 0, 0};
    float clearColor[4] = {0, 0, 0, 0};
    int unpack = 4, pack = 4;
    // The window's own picture. The game talks in window pixels; it is drawn `scale` times smaller and stretched when shown.
    Level color, depth;
    int windowWidth = 0, windowHeight = 0, scale = 1;
};
std::unique_ptr<State> g;

VertexArray& vertexArray() {
    VertexArray* v = g->vaos.get(g->vao);
    return v != nullptr ? *v : g->defaultVao;
}
int targetSlot(GLenum target) {
    if (target == TEXTURE_2D_ARRAY) return 1;
    if (target == TEXTURE_3D) return 2;
    if (target == TEXTURE_CUBE_MAP || (target >= TEXTURE_CUBE_MAP_POSITIVE_X && target < TEXTURE_CUBE_MAP_POSITIVE_X + 6)) return 3;
    return 0;
}
Texture* boundTexture(GLenum target) { return g->textures.get(g->bound[static_cast<std::size_t>(g->unit)][static_cast<std::size_t>(targetSlot(target))]); }
GLuint* bufferBinding(GLenum target) {
    switch (target) {
        case ARRAY_BUFFER: return &g->arrayBuffer;
        case ELEMENT_ARRAY_BUFFER: return &vertexArray().elements;
        case COPY_READ_BUFFER: return &g->copyRead;
        case COPY_WRITE_BUFFER: return &g->copyWrite;
        default: return nullptr;
    }
}
std::vector<std::uint8_t>* boundBuffer(GLenum target) {
    const GLuint* b = bufferBinding(target);
    return b != nullptr ? g->buffers.get(*b) : nullptr;
}

// The level a framebuffer draws into (0: the window's).
Level* attachment(GLuint fbo, bool depth) {
    if (fbo == 0) return depth ? &g->depth : &g->color;
    const Framebuffer* f = g->framebuffers.get(fbo);
    Texture* t = f != nullptr ? g->textures.get(depth ? f->depth : f->color) : nullptr;
    return t != nullptr && !t->levels.empty() ? &t->levels[0] : nullptr;
}
int scaleOf(GLuint fbo) { return fbo == 0 ? g->scale : 1; }

void retarget() {
    Level* c = attachment(g->drawFbo, false);
    Level* d = attachment(g->drawFbo, true);
    Target t;
    if (c != nullptr && !c->color.empty()) {
        t = {c->color.data(), nullptr, c->width, c->height};
        if (d != nullptr && !d->z.empty() && d->width == c->width && d->height == c->height) t.depth = d->z.data();
    } else if (d != nullptr && !d->z.empty()) {
        t = {nullptr, d->z.data(), d->width, d->height};
    }
    setTarget(t);
}

// The rectangle drawing is limited to, in the target's own pixels.
void clipRect(int out[4], bool withViewport) {
    const Level* c = attachment(g->drawFbo, false);
    if (c == nullptr || c->color.empty()) c = attachment(g->drawFbo, true);
    out[0] = out[1] = 0;
    out[2] = c != nullptr ? c->width : 0;
    out[3] = c != nullptr ? c->height : 0;
    const int s = scaleOf(g->drawFbo);
    const auto limit = [&](const int r[4]) {
        out[0] = std::max(out[0], r[0] / s);
        out[1] = std::max(out[1], r[1] / s);
        out[2] = std::min(out[2], (r[0] + r[2] + s - 1) / s);
        out[3] = std::min(out[3], (r[1] + r[3] + s - 1) / s);
    };
    if (withViewport) limit(g->viewport);
    if (g->scissorTest) limit(g->scissor);
}

// ---- state -----------------------------------------------------------------------------------------------------------------
void APIENTRY Clear_(GLbitfield mask) {
    flush();
    retarget();
    int r[4];
    clipRect(r, false);
    const auto clear = [&](auto& pixels, int width, auto value) {
        for (int y = r[1]; y < r[3]; ++y) {
            if (r[2] > r[0]) std::fill_n(pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + r[0], r[2] - r[0], value);
        }
    };
    if (Level* c = attachment(g->drawFbo, false); (mask & COLOR_BUFFER_BIT) != 0 && c != nullptr && !c->color.empty()) {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(std::clamp(g->clearColor[i], 0.0f, 1.0f) * 255.0f + 0.5f) << (8 * i);
        clear(c->color, c->width, v);
    }
    if (Level* d = attachment(g->drawFbo, true); (mask & DEPTH_BUFFER_BIT) != 0 && d != nullptr && !d->z.empty() && g->depthWrite) clear(d->z, d->width, 1.0f);
}
void APIENTRY ClearColor_(GLfloat r, GLfloat gr, GLfloat b, GLfloat a) { g->clearColor[0] = r, g->clearColor[1] = gr, g->clearColor[2] = b, g->clearColor[3] = a; }
void APIENTRY Viewport_(GLint x, GLint y, GLsizei w, GLsizei h) { g->viewport[0] = x, g->viewport[1] = y, g->viewport[2] = w, g->viewport[3] = h; }
void APIENTRY Scissor_(GLint x, GLint y, GLsizei w, GLsizei h) { g->scissor[0] = x, g->scissor[1] = y, g->scissor[2] = w, g->scissor[3] = h; }
void setCap(GLenum cap, bool on) {
    if (cap == DEPTH_TEST) g->depthTest = on;
    else if (cap == CULL_FACE) g->cull = on;
    else if (cap == BLEND) g->blend = on;
    else if (cap == SCISSOR_TEST) g->scissorTest = on;
}
void APIENTRY Enable_(GLenum cap) { setCap(cap, true); }
void APIENTRY Disable_(GLenum cap) { setCap(cap, false); }
void APIENTRY Enablei_(GLenum cap, GLuint i) { if (i == 0) setCap(cap, true); }
void APIENTRY Disablei_(GLenum cap, GLuint i) { if (i == 0) setCap(cap, false); }
void APIENTRY BlendFuncSeparate_(GLenum a, GLenum b, GLenum c, GLenum d) { g->srcRgb = a, g->dstRgb = b, g->srcA = c, g->dstA = d; }
void APIENTRY DepthFunc_(GLenum f) { g->depthFunc = f; }
void APIENTRY DepthMask_(GLboolean m) { g->depthWrite = m != 0; }
void APIENTRY DepthRange_(double n, double f) { g->depthNear = static_cast<float>(n), g->depthFar = static_cast<float>(f); }
void APIENTRY CullFace_(GLenum f) { g->cullFace = f; }
void APIENTRY FrontFace_(GLenum f) { g->frontFace = f; }
void APIENTRY PixelStorei_(GLenum name, GLint v) {
    if (name == UNPACK_ALIGNMENT) g->unpack = v;
    else if (name == PACK_ALIGNMENT) g->pack = v;
}
void APIENTRY ReadPixels_(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* out) {
    flush();
    const Level* c = attachment(g->readFbo, false);
    if (c == nullptr || c->color.empty() || type != UNSIGNED_BYTE || out == nullptr) return;
    const int channels = format == RGBA ? 4 : (format == RED ? 1 : (format == 0x1907 /* RGB */ ? 3 : 0));
    if (channels == 0) return;
    const int s = scaleOf(g->readFbo), align = std::max(g->pack, 1);
    const std::size_t stride = static_cast<std::size_t>((w * channels + align - 1) / align * align);
    for (int j = 0; j < h; ++j) {
        auto* row = static_cast<std::uint8_t*>(out) + stride * static_cast<std::size_t>(j);
        for (int i = 0; i < w; ++i) {
            const int sx = std::clamp((x + i) / s, 0, c->width - 1), sy = std::clamp((y + j) / s, 0, c->height - 1);
            std::memcpy(row + i * channels, &c->color[static_cast<std::size_t>(sy) * static_cast<std::size_t>(c->width) + static_cast<std::size_t>(sx)], static_cast<std::size_t>(channels));
        }
    }
}
const GLubyte* APIENTRY GetString_(GLenum name) {
    const char* s = name == VENDOR ? "Falcon" : (name == RENDERER ? "Falcon software renderer" : "1.0 software");
    return reinterpret_cast<const GLubyte*>(s);
}
GLenum APIENTRY GetError_() { return 0; }

// ---- textures --------------------------------------------------------------------------------------------------------------
void APIENTRY GenTextures_(GLsizei n, GLuint* out) { g->textures.gen(n, out); }
void APIENTRY DeleteTextures_(GLsizei n, const GLuint* ids) {
    flush();  // (queued triangles point at them)
    for (GLsizei i = 0; i < n; ++i) {
        g->textures.erase(ids[i]);
        for (auto& unit : g->bound) {
            for (GLuint& b : unit) b = b == ids[i] ? 0 : b;
        }
    }
    retarget();
}
void APIENTRY BindTexture_(GLenum target, GLuint id) { g->bound[static_cast<std::size_t>(g->unit)][static_cast<std::size_t>(targetSlot(target))] = id; }
void APIENTRY ActiveTexture_(GLenum unit) { g->unit = std::clamp(static_cast<int>(unit - TEXTURE0), 0, 15); }

// Copies client pixels into a level's box.
void upload(Level& l, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    if (data == nullptr || l.color.empty()) return;
    // Float pixels (the light map is uploaded that way) are kept as bytes, like every colour here.
    std::vector<std::uint8_t> bytes;
    if (type == FLOAT && format == RGBA && w > 0 && h > 0 && d > 0) {
        const auto* f = static_cast<const float*>(data);
        bytes.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * static_cast<std::size_t>(d) * 4);
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(std::clamp(f[i], 0.0f, 1.0f) * 255.0f + 0.5f);
        data = bytes.data();
        type = UNSIGNED_BYTE;
    }
    if (type != UNSIGNED_BYTE) return;
    const int channels = format == RGBA ? 4 : (format == RED ? 1 : (format == RG ? 2 : (format == 0x1907 ? 3 : 0)));
    if (channels == 0 || x < 0 || y < 0 || z < 0 || x + w > l.width || y + h > l.height || z + d > l.depth) return;
    const int align = std::max(g->unpack, 1);
    const std::size_t stride = static_cast<std::size_t>((w * channels + align - 1) / align * align);
    const auto* src = static_cast<const std::uint8_t*>(data);
    for (int k = 0; k < d; ++k) {
        for (int j = 0; j < h; ++j) {
            const std::uint8_t* row = src + stride * (static_cast<std::size_t>(k) * static_cast<std::size_t>(h) + static_cast<std::size_t>(j));
            std::uint32_t* out = &l.color[(static_cast<std::size_t>(z + k) * static_cast<std::size_t>(l.height) + static_cast<std::size_t>(y + j)) * static_cast<std::size_t>(l.width) + static_cast<std::size_t>(x)];
            if (channels == 4) {
                std::memcpy(out, row, static_cast<std::size_t>(w) * 4);
                continue;
            }
            for (int i = 0; i < w; ++i) {
                std::uint32_t v = 0xFF000000u;
                for (int c = 0; c < channels; ++c) v |= static_cast<std::uint32_t>(row[i * channels + c]) << (8 * c);
                out[i] = v;
            }
        }
    }
}
void allocate(Texture& t, int level, int w, int h, int d, bool isDepth) {
    if (level < 0 || level > 15) return;
    if (static_cast<int>(t.levels.size()) <= level) t.levels.resize(static_cast<std::size_t>(level) + 1);
    Level& l = t.levels[static_cast<std::size_t>(level)];
    const std::size_t n = static_cast<std::size_t>(std::max(w, 0)) * static_cast<std::size_t>(std::max(h, 0)) * static_cast<std::size_t>(std::max(d, 0));
    if (l.width != w || l.height != h || l.depth != d) {
        l = Level{};
        l.width = w, l.height = h, l.depth = d;
    }
    if (isDepth) l.z.resize(n, 1.0f);
    else l.color.resize(n, 0u);
}
void APIENTRY TexImage2D_(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint, GLenum format, GLenum type, const void* data) {
    flush();
    Texture* t = boundTexture(target);
    if (t == nullptr) return;
    const bool cube = targetSlot(target) == 3;
    const bool isDepth = internal == 0x88F0 || internal == 0x81A6 || internal == 0x1902 || format == 0x84F9 || format == 0x1902;
    allocate(*t, level, w, h, cube ? 6 : 1, isDepth);
    if (static_cast<int>(t->levels.size()) > level) upload(t->levels[static_cast<std::size_t>(level)], 0, 0, cube ? static_cast<int>(target - TEXTURE_CUBE_MAP_POSITIVE_X) : 0, w, h, 1, format, type, data);
    retarget();
}
void APIENTRY TexSubImage2D_(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* data) {
    flush();
    Texture* t = boundTexture(target);
    if (t == nullptr || level < 0 || level >= static_cast<int>(t->levels.size())) return;
    const int face = targetSlot(target) == 3 ? static_cast<int>(target - TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
    upload(t->levels[static_cast<std::size_t>(level)], x, y, face, w, h, 1, format, type, data);
}
void APIENTRY TexImage3D_(GLenum target, GLint level, GLint, GLsizei w, GLsizei h, GLsizei d, GLint, GLenum format, GLenum type, const void* data) {
    flush();
    Texture* t = boundTexture(target);
    if (t == nullptr) return;
    allocate(*t, level, w, h, d, false);
    if (static_cast<int>(t->levels.size()) > level) upload(t->levels[static_cast<std::size_t>(level)], 0, 0, 0, w, h, d, format, type, data);
}
void APIENTRY TexSubImage3D_(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, const void* data) {
    flush();
    Texture* t = boundTexture(target);
    if (t == nullptr || level < 0 || level >= static_cast<int>(t->levels.size())) return;
    upload(t->levels[static_cast<std::size_t>(level)], x, y, z, w, h, d, format, type, data);
}
void APIENTRY TexParameteri_(GLenum target, GLenum name, GLint value) {
    flush();
    Texture* t = boundTexture(target);
    if (t == nullptr) return;
    const auto v = static_cast<GLenum>(value);
    if (name == TEXTURE_MIN_FILTER) t->minFilter = v;
    else if (name == TEXTURE_MAG_FILTER) t->magFilter = v;
    else if (name == TEXTURE_WRAP_S) t->wrapS = v;
    else if (name == TEXTURE_WRAP_T) t->wrapT = v;
    else if (name == TEXTURE_MAX_LEVEL) t->maxLevel = value;
}
void APIENTRY GenerateMipmap_(GLenum target) {
    flush();
    Texture* t = boundTexture(target);
    if (t == nullptr || t->levels.empty()) return;
    const bool volume = targetSlot(target) == 2;
    for (int level = 1; level <= std::min(t->maxLevel, 15); ++level) {
        const Level& up = t->levels[static_cast<std::size_t>(level - 1)];
        if (up.color.empty() || (up.width <= 1 && up.height <= 1) || volume) break;
        const int w = std::max(up.width / 2, 1), h = std::max(up.height / 2, 1);
        allocate(*t, level, w, h, up.depth, false);  // (may move the levels: take them again)
        const Level& from = t->levels[static_cast<std::size_t>(level - 1)];
        Level& to = t->levels[static_cast<std::size_t>(level)];
        for (int z = 0; z < to.depth; ++z) {
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    unsigned sum[4] = {};
                    for (int k = 0; k < 4; ++k) {
                        const int sx = std::min(x * 2 + (k & 1), from.width - 1), sy = std::min(y * 2 + (k >> 1), from.height - 1);
                        const std::uint32_t c = from.color[static_cast<std::size_t>((z * from.height + sy) * from.width + sx)];
                        for (int i = 0; i < 4; ++i) sum[i] += (c >> (8 * i)) & 255u;
                    }
                    std::uint32_t v = 0;
                    for (int i = 0; i < 4; ++i) v |= ((sum[i] + 2) / 4) << (8 * i);
                    to.color[static_cast<std::size_t>((z * h + y) * w + x)] = v;
                }
            }
        }
    }
}

// ---- buffers and vertex arrays ---------------------------------------------------------------------------------------------
void APIENTRY GenBuffers_(GLsizei n, GLuint* out) { g->buffers.gen(n, out); }
void APIENTRY DeleteBuffers_(GLsizei n, const GLuint* ids) {
    for (GLsizei i = 0; i < n; ++i) g->buffers.erase(ids[i]);
}
void APIENTRY BindBuffer_(GLenum target, GLuint id) {
    if (GLuint* b = bufferBinding(target)) *b = id;
}
void APIENTRY BufferData_(GLenum target, GLsizeiptr size, const void* data, GLenum) {
    auto* b = boundBuffer(target);
    if (b == nullptr || size < 0) return;
    if (data != nullptr) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        std::vector<std::uint8_t>(p, p + size).swap(*b);
    } else {
        std::vector<std::uint8_t>(static_cast<std::size_t>(size)).swap(*b);  // (swap: a shrunk buffer gives its memory back)
    }
}
void APIENTRY BufferSubData_(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    auto* b = boundBuffer(target);
    if (b == nullptr || data == nullptr || offset < 0 || size <= 0 || static_cast<std::size_t>(offset + size) > b->size()) return;
    std::memcpy(b->data() + offset, data, static_cast<std::size_t>(size));
}
void APIENTRY CopyBufferSubData_(GLenum from, GLenum to, GLintptr src, GLintptr dst, GLsizeiptr size) {
    auto* a = boundBuffer(from);
    auto* b = boundBuffer(to);
    if (a == nullptr || b == nullptr || src < 0 || dst < 0 || size <= 0 || static_cast<std::size_t>(src + size) > a->size() || static_cast<std::size_t>(dst + size) > b->size()) return;
    std::memmove(b->data() + dst, a->data() + src, static_cast<std::size_t>(size));
}
void APIENTRY BindBufferBase_(GLenum, GLuint, GLuint) {}
void APIENTRY GenVertexArrays_(GLsizei n, GLuint* out) { g->vaos.gen(n, out); }
void APIENTRY DeleteVertexArrays_(GLsizei n, const GLuint* ids) {
    for (GLsizei i = 0; i < n; ++i) {
        g->vaos.erase(ids[i]);
        if (g->vao == ids[i]) g->vao = 0;
    }
}
void APIENTRY BindVertexArray_(GLuint id) { g->vao = id; }
void APIENTRY EnableVertexAttribArray_(GLuint i) { if (i < 8) vertexArray().attribs[i].enabled = true; }
void APIENTRY DisableVertexAttribArray_(GLuint i) { if (i < 8) vertexArray().attribs[i].enabled = false; }
void APIENTRY VertexAttribPointer_(GLuint i, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* offset) {
    if (i >= 8) return;
    Attribute& a = vertexArray().attribs[i];
    a.size = size, a.type = type, a.normalized = normalized != 0, a.stride = stride;
    a.offset = reinterpret_cast<std::uintptr_t>(offset);
    a.buffer = g->arrayBuffer;
}

// ---- the vertex shaders and the draws --------------------------------------------------------------------------------------
struct Stream {
    const std::uint8_t* data = nullptr;
    std::size_t bytes = 0, offset = 0, stride = 0, one = 0;
    int size = 0;
    GLenum type = FLOAT;
    bool normalized = false;
};
void fetch(const Stream& s, std::size_t index, float out[4]) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    const std::size_t at = s.offset + index * s.stride;
    if (s.data == nullptr || at + static_cast<std::size_t>(s.size) * s.one > s.bytes) return;
    const std::uint8_t* p = s.data + at;
    for (int i = 0; i < s.size && i < 4; ++i, p += s.one) {
        if (s.type == FLOAT) std::memcpy(&out[i], p, 4);
        else if (s.type == UNSIGNED_BYTE) out[i] = static_cast<float>(*p) * (s.normalized ? 1.0f / 255.0f : 1.0f);
        else if (s.type == SHORT) {
            std::int16_t v;
            std::memcpy(&v, p, 2);
            out[i] = static_cast<float>(v) * (s.normalized ? 1.0f / 32767.0f : 1.0f);
        } else if (s.type == UNSIGNED_SHORT) {
            std::uint16_t v;
            std::memcpy(&v, p, 2);
            out[i] = static_cast<float>(v) * (s.normalized ? 1.0f / 65535.0f : 1.0f);
        }
    }
}

void mul(const float* m, const float in[4], float out[4]) {
    for (int r = 0; r < 4; ++r) out[r] = m[r] * in[0] + m[4 + r] * in[1] + m[8 + r] * in[2] + m[12 + r] * in[3];
}
float length3(float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); }

void vertexShader(Program program, const std::array<UniformValue, kUniformCount>& uni, const std::array<Stream, 4>& in, std::size_t index, Vertex& out) {
    float a[4][4];
    for (int i = 0; i < 4; ++i) fetch(in[static_cast<std::size_t>(i)], index, a[i]);
    const auto position = [&](Uniform matrix, float x, float y, float z) {
        const float p[4] = {x, y, z, 1.0f};
        mul(uni[matrix].f, p, out.pos);
    };
    float* v = out.v;
    switch (program) {
        case Program::Gui:
            position(uProjection, a[0][0], a[0][1], 0.0f);
            v[0] = a[1][0], v[1] = a[1][1];
            std::copy_n(a[2], 4, v + 2);
            break;
        case Program::Panorama: {
            const float p[4] = {a[0][0], a[0][1], a[0][2], 1.0f};
            float eye[4];
            mul(uni[uView].f, p, eye);
            mul(uni[uProjection].f, eye, out.pos);
            std::copy_n(a[0], 3, v);
            break;
        }
        case Program::Blur:
        case Program::Sky: {
            const float x = static_cast<float>((index << 1) & 2), y = static_cast<float>(index & 2);
            const bool sky = program == Program::Sky;
            out.pos[0] = x * 2 - 1, out.pos[1] = y * 2 - 1, out.pos[2] = sky ? 1.0f : 0.0f, out.pos[3] = 1.0f;
            v[0] = sky ? out.pos[0] : x, v[1] = sky ? out.pos[1] : y;
            break;
        }
        case Program::Arm:
        case Program::Entity:
            position(uProj, a[0][0], a[0][1], a[0][2]);
            v[0] = a[1][0], v[1] = a[1][1], v[2] = a[2][0], v[3] = length3(a[0][0], a[0][1], a[0][2]);
            break;
        case Program::Lines:
            position(uViewProj, a[0][0], a[0][1], a[0][2]);
            std::copy_n(a[1], 4, v);
            break;
        case Program::Cracks:
            position(uViewProj, a[0][0], a[0][1], a[0][2]);
            v[0] = a[1][0], v[1] = a[1][1];
            break;
        case Program::Sprite:
            position(uViewProj, a[0][0], a[0][1], a[0][2]);
            v[0] = a[1][0], v[1] = a[1][1];
            std::copy_n(a[2], 4, v + 2);
            v[6] = length3(a[0][0], a[0][1], a[0][2]);
            out.flat[0] = a[3][0], out.flat[1] = a[3][1];
            break;
        case Program::Lod: {
            const float cell = uni[uCell].f[0];
            const float bx = a[0][0] * cell, by = a[0][1], bz = a[0][2] * cell;
            const float x = bx + uni[uOffset].f[0], y = by + uni[uOffset].f[1], z = bz + uni[uOffset].f[2];
            const float dist = length3(x, y, z);
            const int bits = static_cast<int>(a[1][3] * 255.0f + 0.5f);
            const int face = bits & 7, corner = (bits >> 3) & 3;
            const float grow = std::min(0.04f, 0.005f + 0.00002f * dist);
            const float alongX = corner >= 2 ? 1.0f : -1.0f, alongZ = (corner == 1 || corner == 2) ? 1.0f : -1.0f;
            const float down = (corner == 0 || corner == 3) ? -1.0f : 0.0f;
            float gx = 0, gy = 0, gz = 0;
            if (face == 0) gx = alongX * grow, gz = alongZ * grow;
            else if (face < 3) gx = alongX * grow, gy = down * grow;
            else gy = down * grow, gz = alongX * grow;
            position(uViewProj, x + gx, y + gy, z + gz);
            const float ao = (face != 0 && (corner == 0 || corner == 3)) ? 0.82f : 1.0f;
            v[0] = a[1][0] * ao, v[1] = a[1][1] * ao, v[2] = a[1][2] * ao;
            v[3] = dist;
            v[4] = face == 0 ? bx : (face < 3 ? bx : bz);
            v[5] = face == 0 ? bz : -by;
            v[6] = x, v[7] = z;
            v[8] = x, v[9] = y, v[10] = z;
            out.flat[0] = a[0][3], out.flat[1] = static_cast<float>((bits >> 5) & 1);
            break;
        }
        case Program::World: {
            const float* offset = uni[uOffset].f;
            const float x = a[0][0] / 1024.0f + offset[0], y = a[0][1] / 1024.0f + offset[1], z = a[0][2] / 1024.0f + offset[2];
            position(uViewProj, x, y, z);
            v[0] = a[1][0] / 1024.0f, v[1] = a[1][1] / 1024.0f;
            v[2] = a[2][0] * a[2][3], v[3] = a[2][1] * a[2][3], v[4] = a[2][2] * a[2][3];
            v[5] = a[3][0], v[6] = a[3][1];
            v[7] = x, v[8] = y, v[9] = z;
            v[10] = length3(x, y, z);
            v[11] = uni[uFade].f[0];
            v[12] = (out.pos[0] + out.pos[3]) * 0.5f, v[13] = (out.pos[1] + out.pos[3]) * 0.5f, v[14] = out.pos[2], v[15] = out.pos[3];
            out.flat[0] = a[0][3];
            out.flat[1] = std::floor(a[3][2] * 255.0f + 0.5f);
            out.flat[2] = uni[uAlphaCut].f[0];
            break;
        }
        case Program::None: break;
    }
}

// A draw call is cut into chunks of primitives that are turned into triangles at the same time (vertex shading, clipping, set-up), each into a
// buffer of its own; the buffers are queued in order, so the drawing order is the same as with one thread.
struct DrawJob {
    Program program;
    const std::array<UniformValue, kUniformCount>* uniforms;
    std::array<Stream, 4> in;
    const std::uint32_t* indices;
    GLint first;
    GLenum mode;
    int count;  // indices (or vertices)
    int chunk;  // indices per chunk: a multiple of 6 (two triangles: a quad keeps its two shared corners in one chunk)
    float viewport[4];
    int cull;
    bool frontCcw;
    std::vector<TriBuffer*> buffers;
};

void drawChunk(void* context, int n) {
    DrawJob& job = *static_cast<DrawJob*>(context);
    TriBuffer& out = *job.buffers[static_cast<std::size_t>(n)];
    const int begin = n * job.chunk, end = std::min(job.count, begin + job.chunk);
    // Indexed quads share two corners between their triangles: a small cache avoids shading them twice.
    struct Cached {
        std::size_t index = static_cast<std::size_t>(-1);
        Vertex v;
    };
    std::array<Cached, 8> cache;
    const auto indexOf = [&](int i) { return job.indices != nullptr ? static_cast<std::size_t>(job.indices[i]) : static_cast<std::size_t>(job.first + i); };
    const auto vertex = [&](int i) -> const Vertex& {
        const std::size_t index = indexOf(i);
        Cached& c = cache[index & 7];
        if (c.index != index) {
            c.index = index;
            c.v = Vertex{};
            vertexShader(job.program, *job.uniforms, job.in, index, c.v);
        }
        return c.v;
    };
    if (job.mode == LINES) {
        for (int i = begin; i + 1 < end; i += 2) {
            const Vertex a = vertex(i), b = vertex(i + 1);
            addLine(out, a, b, job.viewport);
        }
    } else {
        const int cull = job.cull == 2 ? 1 : job.cull;
        const bool frontCcw = job.cull == 2 ? !job.frontCcw : job.frontCcw;
        for (int i = begin; i + 2 < end; i += 3) {
            // The three corners are used where they sit in the cache. Two of them may share a slot (indices 8 apart): then the first was
            // overwritten, and that triangle is done from copies.
            const Vertex* a = &vertex(i);
            const Vertex* b = &vertex(i + 1);
            const Vertex* c = &vertex(i + 2);
            if (cache[indexOf(i) & 7].index == indexOf(i) && cache[indexOf(i + 1) & 7].index == indexOf(i + 1)) {
                addTriangle(out, *a, *b, *c, job.viewport, cull, frontCcw);
                continue;
            }
            Vertex ca, cb, cc;
            vertexShader(job.program, *job.uniforms, job.in, indexOf(i), ca);
            vertexShader(job.program, *job.uniforms, job.in, indexOf(i + 1), cb);
            vertexShader(job.program, *job.uniforms, job.in, indexOf(i + 2), cc);
            addTriangle(out, ca, cb, cc, job.viewport, cull, frontCcw);
        }
    }
}

void draw(GLenum mode, GLsizei count, GLint first, const std::uint32_t* indices) {
    ProgramObject* p = g->programs.get(g->program);
    if (p == nullptr || p->program == Program::None || count <= 0 || (mode != LINES && mode != TRIANGLES)) return;
    DrawState s;
    s.program = p->program;
    for (int i = 0; i < kUniformCount; ++i) {
        std::copy_n(p->u[static_cast<std::size_t>(i)].f, 4, s.u[static_cast<std::size_t>(i)].f);
        s.u[static_cast<std::size_t>(i)].i = p->u[static_cast<std::size_t>(i)].i;
    }
    s.alphaTest = p->alphaTest;
    s.lightLut = p->lightLut;
    static constexpr struct { Uniform name; int slot; } kSamplers[] = {{uTexture, 0}, {uSky, 3}, {uInput, 0}, {uSkin, 0}, {uTex, 0}, {uLightmap, 0}, {uHeldLight, 2},
                                                                       {uEndSky, 0}, {uEndPortal, 0}, {uCelestial, 0}, {uPicture, 0}, {uPictures, 1}};
    for (const auto& sampler : kSamplers) {
        int slot = sampler.slot;
        if (sampler.name == uTex && (s.program == Program::World || s.program == Program::Lod)) slot = 1;  // (the block pictures are an array)
        const int unit = std::clamp(s.u[sampler.name].i, 0, 15);
        s.sampler[sampler.name] = g->textures.get(g->bound[static_cast<std::size_t>(unit)][static_cast<std::size_t>(slot)]);
    }
    s.blend = g->blend;
    s.depthTest = g->depthTest;
    s.depthWrite = g->depthWrite;
    s.depthFunc = g->depthFunc;
    s.srcRgb = g->srcRgb, s.dstRgb = g->dstRgb, s.srcA = g->srcA, s.dstA = g->dstA;
    s.depthNear = g->depthNear, s.depthFar = g->depthFar;
    clipRect(s.clip, true);
    addState(s);

    DrawJob job;
    job.program = p->program;
    job.uniforms = &p->u;
    job.indices = indices;
    job.first = first;
    job.mode = mode;
    job.count = count;
    const VertexArray& vao = vertexArray();
    for (std::size_t i = 0; i < job.in.size(); ++i) {
        const Attribute& a = vao.attribs[i];
        const std::vector<std::uint8_t>* b = a.enabled ? g->buffers.get(a.buffer) : nullptr;
        if (b == nullptr) continue;
        const std::size_t one = a.type == FLOAT ? 4 : (a.type == UNSIGNED_BYTE ? 1 : 2);
        job.in[i] = {b->data(), b->size(), a.offset, a.stride != 0 ? static_cast<std::size_t>(a.stride) : one * static_cast<std::size_t>(a.size), one, a.size, a.type, a.normalized};
    }
    const float scale = static_cast<float>(scaleOf(g->drawFbo));
    for (int i = 0; i < 4; ++i) job.viewport[i] = g->viewport[i] / scale;
    job.cull = !g->cull ? 0 : (g->cullFace == BACK ? 1 : 2);
    job.frontCcw = g->frontFace == CCW;

    // Small draws stay on this thread; a big one (a section of the world) is shared with the workers.
    constexpr int kParallelIndices = 6 * 1024, kChunkIndices = 6 * 512;
    job.chunk = threadCount() > 1 && count >= kParallelIndices ? kChunkIndices : (count + 5) / 6 * 6;
    const int chunks = (count + job.chunk - 1) / job.chunk;
    job.buffers.resize(static_cast<std::size_t>(chunks));
    for (TriBuffer*& b : job.buffers) b = acquireBuffer();
    parallelFor(chunks, &drawChunk, &job);
    for (const TriBuffer* b : job.buffers) commitBuffer(b);
}
void APIENTRY DrawArrays_(GLenum mode, GLint first, GLsizei count) { draw(mode, count, first, nullptr); }
void APIENTRY DrawElements_(GLenum mode, GLsizei count, GLenum type, const void* offset) {
    const std::vector<std::uint8_t>* b = g->buffers.get(vertexArray().elements);
    const auto at = reinterpret_cast<std::uintptr_t>(offset);
    if (b == nullptr || type != UNSIGNED_INT || count <= 0 || at % 4 != 0 || at + static_cast<std::size_t>(count) * 4 > b->size()) return;
    draw(mode, count, 0, reinterpret_cast<const std::uint32_t*>(b->data() + at));
}

// ---- shaders and programs --------------------------------------------------------------------------------------------------
GLuint APIENTRY CreateShader_(GLenum type) {
    const GLuint id = g->shaders.make();
    g->shaders.get(id)->type = type;
    return id;
}
void APIENTRY ShaderSource_(GLuint id, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    Shader* s = g->shaders.get(id);
    if (s == nullptr) return;
    s->source.clear();
    for (GLsizei i = 0; i < count; ++i) {
        if (lengths != nullptr && lengths[i] >= 0) s->source.append(strings[i], static_cast<std::size_t>(lengths[i]));
        else s->source.append(strings[i]);
    }
}
void APIENTRY CompileShader_(GLuint id) {
    Shader* s = g->shaders.get(id);
    if (s == nullptr) return;
    static constexpr struct { const char* name; Program program; } kTwins[] = {
        {"gui", Program::Gui}, {"panorama", Program::Panorama}, {"blur", Program::Blur}, {"arm", Program::Arm}, {"entity", Program::Entity}, {"lod", Program::Lod},
        {"world", Program::World}, {"sky", Program::Sky}, {"lines", Program::Lines}, {"cracks", Program::Cracks}, {"sprite", Program::Sprite}};
    const std::string suffix = s->type == VERTEX_SHADER ? ".vert" : ".frag";
    s->program = Program::None;
    for (const auto& twin : kTwins) {
        if (s->source.find("// vk: " + std::string(twin.name) + suffix) != std::string::npos) s->program = twin.program;
    }
    s->log = s->program == Program::None ? "the software renderer has no twin of this shader" : "";
}
void APIENTRY GetShaderiv_(GLuint id, GLenum name, GLint* out) {
    const Shader* s = g->shaders.get(id);
    if (s == nullptr) return;
    if (name == COMPILE_STATUS) *out = s->program != Program::None ? 1 : 0;
    else if (name == INFO_LOG_LENGTH) *out = static_cast<GLint>(s->log.size() + 1);
}
void copyLog(const std::string& log, GLsizei size, GLsizei* length, GLchar* out) {
    if (out == nullptr || size <= 0) return;
    const std::size_t n = std::min(log.size(), static_cast<std::size_t>(size - 1));
    std::memcpy(out, log.data(), n);
    out[n] = '\0';
    if (length != nullptr) *length = static_cast<GLsizei>(n);
}
void APIENTRY GetShaderInfoLog_(GLuint id, GLsizei size, GLsizei* length, GLchar* out) {
    if (const Shader* s = g->shaders.get(id)) copyLog(s->log, size, length, out);
}
void APIENTRY DeleteShader_(GLuint id) { g->shaders.erase(id); }
GLuint APIENTRY CreateProgram_() { return g->programs.make(); }
void APIENTRY BindAttribLocation_(GLuint, GLuint, const GLchar*) {}
void APIENTRY BindFragDataLocation_(GLuint, GLuint, const GLchar*) {}
void APIENTRY AttachShader_(GLuint program, GLuint shader) {
    if (ProgramObject* p = g->programs.get(program)) p->attached.push_back(shader);
}
void APIENTRY LinkProgram_(GLuint id) {
    ProgramObject* p = g->programs.get(id);
    if (p == nullptr) return;
    Program vertex = Program::None, fragment = Program::None;
    for (const GLuint shader : p->attached) {
        const Shader* s = g->shaders.get(shader);
        if (s == nullptr) continue;
        (s->type == VERTEX_SHADER ? vertex : fragment) = s->program;
        if (s->type == FRAGMENT_SHADER) {
            p->alphaTest = s->source.find("#define NO_ALPHA_TEST") == std::string::npos;
            p->lightLut = s->source.find("#define LIGHT_LUT") != std::string::npos;
        }
    }
    p->program = vertex == fragment ? vertex : Program::None;
    p->log = p->program == Program::None ? "a program needs the two halves of one twin" : "";
}
void APIENTRY GetProgramiv_(GLuint id, GLenum name, GLint* out) {
    const ProgramObject* p = g->programs.get(id);
    if (p == nullptr) return;
    if (name == LINK_STATUS) *out = p->program != Program::None ? 1 : 0;
    else if (name == INFO_LOG_LENGTH) *out = static_cast<GLint>(p->log.size() + 1);
}
void APIENTRY GetProgramInfoLog_(GLuint id, GLsizei size, GLsizei* length, GLchar* out) {
    if (const ProgramObject* p = g->programs.get(id)) copyLog(p->log, size, length, out);
}
void APIENTRY DeleteProgram_(GLuint id) { g->programs.erase(id); }
void APIENTRY UseProgram_(GLuint id) { g->program = id; }
GLint APIENTRY GetUniformLocation_(GLuint, const GLchar* name) {
    for (int i = 0; i < kUniformCount; ++i) {
        if (std::strcmp(kUniformNames[i], name) == 0) return i;
    }
    return -1;
}
UniformValue* uniform(GLint at) {
    ProgramObject* p = g->programs.get(g->program);
    return p != nullptr && at >= 0 && at < kUniformCount ? &p->u[static_cast<std::size_t>(at)] : nullptr;
}
void setFloats(GLint at, float x, float y = 0, float z = 0, float w = 0) {
    if (UniformValue* u = uniform(at)) u->f[0] = x, u->f[1] = y, u->f[2] = z, u->f[3] = w;
}
void APIENTRY Uniform1i_(GLint at, GLint v) {
    if (UniformValue* u = uniform(at)) u->i = v, u->f[0] = static_cast<float>(v);
}
void APIENTRY Uniform2i_(GLint at, GLint x, GLint y) { setFloats(at, static_cast<float>(x), static_cast<float>(y)); }
void APIENTRY Uniform1f_(GLint at, GLfloat x) { setFloats(at, x); }
void APIENTRY Uniform2f_(GLint at, GLfloat x, GLfloat y) { setFloats(at, x, y); }
void APIENTRY Uniform3f_(GLint at, GLfloat x, GLfloat y, GLfloat z) { setFloats(at, x, y, z); }
void APIENTRY Uniform4f_(GLint at, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { setFloats(at, x, y, z, w); }
void APIENTRY UniformMatrix4fv_(GLint at, GLsizei count, GLboolean transpose, const GLfloat* m) {
    UniformValue* u = uniform(at);
    if (u == nullptr || count < 1 || m == nullptr) return;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) u->f[c * 4 + r] = transpose != 0 ? m[r * 4 + c] : m[c * 4 + r];
    }
}

// ---- framebuffers and queries ----------------------------------------------------------------------------------------------
void APIENTRY GenFramebuffers_(GLsizei n, GLuint* out) { g->framebuffers.gen(n, out); }
void APIENTRY DeleteFramebuffers_(GLsizei n, const GLuint* ids) {
    flush();
    for (GLsizei i = 0; i < n; ++i) {
        g->framebuffers.erase(ids[i]);
        if (g->drawFbo == ids[i]) g->drawFbo = 0;
        if (g->readFbo == ids[i]) g->readFbo = 0;
    }
    retarget();
}
void APIENTRY BindFramebuffer_(GLenum target, GLuint id) {
    if (target != 0x8CA8) g->drawFbo = id;  // (not GL_READ_FRAMEBUFFER)
    if (target != 0x8CA9) g->readFbo = id;  // (not GL_DRAW_FRAMEBUFFER)
    retarget();
}
void APIENTRY FramebufferTexture2D_(GLenum target, GLenum slot, GLenum, GLuint texture, GLint) {
    flush();
    Framebuffer* f = g->framebuffers.get(target == 0x8CA8 ? g->readFbo : g->drawFbo);
    if (f == nullptr) return;
    if (slot == COLOR_ATTACHMENT0) f->color = texture;
    else if (slot == 0x821A || slot == 0x8D00) f->depth = texture;  // (depth-stencil or depth)
    retarget();
}
void APIENTRY BlitFramebuffer_(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum) {
    flush();
    const int ss = scaleOf(g->readFbo), ds = scaleOf(g->drawFbo);
    for (const bool depth : {false, true}) {
        if ((mask & (depth ? DEPTH_BUFFER_BIT : COLOR_BUFFER_BIT)) == 0) continue;
        const Level* from = attachment(g->readFbo, depth);
        Level* to = attachment(g->drawFbo, depth);
        if (from == nullptr || to == nullptr || from == to || (depth ? from->z.empty() || to->z.empty() : from->color.empty() || to->color.empty())) continue;
        const int x0 = std::max(std::min(dx0, dx1) / ds, 0), x1 = std::min(std::max(dx0, dx1) / ds, to->width);
        const int y0 = std::max(std::min(dy0, dy1) / ds, 0), y1 = std::min(std::max(dy0, dy1) / ds, to->height);
        if (x0 >= x1 || y0 >= y1) continue;
        std::vector<int> columns(static_cast<std::size_t>(x1 - x0));  // (the same source column for every row)
        for (int x = x0; x < x1; ++x) {
            const float tx = ((x + 0.5f) * ds - dx0) / static_cast<float>(dx1 - dx0);
            columns[static_cast<std::size_t>(x - x0)] = std::clamp(static_cast<int>((sx0 + tx * (sx1 - sx0)) / ss), 0, from->width - 1);
        }
        bool straight = true;  // each row is a plain copy of a run of source pixels
        for (int x = 1; x < x1 - x0 && straight; ++x) straight = columns[static_cast<std::size_t>(x)] == columns[static_cast<std::size_t>(x - 1)] + 1;
        for (int y = y0; y < y1; ++y) {
            const float ty = ((y + 0.5f) * ds - dy0) / static_cast<float>(dy1 - dy0);
            const int fy = std::clamp(static_cast<int>((sy0 + ty * (sy1 - sy0)) / ss), 0, from->height - 1);
            const std::size_t a = static_cast<std::size_t>(fy) * static_cast<std::size_t>(from->width), b = static_cast<std::size_t>(y) * static_cast<std::size_t>(to->width);
            if (straight) {
                if (depth) std::memcpy(&to->z[b + static_cast<std::size_t>(x0)], &from->z[a + static_cast<std::size_t>(columns[0])], static_cast<std::size_t>(x1 - x0) * sizeof(float));
                else std::memcpy(&to->color[b + static_cast<std::size_t>(x0)], &from->color[a + static_cast<std::size_t>(columns[0])], static_cast<std::size_t>(x1 - x0) * sizeof(std::uint32_t));
                continue;
            }
            for (int x = x0; x < x1; ++x) {
                const std::size_t fx = static_cast<std::size_t>(columns[static_cast<std::size_t>(x - x0)]);
                if (depth) to->z[b + static_cast<std::size_t>(x)] = from->z[a + fx];
                else to->color[b + static_cast<std::size_t>(x)] = from->color[a + fx];
            }
        }
    }
}
GLenum APIENTRY CheckFramebufferStatus_(GLenum) { return FRAMEBUFFER_COMPLETE; }
void APIENTRY DrawBuffers_(GLsizei, const GLenum*) {}
void APIENTRY GenQueries_(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) out[i] = static_cast<GLuint>(i + 1);
}
void APIENTRY DeleteQueries_(GLsizei, const GLuint*) {}
void APIENTRY BeginQuery_(GLenum, GLuint) {}
void APIENTRY EndQuery_(GLenum) {}
void APIENTRY GetQueryObjectiv_(GLuint, GLenum, GLint* out) { *out = 0; }

}  // namespace

void resizeDefaultTarget(int width, int height) {
    if (width <= 0 || height <= 0 || (width == g->windowWidth && height == g->windowHeight)) return;
    flush();
    g->windowWidth = width;
    g->windowHeight = height;
    const char* env = std::getenv("FALCON_SOFTWARE_SCALE");
    g->scale = std::clamp(env != nullptr ? std::atoi(env) : (width >= 1280 ? 2 : 1), 1, 4);
    const int w = (width + g->scale - 1) / g->scale, h = (height + g->scale - 1) / g->scale;
    g->color = Level{w, h, 1, std::vector<std::uint32_t>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0xFF000000u), {}};
    g->depth = Level{w, h, 1, {}, std::vector<float>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 1.0f)};
    retarget();
}

void presentDefaultTarget(int windowWidth, int windowHeight) {
    flush();
    if (!g->color.color.empty()) presentImage(g->color.color.data(), g->color.width, g->color.height, windowWidth, windowHeight);
}

void installGlFunctions() {
    g = std::make_unique<State>();
#define FALCON_SW_SET(ret, name, args) falcon::gl::name = &name##_;
    FALCON_GL_FUNCTIONS(FALCON_SW_SET)
#undef FALCON_SW_SET
#define FALCON_SW_NONE(ret, name, args) falcon::gl::name = nullptr;
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_SW_NONE)  // (one draw per section, no timers, no fences)
#undef FALCON_SW_NONE
    contextMajor = 3;
    contextMinor = 1;
    startWorkers();
}

void clearGlFunctions() {
    stopWorkers();
    setTarget({});
#define FALCON_SW_NONE(ret, name, args) falcon::gl::name = nullptr;
    FALCON_GL_FUNCTIONS(FALCON_SW_NONE)
#undef FALCON_SW_NONE
    g.reset();
}

}  // namespace falcon::software
