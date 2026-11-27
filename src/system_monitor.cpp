#include "system_monitor.h"
#include "common.h"
#include <QDebug>
#include <QJsonArray>
#include <QDateTime>
#include <QStringTokenizer>
#include <QStringView>
#include <QStandardPaths>

namespace {
const QString checkDbPath = STATE_DIR_PATH + QStringLiteral("/check-db");
}

SystemMonitor::SystemMonitor(bool requireChecksum)
    : QObject()
    , requireChecksum(requireChecksum)
    , cachedStateJson()
    , lastStateChange(0)
    , cachedSummaryJson()
    , lastSummaryChange(0)
    , checkTimer(new QTimer(this))
    , checkInterval(readSetting(QStringLiteral("Settings/check_interval"), DEFAULT_CHECK_INTERVAL).toInt())
    , refreshRetryScheduled(false)
    , refreshRetryManual(false)
{
    // Ensure state file exists on startup
    {
        QMutexLocker locker(&stateMutex);
        QJsonObject state = readState();
        // If state file doesn't exist or is invalid, write a default one
        // This ensures we have a valid state file for the tray app to update
        if (state[QStringLiteral("checked_at")].toVariant().toLongLong() == 0) {
            writeState(state);
        }
    }
    
    connect(checkTimer, &QTimer::timeout, this, qOverload<>(&SystemMonitor::refresh));
    checkTimer->start(checkInterval * 1000);
}

QString SystemMonitor::GetState() {
    // Return cached JSON if still valid
    qint64 currentTime = QDateTime::currentSecsSinceEpoch();
    if (!cachedStateJson.isEmpty() && (currentTime - lastStateChange) < 5) { // Cache for 5 seconds
        return cachedStateJson;
    }

    // Read fresh state from file and cache it
    QJsonObject state = readState();
    QJsonDocument doc(state);
    cachedStateJson = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    lastStateChange = currentTime;

    return cachedStateJson;
}

QString SystemMonitor::GetStateSummary() {
    // Return cached summary if still valid
    qint64 currentTime = QDateTime::currentSecsSinceEpoch();
    if (!cachedSummaryJson.isEmpty() && (currentTime - lastSummaryChange) < 5) {
        return cachedSummaryJson;
    }

    QJsonObject state = readState();
    QJsonObject summary;
    summary[QStringLiteral("counts")] = state[QStringLiteral("counts")];
    summary[QStringLiteral("status")] = state[QStringLiteral("status")];
    summary[QStringLiteral("checked_at")] = state[QStringLiteral("checked_at")];

    QJsonDocument doc(summary);
    cachedSummaryJson = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    lastSummaryChange = currentTime;

    return cachedSummaryJson;
}

void SystemMonitor::Refresh() {
    refresh(true);
}

void SystemMonitor::DelayRefresh(int seconds) {
    int delaySeconds = qMax(5, seconds);
    checkTimer->start(delaySeconds * 1000);
    refreshDelayed = true;
}

void SystemMonitor::SetCheckInterval(int seconds) {
    checkInterval = qMax(60, seconds);
    checkTimer->start(checkInterval * 1000);
    refreshDelayed = false;
}

void SystemMonitor::SetRefreshPaused(bool paused) {
    refreshPaused = paused;
}

void SystemMonitor::UpdateAurSetting(const QString& key, const QString& value) {
    // Read current state, update it, and write back
    QMutexLocker locker(&stateMutex);

    QJsonObject state = readState();

    if (key == QStringLiteral("Settings/aur_enabled")) {
        state[QStringLiteral("aur_enabled")] = (value == QStringLiteral("true"));
    } else if (key == QStringLiteral("Settings/aur_helper")) {
        // SECURITY: this value is later executed by the root daemon. Only
        // accept an allowlisted helper name; an empty value means "auto-detect".
        // Reject (and ignore) anything else so a caller cannot make the daemon
        // run an arbitrary binary as root.
        if (value.isEmpty() || isAllowedAurHelper(value)) {
            state[QStringLiteral("aur_helper")] = value;
        } else {
            qWarning() << "Rejecting non-allowlisted AUR helper:" << value;
            return;
        }
    }

    // Write the updated state to file
    writeState(state);

    // Invalidate cache since state changed
    cachedStateJson.clear();
    lastStateChange = 0;
    cachedSummaryJson.clear();
    lastSummaryChange = 0;
}

