# wl-capture-test

Qt 6 Wayland 窗口捕获测试客户端。直接使用 `ext-foreign-toplevel-list-v1`、`ext-image-capture-source-v1` 和 `ext-image-copy-capture-v1`，不依赖 Portal 或 PipeWire，不写视频文件。

## 构建

需要 C++20、CMake、pkg-config、Qt 6 Widgets/OpenGLWidgets、wayland-client、wayland-scanner、wayland-protocols（含上述 staging XML 和 stable/linux-dmabuf）、GBM、libdrm、EGL。运行时需要 Qt Wayland 插件和 OpenGL 上下文。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j4
ctest --test-dir build --output-on-failure
QT_QPA_PLATFORM=wayland ./build/wl-capture-test
```

捕获连接使用当前 `WAYLAND_DISPLAY`。按标题、app_id 或标识符筛选窗口，选定后选择缓冲类型、是否捕获鼠标，点击开始。切换目标会停止当前会话。窗口列表自动更新。静止窗口可能没有下一帧；单帧模式也会等待内容变化。

## 读数

- 暂停冻结当前预览，单帧显示下一帧。默认缩放适应，1:1 按物理像素居中，超出视口部分会裁切。
- 表格保留每次 `frame.damage` 的原始缓冲像素坐标。红框随画面变换，覆盖率按裁剪到缓冲区后的矩形并集计算。首帧通常覆盖整个缓冲区。
- `damage_buffer` 是客户端提交的更新请求。累积模式下两个缓冲区首次使用都请求全量更新，之后提交该缓冲区上次使用后错过的变化。全量模式每次请求整帧。切换策略对下一次提交生效。
- FPS 按已显示给预览控件的帧数定期估算，静止时保留上次值。Δ 使用协议提供的相邻 presentation time。逐帧日志默认关闭，日志保留最近 500 行。
- SHM 支持常用 32 位 RGB 格式和 RGB565。DMA-BUF 使用会话指定的 DRM 设备、GBM 和 EGLImage，支持常用 RGB 格式，需要驱动支持对应的格式及 modifier。失败显示错误，不自动切换缓冲类型。
