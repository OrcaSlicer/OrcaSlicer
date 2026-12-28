#include "GLShader.hpp"

#include "3DScene.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Color.hpp"

#include <array>
#include <algorithm>
#include <atomic>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <glad/gl.h>
#include <cassert>

#include <boost/log/trivial.hpp>
#include <string>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>
#include "libslic3r/Point.hpp"

namespace Slic3r {

namespace {

const char* shader_type_as_string(GLShaderProgram::EShaderType type)
{
    switch (type)
    {
    case GLShaderProgram::EShaderType::Vertex:         { return "vertex"; }
    case GLShaderProgram::EShaderType::Fragment:       { return "fragment"; }
    case GLShaderProgram::EShaderType::Geometry:       { return "geometry"; }
    case GLShaderProgram::EShaderType::TessEvaluation: { return "tesselation evaluation"; }
    case GLShaderProgram::EShaderType::TessControl:    { return "tesselation control"; }
    case GLShaderProgram::EShaderType::Compute:        { return "compute"; }
    default:                                           { return "unknown"; }
    }
}

void release_shaders(std::vector<std::pair<GLShaderProgram::EShaderType, unsigned int>>& shaders)
{
    for (const auto& [type, id] : shaders)
        glsafe(::glDeleteShader(id));
    shaders.clear();
}

#if !SLIC3R_OPENGL_ES
constexpr uint32_t PROGRAM_BINARY_CACHE_MAGIC   = 0x4F534243u; // "OSBC"
constexpr uint32_t PROGRAM_BINARY_CACHE_VERSION = 1u;
constexpr uint32_t PROGRAM_BINARY_MAX_BYTES     = 64u * 1024u * 1024u;

struct ProgramBinaryHeader
{
    uint32_t magic;
    uint32_t version;
    uint64_t key_hash;
    uint32_t format;
    uint32_t length;
};
static_assert(sizeof(ProgramBinaryHeader) == 24, "ProgramBinaryHeader must be 24 bytes");

bool program_binary_supported()
{
    if (glGetProgramBinary == nullptr || glProgramBinary == nullptr || glProgramParameteri == nullptr)
        return false;
    GLint num_formats = 0;
    ::glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &num_formats);
    while (::glGetError() != GL_NO_ERROR) {}
    return num_formats > 0;
}

uint64_t fnv1a_64_update(uint64_t hash, const void* data, size_t size)
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= uint64_t(bytes[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

uint64_t fnv1a_64_str(uint64_t hash, std::string_view sv)
{
    hash = fnv1a_64_update(hash, sv.data(), sv.size());
    const uint8_t sep = 0xFFu;
    return fnv1a_64_update(hash, &sep, 1);
}

std::string gl_string_safe(GLenum name)
{
    const GLubyte* s = ::glGetString(name);
    return s != nullptr ? std::string(reinterpret_cast<const char*>(s)) : std::string();
}

uint64_t compute_program_binary_hash(const std::string& name,
                                     const std::initializer_list<std::string_view>& defines,
                                     const GLShaderProgram::ShaderSources& sources)
{
    uint64_t h = 14695981039346656037ull;
    h = fnv1a_64_str(h, "orca_program_binary_v1");
    h = fnv1a_64_str(h, gl_string_safe(GL_VENDOR));
    h = fnv1a_64_str(h, gl_string_safe(GL_RENDERER));
    h = fnv1a_64_str(h, gl_string_safe(GL_VERSION));
    h = fnv1a_64_str(h, name);
    for (std::string_view def : defines)
        h = fnv1a_64_str(h, def);
    for (size_t i = 0; i < sources.size(); ++i) {
        if (!sources[i].empty()) {
            const uint8_t stage = uint8_t(i);
            h = fnv1a_64_update(h, &stage, 1);
            h = fnv1a_64_str(h, sources[i]);
        }
    }
    return h;
}

std::string build_program_binary_cache_path(const std::string& name, uint64_t key_hash)
{
    const std::string& dir = data_dir();
    if (dir.empty())
        return {};
    std::string safe_name;
    safe_name.reserve(name.size());
    for (char c : name) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') || (uc >= '0' && uc <= '9') || c == '_' || c == '-')
            safe_name.push_back(c);
        else
            safe_name.push_back('_');
    }
    char hex_buf[20];
    std::snprintf(hex_buf, sizeof(hex_buf), "%016llx", static_cast<unsigned long long>(key_hash));
    return (boost::filesystem::path(dir) / "cache" / "shaders" / (safe_name + "_" + hex_buf + ".bin")).string();
}

unsigned int try_load_program_binary(const std::string& cache_path, uint64_t expected_hash)
{
    if (cache_path.empty())
        return 0;
    boost::nowide::ifstream in(cache_path, boost::nowide::ifstream::binary);
    if (!in.good())
        return 0;
    ProgramBinaryHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!in.good() || hdr.magic != PROGRAM_BINARY_CACHE_MAGIC || hdr.version != PROGRAM_BINARY_CACHE_VERSION ||
        hdr.key_hash != expected_hash || hdr.length == 0 || hdr.length > PROGRAM_BINARY_MAX_BYTES)
        return 0;
    std::vector<char> binary(hdr.length);
    in.read(binary.data(), std::streamsize(hdr.length));
    if (!in.good())
        return 0;
    in.close();

    const GLuint id = ::glCreateProgram();
    if (id == 0)
        return 0;
    while (::glGetError() != GL_NO_ERROR) {}
    ::glProgramBinary(id, GLenum(hdr.format), binary.data(), GLsizei(hdr.length));
    const GLenum err = ::glGetError();
    while (::glGetError() != GL_NO_ERROR) {}

    GLint linked = GL_FALSE;
    if (err == GL_NO_ERROR)
        ::glGetProgramiv(id, GL_LINK_STATUS, &linked);
    if (linked == GL_TRUE)
        return id;

    glsafe(::glDeleteProgram(id));
    boost::system::error_code ec;
    boost::filesystem::remove(boost::filesystem::path(cache_path), ec);
    return 0;
}

void save_program_binary(unsigned int program_id, const std::string& cache_path, uint64_t key_hash)
{
    if (program_id == 0 || cache_path.empty())
        return;
    GLint bin_len = 0;
    while (::glGetError() != GL_NO_ERROR) {}
    ::glGetProgramiv(program_id, GL_PROGRAM_BINARY_LENGTH, &bin_len);
    if (::glGetError() != GL_NO_ERROR || bin_len <= 0 || uint32_t(bin_len) > PROGRAM_BINARY_MAX_BYTES)
        return;

    std::vector<char> binary(static_cast<size_t>(bin_len));
    GLsizei written_len = 0;
    GLenum bin_format = 0;
    ::glGetProgramBinary(program_id, bin_len, &written_len, &bin_format, binary.data());
    if (::glGetError() != GL_NO_ERROR || written_len <= 0 || written_len > bin_len)
        return;

    const boost::filesystem::path target_path(cache_path);
    boost::system::error_code ec;
    boost::filesystem::create_directories(target_path.parent_path(), ec);
    if (ec)
        return;

    static std::atomic<uint64_t> s_tmp_seq{0};
    const uint64_t stamp = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string tmp_path = cache_path + ".tmp." + std::to_string(stamp) + "." +
                                 std::to_string(s_tmp_seq.fetch_add(1, std::memory_order_relaxed));
    {
        boost::nowide::ofstream out(tmp_path, boost::nowide::ofstream::binary | boost::nowide::ofstream::trunc);
        if (!out.good())
            return;
        const ProgramBinaryHeader hdr{
            PROGRAM_BINARY_CACHE_MAGIC,
            PROGRAM_BINARY_CACHE_VERSION,
            key_hash,
            uint32_t(bin_format),
            uint32_t(written_len)
        };
        out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
        out.write(binary.data(), std::streamsize(written_len));
        out.flush();
        if (!out.good()) {
            out.close();
            boost::filesystem::remove(boost::filesystem::path(tmp_path), ec);
            return;
        }
    }
    if (rename_file(tmp_path, cache_path)) {
        boost::filesystem::remove(boost::filesystem::path(tmp_path), ec);
    }
}
#endif // !SLIC3R_OPENGL_ES

// Reads the sources of a program from files, with a block of defines after the version line of each.
bool load_sources(const GLShaderProgram::ShaderFilenames& filenames, const std::initializer_list<std::string_view>& defines,
                  GLShaderProgram::ShaderSources& sources)
{
    using EShaderType = GLShaderProgram::EShaderType;

    // Load a shader program from file, prepend defs block.
    auto load_from_file = [](const std::string& filename, const std::string &defs) {
        std::string path = resources_dir() + "/shaders/" + filename;
        boost::nowide::ifstream s(path, boost::nowide::ifstream::binary);
        if (!s.good()) {
            BOOST_LOG_TRIVIAL(error) << "Couldn't open file: '" << path << "'";
            return std::string();
        }

        s.seekg(0, s.end);
        int file_length = static_cast<int>(s.tellg());
        s.seekg(0, s.beg);
        std::string source(defs.size() + file_length, '\0');
        memcpy(source.data(), defs.c_str(), defs.size());
        s.read(source.data() + defs.size(), file_length);
        if (!s.good()) {
            BOOST_LOG_TRIVIAL(error) << "Error while loading file: '" << path << "'";
            return std::string();
        }
        s.close();

        if (! defs.empty()) {
            // Extract the version and flip the order of "defines" and version in the source block.
            size_t idx = source.find("\n", defs.size());
            if (idx != std::string::npos && strncmp(source.c_str() + defs.size(), "#version", 8) == 0) {
                // Swap the version line with the defines.
                size_t len = idx - defs.size() + 1;
                memmove(source.data(), source.c_str() + defs.size(), len);
                memcpy(source.data() + len, defs.c_str(), defs.size());
            }
        }

        return source;
    };

    // Create a block of C "defines" from list of symbols.
    std::string defines_program;
    for (std::string_view def : defines)
        // Our shaders are stored with "\r\n", thus replicate the same here for consistency. Likely "\n" would suffice,
        // but we don't know all the OpenGL shader compilers around.
        defines_program += format("#define %s\r\n", def);

    for (size_t i = 0; i < static_cast<size_t>(EShaderType::Count); ++i) {
        sources[i] = filenames[i].empty() ? std::string() : load_from_file(filenames[i], defines_program);
    }

    bool valid = !sources[static_cast<size_t>(EShaderType::Vertex)].empty() && !sources[static_cast<size_t>(EShaderType::Fragment)].empty() && sources[static_cast<size_t>(EShaderType::Compute)].empty();
    valid |= !sources[static_cast<size_t>(EShaderType::Compute)].empty() && sources[static_cast<size_t>(EShaderType::Vertex)].empty() && sources[static_cast<size_t>(EShaderType::Fragment)].empty() &&
              sources[static_cast<size_t>(EShaderType::Geometry)].empty() && sources[static_cast<size_t>(EShaderType::TessEvaluation)].empty() && sources[static_cast<size_t>(EShaderType::TessControl)].empty();
    return valid;
}

} // namespace

