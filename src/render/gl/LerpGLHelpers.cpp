#include "../OpenGL.hpp"

using namespace Render;
using namespace Render::GL;

GLuint CHyprOpenGLImpl::sharedQuadVao() {
    if (m_sharedQuadVao == 0) {
        glGenVertexArrays(1, &m_sharedQuadVao);
        bindVertexArray(m_sharedQuadVao);

        glGenBuffers(1, &m_sharedQuadVbo);
        bindArrayBuffer(m_sharedQuadVbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(fullVerts), fullVerts.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(SVertex), (void*)offsetof(SVertex, x));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(SVertex), (void*)offsetof(SVertex, u));
    }
    return m_sharedQuadVao;
}

GLuint CHyprOpenGLImpl::sharedQuadVbo() {
    (void)sharedQuadVao();
    return m_sharedQuadVbo;
}

GLuint CHyprOpenGLImpl::sharedUvVao() {
    if (m_sharedUvVao == 0) {
        glGenVertexArrays(1, &m_sharedUvVao);
        bindVertexArray(m_sharedUvVao);

        glGenBuffers(1, &m_sharedUvVbo);
        bindArrayBuffer(m_sharedUvVbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(SVertex), (void*)offsetof(SVertex, x));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(SVertex), (void*)offsetof(SVertex, u));
    }
    return m_sharedUvVao;
}

GLuint CHyprOpenGLImpl::sharedUvVbo() {
    (void)sharedUvVao();
    return m_sharedUvVbo;
}
