#include "mainwindow.h"

#include "ui_mainwindow.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileInfo>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QStyle>
#include <QTextStream>
#include <QUrl>

namespace {
constexpr qint32 kUartBaudRate = 115200;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent),
      m_ui(new Ui::MainWindow),
      m_serial(new QSerialPort(this)),
      m_waiting_for_status_response(false) {
  m_ui->setupUi(this);

  RefreshPorts();

  m_ui->refreshPortsButton->setText(QString());
  m_ui->refreshPortsButton->setIcon(
      style()->standardIcon(QStyle::SP_BrowserReload));
  m_ui->refreshPortsButton->setToolTip(QString("Обновить список COM-портов"));
  m_ui->refreshPortsButton->setFixedSize(34, 30);

  m_ui->sendFeedbackSpeedButton->setToolTip(QString("Отправить: LogSpeed <значение>"));
  m_ui->feedbackSpeedSpinBox->setRange(0, 1000000);

  connect(m_serial, &QSerialPort::readyRead, this,
          &MainWindow::ReadSerialData);

  connect(m_ui->connectButton, &QPushButton::clicked, this,
          &MainWindow::ConnectButtonClicked);
  connect(m_ui->refreshPortsButton, &QPushButton::clicked, this,
          &MainWindow::RefreshPortsClicked);
  connect(m_ui->startLogButton, &QPushButton::clicked, this,
          &MainWindow::StartLogClicked);
  connect(m_ui->stopLogButton, &QPushButton::clicked, this,
          &MainWindow::StopLogClicked);
  connect(m_ui->viewLogButton, &QPushButton::clicked, this,
          &MainWindow::ViewLogClicked);
  connect(m_ui->sendCommandButton, &QPushButton::clicked, this,
          &MainWindow::SendCommandClicked);
  connect(m_ui->sendFeedbackSpeedButton, &QPushButton::clicked, this,
          &MainWindow::SendFeedbackSpeedClicked);
  connect(m_ui->clearResponseButton, &QPushButton::clicked, this,
          &MainWindow::ClearResponseClicked);
  connect(m_ui->commandLineEdit, &QLineEdit::returnPressed, this,
          &MainWindow::SendCommandClicked);
  connect(m_ui->logCheckBox, &QCheckBox::toggled, this,
          &MainWindow::LogCheckBoxToggled);

  UpdateButtonsState();
  statusBar()->showMessage(QString("Выберите COM-порт и нажмите «Подключиться»."));
}

MainWindow::~MainWindow() {
  DisconnectFromPort();
  if (m_log_file.isOpen()) {
    m_log_file.close();
  }
  delete m_ui;
}

QString MainWindow::ShortPortName(const QString &port_name) {
  if (port_name.startsWith("COM", Qt::CaseInsensitive)) {
    return port_name.mid(3);  // COM3 -> 3
  }
  return port_name;
}

void MainWindow::RefreshPorts() {
  const QString previous_port_name = m_ui->portComboBox->currentData().toString();
  m_ui->portComboBox->clear();

  const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
  for (const QSerialPortInfo &port : ports) {
    const QString port_name = port.portName();
    const QString display_name = ShortPortName(port_name);
    const QString description = port.description();

    m_ui->portComboBox->addItem(display_name, port_name);
    const int index = m_ui->portComboBox->count() - 1;

    QString tooltip = port_name;
    if (!description.isEmpty()) {
      tooltip += " — " + description;
    }
    m_ui->portComboBox->setItemData(index, tooltip, Qt::ToolTipRole);
  }

  int restore_index = -1;
  for (int i = 0; i < m_ui->portComboBox->count(); ++i) {
    if (m_ui->portComboBox->itemData(i).toString() == previous_port_name) {
      restore_index = i;
      break;
    }
  }

  if (restore_index >= 0) {
    m_ui->portComboBox->setCurrentIndex(restore_index);
  }

  UpdateButtonsState();
}