GLShaderProgram::~GLShaderProgram()
{
    release_shaders(m_pending_shaders);
    if (m_id > 0)
        glsafe(::glDeleteProgram(m_id));
}

bool GLShaderProgram::init_from_files(const std::string& name, const ShaderFilenames& filenames, const std::initializer_list<std::string_view> &defines)
{
    ShaderSources sources = {};
    return load_sources(filenames, defines, sources) && init_from_texts(name, sources);
}

bool GLShaderProgram::start_init_from_files(const std::string& name, const ShaderFilenames& filenames, const std::initializer_list<std::string_view> &defines)
{
    ShaderSources sources = {};
    if (!load_sources(filenames, defines, sources))
        return false;
#if !SLIC3R_OPENGL_ES
    if (program_binary_supported()) {
        const uint64_t key_hash = compute_program_binary_hash(name, defines, sources);
        const std::string cache_path = build_program_binary_cache_path(name, key_hash);
        if (const unsigned int cached_id = try_load_program_binary(cache_path, key_hash); cached_id != 0) {
            assert(m_id == 0 && m_pending_shaders.empty());
            m_name = name;
            m_id = cached_id;
            m_binary_cache_path.clear();
            m_binary_cache_hash = 0;
            BOOST_LOG_TRIVIAL(debug) << "Loaded cached GL shader binary for '" << name << "'";
            return true;
        }
        m_binary_cache_path = cache_path;
        m_binary_cache_hash = key_hash;
    }
#endif // !SLIC3R_OPENGL_ES
    // The driver's threads are at most this many by default, yet NVIDIA's only compile once the count is set:
    // the first status query would wait for the whole build otherwise. Setting it waits for the builds under
    // way, so it is set once, for the one context the app shares between its canvases.
    static bool compiler_threads_set = false;
    if (!compiler_threads_set && GLAD_GL_ARB_parallel_shader_compile && glMaxShaderCompilerThreadsARB != nullptr) {
        glsafe(::glMaxShaderCompilerThreadsARB(0xFFFFFFFF));
        compiler_threads_set = true;
    }
    return start_init_from_texts(name, sources);
}

