#include "common.h"

#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>

class TestState : public QObject {
  Q_OBJECT

private slots:
  void stateRoundTripAndInterruptedUpdate() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("monitor/state.json"));
    auto state = defaultState();
    state[QStringLiteral("checked_at")] = 123456;
    state[QStringLiteral("packages")] = QJsonArray{QStringLiteral("linux-lts")};
    QVERIFY(writeState(state, path));
    QCOMPARE(readState(path), state);

    // Keep a valid JSON envelope but change the payload without its checksum.
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    auto envelope = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    state[QStringLiteral("packages")] = QJsonArray{QStringLiteral("linux-zen")};
    envelope[QStringLiteral("state")] = state;
    const auto data = QJsonDocument(envelope).toJson();
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
    file.close();

    QCOMPARE(readState(path), defaultState());
    QCOMPARE(readState(path, false), state);

    // Even the relaxed reader must discard truncated JSON.
    QVERIFY(file.resize(data.size() / 2));
    QCOMPARE(readState(path, false), defaultState());
    QVERIFY(writeState(state, path));
    QCOMPARE(readState(path), state);
  }
};

QTEST_APPLESS_MAIN(TestState)
#include "test_state.moc"