bool MainWindow::ConnectToSelectedPort() {
  if (m_serial->isOpen()) {
    return true;
  }

  if (m_ui->portComboBox->currentIndex() < 0) {
    statusBar()->showMessage(
        QString("COM-порты не найдены. Подключите STM32 и нажмите кнопку обновления "
        "портов."));
    return false;
  }

  const QString port_name = m_ui->portComboBox->currentData().toString();
  m_serial->setPortName(port_name);
  m_serial->setBaudRate(kUartBaudRate);
  m_serial->setDataBits(QSerialPort::Data8);
  m_serial->setParity(QSerialPort::NoParity);
  m_serial->setStopBits(QSerialPort::OneStop);
  m_serial->setFlowControl(QSerialPort::NoFlowControl);

  // Порт открываем только после нажатия кнопки
  if (!m_serial->open(QIODevice::ReadWrite)) {
    statusBar()->showMessage("Ошибка подключения к " + port_name + ": " +
                             m_serial->errorString());
    UpdateButtonsState();
    return false;
  }

  m_received_data.clear();
  AppendStmResponse("[PC] Подключено к " + port_name);
  statusBar()->showMessage("Подключено к " + m_serial->portName());
  UpdateButtonsState();
  return true;
}

void MainWindow::DisconnectFromPort() {
  if (m_serial->isOpen()) {
    const QString port_name = m_serial->portName();
    m_serial->close();
    AppendStmResponse("[PC] Отключено от " + port_name);
  }

  if (IsLogging()) {
    StopLogClicked();
  }

  UpdateButtonsState();
}

void MainWindow::UpdateButtonsState() {
  const bool is_connected = m_serial->isOpen();

  m_ui->connectButton->setText(is_connected ? "Отключиться" : "Подключиться");
  m_ui->connectButton->setStyleSheet(
      QString(
      "QPushButton#connectButton {"
      "background-color: rgb(255, 190, 115);"
      "color: black;"
      "border: 1px solid rgb(210, 145, 70);"
      "border-radius: 5px;"
      "font-weight: bold;"
      "padding: 6px;"
      "}"
      "QPushButton#connectButton:hover {"
      "background-color: rgb(255, 202, 135);"
      "}"
      "QPushButton#connectButton:pressed {"
      "background-color: rgb(225, 158, 82);"
      "padding-left: 7px;"
      "padding-top: 7px;"
      "padding-right: 5px;"
      "padding-bottom: 5px;"
      "}"));

  m_ui->portComboBox->setEnabled(!is_connected);
  m_ui->refreshPortsButton->setEnabled(!is_connected);
  m_ui->sendCommandButton->setEnabled(is_connected);
  m_ui->commandLineEdit->setEnabled(is_connected);
  m_ui->sendFeedbackSpeedButton->setEnabled(is_connected);
  m_ui->feedbackSpeedSpinBox->setEnabled(is_connected);
  m_ui->logCheckBox->setEnabled(is_connected);

  m_ui->startLogButton->setEnabled(!IsLogging() && is_connected);
  m_ui->stopLogButton->setEnabled(IsLogging());

  const bool log_exists = !m_current_log_file_name.isEmpty() &&
                          QFileInfo::exists(m_current_log_file_name);
  m_ui->viewLogButton->setEnabled(log_exists);

  m_ui->startLogButton->setStyleSheet(QString());
  m_ui->stopLogButton->setStyleSheet(QString());
  m_ui->viewLogButton->setStyleSheet(QString());
}

void MainWindow::ConnectButtonClicked() {
  if (m_serial->isOpen()) {
    DisconnectFromPort();
    statusBar()->showMessage("Отключено.");
    return;
  }

  ConnectToSelectedPort();
}

void MainWindow::RefreshPortsClicked() {
  RefreshPorts();
  statusBar()->showMessage(
      QStringLiteral("Список COM-портов обновлён. Подключение не выполнялось."));
}

void MainWindow::ReadSerialData() {
    m_received_data.append(m_serial->readAll());

    int line_start = 0;

    for (int line_end = m_received_data.indexOf('\n', line_start);
         line_end >= 0;
         line_end = m_received_data.indexOf('\n', line_start)) {

        int line_length = line_end - line_start;

        if (line_length > 0 &&
            m_received_data.at(line_start + line_length - 1) == '\r') {
            --line_length;
        }

        const QString line = QString::fromUtf8(
                                 m_received_data.constData() + line_start,
                                 line_length
                                 ).trimmed();

        if (line.startsWith("mode=")) {
            ParseAndDisplay(line);
            if (m_waiting_for_status_response) {
                AppendStmResponse(line);
                m_waiting_for_status_response = false;
            }
        } else {
            AppendStmResponse(line);
        }

        if (IsLogging() && m_log_file.isOpen()) {
            QTextStream out(&m_log_file);
            out << QDateTime::currentDateTime().toString("hh:mm:ss.zzz") << " "
                << line << "\n";
            m_log_file.flush();
        }

        line_start = line_end + 1;
    }

    // Удаляем только здесь один раз
    if (line_start > 0) {
        m_received_data.remove(0, line_start);
    }
}

