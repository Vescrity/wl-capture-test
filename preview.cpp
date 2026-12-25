#include "preview.h"
#include "damage.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <QPainter>
#include <drm_fourcc.h>
#include <unistd.h>

void Preview::initializeGL() {
    initializeOpenGLFunctions();
}

Preview::~Preview() {
    if (!isValid())
        return;
    makeCurrent();
    if (texture)
        glDeleteTextures(1, &texture);
    blitter.destroy();
    doneCurrent();
}

QString Preview::importTexture(gbm_bo *bo) {
    auto display = eglGetCurrentDisplay();
    auto create = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
    auto destroy = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
    using Target = void (*)(GLenum, void *);
    auto target = reinterpret_cast<Target>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    if (!display || !create || !destroy || !target || !context()->hasExtension("GL_OES_EGL_image"))
        return "当前 Qt OpenGL 上下文不支持 EGLImage";
    if (!blitter.isCreated() && !blitter.create())
        return "纹理着色器创建失败";
    QList<EGLint> attrs{EGL_WIDTH,
                        int(gbm_bo_get_width(bo)),
                        EGL_HEIGHT,
                        int(gbm_bo_get_height(bo)),
                        EGL_LINUX_DRM_FOURCC_EXT,
                        int(gbm_bo_get_format(bo))};
    auto mod = gbm_bo_get_modifier(bo);
    bool explicitMods = QByteArray(eglQueryString(display, EGL_EXTENSIONS))
                            .split(' ')
                            .contains("EGL_EXT_image_dma_buf_import_modifiers");
    if (!explicitMods && mod != DRM_FORMAT_MOD_INVALID && mod != DRM_FORMAT_MOD_LINEAR)
        return "EGL 不支持 DMA-BUF modifier";
    QList<int> fds;
    for (int p = 0; p < gbm_bo_get_plane_count(bo); ++p) {
        int fd = gbm_bo_get_fd_for_plane(bo, p);
        fds << fd;
        int key = p == 3 ? EGL_DMA_BUF_PLANE3_FD_EXT : EGL_DMA_BUF_PLANE0_FD_EXT + 3 * p;
        attrs.append({key, fd, key + 1, int(gbm_bo_get_offset(bo, p)), key + 2,
                      int(gbm_bo_get_stride_for_plane(bo, p))});
        if (explicitMods && mod != DRM_FORMAT_MOD_INVALID)
            attrs.append({EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT + 2 * p, int(mod),
                          EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT + 2 * p, int(mod >> 32)});
    }
    attrs << EGL_NONE;
    auto image = create(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attrs.data());
    for (int fd : fds)
        ::close(fd);
    if (!image)
        return QString("eglCreateImageKHR 失败: 0x%1").arg(eglGetError(), 0, 16);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    target(GL_TEXTURE_2D, image);
    auto error = glGetError();
    glBindTexture(GL_TEXTURE_2D, 0);
    destroy(display, image);
    if (error)
        return QString("EGLImage 绑定失败: 0x%1").arg(error, 0, 16);
    return {};
}

QString Preview::present(std::shared_ptr<Buffer> b) {
    if (b && !isValid())
        return "预览 OpenGL 上下文不可用";
    QString error;
    if (texture || (b && b->bo)) {
        makeCurrent();
        if (texture) {
            glFinish();
            glDeleteTextures(1, &texture);
            texture = 0;
        }
        if (b && b->bo)
            error = importTexture(b->bo);
        doneCurrent();
    }
    current = std::move(b);
    update();
    return error;
}

void Preview::paintGL() {
    glClearColor(.08f, .09f, .11f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!current)
        return;
    auto t = bufferTransform(pixels, transform);
    QSizeF logical = t.mapRect(QRectF(QPointF(), pixels)).size();
    double scale =
        actual ? 1 / devicePixelRatioF() : std::min(width() / logical.width(), height() / logical.height());
    t *= QTransform::fromScale(scale, scale);
    t *= QTransform::fromTranslate((width() - logical.width() * scale) / 2,
                                   (height() - logical.height() * scale) / 2);
    if (texture) {
        QMatrix4x4 ndc;
        ndc.translate(-1, 1);
        ndc.scale(2.f / width(), -2.f / height());
        QMatrix4x4 model(t);
        model.scale(pixels.width() / 2.f, pixels.height() / 2.f);
        model.translate(1, 1);
        glDisable(GL_BLEND);
        blitter.bind();
        blitter.blit(texture, ndc * model, QOpenGLTextureBlitter::OriginBottomLeft);
        blitter.release();
    }
    QPainter painter(this);
    painter.setTransform(t);
    if (!texture) {
        auto &im = current->image;
        painter.drawImage(QPoint(),
                          QImage(im.constBits(), im.width(), im.height(), im.bytesPerLine(), im.format()));
    }
    if (!overlay)
        return;
    QPen pen(QColor(255, 40, 40), fill ? 1 : 2);
    pen.setCosmetic(true);
    painter.setPen(pen);
    if (fill)
        painter.setBrush(QColor(255, 0, 0, 102));
    for (auto r : rects)
        painter.drawRect(QRectF(r));
}
