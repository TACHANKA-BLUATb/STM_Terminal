#include "mainwindow.h"

#include "ui_mainwindow.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStringList>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTextStream>
#include <QUrl>

#include <array>
#include <cmath>
#include <limits>

namespace {
constexpr qint32 kUartBaudRate = 115200;

// Бинарный пакет повторяет обычную (не packed) Config_Fields_t на
// little-endian STM32. После mac_address[6] ABI добавляет 2 байта padding.
constexpr quint32 kConfigMagic = 0xFEEDFACEu;
constexpr int kMacPaddingBytes = 2;
constexpr int kConfigurationPacketSize = 80;
constexpr int kConfigFormatVersion = 3;
constexpr int kConfigKeyRole = Qt::UserRole + 1;

static_assert(kConfigurationPacketSize == 80,
              "Unexpected Config_Fields_t wire size");

constexpr quint32 kSensorImuBit = 1u << 0;
constexpr quint32 kSensorTemperatureHumidityBit = 1u << 1;
constexpr quint32 kSensorGlonassBit = 1u << 2;
constexpr quint32 kKnownPeripheryMask =
    kSensorImuBit | kSensorTemperatureHumidityBit | kSensorGlonassBit;

const QString kMagicKey = QStringLiteral("magic");
const QString kTypeKey = QStringLiteral("type");
const QString kServerIpKey = QStringLiteral("server_ip");
const QString kDeviceIpKey = QStringLiteral("device_ip");
const QString kMacAddressKey = QStringLiteral("mac_address");
const QString kPeripheryBitmaskKey = QStringLiteral("periphery_bitmask");
const QString kNameKey = QStringLiteral("name");
const QString kHeartbeatIntervalKey = QStringLiteral("heartbeat_interval");
const QString kMinTempKey = QStringLiteral("min_temp");
const QString kMaxTempKey = QStringLiteral("max_temp");
const QString kMinHumKey = QStringLiteral("min_hum");
const QString kMaxHumKey = QStringLiteral("max_hum");

const std::array<QString, 4> kThresholdKeys = {
    kMinTempKey, kMaxTempKey, kMinHumKey, kMaxHumKey};

bool IsUInt32InputKey(const QString &key) {
  return key == kTypeKey || key == kHeartbeatIntervalKey ||
         key == kMinTempKey || key == kMaxTempKey ||
         key == kMinHumKey || key == kMaxHumKey;
}

class ConfigurationItemDelegate final : public QStyledItemDelegate {
 public:
  explicit ConfigurationItemDelegate(QObject *parent = nullptr)
      : QStyledItemDelegate(parent) {}

  QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option,
                        const QModelIndex &index) const override {
    Q_UNUSED(option);
    const QString key = index.data(kConfigKeyRole).toString();
    auto *editor = new QLineEdit(parent);

    if (IsUInt32InputKey(key)) {
      editor->setMaxLength(10);
      editor->setPlaceholderText(QStringLiteral("0…4294967295"));
      editor->setValidator(new QRegularExpressionValidator(
          QRegularExpression(QStringLiteral("^\\d{0,10}$")), editor));
    } else if (key == kNameKey) {
      editor->setMaxLength(32);
    } else if (key == kServerIpKey || key == kDeviceIpKey) {
      editor->setMaxLength(15);
    } else if (key == kMacAddressKey) {
      editor->setMaxLength(17);
    }
    return editor;
  }
};

