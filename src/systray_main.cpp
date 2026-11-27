#include <QApplication>
#include <QCommandLineParser>
#include "tray_app.h"
#include "common.h"

int main(int argc, char *argv[]) {
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Update Notifier Qt tray"));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("autostart"), QStringLiteral("Start automatically at login")});
    const QByteArray option = argc == 2 ? QByteArray(argv[1]) : QByteArray();
    if (option == "-h" || option == "--help" || option == "--help-all") {
        QCoreApplication app(argc, argv);
        parser.process(app);
        return EXIT_SUCCESS;
    }

    if (!ensureNotRoot()) {
        return EXIT_FAILURE;
    }

    if (qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
        && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qWarning("update-notifier-systray: no display available (DISPLAY and WAYLAND_DISPLAY are both unset); "
                "a graphical session is required to run this program.");
        return EXIT_FAILURE;
    }

    QApplication app(argc, argv);
    parser.process(app);

    if (parser.isSet(QStringLiteral("autostart"))) {
        bool enabled = readBoolSetting(QStringLiteral("Settings/start_at_login"), true);
        if (!enabled) {
            return 0;
        }
    }
    app.setQuitOnLastWindowClosed(false);

    TrayApp trayApp(&app);
    return app.exec();
}
