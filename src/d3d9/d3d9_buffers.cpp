#include "d3d9_state.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace falcon::d3d9 {

namespace {

// The binding a target names. ELEMENT_ARRAY_BUFFER is part of the current vertex array.
GLuint* bindingOf(GLenum target) {
    GlState& s = gls();
    switch (target) {
        case gl::ARRAY_BUFFER: return &s.arrayBuffer;
        case gl::COPY_READ_BUFFER: return &s.copyReadBuffer;
        case gl::COPY_WRITE_BUFFER: return &s.copyWriteBuffer;
        case gl::DRAW_INDIRECT_BUFFER: return &s.drawIndirectBuffer;
        case gl::ELEMENT_ARRAY_BUFFER: return s.vao != 0 ? &s.vaos[s.vao].elementBuffer : nullptr;
        default: return nullptr;
    }
}

GlBuffer* bound(GLenum target) {
    GLuint* binding = bindingOf(target);
    return binding != nullptr ? bufferPtr(*binding) : nullptr;
}

void releaseStorage(GlBuffer& b) {
    if (b.vb != nullptr) b.vb->Release();
    if (b.ib != nullptr) b.ib->Release();
    b.vb = nullptr;
    b.vbSize = 0;
    b.vbDynamic = false;
    b.ib = nullptr;
    b.ibSize = 0;
    std::vector<unsigned char>().swap(b.shadow);  // clear() would keep the memory: every arena grow or compaction left its old copy behind
    b.indexRanges.clear();
    b.streaming = false;
    b.discard = false;
    b.size = 0;
}

bool lockWriteVertex(GlBuffer& b, std::size_t offset, const void* data, std::size_t bytes) {
    if (b.vb == nullptr || bytes == 0 || offset + bytes > static_cast<std::size_t>(b.vbSize)) return false;
    void* p = nullptr;
    const bool whole = offset == 0 && bytes == static_cast<std::size_t>(b.vbSize);
    const DWORD flags = b.vbDynamic && (whole || b.discard) ? D3DLOCK_DISCARD : 0;
    b.discard = false;
    if (FAILED(b.vb->Lock(static_cast<UINT>(offset), static_cast<UINT>(bytes), &p, flags)) || p == nullptr) return false;
    std::memcpy(p, data, bytes);
    b.vb->Unlock();
    return true;
}

bool lockWriteIndex(GlBuffer& b, std::size_t offset, const void* data, std::size_t bytes) {
    if (b.ib == nullptr || bytes == 0 || offset + bytes > static_cast<std::size_t>(b.ibSize)) return false;
    void* p = nullptr;
    if (FAILED(b.ib->Lock(static_cast<UINT>(offset), static_cast<UINT>(bytes), &p, 0)) || p == nullptr) return false;
    std::memcpy(p, data, bytes);
    b.ib->Unlock();
    return true;
}

}  // namespace

GlBuffer* bufferPtr(GLuint id) {
    auto& all = gls().buffers;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

IDirect3DVertexBuffer9* vertexBufferOf(GLuint id) {
    Device& d = device();
    GlBuffer* b = bufferPtr(id);
    if (b == nullptr || b->size <= 0 || !d.active || d.dev == nullptr) return nullptr;
    // (a streaming buffer may be larger than what it holds now)
    if (b->vb != nullptr && (b->streaming ? b->vbSize >= b->size : b->vbSize == b->size)) return b->vb;
    if (b->vb != nullptr) {
        b->vb->Release();
        b->vb = nullptr;
    }
    b->vbSize = 0;
    auto bytes = static_cast<UINT>(std::max<GLsizeiptr>(b->size, 4));
    if (b->streaming) {
        // Room to grow in powers of two, so that a stream whose size changes every frame settles on one buffer.
        UINT capacity = 4096;
        while (capacity < bytes && capacity < 0x40000000u) capacity *= 2;
        bytes = std::max(bytes, capacity);
    }
    HRESULT hr = b->streaming ? E_FAIL : d.dev->CreateVertexBuffer(bytes, 0, 0, D3DPOOL_MANAGED, &b->vb, nullptr);
    if (SUCCEEDED(hr)) {
        b->vbDynamic = false;
    } else {
        // (a very large managed buffer can be refused: fall back to the video-memory pool, made again from the shadow after a device reset)
        hr = d.dev->CreateVertexBuffer(bytes, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &b->vb, nullptr);
        b->vbDynamic = true;
        if (FAILED(hr) || b->vb == nullptr) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::fprintf(stderr, "[d3d9] CreateVertexBuffer(%u) failed (0x%08lX)\n", bytes, static_cast<unsigned long>(hr));
            }
            b->vb = nullptr;
            b->vbDynamic = false;
            return nullptr;
        }
    }
    b->vbSize = static_cast<GLsizeiptr>(bytes);
    b->discard = b->vbDynamic;
    if (!b->shadow.empty()) lockWriteVertex(*b, 0, b->shadow.data(), b->shadow.size());
    return b->vb;
}