bool GLShaderProgram::init_from_texts(const std::string& name, const ShaderSources& sources)
{
    return start_init_from_texts(name, sources) && finish_init();
}

bool GLShaderProgram::start_init_from_texts(const std::string& name, const ShaderSources& sources)
{
    auto create_shader = [](EShaderType type) {
        GLuint id = 0;
        switch (type)
        {
        case EShaderType::Vertex:         { id = ::glCreateShader(GL_VERTEX_SHADER); glcheck(); break; }
        case EShaderType::Fragment:       { id = ::glCreateShader(GL_FRAGMENT_SHADER); glcheck(); break; }
        case EShaderType::Geometry:       { id = ::glCreateShader(GL_GEOMETRY_SHADER); glcheck(); break; }
        case EShaderType::TessEvaluation: { id = ::glCreateShader(GL_TESS_EVALUATION_SHADER); glcheck(); break; }
        case EShaderType::TessControl:    { id = ::glCreateShader(GL_TESS_CONTROL_SHADER); glcheck(); break; }
        case EShaderType::Compute:        { id = ::glCreateShader(GL_COMPUTE_SHADER); glcheck(); break; }
        default:                          { break; }
        }

        return (id == 0) ? std::make_pair(false, GLuint(0)) : std::make_pair(true, id);
    };

    assert(m_id == 0 && m_pending_shaders.empty());

    m_name = name;

    // The driver may compile and link in threads of its own: finish_init() checks the results.
    for (size_t i = 0; i < static_cast<size_t>(EShaderType::Count); ++i) {
        const std::string& source = sources[i];
        if (!source.empty()) {
            EShaderType type = static_cast<EShaderType>(i);
            auto [result, id] = create_shader(type);
            if (!result) {
                BOOST_LOG_TRIVIAL(error) << "glCreateShader() failed for " << shader_type_as_string(type) << " shader of shader program '" << name << "'";

                // release shaders
                release_shaders(m_pending_shaders);
                return false;
            }
            m_pending_shaders.emplace_back(type, id);

            const char* source_ptr = source.c_str();
            glsafe(::glShaderSource(id, 1, &source_ptr, nullptr));
            glsafe(::glCompileShader(id));
        }
    }

    m_id = ::glCreateProgram();
    glcheck();
    if (m_id == 0) {
        BOOST_LOG_TRIVIAL(error) << "glCreateProgram() failed for shader program '" << name << "'";

        // release shaders
        release_shaders(m_pending_shaders);
        return false;
    }

    for (const auto& [type, id] : m_pending_shaders)
        glsafe(::glAttachShader(m_id, id));

#if !SLIC3R_OPENGL_ES
    if (!m_binary_cache_path.empty() && glProgramParameteri != nullptr)
        glsafe(::glProgramParameteri(m_id, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE));
#endif // !SLIC3R_OPENGL_ES

    glsafe(::glLinkProgram(m_id));
    return true;
}

