#include "system_monitor.h"
#include "common.h"
#include <QDebug>
#include <limits>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <QDBusMessage>
#include <QJsonArray>
#include <QDateTime>
#include <QStringTokenizer>
#include <QStringView>
#include <QStandardPaths>
#include <QRegularExpression>

namespace {
void useStableQueryLocale(QProcess &process) {
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    process.setProcessEnvironment(env);
}

bool querySucceeded(QProcess &process) {
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0) {
        return true;
    }

    const QString diagnostics = QString::fromUtf8(process.readAllStandardError()).trimmed();
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 1) {
        // A no-updates result can include warnings. Treat unfamiliar diagnostics as failures.
        static const QRegularExpression color(QStringLiteral(R"(\x1b\[[0-9;]*m)"));
        static const QRegularExpression warning(QStringLiteral(
            R"(^(?:(?:->|::|==>)\s*)?(?:warning:|missing AUR packages:|)"
            R"(orphan \(unmaintained\) AUR packages:|flagged out of date AUR packages:|)"
            R"(packages not in the AUR:|packages marked out of date:|)"
            R"([^\s:]+: local \([^)]+\) is newer than (?:AUR|remote) \())"),
            QRegularExpression::CaseInsensitiveOption);
        bool warningsOnly = true;
        for (QString line : diagnostics.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            line = line.remove(color).trimmed();
            if (!line.isEmpty() && !warning.match(line).hasMatch()) {
                warningsOnly = false;
                break;
            }
        }
        if (warningsOnly) {
            return true;
        }
    }
    qWarning() << process.program() << "query failed:" << process.exitCode() << diagnostics;
    return false;
}

QString pacmanDbPath() {
    QProcess config;
    config.start(QStringLiteral("pacman-conf"), {QStringLiteral("DBPath")});
    if (!config.waitForFinished(5000) || config.exitStatus() != QProcess::NormalExit || config.exitCode() != 0) {
        qWarning() << "Unable to determine the pacman database path";
        return {};
    }
    const QString path = QString::fromUtf8(config.readAllStandardOutput()).trimmed();
    return QDir::isAbsolutePath(path) ? QDir::cleanPath(path) : QString();
}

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
    , checkInterval(qBound(60, readSetting(QStringLiteral("Settings/check_interval"), DEFAULT_CHECK_INTERVAL).toInt(), MAX_CHECK_INTERVAL))
    , refreshRetryScheduled(false)
    , refreshRetryManual(false)
{
    pauseOwners.setConnection(QDBusConnection::systemBus());
    pauseOwners.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(&pauseOwners, &QDBusServiceWatcher::serviceUnregistered, this,
            [this](const QString &owner) { pauseOwners.removeWatchedService(owner); });

    // Ensure state file exists on startup
    {
        QMutexLocker locker(&stateMutex);
        QJsonObject state = readMonitorState();
        // If state file doesn't exist or is invalid, write a default one
        // This ensures we have a valid state file for the tray app to update
        if (state[QStringLiteral("checked_at")].toVariant().toLongLong() == 0) {
            writeState(state);
        }
    }
    
    checkTimer->setSingleShot(true);
    connect(checkTimer, &QTimer::timeout, this, [this] {
        if (checkDeadline.hasExpired()) {
            initialCheckPending = false;
            scheduleCheck(checkInterval);
            refresh();
        } else {
            armCheckTimer();
        }
    });
    // Give connecting sessions time to restore settings before the first check.
    scheduleCheck(5);
}

void SystemMonitor::scheduleCheck(int seconds) {
    checkDeadline.setRemainingTime(qint64(seconds) * 1000);
    armCheckTimer();
}

void SystemMonitor::armCheckTimer() {
    // QTimer accepts at most INT_MAX milliseconds per wake-up.
    checkTimer->start(int(qMin<qint64>(checkDeadline.remainingTime(), std::numeric_limits<int>::max())));
}

QJsonObject SystemMonitor::readMonitorState() const {
    return readState(STATE_FILE_PATH, requireChecksum);
}

QString SystemMonitor::GetState() {
    // Return cached JSON if still valid
    qint64 currentTime = QDateTime::currentSecsSinceEpoch();
    if (!cachedStateJson.isEmpty() && (currentTime - lastStateChange) < 5) { // Cache for 5 seconds
        return cachedStateJson;
    }

    // Read fresh state from file and cache it
    QJsonObject state = readMonitorState();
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

    QJsonObject state = readMonitorState();
    QJsonObject summary;
    summary[QStringLiteral("counts")] = state[QStringLiteral("counts")];
    summary[QStringLiteral("errors")] = state[QStringLiteral("errors")];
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
    scheduleCheck(qBound(5, seconds, MAX_CHECK_INTERVAL));
}

