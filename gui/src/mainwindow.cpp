#include "mainwindow.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QImage>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocalSocket>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QClipboard>
#include <QFontDatabase>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTextStream>
#include <QVBoxLayout>

#include <unistd.h>

// ---- FocusPad ---------------------------------------------------------------------------------

FocusPad::FocusPad(QWidget* parent) : QWidget(parent) { setMinimumSize(160, 90); setCursor(Qt::CrossCursor); }

void FocusPad::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.fillRect(rect(), QColor(30, 30, 30));
  p.setPen(QColor(90, 90, 90));
  p.drawRect(rect().adjusted(0, 0, -1, -1));
  p.drawText(rect(), Qt::AlignCenter, "click to focus here\n(upright picture)");
  if (last_.x() >= 0) {
    p.setPen(QPen(QColor(120, 220, 120), 2));
    p.drawEllipse(QPointF(last_.x() * width(), last_.y() * height()), 12, 12);
  }
}

void FocusPad::mousePressEvent(QMouseEvent* e) {
  const double x = qBound(0.0, e->position().x() / width(), 1.0);
  const double y = qBound(0.0, e->position().y() / height(), 1.0);
  last_ = {x, y};
  update();
  emit focusAt(x, y);
}

// ---- helpers ----------------------------------------------------------------------------------

static QString controlPath() {
  const QByteArray env = qgetenv("PHONECAM_SOCK");
  if (!env.isEmpty()) return QString::fromLocal8Bit(env);
  const QString x = QString::fromLocal8Bit(qgetenv("XDG_RUNTIME_DIR"));
  if (!x.isEmpty()) return x + "/phonecamd.sock";
  return QString("/tmp/phonecamd-%1.sock").arg(getuid());
}

// ---- PreviewWidget ----------------------------------------------------------------------------

static QString previewPath() {
  const QByteArray e = qgetenv("PHONECAM_PREVIEW");
  if (!e.isEmpty()) return QString::fromLocal8Bit(e);
  const QByteArray c = qgetenv("PHONECAM_SOCK");
  if (!c.isEmpty()) return QString::fromLocal8Bit(c) + ".preview";
  const QString x = qEnvironmentVariable("XDG_RUNTIME_DIR");
  if (!x.isEmpty()) return x + "/phonecamd.sock.preview";
  return QString("/tmp/phonecamd-%1.sock.preview").arg(getuid());
}

PreviewWidget::PreviewWidget(QWidget* parent) : QWidget(parent), sock_(new QLocalSocket(this)) {
  setMinimumSize(320, 180);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  connect(sock_, &QLocalSocket::readyRead, this, &PreviewWidget::onReadyRead);
  connect(sock_, &QLocalSocket::disconnected, this, [this] {
    buf_.clear();
    update();
  });
  retry_.setInterval(1000);
  connect(&retry_, &QTimer::timeout, this, &PreviewWidget::tryConnect);
}

void PreviewWidget::setActive(bool on) {
  if (on == active_) return;
  active_ = on;
  if (on) {
    retry_.start();
    tryConnect();
  } else {
    retry_.stop();
    sock_->abort();
    img_ = QImage();
    update();
  }
}

void PreviewWidget::tryConnect() {
  if (!active_ || sock_->state() != QLocalSocket::UnconnectedState) return;
  sock_->connectToServer(previewPath());
}

void PreviewWidget::onReadyRead() {
  buf_ += sock_->readAll();
  for (;;) {
    if (buf_.size() < 16) return;
    if (!buf_.startsWith("PCPV")) {  // out of step: start over
      buf_.clear();
      sock_->abort();
      return;
    }
    auto be32 = [this](int o) {
      return (quint32(quint8(buf_[o])) << 24) | (quint32(quint8(buf_[o + 1])) << 16) | (quint32(quint8(buf_[o + 2])) << 8) |
             quint32(quint8(buf_[o + 3]));
    };
    const quint32 w = be32(4), h = be32(8);
    if (w < 2 || h < 2 || w > 4096 || h > 4096) {
      buf_.clear();
      sock_->abort();
      return;
    }
    const qsizetype need = 16 + qsizetype(w) * h * 3;
    if (buf_.size() < need) return;
    img_ = QImage(reinterpret_cast<const uchar*>(buf_.constData()) + 16, int(w), int(h), int(w) * 3, QImage::Format_RGB888).copy();
    buf_.remove(0, need);
    ++frames_;
    update();
  }
}

void PreviewWidget::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.fillRect(rect(), QColor(20, 20, 20));
  if (img_.isNull()) {
    p.setPen(QColor(150, 150, 150));
    p.drawText(rect(), Qt::AlignCenter, active_ ? "Waiting for a picture..." : "Service stopped");
    return;
  }
  p.setRenderHint(QPainter::SmoothPixmapTransform);
  const QSize s = img_.size().scaled(size(), Qt::KeepAspectRatio);
  p.drawImage(QRect(QPoint((width() - s.width()) / 2, (height() - s.height()) / 2), s), img_);
}

static QMap<QString, QString> parseState(const QString& s) {
  QMap<QString, QString> m;
  for (const QString& kv : s.trimmed().split(' ', Qt::SkipEmptyParts)) {
    const int i = kv.indexOf('=');
    if (i > 0) m[kv.left(i)] = kv.mid(i + 1);
  }
  return m;
}

