#pragma once
#include <QByteArray>
#include <QImage>
#include <QMainWindow>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QSpinBox;
class QLocalSocket;
class QSystemTrayIcon;
class QAction;

// Click anywhere on the pad to tap-to-focus there (0..1 from the top-left of the upright picture).
class FocusPad : public QWidget {
  Q_OBJECT
 public:
  explicit FocusPad(QWidget* parent = nullptr);
  QSize sizeHint() const override { return {240, 135}; }

 signals:
  void focusAt(double x, double y);

 protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent* e) override;

 private:
  QPointF last_{-1, -1};
};

// Live picture from phonecamd's preview socket: exactly what apps get from the virtual webcam.
class PreviewWidget : public QWidget {
  Q_OBJECT
 public:
  explicit PreviewWidget(QWidget* parent = nullptr);
  void setActive(bool on);  // connects while the service runs, disconnects otherwise
  int framesSeen() const { return frames_; }
  QSize sizeHint() const override { return {480, 270}; }

 protected:
  void paintEvent(QPaintEvent*) override;

 private slots:
  void onReadyRead();
  void tryConnect();

 private:
  QLocalSocket* sock_;
  QTimer retry_;
  QByteArray buf_;
  QImage img_;
  bool active_ = false;
  int frames_ = 0;
};

class MainWindow : public QMainWindow {
  Q_OBJECT
 public:
  explicit MainWindow(bool selftest);
  ~MainWindow() override;

 protected:
  void closeEvent(QCloseEvent* e) override;

 private slots:
  void toggleService();
  void togglePause();
  void pollState();
  void onProcessOutput();
  void applySettings();
  void restoreDefaults();
  void refreshDevices();
  void runPair();
  void runDiagnostics();
  void renderLog();
  void saveLog();

 private:
  QString ctl(const QString& line, int ms = 800);
  void setting(const QString& line);  // quiet ctl for sliders: only logs failures
  QString daemonPath() const;
  QStringList buildArgs() const;
  void startService();
  void stopService();
  void log(const QString& line, bool fromDaemon = false);
  void appendRendered(const QString& line);
  QString runCapture(const QString& program, const QStringList& args, int ms = 4000);
  void loadSettings();
  void saveSettings();
  void setAutostartLogin(bool on);
  void buildUi();
  void buildTray();
  void updateButtons();
  void selftestStep();

  QProcess proc_;
  QTimer pollTimer_;
  QStringList lines_;
  QString state_ = "stopped";
  bool serviceWanted_ = false;

  // status tab
  QLabel *stateLabel_{}, *detailLabel_{};
  QPushButton *startBtn_{}, *pauseBtn_{}, *launchBtn_{};
  QCheckBox* torchBox_{};
  QSlider* zoomSlider_{};
  QSpinBox* liveBitrate_{};
  PreviewWidget* preview_{};
  QCheckBox *mirrorBox_{}, *aeLock_{}, *awbLock_{}, *audioBox_{};
  QSlider *bright_{}, *contrast_{};
  QSpinBox* ev_{};
  QComboBox *rotate_{}, *fit_{}, *res_{}, *power_{};
  bool syncing_ = false;
  // settings tab
  QComboBox *mode_{}, *size_{}, *serial_{}, *api_{}, *camera_{}, *abr_{}, *launch_{};
  QLineEdit *device_{}, *wifiHost_{}, *daemon_{}, *apk_{}, *extra_{};
  QSpinBox *bitrate_{}, *minBitrate_{}, *maxBitrate_{}, *port_{};
  QCheckBox *install_{}, *autoStart_{}, *startPaused_{}, *loginStart_{}, *toTray_{};
  // wifi tab
  QLineEdit *pairHost_{}, *pairCode_{};
  QPlainTextEdit* pairOut_{};
  // log tab
  QPlainTextEdit* logView_{};
  QLineEdit* filter_{};
  QCheckBox *showStats_{}, *autoScroll_{};
  // tray
  QSystemTrayIcon* tray_{};
  QAction *trayStart_{}, *trayPause_{};

  bool selftest_;
  int selftestPhase_ = 0;
  int selftestTicks_ = 0;
};
