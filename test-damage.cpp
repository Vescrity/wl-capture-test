#include "damage.h"
int main() {
    DamageHistory h;
    h.reset({100, 80});
    h.ready(0, QRect(0, 0, 100, 80));
    if (area(h.stale[1]) != 8000)
        return 1;
    QRegion r = QRegion(0, 0, 10, 10) | QRect(5, 0, 10, 10);
    h.ready(1, r);
    if (area(h.stale[0]) != 150 || !h.stale[1].isEmpty())
        return 2;
    h.ready(0, {});
    if (!h.stale[1].isEmpty())
        return 3;
    for (unsigned i = 0; i < 8; ++i) {
        auto t = bufferTransform({100, 80}, i);
        if (t.mapRect(QRect(0, 0, 100, 80)) != QRect(QPoint(), i % 2 ? QSize(80, 100) : QSize(100, 80)))
            return 4;
    }
}
