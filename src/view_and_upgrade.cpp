#include "view_and_upgrade.h"
#include "common.h"
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDBusReply>
#include <QDBusServiceWatcher>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QIcon>
#include <QMessageBox>
#include <QApplication>
#include <QTimer>
#include <QThread>
#include <QStringView>

namespace {
QString shellQuoteArgument(const QString &arg) {
    if (arg.isEmpty()) {
        return QStringLiteral("''");
    }
    QString quoted = QStringLiteral("'");
    quoted.reserve(arg.size() + 2);
    for (QChar ch : arg) {
        if (ch == QLatin1Char('\'')) {
            quoted += QStringLiteral("'\\''");
        } else {
            quoted += ch;
        }
    }
    quoted += QLatin1Char('\'');
    return quoted;
}

} // namespace

ViewAndUpgrade::ViewAndUpgrade(QWidget* parent)
    : QDialog(parent)
    , countsLabel(new QLabel(this))
    , refreshProgress(new QProgressBar(this))
    , statusLayout(nullptr)
    , selectAllCheckbox(new QCheckBox(QStringLiteral("Select All"), this))
    , treeWidget(new QTreeWidget(this))
    , buttonRefresh(new QPushButton(QStringLiteral("Refresh"), this))
    , buttonUpgrade(new QPushButton(QStringLiteral("Upgrade"), this))
    , buttonClose(new QPushButton(QStringLiteral("Close"), this))
    , iface(nullptr)
{
    setWindowTitle(QStringLiteral("Update Notifier Qt"));
    QString theme = readSetting(QStringLiteral("Settings/icon_theme"),
                                QStringLiteral("modern-light"))
                        .toString();
    if (!isKnownIconTheme(theme)) {
        theme = QStringLiteral("modern-light");
    }
    setWindowIcon(QIcon(::iconPath(theme, QStringLiteral("updates-available.svg"))));
    resize(680, 420);

    buildUi();
    setupDBus();
    countsLabel->setText(QStringLiteral("Loading updates..."));
    QTimer::singleShot(0, this, &ViewAndUpgrade::loadState);
}

ViewAndUpgrade::~ViewAndUpgrade() {
    if (iface && iface->isValid()) {
        iface->asyncCall(QStringLiteral("SetRefreshPaused"), false);
    }
}

void ViewAndUpgrade::closeEvent(QCloseEvent* event) {
    event->accept();
    if (iface && iface->isValid()) {
        iface->asyncCall(QStringLiteral("SetRefreshPaused"), false);
    }
}

void ViewAndUpgrade::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    if (iface && iface->isValid()) {
        iface->asyncCall(QStringLiteral("SetRefreshPaused"), true);
    }
}

void ViewAndUpgrade::buildUi() {
    treeWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
    treeWidget->setHeaderHidden(true);
    treeWidget->setRootIsDecorated(true);

    // Set up tree widget columns (single column for package info)
    treeWidget->setColumnCount(1);

    selectAllCheckbox->setChecked(true);
    connect(selectAllCheckbox, &QCheckBox::toggled, this, &ViewAndUpgrade::onSelectAllToggled);
    connect(treeWidget, &QTreeWidget::itemChanged, this, &ViewAndUpgrade::onTreeItemChanged);
    connect(buttonRefresh, &QPushButton::clicked, this, &ViewAndUpgrade::refresh);
    connect(buttonUpgrade, &QPushButton::clicked, this, &ViewAndUpgrade::upgrade);
    connect(buttonClose, &QPushButton::clicked, this, &ViewAndUpgrade::close);
    buttonUpgrade->setDefault(true);

    QHBoxLayout* buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(buttonRefresh);
    buttonLayout->addWidget(buttonUpgrade);
    buttonLayout->addWidget(buttonClose);

    refreshProgress->setRange(0, 0);
    refreshProgress->setTextVisible(false);

    QWidget* statusContainer = new QWidget(this);
    statusContainer->setContentsMargins(0, 0, 0, 0);
    statusLayout = new QStackedLayout(statusContainer);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    statusLayout->addWidget(countsLabel);
    statusLayout->addWidget(refreshProgress);
    statusLayout->setCurrentWidget(countsLabel);
    const int statusHeight = qMax(countsLabel->sizeHint().height(),
                                  refreshProgress->sizeHint().height());
    statusContainer->setMaximumHeight(statusHeight);

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(statusContainer);
    mainLayout->addWidget(selectAllCheckbox);
    mainLayout->addWidget(treeWidget);
    mainLayout->addLayout(buttonLayout);
}