IDirect3DIndexBuffer9* indexBufferOf(GLuint id, GLenum indexType) {
    Device& d = device();
    GlBuffer* b = bufferPtr(id);
    if (b == nullptr || b->size <= 0 || !d.active || d.dev == nullptr) return nullptr;
    const D3DFORMAT format = indexType == gl::UNSIGNED_INT ? D3DFMT_INDEX32 : D3DFMT_INDEX16;
    if (b->ib != nullptr && b->ibFormat == format && b->ibSize == b->size) return b->ib;
    if (b->ib != nullptr) {
        b->ib->Release();
        b->ib = nullptr;
    }
    b->ibSize = 0;
    const auto element = indexType == gl::UNSIGNED_INT ? 4u : 2u;
    const UINT raw = static_cast<UINT>(std::max<GLsizeiptr>(b->size, element));
    const UINT bytes = (raw + element - 1) / element * element;
    const HRESULT hr = d.dev->CreateIndexBuffer(bytes, 0, format, D3DPOOL_MANAGED, &b->ib, nullptr);
    if (FAILED(hr) || b->ib == nullptr) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::fprintf(stderr, "[d3d9] CreateIndexBuffer(%u) failed (0x%08lX)\n", bytes, static_cast<unsigned long>(hr));
        }
        b->ib = nullptr;
        return nullptr;
    }
    b->ibFormat = format;
    b->ibSize = b->size;
    if (!b->shadow.empty()) lockWriteIndex(*b, 0, b->shadow.data(), b->shadow.size());
    return b->ib;
}

void releaseBufferObjects() {
    for (GlBuffer& b : gls().buffers) releaseStorage(b);
}

void releaseDynamicBuffers() {
    for (GlBuffer& b : gls().buffers) {
        if (b.vb != nullptr && b.vbDynamic) {
            b.vb->Release();
            b.vb = nullptr;
            b.vbSize = 0;
            b.vbDynamic = false;
        }
    }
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
        for (GlVao& vao : s.vaos) {
            if (vao.elementBuffer == ids[i]) vao.elementBuffer = 0;
            for (VertexAttrib& a : vao.attribs) {
                if (a.buffer == ids[i]) a.buffer = 0;
            }
        }
    }
}

void BindBuffer(GLenum target, GLuint id) {
    GLuint* binding = bindingOf(target);
    if (binding == nullptr) return;
    auto& all = gls().buffers;
    if (id != 0 && (id >= all.size() || !all[id].exists)) return;  // a deleted one
    *binding = id;
}

void BufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    GlBuffer* b = bound(target);
    if (b == nullptr) return;
    // STREAM_DRAW buffers are refilled every frame: the D3D9 vertex buffer is kept (when it is large enough) instead of being released here and created again at
    // the next draw. DYNAMIC_DRAW is not treated so: that is the mesh arena, which is written a part at a time while queued draws read it, and stays managed.
    const bool streaming = usage == 0x88E0 && target != gl::ELEMENT_ARRAY_BUFFER;
    if (streaming && b->streaming && b->ib == nullptr && size > 0) {
        b->indexRanges.clear();
        b->size = size;
    } else {
        releaseStorage(*b);
        b->streaming = streaming;
        b->size = size;
    }
    if (size <= 0) return;
    b->discard = true;
    if (data == nullptr) {
        // DYNAMIC_DRAW vertex buffers (the mesh arena, the LOD buffers) are filled from the front: only reserve, so that the unused room is neither
        // cleared (hundreds of MB at once when the arena grows) nor copied into the D3D9 buffer.
        if (usage == 0x88E8 && target != gl::ELEMENT_ARRAY_BUFFER) b->shadow.reserve(static_cast<std::size_t>(size));
        else b->shadow.assign(static_cast<std::size_t>(size), 0);
        return;
    }
    const auto* bytes = static_cast<const unsigned char*>(data);
    b->shadow.assign(bytes, bytes + size);
    if (b->vb != nullptr && b->vbSize >= size) lockWriteVertex(*b, 0, b->shadow.data(), b->shadow.size());
    else if (b->vb != nullptr) {
        b->vb->Release();  // (too small: a larger one is made at the next draw)
        b->vb = nullptr;
        b->vbSize = 0;
    }
}

void BufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    GlBuffer* b = bound(target);
    if (b == nullptr || data == nullptr || size <= 0 || offset < 0) return;
    if (static_cast<std::size_t>(offset) + static_cast<std::size_t>(size) > b->shadow.size()) {
        b->shadow.resize(static_cast<std::size_t>(offset) + static_cast<std::size_t>(size), 0);
    }
    std::memcpy(b->shadow.data() + offset, data, static_cast<std::size_t>(size));
    b->indexRanges.clear();
    lockWriteVertex(*b, static_cast<std::size_t>(offset), data, static_cast<std::size_t>(size));
    lockWriteIndex(*b, static_cast<std::size_t>(offset), data, static_cast<std::size_t>(size));
}

// The game's buffer-to-buffer copies (the arena's mesh uploads: a staging buffer into the vertex buffer): both sides live in CPU memory here, so a copy is a
// memcpy, and the destination's D3D9 buffers (if any) get the same range; one that has none will be filled from the shadow when first drawn.
void CopyBufferSubData(GLenum readTarget, GLenum writeTarget, GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size) {
    GlBuffer* src = bound(readTarget);
    GlBuffer* dst = bound(writeTarget);
    if (src == nullptr || dst == nullptr || size <= 0 || readOffset < 0 || writeOffset < 0) return;
    const auto from = static_cast<std::size_t>(readOffset);
    const auto to = static_cast<std::size_t>(writeOffset);
    const auto bytes = static_cast<std::size_t>(size);
    if (from + bytes > src->shadow.size() || to + bytes > static_cast<std::size_t>(dst->size)) return;
    if (to + bytes > dst->shadow.size()) dst->shadow.resize(to + bytes, 0);
    std::memcpy(dst->shadow.data() + to, src->shadow.data() + from, bytes);
    dst->indexRanges.clear();
    lockWriteVertex(*dst, to, src->shadow.data() + from, bytes);
    lockWriteIndex(*dst, to, src->shadow.data() + from, bytes);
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
    if (s.vao == 0 || index >= kMaxAttribs) return;
    s.vaos[s.vao].attribs[index].enabled = true;
}

void DisableVertexAttribArray(GLuint index) {
    GlState& s = gls();
    if (s.vao == 0 || index >= kMaxAttribs) return;
    s.vaos[s.vao].attribs[index].enabled = false;
}

void VertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer) {
    GlState& s = gls();
    if (s.vao == 0 || index >= kMaxAttribs) return;
    VertexAttrib& a = s.vaos[s.vao].attribs[index];
    a.size = size;
    a.type = type;
    a.normalized = normalized != 0;
    a.stride = stride;
    a.offset = reinterpret_cast<std::uintptr_t>(pointer);
    a.buffer = s.arrayBuffer;  // (the buffer that is bound now is the one the attribute reads)
}

}  // namespace glemu

}  // namespace falcon::d3d9