static QIcon makeIcon(const QColor& c) {
  QPixmap px(64, 64);
  px.fill(Qt::transparent);
  QPainter p(&px);
  p.setRenderHint(QPainter::Antialiasing);
  p.setBrush(QColor(40, 40, 40));
  p.setPen(Qt::NoPen);
  p.drawEllipse(4, 4, 56, 56);
  p.setBrush(c);
  p.drawEllipse(20, 20, 24, 24);
  return QIcon(px);
}

// ---- MainWindow -------------------------------------------------------------------------------

MainWindow::MainWindow(bool selftest) : selftest_(selftest) {
  setWindowTitle("PhoneCam");
  resize(900, 760);
  buildUi();
  buildTray();
  loadSettings();
  proc_.setProcessChannelMode(QProcess::MergedChannels);
  connect(&proc_, &QProcess::readyRead, this, &MainWindow::onProcessOutput);
  connect(&proc_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
    log(QString("service exited (code %1)").arg(code));
    if (serviceWanted_ && !selftest_) {  // crashed: tell the user, do not loop forever
      log("service stopped unexpectedly; press Start to try again");
      serviceWanted_ = false;
    }
    updateButtons();
  });
  connect(&proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
    if (e == QProcess::FailedToStart) log("cannot start phonecamd: " + daemonPath() + " (set its path in Settings)");
  });
  connect(&pollTimer_, &QTimer::timeout, this, &MainWindow::pollState);
  pollTimer_.start(1000);
  log("PhoneCam GUI ready. Daemon: " + daemonPath());
  if (autoStart_->isChecked() || selftest_) startService();
  updateButtons();
}

MainWindow::~MainWindow() {
  if (proc_.state() != QProcess::NotRunning) stopService();
}

void MainWindow::closeEvent(QCloseEvent* e) {
  if (toTray_->isChecked() && tray_ && tray_->isVisible() && !selftest_) {
    hide();
    e->ignore();
    return;
  }
  stopService();
  e->accept();
  QApplication::quit();
}

QString MainWindow::daemonPath() const {
  QString p = daemon_ ? daemon_->text().trimmed() : QString();
  if (!p.isEmpty()) return p;
  const QString here = QCoreApplication::applicationDirPath();
  for (const QString& c : {here + "/../../desktop/build/phonecamd", here + "/phonecamd",
                           QDir::homePath() + "/github/phonecam/desktop/build/phonecamd"}) {
    if (QFileInfo::exists(c)) return QDir::cleanPath(c);
  }
  const QString inPath = QStandardPaths::findExecutable("phonecamd");
  return inPath.isEmpty() ? "phonecamd" : inPath;
}

// ---- UI ---------------------------------------------------------------------------------------