void SystemMonitor::SetCheckInterval(int seconds) {
    const int interval = qBound(60, seconds, MAX_CHECK_INTERVAL);
    if (interval == checkInterval) {
        return;
    }
    checkInterval = interval;
    writeSetting(QStringLiteral("Settings/check_interval"), checkInterval);
    if (!initialCheckPending) {
        checkDeadline = lastCheckStarted + qint64(checkInterval) * 1000;
        armCheckTimer();
    }
}

void SystemMonitor::SetRefreshPaused(bool paused) {
    if (!calledFromDBus()) {
        return;
    }
    const QString owner = message().service();
    if (paused) {
        pauseOwners.addWatchedService(owner);
    } else {
        pauseOwners.removeWatchedService(owner);
    }
}

void SystemMonitor::UpdateAurSetting(const QString& key, const QString& value) {
    // Read current state, update it, and write back
    QMutexLocker locker(&stateMutex);

    QJsonObject state = readMonitorState();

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
    if (!writeState(state)) {
        if (calledFromDBus()) {
            sendErrorReply(QDBusError::Failed, QStringLiteral("Could not save monitor settings."));
        }
        return;
    }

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
    if (!manual && !pauseOwners.watchedServices().isEmpty()) {
        return;
    }
    const QString liveDb = pacmanDbPath();
    if (!liveDb.isEmpty() && QFile::exists(QDir(liveDb).filePath(QStringLiteral("db.lck")))) {
        scheduleRefreshRetry(manual);
        return;
    }
    lastCheckStarted = QDeadlineTimer::current();
    if (initialCheckPending) {
        // An explicit refresh can satisfy the startup check before its timer fires.
        initialCheckPending = false;
        scheduleCheck(checkInterval);
    }
    refreshRetryScheduled.storeRelease(false);
    const QJsonObject previous = readMonitorState();
    const bool aurEnabled = previous[QStringLiteral("aur_enabled")].toBool();
    QString aurHelper = previous[QStringLiteral("aur_helper")].toString();
    const auto repoLines = !liveDb.isEmpty() && syncPacmanDb(liveDb) ? runPacmanQuery() : std::nullopt;
    const auto aurLines = aurEnabled ? runAurQuery(aurHelper) : std::optional<QStringList>(QStringList{});

    auto previousLines = [&previous](const QString &key, const QString &heldKey) {
        QStringList lines;
        for (const auto &source : {key, heldKey}) {
            for (const auto &entry : previous[source].toArray()) {
                lines.append(entry.toString());
            }
        }
        return lines;
    };
    QJsonObject newState = buildState(repoLines ? *repoLines : previousLines(QStringLiteral("packages"), QStringLiteral("held_packages")),
                                      aurLines ? *aurLines : previousLines(QStringLiteral("aur_packages"), QStringLiteral("aur_held_packages")),
                                      aurEnabled, aurHelper);
    QJsonArray errors;
    if (!repoLines) {
        errors.append(QStringLiteral("Repository check failed"));
    }
    if (!aurLines) {
        errors.append(QStringLiteral("AUR check failed"));
    }
    if (!errors.isEmpty()) {
        newState[QStringLiteral("errors")] = errors;
        newState[QStringLiteral("status")] = QStringLiteral("error");
        newState[QStringLiteral("checked_at")] = previous[QStringLiteral("checked_at")];
    }

    //  Write the new state (AUR settings already included from buildState)
    {
        QMutexLocker locker(&stateMutex);
        if (!writeState(newState)) {
            const QString error = QStringLiteral("Could not save the update check result.");
            emit refreshFailed(error);
            if (calledFromDBus()) {
                sendErrorReply(QDBusError::Failed, error);
            }
            return;
        }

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
    summary[QStringLiteral("errors")] = newState[QStringLiteral("errors")];
    summary[QStringLiteral("status")] = newState[QStringLiteral("status")];
    summary[QStringLiteral("checked_at")] = newState[QStringLiteral("checked_at")];
    QJsonDocument summaryDoc(summary);
    cachedSummaryJson = QString::fromUtf8(summaryDoc.toJson(QJsonDocument::Compact));
    lastSummaryChange = QDateTime::currentSecsSinceEpoch();
    emit summaryChanged(cachedSummaryJson);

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

bool SystemMonitor::syncPacmanDb(const QString &liveDb) {
    const QString local = QDir(liveDb).filePath(QStringLiteral("local"));
    const QString link = QDir(checkDbPath).filePath(QStringLiteral("local"));
    if (!QFileInfo(local).isDir() || !QDir().mkpath(checkDbPath) ||
        QFileInfo(checkDbPath).canonicalFilePath() == QFileInfo(liveDb).canonicalFilePath()) {
        qWarning() << "Cannot use a separate check database for" << liveDb;
        return false;
    }
    // Keep this lock in pacman as well: a sync can outlive a crashed monitor.
    QFile guard(QDir(checkDbPath).filePath(QStringLiteral("sync.lock")));
    if (!guard.open(QIODevice::ReadWrite) || flock(guard.handle(), LOCK_EX | LOCK_NB) != 0) {
        qWarning() << "Cannot acquire exclusive access to" << checkDbPath;
        return false;
    }
    QFile staleLock(QDir(checkDbPath).filePath(QStringLiteral("db.lck")));
    if (staleLock.exists() && !staleLock.remove()) {
        qWarning() << "Cannot clear the private pacman lock:" << staleLock.errorString();
        return false;
    }

    if (QFileInfo(link).symLinkTarget() != local) {
        if (QFileInfo(link).isSymLink() && !QFile::remove(link)) {
            return false;
        }
        if (!QFile::link(local, link)) {
            qWarning() << "Cannot link" << link << "to the installed package database" << local;
            return false;
        }
    }

    QProcess process;
    process.setChildProcessModifier([fd = guard.handle()] {
        if (fcntl(fd, F_SETFD, 0) == -1) {
            _exit(126);
        }
    });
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
        process.terminate();
        if (!process.waitForFinished(2000)) {
            process.kill();
            process.waitForFinished();
        }
        return false;
    }

    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        qWarning() << "pacman -Sy exited with code:" << process.exitCode();
        return false;
    }

    qWarning() << "pacman -Sy completed successfully";
    return true;
}

