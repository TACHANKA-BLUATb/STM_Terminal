#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <QDebug>
#include <QMessageBox>
#include <QDesktopServices>
#include <QUrl>
#include <QFileInfo>
#include <QTextStream>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QStyle>
#include <QIntValidator>
#include <QGroupBox>

namespace {
constexpr qint32 kUartBaudRate = 115200;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , serial(new QSerialPort(this))
    , isLogging(false)
    , waitingForStatusResponse(false)
{
    ui->setupUi(this);

    refreshPorts();

    ui->refreshPortsButton->setText(QString());
    ui->refreshPortsButton->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
    ui->refreshPortsButton->setToolTip("Обновить список COM-портов");
    ui->refreshPortsButton->setFixedSize(34, 30);

    ui->sendFeedbackSpeedButton->setToolTip("Отправить: LogSpeed <значение>");
    ui->FeedbackSpeedSpinBox->setRange(0, 1000000);

    connect(serial, &QSerialPort::readyRead, this, &MainWindow::readSerialData);

    connect(ui->refreshPortsButton, &QPushButton::clicked, this, &MainWindow::on_refreshPorts_clicked);
    connect(ui->btn_start_log, &QPushButton::clicked, this, &MainWindow::on_startLog_clicked);
    connect(ui->btn_stop_log, &QPushButton::clicked, this, &MainWindow::on_stopLog_clicked);
    connect(ui->btn_view_log, &QPushButton::clicked, this, &MainWindow::on_viewLog_clicked);
    connect(ui->sendCommandButton, &QPushButton::clicked, this, &MainWindow::on_sendCommand_clicked);
    connect(ui->sendFeedbackSpeedButton, &QPushButton::clicked, this, &MainWindow::on_sendFeedbackSpeed_clicked);
    connect(ui->clearResponseButton, &QPushButton::clicked, this, &MainWindow::on_clearResponse_clicked);
    connect(ui->commandLineEdit, &QLineEdit::returnPressed, this, &MainWindow::on_sendCommand_clicked);

    updateButtonsState();
    statusBar()->showMessage("Выберите COM-порт и нажмите «Подключиться».");
}

MainWindow::~MainWindow()
{
    disconnectFromPort();
    if (logFile.isOpen()) {
        logFile.close();
    }
    delete ui;
}

QString MainWindow::shortPortName(const QString &portName)
{
    if (portName.startsWith("COM", Qt::CaseInsensitive)) {
        return portName.mid(3);      // COM3 -> 3
    }
    return portName;
}

void MainWindow::refreshPorts()
{
    const QString previousPortName = ui->portComboBox->currentData().toString();
    ui->portComboBox->clear();

    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &port : ports) {
        const QString portName = port.portName();
        const QString displayName = shortPortName(portName);
        const QString description = port.description();

        ui->portComboBox->addItem(displayName, portName);
        const int index = ui->portComboBox->count() - 1;
        QString tooltip = portName;
        if (!description.isEmpty()) {
            tooltip += " — " + description;
        }
        ui->portComboBox->setItemData(index, tooltip, Qt::ToolTipRole);
    }

    int restoreIndex = -1;
    for (int i = 0; i < ui->portComboBox->count(); ++i) {
        if (ui->portComboBox->itemData(i).toString() == previousPortName) {
            restoreIndex = i;
            break;
        }
    }
    if (restoreIndex >= 0) {
        ui->portComboBox->setCurrentIndex(restoreIndex);
    }

    updateButtonsState();
}

bool MainWindow::connectToSelectedPort()
{
    if (serial->isOpen()) {
        return true;
    }

    if (ui->portComboBox->currentIndex() < 0) {
        statusBar()->showMessage("COM-порты не найдены. Подключите STM32 и нажмите кнопку обновления портов.");
        return false;
    }

    const QString portName = ui->portComboBox->currentData().toString();
    serial->setPortName(portName);
    serial->setBaudRate(kUartBaudRate);
    serial->setDataBits(QSerialPort::Data8);
    serial->setParity(QSerialPort::NoParity);
    serial->setStopBits(QSerialPort::OneStop);
    serial->setFlowControl(QSerialPort::NoFlowControl);

    //первая страница читает телеметрию, вторая отправляет команды.
    if (!serial->open(QIODevice::ReadWrite)) {
        statusBar()->showMessage("Ошибка подключения к " + portName + ": " + serial->errorString());
        updateButtonsState();
        return false;
    }

    receivedData.clear();
    appendStmResponse("[PC] Подключено к " + portName);
    statusBar()->showMessage("Подключено к " + serial->portName());
    updateButtonsState();
    return true;
}

void MainWindow::disconnectFromPort()
{
    if (serial->isOpen()) {
        const QString portName = serial->portName();
        serial->close();
        appendStmResponse("[PC] Отключено от " + portName);
    }

    if (isLogging) {
        on_stopLog_clicked();
    }

    updateButtonsState();
}