void MainWindow::buildUi() {
  auto* tabs = new QTabWidget;
  setCentralWidget(tabs);

  // Status & controls
  auto* st = new QWidget;
  auto* sv = new QVBoxLayout(st);
  stateLabel_ = new QLabel("stopped");
  stateLabel_->setStyleSheet("font-size:22px;font-weight:600");
  detailLabel_ = new QLabel("The service is not running.");
  detailLabel_->setWordWrap(true);
  sv->addWidget(stateLabel_);
  sv->addWidget(detailLabel_);
  auto* row = new QHBoxLayout;
  startBtn_ = new QPushButton("Start service");
  pauseBtn_ = new QPushButton("Pause");
  launchBtn_ = new QPushButton("Launch phone app");
  row->addWidget(startBtn_);
  row->addWidget(pauseBtn_);
  row->addWidget(launchBtn_);
  sv->addLayout(row);
  preview_ = new PreviewWidget;
  sv->addWidget(preview_);
  connect(startBtn_, &QPushButton::clicked, this, &MainWindow::toggleService);
  connect(pauseBtn_, &QPushButton::clicked, this, &MainWindow::togglePause);
  connect(launchBtn_, &QPushButton::clicked, this, [this] { log("> launch: " + ctl("launch")); });

  auto* cam = new QGroupBox("Camera (works while streaming)");
  auto* cl = new QFormLayout(cam);
  auto* camRow = new QHBoxLayout;
  for (const char* name : {"back", "front", "toggle"}) {
    auto* b = new QPushButton(QString("Camera: ") + name);
    connect(b, &QPushButton::clicked, this, [this, name] { log(QString("> camera %1: %2").arg(name, ctl(QString("camera ") + name))); });
    camRow->addWidget(b);
  }
  cl->addRow(camRow);
  torchBox_ = new QCheckBox("Torch");
  connect(torchBox_, &QCheckBox::toggled, this, [this](bool on) { ctl(on ? "torch on" : "torch off"); });
  cl->addRow(torchBox_);
  zoomSlider_ = new QSlider(Qt::Horizontal);
  zoomSlider_->setRange(10, 80);
  zoomSlider_->setValue(10);
  auto* zoomLabel = new QLabel("zoom 1.0x");
  connect(zoomSlider_, &QSlider::valueChanged, this, [zoomLabel](int v) { zoomLabel->setText(QString("zoom %1x").arg(v / 10.0, 0, 'f', 1)); });
  connect(zoomSlider_, &QSlider::sliderReleased, this, [this] { ctl(QString("zoom %1").arg(zoomSlider_->value() / 10.0, 0, 'f', 1)); });
  auto* zr = new QHBoxLayout;
  zr->addWidget(zoomSlider_);
  zr->addWidget(zoomLabel);
  cl->addRow(zr);
  auto* pad = new FocusPad;
  connect(pad, &FocusPad::focusAt, this, [this](double x, double y) { ctl(QString("focus %1 %2").arg(x, 0, 'f', 3).arg(y, 0, 'f', 3)); });
  cl->addRow(pad);
  liveBitrate_ = new QSpinBox;
  liveBitrate_->setRange(100, 50000);
  liveBitrate_->setValue(3000);
  liveBitrate_->setSuffix(" kbps");
  auto* setBr = new QPushButton("Set now");
  connect(setBr, &QPushButton::clicked, this, [this] { log("> bitrate: " + ctl(QString("bitrate %1").arg(liveBitrate_->value()))); });
  auto* br = new QHBoxLayout;
  br->addWidget(liveBitrate_);
  br->addWidget(setBr);
  cl->addRow("Bitrate", br);
  auto* pic = new QGroupBox("Picture, exposure and power");
  auto* pl = new QFormLayout(pic);
  mirrorBox_ = new QCheckBox("Mirror (flip left-right)");
  connect(mirrorBox_, &QCheckBox::toggled, this, [this](bool on) { if (!syncing_) setting(on ? "mirror on" : "mirror off"); });
  pl->addRow(mirrorBox_);
  auto slider = [&](QSlider*& s, const char* name) {
    s = new QSlider(Qt::Horizontal);
    s->setRange(-100, 100);
    auto* lab = new QLabel("0");
    lab->setMinimumWidth(32);
    connect(s, &QSlider::valueChanged, this, [this, s, lab, name](int v) {
      lab->setText(QString::number(v));
      if (!syncing_ && !s->isSliderDown()) setting(QString("%1 %2").arg(name).arg(v));
    });
    connect(s, &QSlider::sliderReleased, this, [this, s, name] { setting(QString("%1 %2").arg(name).arg(s->value())); });
    auto* r = new QHBoxLayout;
    r->addWidget(s);
    r->addWidget(lab);
    pl->addRow(name[0] == 'b' ? "Brightness" : "Contrast", r);
  };
  slider(bright_, "brightness");
  slider(contrast_, "contrast");
  rotate_ = new QComboBox;
  rotate_->addItems({"0", "90", "180", "270"});
  connect(rotate_, &QComboBox::activated, this, [this] { setting("rotate " + rotate_->currentText()); });
  pl->addRow("Extra rotation (clockwise, degrees)", rotate_);
  fit_ = new QComboBox;
  fit_->addItems({"letterbox", "stretch"});
  connect(fit_, &QComboBox::activated, this, [this] { setting("fit " + fit_->currentText()); });
  pl->addRow("Fit to the output size", fit_);
  ev_ = new QSpinBox;
  ev_->setRange(-12, 12);
  ev_->setToolTip("Exposure compensation in the phone's steps. Negative = darker, positive = brighter (dim rooms).");
  connect(ev_, &QSpinBox::valueChanged, this, [this](int v) { if (!syncing_) setting(QString("ev %1").arg(v)); });
  pl->addRow("Exposure compensation", ev_);
  aeLock_ = new QCheckBox("Lock exposure");
  awbLock_ = new QCheckBox("Lock white balance");
  connect(aeLock_, &QCheckBox::toggled, this, [this](bool on) { if (!syncing_) setting(on ? "ae-lock on" : "ae-lock off"); });
  connect(awbLock_, &QCheckBox::toggled, this, [this](bool on) { if (!syncing_) setting(on ? "awb-lock on" : "awb-lock off"); });
  auto* lk = new QHBoxLayout;
  lk->addWidget(aeLock_);
  lk->addWidget(awbLock_);
  pl->addRow(lk);
  res_ = new QComboBox;
  res_->addItems({"480p", "720p", "1080p"});
  res_->setCurrentIndex(1);
  res_->setToolTip("Phone capture size. 1080p needs the output size set to 1920x1080 in Settings, and runs hotter.");
  connect(res_, &QComboBox::activated, this, [this] { setting("res " + res_->currentText().chopped(1)); });
  pl->addRow("Phone resolution", res_);
  power_ = new QComboBox;
  power_->addItems({"normal", "dim", "off"});
  power_->setToolTip("dim: black screen at minimum brightness, no on-phone preview (saves battery).\noff: screen off (experimental; may stop the camera on Android 10).");
  connect(power_, &QComboBox::activated, this, [this] { setting("power " + power_->currentText()); });
  pl->addRow("Phone screen / power", power_);
  audioBox_ = new QCheckBox("Use the phone microphone (\"PhoneCam Microphone\")");
  connect(audioBox_, &QCheckBox::toggled, this, [this](bool on) { if (!syncing_) setting(on ? "audio on" : "audio off"); });
  pl->addRow(audioBox_);
  auto* resetPic = new QPushButton("Reset picture");
  connect(resetPic, &QPushButton::clicked, this, [this] {
    for (const char* l : {"mirror off", "brightness 0", "contrast 0", "rotate 0", "fit letterbox", "ev 0", "ae-lock off", "awb-lock off"}) setting(l);
  });
  pl->addRow(resetPic);

  auto* groups = new QHBoxLayout;
  groups->addWidget(cam, 1);
  groups->addWidget(pic, 1);
  sv->addLayout(groups);
  sv->addStretch();
  auto* statusScroll = new QScrollArea;
  statusScroll->setWidgetResizable(true);
  statusScroll->setFrameShape(QFrame::NoFrame);
  statusScroll->setWidget(st);
  tabs->addTab(statusScroll, "Status");

  // Settings
  auto* se = new QWidget;
  auto* sf = new QFormLayout(se);
  mode_ = new QComboBox;
  mode_->addItems({"USB (adb)", "Wi-Fi (discover with mDNS)", "Wi-Fi (fixed address)", "Auto: USB first, Wi-Fi as fallback"});
  device_ = new QLineEdit("/dev/video10");
  size_ = new QComboBox;
  size_->setEditable(true);
  size_->addItems({"640x360", "1280x720", "1920x1080"});
  size_->setCurrentText("1280x720");
  serial_ = new QComboBox;
  serial_->setEditable(true);
  auto* refresh = new QPushButton("Refresh");
  connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshDevices);
  auto* serRow = new QHBoxLayout;
  serRow->addWidget(serial_, 1);
  serRow->addWidget(refresh);
  wifiHost_ = new QLineEdit;
  wifiHost_->setPlaceholderText("192.168.1.50 or 192.168.1.50:27183");
  api_ = new QComboBox;
  api_->addItems({"auto", "camera1", "camera2"});
  camera_ = new QComboBox;
  camera_->addItems({"(phone default)", "back", "front"});
  bitrate_ = new QSpinBox; bitrate_->setRange(0, 50000); bitrate_->setSpecialValueText("default"); bitrate_->setSuffix(" kbps");
  minBitrate_ = new QSpinBox; minBitrate_->setRange(100, 50000); minBitrate_->setValue(600); minBitrate_->setSuffix(" kbps");
  maxBitrate_ = new QSpinBox; maxBitrate_->setRange(100, 50000); maxBitrate_->setValue(8000); maxBitrate_->setSuffix(" kbps");
  abr_ = new QComboBox;
  abr_->addItems({"automatic (on for Wi-Fi)", "always on", "off"});
  launch_ = new QComboBox;
  launch_->addItems({"once", "always", "never"});
  launch_->setToolTip("once: start the phone app once per plug-in. If you close it, it stays closed.\nalways: relaunch on every reconnect.\nnever: never touch the phone app.");
  install_ = new QCheckBox("Install the app on the phone if it is missing");
  apk_ = new QLineEdit;
  apk_->setPlaceholderText("path to PhoneCam-debug.apk (blank = auto)");
  port_ = new QSpinBox; port_->setRange(1024, 65535); port_->setValue(27183);
  daemon_ = new QLineEdit;
  daemon_->setPlaceholderText("path to phonecamd (blank = auto)");
  extra_ = new QLineEdit;
  extra_->setPlaceholderText("extra phonecamd options");
  startPaused_ = new QCheckBox("Start the service paused");
  autoStart_ = new QCheckBox("Start the service when this window opens");
  loginStart_ = new QCheckBox("Start this program (in the tray) when I log in");
  toTray_ = new QCheckBox("Closing the window keeps running in the tray");
  sf->addRow("Connection", mode_);
  sf->addRow("Virtual camera device", device_);
  sf->addRow("Output size", size_);
  sf->addRow("Phone (adb serial)", serRow);
  sf->addRow("Wi-Fi address", wifiHost_);
  sf->addRow("Phone camera API", api_);
  sf->addRow("Start with camera", camera_);
  sf->addRow("Starting bitrate", bitrate_);
  sf->addRow("Adaptive bitrate minimum", minBitrate_);
  sf->addRow("Adaptive bitrate maximum", maxBitrate_);
  sf->addRow("Adaptive bitrate", abr_);
  sf->addRow("Launch the phone app", launch_);
  sf->addRow(install_);
  sf->addRow("APK file", apk_);
  sf->addRow("TCP port", port_);
  sf->addRow("phonecamd program", daemon_);
  sf->addRow("Extra options", extra_);
  sf->addRow(startPaused_);
  sf->addRow(autoStart_);
  sf->addRow(loginStart_);
  sf->addRow(toTray_);
  auto* apply = new QPushButton("Save && restart service");
  auto* defaults = new QPushButton("Restore defaults");
  connect(apply, &QPushButton::clicked, this, &MainWindow::applySettings);
  connect(defaults, &QPushButton::clicked, this, &MainWindow::restoreDefaults);
  auto* br2 = new QHBoxLayout;
  br2->addWidget(apply);
  br2->addWidget(defaults);
  sf->addRow(br2);
  auto* scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setWidget(se);
  tabs->addTab(scroll, "Settings");

  // Wi-Fi
  auto* wi = new QWidget;
  auto* wv = new QVBoxLayout(wi);
  wv->addWidget(new QLabel("1. Open PhoneCam on the phone (same Wi-Fi) and tap \"Pair desktop (new code)\".\n"
                           "2. Type the 6-digit code here and press Pair. Once per phone.\n"
                           "3. In Settings choose a Wi-Fi connection and press Save && restart.\n"
                           "Pairing keeps other devices on your network from using the camera; it does not encrypt the video."));
  auto* pf = new QFormLayout;
  pairHost_ = new QLineEdit;
  pairHost_->setPlaceholderText("blank = find the phone automatically");
  pairCode_ = new QLineEdit;
  pairCode_->setMaxLength(6);
  pf->addRow("Phone address", pairHost_);
  pf->addRow("Code on the phone", pairCode_);
  wv->addLayout(pf);
  auto* pairBtn = new QPushButton("Pair");
  connect(pairBtn, &QPushButton::clicked, this, &MainWindow::runPair);
  wv->addWidget(pairBtn);
  pairOut_ = new QPlainTextEdit;
  pairOut_->setReadOnly(true);
  wv->addWidget(pairOut_);
  auto* diag = new QPushButton("Run diagnostics (adb, virtual camera, module)");
  connect(diag, &QPushButton::clicked, this, &MainWindow::runDiagnostics);
  wv->addWidget(diag);
  tabs->addTab(wi, "Wi-Fi && checks");

  // Log
  auto* lg = new QWidget;
  auto* lv = new QVBoxLayout(lg);
  auto* tool = new QHBoxLayout;
  filter_ = new QLineEdit;
  filter_->setPlaceholderText("filter (text)");
  showStats_ = new QCheckBox("show [stats]");
  showStats_->setChecked(true);
  autoScroll_ = new QCheckBox("auto-scroll");
  autoScroll_->setChecked(true);
  auto* clear = new QPushButton("Clear");
  auto* save = new QPushButton("Save...");
  auto* copy = new QPushButton("Copy all");
  tool->addWidget(filter_, 1);
  tool->addWidget(showStats_);
  tool->addWidget(autoScroll_);
  tool->addWidget(copy);
  tool->addWidget(save);
  tool->addWidget(clear);
  lv->addLayout(tool);
  logView_ = new QPlainTextEdit;
  logView_->setReadOnly(true);
  logView_->setMaximumBlockCount(5000);
  logView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  lv->addWidget(logView_);
  connect(filter_, &QLineEdit::textChanged, this, &MainWindow::renderLog);
  connect(showStats_, &QCheckBox::toggled, this, &MainWindow::renderLog);
  connect(clear, &QPushButton::clicked, this, [this] { lines_.clear(); logView_->clear(); });
  connect(save, &QPushButton::clicked, this, &MainWindow::saveLog);
  connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(lines_.join('\n')); });
  tabs->addTab(lg, "Log");
}

