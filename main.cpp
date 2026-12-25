#include "damage.h"
#include "ext-foreign-toplevel-list.h"
#include "ext-image-capture-source.h"
#include "ext-image-copy-capture.h"
#include "preview.h"
#include <QtWidgets>

using Handle = ext_foreign_toplevel_handle_v1;
using Session = ext_image_copy_capture_session_v1;
using Frame = ext_image_copy_capture_frame_v1;
struct Window {
    QString title, app, id;
    QStandardItem *item = nullptr;
};
struct Result {
    QList<QRect> rects;
    unsigned transform = 0;
    quint64 time = 0;
};

class Client : public QWidget {
    QStandardItemModel windowModel;
    QSortFilterProxyModel filtered;
    QComboBox windows, mode, policy;
    QLineEdit filter;
    QCheckBox cursor{"捕获鼠标"}, showDamage{"显示 Damage"}, fill{"半透明填充"}, actual{"1:1"},
        verbose{"逐帧日志"};
    QPushButton start{"开始"}, pause{"暂停"}, step{"单帧"}, stop{"停止"};
    QLabel stats, state;
    QPlainTextEdit log;
    QTableWidget table{0, 4};
    Preview preview;
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_shm *shm = nullptr;
    zwp_linux_dmabuf_v1 *dma = nullptr;
    ext_foreign_toplevel_list_v1 *list = nullptr;
    ext_foreign_toplevel_image_capture_source_manager_v1 *sources = nullptr;
    ext_image_copy_capture_manager_v1 *manager = nullptr;
    QMap<Handle *, Window> entries;
    QSocketNotifier *reader = nullptr, *writer = nullptr;
    Session *session = nullptr;
    Frame *frame = nullptr;
    Constraints pending, constraints;
    std::shared_ptr<Buffer> buffers[2];
    DamageHistory history;
    Result result;
    int index = 0;
    bool paused = false, single = false, waiting = false, changed = false, disconnected = false;
    quint64 count = 0, lastTime = 0;
    QElapsedTimer timer;
    int frames = 0;
    double fps = 0;

