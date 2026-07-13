#ifndef MAINWINDOW_H_
#define MAINWINDOW_H_

#include <QByteArray>
#include <QFile>
#include <QJsonObject>
#include <QMainWindow>
#include <QMap>
#include <QString>
#include <QtSerialPort/QSerialPort>
#include <QtSerialPort/QSerialPortInfo>

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class QStandardItem;
class QStandardItemModel;

// Данные, которые приходят из STM32 в строке вида key=value
struct SensorData {
  int mode = 0;
  int mpu = 0;
  int target = 0;
  double tr = 0.0;
  int dir = 0;
  double speed_dps = 0.0;

  int ax = 0;
  int ay = 0;
  int az = 0;

  int gx = 0;
  int gy = 0;
  int gz = 0;

  int tx = 0;
  int ty = 0;
  int tz = 0;

  int ex = 0;
  int ey = 0;
  int ez = 0;

  int sx = 0;
  int sy = 0;
};

class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  explicit MainWindow(QWidget *parent = nullptr);
  ~MainWindow() override;

 private slots:
  /// Обрабатывает кнопку "Подключиться / Отключиться"
  void ConnectButtonClicked();

  /// Забирает данные из UART и разбивает их на отдельные строки
  void ReadSerialData();

  void StartLogClicked();
  void StopLogClicked();
  void ViewLogClicked();

  /// Отправляет ручную команду из поля ввода на STM
  void SendCommandClicked();

  /// Отправляет команду изменения частоты вывода данных
  void SendFeedbackSpeedClicked();

  void LogCheckBoxToggled(bool checked);
  void ClearResponseClicked();
  void RefreshPortsClicked();

  /// Работа с конфигурацией STM32.
  void SaveConfigurationClicked();
  void LoadConfigurationClicked();
  void FillConfigurationWithZeroesClicked();
  void SendConfigurationClicked();

 private:
  Ui::MainWindow *m_ui;
  QSerialPort *m_serial;
  QByteArray m_received_data;
  QFile m_log_file;
  bool IsLogging() const;
  QString m_current_log_file_name;
  bool m_waiting_for_status_response;

  QStandardItemModel *m_config_model;
  QMap<QString, QStandardItem *> m_config_items;

  /// Обновляет список COM-портов. Подключение при этом не выполняется
  void RefreshPorts();

  /// Открывает выбранный COM-порт с фиксированной скоростью 115200
  bool ConnectToSelectedPort();

  /// Закрывает COM-порт и останавливает логирование, если оно включено
  void DisconnectFromPort();

  /// Разбирает строку телеметрии STM32 и передаёт значения на форму
  void ParseAndDisplay(const QString &line);

  /// Добавляет строку в окно ответов от STM32.
  void AppendStmResponse(const QString &line);

  /// Переносит распарсенные значения в поля интерфейса
  void UpdateUi(const SensorData &data);

  QString GetCurrentTimestamp() const;

  /// Включает и выключает кнопки в зависимости от состояния подключения
  void UpdateButtonsState();

  /// Превращает строку вида "key=value key=value"
  QMap<QString, QString> ParseKeyValueLine(const QString &line) const;

  /// Создаёт редактируемую древовидную модель вкладки конфигурации.
  void InitializeConfigurationTree();
  void AddConfigurationField(QStandardItem *group, const QString &caption,
                             const QString &key, const QString &tool_tip);
  void AddConfigurationReadOnlyField(QStandardItem *group,
                                     const QString &caption,
                                     const QString &key,
                                     const QString &value,
                                     const QString &tool_tip);
  QString ConfigurationValue(const QString &key) const;
  void SetConfigurationValue(const QString &key, const QString &value);
  quint32 CurrentPeripheryBitmask() const;
  void UpdatePeripheryBitmaskDisplay();

  QJsonObject ConfigurationToJson() const;
  bool ApplyConfigurationJson(const QJsonObject &object, QString *error);
  bool BuildConfigurationPacket(QByteArray *packet, QString *error) const;

  static bool ParseIpAddress(const QString &text, quint32 *value,
                             QString *error);
  static bool ParseMacAddress(const QString &text, QByteArray *bytes,
                              QString *error);
  static bool ParseUInt32(const QString &text, quint32 *value,
                          QString *error, const QString &field_name);
  static QByteArray EncodeFixedUtf8(const QString &text, int byte_count);

  static int IntValue(const QMap<QString, QString> &values, const QString &key);
  static double DoubleValue(const QMap<QString, QString> &values,
                            const QString &key);
  static QString ShortPortName(const QString &port_name);
};

#endif  // MAINWINDOW_H_
