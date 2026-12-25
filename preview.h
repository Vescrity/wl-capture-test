#pragma once
#include "buffer.h"
#include <QOpenGLFunctions>
#include <QOpenGLTextureBlitter>
#include <QOpenGLWidget>

class Preview : public QOpenGLWidget, protected QOpenGLFunctions {
    std::shared_ptr<Buffer> current;
    QOpenGLTextureBlitter blitter;
    GLuint texture = 0;
    QString importTexture(gbm_bo *);
    void initializeGL() override;
    void paintGL() override;

  public:
    ~Preview() override;
    bool overlay = true, fill = true, actual = false;
    QList<QRect> rects;
    QSize pixels;
    unsigned transform = 0;
    QString present(std::shared_ptr<Buffer>);
};