    void message(QString text) {
        state.setText(text);
        log.appendPlainText(QTime::currentTime().toString("hh:mm:ss.zzz ") + text);
    }
    void controls() {
        start.setEnabled(!disconnected && !session && manager && sources && windows.currentIndex() >= 0);
        pause.setEnabled(session);
        pause.setText(paused ? "继续" : "暂停");
        step.setEnabled(session && paused && !single);
        stop.setEnabled(session);
        mode.setEnabled(!session);
        cursor.setEnabled(!session);
    }
    void setupUi() {
        setWindowTitle("Wayland 窗口捕获测试");
        resize(1140, 760);
        auto layout = new QVBoxLayout(this);
        auto top = new QHBoxLayout;
        filtered.setSourceModel(&windowModel);
        filtered.setFilterCaseSensitivity(Qt::CaseInsensitive);
        windows.setModel(&filtered);
        filter.setPlaceholderText("筛选标题 / app_id / ID");
        filter.setClearButtonEnabled(true);
        filter.setMaximumWidth(200);
        connect(&filter, &QLineEdit::textChanged, &filtered, &QSortFilterProxyModel::setFilterFixedString);
        top->addWidget(&filter);
        windows.setMinimumContentsLength(24);
        windows.setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        top->addWidget(&windows, 1);
        mode.addItems({"SHM", "DMA-BUF"});
        policy.addItems({"累积 damage_buffer", "全量 damage_buffer"});
        for (QWidget *w : QList<QWidget *>{&mode, &cursor, &start, &pause, &step, &stop})
            top->addWidget(w);
        layout->addLayout(top);
        auto body = new QHBoxLayout;
        body->addWidget(&preview, 1);
        auto side = new QVBoxLayout;
        stats.setTextInteractionFlags(Qt::TextSelectableByMouse);
        stats.setWordWrap(true);
        stats.setFixedWidth(310);
        side->addWidget(&stats);
        table.setHorizontalHeaderLabels({"x", "y", "w", "h"});
        table.horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table.verticalHeader()->hide();
        table.setEditTriggers(QAbstractItemView::NoEditTriggers);
        side->addWidget(&table);
        body->addLayout(side);
        layout->addLayout(body, 1);
        auto options = new QHBoxLayout;
        showDamage.setChecked(true);
        fill.setChecked(true);
        for (QWidget *w : QList<QWidget *>{&showDamage, &fill, &actual, &policy, &verbose})
            options->addWidget(w);
        options->addStretch();
        layout->addLayout(options);
        layout->addWidget(&state);
        log.setMaximumBlockCount(500);
        log.setReadOnly(true);
        log.setMaximumHeight(110);
        layout->addWidget(&log);
        for (auto box : {&showDamage, &fill, &actual})
            connect(box, &QCheckBox::toggled, this, [this] {
                preview.overlay = showDamage.isChecked();
                preview.fill = fill.isChecked();
                preview.actual = actual.isChecked();
                preview.update();
            });
        connect(&windows, &QComboBox::currentIndexChanged, this, [this] {
            if (session)
                end("已切换窗口");
            controls();
        });
        connect(&start, &QPushButton::clicked, this, &Client::beginCapture);
        connect(&stop, &QPushButton::clicked, this, [this] { end("已停止"); });
        connect(&pause, &QPushButton::clicked, this, [this] {
            paused = !paused;
            single = false;
            controls();
            message(paused ? "已暂停" : "捕获中");
            if (!paused) {
                frames = 0;
                timer.restart();
                advance();
            }
        });
        connect(&step, &QPushButton::clicked, this, [this] {
            single = true;
            controls();
            message("等待下一帧");
            advance();
        });
        controls();
    }
    void flush() {
        if (!display || disconnected)
            return;
        int rc = wl_display_flush(display);
        if (rc < 0 && errno != EAGAIN) {
            lost();
            return;
        }
        writer->setEnabled(rc < 0);
    }
    void lost() {
        disconnected = true;
        reader->setEnabled(false);
        writer->setEnabled(false);
        end(QString("Wayland 连接断开: %1").arg(strerror(wl_display_get_error(display))));
    }
    void openDisplay() {
        display = wl_display_connect(nullptr);
        if (!display) {
            message("无法连接 WAYLAND_DISPLAY");
            return;
        }
        reader = new QSocketNotifier(wl_display_get_fd(display), QSocketNotifier::Read, this);
        writer = new QSocketNotifier(wl_display_get_fd(display), QSocketNotifier::Write, this);
        connect(writer, &QSocketNotifier::activated, this, [this] { flush(); });
        connect(reader, &QSocketNotifier::activated, this, [this] {
            if (wl_display_dispatch(display) < 0)
                lost();
            else
                flush();
        });
        registry = wl_display_get_registry(display);
        static const wl_registry_listener events = {
            [](void *d, wl_registry *r, uint32_t id, const char *name, uint32_t version) {
                auto &c = *static_cast<Client *>(d);
                auto bind = [&](auto *&obj, const wl_interface &iface, unsigned v = 1) {
                    if (!obj && !strcmp(name, iface.name) && version >= v)
                        obj = static_cast<std::remove_reference_t<decltype(obj)>>(
                            wl_registry_bind(r, id, &iface, v));
                };
                bind(c.shm, wl_shm_interface);
                bind(c.dma, zwp_linux_dmabuf_v1_interface, 3);
                bind(c.sources, ext_foreign_toplevel_image_capture_source_manager_v1_interface);
                bind(c.manager, ext_image_copy_capture_manager_v1_interface);
                if (!c.list && !strcmp(name, ext_foreign_toplevel_list_v1_interface.name)) {
                    bind(c.list, ext_foreign_toplevel_list_v1_interface);
                    c.listenWindows();
                }
                c.controls();
            },
            [](void *, wl_registry *, uint32_t) {}};
        wl_registry_add_listener(registry, &events, this);
        if (wl_display_roundtrip(display) < 0) {
            lost();
            return;
        }
        if (!list)
            message("缺少 ext_foreign_toplevel_list_v1");
        if (!sources)
            message("缺少 ext_foreign_toplevel_image_capture_source_manager_v1");
        if (!manager)
            message("缺少 ext_image_copy_capture_manager_v1");
        if (list && manager && sources)
            message("请选择窗口");
        flush();
    }
    void listenWindows() {
        static const ext_foreign_toplevel_handle_v1_listener props = {
            [](void *d, Handle *h) {
                auto &c = *static_cast<Client *>(d);
                auto item = c.entries[h].item;
                if (item) {
                    if (c.windows.currentData().value<quintptr>() == quintptr(h) && c.session)
                        c.end("目标窗口已关闭");
                    QSignalBlocker block(c.windows);
                    c.windowModel.removeRow(item->row());
                }
                c.entries.remove(h);
                ext_foreign_toplevel_handle_v1_destroy(h);
                c.controls();
            },
            [](void *d, Handle *h) {
                auto &c = *static_cast<Client *>(d);
                auto &w = c.entries[h];
                QString label = QString("%1 · %2 · %3").arg(w.title, w.app, w.id);
                if (!w.item) {
                    w.item = new QStandardItem(label);
                    w.item->setData(quintptr(h), Qt::UserRole);
                    c.windowModel.appendRow(w.item);
                } else
                    w.item->setText(label);
            },
            [](void *d, Handle *h, const char *s) { static_cast<Client *>(d)->entries[h].title = s; },
            [](void *d, Handle *h, const char *s) { static_cast<Client *>(d)->entries[h].app = s; },
            [](void *d, Handle *h, const char *s) { static_cast<Client *>(d)->entries[h].id = s; }};
        static const ext_foreign_toplevel_list_v1_listener events = {
            [](void *d, auto *, Handle *h) {
                static_cast<Client *>(d)->entries[h] = {};
                ext_foreign_toplevel_handle_v1_add_listener(h, &props, d);
            },
            [](void *d, auto *) { static_cast<Client *>(d)->message("窗口列表已停止更新"); }};
        ext_foreign_toplevel_list_v1_add_listener(list, &events, this);
    }
    void end(QString why) {
        if (frame)
            ext_image_copy_capture_frame_v1_destroy(frame);
        if (session)
            ext_image_copy_capture_session_v1_destroy(session);
        frame = nullptr;
        session = nullptr;
        paused = single = waiting = changed = false;
        preview.present({});
        buffers[0].reset();
        buffers[1].reset();
        pending = {};
        constraints = {};
        controls();
        message(why);
        flush();
    }
    void beginCapture() {
        auto h = reinterpret_cast<Handle *>(windows.currentData().value<quintptr>());
        if (!entries.contains(h))
            return;
        auto source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(sources, h);
        session = ext_image_copy_capture_manager_v1_create_session(
            manager, source,
            cursor.isChecked() ? EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS : 0);
        ext_image_capture_source_v1_destroy(source);
        retried = false;
        count = lastTime = frames = 0;
        fps = 0;
        timer.start();
        stats.clear();
        table.setRowCount(0);
        static const ext_image_copy_capture_session_v1_listener events = {
            [](void *d, Session *, uint32_t w, uint32_t h) {
                static_cast<Client *>(d)->pending.size = QSize(w, h);
            },
            [](void *d, Session *, uint32_t f) { static_cast<Client *>(d)->pending.shm.insert(f); },
            [](void *d, Session *, wl_array *a) {
                if (a->size == sizeof(dev_t))
                    memcpy(&static_cast<Client *>(d)->pending.device, a->data, a->size);
            },
            [](void *d, Session *, uint32_t f, wl_array *a) {
                auto &mods = static_cast<Client *>(d)->pending.dma[f];
                for (size_t i = 0; i + 8 <= a->size; i += 8) {
                    uint64_t m;
                    memcpy(&m, static_cast<char *>(a->data) + i, 8);
                    mods << m;
                }
            },
            [](void *d, Session *) {
                auto &c = *static_cast<Client *>(d);
                c.changed = true;
                c.constraints = std::exchange(c.pending, Constraints{});
                auto &v = c.constraints;
                c.message(QString("constraints: %1×%2 · SHM %3 种 · DMA-BUF %4 种")
                              .arg(v.size.width())
                              .arg(v.size.height())
                              .arg(v.shm.size())
                              .arg(v.dma.size()));
                c.advance();
            },
            [](void *d, Session *) { static_cast<Client *>(d)->end("session.stopped"); }};
        ext_image_copy_capture_session_v1_add_listener(session, &events, this);
        controls();
        message("等待会话参数");
        flush();
    }
    void advance();
    void publish();
    void complete(int failure);
    bool retried = false;