void SystemMonitor::refresh() {
    refresh(false);
}

void SystemMonitor::refresh(bool manual) {
    if (refreshPaused && !manual) {
        return;
    }
    if (isPacmanLocked()) {
        scheduleRefreshRetry(manual);
        return;
    }
    refreshRetryScheduled.storeRelease(false);
    QStringList repoLines = syncPacmanDb() ? runPacmanQuery() : QStringList();
    QStringList aurLines;

    // Read AUR settings from state file (protected by mutex) - read once and cache
    bool aurEnabled;
    QJsonValue aurEnabledValue;
    QJsonValue aurHelperValue;
    {
        QMutexLocker locker(&stateMutex);
        QJsonObject currentState = readState();
        aurEnabledValue = currentState[QStringLiteral("aur_enabled")];
        aurHelperValue = currentState[QStringLiteral("aur_helper")];
        aurEnabled = aurEnabledValue.toBool(false);
    }

    QString aurHelper = aurHelperValue.toString();
    if (aurEnabled) {
        aurLines = runAurQuery(aurHelper);
        // If helper was auto-detected, save it back to state
        if (aurHelper != aurHelperValue.toString()) {
            QMutexLocker locker(&stateMutex);
            QJsonObject currentState = readState();
            currentState[QStringLiteral("aur_helper")] = aurHelper;
            writeState(currentState);
            cachedStateJson.clear();
            lastStateChange = 0;
            cachedSummaryJson.clear();
            lastSummaryChange = 0;
        }
    }

    QJsonObject newState = buildState(repoLines, aurLines, aurEnabled, aurHelper);

    //  Write the new state (AUR settings already included from buildState)
    {
        QMutexLocker locker(&stateMutex);
        writeState(newState);

        // Invalidate cache since state changed
        cachedStateJson.clear();
        lastStateChange = 0;
        cachedSummaryJson.clear();
        lastSummaryChange = 0;
    }

    QJsonDocument doc(newState);
    emit stateChanged(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)));

    QJsonObject summary;
    summary[QStringLiteral("counts")] = newState[QStringLiteral("counts")];
    summary[QStringLiteral("status")] = newState[QStringLiteral("status")];
    summary[QStringLiteral("checked_at")] = newState[QStringLiteral("checked_at")];
    QJsonDocument summaryDoc(summary);
    cachedSummaryJson = QString::fromUtf8(summaryDoc.toJson(QJsonDocument::Compact));
    lastSummaryChange = QDateTime::currentSecsSinceEpoch();
    emit summaryChanged(cachedSummaryJson);

    if (refreshDelayed) {
        checkTimer->start(checkInterval * 1000);
        refreshDelayed = false;
    }
}

void SystemMonitor::scheduleRefreshRetry(bool manual) {
    if (manual) {
        refreshRetryManual.storeRelease(true);
    }
    if (refreshRetryScheduled.testAndSetRelease(false, true)) {
        QTimer::singleShot(5000, this, [this]() {
            const bool retryManual = refreshRetryManual.fetchAndStoreOrdered(false);
            refreshRetryScheduled.storeRelease(false);
            refresh(retryManual);
        });
    }
}

bool SystemMonitor::isPacmanLocked() const {
    return QFile::exists(QStringLiteral("/var/lib/pacman/db.lck"));
}

