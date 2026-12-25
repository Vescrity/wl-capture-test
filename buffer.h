#pragma once
#include "linux-dmabuf.h"
#include <QImage>
#include <QMap>
#include <QSet>
#include <gbm.h>
#include <memory>
#include <wayland-client.h>

struct Constraints {
    QSize size;
    QSet<uint32_t> shm;
    QMap<uint32_t, QList<uint64_t>> dma;
    dev_t device = 0;
};

struct Buffer {
    Buffer() = default;
    Buffer(const Buffer &) = delete;
    ~Buffer();
    wl_buffer *handle = nullptr;
    QImage image;
    void *mapping = nullptr;
    int length = 0;
    gbm_device *device = nullptr;
    gbm_bo *bo = nullptr;
    QString info;
    QString allocateShm(wl_shm *, const Constraints &);
    QString allocateDma(wl_display *, zwp_linux_dmabuf_v1 *, const Constraints &);
};