void MainWindow::buildTray() {
  if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
  tray_ = new QSystemTrayIcon(makeIcon(Qt::gray), this);
  auto* m = new QMenu(this);
  auto* show = m->addAction("Show window");
  connect(show, &QAction::triggered, this, [this] { showNormal(); raise(); activateWindow(); });
  trayStart_ = m->addAction("Start service");
  connect(trayStart_, &QAction::triggered, this, &MainWindow::toggleService);
  trayPause_ = m->addAction("Pause");
  connect(trayPause_, &QAction::triggered, this, &MainWindow::togglePause);
  auto* camAct = m->addAction("Switch camera");
  connect(camAct, &QAction::triggered, this, [this] { ctl("camera toggle"); });
  m->addSeparator();
  auto* quit = m->addAction("Quit (stops the service)");
  connect(quit, &QAction::triggered, this, [this] { stopService(); QApplication::quit(); });
  tray_->setContextMenu(m);
  connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
    if (r == QSystemTrayIcon::Trigger) { if (isVisible()) hide(); else { showNormal(); raise(); } }
  });
  tray_->show();
}

// ---- settings ---------------------------------------------------------------------------------

void MainWindow::loadSettings() {
  QSettings s;
  mode_->setCurrentIndex(s.value("mode", 0).toInt());
  device_->setText(s.value("device", "/dev/video10").toString());
  size_->setCurrentText(s.value("size", "1280x720").toString());
  serial_->setCurrentText(s.value("serial").toString());
  wifiHost_->setText(s.value("wifiHost").toString());
  api_->setCurrentIndex(s.value("api", 0).toInt());
  camera_->setCurrentIndex(s.value("camera", 0).toInt());
  bitrate_->setValue(s.value("bitrate", 0).toInt());
  minBitrate_->setValue(s.value("minBitrate", 600).toInt());
  maxBitrate_->setValue(s.value("maxBitrate", 8000).toInt());
  abr_->setCurrentIndex(s.value("abr", 0).toInt());
  launch_->setCurrentIndex(s.value("launch", 0).toInt());
  install_->setChecked(s.value("install", true).toBool());
  apk_->setText(s.value("apk").toString());
  port_->setValue(s.value("port", 27183).toInt());
  daemon_->setText(s.value("daemon").toString());
  extra_->setText(s.value("extra").toString());
  startPaused_->setChecked(s.value("startPaused", false).toBool());
  autoStart_->setChecked(s.value("autoStart", false).toBool());
  loginStart_->setChecked(QFileInfo::exists(QDir::homePath() + "/.config/autostart/phonecam-gui.desktop"));
  toTray_->setChecked(s.value("toTray", true).toBool());
}