void ViewAndUpgrade::setupDBus() {
    iface = new QDBusInterface(
        SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH, SYSTEM_DBUS_INTERFACE,
        QDBusConnection::systemBus(),
        this
    );
    iface->setTimeout(180000);
    auto bus = QDBusConnection::systemBus();
    bus.connect(SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH, SYSTEM_DBUS_INTERFACE,
                QStringLiteral("stateChanged"), this, SLOT(onStateChanged(QString)));
    bus.connect(SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH, SYSTEM_DBUS_INTERFACE,
                QStringLiteral("refreshFailed"), this, SLOT(onRefreshFailed(QString)));
    auto *watcher = new QDBusServiceWatcher(SYSTEM_DBUS_SERVICE, bus,
        QDBusServiceWatcher::WatchForUnregistration, this);
    connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        onRefreshFailed(QStringLiteral("System monitor disconnected."));
    });
}

void ViewAndUpgrade::refresh() {
    if (!iface || !iface->isValid()) {
        countsLabel->setText(QStringLiteral("System monitor is not available."));
        return;
    }

    setRefreshing(true);

    QDBusPendingCall pending = iface->asyncCall(QStringLiteral("Refresh"));
    auto *watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
        if (watcher->isError()) {
            onRefreshFailed(watcher->error().message());
        }
        watcher->deleteLater();
    });
}

void ViewAndUpgrade::onStateChanged(const QString &payload) {
    applyState(payload);
    setRefreshing(false);
}

void ViewAndUpgrade::onRefreshFailed(const QString &reason) {
    countsLabel->setText(reason);
    setRefreshing(false);
}

void ViewAndUpgrade::loadState() {
    if (!iface || !iface->isValid()) {
        countsLabel->setText(QStringLiteral("System monitor is not available."));
        return;
    }

    QDBusPendingCall pending = iface->asyncCall(QStringLiteral("GetState"));
    auto *watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
        QDBusPendingReply<QString> reply = *watcher;
        watcher->deleteLater();
        if (!buttonRefresh->isEnabled()) {
            return;
        }
        if (!reply.isValid()) {
            countsLabel->setText(QStringLiteral("Unable to query system monitor."));
            setRefreshing(false);
            return;
        }

        applyState(reply.value());
        setRefreshing(false);
    });
}

void ViewAndUpgrade::applyState(const QString& payload) {
    QJsonParseError error;
    QJsonDocument doc = QJsonDocument::fromJson(payload.toUtf8(), &error);

    if (error.error != QJsonParseError::NoError) {
        countsLabel->setText(QStringLiteral("Received invalid state from monitor."));
        setRefreshing(false);
        return;
    }

    QJsonObject state = doc.object();
    QJsonObject counts = state[QStringLiteral("counts")].toObject();

    int repoCount = counts[QStringLiteral("upgrade")].toInt();
    int aurCount = counts[QStringLiteral("aur_upgrade")].toInt();
    int totalCount = counts[QStringLiteral("total_upgrade")].toInt();

    QString countsText = QString(QStringLiteral("Upgrades: %1 repo + %2 AUR (%3 total) | Remove: %4 | Held: %5"))
        .arg(repoCount)
        .arg(aurCount)
        .arg(totalCount)
        .arg(counts[QStringLiteral("remove")].toInt())
        .arg(counts[QStringLiteral("held")].toInt());
    const QString errors = checkErrorText(state);
    countsLabel->setText(errors.isEmpty() ? countsText : errors + QStringLiteral(". ") + countsText);

    treeWidget->clear();

    // Create repository updates branch
    QTreeWidgetItem* repoItem = nullptr;
    if (repoCount > 0) {
        repoItem = new QTreeWidgetItem(treeWidget);
        repoItem->setText(0, QStringLiteral("Full system upgrade (%1 repository updates)").arg(repoCount));
        repoItem->setFlags(repoItem->flags() | Qt::ItemIsUserCheckable);
        repoItem->setCheckState(0, Qt::Checked);
        repoItem->setData(0, Qt::UserRole, QStringLiteral("repo_branch"));

        QJsonArray packages = state[QStringLiteral("packages")].toArray();
        for (const QJsonValue& value : packages) {
            QTreeWidgetItem* item = new QTreeWidgetItem(repoItem);
            item->setText(0, value.toString());
            item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
        }
    }

    // Create AUR updates branch
    QTreeWidgetItem* aurItem = nullptr;
    if (aurCount > 0) {
        aurItem = new QTreeWidgetItem(treeWidget);
        aurItem->setText(0, QStringLiteral("AUR Updates (%1)").arg(aurCount));
        aurItem->setFlags(aurItem->flags() | Qt::ItemIsUserCheckable);
        aurItem->setCheckState(0, Qt::Checked);
        aurItem->setData(0, Qt::UserRole, QStringLiteral("aur_branch"));

        QJsonArray aurPackages = state[QStringLiteral("aur_packages")].toArray();
        for (const QJsonValue& value : aurPackages) {
            QTreeWidgetItem* item = new QTreeWidgetItem(aurItem);
            item->setText(0, value.toString());
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(0, Qt::Checked);
            item->setData(0, Qt::UserRole, QStringLiteral("aur_package"));
        }
    }

    // Expand branches by default
    if (repoItem) repoItem->setExpanded(true);
    if (aurItem) aurItem->setExpanded(true);

    // Update Select All checkbox state
    selectAllCheckbox->setChecked(true);
}

