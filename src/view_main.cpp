#include <QApplication>
#include <QDir>
#include <QLockFile>
#include <QStandardPaths>
#include "view_and_upgrade.h"
#include "common.h"

int main(int argc, char *argv[]) {
    if (!ensureNotRoot()) {
        return EXIT_FAILURE;
    }

    if (qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
        && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qWarning("update-notifier-view-and-upgrade: no display available (DISPLAY and WAYLAND_DISPLAY are both unset); "
                "a graphical session is required to run this program.");
        return EXIT_FAILURE;
    }

    QApplication app(argc, argv);

    QString lockDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (lockDir.isEmpty()) {
        lockDir = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
                  + QStringLiteral("/update-notifier-qt");
    }
    if (!QDir().mkpath(lockDir)) {
        return 1;
    }

    QLockFile lockFile(QDir(lockDir).filePath(QStringLiteral("update-notifier-view.lock")));
    lockFile.setStaleLockTime(0);
    if (!lockFile.tryLock()) {
        return lockFile.error() == QLockFile::LockFailedError ? 0 : 1;
    }

    ViewAndUpgrade dialog;
    dialog.show();
    return app.exec();
}
