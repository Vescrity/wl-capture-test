#pragma once
#include <QRegion>
#include <QTransform>

inline qint64 area(const QRegion &region) {
    qint64 sum = 0;
    for (auto r : region)
        sum += qint64(r.width()) * r.height();
    return sum;
}

inline QTransform bufferTransform(QSize s, unsigned transform) {
    QTransform t;
    // Undo the transform applied to the captured pixels; reflections are self-inverse.
    t.rotate((transform & 4 ? -90 : 90) * int(transform & 3));
    if (transform & 4)
        t.scale(-1, 1);
    auto origin = t.mapRect(QRectF(QPointF(), s)).topLeft();
    return t * QTransform::fromTranslate(-origin.x(), -origin.y());
}

struct DamageHistory {
    QRegion stale[2];
    void reset(QSize size) { stale[0] = stale[1] = QRect(QPoint(), size); }
    void ready(int index, const QRegion &changes) {
        stale[index] = {};
        stale[1 - index] |= changes;
    }
};
