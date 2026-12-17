#include "GLRenderbuffer.hpp"
#include "../Renderer.hpp"
#include "../OpenGL.hpp"
#include "../../Compositor.hpp"
#include "../../helpers/Format.hpp"
#include "../Framebuffer.hpp"
#include "GLFramebuffer.hpp"
#include "GLTexture.hpp"
#include "../Renderbuffer.hpp"
#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/signal/Listener.hpp>
#include <hyprutils/signal/Signal.hpp>

#include <dlfcn.h>

using namespace Render::GL;

CGLRenderbuffer::~CGLRenderbuffer() {
    if (!Core::compositor() || Core::compositor()->m_isShuttingDown || !Render::renderer() || !Render::GL::gl())
        return;

    Render::GL::gl()->makeEGLCurrent();

    if (m_framebuffer)
        m_framebuffer->release();

    if (m_rbo)
        glDeleteRenderbuffers(1, &m_rbo);

    if (m_image != EGL_NO_IMAGE_KHR)
        Render::GL::gl()->m_proc.eglDestroyImageKHR(Render::GL::gl()->m_eglDisplay, m_image);
}

CGLRenderbuffer::CGLRenderbuffer(SP<Aquamarine::IBuffer> buffer, uint32_t format) : IRenderbuffer(buffer, format) {
    Render::GL::gl()->makeEGLCurrent();
    CFramebufferBindingGuard bindings{Render::GL::gl()};
    auto                     dma = buffer->dmabuf();

    m_image = Render::GL::gl()->createEGLImage(dma);
    if (m_image == EGL_NO_IMAGE_KHR) {
        LOG(Log::ERR, "rb: createEGLImage failed");
        return;
    }

    // Prefer importing the scanout dmabuf as a sampleable GL_TEXTURE_2D so normal SDR frames
    // (including live blur) can composite directly into the scanout buffer without a workBuffer copy.
    if (Render::GL::gl()->m_proc.glEGLImageTargetTexture2DOES && !NFormatUtils::isFormatYUV(dma.format)) {
        auto tex = makeShared<CGLTexture>(dma, m_image);
        m_image  = EGL_NO_IMAGE_KHR; // ownership transferred to tex
        if (tex->ok()) {
            tex->bind();
            tex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            tex->setTexParameter(GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            tex->unbind();

            m_framebuffer = makeShared<CGLFramebuffer>();
            glGenFramebuffers(1, &GLFB(m_framebuffer)->m_fb);
            GLFB(m_framebuffer)->m_fbAllocated = true;
            m_framebuffer->m_size              = buffer->size;
            m_framebuffer->m_drmFormat         = dma.format;
            m_framebuffer->bind();
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex->m_texID, 0);

            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                GLFB(m_framebuffer)->m_tex     = tex;
                GLFB(m_framebuffer)->m_tempBuf = false;
                m_listeners.destroyBuffer      = buffer->events.destroy.listen([this] { Render::renderer()->onRenderbufferDestroy(this); });
                m_good                         = true;
                return;
            }

            m_framebuffer->release();
            m_framebuffer.reset();
        }
        tex.reset();

        m_image = Render::GL::gl()->createEGLImage(dma);
        if (m_image == EGL_NO_IMAGE_KHR) {
            LOG(Log::ERR, "rb: createEGLImage fallback failed");
            return;
        }
    }

    glGenRenderbuffers(1, &m_rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, m_rbo);
    Render::GL::gl()->m_proc.glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, m_image);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);

    m_framebuffer = makeShared<CGLFramebuffer>();
    glGenFramebuffers(1, &GLFB(m_framebuffer)->m_fb);
    GLFB(m_framebuffer)->m_fbAllocated = true;
    m_framebuffer->m_size              = buffer->size;
    m_framebuffer->m_drmFormat         = dma.format;
    m_framebuffer->bind();
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_rbo);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        LOG(Log::ERR, "rbo: glCheckFramebufferStatus failed");
        return;
    }

    m_listeners.destroyBuffer = buffer->events.destroy.listen([this] { Render::renderer()->onRenderbufferDestroy(this); });

    m_good = true;
}

void CGLRenderbuffer::bind() {
    Render::GL::gl()->makeEGLCurrent();
    m_framebuffer->bind();
}

void CGLRenderbuffer::unbind() {
    GLFB(m_framebuffer)->unbind();
}
