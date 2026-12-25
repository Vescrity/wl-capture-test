#include "buffer.h"
#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

Buffer::~Buffer() {
    if (handle)
        wl_buffer_destroy(handle);
    image = {};
    if (mapping)
        munmap(mapping, length);
    if (bo)
        gbm_bo_destroy(bo);
    if (device) {
        int fd = gbm_device_get_fd(device);
        gbm_device_destroy(device);
        close(fd);
    }
}

QString Buffer::allocateShm(wl_shm *shm, const Constraints &c) {
    if (!shm)
        return "缺少 wl_shm";
    struct Format {
        uint32_t id;
        QImage::Format qt;
        const char *name;
    };
    const Format formats[] = {{WL_SHM_FORMAT_XRGB8888, QImage::Format_RGB32, "XRGB8888"},
                              {WL_SHM_FORMAT_ARGB8888, QImage::Format_ARGB32_Premultiplied, "ARGB8888"},
                              {WL_SHM_FORMAT_XBGR8888, QImage::Format_RGBX8888, "XBGR8888"},
                              {WL_SHM_FORMAT_ABGR8888, QImage::Format_RGBA8888_Premultiplied, "ABGR8888"},
                              {WL_SHM_FORMAT_RGB565, QImage::Format_RGB16, "RGB565"}};
    for (auto f : formats) {
        if (!c.shm.contains(f.id))
            continue;
        int w = c.size.width(), h = c.size.height();
        qint64 stride = (qint64(w) * (f.id == WL_SHM_FORMAT_RGB565 ? 2 : 4) + 3) & ~3LL;
        if (stride > INT_MAX / h)
            return "SHM 超出大小限制";
        length = stride * h;
        int fd = memfd_create("wl-capture", MFD_CLOEXEC);
        if (fd < 0)
            return strerror(errno);
        if (ftruncate(fd, length) < 0 ||
            (mapping = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
            QString err = strerror(errno);
            mapping = nullptr;
            close(fd);
            return err;
        }
        auto pool = wl_shm_create_pool(shm, fd, length);
        close(fd);
        handle = wl_shm_pool_create_buffer(pool, 0, w, h, stride, f.id);
        wl_shm_pool_destroy(pool);
        image = QImage(static_cast<uchar *>(mapping), w, h, stride, f.qt);
        info = QString("SHM · %1 · stride %2").arg(f.name).arg(stride);
        return {};
    }
    return "无可用 SHM 格式";
}

QString Buffer::allocateDma(wl_display *display, zwp_linux_dmabuf_v1 *dma, const Constraints &c) {
    if (!dma || c.dma.isEmpty())
        return "缺少 linux-dmabuf 或会话未提供 DMA-BUF 格式";
    drmDevicePtr drm = nullptr;
    if (!c.device || drmGetDeviceFromDevId(c.device, 0, &drm))
        return "无法解析会话的 DRM 设备";
    int node = (drm->available_nodes & (1 << DRM_NODE_RENDER)) ? DRM_NODE_RENDER : DRM_NODE_PRIMARY;
    QString path = drm->nodes[node];
    drmFreeDevice(&drm);
    int fd = open(qPrintable(path), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return path + ": " + strerror(errno);
    device = gbm_create_device(fd);
    if (!device) {
        close(fd);
        return "GBM 设备创建失败: " + path;
    }
    int w = c.size.width(), h = c.size.height();
    const uint32_t supported[] = {DRM_FORMAT_XRGB8888,    DRM_FORMAT_ARGB8888,    DRM_FORMAT_XBGR8888,
                                  DRM_FORMAT_ABGR8888,    DRM_FORMAT_XRGB2101010, DRM_FORMAT_ARGB2101010,
                                  DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010, DRM_FORMAT_RGB565};
    for (auto format : supported) {
        auto mods = c.dma.value(format);
        if (mods.empty())
            continue;
        bool implicit = mods.removeAll(DRM_FORMAT_MOD_INVALID);
        if (!mods.empty())
            bo = gbm_bo_create_with_modifiers2(device, w, h, format, mods.data(), mods.size(),
                                               GBM_BO_USE_RENDERING);
        uint64_t mod = DRM_FORMAT_MOD_INVALID;
        if (bo)
            mod = gbm_bo_get_modifier(bo);
        else if (implicit)
            bo = gbm_bo_create(device, w, h, format, GBM_BO_USE_RENDERING);
        if (!bo)
            continue;
        auto params = zwp_linux_dmabuf_v1_create_params(dma);
        QStringList strides;
        for (int p = 0; p < gbm_bo_get_plane_count(bo); ++p) {
            int plane = gbm_bo_get_fd_for_plane(bo, p);
            if (plane < 0) {
                zwp_linux_buffer_params_v1_destroy(params);
                return "GBM 导出失败";
            }
            auto stride = gbm_bo_get_stride_for_plane(bo, p);
            strides << QString::number(stride);
            zwp_linux_buffer_params_v1_add(params, plane, p, gbm_bo_get_offset(bo, p), stride, mod >> 32,
                                           uint32_t(mod));
            close(plane);
        }
        struct Reply {
            wl_buffer *buffer = nullptr;
            bool failed = false;
        } reply;
        static const zwp_linux_buffer_params_v1_listener listener = {
            [](void *d, auto *, wl_buffer *b) { static_cast<Reply *>(d)->buffer = b; },
            [](void *d, auto *) { static_cast<Reply *>(d)->failed = true; }};
        auto queue = wl_display_create_queue(display);
        wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(params), queue);
        zwp_linux_buffer_params_v1_add_listener(params, &listener, &reply);
        zwp_linux_buffer_params_v1_create(params, w, h, format, 0);
        int result = 0;
        while (!reply.buffer && !reply.failed && result >= 0)
            result = wl_display_dispatch_queue(display, queue);
        handle = reply.buffer;
        zwp_linux_buffer_params_v1_destroy(params);
        if (handle)
            wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(handle), nullptr);
        wl_event_queue_destroy(queue);
        if (result < 0)
            return "DMA-BUF 创建时连接中断";
        if (handle) {
            gbm_format_name_desc name;
            info = QString("DMA-BUF · %1\n%2 · stride %3\nmodifier %4")
                       .arg(path, gbm_format_get_name(format, &name), strides.join(","),
                            mod == DRM_FORMAT_MOD_INVALID ? QString("implicit")
                                                          : "0x" + QString::number(mod, 16));
            return {};
        }
        gbm_bo_destroy(bo);
        bo = nullptr;
    }
    return "DMA-BUF 分配或导入失败: " + path;
}
