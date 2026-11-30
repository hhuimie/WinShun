#include "LauncherInputTrace.h"
#include "DiagnosticLog.h"

#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUrl>

#include <memory>
#include <imm.h>

using namespace Qt::StringLiterals;

namespace {

// The real opening timer and TextInput, without showing a window or taking OS focus.
struct Fixture {
    QQmlEngine engine;
    std::unique_ptr<QQuickWindow> window;
    QQuickItem* field = nullptr;
    QObject* hints = nullptr;
    QString error;

    Fixture()
    {
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            Window {
                id: root
                width: 320; height: 80; visible: false
                flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
                property bool keysRouted: true
                TextInput {
                    id: field
                    objectName: "field"
                    width: 300; height: 40; focus: true
                    Keys.onPressed: event => hints.press(event)
                    Keys.onReleased: event => hints.release(event)
                }
                NumberHints {
                    id: hints
                    objectName: "hints"
                    listening: root.keysRouted
                    jumpEnabled: true
                    startOnOpen: true
                    openDelayMs: 1500
                    composing: field.inputMethodComposing
                }
            }
        )", QUrl::fromLocalFile(QStringLiteral(WINSHUN_QML_DIR) + u"/launcher-input-trace-test.qml"_s));
        window.reset(qobject_cast<QQuickWindow*>(component.create()));
        error = component.errorString();
        if (window) {
            field = window->findChild<QQuickItem*>(u"field"_s);
            hints = window->findChild<QObject*>(u"hints"_s);
        }
    }

    bool valid() const { return window && field && hints; }
    bool attach(bool isolated = true) { return ws::LauncherInputTrace::attach(window.get(), field, hints, window.get(), isolated); }
    bool call(const char* method) { return QMetaObject::invokeMethod(hints, method, Qt::DirectConnection); }
    HWND hwnd() const { return reinterpret_cast<HWND>(window->winId()); }
};

QByteArray journalBytes()
{
    QByteArray result;
    if (const auto log = ws::diagnostics::current()) {
        for (const auto& file : log->snapshot())
            result += file.bytes;
    }
    return result;
}

QList<QJsonObject> entries()
{
    QList<QJsonObject> result;
    if (const auto log = ws::diagnostics::current()) {
        for (const auto& file : log->snapshot()) {
            for (const auto& line : file.bytes.split('\n')) {
                const auto entry = QJsonDocument::fromJson(line).object();
                if (entry.value(u"event"_s).toString() == u"launcher-input-trace")
                    result.append(entry.value(u"details"_s).toObject());
            }
        }
    }
    return result;
}

QList<QJsonObject> stageEntries(QStringView stage)
{
    QList<QJsonObject> result;
    for (const auto& entry : entries()) {
        if (entry.value(u"stage"_s).toString() == stage)
            result.append(entry);
    }
    return result;
}

QString sequenceError(const QList<QJsonObject>& records, int opening)
{
    int sequence = 0;
    qint64 previousUs = -1;
    for (const auto& entry : records) {
        if (entry.value(u"openingId"_s).toInt(-1) != opening)
            continue;
        const auto seq = entry.value(u"seq"_s);
        const auto us = entry.value(u"us"_s);
        if (!seq.isDouble() || seq.toInt(-1) != sequence++)
            return u"Missing or non-contiguous sequence"_s;
        if (!us.isDouble() || us.toInteger(-1) < previousUs || us.toInteger(-1) < 0)
            return u"Missing or decreasing elapsed time"_s;
        if (!entry.value(u"state"_s).isObject())
            return u"Missing state snapshot"_s;
        previousUs = us.toInteger();
    }
    return sequence ? QString() : u"No records for opening"_s;
}

} // namespace

class LauncherInputTraceTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        m_environmentWasSet = qEnvironmentVariableIsSet("WINSHUN_IME_TRACE");
        m_environment = qgetenv("WINSHUN_IME_TRACE");
    }

    void init()
    {
        m_temp = std::make_unique<QTemporaryDir>();
        QVERIFY(m_temp->isValid());
        ws::diagnostics::initialize(m_temp->path());
        QVERIFY(ws::diagnostics::enabled());
        qputenv("WINSHUN_IME_TRACE", "1");
    }

    void cleanup()
    {
        if (!QThreadPool::globalInstance()->waitForDone(3000)) {
            m_temp->setAutoRemove(false);
            QFAIL("Diagnostic writer did not finish; its temporary directory is preserved");
        }
        ws::diagnostics::initialize({});
        m_temp.reset();
    }

    void cleanupTestCase()
    {
        if (m_environmentWasSet)
            qputenv("WINSHUN_IME_TRACE", m_environment);
        else
            qunsetenv("WINSHUN_IME_TRACE");
    }

    void authorization_data()
    {
        QTest::addColumn<QByteArray>("environment");
        QTest::addColumn<bool>("isolated");
        QTest::addColumn<bool>("allowed");
        QTest::newRow("unset") << QByteArray() << true << false;
        QTest::newRow("zero") << QByteArray("0") << true << false;
        QTest::newRow("two") << QByteArray("2") << true << false;
        QTest::newRow("invalid") << QByteArray("true") << true << false;
        QTest::newRow("not-isolated") << QByteArray("1") << false << false;
        QTest::newRow("enabled-isolated") << QByteArray("1") << true << true;
    }

    void authorization()
    {
        QFETCH(QByteArray, environment);
        QFETCH(bool, isolated);
        QFETCH(bool, allowed);
        if (environment.isNull())
            qunsetenv("WINSHUN_IME_TRACE");
        else
            qputenv("WINSHUN_IME_TRACE", environment);
        Fixture fixture;
        QVERIFY2(fixture.valid(), qPrintable(fixture.error));
        QCOMPARE(fixture.attach(isolated), allowed);
        QCOMPARE(fixture.hints->property("traceOpen").toBool(), allowed);
        QCOMPARE(fixture.window->findChildren<ws::LauncherInputTrace*>().size(), allowed ? 1 : 0);
        if (allowed) {
            QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
            QCOMPARE(entries().size(), 1);
            QCOMPARE(entries().front().value(u"stage"_s).toString(), u"attached"_s);
            QCOMPARE(entries().front().value(u"openingId"_s).toInt(-1), 0);
            QVERIFY(!fixture.attach());
            QCOMPARE(fixture.window->findChildren<ws::LauncherInputTrace*>().size(), 1);
        } else {
            QVERIFY(fixture.call("opened"));
            QVERIFY(entries().isEmpty());
        }
        QVERIFY(!fixture.window->isVisible());
    }

    void nativeMessagesObserveWithoutCancellingOpening()
    {
        Fixture fixture;
        QVERIFY2(fixture.valid(), qPrintable(fixture.error));
        QVERIFY(fixture.attach());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QVERIFY(fixture.call("opened"));
        QVERIFY(fixture.call("presented"));
        QVERIFY(fixture.hints->property("openPending").toBool());
        QVERIFY(!fixture.field->property("inputMethodComposing").toBool());
        QSignalSpy composing(fixture.field, SIGNAL(inputMethodComposingChanged()));
        QVERIFY(composing.isValid());
        const HWND foreground = ::GetForegroundWindow();
        const HWND hwnd = fixture.hwnd();
        QVERIFY(::IsWindow(hwnd));
        const qsizetype before = entries().size();
        const QByteArray journalBefore = journalBytes();
        ::SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
        QVERIFY(!fixture.field->property("inputMethodComposing").toBool());
        QVERIFY(fixture.hints->property("openPending").toBool());
        ::SendMessageW(hwnd, WM_KEYDOWN, VK_PROCESSKEY, 1);
        QVERIFY(!fixture.field->property("inputMethodComposing").toBool());
        QVERIFY(fixture.hints->property("openPending").toBool());
        QCOMPARE(composing.count(), 0);
        QCOMPARE(::GetForegroundWindow(), foreground);
        QVERIFY(!fixture.window->isVisible());

        // Drain any wrongly scheduled writes too: input must only touch the memory buffer.
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QCOMPARE(journalBytes(), journalBefore);
        QTRY_VERIFY_WITH_TIMEOUT(fixture.hints->property("jumping").toBool(), 5000);
        QVERIFY(!fixture.hints->property("openPending").toBool());
        QVERIFY(fixture.hints->property("openDelayElapsed").toBool());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QCOMPARE(journalBytes(), journalBefore);
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));

        QList<QJsonObject> native;
        const auto records = entries();
        for (qsizetype i = before; i < records.size(); ++i) {
            if (records[i].value(u"stage"_s).toString().startsWith(u"native-"))
                native.append(records[i]);
        }
        QCOMPARE(native.size(), 4);
        for (int i = 0; i < 4; ++i) {
            QCOMPARE(native[i].value(u"stage"_s).toString(), i % 2 ? u"native-after"_s : u"native-before"_s);
            QCOMPARE(native[i].value(u"message"_s).toInt(), int(i < 2 ? WM_IME_STARTCOMPOSITION : WM_KEYDOWN));
            const auto state = native[i].value(u"state"_s).toObject();
            QCOMPARE(state.value(u"inputMethodComposing"_s), QJsonValue(false));
            QCOMPARE(state.value(u"composing"_s), QJsonValue(false));
            QCOMPARE(state.value(u"openPending"_s), QJsonValue(true));
            if (i >= 2)
                QCOMPARE(native[i].value(u"processKey"_s), QJsonValue(true));
        }
        QCOMPARE(stageEntries(u"entered").size(), 1);
        const QString error = sequenceError(entries(), 1);
        QVERIFY2(error.isEmpty(), qPrintable(error));
    }

    void preparedOpeningIncludesNativeMessagesBeforeQmlOpened()
    {
        Fixture fixture;
        QVERIFY2(fixture.valid(), qPrintable(fixture.error));
        QVERIFY(fixture.attach());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        const qsizetype attachedCount = entries().size();
        ws::LauncherInputTrace::beginOpening(fixture.window.get());
        ::SendMessageW(fixture.hwnd(), WM_IME_STARTCOMPOSITION, 0, 0);
        QVERIFY(!fixture.field->property("inputMethodComposing").toBool());
        QVERIFY(fixture.call("opened"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QCOMPARE(entries().size(), attachedCount);
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        const auto beginnings = stageEntries(u"beginOpening");
        const auto openings = stageEntries(u"opened");
        QCOMPARE(beginnings.size(), 1);
        QCOMPARE(openings.size(), 1);
        QCOMPARE(beginnings.front().value(u"seq"_s).toInt(-1), 0);
        QCOMPARE(beginnings.front().value(u"openingId"_s).toInt(), 1);
        QCOMPARE(openings.front().value(u"openingId"_s).toInt(), 1);
        QVERIFY(beginnings.front().value(u"seq"_s).toInt() < openings.front().value(u"seq"_s).toInt());
        for (const QString& stage : {u"native-before"_s, u"native-after"_s}) {
            const auto native = stageEntries(stage);
            QCOMPARE(native.size(), 1);
            QCOMPARE(native.front().value(u"message"_s).toInt(), int(WM_IME_STARTCOMPOSITION));
            QCOMPARE(native.front().value(u"openingId"_s).toInt(), 1);
            QVERIFY(native.front().value(u"seq"_s).toInt() > 0);
            QVERIFY(native.front().value(u"seq"_s).toInt() < openings.front().value(u"seq"_s).toInt());
        }
        const QString error = sequenceError(entries(), 1);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        // A later opening without native preparation must allocate a fresh identity.
        QVERIFY(fixture.call("opened"));
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QCOMPARE(stageEntries(u"opened").size(), 2);
        QCOMPARE(stageEntries(u"opened").back().value(u"openingId"_s).toInt(), 2);
        const QString secondError = sequenceError(entries(), 2);
        QVERIFY2(secondError.isEmpty(), qPrintable(secondError));
    }

    void recordBudgetStopsAt512()
    {
        Fixture fixture;
        QVERIFY2(fixture.valid(), qPrintable(fixture.error));
        QVERIFY(fixture.attach());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QVERIFY(fixture.call("opened"));
        for (int i = 0; i < 300; ++i)
            ::SendMessageW(fixture.hwnd(), WM_IME_NOTIFY, IMN_CHANGECANDIDATE, 0);
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QList<QJsonObject> openingRecords;
        for (const auto& record : entries()) {
            if (record.value(u"openingId"_s).toInt() == 1)
                openingRecords.append(record);
        }
        QCOMPARE(openingRecords.size(), 512);
        QCOMPARE(openingRecords.back().value(u"stage"_s).toString(), u"trace-limit"_s);
        QCOMPARE(openingRecords.back().value(u"seq"_s).toInt(), 511);
        const QString error = sequenceError(openingRecords, 1);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        const QByteArray atLimit = journalBytes();
        for (int i = 0; i < 10; ++i)
            ::SendMessageW(fixture.hwnd(), WM_IME_NOTIFY, IMN_CHANGECANDIDATE, 0);
        QVERIFY(fixture.field->setProperty("readOnly", true));
        QVERIFY(fixture.window->setProperty("keysRouted", false));
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QCOMPARE(journalBytes(), atLimit);
    }

    void inputMethodRecordsOnlyLengthsAndAttributeTypes()
    {
        Fixture fixture;
        QVERIFY2(fixture.valid(), qPrintable(fixture.error));
        QVERIFY(fixture.attach());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QVERIFY(fixture.call("opened"));
        const QString preedit = u"PrivatePreedit_候选正文"_s;
        const QString commit = u"PrivateCommit_提交正文"_s;
        const QString payload = u"PrivateAttribute_属性正文"_s;
        const QList<QInputMethodEvent::Attribute> attributes {
            {QInputMethodEvent::Language, 0, int(preedit.size()), payload},
            {QInputMethodEvent::Cursor, 2, 1, {}}};
        QInputMethodEvent input(preedit, attributes);
        input.setCommitString(commit);
        QCoreApplication::sendEvent(fixture.field, &input);
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        const auto inputRecords = stageEntries(u"qt-input-method");
        QCOMPARE(inputRecords.size(), 1);
        const auto record = inputRecords.front();
        QCOMPARE(record.value(u"target"_s).toString(), u"field"_s);
        QCOMPARE(record.value(u"preeditLength"_s).toInteger(), preedit.size());
        QCOMPARE(record.value(u"commitLength"_s).toInteger(), commit.size());
        const QJsonArray types = record.value(u"attributes"_s).toArray();
        QCOMPARE(types, (QJsonArray {int(QInputMethodEvent::Language), int(QInputMethodEvent::Cursor)}));
        // Sending the event must still reach TextInput: the observer does not consume it.
        QCOMPARE(fixture.field->property("text").toString(), commit);
        QVERIFY(fixture.field->property("inputMethodComposing").toBool());
        const auto states = stageEntries(u"state");
        QVERIFY(!states.isEmpty());
        QCOMPARE(states.back().value(u"state"_s).toObject().value(u"preeditLength"_s).toInteger(), preedit.size());
        for (const auto& file : ws::diagnostics::current()->snapshot()) {
            QVERIFY(!file.bytes.contains(preedit.toUtf8()));
            QVERIFY(!file.bytes.contains(commit.toUtf8()));
            QVERIFY(!file.bytes.contains(payload.toUtf8()));
            QVERIFY(!file.bytes.contains("PrivatePreedit"));
            QVERIFY(!file.bytes.contains("PrivateCommit"));
            QVERIFY(!file.bytes.contains("PrivateAttribute"));
        }
        const QString error = sequenceError(entries(), 1);
        QVERIFY2(error.isEmpty(), qPrintable(error));
    }

    void stateNotificationsAndOpeningBoundaries()
    {
        Fixture fixture;
        QVERIFY2(fixture.valid(), qPrintable(fixture.error));
        QVERIFY(fixture.attach());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QVERIFY(fixture.call("opened"));
        QVERIFY(fixture.call("presented"));
        QVERIFY(fixture.field->setProperty("readOnly", true));
        QVERIFY(fixture.window->setProperty("keysRouted", false));
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        const auto states = stageEntries(u"state");
        bool sawReadOnly = false;
        bool sawKeysElsewhere = false;
        for (const auto& record : states) {
            const auto state = record.value(u"state"_s).toObject();
            sawReadOnly |= state.value(u"readOnly"_s) == QJsonValue(true);
            sawKeysElsewhere |= state.value(u"keysRouted"_s) == QJsonValue(false)
                && state.value(u"listening"_s) == QJsonValue(false);
        }
        QVERIFY(sawReadOnly);
        QVERIFY(sawKeysElsewhere);
        const auto records = entries();
        QVERIFY(!records.isEmpty());
        QCOMPARE(records.back().value(u"stage"_s).toString(), u"closed"_s);
        const auto closed = records.back().value(u"state"_s).toObject();
        QCOMPARE(closed.value(u"openPending"_s), QJsonValue(false));
        QCOMPARE(closed.value(u"jumping"_s), QJsonValue(false));
        const qsizetype closedCount = records.size();
        ::SendMessageW(fixture.hwnd(), WM_IME_STARTCOMPOSITION, 0, 0);
        ::SendMessageW(fixture.hwnd(), WM_KEYDOWN, VK_PROCESSKEY, 1);
        QVERIFY(fixture.field->setProperty("readOnly", false));
        QVERIFY(fixture.window->setProperty("keysRouted", true));
        QInputMethodEvent input(u"AfterClosedPrivate"_s, {});
        QCoreApplication::sendEvent(fixture.field, &input);
        QCOMPARE(entries().size(), closedCount);
        QInputMethodEvent clear;
        QCoreApplication::sendEvent(fixture.field, &clear);
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        QCOMPARE(entries().size(), closedCount);
        QVERIFY(fixture.call("opened"));
        QVERIFY(fixture.call("closed"));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
        const auto openings = stageEntries(u"opened");
        QCOMPARE(openings.size(), 2);
        QCOMPARE(openings[0].value(u"openingId"_s).toInt(), 1);
        QCOMPARE(openings[1].value(u"openingId"_s).toInt(), 2);
        const auto beginnings = stageEntries(u"beginOpening");
        QCOMPARE(beginnings.size(), 2);
        QCOMPARE(beginnings[1].value(u"seq"_s).toInt(-1), 0);
        QVERIFY(openings[1].value(u"seq"_s).toInt() > beginnings[1].value(u"seq"_s).toInt());
        for (int opening : {1, 2}) {
            const QString error = sequenceError(entries(), opening);
            QVERIFY2(error.isEmpty(), qPrintable(error));
        }
    }

private:
    std::unique_ptr<QTemporaryDir> m_temp;
    QByteArray m_environment;
    bool m_environmentWasSet = false;
};

QTEST_MAIN(LauncherInputTraceTest)
#include "tst_launcherinputtrace.moc"