bool SystemMonitor::syncPacmanDb() {
    QProcess config;
    config.start(QStringLiteral("pacman-conf"), {QStringLiteral("DBPath")});
    if (!config.waitForFinished(5000) || config.exitStatus() != QProcess::NormalExit || config.exitCode() != 0) {
        qWarning() << "Unable to determine the pacman database path";
        return false;
    }
    const QString liveDb = QString::fromUtf8(config.readAllStandardOutput()).trimmed();
    const QString local = QDir(liveDb).filePath(QStringLiteral("local"));
    const QString link = QDir(checkDbPath).filePath(QStringLiteral("local"));
    if (!QDir::isAbsolutePath(liveDb) || !QFileInfo(local).isDir() || !QDir().mkpath(checkDbPath)) {
        return false;
    }
    if (QFileInfo(link).symLinkTarget() != local) {
        if (QFileInfo(link).isSymLink() && !QFile::remove(link)) {
            return false;
        }
        if (!QFile::link(local, link)) {
            return false;
        }
    }

    QProcess process;
    process.start(QStringLiteral("pacman"), {QStringLiteral("--dbpath"), checkDbPath, QStringLiteral("--logfile"), QStringLiteral("/dev/null"), QStringLiteral("-Sy")});

    if (!process.waitForStarted(5000)) {
        qWarning() << "Failed to start pacman -Sy:" << process.errorString();
        return false;
    }

    if (!process.waitForFinished(60000)) { // 60 second timeout
        if (process.error() == QProcess::Timedout) {
            qWarning() << "pacman -Sy timed out after 60 seconds";
        } else {
            qWarning() << "pacman -Sy process error:" << process.errorString();
        }
        process.kill();
        return false;
    }

    if (process.exitCode() != 0) {
        qWarning() << "pacman -Sy exited with code:" << process.exitCode();
        return false;
    }

    qWarning() << "pacman -Sy completed successfully";
    return true;
}

QStringList SystemMonitor::runPacmanQuery() {
    qWarning() << "Starting pacman query: pacman -Qu";
    QProcess process;
    process.start(QStringLiteral("pacman"), {QStringLiteral("--dbpath"), checkDbPath, QStringLiteral("-Qu")});

    if (!process.waitForStarted(5000)) {
        qWarning() << "Failed to start pacman process:" << process.errorString();
        return QStringList();
    }

    if (!process.waitForFinished(30000)) { // 30 second timeout
        if (process.error() == QProcess::Timedout) {
            qWarning() << "pacman -Qu timed out after 30 seconds";
        } else {
            qWarning() << "pacman process error:" << process.errorString();
        }
        process.kill();
        return QStringList();
    }

    int exitCode = process.exitCode();
    if (exitCode != 0 && exitCode != 1) {
        qWarning() << "pacman -Qu exited with code:" << exitCode;
        return QStringList();
    }

    QString output = QString::fromUtf8(process.readAllStandardOutput());
    qWarning() << "pacman -Qu output:" << output;
    QStringList lines;
    lines.reserve(output.count(QLatin1Char('\n')) + 1);
    for (QStringView lineView : QStringTokenizer{output, u'\n', Qt::SkipEmptyParts}) {
        lineView = lineView.trimmed();
        if (!lineView.isEmpty()) {
            lines.append(lineView.toString());
        }
    }
    qWarning() << "pacman -Qu parsed" << lines.size() << "lines";
    return lines;
}