QMap<QString, QString> MainWindow::ParseKeyValueLine(const QString &line) const {
  QMap<QString, QString> values;
  const QStringList tokens = line.split(' ', Qt::SkipEmptyParts);

  for (const QString &token : tokens) {
    const int separator_pos = token.indexOf('=');


    const QString key = token.left(separator_pos);
    const QString value = token.mid(separator_pos + 1);
    values.insert(key, value);
  }

  return values;
}

int MainWindow::IntValue(const QMap<QString, QString> &values,
                         const QString &key) {
  bool ok = false;
  const int value = values.value(key).toInt(&ok);
  if (!ok) {
    return 0;
  }
  return value;
}

double MainWindow::DoubleValue(const QMap<QString, QString> &values,
                               const QString &key) {
  QString text = values.value(key);
  text.remove("dps", Qt::CaseInsensitive);
  text.replace(',', '.');

  bool ok = false;
  const double value = text.toDouble(&ok);
  if (!ok) {
    return 0.0;
  }
  return value;
}

void MainWindow::ParseAndDisplay(const QString &line) {
  const QMap<QString, QString> values = ParseKeyValueLine(line);

  SensorData data;
  data.mode = IntValue(values, "mode");
  data.mpu = IntValue(values, "mpu");
  data.target = IntValue(values, "target");
  data.tr = DoubleValue(values, "tr");
  data.dir = IntValue(values, "dir");
  data.speed_dps = DoubleValue(values, "spd");
  data.ax = IntValue(values, "ax");
  data.ay = IntValue(values, "ay");
  data.az = IntValue(values, "az");
  data.gx = IntValue(values, "gx");
  data.gy = IntValue(values, "gy");
  data.gz = IntValue(values, "gz");
  data.tx = IntValue(values, "tx");
  data.ty = IntValue(values, "ty");
  data.tz = IntValue(values, "tz");
  data.ex = IntValue(values, "ex");
  data.ey = IntValue(values, "ey");
  data.ez = IntValue(values, "ez");
  data.sx = IntValue(values, "sx");
  data.sy = IntValue(values, "sy");

  UpdateUi(data);
}

void MainWindow::AppendStmResponse(const QString &line) {
  const QString time = QDateTime::currentDateTime().toString("hh:mm:ss.zzz");
  m_ui->responseTextEdit->append(time + "  " + line);
}

void MainWindow::UpdateUi(const SensorData &data) {
  m_ui->modeLabel->setText(QString("mode: %1").arg(data.mode));
  m_ui->mpuLabel->setText(QString("mpu: %1").arg(data.mpu));
  m_ui->targetLabel->setText(QString("target: %1").arg(data.target));

  m_ui->trackingAngleLabel->setText(
      QString("tr: %1°").arg(data.tr, 0, 'f', 2));
  m_ui->trackingDirectionLabel->setText(QString("dir: %1").arg(data.dir));
  m_ui->trackingSpeedLabel->setText(
      QString("spd: %1 dps").arg(data.speed_dps, 0, 'f', 2));

  m_ui->accelXLabel->setText(QString("ax: %1").arg(data.ax));
  m_ui->accelYLabel->setText(QString("ay: %1").arg(data.ay));
  m_ui->accelZLabel->setText(QString("az: %1").arg(data.az));

  m_ui->gyroXLabel->setText(QString("gx: %1").arg(data.gx));
  m_ui->gyroYLabel->setText(QString("gy: %1").arg(data.gy));
  m_ui->gyroZLabel->setText(QString("gz: %1").arg(data.gz));

  m_ui->targetXLabel->setText(QString("tx: %1").arg(data.tx));
  m_ui->targetYLabel->setText(QString("ty: %1").arg(data.ty));
  m_ui->targetZLabel->setText(QString("tz: %1").arg(data.tz));

  m_ui->errorXLabel->setText(QString("ex: %1").arg(data.ex));
  m_ui->errorYLabel->setText(QString("ey: %1").arg(data.ey));
  m_ui->errorZLabel->setText(QString("ez: %1").arg(data.ez));

  m_ui->servoXLabel->setText(QString("sx: %1 us").arg(data.sx));
  m_ui->servoYLabel->setText(QString("sy: %1 us").arg(data.sy));
}

