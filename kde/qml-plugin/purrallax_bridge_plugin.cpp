// SPDX-License-Identifier: MIT
// Thin Qt6 Quick plugin bridging Blood purrallax-video straight into Plasma 6 DesktopView:
// - Primary path: zero-copy DRM PRIME 2 NV12 DMA-BUF (SCM_RIGHTS) -> 2-plane EGLImage
//   (DRM_FORMAT_R8 + DRM_FORMAT_GR88) -> tiny GPU NV12->RGBA pass -> standard GL_TEXTURE_2D
//   wrapped via QSGOpenGLTexture::fromNative().
//   Works reliably on Desktop OpenGL 4.6 Core Profile AND OpenGL ES 3.x with zero qsb,
//   zero QtMultimedia, zero FFmpeg, and zero CPU pixel copies inside plasmashell.
// - Fallback path: double-buffered memfd BGRA when running software decode.

#include <QImage>
#include <QMutex>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QSocketNotifier>
#include <QString>
#include <QtQml>
#include <QDebug>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <libdrm/drm_fourcc.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using PurrGlEGLImageTargetFn = void (*)(GLenum target, void *image);

namespace {

constexpr uint32_t kFrameMagic = 0x50555252u; // "PURR"
constexpr uint32_t kMsgInit = 1u;
constexpr uint32_t kMsgFrame = 2u;
constexpr uint32_t kMsgDmabuf = 3u;

struct FeedMsg {
    uint32_t magic;
    uint32_t kind;        // kMsgInit, kMsgFrame, or kMsgDmabuf
    uint32_t w;
    uint32_t h;
    uint32_t stride;      // row bytes for INIT; slot (0/1) for FRAME; fourcc for DMABUF
    uint32_t seq;
    uint32_t num_objs;
    uint32_t num_planes;
    uint32_t offsets[4];
    uint32_t pitches[4];
    uint32_t obj_idx[4];
    uint32_t mod_lo[4];
    uint32_t mod_hi[4];
};

struct PendingDmabuf {
    bool valid = false;
    FeedMsg meta{};
    int fds[4] = {-1, -1, -1, -1};
    int numFds = 0;

    void clear() {
        for (int i = 0; i < 4; ++i) {
            if (fds[i] >= 0) {
                ::close(fds[i]);
                fds[i] = -1;
            }
        }
        numFds = 0;
        valid = false;
    }
};

QString resolveSocketPath() {
    const char *xdg = std::getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0')
        return QString::fromLocal8Bit(xdg) + "/purrallax-frame.sock";
    return QStringLiteral("/tmp/purrallax-frame-%1.sock").arg(static_cast<long>(::getuid()));
}

const char *kVertCore = R"(
#version 150 core
in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = vec2(aPos.x * 0.5 + 0.5, aPos.y * 0.5 + 0.5);
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

const char *kFragCore = R"(
#version 150 core
in vec2 vUv;
out vec4 fragColor;
uniform sampler2D uY;
uniform sampler2D uUV;
void main() {
    float y = (texture(uY, vUv).r - 0.0627451) * 1.1643836;
    vec2 uv = texture(uUV, vUv).rg - vec2(0.5, 0.5);
    float r = y + 1.7927411 * uv.y;
    float g = y - 0.2132486 * uv.x - 0.5329093 * uv.y;
    float b = y + 2.1124018 * uv.x;
    fragColor = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);
}
)";

const char *kVertES = R"(
#version 300 es
in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = vec2(aPos.x * 0.5 + 0.5, aPos.y * 0.5 + 0.5);
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

const char *kFragES = R"(
#version 300 es
precision mediump float;
in vec2 vUv;
out vec4 fragColor;
uniform sampler2D uY;
uniform sampler2D uUV;
void main() {
    float y = (texture(uY, vUv).r - 0.0627451) * 1.1643836;
    vec2 uv = texture(uUV, vUv).rg - vec2(0.5, 0.5);
    float r = y + 1.7927411 * uv.y;
    float g = y - 0.2132486 * uv.x - 0.5329093 * uv.y;
    float b = y + 2.1124018 * uv.x;
    fragColor = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);
}
)";

} // namespace

class PurrallaxVideoItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(QString fillMode READ fillMode WRITE setFillMode NOTIFY fillModeChanged)
    Q_PROPERTY(bool hasFrame READ hasFrame NOTIFY hasFrameChanged)

public:
    explicit PurrallaxVideoItem(QQuickItem *parent = nullptr)
        : QQuickItem(parent) {
        setFlag(ItemHasContents, true);
        startServer();
    }

    ~PurrallaxVideoItem() override {
        closeClient();
        delete m_acceptNotifier;
        m_acceptNotifier = nullptr;
        if (m_listenFd >= 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
        }
        if (!m_sockPath.isEmpty())
            ::unlink(m_sockPath.toLocal8Bit().constData());
        {
            QMutexLocker lock(&m_mutex);
            m_pendingDma.clear();
        }
        unmapShm();
        delete m_texWrapper;
        m_texWrapper = nullptr;
        delete m_prog;
        m_prog = nullptr;
    }

    QString fillMode() const { return m_fillMode; }
    void setFillMode(const QString &mode) {
        const QString m = mode.toLower();
        if (m_fillMode == m)
            return;
        m_fillMode = m;
        emit fillModeChanged();
        update();
    }

    bool hasFrame() const { return m_hasFrame; }

signals:
    void fillModeChanged();
    void hasFrameChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override {
        auto *node = static_cast<QSGSimpleTextureNode *>(oldNode);
        if (!window())
            return node;

        // 1. Primary zero-copy DMA-BUF NV12 path (2-plane EGLImage -> GPU NV12->RGBA GL_TEXTURE_2D).
        PendingDmabuf dma;
        bool tryDma = false;
        {
            QMutexLocker lock(&m_mutex);
            if (m_pendingDma.valid) {
                dma = m_pendingDma;
                m_pendingDma = PendingDmabuf{};
                tryDma = true;
            }
        }

        if (tryDma) {
            const bool ok = renderDmabufToRgba(dma);
            dma.clear();
            if (ok) {
                if (!m_hasFrame) {
                    m_hasFrame = true;
                    QMetaObject::invokeMethod(this, [this]() { emit hasFrameChanged(); }, Qt::QueuedConnection);
                }
                if (!node) {
                    node = new QSGSimpleTextureNode();
                    node->setFiltering(QSGTexture::Linear);
                    node->setOwnsTexture(false);
                }
                const QSize sz(static_cast<int>(m_dmaW), static_cast<int>(m_dmaH));
                if (!m_texWrapper || m_texWrapperSize != sz) {
                    delete m_texWrapper;
                    m_texWrapper = QNativeInterface::QSGOpenGLTexture::fromNative(
                        m_rgbaTex, window(), sz, QQuickWindow::TextureIsOpaque
                    );
                    m_texWrapperSize = sz;
                    m_usingDma = true;
                }
                if (m_texWrapper) {
                    node->setTexture(m_texWrapper);
                    node->setOwnsTexture(false);
                    node->markDirty(QSGNode::DirtyMaterial);
                    applyGeometry(node, sz.width(), sz.height());
                    return node;
                }
            }
        }

        if (m_usingDma && node && m_texWrapper) {
            applyGeometry(node, m_texWrapperSize.width(), m_texWrapperSize.height());
            return node;
        }

        // 2. Fallback: memfd BGRA software-decode frame.
        uint8_t *slotPtr = nullptr;
        int fw = 0, fh = 0, fstride = 0;
        uint32_t seq = 0;
        {
            QMutexLocker lock(&m_mutex);
            if (!m_shmPtr || m_w <= 0 || m_h <= 0 || m_stride <= 0)
                return node;
            const size_t slotBytes = static_cast<size_t>(m_stride) * static_cast<size_t>(m_h);
            const size_t off = static_cast<size_t>(m_curSlot & 1u) * slotBytes;
            if (off + slotBytes > m_shmSize)
                return node;
            slotPtr = m_shmPtr + off;
            fw = m_w;
            fh = m_h;
            fstride = m_stride;
            seq = m_seq;
        }

        if (!m_hasFrame) {
            m_hasFrame = true;
            QMetaObject::invokeMethod(this, [this]() { emit hasFrameChanged(); }, Qt::QueuedConnection);
        }

        if (!node) {
            node = new QSGSimpleTextureNode();
            node->setFiltering(QSGTexture::Linear);
            node->setOwnsTexture(true);
        }

        if (m_usingDma) {
            delete m_texWrapper;
            m_texWrapper = nullptr;
            m_usingDma = false;
            node->setOwnsTexture(true);
        }

        if (seq != m_uploadedSeq || !node->texture()) {
            const QImage img(slotPtr, fw, fh, fstride, QImage::Format_RGB32);
            QSGTexture *tex = window()->createTextureFromImage(img);
            if (tex) {
                node->setTexture(tex);
                node->markDirty(QSGNode::DirtyMaterial);
                m_uploadedSeq = seq;
            }
        }
        applyGeometry(node, fw, fh);
        return node;
    }

