#include "falcon/gfx/shader.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace falcon {
namespace {

gl::GLuint compile(gl::GLenum type, const char* source, const char* name) {
    const gl::GLuint shader = gl::CreateShader(type);
    gl::ShaderSource(shader, 1, &source, nullptr);
    gl::CompileShader(shader);

    gl::GLint ok = 0;
    gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
    if (ok == 0) {
        gl::GLint len = 0;
        gl::GetShaderiv(shader, gl::INFO_LOG_LENGTH, &len);
        std::vector<char> log(static_cast<std::size_t>(len > 1 ? len : 1));
        gl::GetShaderInfoLog(shader, len, nullptr, log.data());
        gl::DeleteShader(shader);
        throw std::runtime_error(std::string("shader '") + name + "' failed to compile: " +
                                 log.data());
    }
    return shader;
}

struct Binding {
    gl::GLuint index;
    std::string name;
};

// The game's shaders are written for GLSL 3.30 (OpenGL 3.3). For an OpenGL 3.1 context they are rewritten here as 1.40: the version line changes
// and "layout(location = N)" goes (1.40 has no such syntax), the places it named are bound with glBindAttribLocation / glBindFragDataLocation
// before linking instead. Everything else the shaders use (in/out, texture(), integer ops, flat) is already 1.30/1.40.
std::string adaptTo140(const char* source, bool vertex, std::vector<Binding>& attribs, std::vector<Binding>& fragOuts) {
    std::string out;
    out.reserve(std::strlen(source) + 32);
    gl::GLuint nextOut = 0;
    const char* p = source;
    while (*p != '\0') {
        const char* nl = std::strchr(p, '\n');
        std::string line(p, nl != nullptr ? static_cast<std::size_t>(nl - p) : std::strlen(p));
        p = nl != nullptr ? nl + 1 : p + std::strlen(p);
        // (a line's own leading whitespace)
        const auto firstNonSpace = [&]() {
            std::size_t i = 0;
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
            return i;
        };
        const std::size_t start = firstNonSpace();
        if (line.compare(start, 8, "#version") == 0 && line.find("330") != std::string::npos) {
            line = "#version 140";
        } else if (start < line.size() && line.compare(start, 6, "layout") == 0) {
            const std::size_t open = line.find('(', start);
            const std::size_t close = open == std::string::npos ? std::string::npos : line.find(')', open);
            const std::size_t loc = line.find("location", open == std::string::npos ? 0 : open);
            const std::size_t eq = loc == std::string::npos ? std::string::npos : line.find('=', loc);
            if (close != std::string::npos && eq != std::string::npos && eq < close) {
                const gl::GLuint index = static_cast<gl::GLuint>(std::strtoul(line.c_str() + eq + 1, nullptr, 10));
                const std::size_t semi = line.find(';', close);
                if (semi != std::string::npos) {
                    std::string decl = line.substr(close + 1, semi - close - 1);
                    std::size_t b = 0;
                    while (b < decl.size() && decl[b] == ' ') ++b;
                    const std::size_t e = decl.find_last_not_of(" \t\r");
                    decl = e == std::string::npos ? std::string() : decl.substr(b, e - b + 1);
                    // The name is the last identifier of the declaration.
                    std::size_t nameEnd = decl.size();
                    while (nameEnd > 0 && !(std::isalnum(static_cast<unsigned char>(decl[nameEnd - 1])) || decl[nameEnd - 1] == '_')) --nameEnd;
                    std::size_t nameStart = nameEnd;
                    while (nameStart > 0 && (std::isalnum(static_cast<unsigned char>(decl[nameStart - 1])) || decl[nameStart - 1] == '_')) --nameStart;
                    const std::string name = decl.substr(nameStart, nameEnd - nameStart);
                    if (!name.empty()) {
                        if (decl.compare(0, 2, "in") == 0 && vertex) attribs.push_back({index, name});
                        else if (decl.compare(0, 3, "out") == 0 && !vertex) fragOuts.push_back({index, name});
                    }
                    line = line.substr(0, start) + decl + ";" + line.substr(semi + 1);
                }
            }
        } else if (!vertex && line.compare(start, 3, "out") == 0 && start + 3 < line.size() && line[start + 3] == ' ') {
            // A fragment output with no location: one per picture can be bound to 0 (and each after it in order).
            const std::size_t semi = line.find(';', start);
            if (semi != std::string::npos) {
                std::string decl = line.substr(start + 3, semi - start - 3);
                while (!decl.empty() && decl.front() == ' ') decl.erase(decl.begin());
                std::size_t nameEnd = decl.size();
                while (nameEnd > 0 && !(std::isalnum(static_cast<unsigned char>(decl[nameEnd - 1])) || decl[nameEnd - 1] == '_')) --nameEnd;
                std::size_t nameStart = nameEnd;
                while (nameStart > 0 && (std::isalnum(static_cast<unsigned char>(decl[nameStart - 1])) || decl[nameStart - 1] == '_')) --nameStart;
                const std::string name = decl.substr(nameStart, nameEnd - nameStart);
                if (!name.empty()) fragOuts.push_back({nextOut++, name});
            }
        }
        out += line;
        if (nl != nullptr) out += '\n';
    }
    return out;
}

}  // namespace

ShaderProgram::ShaderProgram(const char* name, const char* vertexSource,
                             const char* fragmentSource) {
    std::string vertex140, fragment140;
    std::vector<Binding> attribs, fragOuts, unused;
    const bool legacy = gl::glslVersion() < 330;
    if (legacy) {
        vertex140 = adaptTo140(vertexSource, true, attribs, unused);
        fragment140 = adaptTo140(fragmentSource, false, unused, fragOuts);
        vertexSource = vertex140.c_str();
        fragmentSource = fragment140.c_str();
    }
    const gl::GLuint vs = compile(gl::VERTEX_SHADER, vertexSource, name);
    const gl::GLuint fs = compile(gl::FRAGMENT_SHADER, fragmentSource, name);

    id_ = gl::CreateProgram();
    for (const Binding& b : attribs) gl::BindAttribLocation(id_, b.index, b.name.c_str());
    for (const Binding& b : fragOuts) gl::BindFragDataLocation(id_, b.index, b.name.c_str());
    gl::AttachShader(id_, vs);
    gl::AttachShader(id_, fs);
    gl::LinkProgram(id_);
    gl::DeleteShader(vs);
    gl::DeleteShader(fs);

    gl::GLint ok = 0;
    gl::GetProgramiv(id_, gl::LINK_STATUS, &ok);
    if (ok == 0) {
        gl::GLint len = 0;
        gl::GetProgramiv(id_, gl::INFO_LOG_LENGTH, &len);
        std::vector<char> log(static_cast<std::size_t>(len > 1 ? len : 1));
        gl::GetProgramInfoLog(id_, len, nullptr, log.data());
        gl::DeleteProgram(id_);
        id_ = 0;
        throw std::runtime_error(std::string("shader '") + name + "' failed to link: " +
                                 log.data());
    }
}

ShaderProgram::~ShaderProgram() {
    if (id_ != 0) gl::DeleteProgram(id_);
}

ShaderProgram::ShaderProgram(ShaderProgram&& other) noexcept : id_(std::exchange(other.id_, 0)) {}

ShaderProgram& ShaderProgram::operator=(ShaderProgram&& other) noexcept {
    if (this != &other) {
        if (id_ != 0) gl::DeleteProgram(id_);
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}

void ShaderProgram::use() const { gl::UseProgram(id_); }

gl::GLint ShaderProgram::uniform(const char* name) const {
    return gl::GetUniformLocation(id_, name);
}

}  // namespace falcon
