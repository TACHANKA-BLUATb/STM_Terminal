#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QtSerialPort/QSerialPort>
#include <QtSerialPort/QSerialPortInfo>
#include <QFile>
#include <QDateTime>
#include <QMap>

QT_BEGIN_NAMESPACE
namespace Ui { class MainWindow; }
QT_END_NAMESPACE

// Структура для хранения всех параметров из debug-строки STM32.
struct SensorData {
    int mode = 0;
    int mpu = 0;
    int target = 0;
    double tr = 0.0;
    int dir = 0;
    double speedDps = 0.0;
    int ax = 0, ay = 0, az = 0;
    int gx = 0, gy = 0, gz = 0;
    int tx = 0, ty = 0, tz = 0;
    int ex = 0, ey = 0, ez = 0;
    int sx = 0, sy = 0;
};

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

private slots:
    void on_connectButton_clicked();
    void readSerialData();
    void on_startLog_clicked();
    void on_stopLog_clicked();
    void on_viewLog_clicked();
    void on_sendCommand_clicked();
    void on_sendFeedbackSpeed_clicked();
    void on_LogCheckBox_toggled(bool checked);
    void on_clearResponse_clicked();
    void on_refreshPorts_clicked();

private:
    Ui::MainWindow *ui;
    QSerialPort *serial;
    QByteArray receivedData;
    QFile logFile;
    bool isLogging;
    QString currentLogFileName;
    bool waitingForStatusResponse;

    void refreshPorts();
    bool connectToSelectedPort();
    void disconnectFromPort();
    void parseAndDisplay(const QString &line);
    void appendStmResponse(const QString &line);
    void updateUI(const SensorData &data);
    QString getCurrentTimestamp() const;
    void updateButtonsState();
    QMap<QString, QString> parseKeyValueLine(const QString &line) const;
    static int intValue(const QMap<QString, QString> &values, const QString &key);
    static double doubleValue(const QMap<QString, QString> &values, const QString &key);
    static QString shortPortName(const QString &portName);
};

#endif // MAINWINDOW_H