bool GLShaderProgram::poll_build()
{
    if (!is_building())
        return true;
    if (GLAD_GL_ARB_parallel_shader_compile) {
        GLint done = GL_TRUE;
        glsafe(::glGetProgramiv(m_id, GL_COMPLETION_STATUS_ARB, &done));
        if (done == GL_FALSE)
            return false;
    }
    finish_init();
    return true;
}

bool GLShaderProgram::finish_init()
{
    if (m_id == 0)
        return false;

    bool compiled = true;
    for (const auto& [type, id] : m_pending_shaders) {
        GLint params;
        glsafe(::glGetShaderiv(id, GL_COMPILE_STATUS, &params));
        if (params == GL_FALSE) {
            // Compilation failed.
            glsafe(::glGetShaderiv(id, GL_INFO_LOG_LENGTH, &params));
            if (params > 0) {
                std::vector<char> msg(params);
                glsafe(::glGetShaderInfoLog(id, params, &params, msg.data()));
                BOOST_LOG_TRIVIAL(error) << "Unable to compile " << shader_type_as_string(type) << " shader of shader program '" << m_name << "':\n" << msg.data();
            } else {
                BOOST_LOG_TRIVIAL(error) << "Unable to compile " << shader_type_as_string(type) << " shader of shader program '" << m_name << "' (no info log)";
            }
            compiled = false;
            break;
        }
    }

    GLint params = GL_FALSE;
    if (compiled) {
        glsafe(::glGetProgramiv(m_id, GL_LINK_STATUS, &params));
        if (params == GL_FALSE) {
            // Linking failed.
            glsafe(::glGetProgramiv(m_id, GL_INFO_LOG_LENGTH, &params));
            if (params > 0) {
                std::vector<char> msg(params);
                glsafe(::glGetProgramInfoLog(m_id, params, &params, msg.data()));
                BOOST_LOG_TRIVIAL(error) << "Unable to link shader program '" << m_name << "':\n" << msg.data();
            } else {
                BOOST_LOG_TRIVIAL(error) << "Unable to link shader program '" << m_name << "' (no info log)";
            }
        }
    }

    // release shaders, they are no more needed
    release_shaders(m_pending_shaders);

    if (!compiled || params == GL_FALSE) {
        // release shader program
        glsafe(::glDeleteProgram(m_id));
        m_id = 0;
        m_binary_cache_path.clear();
        m_binary_cache_hash = 0;
        return false;
    }
#if !SLIC3R_OPENGL_ES
    if (!m_binary_cache_path.empty()) {
        save_program_binary(m_id, m_binary_cache_path, m_binary_cache_hash);
        m_binary_cache_path.clear();
        m_binary_cache_hash = 0;
    }
#endif // !SLIC3R_OPENGL_ES
    return true;
}

