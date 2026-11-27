#pragma once

#include <QObject>
#include <QDBusPendingCall>
#include <QSettings>

class SettingsDialog;

class SettingsService : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mxlinux.UpdateNotifierSettings")

public:
    explicit SettingsService(SettingsDialog* dialog = nullptr);
    void initializeSystemMonitor();
    QDBusPendingCall applyMonitorSetting(const QString& key, const QString& value);

public Q_SLOTS:
    QString Get(const QString& key);
    void Set(const QString& key, const QString& value);

Q_SIGNALS:
    void settingsChanged(const QString& key, const QString& value);

private:
    void storeSetting(const QString& key, const QString& value);
    QSettings* settings;
};
