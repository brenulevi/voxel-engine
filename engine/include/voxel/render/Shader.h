#pragma once
#include <string>
#include <unordered_map>
#include <glm/glm.hpp>

namespace voxel {

// A vertex + fragment (or compute) shader program loaded from files, with hot reload.
class Shader {
public:
    Shader() = default;
    Shader(std::string vertexPath, std::string fragmentPath);
    static Shader compute(std::string computePath);
    ~Shader();
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;
    Shader(Shader&& other) noexcept;
    Shader& operator=(Shader&& other) noexcept;

    // Recompiles from disk. On failure the old program is kept and false is returned.
    bool reload();
    bool valid() const { return m_program != 0; }

    void bind() const;
    unsigned id() const { return m_program; }

    void set(const std::string& name, int v);
    void set(const std::string& name, float v);
    void set(const std::string& name, const glm::vec2& v);
    void set(const std::string& name, const glm::ivec2& v);
    void set(const std::string& name, const glm::vec3& v);
    void set(const std::string& name, const glm::vec4& v);
    void set(const std::string& name, const glm::mat3& v);
    void set(const std::string& name, const glm::mat4& v);

private:
    int location(const std::string& name);

    std::string m_vertexPath;
    std::string m_fragmentPath;
    bool m_compute = false; // m_vertexPath holds the compute shader
    unsigned m_program = 0;
    std::unordered_map<std::string, int> m_locations;
};

} // namespace voxel
