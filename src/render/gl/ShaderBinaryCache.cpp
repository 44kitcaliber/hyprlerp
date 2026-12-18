#include "ShaderBinaryCache.hpp"

#include "../../debug/log/Logger.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace Render::GL::ShaderBinaryCache {
    namespace {
        constexpr uint32_t SHADER_CACHE_MAGIC     = 0x484C5343u; // "HLSC"
        constexpr uint32_t SHADER_CACHE_VERSION   = 1u;
        constexpr size_t   SHADER_CACHE_MAX_BYTES = 16u * 1024u * 1024u;

        struct SHeader {
            uint32_t magic        = SHADER_CACHE_MAGIC;
            uint32_t version      = SHADER_CACHE_VERSION;
            uint32_t binaryFormat = 0;
            uint32_t binarySize   = 0;
        };

        struct SState {
            bool                  checked   = false;
            bool                  supported = false;
            std::string           driverKey;
            std::filesystem::path dir;
        };

        SState& state() {
            static SState s;
            return s;
        }
    }

    bool isEnabled() {
        auto& s = state();
        if (s.checked)
            return s.supported;
        s.checked = true;

        if (const char* disable = std::getenv("HYPRLERP_NO_SHADER_CACHE"); disable && std::strcmp(disable, "1") == 0)
            return false;

        GLint numFormats = 0;
        glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &numFormats);
        if (numFormats <= 0)
            return false;

        const auto* vendor   = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const auto* version  = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        if (!vendor || !renderer || !version)
            return false;

        s.driverKey = std::string(vendor) + '\0' + renderer + '\0' + version;

        std::filesystem::path baseDir;
        if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg)
            baseDir = xdg;
        else if (const char* home = std::getenv("HOME"); home && *home)
            baseDir = std::filesystem::path(home) / ".cache";
        else
            return false;

        s.dir = baseDir / "hyprlerp" / "shaders";
        std::error_code ec;
        std::filesystem::create_directories(s.dir, ec);
        if (ec)
            return false;

        s.supported = true;
        LOG(Log::DEBUG, "GL program binary disk cache enabled at {} ({} formats)", s.dir.string(), numFormats);
        return true;
    }

    std::string computeKey(const std::string& vert, const std::string& frag) {
        auto fnvMix = [](uint64_t& h, std::string_view sv, uint64_t prime) {
            for (unsigned char c : sv) {
                h ^= c;
                h *= prime;
            }
            h ^= 0xFFu;
            h *= prime;
        };

        const auto& s  = state();
        uint64_t    h1 = 14695981039346656037ULL;
        uint64_t    h2 = 0x9E3779B97F4A7C15ULL;

        fnvMix(h1, s.driverKey, 1099511628211ULL);
        fnvMix(h1, vert, 1099511628211ULL);
        fnvMix(h1, frag, 1099511628211ULL);

        fnvMix(h2, frag, 0x100000001B3ULL);
        fnvMix(h2, vert, 0x100000001B3ULL);
        fnvMix(h2, s.driverKey, 0x100000001B3ULL);

        return std::format("{:016x}{:016x}", h1, h2);
    }

    bool tryLoad(GLuint program, const std::string& keyHex) {
        const auto&     s    = state();
        const auto      path = s.dir / (keyHex + ".bin");
        std::error_code ec;
        const auto      fileSize = std::filesystem::file_size(path, ec);
        if (ec || fileSize <= sizeof(SHeader) || fileSize > sizeof(SHeader) + SHADER_CACHE_MAX_BYTES)
            return false;

        std::ifstream in(path, std::ios::binary);
        if (!in.good())
            return false;

        SHeader hdr;
        in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
        if (!in.good() || hdr.magic != SHADER_CACHE_MAGIC || hdr.version != SHADER_CACHE_VERSION || hdr.binarySize == 0 || sizeof(hdr) + hdr.binarySize != fileSize) {
            std::filesystem::remove(path, ec);
            return false;
        }

        std::vector<uint8_t> data(hdr.binarySize);
        in.read(reinterpret_cast<char*>(data.data()), hdr.binarySize);
        if (!in.good())
            return false;

        // Clear any stale GL error before glProgramBinary so a rejected binary is caught cleanly.
        while (glGetError() != GL_NO_ERROR) {}
        glProgramBinary(program, static_cast<GLenum>(hdr.binaryFormat), data.data(), static_cast<GLsizei>(data.size()));
        const GLenum err = glGetError();
        GLint        ok  = GL_FALSE;
        if (err == GL_NO_ERROR)
            glGetProgramiv(program, GL_LINK_STATUS, &ok);

        if (ok != GL_TRUE) {
            std::filesystem::remove(path, ec);
            return false;
        }

        return true;
    }

    void save(GLuint program, const std::string& keyHex) {
        if (!state().supported || keyHex.empty())
            return;

        GLint binLen = 0;
        glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &binLen);
        if (binLen <= 0 || static_cast<size_t>(binLen) > SHADER_CACHE_MAX_BYTES)
            return;

        std::vector<uint8_t> data(static_cast<size_t>(binLen));
        GLsizei              actualLen    = 0;
        GLenum               binaryFormat = 0;
        glGetProgramBinary(program, binLen, &actualLen, &binaryFormat, data.data());
        if (actualLen <= 0 || actualLen > binLen)
            return;

        SHeader hdr{
            .magic        = SHADER_CACHE_MAGIC,
            .version      = SHADER_CACHE_VERSION,
            .binaryFormat = static_cast<uint32_t>(binaryFormat),
            .binarySize   = static_cast<uint32_t>(actualLen),
        };

        const auto&   s       = state();
        const auto    finalP  = s.dir / (keyHex + ".bin");
        const auto    tmpPath = s.dir / std::format("{}.tmp.{}", keyHex, getpid());

        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.good())
            return;

        out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
        out.write(reinterpret_cast<const char*>(data.data()), actualLen);
        out.close();

        std::error_code ec;
        if (!out.good()) {
            std::filesystem::remove(tmpPath, ec);
            return;
        }
        std::filesystem::rename(tmpPath, finalP, ec);
        if (ec)
            std::filesystem::remove(tmpPath, ec);
    }
}