void ViewAndUpgrade::setRefreshing(bool refreshing) {
    if (!statusLayout) {
        return;
    }
    buttonRefresh->setEnabled(!refreshing);
    QWidget *target = refreshing ? static_cast<QWidget *>(refreshProgress)
                                 : static_cast<QWidget *>(countsLabel);
    statusLayout->setCurrentWidget(target);
}



bool ViewAndUpgrade::launchInTerminal(const QString& command, const QStringList& args) {
    // List of common terminal emulators to try, in order of preference
    const QStringList terminals = {
        QStringLiteral("konsole"),      // KDE
        QStringLiteral("gnome-terminal"), // GNOME
        QStringLiteral("alacritty"),    // Popular lightweight terminal
        QStringLiteral("xfce4-terminal"), // XFCE
        QStringLiteral("mate-terminal"), // MATE
        QStringLiteral("lxterminal"),   // LXDE
        QStringLiteral("xterm"),        // Fallback, usually available
        QStringLiteral("urxvt"),        // rxvt-unicode
        QStringLiteral("st")            // Simple Terminal
    };

    // Add completion message and wait for user to press Enter
    // This ensures the terminal stays open after the command completes
    static const QString completionMessage =
        QStringLiteral("; busctl --system --expect-reply=no call %1 %2 %1 Refresh; echo ''; echo '===================='; echo 'Update completed!'; "
                       "echo 'Press Enter to close this window...'; echo '===================='; "
                       "read -r; exit").arg(SYSTEM_DBUS_SERVICE, SYSTEM_DBUS_PATH);

    QStringList fullParts;
    fullParts.reserve(args.size() + 1);
    fullParts.append(shellQuoteArgument(command));
    for (const QString& arg : args) {
        fullParts.append(shellQuoteArgument(arg));
    }

    // Build complete command string in one operation by appending completion message to parts list
    QString fullCommand = fullParts.join(QLatin1Char(' ')) + completionMessage;

    for (const QString& terminal : terminals) {
        // Check if terminal is available
        if (!QStandardPaths::findExecutable(terminal).isEmpty()) {
            // Terminal is available, try to launch it
            QStringList terminalArgs;

            if (terminal == QStringLiteral("konsole")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("gnome-terminal")) {
                terminalArgs << QStringLiteral("--") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("alacritty")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("xfce4-terminal")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("mate-terminal")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("lxterminal")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("xterm")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("urxvt")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else if (terminal == QStringLiteral("st")) {
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            } else {
                // Generic fallback
                terminalArgs << QStringLiteral("-e") << QStringLiteral("bash") << QStringLiteral("-c") << fullCommand;
            }

            if (QProcess::startDetached(terminal, terminalArgs)) {
                return true;
            }
        }
    }

    return false; // No suitable terminal found
}

void ViewAndUpgrade::upgrade() {
    // Collect selected packages from tree, separated by type
    bool upgradeSystem = false;
    QStringList aurPackages;
    QTreeWidgetItemIterator it(treeWidget, QTreeWidgetItemIterator::Checked);
    while (*it) {
        const auto *item = *it;
        const QString type = item->data(0, Qt::UserRole).toString();
        if (type == QStringLiteral("repo_branch")) {
            upgradeSystem = true;
        } else if (type == QStringLiteral("aur_package")) {
            aurPackages.append(item->text(0).section(QLatin1Char(' '), 0, 0));
        }
        ++it;
    }

    if (!upgradeSystem && aurPackages.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("No Packages Selected"),
                                 QStringLiteral("Please select an upgrade to run."));
        return;
    }

    QString command = QStringLiteral("sudo");
    QStringList args{QStringLiteral("pacman"), QStringLiteral("-Syu")};
    if (!aurPackages.isEmpty()) {
        QString helper = readSetting(QStringLiteral("Settings/aur_helper")).toString();
        if (helper.isEmpty()) {
            helper = detectAurHelper();
        }
        if (helper.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("AUR Helper Not Found"),
                                 QStringLiteral("Please install an AUR helper such as paru or yay."));
            return;
        }
        command = helper;
        args = QStringList{QStringLiteral("-S"), QStringLiteral("--")} + aurPackages;
        if (upgradeSystem) {
            args.prepend(command);
            args.prepend(QStringLiteral("upgrade"));
            args.prepend(QStringLiteral("sudo pacman -Syu && exec \"$@\""));
            args.prepend(QStringLiteral("-c"));
            command = QStringLiteral("bash");
        }
    }

    // Launch upgrade in terminal
    if (iface && iface->isValid()) {
        iface->call(QStringLiteral("DelayRefresh"), 120);
    }
    bool terminalLaunched = launchInTerminal(command, args);
    if (!terminalLaunched) {
        QMessageBox::warning(this, QStringLiteral("Terminal Not Found"),
                            QStringLiteral("Could not find a suitable terminal emulator to run the update.\n\n"
                                          "Please install a terminal emulator like konsole, gnome-terminal, alacritty, or xterm."));
        return;
    }

    countsLabel->setText(QStringLiteral("Upgrade in progress in terminal..."));

}