void GLShaderProgram::start_using() const
{
    assert(m_id > 0);
    glsafe(::glUseProgram(m_id));
}

void GLShaderProgram::stop_using() const
{
    glsafe(::glUseProgram(0));
}

void GLShaderProgram::set_uniform(int id, int value) const
{
    if (id >= 0)
        glsafe(::glUniform1i(id, value));
}

void GLShaderProgram::set_uniform(int id, bool value) const
{
    set_uniform(id, value ? 1 : 0);
}

void GLShaderProgram::set_uniform(int id, float value) const
{
    if (id >= 0)
        glsafe(::glUniform1f(id, value));
}

void GLShaderProgram::set_uniform(int id, double value) const
{
    set_uniform(id, static_cast<float>(value));
}

void GLShaderProgram::set_uniform(int id, const std::array<int, 2>& value) const
{
    if (id >= 0)
        glsafe(::glUniform2iv(id, 1, static_cast<const GLint*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const std::array<int, 3>& value) const
{
    if (id >= 0)
        glsafe(::glUniform3iv(id, 1, static_cast<const GLint*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const std::array<int, 4>& value) const
{
    if (id >= 0)
        glsafe(::glUniform4iv(id, 1, static_cast<const GLint*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const std::array<float, 2>& value) const
{
    if (id >= 0)
        glsafe(::glUniform2fv(id, 1, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const std::array<float, 3>& value) const
{
    if (id >= 0)
        glsafe(::glUniform3fv(id, 1, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const std::array<float, 4>& value) const
{
    if (id >= 0)
        glsafe(::glUniform4fv(id, 1, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const std::array<double, 4>& value) const
{
    const std::array<float, 4> f_value = { float(value[0]), float(value[1]), float(value[2]), float(value[3]) };
    set_uniform(id, f_value);
}

void GLShaderProgram::set_uniform(int id, const float* value, size_t size) const
{
    if (id >= 0) {
        if (size == 1)
            set_uniform(id, value[0]);
        else if (size == 2)
            glsafe(::glUniform2fv(id, 1, static_cast<const GLfloat*>(value)));
        else if (size == 3)
            glsafe(::glUniform3fv(id, 1, static_cast<const GLfloat*>(value)));
        else if (size == 4)
            glsafe(::glUniform4fv(id, 1, static_cast<const GLfloat*>(value)));
    }
}

void GLShaderProgram::set_uniform(int id, const Transform3f& value) const
{
    if (id >= 0)
        glsafe(::glUniformMatrix4fv(id, 1, GL_FALSE, static_cast<const GLfloat*>(value.matrix().data())));
}

void GLShaderProgram::set_uniform(int id, const Transform3d& value) const
{
    set_uniform(id, value.cast<float>());
}

void GLShaderProgram::set_uniform(int id, const Matrix3f& value) const
{
    if (id >= 0)
        glsafe(::glUniformMatrix3fv(id, 1, GL_FALSE, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const Matrix3d& value) const
{
    set_uniform(id, (Matrix3f)value.cast<float>());
}

void GLShaderProgram::set_uniform(int id, const Matrix4f& value) const
{
    if (id >= 0)
        glsafe(::glUniformMatrix4fv(id, 1, GL_FALSE, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const Matrix4d& value) const
{
    set_uniform(id, (Matrix4f)value.cast<float>());
}

void GLShaderProgram::set_uniform(int id, const Vec2f& value) const
{
    if (id >= 0)
        glsafe(::glUniform2fv(id, 1, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const Vec2d& value) const
{
    set_uniform(id, static_cast<Vec2f>(value.cast<float>()));
}

void GLShaderProgram::set_uniform(int id, const Vec3f& value) const
{
    if (id >= 0)
        glsafe(::glUniform3fv(id, 1, static_cast<const GLfloat*>(value.data())));
}

void GLShaderProgram::set_uniform(int id, const Vec3d& value) const
{
    set_uniform(id, static_cast<Vec3f>(value.cast<float>()));
}

void GLShaderProgram::set_uniform(int id, const ColorRGB& value) const
{
    set_uniform(id, value.data(), 3);
}

void GLShaderProgram::set_uniform(int id, const ColorRGBA& value) const
{
    set_uniform(id, value.data(), 4);
}

int GLShaderProgram::get_attrib_location(const char* name) const
{
    assert(m_id > 0);

    if (m_id <= 0)
        // Shader program not loaded. This should not happen.
        return -1;

    auto it = std::find_if(m_attrib_location_cache.begin(), m_attrib_location_cache.end(), [name](const auto& p) { return p.first == name; });
    if (it != m_attrib_location_cache.end())
        // Attrib ID cached.
        return it->second;

    int id = ::glGetAttribLocation(m_id, name);
    const_cast<GLShaderProgram*>(this)->m_attrib_location_cache.push_back({ name, id });
    return id;
}

int GLShaderProgram::get_uniform_location(const char* name) const
{
    assert(m_id > 0);

    if (m_id <= 0)
        // Shader program not loaded. This should not happen.
        return -1;

    auto it = std::find_if(m_uniform_location_cache.begin(), m_uniform_location_cache.end(), [name](const auto &p) { return p.first == name; });
    if (it != m_uniform_location_cache.end())
        // Uniform ID cached.
        return it->second;

    int id = ::glGetUniformLocation(m_id, name);
    const_cast<GLShaderProgram*>(this)->m_uniform_location_cache.push_back({ name, id });
    return id;
}

} // namespace Slic3r