std::optional<QStringList> SystemMonitor::runPacmanQuery() {
    qWarning() << "Starting pacman query: pacman -Qu";
    QProcess process;
    useStableQueryLocale(process);
    process.start(QStringLiteral("pacman"), {QStringLiteral("--dbpath"), checkDbPath, QStringLiteral("-Qu")});

    if (!process.waitForStarted(5000)) {
        qWarning() << "Failed to start pacman process:" << process.errorString();
        return std::nullopt;
    }

    if (!process.waitForFinished(30000)) { // 30 second timeout
        if (process.error() == QProcess::Timedout) {
            qWarning() << "pacman -Qu timed out after 30 seconds";
        } else {
            qWarning() << "pacman process error:" << process.errorString();
        }
        process.kill();
        return std::nullopt;
    }

    if (!querySucceeded(process)) {
        return std::nullopt;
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

std::optional<QStringList> SystemMonitor::runAurQuery(QString& aurHelper) {
    // aurHelper is passed by reference and may be updated if auto-detected

    if (aurHelper.isEmpty()) {
        aurHelper = detectAurHelper();
        if (aurHelper.isEmpty()) {
            qWarning() << "No AUR helper available for AUR updates";
            return std::nullopt; // No AUR helper available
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
                return std::nullopt;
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
        return std::nullopt;
    }
    const QString aurHelperPath = QStandardPaths::findExecutable(aurHelper);
    if (aurHelperPath.isEmpty()) {
        qWarning() << "AUR helper not found on PATH:" << aurHelper;
        return std::nullopt;
    }

    qWarning() << "Starting AUR query with helper:" << aurHelperPath << "command:" << aurHelperPath << "-Qua";

    QProcess process;
    useStableQueryLocale(process);
    process.start(aurHelperPath, QStringList() << QStringLiteral("-Qua"));

    if (!process.waitForStarted(5000)) {
        qWarning() << "Failed to start AUR helper process:" << process.errorString();
        return std::nullopt;
    }

    if (!process.waitForFinished(60000)) { // 60 second timeout (AUR queries can be slower)
        if (process.error() == QProcess::Timedout) {
            qWarning() << aurHelper << "-Qua timed out after 60 seconds";
        } else {
            qWarning() << aurHelper << "process error:" << process.errorString();
        }
        process.kill();
        return std::nullopt;
    }

    if (!querySucceeded(process)) {
        return std::nullopt;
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
    auto classify = [&newState](const QStringList &lines, const QString &key, const QString &heldKey) {
        QJsonArray upgrades;
        QJsonArray held;
        for (const QString &line : lines) {
            if (line.endsWith(QStringLiteral(" [ignored]"))) {
                held.append(line);
            } else {
                upgrades.append(line);
            }
        }
        newState[key] = upgrades;
        newState[heldKey] = held;
        return upgrades.size();
    };
    const auto repoCount = classify(repoLines, QStringLiteral("packages"), QStringLiteral("held_packages"));
    const auto aurCount = classify(aurLines, QStringLiteral("aur_packages"), QStringLiteral("aur_held_packages"));
    QJsonObject counts = newState[QStringLiteral("counts")].toObject();
    counts[QStringLiteral("upgrade")] = repoCount;
    counts[QStringLiteral("aur_upgrade")] = aurCount;
    counts[QStringLiteral("total_upgrade")] = repoCount + aurCount;
    counts[QStringLiteral("held")] = repoLines.size() + aurLines.size() - repoCount - aurCount;

    newState[QStringLiteral("counts")] = counts;
    newState[QStringLiteral("status")] = QStringLiteral("ok");
    
    // Preserve AUR settings passed as parameters
    newState[QStringLiteral("aur_enabled")] = aurEnabled;
    newState[QStringLiteral("aur_helper")] = aurHelper;

    return newState;
}