void MainWindow::updateButtonsState()
{
    const bool isConnected = serial->isOpen();
    ui->connectButton->setText(isConnected ? "Отключиться" : "Подключиться");


    ui->portComboBox->setEnabled(!isConnected);
    ui->refreshPortsButton->setEnabled(!isConnected);
    ui->sendCommandButton->setEnabled(isConnected);
    ui->commandLineEdit->setEnabled(isConnected);
    ui->sendFeedbackSpeedButton->setEnabled(isConnected);
    ui->FeedbackSpeedSpinBox->setEnabled(isConnected);
    ui->LogCheckBox->setEnabled(isConnected);

    ui->btn_start_log->setEnabled(!isLogging && isConnected);
    ui->btn_stop_log->setEnabled(isLogging);

    const bool logExists = !currentLogFileName.isEmpty() && QFileInfo::exists(currentLogFileName);
    ui->btn_view_log->setEnabled(logExists);

    // Кнопки логов оставляем с базовым стилем Qt, как у кнопки «Задать».
    ui->btn_start_log->setStyleSheet(QString());
    ui->btn_stop_log->setStyleSheet(QString());
    ui->btn_view_log->setStyleSheet(QString());
}

void MainWindow::on_connectButton_clicked()
{
    if (serial->isOpen()) {
        disconnectFromPort();
        statusBar()->showMessage("Отключено.");
    } else {
        connectToSelectedPort();
    }
}

void MainWindow::on_refreshPorts_clicked()
{
    refreshPorts();
    statusBar()->showMessage("Список COM-портов обновлён. Подключение не выполнялось.");
}

void MainWindow::readSerialData()
{
    receivedData.append(serial->readAll());

    while (receivedData.contains('\n')) {
        const int nl = receivedData.indexOf('\n');
        QByteArray oneLine = receivedData.left(nl);
        receivedData.remove(0, nl + 1);

        QString line = QString::fromUtf8(oneLine).trimmed();
        if (line.isEmpty()) {
            continue;
        }

        if (line.startsWith("mode=")) {
            parseAndDisplay(line);
            if (waitingForStatusResponse) {
                appendStmResponse(line);
                waitingForStatusResponse = false;
            }
        } else {
            appendStmResponse(line);
        }

        if (isLogging && logFile.isOpen()) {
            QTextStream out(&logFile);
            out << QDateTime::currentDateTime().toString("hh:mm:ss.zzz") << " " << line << "\n";
            logFile.flush();
        }
    }
}

QMap<QString, QString> MainWindow::parseKeyValueLine(const QString &line) const
{
    QMap<QString, QString> values;
    const QStringList tokens = line.split(' ', Qt::SkipEmptyParts);
    for (const QString &token : tokens) {
        const int eq = token.indexOf('=');
        if (eq <= 0) {
            continue;
        }
        values.insert(token.left(eq), token.mid(eq + 1));
    }
    return values;
}

int MainWindow::intValue(const QMap<QString, QString> &values, const QString &key)
{
    bool ok = false;
    const int value = values.value(key).toInt(&ok);
    return ok ? value : 0;
}

double MainWindow::doubleValue(const QMap<QString, QString> &values, const QString &key)
{
    QString text = values.value(key);
    text.remove("dps", Qt::CaseInsensitive);
    text.replace(',', '.');
    bool ok = false;
    const double value = text.toDouble(&ok);
    return ok ? value : 0.0;
}

void MainWindow::parseAndDisplay(const QString &line)
{
    const QMap<QString, QString> values = parseKeyValueLine(line);

    SensorData data;
    data.mode = intValue(values, "mode");
    data.mpu = intValue(values, "mpu");
    data.target = intValue(values, "target");
    data.tr = doubleValue(values, "tr");
    data.dir = intValue(values, "dir");
    data.speedDps = doubleValue(values, "spd");
    data.ax = intValue(values, "ax");
    data.ay = intValue(values, "ay");
    data.az = intValue(values, "az");
    data.gx = intValue(values, "gx");
    data.gy = intValue(values, "gy");
    data.gz = intValue(values, "gz");
    data.tx = intValue(values, "tx");
    data.ty = intValue(values, "ty");
    data.tz = intValue(values, "tz");
    data.ex = intValue(values, "ex");
    data.ey = intValue(values, "ey");
    data.ez = intValue(values, "ez");
    data.sx = intValue(values, "sx");
    data.sy = intValue(values, "sy");

    updateUI(data);
}

void MainWindow::appendStmResponse(const QString &line)
{
    ui->responseTextEdit->append(QDateTime::currentDateTime().toString("hh:mm:ss.zzz") + "  " + line);
}