  public:
    Client() {
        setupUi();
        openDisplay();
    }
    ~Client() override {
        windows.disconnect(this);
        if (!display)
            return;
        end("退出");
        for (auto h : entries.keys())
            ext_foreign_toplevel_handle_v1_destroy(h);
        if (list)
            ext_foreign_toplevel_list_v1_destroy(list);
        if (manager)
            ext_image_copy_capture_manager_v1_destroy(manager);
        if (sources)
            ext_foreign_toplevel_image_capture_source_manager_v1_destroy(sources);
        if (shm)
            wl_shm_destroy(shm);
        if (dma)
            zwp_linux_dmabuf_v1_destroy(dma);
        wl_registry_destroy(registry);
        wl_display_disconnect(display);
    }
};

void Client::advance() {
    if (!session || frame || (paused && !single))
        return;
    if (waiting) {
        waiting = false;
        publish();
        if (!session || paused)
            return;
    }
    if (changed) {
        changed = false;
        if (constraints.size.isEmpty()) {
            end("无效尺寸");
            return;
        }
        for (auto &b : buffers) {
            b = std::make_shared<Buffer>();
            auto err = mode.currentIndex() ? b->allocateDma(display, dma, constraints)
                                           : b->allocateShm(shm, constraints);
            if (!err.isEmpty()) {
                end(err);
                return;
            }
        }
        history.reset(constraints.size);
        index = 0;
        message(buffers[0]->info);
    }
    if (!buffers[index])
        return;
    result = {};
    frame = ext_image_copy_capture_session_v1_create_frame(session);
    static const ext_image_copy_capture_frame_v1_listener events = {
        [](void *d, Frame *, uint32_t t) { static_cast<Client *>(d)->result.transform = t; },
        [](void *d, Frame *, int x, int y, int w, int h) {
            static_cast<Client *>(d)->result.rects.append(QRect(x, y, w, h));
        },
        [](void *d, Frame *, uint32_t hi, uint32_t lo, uint32_t ns) {
            static_cast<Client *>(d)->result.time = ((quint64(hi) << 32) | lo) * 1000000000ULL + ns;
        },
        [](void *d, Frame *) { static_cast<Client *>(d)->complete(-1); },
        [](void *d, Frame *, uint32_t reason) { static_cast<Client *>(d)->complete(reason); }};
    ext_image_copy_capture_frame_v1_add_listener(frame, &events, this);
    ext_image_copy_capture_frame_v1_attach_buffer(frame, buffers[index]->handle);
    auto region = policy.currentIndex() ? QRegion(QRect(QPoint(), constraints.size)) : history.stale[index];
    for (auto r : region)
        ext_image_copy_capture_frame_v1_damage_buffer(frame, r.x(), r.y(), r.width(), r.height());
    ext_image_copy_capture_frame_v1_capture(frame);
    flush();
}

