#include "d3d11_state.hpp"

#include <algorithm>
#include <cstring>

namespace falcon::d3d11 {

namespace {

bool isStreamUsage(GLenum usage) { return usage == gl::STREAM_DRAW || usage == 0x88E1 /* STREAM_READ */ || usage == 0x88E2 /* STREAM_COPY */; }

GlBuffer* bound(GLenum target) {
    GLuint* binding = bindingOf(target);
    return binding != nullptr ? bufferPtr(*binding) : nullptr;
}

void releaseStorage(GlBuffer& b) {
    releaseObj(b.buffer);
    b.size = 0;
    b.shadowed = false;
    b.shadow.clear();
}

std::uint32_t allocSize(GLsizeiptr size) {
    if (size <= 0) return 4;
    return static_cast<std::uint32_t>((size + 3) & ~static_cast<GLsizeiptr>(3));
}

bool createBufferObject(GlBuffer& b, GLsizeiptr size) {
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = allocSize(size);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;
    if (FAILED(device()->CreateBuffer(&desc, nullptr, &b.buffer))) {
        b.buffer = nullptr;
        return false;
    }
    b.size = size;
    return true;
}

void updateBufferBytes(GlBuffer& b, GLintptr offset, GLsizeiptr size, const void* data) {
    if (b.buffer == nullptr || data == nullptr || size <= 0) return;
    const std::uint32_t end = static_cast<std::uint32_t>(offset + size);
    if (end > allocSize(b.size)) return;
    D3D11_BOX box = {};
    box.left = static_cast<UINT>(offset);
    box.right = end;
    box.top = 0;
    box.bottom = 1;
    box.front = 0;
    box.back = 1;
    ctx()->UpdateSubresource(b.buffer, 0, &box, data, 0, 0);
}

}  // namespace

GlBuffer* bufferPtr(GLuint id) {
    auto& all = gls().buffers;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

GLuint* bindingOf(GLenum target) {
    GlState& s = gls();
    switch (target) {
        case gl::ARRAY_BUFFER: return &s.arrayBuffer;
        case gl::COPY_READ_BUFFER: return &s.copyReadBuffer;
        case gl::COPY_WRITE_BUFFER: return &s.copyWriteBuffer;
        case gl::DRAW_INDIRECT_BUFFER: return &s.drawIndirectBuffer;
        case gl::ELEMENT_ARRAY_BUFFER: return s.vao != 0 && s.vao < s.vaos.size() ? &s.vaos[s.vao].elementBuffer : nullptr;
        default: return nullptr;
    }
}

void destroyBufferObjects() {
    for (GlBuffer& b : gls().buffers) releaseStorage(b);
}

namespace glemu {

void GenBuffers(GLsizei n, GLuint* ids) {
    auto& all = gls().buffers;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteBuffers(GLsizei n, const GLuint* ids) {
    GlState& s = gls();
    for (GLsizei i = 0; i < n; ++i) {
        GlBuffer* b = bufferPtr(ids[i]);
        if (b == nullptr) continue;
        releaseStorage(*b);
        b->exists = false;
        if (s.arrayBuffer == ids[i]) s.arrayBuffer = 0;
        if (s.copyReadBuffer == ids[i]) s.copyReadBuffer = 0;
        if (s.copyWriteBuffer == ids[i]) s.copyWriteBuffer = 0;
        if (s.drawIndirectBuffer == ids[i]) s.drawIndirectBuffer = 0;
    }
}

void BindBuffer(GLenum target, GLuint id) {
    GLuint* binding = bindingOf(target);
    if (binding == nullptr) return;
    auto& all = gls().buffers;
    if (id != 0 && (id >= all.size() || !all[id].exists)) return;
    *binding = id;
}

void BufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    GlBuffer* b = bound(target);
    if (b == nullptr) return;
    releaseStorage(*b);
    if (!createBufferObject(*b, size)) return;
    b->shadowed = isStreamUsage(usage);
    if (b->shadowed) {
        b->shadow.assign(static_cast<std::size_t>(std::max<GLsizeiptr>(size, 0)), 0);
        if (data != nullptr && size > 0) std::memcpy(b->shadow.data(), data, static_cast<std::size_t>(size));
    }
    if (data != nullptr && size > 0) updateBufferBytes(*b, 0, size, data);
}

void BufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    GlBuffer* b = bound(target);
    if (b == nullptr || data == nullptr || size <= 0) return;
    if (b->shadowed) {
        if (static_cast<std::size_t>(offset + size) > b->shadow.size()) b->shadow.resize(static_cast<std::size_t>(offset + size), 0);
        std::memcpy(b->shadow.data() + offset, data, static_cast<std::size_t>(size));
    }
    updateBufferBytes(*b, offset, size, data);
}

void CopyBufferSubData(GLenum readTarget, GLenum writeTarget, GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size) {
    GlBuffer* src = bound(readTarget);
    GlBuffer* dst = bound(writeTarget);
    if (src == nullptr || dst == nullptr || src->buffer == nullptr || dst->buffer == nullptr || size <= 0) return;
    if (dst->shadowed && src->shadowed) {
        if (static_cast<std::size_t>(writeOffset + size) > dst->shadow.size()) dst->shadow.resize(static_cast<std::size_t>(writeOffset + size), 0);
        const std::size_t from = static_cast<std::size_t>(readOffset);
        if (from < src->shadow.size()) {
            const std::size_t n = std::min(static_cast<std::size_t>(size), src->shadow.size() - from);
            std::memcpy(dst->shadow.data() + writeOffset, src->shadow.data() + from, n);
        }
    }
    D3D11_BOX box = {};
    box.left = static_cast<UINT>(readOffset);
    box.right = static_cast<UINT>(readOffset + size);
    box.top = 0;
    box.bottom = 1;
    box.front = 0;
    box.back = 1;
    ctx()->CopySubresourceRegion(dst->buffer, 0, static_cast<UINT>(writeOffset), 0, 0, src->buffer, 0, &box);
}

void GenVertexArrays(GLsizei n, GLuint* ids) {
    auto& all = gls().vaos;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteVertexArrays(GLsizei n, const GLuint* ids) {
    GlState& s = gls();
    for (GLsizei i = 0; i < n; ++i) {
        if (ids[i] != 0 && ids[i] < s.vaos.size()) s.vaos[ids[i]] = GlVao{};
        if (s.vao == ids[i]) s.vao = 0;
    }
}

void BindVertexArray(GLuint id) {
    GlState& s = gls();
    if (id != 0 && (id >= s.vaos.size() || !s.vaos[id].exists)) return;
    s.vao = id;
}

void EnableVertexAttribArray(GLuint index) {
    GlState& s = gls();
    if (s.vao == 0 || index >= static_cast<GLuint>(kMaxAttribs)) return;
    s.vaos[s.vao].attribs[index].enabled = true;
}

void DisableVertexAttribArray(GLuint index) {
    GlState& s = gls();
    if (s.vao == 0 || index >= static_cast<GLuint>(kMaxAttribs)) return;
    s.vaos[s.vao].attribs[index].enabled = false;
}

void VertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer) {
    GlState& s = gls();
    if (s.vao == 0 || index >= static_cast<GLuint>(kMaxAttribs)) return;
    VertexAttrib& a = s.vaos[s.vao].attribs[index];
    a.size = size;
    a.type = type;
    a.normalized = normalized != 0;
    a.stride = stride;
    a.offset = reinterpret_cast<std::uintptr_t>(pointer);
    a.buffer = s.arrayBuffer;
}

void VertexAttribDivisor(GLuint index, GLuint divisor) {
    GlState& s = gls();
    if (s.vao == 0 || index >= static_cast<GLuint>(kMaxAttribs)) return;
    s.vaos[s.vao].attribs[index].divisor = divisor;
}

}  // namespace glemu

}  // namespace falcon::d3d11