void MainWindow::updateUI(const SensorData &d)
{
    ui->label_mode->setText(QString("mode: %1").arg(d.mode));
    ui->label_mpu->setText(QString("mpu: %1").arg(d.mpu));
    ui->label_target->setText(QString("target: %1").arg(d.target));
    ui->label_tr->setText(QString("tr: %1°").arg(d.tr, 0, 'f', 2));
    ui->label_dir->setText(QString("dir: %1").arg(d.dir));
    ui->label_spd->setText(QString("spd: %1 dps").arg(d.speedDps, 0, 'f', 2));
    ui->label_ax->setText(QString("ax: %1").arg(d.ax));
    ui->label_ay->setText(QString("ay: %1").arg(d.ay));
    ui->label_az->setText(QString("az: %1").arg(d.az));
    ui->label_gx->setText(QString("gx: %1").arg(d.gx));
    ui->label_gy->setText(QString("gy: %1").arg(d.gy));
    ui->label_gz->setText(QString("gz: %1").arg(d.gz));
    ui->label_tx->setText(QString("tx: %1").arg(d.tx));
    ui->label_ty->setText(QString("ty: %1").arg(d.ty));
    ui->label_tz->setText(QString("tz: %1").arg(d.tz));
    ui->label_ex->setText(QString("ex: %1").arg(d.ex));
    ui->label_ey->setText(QString("ey: %1").arg(d.ey));
    ui->label_ez->setText(QString("ez: %1").arg(d.ez));
    ui->label_sx->setText(QString("sx: %1 us").arg(d.sx));
    ui->label_sy->setText(QString("sy: %1 us").arg(d.sy));
}

QString MainWindow::getCurrentTimestamp() const
{
    return QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss");
}

void MainWindow::on_startLog_clicked()
{
    if (isLogging || !serial->isOpen()) {
        return;
    }

    currentLogFileName = QString("Log_%1.txt").arg(getCurrentTimestamp());
    logFile.setFileName(currentLogFileName);

    if (logFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        isLogging = true;
        updateButtonsState();
        statusBar()->showMessage("Логирование начато: " + currentLogFileName);
    } else {
        statusBar()->showMessage("Ошибка создания файла лога!");
        currentLogFileName.clear();
    }
}

void MainWindow::on_stopLog_clicked()
{
    if (!isLogging) {
        return;
    }

    if (logFile.isOpen()) {
        logFile.close();
    }

    isLogging = false;
    updateButtonsState();
    statusBar()->showMessage("Логирование остановлено. Файл сохранён: " + currentLogFileName);
}

void MainWindow::on_viewLog_clicked()
{
    if (currentLogFileName.isEmpty() || !QFileInfo::exists(currentLogFileName)) {
        statusBar()->showMessage("Нет сохранённого лога");
        return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(currentLogFileName).absoluteFilePath()));
}

void MainWindow::on_sendCommand_clicked()
{
    if (!serial->isOpen()) {
        statusBar()->showMessage("Сначала подключитесь к STM32 кнопкой «Подключиться».");
        return;
    }

    const QString command = ui->commandLineEdit->text().trimmed();
    if (command.isEmpty()) {
        return;
    }

    const QByteArray payload = command.toUtf8() + "\r\n";
    const QString normalizedCommand = command.trimmed().toLower();
    const qint64 written = serial->write(payload);
    if (written == payload.size()) {
        appendStmResponse("[PC] > " + command);
        waitingForStatusResponse = (normalizedCommand == "status");
        ui->commandLineEdit->clear();
        statusBar()->showMessage("Команда отправлена: " + command);
    } else {
        statusBar()->showMessage("Ошибка отправки команды: " + serial->errorString());
    }
}

void MainWindow::on_sendFeedbackSpeed_clicked()
{
    if (!serial->isOpen()) {
        statusBar()->showMessage("Сначала подключитесь к STM32 кнопкой «Подключиться».");
        return;
    }

    const QString command = QString("LogSpeed %1").arg(ui->FeedbackSpeedSpinBox->value());
    const QByteArray payload = command.toUtf8() + "\r\n";
    const qint64 written = serial->write(payload);
    if (written == payload.size()) {
        appendStmResponse("[PC] > " + command);
        statusBar()->showMessage("Частота вывода отправлена: " + command);
    } else {
        statusBar()->showMessage("Ошибка отправки команды: " + serial->errorString());
    }
}

void MainWindow::on_LogCheckBox_toggled(bool checked)
{
    if (!serial->isOpen()) {
        statusBar()->showMessage("Сначала подключитесь к STM32 кнопкой «Подключиться».");
        return;
    }

    const QString command = QString("log %1").arg(checked ? 1 : 0);
    const QByteArray payload = command.toUtf8() + "\r\n";
    const qint64 written = serial->write(payload);
    if (written == payload.size()) {
        appendStmResponse("[PC] > " + command);
        statusBar()->showMessage(checked ? "Получение логов включено" : "Получение логов выключено");
    } else {
        statusBar()->showMessage("Ошибка отправки команды: " + serial->errorString());
    }
}

void MainWindow::on_clearResponse_clicked()
{
    ui->responseTextEdit->clear();
}
