#include "voxel/render/Shader.h"
#include "voxel/core/Log.h"
#include <glad/gl.h>
#include <glm/gtc/type_ptr.hpp>
#include <fstream>
#include <optional>
#include <sstream>
#include <utility>

namespace voxel {

static std::optional<std::string> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

// Resolves `#include "file"` lines relative to the including file, recursively.
static std::optional<std::string> preprocess(const std::string& path, int depth = 0) {
    auto src = readFile(path);
    if (!src || depth > 16) return std::nullopt;
    const std::string dir = path.substr(0, path.find_last_of("/\\") + 1);
    std::istringstream in(*src);
    std::ostringstream out;
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        // An included file may be a whole shader with its own #version (a variant that #defines
        // something and includes it); only the outer file's #version is kept.
        if (depth > 0 && line.find_first_not_of(" \t") != std::string::npos &&
            line.compare(line.find_first_not_of(" \t"), 8, "#version") == 0)
            continue;
        auto pos = line.find("#include");
        if (pos != std::string::npos && line.find_first_not_of(" \t") == pos) {
            auto a = line.find('"', pos), b = line.find('"', a + 1);
            if (a == std::string::npos || b == std::string::npos) {
                log::error(path, ":", lineNo, ": malformed #include");
                return std::nullopt;
            }
            auto inc = preprocess(dir + line.substr(a + 1, b - a - 1), depth + 1);
            if (!inc) {
                log::error(path, ":", lineNo, ": cannot include ", line.substr(a + 1, b - a - 1));
                return std::nullopt;
            }
            out << *inc << "\n";
        } else {
            out << line << "\n";
        }
    }
    return out.str();
}

static GLuint compile(GLenum stage, const std::string& source, const std::string& path) {
    GLuint shader = glCreateShader(stage);
    const char* src = source.c_str();
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char info[2048];
        glGetShaderInfoLog(shader, sizeof(info), nullptr, info);
        log::error("Shader compile failed (", path, "):\n", info);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

Shader::Shader(std::string vertexPath, std::string fragmentPath)
    : m_vertexPath(std::move(vertexPath)), m_fragmentPath(std::move(fragmentPath)) {
    reload();
}

Shader Shader::compute(std::string computePath) {
    Shader s;
    s.m_vertexPath = std::move(computePath);
    s.m_compute = true;
    s.reload();
    return s;
}

Shader::~Shader() {
    if (m_program) glDeleteProgram(m_program);
}

Shader::Shader(Shader&& o) noexcept
    : m_vertexPath(std::move(o.m_vertexPath)), m_fragmentPath(std::move(o.m_fragmentPath)),
      m_compute(o.m_compute), m_program(std::exchange(o.m_program, 0)), m_locations(std::move(o.m_locations)) {}

Shader& Shader::operator=(Shader&& o) noexcept {
    if (this != &o) {
        if (m_program) glDeleteProgram(m_program);
        m_vertexPath = std::move(o.m_vertexPath);
        m_fragmentPath = std::move(o.m_fragmentPath);
        m_compute = o.m_compute;
        m_program = std::exchange(o.m_program, 0);
        m_locations = std::move(o.m_locations);
    }
    return *this;
}

bool Shader::reload() {
    if (m_compute) {
        auto cs = preprocess(m_vertexPath);
        if (!cs) {
            log::error("Could not read shader file: ", m_vertexPath);
            return false;
        }
        GLuint c = compile(GL_COMPUTE_SHADER, *cs, m_vertexPath);
        if (!c) return false;
        GLuint program = glCreateProgram();
        glAttachShader(program, c);
        glLinkProgram(program);
        glDeleteShader(c);
        GLint ok = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char info[2048];
            glGetProgramInfoLog(program, sizeof(info), nullptr, info);
            log::error("Shader link failed (", m_vertexPath, "):\n", info);
            glDeleteProgram(program);
            return false;
        }
        if (m_program) glDeleteProgram(m_program);
        m_program = program;
        m_locations.clear();
        return true;
    }
    auto vs = preprocess(m_vertexPath);
    auto fs = preprocess(m_fragmentPath);
    if (!vs || !fs) {
        log::error("Could not read shader files: ", m_vertexPath, ", ", m_fragmentPath);
        return false;
    }

    GLuint v = compile(GL_VERTEX_SHADER, *vs, m_vertexPath);
    GLuint f = compile(GL_FRAGMENT_SHADER, *fs, m_fragmentPath);
    if (!v || !f) {
        if (v) glDeleteShader(v);
        if (f) glDeleteShader(f);
        return false;
    }

    GLuint program = glCreateProgram();
    glAttachShader(program, v);
    glAttachShader(program, f);
    glLinkProgram(program);
    glDeleteShader(v);
    glDeleteShader(f);

    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char info[2048];
        glGetProgramInfoLog(program, sizeof(info), nullptr, info);
        log::error("Shader link failed (", m_vertexPath, " + ", m_fragmentPath, "):\n", info);
        glDeleteProgram(program);
        return false;
    }

    if (m_program) glDeleteProgram(m_program);
    m_program = program;
    m_locations.clear();
    return true;
}

void Shader::bind() const { glUseProgram(m_program); }

int Shader::location(const std::string& name) {
    auto it = m_locations.find(name);
    if (it != m_locations.end()) return it->second;
    int loc = glGetUniformLocation(m_program, name.c_str());
    m_locations.emplace(name, loc);
    return loc;
}

void Shader::set(const std::string& n, int v) { glProgramUniform1i(m_program, location(n), v); }
void Shader::set(const std::string& n, float v) { glProgramUniform1f(m_program, location(n), v); }
void Shader::set(const std::string& n, const glm::vec2& v) { glProgramUniform2fv(m_program, location(n), 1, glm::value_ptr(v)); }
void Shader::set(const std::string& n, const glm::ivec2& v) { glProgramUniform2i(m_program, location(n), v.x, v.y); }
void Shader::set(const std::string& n, const glm::vec3& v) { glProgramUniform3fv(m_program, location(n), 1, glm::value_ptr(v)); }
void Shader::set(const std::string& n, const glm::vec4& v) { glProgramUniform4fv(m_program, location(n), 1, glm::value_ptr(v)); }
void Shader::set(const std::string& n, const glm::mat3& v) { glProgramUniformMatrix3fv(m_program, location(n), 1, GL_FALSE, glm::value_ptr(v)); }
void Shader::set(const std::string& n, const glm::mat4& v) { glProgramUniformMatrix4fv(m_program, location(n), 1, GL_FALSE, glm::value_ptr(v)); }

} // namespace voxel