void ViewAndUpgrade::onSelectAllToggled(bool checked) {
    suppressItemChanged = true;
    QTreeWidgetItemIterator it(treeWidget);
    while (*it) {
        QTreeWidgetItem* item = *it;
        QString itemType = item->data(0, Qt::UserRole).toString();
        if (itemType == QStringLiteral("repo_branch") || itemType == QStringLiteral("aur_branch") ||
            itemType == QStringLiteral("aur_package")) {
            item->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
        }
        ++it;
    }
    suppressItemChanged = false;
}

void ViewAndUpgrade::onTreeItemChanged(QTreeWidgetItem* item, int column) {
    if (column != 0) return;
    if (suppressItemChanged) return;

    QString itemType = item->data(0, Qt::UserRole).toString();
    Qt::CheckState checkState = item->checkState(0);

    if (itemType == QStringLiteral("aur_branch")) {
        // When AUR branch is toggled, toggle all AUR packages
        suppressItemChanged = true;
        for (int i = 0; i < item->childCount(); ++i) {
            item->child(i)->setCheckState(0, checkState);
        }
        suppressItemChanged = false;
    } else if (itemType == QStringLiteral("aur_package")) {
        QTreeWidgetItem* parent = item->parent();
        if (parent) {
            bool allChecked = true;
            for (int i = 0; i < parent->childCount(); ++i) {
                if (parent->child(i)->checkState(0) != Qt::Checked) {
                    allChecked = false;
                    break;
                }
            }
            suppressItemChanged = true;
            parent->setCheckState(0, allChecked ? Qt::Checked : Qt::Unchecked);
            suppressItemChanged = false;
        }
    }

    // Update Select All checkbox state based on whether all items are checked
    bool allChecked = true;
    QTreeWidgetItemIterator it(treeWidget);
    while (*it) {
        QTreeWidgetItem* checkItem = *it;
        QString checkItemType = checkItem->data(0, Qt::UserRole).toString();
        if ((checkItemType == QStringLiteral("repo_branch") || checkItemType == QStringLiteral("aur_package")) &&
            checkItem->checkState(0) != Qt::Checked) {
            allChecked = false;
            break;
        }
        ++it;
    }
    bool previous = selectAllCheckbox->blockSignals(true);
    selectAllCheckbox->setChecked(allChecked);
    selectAllCheckbox->blockSignals(previous);
}
