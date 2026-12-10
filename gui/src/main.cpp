// phonecam-gui: control panel for phonecamd (start/stop, pause, settings, Wi-Fi pairing, log).
//   phonecam-gui [--minimized] [--selftest]
#include <QApplication>
#include <QTabWidget>
#include <QTimer>

#include "mainwindow.h"

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QApplication::setApplicationName("phonecam-gui");
  QApplication::setOrganizationName("phonecam");
  QApplication::setQuitOnLastWindowClosed(false);  // closing the window keeps the tray icon (and service)
  bool minimized = false, selftest = false;
  QString shotDir;  // debug: --shot DIR saves a picture of every tab and exits
  for (int i = 1; i < argc; ++i) {
    const QString a = argv[i];
    if (a == "--minimized") minimized = true;
    if (a == "--selftest") selftest = true;
    if (a == "--shot" && i + 1 < argc) shotDir = argv[++i];
  }
  MainWindow w(selftest);
  if (!minimized && !selftest) w.show();
  if (!shotDir.isEmpty()) {
    w.show();
    QTimer::singleShot(800, [&] {
      auto* tabs = w.findChild<QTabWidget*>();
      for (int i = 0; tabs && i < tabs->count(); ++i) {
        tabs->setCurrentIndex(i);
        QApplication::processEvents();
        w.grab().save(QString("%1/tab%2.png").arg(shotDir).arg(i));
      }
      QApplication::quit();
    });
  }
  return app.exec();
}
