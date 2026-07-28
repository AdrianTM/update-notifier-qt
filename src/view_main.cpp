#include <QApplication>
#include <QDir>
#include <QLockFile>
#include <QStandardPaths>
#include "view_and_upgrade.h"
#include "common.h"

int main(int argc, char *argv[]) {
    ensureNotRoot();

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