void MainWindow::saveSettings() {
  QSettings s;
  s.setValue("mode", mode_->currentIndex());
  s.setValue("device", device_->text());
  s.setValue("size", size_->currentText());
  s.setValue("serial", serial_->currentText());
  s.setValue("wifiHost", wifiHost_->text());
  s.setValue("api", api_->currentIndex());
  s.setValue("camera", camera_->currentIndex());
  s.setValue("bitrate", bitrate_->value());
  s.setValue("minBitrate", minBitrate_->value());
  s.setValue("maxBitrate", maxBitrate_->value());
  s.setValue("abr", abr_->currentIndex());
  s.setValue("launch", launch_->currentIndex());
  s.setValue("install", install_->isChecked());
  s.setValue("apk", apk_->text());
  s.setValue("port", port_->value());
  s.setValue("daemon", daemon_->text());
  s.setValue("extra", extra_->text());
  s.setValue("startPaused", startPaused_->isChecked());
  s.setValue("autoStart", autoStart_->isChecked());
  s.setValue("toTray", toTray_->isChecked());
  setAutostartLogin(loginStart_->isChecked());
}

void MainWindow::setAutostartLogin(bool on) {
  const QString dir = QDir::homePath() + "/.config/autostart";
  const QString f = dir + "/phonecam-gui.desktop";
  if (!on) { QFile::remove(f); return; }
  QDir().mkpath(dir);
  QFile out(f);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
  QTextStream t(&out);
  t << "[Desktop Entry]\nType=Application\nName=PhoneCam\nExec=" << QCoreApplication::applicationFilePath()
    << " --minimized\nX-GNOME-Autostart-enabled=true\n";
}

