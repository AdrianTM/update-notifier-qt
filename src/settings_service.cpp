#include "settings_service.h"
#include "common.h"
#include "settings_dialog.h"
#include <QDBusInterface>
#include <QDBusConnection>
#include <QDBusReply>

SettingsService::SettingsService(SettingsDialog *dialog)
    : QObject(dialog), settings(new QSettings(APP_ORG, APP_NAME, this)) {
  // Note: This service works even if not registered on D-Bus, because Set()
  // directly calls the SystemMonitor via QDBusInterface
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
  applySetting(key, value);
}

QString SettingsService::applySetting(const QString &key, const QString &value) {
  QString error;
  settings->setValue(key, value);
  settings->sync();

  // For AUR settings, also notify the system monitor directly via D-Bus
  if (key == QStringLiteral("Settings/aur_enabled") || key == QStringLiteral("Settings/aur_helper") ||
      key == QStringLiteral("Settings/check_interval")) {
    QDBusInterface systemMonitor(SYSTEM_DBUS_SERVICE,
                                 SYSTEM_DBUS_PATH,
                                 SYSTEM_DBUS_INTERFACE,
                                 QDBusConnection::systemBus());
    if (systemMonitor.isValid()) {
      if (key == QStringLiteral("Settings/check_interval")) {
        bool ok = false;
        int seconds = value.toInt(&ok);
        if (ok) {
          error = systemMonitor.call(QStringLiteral("SetCheckInterval"), seconds).errorMessage();
        }
      } else {
        error = systemMonitor.call(QStringLiteral("UpdateAurSetting"), key, value).errorMessage();
      }
    } else {
      error = systemMonitor.lastError().message();
    }
  }

  emit settingsChanged(key, value);
  return error;
}
