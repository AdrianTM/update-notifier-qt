#pragma once

#include "version.h"

#include <array>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QSettings>
#include <QStandardPaths>
#include <QStringList>
#include <QStringView>
#include <QVariant>
#include <unistd.h>

const QString APP_ORG = QStringLiteral("MX-Linux");
const QString APP_NAME = QStringLiteral("update-notifier-qt");
const QString APP_VERSION = QStringLiteral(APP_VERSION_STR);
const QString ENV_ROOT = QStringLiteral("UPDATE_NOTIFIER_QT_PATH");
const QString STATE_DIR_PATH = QStringLiteral("/var/lib/update-notifier-qt");
const QString STATE_FILE_PATH = STATE_DIR_PATH + QStringLiteral("/state.json");
const QString DEFAULT_DATA_ROOT_PATH =
    QStringLiteral("/usr/share/update-notifier-qt");

constexpr int MAX_CHECK_INTERVAL = 30 * 24 * 60 * 60;
const int DEFAULT_CHECK_INTERVAL = 60 * 60; // 60 minutes

// D-Bus service constants (shared across all three executables)
inline const QString SYSTEM_DBUS_SERVICE = QStringLiteral("org.mxlinux.UpdateNotifierSystemMonitor");
inline const QString SYSTEM_DBUS_PATH = QStringLiteral("/org/mxlinux/UpdateNotifierSystemMonitor");
inline const QString SYSTEM_DBUS_INTERFACE = QStringLiteral("org.mxlinux.UpdateNotifierSystemMonitor");

inline constexpr std::array<QLatin1StringView, 8> ICON_THEMES = {
    QLatin1StringView("wireframe-dark"), QLatin1StringView("wireframe-light"),
    QLatin1StringView("black-red"),      QLatin1StringView("green-black"),
    QLatin1StringView("modern"),         QLatin1StringView("modern-light"),
    QLatin1StringView("pulse"),          QLatin1StringView("pulse-light")};
inline constexpr std::array<QLatin1StringView, 2> UPGRADE_MODES = {
    QLatin1StringView("standard"),
    QLatin1StringView("include AUR updates")};

QString checkErrorText(const QJsonObject &state);
QJsonObject defaultState();
QJsonObject readState(const QString &path = STATE_FILE_PATH,
                      bool requireChecksum = true);
QSettings &settings();
QString envRoot();
QString iconPath(const QString &theme, const QString &name);
bool isKnownIconTheme(QStringView theme);
QString stateChecksum(const QJsonObject &state);
QString getDesktopFileName(const QString &executable);
QVariant readSetting(const QString &key,
                     const QVariant &defaultValue = QVariant());
bool readBoolSetting(const QString &key, bool defaultValue);
bool ensureNotRoot();
void writeSetting(const QString &key, const QVariant &value);
bool writeState(const QJsonObject &state,
                const QString &path = STATE_FILE_PATH);
QString detectAurHelper();
// Fixed allowlist of AUR helpers the root daemon is permitted to execute.
QStringList knownAurHelpers();
// True only if helper is a bare allowlisted helper name (no path/separators).
bool isAllowedAurHelper(const QString &helper);