void MainWindow::restoreDefaults() {
  QSettings().clear();
  QFile::remove(QDir::homePath() + "/.config/autostart/phonecam-gui.desktop");
  loadSettings();
  log("settings restored to defaults (press Save && restart to apply)");
}

void MainWindow::applySettings() {
  saveSettings();
  log("settings saved");
  const bool was = proc_.state() != QProcess::NotRunning;
  if (was) { stopService(); startService(); }
}

QStringList MainWindow::buildArgs() const {
  QStringList a;
  const int mode = mode_->currentIndex();
  if (mode == 1) a << "--wifi";
  if (mode == 2) a << "--wifi-host" << wifiHost_->text().trimmed();
  if (mode == 3) a << "--auto";
  a << "--device" << device_->text().trimmed() << "--size" << size_->currentText().trimmed();
  if ((mode == 0 || mode == 3) && !serial_->currentText().trimmed().isEmpty()) a << "--serial" << serial_->currentText().trimmed().split(' ').first();
  if (api_->currentIndex() > 0) a << "--api" << api_->currentText();
  if (camera_->currentIndex() > 0) a << "--camera" << camera_->currentText();
  if (bitrate_->value() > 0) a << "--bitrate" << QString::number(bitrate_->value());
  a << "--min-bitrate" << QString::number(minBitrate_->value()) << "--max-bitrate" << QString::number(maxBitrate_->value());
  if (abr_->currentIndex() == 1) a << "--abr";
  if (abr_->currentIndex() == 2) a << "--no-abr";
  a << "--launch" << launch_->currentText();
  if (!install_->isChecked()) a << "--no-install";
  QString apk = apk_->text().trimmed();
  if (apk.isEmpty()) {
    const QString guess = QDir::cleanPath(QFileInfo(daemonPath()).absolutePath() + "/../../app/build/outputs/apk/debug/PhoneCam-debug.apk");
    if (QFileInfo::exists(guess)) apk = guess;
  }
  if (!apk.isEmpty()) a << "--apk" << apk;
  a << "--port" << QString::number(port_->value());
  if (startPaused_->isChecked()) a << "--start-paused";
  const QString extra = extra_->text().trimmed() + " " + QString::fromLocal8Bit(qgetenv("PHONECAM_GUI_EXTRA_ARGS"));
  a << extra.split(' ', Qt::SkipEmptyParts);
  return a;
}

// ---- service ----------------------------------------------------------------------------------

void MainWindow::startService() {
  if (proc_.state() != QProcess::NotRunning) return;
  const QStringList args = buildArgs();
  log("$ " + daemonPath() + " " + args.join(' '));
  serviceWanted_ = true;
  proc_.start(daemonPath(), args);
  updateButtons();
}

void MainWindow::stopService() {
  serviceWanted_ = false;
  if (proc_.state() == QProcess::NotRunning) return;
  ctl("quit");
  if (!proc_.waitForFinished(2500)) {
    proc_.terminate();
    if (!proc_.waitForFinished(2000)) proc_.kill();
  }
  state_ = "stopped";
  updateButtons();
}

void MainWindow::toggleService() {
  if (proc_.state() == QProcess::NotRunning) startService();
  else { stopService(); log("service stopped"); }
}

void MainWindow::togglePause() {
  if (state_ == "paused") log("> resume: " + ctl("resume"));
  else log("> pause: " + ctl("pause"));
  QTimer::singleShot(200, this, &MainWindow::pollState);
}