void AppendUInt32LittleEndian(QByteArray *packet, quint32 value) {
  packet->append(static_cast<char>(value & 0xFFu));
  packet->append(static_cast<char>((value >> 8) & 0xFFu));
  packet->append(static_cast<char>((value >> 16) & 0xFFu));
  packet->append(static_cast<char>((value >> 24) & 0xFFu));
}
}  // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent),
      m_ui(new Ui::MainWindow),
      m_serial(new QSerialPort(this)),
      m_waiting_for_status_response(false),
      m_config_model(nullptr) {
  m_ui->setupUi(this);

  InitializeConfigurationTree();

  // В протоколе предусмотрены три типа датчиков. Старые отдельные пункты
  // «Гироскоп» и «Акселерометр» объединены в один бит IMU.
  m_ui->checkBox->setText(QStringLiteral("Глонасс"));
  m_ui->checkBox_2->setText(QStringLiteral("Темп./влажн."));
  m_ui->checkBox_3->setText(QStringLiteral("IMU"));
  m_ui->checkBox_3->setToolTip(
      QStringLiteral("IMU: гироскоп и акселерометр, бит 0 маски датчиков"));
  m_ui->checkBox_4->hide();

  connect(m_ui->checkBox, &QCheckBox::toggled, this,
          [this](bool) { UpdatePeripheryBitmaskDisplay(); });
  connect(m_ui->checkBox_2, &QCheckBox::toggled, this,
          [this](bool) { UpdatePeripheryBitmaskDisplay(); });
  connect(m_ui->checkBox_3, &QCheckBox::toggled, this,
          [this](bool) { UpdatePeripheryBitmaskDisplay(); });
  UpdatePeripheryBitmaskDisplay();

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

  connect(m_ui->pushButton, &QPushButton::clicked, this,
          &MainWindow::SaveConfigurationClicked);
  connect(m_ui->pushButton_2, &QPushButton::clicked, this,
          &MainWindow::LoadConfigurationClicked);
  connect(m_ui->pushButton_3, &QPushButton::clicked, this,
          &MainWindow::FillConfigurationWithZeroesClicked);
  connect(m_ui->pushButton_4, &QPushButton::clicked, this,
          &MainWindow::SendConfigurationClicked);

  m_ui->pushButton->setToolTip(QStringLiteral("Сохранить конфигурацию в JSON"));
  m_ui->pushButton_2->setToolTip(QStringLiteral("Загрузить конфигурацию из JSON"));
  m_ui->pushButton_4->setToolTip(
      QStringLiteral("Отправить 80-байтовый образ Config_Fields_t без CR/LF"));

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
  m_ui->pushButton_4->setEnabled(is_connected);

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

void MainWindow::InitializeConfigurationTree() {
  m_config_model = new QStandardItemModel(this);
  m_config_model->setHorizontalHeaderLabels(
      {QStringLiteral("Поле Config_Fields_t"), QStringLiteral("Значение")});

  auto add_group = [this](const QString &caption) {
    auto *group = new QStandardItem(caption);
    QFont font = group->font();
    font.setBold(true);
    group->setFont(font);
    group->setEditable(false);

    auto *empty_value = new QStandardItem;
    empty_value->setEditable(false);
    m_config_model->appendRow({group, empty_value});
    return group;
  };

  QStandardItem *service_group = add_group(QStringLiteral("Заголовок"));
  AddConfigurationReadOnlyField(
      service_group, QStringLiteral("magic"), kMagicKey,
      QStringLiteral("0xFEEDFACE"),
      QStringLiteral("Байты 1-4: фиксированная uint32_t-константа. "
                     "По UART: CE FA ED FE"));
  AddConfigurationField(
      service_group, QStringLiteral("type"), kTypeKey,
      QStringLiteral("Байты 5–8: uint32_t little-endian, диапазон "
                     "0…4294967295"));

  QStandardItem *network_group = add_group(QStringLiteral("Сеть"));
  AddConfigurationField(
      network_group, QStringLiteral("ip сервера"), kServerIpKey,
      QStringLiteral("Байты 9–12: IPv4 как uint32_t. "
                     "192.168.1.10 = 0xC0A8010A"));
  AddConfigurationField(
      network_group, QStringLiteral("ip stm"), kDeviceIpKey,
      QStringLiteral("Байты 13–16: IPv4 как uint32_t"));
  AddConfigurationField(
      network_group, QStringLiteral("mac-адрес"), kMacAddressKey,
      QStringLiteral("Байты 17–22: 6 байтов MAC. Байты 23-24 - "
                     "нулевой padding структуры"));

  QStandardItem *periphery_group = add_group(QStringLiteral("Периферия"));
  AddConfigurationReadOnlyField(
      periphery_group, QStringLiteral("periphery_bitmask"),
      kPeripheryBitmaskKey, QStringLiteral("0 (0x00000000)"),
      QStringLiteral("Байты 25–28: uint32_t little-endian. Значение "
                     "формируется чекбоксами датчиков"));

  QStandardItem *device_group = add_group(QStringLiteral("Устройство"));
  AddConfigurationField(
      device_group, QStringLiteral("Имя устройства"), kNameKey,
      QStringLiteral("Байты 29–60: UTF-8, дополнение нулями до 32 байт"));

  QStandardItem *exchange_group = add_group(QStringLiteral("Обмен"));
  AddConfigurationField(
      exchange_group, QStringLiteral("heartbeat-интервал"),
      kHeartbeatIntervalKey,
      QStringLiteral("Байты 61–64: uint32_t little-endian, диапазон "
                     "0…4294967295"));

  QStandardItem *threshold_group =
      add_group(QStringLiteral("Пороговые значения"));
  AddConfigurationField(
      threshold_group, QStringLiteral("min_temp"), kMinTempKey,
      QStringLiteral("Байты 65–68: uint32_t little-endian"));
  AddConfigurationField(
      threshold_group, QStringLiteral("max_temp"), kMaxTempKey,
      QStringLiteral("Байты 69–72: uint32_t little-endian"));
  AddConfigurationField(
      threshold_group, QStringLiteral("min_hum"), kMinHumKey,
      QStringLiteral("Байты 73–76: uint32_t little-endian"));
  AddConfigurationField(
      threshold_group, QStringLiteral("max_hum"), kMaxHumKey,
      QStringLiteral("Байты 77–80: uint32_t little-endian"));

  m_ui->treeView->setModel(m_config_model);
  m_ui->treeView->setItemDelegateForColumn(
      1, new ConfigurationItemDelegate(m_ui->treeView));
  m_ui->treeView->setEditTriggers(
      QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
      QAbstractItemView::SelectedClicked);
  m_ui->treeView->setAlternatingRowColors(true);
  m_ui->treeView->setRootIsDecorated(true);
  m_ui->treeView->setItemsExpandable(true);
  m_ui->treeView->header()->setStretchLastSection(true);
  m_ui->treeView->header()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  m_ui->treeView->expandAll();

  for (QStandardItem *item : m_config_items) {
    if (item != nullptr && item->isEditable()) {
      m_ui->treeView->openPersistentEditor(item->index());
    }
  }
}

void MainWindow::AddConfigurationField(QStandardItem *group,
                                       const QString &caption,
                                       const QString &key,
                                       const QString &tool_tip) {
  auto *label_item = new QStandardItem(caption);
  label_item->setEditable(false);
  label_item->setToolTip(tool_tip);

  auto *value_item = new QStandardItem;
  value_item->setEditable(true);
  value_item->setData(key, kConfigKeyRole);
  value_item->setToolTip(tool_tip);

  group->appendRow({label_item, value_item});
  m_config_items.insert(key, value_item);
}

void MainWindow::AddConfigurationReadOnlyField(
    QStandardItem *group, const QString &caption, const QString &key,
    const QString &value, const QString &tool_tip) {
  auto *label_item = new QStandardItem(caption);
  label_item->setEditable(false);
  label_item->setToolTip(tool_tip);

  auto *value_item = new QStandardItem(value);
  value_item->setEditable(false);
  value_item->setData(key, kConfigKeyRole);
  value_item->setToolTip(tool_tip);

  group->appendRow({label_item, value_item});
  m_config_items.insert(key, value_item);
}

QString MainWindow::ConfigurationValue(const QString &key) const {
  const auto iterator = m_config_items.constFind(key);
  if (iterator == m_config_items.constEnd() || iterator.value() == nullptr) {
    return QString();
  }
  return iterator.value()->text().trimmed();
}

void MainWindow::SetConfigurationValue(const QString &key,
                                       const QString &value) {
  const auto iterator = m_config_items.find(key);
  if (iterator != m_config_items.end() && iterator.value() != nullptr) {
    iterator.value()->setText(value);
  }
}

quint32 MainWindow::CurrentPeripheryBitmask() const {
  quint32 bitmask = 0;
  if (m_ui->checkBox_3->isChecked()) {
    bitmask |= kSensorImuBit;
  }
  if (m_ui->checkBox_2->isChecked()) {
    bitmask |= kSensorTemperatureHumidityBit;
  }
  if (m_ui->checkBox->isChecked()) {
    bitmask |= kSensorGlonassBit;
  }
  return bitmask;
}

void MainWindow::UpdatePeripheryBitmaskDisplay() {
  const quint32 bitmask = CurrentPeripheryBitmask();
  const QString hexadecimal =
      QStringLiteral("%1").arg(bitmask, 8, 16, QLatin1Char('0')).toUpper();
  SetConfigurationValue(kPeripheryBitmaskKey,
                        QStringLiteral("%1 (0x%2)")
                            .arg(bitmask)
                            .arg(hexadecimal));
}

QJsonObject MainWindow::ConfigurationToJson() const {
  auto uint32_value = [this](const QString &key, const QString &caption) {
    quint32 value = 0;
    QString ignored_error;
    ParseUInt32(ConfigurationValue(key), &value, &ignored_error, caption);
    return value;
  };

  QJsonObject object;
  object.insert(QStringLiteral("format_version"), kConfigFormatVersion);
  object.insert(QStringLiteral("magic"), QStringLiteral("0xFEEDFACE"));
  object.insert(QStringLiteral("type"),
                static_cast<double>(
                    uint32_value(kTypeKey, QStringLiteral("type"))));
  object.insert(QStringLiteral("server_ip"),
                ConfigurationValue(kServerIpKey));
  object.insert(QStringLiteral("device_ip"),
                ConfigurationValue(kDeviceIpKey));
  object.insert(QStringLiteral("mac_address"),
                ConfigurationValue(kMacAddressKey));
  object.insert(QStringLiteral("periphery_bitmask"),
                static_cast<double>(CurrentPeripheryBitmask()));
  object.insert(QStringLiteral("name"), ConfigurationValue(kNameKey));
  object.insert(
      QStringLiteral("heartbeat_interval"),
      static_cast<double>(uint32_value(kHeartbeatIntervalKey,
                                       QStringLiteral("heartbeat_interval"))));
  object.insert(QStringLiteral("min_temp"),
                static_cast<double>(
                    uint32_value(kMinTempKey, QStringLiteral("min_temp"))));
  object.insert(QStringLiteral("max_temp"),
                static_cast<double>(
                    uint32_value(kMaxTempKey, QStringLiteral("max_temp"))));
  object.insert(QStringLiteral("min_hum"),
                static_cast<double>(
                    uint32_value(kMinHumKey, QStringLiteral("min_hum"))));
  object.insert(QStringLiteral("max_hum"),
                static_cast<double>(
                    uint32_value(kMaxHumKey, QStringLiteral("max_hum"))));
  object.insert(QStringLiteral("wire_size_bytes"),
                kConfigurationPacketSize);
  return object;
}

bool MainWindow::ApplyConfigurationJson(const QJsonObject &object,
                                        QString *error) {
  auto scalar_text = [](const QJsonValue &value,
                        const QString &default_value) -> QString {
    if (value.isString()) {
      return value.toString();
    }
    if (value.isDouble()) {
      return QString::number(static_cast<qulonglong>(value.toDouble()));
    }
    return default_value;
  };

  const QJsonValue magic_value = object.value(QStringLiteral("magic"));
  if (!magic_value.isUndefined()) {
    bool magic_ok = false;
    quint64 parsed_magic = 0;
    if (magic_value.isString()) {
      QString magic_text = magic_value.toString().trimmed();
      int base = 10;
      if (magic_text.startsWith(QStringLiteral("0x"),
                                Qt::CaseInsensitive)) {
        magic_text.remove(0, 2);
        base = 16;
      }
      parsed_magic = magic_text.toULongLong(&magic_ok, base);
    } else if (magic_value.isDouble()) {
      const double number = magic_value.toDouble();
      magic_ok = std::isfinite(number) && number >= 0.0 &&
                 std::floor(number) == number;
      parsed_magic = static_cast<quint64>(number);
    }

    if (!magic_ok || parsed_magic != kConfigMagic) {
      if (error != nullptr) {
        *error = QStringLiteral("Поле magic должно быть равно 0xFEEDFACE.");
      }
      return false;
    }
  }

  QJsonValue type_value = object.value(QStringLiteral("type"));
  if (type_value.isUndefined()) {
    type_value = object.value(QStringLiteral("message_type"));
  }

  QJsonValue device_ip_value = object.value(QStringLiteral("device_ip"));
  if (device_ip_value.isUndefined()) {
    device_ip_value = object.value(QStringLiteral("stm32_ip"));
  }
  if (device_ip_value.isUndefined()) {
    device_ip_value = object.value(QStringLiteral("controller_ip"));
  }

  QJsonValue name_value = object.value(QStringLiteral("name"));
  if (name_value.isUndefined()) {
    name_value = object.value(QStringLiteral("human_name"));
  }

  QJsonValue heartbeat_value =
      object.value(QStringLiteral("heartbeat_interval"));
  if (heartbeat_value.isUndefined()) {
    heartbeat_value = object.value(QStringLiteral("heartbeat_delay"));
  }

  std::array<QString, 4> threshold_texts = {
      scalar_text(object.value(QStringLiteral("min_temp")),
                  QStringLiteral("0")),
      scalar_text(object.value(QStringLiteral("max_temp")),
                  QStringLiteral("0")),
      scalar_text(object.value(QStringLiteral("min_hum")),
                  QStringLiteral("0")),
      scalar_text(object.value(QStringLiteral("max_hum")),
                  QStringLiteral("0"))};

  const bool named_thresholds_present =
      object.contains(QStringLiteral("min_temp")) ||
      object.contains(QStringLiteral("max_temp")) ||
      object.contains(QStringLiteral("min_hum")) ||
      object.contains(QStringLiteral("max_hum"));
  const QJsonValue old_thresholds = object.value(QStringLiteral("thresholds"));
  if (!named_thresholds_present && old_thresholds.isArray()) {
    const QJsonArray array = old_thresholds.toArray();
    if (array.size() != 4) {
      if (error != nullptr) {
        *error = QStringLiteral(
            "Массив thresholds должен содержать 4 значения: "
            "min_temp, max_temp, min_hum, max_hum.");
      }
      return false;
    }
    for (int index = 0; index < 4; ++index) {
      threshold_texts[index] =
          scalar_text(array.at(index), QStringLiteral("0"));
    }
  }

  SetConfigurationValue(kTypeKey,
                        scalar_text(type_value, QStringLiteral("0")));
  SetConfigurationValue(
      kServerIpKey,
      scalar_text(object.value(QStringLiteral("server_ip")),
                  QStringLiteral("0.0.0.0")));
  SetConfigurationValue(kDeviceIpKey,
                        scalar_text(device_ip_value,
                                    QStringLiteral("0.0.0.0")));
  SetConfigurationValue(
      kMacAddressKey,
      scalar_text(object.value(QStringLiteral("mac_address")),
                  QStringLiteral("00:00:00:00:00:00")));
  SetConfigurationValue(kNameKey, scalar_text(name_value, QString()));
  SetConfigurationValue(kHeartbeatIntervalKey,
                        scalar_text(heartbeat_value,
                                    QStringLiteral("0")));
  for (int index = 0; index < 4; ++index) {
    SetConfigurationValue(kThresholdKeys[index], threshold_texts[index]);
  }

  quint32 periphery_bitmask = 0;
  const QJsonValue bitmask_value =
      object.value(QStringLiteral("periphery_bitmask"));
  if (!bitmask_value.isUndefined()) {
    QString bitmask_error;
    if (!ParseUInt32(scalar_text(bitmask_value, QStringLiteral("0")),
                     &periphery_bitmask, &bitmask_error,
                     QStringLiteral("periphery_bitmask"))) {
      if (error != nullptr) {
        *error = bitmask_error;
      }
      return false;
    }
  } else {
    const QJsonValue sensors_value = object.value(QStringLiteral("sensors"));
    if (sensors_value.isObject()) {
      const QJsonObject sensors = sensors_value.toObject();
      if (sensors.value(QStringLiteral("imu")).toBool(false)) {
        periphery_bitmask |= kSensorImuBit;
      }
      if (sensors.value(QStringLiteral("temperature_humidity"))
              .toBool(false)) {
        periphery_bitmask |= kSensorTemperatureHumidityBit;
      }
      if (sensors.value(QStringLiteral("glonass")).toBool(false)) {
        periphery_bitmask |= kSensorGlonassBit;
      }
    }
  }

  if ((periphery_bitmask & ~kKnownPeripheryMask) != 0u) {
    if (error != nullptr) {
      *error = QStringLiteral(
          "periphery_bitmask содержит неподдерживаемые биты. "
          "В текущей версии разрешены только биты 0, 1 и 2.");
    }
    return false;
  }

  m_ui->checkBox_3->setChecked((periphery_bitmask & kSensorImuBit) != 0u);
  m_ui->checkBox_2->setChecked(
      (periphery_bitmask & kSensorTemperatureHumidityBit) != 0u);
  m_ui->checkBox->setChecked((periphery_bitmask & kSensorGlonassBit) != 0u);
  UpdatePeripheryBitmaskDisplay();

  QByteArray packet;
  return BuildConfigurationPacket(&packet, error);
}

bool MainWindow::ParseIpAddress(const QString &text, quint32 *value,
                                QString *error) {
  if (value == nullptr) {
    if (error != nullptr) {
      *error = QStringLiteral("Внутренняя ошибка разбора IP-адреса.");
    }
    return false;
  }

  if (text.trimmed().isEmpty()) {
    *value = 0;
    return true;
  }

  const QStringList parts = text.trimmed().split('.');
  if (parts.size() != 4) {
    if (error != nullptr) {
      *error = QStringLiteral(
          "IP-адрес должен содержать четыре числа через точку.");
    }
    return false;
  }

  quint32 result = 0;
  for (const QString &part : parts) {
    bool ok = false;
    const uint octet = part.toUInt(&ok, 10);
    if (!ok || octet > 255u || part.trimmed().isEmpty()) {
      if (error != nullptr) {
        *error = QStringLiteral(
            "Каждый октет IP-адреса должен быть от 0 до 255.");
      }
      return false;
    }
    result = (result << 8) | static_cast<quint32>(octet);
  }

  // 192.168.1.10 -> uint32_t 0xC0A8010A. В little-endian образе
  // структуры по UART передаются байты 0A 01 A8 C0.
  *value = result;
  return true;
}

bool MainWindow::ParseMacAddress(const QString &text, QByteArray *bytes,
                                 QString *error) {
  bytes->clear();
  if (text.trimmed().isEmpty()) {
    bytes->fill('\0', 6);
    return true;
  }

  QString compact = text.trimmed();
  if (compact.contains(
          QRegularExpression(QStringLiteral("[^0-9A-Fa-f:\\-\\s]")))) {
    *error = QStringLiteral("MAC-адрес содержит недопустимые символы.");
    return false;
  }
  compact.remove(QRegularExpression(QStringLiteral("[:\\-\\s]")));
  if (compact.size() != 12) {
    *error = QStringLiteral(
        "MAC-адрес должен содержать ровно 6 hex-байтов.");
    return false;
  }

  *bytes = QByteArray::fromHex(compact.toLatin1());
  if (bytes->size() != 6) {
    *error = QStringLiteral("Не удалось разобрать MAC-адрес.");
    bytes->clear();
    return false;
  }
  return true;
}

bool MainWindow::ParseUInt32(const QString &text, quint32 *value,
                               QString *error, const QString &field_name) {
  if (value == nullptr) {
    if (error != nullptr) {
      *error = QStringLiteral("Внутренняя ошибка разбора uint32.");
    }
    return false;
  }

  const QString trimmed = text.trimmed();
  if (trimmed.isEmpty()) {
    *value = 0;
    return true;
  }

  if (!QRegularExpression(QStringLiteral("^\\d+$"))
           .match(trimmed)
           .hasMatch()) {
    if (error != nullptr) {
      *error = field_name +
               QStringLiteral(" должен быть целым числом от 0 до "
                              "4294967295.");
    }
    return false;
  }

  bool ok = false;
  const qulonglong number = trimmed.toULongLong(&ok, 10);
  if (!ok || number > std::numeric_limits<quint32>::max()) {
    if (error != nullptr) {
      *error = field_name +
               QStringLiteral(" должен быть целым числом от 0 до "
                              "4294967295.");
    }
    return false;
  }

  *value = static_cast<quint32>(number);
  return true;
}

QByteArray MainWindow::EncodeFixedUtf8(const QString &text, int byte_count) {
  QByteArray encoded;
  for (qsizetype index = 0; index < text.size();) {
    qsizetype character_count = 1;
    if (text.at(index).isHighSurrogate() && index + 1 < text.size() &&
        text.at(index + 1).isLowSurrogate()) {
      character_count = 2;
    }

    const QByteArray character = text.mid(index, character_count).toUtf8();
    if (encoded.size() + character.size() > byte_count) {
      break;
    }
    encoded.append(character);
    index += character_count;
  }

  while (encoded.size() < byte_count) {
    encoded.append('\0');
  }
  return encoded;
}


bool MainWindow::BuildConfigurationPacket(QByteArray *packet,
                                          QString *error) const {
  quint32 type = 0;
  if (!ParseUInt32(ConfigurationValue(kTypeKey), &type, error,
                   QStringLiteral("type"))) {
    return false;
  }

  quint32 server_ip = 0;
  QString parse_error;
  if (!ParseIpAddress(ConfigurationValue(kServerIpKey), &server_ip,
                      &parse_error)) {
    if (error != nullptr) {
      *error = QStringLiteral("server_ip: ") + parse_error;
    }
    return false;
  }

  quint32 device_ip = 0;
  if (!ParseIpAddress(ConfigurationValue(kDeviceIpKey), &device_ip,
                      &parse_error)) {
    if (error != nullptr) {
      *error = QStringLiteral("device_ip: ") + parse_error;
    }
    return false;
  }

  QByteArray mac_address;
  if (!ParseMacAddress(ConfigurationValue(kMacAddressKey), &mac_address,
                       &parse_error)) {
    if (error != nullptr) {
      *error = QStringLiteral("mac_address: ") + parse_error;
    }
    return false;
  }

  quint32 heartbeat_interval = 0;
  if (!ParseUInt32(ConfigurationValue(kHeartbeatIntervalKey),
                   &heartbeat_interval, error,
                   QStringLiteral("heartbeat_interval"))) {
    return false;
  }

  std::array<quint32, 4> thresholds{};
  const std::array<QString, 4> threshold_captions = {
      QStringLiteral("min_temp"), QStringLiteral("max_temp"),
      QStringLiteral("min_hum"), QStringLiteral("max_hum")};
  for (int index = 0; index < 4; ++index) {
    if (!ParseUInt32(ConfigurationValue(kThresholdKeys[index]),
                     &thresholds[index], error,
                     threshold_captions[index])) {
      return false;
    }
  }

  packet->clear();
  packet->reserve(kConfigurationPacketSize);
  AppendUInt32LittleEndian(packet, kConfigMagic);
  AppendUInt32LittleEndian(packet, type);
  AppendUInt32LittleEndian(packet, server_ip);
  AppendUInt32LittleEndian(packet, device_ip);
  packet->append(mac_address);
  packet->append(QByteArray(kMacPaddingBytes, '\0'));
  AppendUInt32LittleEndian(packet, CurrentPeripheryBitmask());
  packet->append(EncodeFixedUtf8(ConfigurationValue(kNameKey), 32));
  AppendUInt32LittleEndian(packet, heartbeat_interval);
  for (quint32 threshold : thresholds) {
    AppendUInt32LittleEndian(packet, threshold);
  }

  if (packet->size() != kConfigurationPacketSize) {
    if (error != nullptr) {
      *error = QStringLiteral(
                   "Некорректный размер Config_Fields_t: получено %1, "
                   "ожидалось %2.")
                   .arg(packet->size())
                   .arg(kConfigurationPacketSize);
    }
    packet->clear();
    return false;
  }
  return true;
}

void MainWindow::SaveConfigurationClicked() {
  QByteArray validation_packet;
  QString error;
  if (!BuildConfigurationPacket(&validation_packet, &error)) {
    statusBar()->showMessage(QStringLiteral("Конфигурация не сохранена: ") +
                             error);
    return;
  }

  QString file_name = QFileDialog::getSaveFileName(
      this, QStringLiteral("Сохранить конфигурацию"),
      QStringLiteral("stm32_configuration.json"),
      QStringLiteral("JSON (*.json);;Все файлы (*)"));
  if (file_name.isEmpty()) {
    return;
  }
  if (QFileInfo(file_name).suffix().isEmpty()) {
    file_name += QStringLiteral(".json");
  }

  QFile file(file_name);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    statusBar()->showMessage(QStringLiteral("Ошибка сохранения JSON: ") +
                             file.errorString());
    return;
  }

  const QJsonDocument document(ConfigurationToJson());
  if (file.write(document.toJson(QJsonDocument::Indented)) < 0) {
    statusBar()->showMessage(QStringLiteral("Ошибка записи JSON: ") +
                             file.errorString());
    return;
  }
  file.close();
  statusBar()->showMessage(QStringLiteral("Конфигурация сохранена: ") +
                           QFileInfo(file_name).fileName());
}