private:
    bool ensureEglProcs() {
        if (!m_createImage)
            m_createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
        if (!m_destroyImage)
            m_destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        if (!m_glTarget)
            m_glTarget = reinterpret_cast<PurrGlEGLImageTargetFn>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        return m_createImage && m_destroyImage && m_glTarget;
    }

    bool ensureGlPipeline(QOpenGLContext *ctx, QOpenGLFunctions *f, uint32_t w, uint32_t h) {
        if (!m_prog) {
            m_prog = new QOpenGLShaderProgram();
            const bool isES = ctx->isOpenGLES();
            if (!m_prog->addShaderFromSourceCode(QOpenGLShader::Vertex, isES ? kVertES : kVertCore) ||
                !m_prog->addShaderFromSourceCode(QOpenGLShader::Fragment, isES ? kFragES : kFragCore) ||
                !m_prog->link()) {
                qWarning() << "purrallax-bridge: NV12 shader error:" << m_prog->log();
                delete m_prog;
                m_prog = nullptr;
                return false;
            }
            m_uYLoc = m_prog->uniformLocation("uY");
            m_uUVLoc = m_prog->uniformLocation("uUV");
            m_aPosLoc = m_prog->attributeLocation("aPos");
        }
        if (!m_vbo) {
            const float quad[8] = { -1.f, -1.f,  1.f, -1.f,  -1.f, 1.f,  1.f, 1.f };
            f->glGenBuffers(1, &m_vbo);
            f->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            f->glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
            f->glBindBuffer(GL_ARRAY_BUFFER, 0);
        }
        if (!m_vao && !ctx->isOpenGLES()) {
            using GenVaoFn = void (*)(GLsizei, GLuint *);
            auto genVao = reinterpret_cast<GenVaoFn>(ctx->getProcAddress("glGenVertexArrays"));
            if (genVao)
                genVao(1, &m_vao);
        }
        if (!m_texY) f->glGenTextures(1, &m_texY);
        if (!m_texUV) f->glGenTextures(1, &m_texUV);

        if (!m_rgbaTex || !m_fbo || m_dmaW != w || m_dmaH != h) {
            if (!m_rgbaTex) f->glGenTextures(1, &m_rgbaTex);
            f->glBindTexture(GL_TEXTURE_2D, m_rgbaTex);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                            0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            if (!m_fbo) f->glGenFramebuffers(1, &m_fbo);
            f->glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
            f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_rgbaTex, 0);
            const GLenum status = f->glCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (status != GL_FRAMEBUFFER_COMPLETE) {
                qWarning() << "purrallax-bridge: FBO incomplete:" << Qt::hex << status;
                return false;
            }
            m_dmaW = w;
            m_dmaH = h;
        }
        return true;
    }

    EGLImageKHR createPlaneImage(EGLDisplay dpy, uint32_t w, uint32_t h, uint32_t fourcc,
                                 int fd, uint32_t offset, uint32_t pitch,
                                 uint32_t modLo, uint32_t modHi) {
        EGLint attrs[20];
        int a = 0;
        attrs[a++] = EGL_WIDTH;
        attrs[a++] = static_cast<EGLint>(w);
        attrs[a++] = EGL_HEIGHT;
        attrs[a++] = static_cast<EGLint>(h);
        attrs[a++] = EGL_LINUX_DRM_FOURCC_EXT;
        attrs[a++] = static_cast<EGLint>(fourcc);
        attrs[a++] = EGL_DMA_BUF_PLANE0_FD_EXT;
        attrs[a++] = fd;
        attrs[a++] = EGL_DMA_BUF_PLANE0_OFFSET_EXT;
        attrs[a++] = static_cast<EGLint>(offset);
        attrs[a++] = EGL_DMA_BUF_PLANE0_PITCH_EXT;
        attrs[a++] = static_cast<EGLint>(pitch);
        if (modLo != 0 || modHi != 0) {
            attrs[a++] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
            attrs[a++] = static_cast<EGLint>(modLo);
            attrs[a++] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
            attrs[a++] = static_cast<EGLint>(modHi);
        }
        attrs[a++] = EGL_NONE;
        return m_createImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attrs);
    }

    bool renderDmabufToRgba(const PendingDmabuf &dma) {
        QOpenGLContext *ctx = QOpenGLContext::currentContext();
        if (!ctx || !ensureEglProcs()) {
            if (!m_warnedOnce) {
                qWarning() << "purrallax-bridge: missing GL context or EGLImage procs";
                m_warnedOnce = true;
            }
            return false;
        }
        EGLDisplay dpy = eglGetCurrentDisplay();
        if (dpy == EGL_NO_DISPLAY)
            return false;
        const FeedMsg &m = dma.meta;
        if (m.w == 0 || m.h == 0 || m.num_planes < 2 || dma.numFds < 1)
            return false;

        const int oi0 = static_cast<int>(m.obj_idx[0]);
        const int oi1 = static_cast<int>(m.obj_idx[1]);
        if (oi0 < 0 || oi0 >= dma.numFds || oi1 < 0 || oi1 >= dma.numFds)
            return false;

        EGLImageKHR imgY = createPlaneImage(dpy, m.w, m.h, DRM_FORMAT_R8,
                                            dma.fds[oi0], m.offsets[0], m.pitches[0],
                                            m.mod_lo[0], m.mod_hi[0]);
        if (imgY == EGL_NO_IMAGE_KHR) {
            if (!m_warnedOnce) {
                qWarning() << "purrallax-bridge: EGLImage Y failed err=" << Qt::hex << eglGetError();
                m_warnedOnce = true;
            }
            return false;
        }
        EGLImageKHR imgUV = createPlaneImage(dpy, m.w / 2, m.h / 2, DRM_FORMAT_GR88,
                                             dma.fds[oi1], m.offsets[1], m.pitches[1],
                                             m.mod_lo[1], m.mod_hi[1]);
        if (imgUV == EGL_NO_IMAGE_KHR) {
            m_destroyImage(dpy, imgY);
            if (!m_warnedOnce) {
                qWarning() << "purrallax-bridge: EGLImage UV failed err=" << Qt::hex << eglGetError();
                m_warnedOnce = true;
            }
            return false;
        }

        QOpenGLFunctions *f = ctx->functions();
        // Save Qt Quick GL state so we never disturb plasmashell rendering.
        GLint prevFbo = 0, prevProg = 0, prevActive = 0, prevTex2d = 0, prevVbo = 0, prevVao = 0;
        GLint prevVp[4] = {0, 0, 0, 0};
        GLboolean prevBlend = GL_FALSE, prevDepth = GL_FALSE, prevScissor = GL_FALSE;
        f->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
        f->glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
        f->glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
        f->glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2d);
        f->glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);
        f->glGetIntegerv(GL_VIEWPORT, prevVp);
        prevBlend = f->glIsEnabled(GL_BLEND);
        prevDepth = f->glIsEnabled(GL_DEPTH_TEST);
        prevScissor = f->glIsEnabled(GL_SCISSOR_TEST);

        using BindVaoFn = void (*)(GLuint);
        auto bindVao = !ctx->isOpenGLES() ? reinterpret_cast<BindVaoFn>(ctx->getProcAddress("glBindVertexArray")) : nullptr;
        if (bindVao)
            f->glGetIntegerv(0x85B5 /* GL_VERTEX_ARRAY_BINDING */, &prevVao);

        const bool ok = ensureGlPipeline(ctx, f, m.w, m.h);
        if (ok) {
            f->glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
            f->glViewport(0, 0, static_cast<GLsizei>(m.w), static_cast<GLsizei>(m.h));
            f->glDisable(GL_BLEND);
            f->glDisable(GL_DEPTH_TEST);
            f->glDisable(GL_SCISSOR_TEST);

            f->glActiveTexture(GL_TEXTURE0);
            f->glBindTexture(GL_TEXTURE_2D, m_texY);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_glTarget(GL_TEXTURE_2D, imgY);

            f->glActiveTexture(GL_TEXTURE1);
            f->glBindTexture(GL_TEXTURE_2D, m_texUV);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_glTarget(GL_TEXTURE_2D, imgUV);

            m_prog->bind();
            m_prog->setUniformValue(m_uYLoc, 0);
            m_prog->setUniformValue(m_uUVLoc, 1);

            if (bindVao && m_vao)
                bindVao(m_vao);
            f->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            f->glEnableVertexAttribArray(m_aPosLoc);
            f->glVertexAttribPointer(m_aPosLoc, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            f->glDisableVertexAttribArray(m_aPosLoc);
            m_prog->release();
        }

        // Restore Qt Quick GL state.
        if (bindVao)
            bindVao(static_cast<GLuint>(prevVao));
        f->glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevVbo));
        f->glActiveTexture(static_cast<GLenum>(prevActive));
        f->glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex2d));
        f->glUseProgram(static_cast<GLuint>(prevProg));
        f->glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
        f->glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
        if (prevBlend) f->glEnable(GL_BLEND); else f->glDisable(GL_BLEND);
        if (prevDepth) f->glEnable(GL_DEPTH_TEST); else f->glDisable(GL_DEPTH_TEST);
        if (prevScissor) f->glEnable(GL_SCISSOR_TEST); else f->glDisable(GL_SCISSOR_TEST);

        m_destroyImage(dpy, imgY);
        m_destroyImage(dpy, imgUV);
        return ok;
    }

    void applyGeometry(QSGSimpleTextureNode *node, int fw, int fh) {
        const qreal iw = width();
        const qreal ih = height();
        if (iw <= 0 || ih <= 0 || fw <= 0 || fh <= 0)
            return;
        const qreal srcAspect = static_cast<qreal>(fw) / static_cast<qreal>(fh);
        const qreal dstAspect = iw / ih;
        QRectF target(0, 0, iw, ih);
        QRectF srcRect(0, 0, fw, fh);

        if (m_fillMode == QLatin1String("fit")) {
            if (srcAspect > dstAspect) {
                const qreal th = iw / srcAspect;
                target = QRectF(0, (ih - th) * 0.5, iw, th);
            } else {
                const qreal tw = ih * srcAspect;
                target = QRectF((iw - tw) * 0.5, 0, tw, ih);
            }
        } else if (m_fillMode == QLatin1String("center")) {
            const qreal tw = qMin<qreal>(fw, iw);
            const qreal th = qMin<qreal>(fh, ih);
            target = QRectF((iw - tw) * 0.5, (ih - th) * 0.5, tw, th);
            srcRect = QRectF((fw - tw) * 0.5, (fh - th) * 0.5, tw, th);
        } else {
            if (srcAspect > dstAspect) {
                const qreal sw = fh * dstAspect;
                srcRect = QRectF((fw - sw) * 0.5, 0, sw, fh);
            } else {
                const qreal sh = fw / dstAspect;
                srcRect = QRectF(0, (fh - sh) * 0.5, fw, sh);
            }
        }
        node->setSourceRect(srcRect);
        node->setRect(target);
    }

    void unmapShm() {
        QMutexLocker lock(&m_mutex);
        if (m_shmPtr && m_shmPtr != MAP_FAILED) {
            ::munmap(m_shmPtr, m_shmSize);
            m_shmPtr = nullptr;
        }
        m_shmSize = 0;
        if (m_shmFd >= 0) {
            ::close(m_shmFd);
            m_shmFd = -1;
        }
        m_w = 0;
        m_h = 0;
        m_stride = 0;
    }

    void closeClient() {
        delete m_readNotifier;
        m_readNotifier = nullptr;
        if (m_clientFd >= 0) {
            ::close(m_clientFd);
            m_clientFd = -1;
        }
    }

    void startServer() {
        m_sockPath = resolveSocketPath();
        const QByteArray rawPath = m_sockPath.toLocal8Bit();
        ::unlink(rawPath.constData());

        const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return;

        struct sockaddr_un addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        if (static_cast<size_t>(rawPath.size()) >= sizeof(addr.sun_path)) {
            ::close(fd);
            return;
        }
        std::strcpy(addr.sun_path, rawPath.constData());

        if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0 ||
            ::listen(fd, 2) < 0) {
            ::close(fd);
            return;
        }
        m_listenFd = fd;
        m_acceptNotifier = new QSocketNotifier(m_listenFd, QSocketNotifier::Read, this);
        connect(m_acceptNotifier, &QSocketNotifier::activated, this, &PurrallaxVideoItem::onAccept);
    }

    void onAccept() {
        while (m_listenFd >= 0) {
            const int cfd = ::accept4(m_listenFd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (cfd < 0)
                break;
            closeClient();
            m_clientFd = cfd;
            m_readNotifier = new QSocketNotifier(m_clientFd, QSocketNotifier::Read, this);
            connect(m_readNotifier, &QSocketNotifier::activated, this, &PurrallaxVideoItem::onRead);
        }
    }

    void onRead() {
        if (m_clientFd < 0)
            return;
        bool needUpdate = false;

        while (true) {
            FeedMsg pkt;
            std::memset(&pkt, 0, sizeof(pkt));
            char cmsgBuf[CMSG_SPACE(sizeof(int) * 4)];
            std::memset(cmsgBuf, 0, sizeof(cmsgBuf));

            struct iovec iov;
            iov.iov_base = &pkt;
            iov.iov_len = sizeof(pkt);

            struct msghdr msg;
            std::memset(&msg, 0, sizeof(msg));
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cmsgBuf;
            msg.msg_controllen = sizeof(cmsgBuf);

            const ssize_t n = ::recvmsg(m_clientFd, &msg, MSG_DONTWAIT);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    break;
                closeClient();
                break;
            }
            if (n == 0) {
                closeClient();
                break;
            }

            int fds[4] = {-1, -1, -1, -1};
            int numFds = 0;
            for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm != nullptr; cm = CMSG_NXTHDR(&msg, cm)) {
                if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                    const int cnt = static_cast<int>((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
                    const int *data = reinterpret_cast<const int *>(CMSG_DATA(cm));
                    for (int i = 0; i < cnt && numFds < 4; ++i)
                        fds[numFds++] = data[i];
                }
            }

            if (n != static_cast<ssize_t>(sizeof(pkt)) || pkt.magic != kFrameMagic) {
                for (int i = 0; i < numFds; ++i) ::close(fds[i]);
                continue;
            }

            if (pkt.kind == kMsgDmabuf && numFds >= 1) {
                QMutexLocker lock(&m_mutex);
                m_pendingDma.clear();
                m_pendingDma.meta = pkt;
                m_pendingDma.numFds = numFds;
                for (int i = 0; i < numFds; ++i)
                    m_pendingDma.fds[i] = fds[i];
                m_pendingDma.valid = true;
                needUpdate = true;
            } else if (pkt.kind == kMsgInit && numFds >= 1) {
                const int passedFd = fds[0];
                for (int i = 1; i < numFds; ++i) ::close(fds[i]);
                const size_t totalBytes = static_cast<size_t>(pkt.stride) * static_cast<size_t>(pkt.h) * 2u;
                if (totalBytes > 0 && pkt.w > 0 && pkt.h > 0 && pkt.w <= 4096 && pkt.h <= 4096) {
                    void *map = ::mmap(nullptr, totalBytes, PROT_READ, MAP_SHARED, passedFd, 0);
                    if (map != MAP_FAILED) {
                        unmapShm();
                        QMutexLocker lock(&m_mutex);
                        m_shmFd = passedFd;
                        m_shmPtr = static_cast<uint8_t *>(map);
                        m_shmSize = totalBytes;
                        m_w = static_cast<int>(pkt.w);
                        m_h = static_cast<int>(pkt.h);
                        m_stride = static_cast<int>(pkt.stride);
                        m_uploadedSeq = 0;
                    } else {
                        ::close(passedFd);
                    }
                } else {
                    ::close(passedFd);
                }
            } else if (pkt.kind == kMsgFrame) {
                for (int i = 0; i < numFds; ++i) ::close(fds[i]);
                QMutexLocker lock(&m_mutex);
                if (m_shmPtr && pkt.w == static_cast<uint32_t>(m_w) &&
                    pkt.h == static_cast<uint32_t>(m_h)) {
                    m_curSlot = pkt.stride & 1u;
                    m_seq = pkt.seq;
                    needUpdate = true;
                }
            } else {
                for (int i = 0; i < numFds; ++i) ::close(fds[i]);
            }
        }

        if (needUpdate)
            update();
    }

    int m_listenFd = -1;
    int m_clientFd = -1;
    int m_shmFd = -1;
    QString m_sockPath;
    QSocketNotifier *m_acceptNotifier = nullptr;
    QSocketNotifier *m_readNotifier = nullptr;

    QMutex m_mutex;
    PendingDmabuf m_pendingDma;
    uint8_t *m_shmPtr = nullptr;
    size_t m_shmSize = 0;
    int m_w = 0;
    int m_h = 0;
    int m_stride = 0;
    uint32_t m_curSlot = 0;
    uint32_t m_seq = 0;
    uint32_t m_uploadedSeq = 0;
    bool m_hasFrame = false;
    bool m_warnedOnce = false;
    QString m_fillMode = QStringLiteral("fill");

    PFNEGLCREATEIMAGEKHRPROC m_createImage = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC m_destroyImage = nullptr;
    PurrGlEGLImageTargetFn m_glTarget = nullptr;
    QOpenGLShaderProgram *m_prog = nullptr;
    int m_uYLoc = -1;
    int m_uUVLoc = -1;
    int m_aPosLoc = -1;
    GLuint m_vbo = 0;
    GLuint m_vao = 0;
    GLuint m_texY = 0;
    GLuint m_texUV = 0;
    GLuint m_rgbaTex = 0;
    GLuint m_fbo = 0;
    uint32_t m_dmaW = 0;
    uint32_t m_dmaH = 0;
    QSGTexture *m_texWrapper = nullptr;
    QSize m_texWrapperSize;
    bool m_usingDma = false;
};

class PurrallaxBridgePlugin : public QQmlExtensionPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)

public:
    void registerTypes(const char *uri) override {
        qmlRegisterType<PurrallaxVideoItem>(uri, 1, 0, "PurrallaxVideoItem");
    }
};

#include "purrallax_bridge_plugin.moc"
