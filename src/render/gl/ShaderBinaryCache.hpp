#pragma once

#include <GLES3/gl32.h>
#include <string>

namespace Render::GL::ShaderBinaryCache {
    bool        isEnabled();
    std::string computeKey(const std::string& vert, const std::string& frag);
    bool        tryLoad(GLuint program, const std::string& keyHex);
    void        save(GLuint program, const std::string& keyHex);
}
