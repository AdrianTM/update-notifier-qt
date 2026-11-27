#pragma once

#include <optional>
#include <QObject>
#include <QTimer>
#include <QDeadlineTimer>
#include <QJsonObject>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusServiceWatcher>
#include <QProcess>
#include <QMutex>
#include <QMutexLocker>
#include <QAtomicInteger>
#include <QStringList>

class SystemMonitor : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mxlinux.UpdateNotifierSystemMonitor")

public:
    explicit SystemMonitor(bool requireChecksum = true);

public Q_SLOTS:
    QString GetState();
    QString GetStateSummary();
    void Refresh();
    void DelayRefresh(int seconds);
    void SetCheckInterval(int seconds);
    void SetRefreshPaused(bool paused);
    void UpdateAurSetting(const QString& key, const QString& value);

Q_SIGNALS:
    void refreshFailed(const QString& reason);
    void stateChanged(const QString& state);
    void summaryChanged(const QString& summary);

private Q_SLOTS:
    void refresh();

private:
    void refresh(bool manual);
    void scheduleRefreshRetry(bool manual);
    bool syncPacmanDb(const QString &liveDb);
    QJsonObject buildState(const QStringList& repoLines, const QStringList& aurLines, bool aurEnabled, const QString& aurHelper);
    std::optional<QStringList> runPacmanQuery();
    std::optional<QStringList> runAurQuery(QString& aurHelper);

    QJsonObject readMonitorState() const;
    bool requireChecksum;
    QString cachedStateJson; // Cache serialized JSON to avoid repeated serialization
    qint64 lastStateChange;  // Track when state was last modified
    QString cachedSummaryJson; // Cache summary JSON to avoid repeated serialization
    qint64 lastSummaryChange;  // Track when summary was last modified
    QTimer* checkTimer;
    int checkInterval;
    bool initialCheckPending = true;
    QDBusServiceWatcher pauseOwners;
    QDeadlineTimer lastCheckStarted = QDeadlineTimer::current();
    QDeadlineTimer checkDeadline;
    void scheduleCheck(int seconds);
    void armCheckTimer();
    QAtomicInteger<bool> refreshRetryScheduled;
    QAtomicInteger<bool> refreshRetryManual;
    QMutex stateMutex;
};