void MainWindow::LoadConfigurationClicked() {
  const QString file_name = QFileDialog::getOpenFileName(
      this, QStringLiteral("Загрузить конфигурацию"), QString(),
      QStringLiteral("JSON (*.json);;Все файлы (*)"));
  if (file_name.isEmpty()) {
    return;
  }

  QFile file(file_name);
  if (!file.open(QIODevice::ReadOnly)) {
    statusBar()->showMessage(QStringLiteral("Ошибка открытия JSON: ") +
                             file.errorString());
    return;
  }

  QJsonParseError parse_error;
  const QJsonDocument document =
      QJsonDocument::fromJson(file.readAll(), &parse_error);
  if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
    statusBar()->showMessage(
        QStringLiteral("Некорректный JSON: ") + parse_error.errorString());
    return;
  }

  QString error;
  if (!ApplyConfigurationJson(document.object(), &error)) {
    statusBar()->showMessage(QStringLiteral("JSON загружен, но данные неверны: ") +
                             error);
    return;
  }

  statusBar()->showMessage(QStringLiteral("Конфигурация загружена: ") +
                           QFileInfo(file_name).fileName());
}

void MainWindow::FillConfigurationWithZeroesClicked() {
  auto fill_if_empty = [this](const QString &key, const QString &zero_value) {
    if (ConfigurationValue(key).isEmpty()) {
      SetConfigurationValue(key, zero_value);
    }
  };

  fill_if_empty(kTypeKey, QStringLiteral("0"));
  fill_if_empty(kServerIpKey, QStringLiteral("0.0.0.0"));
  fill_if_empty(kDeviceIpKey, QStringLiteral("0.0.0.0"));
  fill_if_empty(kMacAddressKey, QStringLiteral("00:00:00:00:00:00"));
  fill_if_empty(kNameKey, QStringLiteral("0"));
  fill_if_empty(kHeartbeatIntervalKey, QStringLiteral("0"));
  for (const QString &threshold_key : kThresholdKeys) {
    fill_if_empty(threshold_key, QStringLiteral("0"));
  }

  // magic фиксирован, выбранные датчики не сбрасываются.
  UpdatePeripheryBitmaskDisplay();
  statusBar()->showMessage(
      QStringLiteral("Пустые поля Config_Fields_t заполнены нулями."));
}

void MainWindow::SendConfigurationClicked() {
  if (!m_serial->isOpen()) {
    statusBar()->showMessage(
        QStringLiteral("Сначала подключитесь к STM32 кнопкой «Подключиться»."));
    return;
  }

  QByteArray packet;
  QString error;
  if (!BuildConfigurationPacket(&packet, &error)) {
    statusBar()->showMessage(QStringLiteral("Ошибка конфигурации: ") + error);
    return;
  }

  const qint64 written = m_serial->write(packet);
  if (written == packet.size()) {
    AppendStmResponse(
        QStringLiteral("[PC] > CONFIG (%1 байт): %2")
            .arg(packet.size())
            .arg(QString::fromLatin1(packet.toHex(' ').toUpper())));
    statusBar()->showMessage(
        QStringLiteral("Конфигурация отправлена: %1 байт.")
            .arg(packet.size()));
    return;
  }

  statusBar()->showMessage(QStringLiteral("Ошибка отправки конфигурации: ") +
                           m_serial->errorString());
}

bool MainWindow::IsLogging() const {
  return m_log_file.isOpen();
}