QStringList SystemMonitor::runAurQuery(QString& aurHelper) {
    // aurHelper is passed by reference and may be updated if auto-detected

    if (aurHelper.isEmpty()) {
        aurHelper = detectAurHelper();
        if (aurHelper.isEmpty()) {
            qWarning() << "No AUR helper available for AUR updates";
            return QStringList(); // No AUR helper available
        }
        // Caller will save the detected helper back to state
    } else {
        // Validate that the configured helper is still available
        QProcess checkProcess;
        checkProcess.start(QStringLiteral("which"), QStringList() << aurHelper);
        if (!checkProcess.waitForFinished(2000) || checkProcess.exitCode() != 0) {
            qWarning() << "Configured AUR helper" << aurHelper << "is no longer available, trying to find alternative";
            QString newHelper = detectAurHelper();
            if (newHelper.isEmpty()) {
                qWarning() << "No AUR helper available for AUR updates";
                return QStringList();
            }
            aurHelper = newHelper;
            // Caller will save the detected helper back to state
        }
    }

    // SECURITY: never execute anything that is not an allowlisted helper name,
    // and run it from a trusted absolute path rather than a caller-supplied one.
    // This is the last line of defense if the state file is ever poisoned.
    if (!isAllowedAurHelper(aurHelper)) {
        qWarning() << "Refusing to run non-allowlisted AUR helper:" << aurHelper;
        return QStringList();
    }
    const QString aurHelperPath = QStandardPaths::findExecutable(aurHelper);
    if (aurHelperPath.isEmpty()) {
        qWarning() << "AUR helper not found on PATH:" << aurHelper;
        return QStringList();
    }

    qWarning() << "Starting AUR query with helper:" << aurHelperPath << "command:" << aurHelperPath << "-Qua";

    QProcess process;
    process.start(aurHelperPath, QStringList() << QStringLiteral("-Qua"));

    if (!process.waitForStarted(5000)) {
        qWarning() << "Failed to start AUR helper process:" << process.errorString();
        return QStringList();
    }

    if (!process.waitForFinished(60000)) { // 60 second timeout (AUR queries can be slower)
        if (process.error() == QProcess::Timedout) {
            qWarning() << aurHelper << "-Qua timed out after 60 seconds";
        } else {
            qWarning() << aurHelper << "process error:" << process.errorString();
        }
        process.kill();
        return QStringList();
    }

    int exitCode = process.exitCode();
    if (exitCode != 0 && exitCode != 1) {
        qWarning() << aurHelper << "-Qua exited with code:" << exitCode;
        return QStringList();
    }

    QString output = QString::fromUtf8(process.readAllStandardOutput());
    qWarning() << "AUR query output:" << output;

    QStringList lines;
    lines.reserve(output.count(QLatin1Char('\n')) + 1);
    for (QStringView lineView : QStringTokenizer{output, u'\n', Qt::SkipEmptyParts}) {
        lineView = lineView.trimmed();
        if (!lineView.isEmpty()) {
            lines.append(lineView.toString());
        }
    }
    qWarning() << "AUR query parsed" << lines.size() << "lines";
    return lines;
}

QJsonObject SystemMonitor::buildState(const QStringList& repoLines, const QStringList& aurLines, bool aurEnabled, const QString& aurHelper) {
    qint64 now = QDateTime::currentSecsSinceEpoch();

    //  Start with default state structure
    QJsonObject newState = defaultState();
    
    // Update with query results
    newState[QStringLiteral("checked_at")] = now;
    newState[QStringLiteral("packages")] = QJsonArray::fromStringList(repoLines);
    newState[QStringLiteral("aur_packages")] = QJsonArray::fromStringList(aurLines);

    QJsonObject counts = newState[QStringLiteral("counts")].toObject();
    counts[QStringLiteral("upgrade")] = repoLines.size();
    counts[QStringLiteral("aur_upgrade")] = aurLines.size();
    counts[QStringLiteral("total_upgrade")] = repoLines.size() + aurLines.size();

    // Note: Held packages count removed - pacman -Qu already excludes ignored packages
    // Note: Replaced packages count removed - rarely used and expensive to calculate
    counts[QStringLiteral("remove")] = 0;
    counts[QStringLiteral("held")] = 0;

    newState[QStringLiteral("counts")] = counts;
    newState[QStringLiteral("status")] = QStringLiteral("ok");
    
    // Preserve AUR settings passed as parameters
    newState[QStringLiteral("aur_enabled")] = aurEnabled;
    newState[QStringLiteral("aur_helper")] = aurHelper;

    return newState;
}