QString MainWindow::ctl(const QString& line, int ms) {
  QLocalSocket s;
  s.connectToServer(controlPath());
  if (!s.waitForConnected(ms)) return "error: service not running";
  s.write((line + "\n").toUtf8());
  s.flush();
  QByteArray buf;
  while (s.waitForReadyRead(ms)) {
    buf += s.readAll();
    if (buf.endsWith('\n')) break;
  }
  return QString::fromUtf8(buf).trimmed();
}

void MainWindow::setting(const QString& line) {
  const QString r = ctl(line);
  if (r != "ok") log("> " + line + ": " + r);
}

void MainWindow::pollState() {
  if (proc_.state() == QProcess::NotRunning) {
    state_ = "stopped";
    preview_->setActive(false);
    updateButtons();
    if (selftest_) selftestStep();
    return;
  }
  preview_->setActive(true);
  const auto m = parseState(ctl("state", 400));
  state_ = m.value("state", "starting");
  QString d;
  if (state_ == "streaming") {
    d = QString("%1 camera (Camera%2) %3 | %4 fps | %5 Mbit/s | target %6 kbps | delay +%7 ms | via %8 | %9")
            .arg(m["camera"], m["api"], m["size"], m["fps"], m["mbit"], m["target"], m["delay"], m.value("transport", "-"),
                 QString(m.value("device", "-")).replace('_', ' '));
    const QString sz = m["size"];
    const int resIdx = sz.endsWith("x480") ? 0 : sz.endsWith("x1080") ? 2 : sz.endsWith("x720") ? 1 : -1;
    syncing_ = true;
    if (resIdx >= 0 && !res_->view()->isVisible()) res_->setCurrentIndex(resIdx);
    syncing_ = false;
    if (!liveBitrate_->hasFocus()) liveBitrate_->setValue(m["target"].toInt());
  } else if (state_ == "paused") d = "Paused: the phone app is not launched and nothing streams. Press Resume.";
  else if (state_ == "idle") d = "The phone is plugged in but the app is closed (launch mode 'once'). Open PhoneCam on the phone, or press Launch phone app.";
  else if (state_ == "waiting") d = "Waiting for a phone...";
  else d = state_;
  if (m.contains("mirror")) {
    syncing_ = true;
    mirrorBox_->setChecked(m["mirror"] == "1");
    if (!bright_->isSliderDown()) bright_->setValue(m["brightness"].toInt());
    if (!contrast_->isSliderDown()) contrast_->setValue(m["contrast"].toInt());
    rotate_->setCurrentText(m["rotate"]);
    fit_->setCurrentText(m["fit"]);
    if (!ev_->hasFocus()) ev_->setValue(m["ev"].toInt());
    aeLock_->setChecked(m["ae"] == "1");
    awbLock_->setChecked(m["awb"] == "1");
    audioBox_->setChecked(m["audio"] == "1");
    if (!power_->view()->isVisible()) power_->setCurrentText(m["power"]);
    syncing_ = false;
  }
  stateLabel_->setText(state_);
  detailLabel_->setText(d);
  updateButtons();
  if (selftest_) selftestStep();
}

void MainWindow::updateButtons() {
  const bool running = proc_.state() != QProcess::NotRunning;
  startBtn_->setText(running ? "Stop service" : "Start service");
  pauseBtn_->setEnabled(running);
  pauseBtn_->setText(state_ == "paused" ? "Resume" : "Pause");
  launchBtn_->setEnabled(running);
  if (!running) stateLabel_->setText("stopped");
  if (tray_) {
    const QColor c = !running ? Qt::gray : state_ == "streaming" ? QColor(60, 200, 60) : state_ == "paused" ? QColor(230, 160, 30) : QColor(80, 140, 230);
    tray_->setIcon(makeIcon(c));
    tray_->setToolTip("PhoneCam: " + stateLabel_->text());
    trayStart_->setText(running ? "Stop service" : "Start service");
    trayPause_->setText(state_ == "paused" ? "Resume" : "Pause");
    trayPause_->setEnabled(running);
  }
}

// ---- log --------------------------------------------------------------------------------------

void MainWindow::onProcessOutput() {
  const QString text = QString::fromLocal8Bit(proc_.readAll());
  for (QString line : text.split('\n', Qt::SkipEmptyParts)) {
    // phonecamd redraws nothing with \r, but be safe with stray carriage returns
    line.remove('\r');
    log(line, true);
  }
}

void MainWindow::log(const QString& line, bool) {
  const QString stamped = QDateTime::currentDateTime().toString("HH:mm:ss ") + line;
  lines_ << stamped;
  if (lines_.size() > 5000) lines_.removeFirst();
  appendRendered(stamped);
}

void MainWindow::appendRendered(const QString& line) {
  const bool stats = line.contains("[stats]");
  if (stats && !showStats_->isChecked()) return;
  if (!filter_->text().isEmpty() && !line.contains(filter_->text(), Qt::CaseInsensitive)) return;
  QString color = "#d0d0d0";
  if (stats) color = "#808080";
  else if (line.contains("[abr]")) color = "#e0a030";
  else if (line.contains("error", Qt::CaseInsensitive) || line.contains("cannot") || line.contains("failed") ||
           line.contains("rejected") || line.contains("not paired"))
    color = "#ff6060";
  else if (line.contains("connected to") || line.contains("phone:") || line.contains("paired")) color = "#70e070";
  logView_->appendHtml(QString("<span style=\"color:%1;white-space:pre\">%2</span>").arg(color, line.toHtmlEscaped()));
  if (autoScroll_->isChecked()) logView_->verticalScrollBar()->setValue(logView_->verticalScrollBar()->maximum());
}