void Client::complete(int failure) {
    ext_image_copy_capture_frame_v1_destroy(frame);
    frame = nullptr;
    if (failure < 0) {
        retried = false;
        waiting = true;
    } else if (failure == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS && !retried) {
        retried = changed = true;
        message("frame.failed: buffer_constraints，重新分配");
    } else {
        end(QString("frame.failed: %1").arg(failure));
        return;
    }
    advance();
}

void Client::publish() {
    auto b = buffers[index];
    QSize size = b->bo ? QSize(gbm_bo_get_width(b->bo), gbm_bo_get_height(b->bo)) : b->image.size();
    preview.pixels = size;
    preview.transform = result.transform;
    preview.rects = result.rects;
    auto err = preview.present(b);
    if (!err.isEmpty()) {
        end(err);
        return;
    }
    QRegion dirty;
    table.setRowCount(result.rects.size());
    int row = 0;
    for (auto r : result.rects) {
        dirty |= r;
        int col = 0;
        for (int n : {r.x(), r.y(), r.width(), r.height()}) {
            auto item = table.item(row, col);
            if (!item)
                table.setItem(row, col, item = new QTableWidgetItem);
            item->setText(QString::number(n));
            ++col;
        }
        ++row;
    }
    dirty &= QRect(QPoint(), size);
    history.ready(index, dirty);
    index = 1 - index;
    ++count;
    ++frames;
    if (timer.elapsed() >= 500) {
        fps = frames * 1000.0 / timer.restart();
        frames = 0;
    }
    auto delta = lastTime && result.time >= lastTime
                     ? QString::number((result.time - lastTime) / 1e6, 'f', 3) + " ms"
                     : "—";
    lastTime = result.time;
    auto coverage = 100.0 * area(dirty) / size.width() / size.height();
    stats.setText(QString("Frame #%1 · %2 × %3\n%4 FPS · Δ %5\nPresentation: %6 ns\nTransform: "
                          "%7\n%8\n\nDamage: %9 rects · %10%")
                      .arg(count)
                      .arg(size.width())
                      .arg(size.height())
                      .arg(fps, 0, 'f', 1)
                      .arg(delta)
                      .arg(lastTime)
                      .arg(result.transform)
                      .arg(b->info)
                      .arg(row)
                      .arg(coverage, 0, 'f', 2));
    if (verbose.isChecked())
        message(QString("frame.ready #%1 · %2 rects · %3 ns").arg(count).arg(row).arg(lastTime));
    else
        state.setText(paused ? "已暂停" : "捕获中");
    if (single) {
        single = false;
        controls();
    }
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    Client client;
    client.show();
    return app.exec();
}
