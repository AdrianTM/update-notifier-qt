#include "settings_service.h"
#include "common.h"
#include "settings_dialog.h"
#include <QDBusMessage>
#include <QDBusConnection>
#include <QDBusError>

SettingsService::SettingsService(SettingsDialog *dialog)
    : QObject(dialog), settings(new QSettings(APP_ORG, APP_NAME, this)) {
  // Note: This service works even if not registered on D-Bus, because Set()
  // directly calls the SystemMonitor via the system bus
}

void SettingsService::initializeSystemMonitor() {
  const QString intervalKey = QStringLiteral("Settings/check_interval");
  if (settings->contains(intervalKey)) {
    auto request = QDBusMessage::createMethodCall(SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH,
        SYSTEM_DBUS_INTERFACE, QStringLiteral("SetCheckInterval"));
    request << settings->value(intervalKey).toInt();
    QDBusConnection::systemBus().call(request, QDBus::NoBlock);
  }
  // Read current AUR settings and sync them to the system monitor
  bool aurEnabled = settings->value(QStringLiteral("Settings/aur_enabled"), false).toBool();
  QString aurHelper = settings->value(QStringLiteral("Settings/aur_helper"), QStringLiteral("")).toString();

  auto sendAurSetting = [](const QString &key, const QString &value) {
    auto request = QDBusMessage::createMethodCall(SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH,
        SYSTEM_DBUS_INTERFACE, QStringLiteral("UpdateAurSetting"));
    request << key << value;
    QDBusConnection::systemBus().call(request, QDBus::NoBlock);
  };
  sendAurSetting(QStringLiteral("Settings/aur_enabled"),
                 aurEnabled ? QStringLiteral("true") : QStringLiteral("false"));
  sendAurSetting(QStringLiteral("Settings/aur_helper"), aurHelper);
}

QString SettingsService::Get(const QString &key) {
  return settings->value(key, QStringLiteral("")).toString();
}

void SettingsService::Set(const QString &key, const QString &value) {
  if (key == QStringLiteral("Settings/check_interval") || key == QStringLiteral("Settings/aur_enabled") ||
      key == QStringLiteral("Settings/aur_helper")) {
    // Preserve the session D-Bus method's completion semantics for existing clients.
    applyMonitorSetting(key, value).waitForFinished();
  } else {
    storeSetting(key, value);
  }
}

void SettingsService::storeSetting(const QString &key, const QString &value) {
  settings->setValue(key, value);
  settings->sync();
  emit settingsChanged(key, value);
}

QDBusPendingCall SettingsService::applyMonitorSetting(const QString &key, const QString &value) {
  storeSetting(key, value);
  const bool interval = key == QStringLiteral("Settings/check_interval");
  auto request = QDBusMessage::createMethodCall(SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH,
      SYSTEM_DBUS_INTERFACE, interval ? QStringLiteral("SetCheckInterval") : QStringLiteral("UpdateAurSetting"));
  if (interval) {
    bool ok;
    const int seconds = value.toInt(&ok);
    if (!ok) {
      return QDBusPendingCall::fromError(QDBusError(QDBusError::InvalidArgs, QStringLiteral("Invalid check interval.")));
    }
    request << seconds;
  } else {
    request << key << value;
  }
  return QDBusConnection::systemBus().asyncCall(request, 180000);
}