void MainWindow::renderLog() {
  logView_->clear();
  for (const QString& l : lines_) appendRendered(l);
}

void MainWindow::saveLog() {
  const QString f = QFileDialog::getSaveFileName(this, "Save log", QDir::homePath() + "/phonecam-log.txt");
  if (f.isEmpty()) return;
  QFile out(f);
  if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) out.write(lines_.join('\n').toUtf8() + "\n");
}

// ---- tools ------------------------------------------------------------------------------------

QString MainWindow::runCapture(const QString& program, const QStringList& args, int ms) {
  QProcess p;
  p.setProcessChannelMode(QProcess::MergedChannels);
  p.start(program, args);
  if (!p.waitForStarted(1500)) return "(cannot run " + program + ")";
  if (!p.waitForFinished(ms)) { p.kill(); return "(timed out)"; }
  return QString::fromLocal8Bit(p.readAll()).trimmed();
}

void MainWindow::refreshDevices() {
  const QString out = runCapture("adb", {"devices", "-l"});
  serial_->clear();
  serial_->addItem("");
  for (const QString& l : out.split('\n')) {
    const QStringList w = l.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (w.size() >= 2 && w[1] == "device") serial_->addItem(w[0] + "  (" + l.section("model:", 1).section(' ', 0, 0) + ")", w[0]);
  }
  log("adb devices: " + QString(out).replace('\n', " | "));
}

void MainWindow::runPair() {
  const QString code = pairCode_->text().trimmed();
  if (code.size() != 6) { pairOut_->setPlainText("Type the 6-digit code shown on the phone."); return; }
  // phonecamd pair [HOST|-] CODE   ("-" = discover the phone with mDNS)
  const QStringList real{"pair", pairHost_->text().trimmed().isEmpty() ? QString("-") : pairHost_->text().trimmed(), code};
  pairOut_->setPlainText(runCapture(daemonPath(), real, 15000));
  log("pairing: " + QString(pairOut_->toPlainText()).replace('\n', " | "));
}

void MainWindow::runDiagnostics() {
  log("--- diagnostics ---");
  log("phonecamd: " + daemonPath() + (QFileInfo(daemonPath()).isExecutable() ? "  (ok)" : "  (NOT FOUND: set it in Settings)"));
  const QString adb = runCapture("adb", {"version"});
  log("adb: " + adb.section('\n', 0, 0) + (adb.startsWith("(") ? "   -> sudo apt install adb" : ""));
  const QString dev = device_->text().trimmed();
  QFileInfo fi(dev);
  log(QString("%1: %2").arg(dev, !fi.exists() ? "MISSING -> sudo tools/setup_virtual_cam.sh"
                            : (fi.isReadable() && fi.isWritable()) ? "exists, readable and writable (ok)"
                                                                    : "exists but you lack permission (log out/in or re-run setup_virtual_cam.sh)"));
  const QString mods = runCapture("sh", {"-c", "lsmod | grep -c '^v4l2loopback'"});
  log(QString("v4l2loopback module: %1").arg(mods.trimmed() == "0" ? "NOT loaded -> sudo tools/setup_virtual_cam.sh" : "loaded"));
  const QString sb = runCapture("sh", {"-c", "command -v mokutil >/dev/null && mokutil --sb-state || echo 'mokutil not installed'"});
  log("Secure Boot: " + sb.section('\n', 0, 0) + "  (if enabled, unsigned v4l2loopback may fail to load)");
  const QString holders = runCapture("sh", {"-c", "command -v fuser >/dev/null && fuser -v " + dev + " 2>&1 | tail -n +1 || true"});
  if (!holders.trimmed().isEmpty()) log("programs using " + dev + ": " + QString(holders).replace('\n', " | "));
  log("--- end ---");
}

// ---- self test (used by tools/test_gui.sh with QT_QPA_PLATFORM=offscreen) ---------------------

void MainWindow::selftestStep() {
  ++selftestTicks_;
  auto fail = [this](const QString& why) {
    fprintf(stderr, "SELFTEST FAIL: %s\n", qPrintable(why));
    stopService();
    QApplication::exit(1);
  };
  if (selftestTicks_ > 40) return fail("timeout in phase " + QString::number(selftestPhase_));
  switch (selftestPhase_) {
    case 0:
      if (state_ == "streaming") { ctl("pause"); selftestPhase_ = 1; }
      break;
    case 1:
      if (state_ == "paused") { ctl("resume"); selftestPhase_ = 2; }
      break;
    case 2:
      if (state_ == "streaming") {
        if (!lines_.join('\n').contains("connected to")) return fail("log screen has no daemon output");
        if (preview_->framesSeen() == 0) break;  // wait for the first preview frame (times out into a failure)
        fprintf(stderr, "SELFTEST preview frames: %d\n", preview_->framesSeen());
        stopService();
        selftestPhase_ = 3;
      }
      break;
    case 3:
      if (state_ == "stopped") { fprintf(stderr, "SELFTEST PASS\n"); QApplication::exit(0); selftestPhase_ = 4; }
      break;
    default: break;
  }
}
