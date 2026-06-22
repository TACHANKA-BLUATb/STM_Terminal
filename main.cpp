#include "mainwindow.h"

#include <QApplication>
#include <QLocale>
#include <QTranslator>

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);

  QTranslator translator;
  const QStringList ui_languages = QLocale::system().uiLanguages();
  for (const QString &locale : ui_languages) {
    const QString base_name = "STM32_Terminal_" + QLocale(locale).name();
    if (translator.load(":/i18n/" + base_name)) {
      app.installTranslator(&translator);
      break;
    }
  }

  MainWindow main_window;
  main_window.show();

  return QApplication::exec();
}