QString MainWindow::GetCurrentTimestamp() const {
  return QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss");
}

void MainWindow::StartLogClicked() {
    if (IsLogging() || !m_serial->isOpen()) {
        return;
    }

    m_current_log_file_name = QString("Log_%1.txt").arg(GetCurrentTimestamp());
    m_log_file.setFileName(m_current_log_file_name);

    if (m_log_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        UpdateButtonsState();
        statusBar()->showMessage(QString("Логирование начато: " + m_current_log_file_name));
        return;
    }

    statusBar()->showMessage(QString("Ошибка создания файла лога!"));
    m_current_log_file_name.clear();
}

void MainWindow::StopLogClicked() {
    if (!IsLogging()) {
        return;
    }

    m_log_file.close();

    UpdateButtonsState();
    statusBar()->showMessage(QString("Логирование остановлено. Файл сохранён: " +
                                     m_current_log_file_name));
}

void MainWindow::ViewLogClicked() {
  if (m_current_log_file_name.isEmpty() ||
      !QFileInfo::exists(m_current_log_file_name)) {
    statusBar()->showMessage(QString("Нет сохранённого лога"));
    return;
  }

  const QString file_path = QFileInfo(m_current_log_file_name).absoluteFilePath();
  QDesktopServices::openUrl(QUrl::fromLocalFile(file_path));
}

void MainWindow::SendCommandClicked() {
  if (!m_serial->isOpen()) {
    statusBar()->showMessage(
        QString("Сначала подключитесь к STM32 кнопкой «Подключиться»."));
    return;
  }

  const QString command = m_ui->commandLineEdit->text().trimmed();
  if (command.isEmpty()) {
    return;
  }

  const QByteArray payload = command.toUtf8() + "\r\n";
  const qint64 written = m_serial->write(payload);

  if (written == payload.size()) {
    AppendStmResponse("[PC] > " + command);
    m_waiting_for_status_response = (command.toLower() == "status");
    m_ui->commandLineEdit->clear();
    statusBar()->showMessage(QString("Команда отправлена: " + command));
    return;
  }

  statusBar()->showMessage(QString("Ошибка отправки команды: " +
                           m_serial->errorString()));
}

void MainWindow::SendFeedbackSpeedClicked() {
  if (!m_serial->isOpen()) {
    statusBar()->showMessage(
        QString("Сначала подключитесь к STM32 кнопкой «Подключиться»."));
    return;
  }

  const QString command =
      QString("LogSpeed %1").arg(m_ui->feedbackSpeedSpinBox->value());
  const QByteArray payload = command.toUtf8() + "\r\n";
  const qint64 written = m_serial->write(payload);

  if (written == payload.size()) {
    AppendStmResponse("[PC] > " + command);
    statusBar()->showMessage(QString("Частота вывода отправлена: " + command));
    return;
  }

  statusBar()->showMessage(QString("Ошибка отправки команды: " +
                           m_serial->errorString()));
}

void MainWindow::LogCheckBoxToggled(bool checked) {
  if (!m_serial->isOpen()) {
    statusBar()->showMessage(
        QString("Сначала подключитесь к STM32 кнопкой «Подключиться»."));
    return;
  }

  const QString command = QString("log %1").arg(checked ? 1 : 0);
  const QByteArray payload = command.toUtf8() + "\r\n";
  const qint64 written = m_serial->write(payload);

  if (written == payload.size()) {
    AppendStmResponse("[PC] > " + command);
    statusBar()->showMessage(checked ? "Получение логов включено"
                                     : "Получение логов выключено");
    return;
  }

  statusBar()->showMessage(QString("Ошибка отправки команды: " +
                           m_serial->errorString()));
}

void MainWindow::ClearResponseClicked() {
  m_ui->responseTextEdit->clear();
}

bool MainWindow::IsLogging() const {
    return m_log_file.isOpen();
}