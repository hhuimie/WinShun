#include "LauncherInputTrace.h"

#include "DiagnosticLog.h"
#include "platform/InputMode.h"

#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThreadPool>

#include <utility>

#include <commctrl.h>
#include <imm.h>

using namespace Qt::StringLiterals;

namespace ws {
namespace {
constexpr UINT_PTR kTraceSubclass = 0x574A; // WJ; separate from the existing window observers
constexpr int kMaxRecords = 512;
}

bool LauncherInputTrace::attach(QQuickWindow* window, QQuickItem* field, QObject* hints, QObject* launcher, bool isolatedProfile)
{
    if (!isolatedProfile || qEnvironmentVariableIntValue("WINSHUN_IME_TRACE") != 1)
        return false;
    if (!window || !field || !hints || !launcher) {
        diagnostics::record(u"launcher-input-trace-unavailable"_s, {{u"reason"_s, u"qml-target"_s}});
        return false;
    }
    if (window->findChild<LauncherInputTrace*>())
        return false;
    auto* trace = new LauncherInputTrace(window, field, hints, launcher);
    if (!QObject::connect(hints, SIGNAL(openTrace(QString)), trace, SLOT(note(QString)))
        || !hints->setProperty("traceOpen", true)) {
        delete trace;
        diagnostics::record(u"launcher-input-trace-unavailable"_s, {{u"reason"_s, u"qml-interface"_s}});
        return false;
    }
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!::SetWindowSubclass(hwnd, &LauncherInputTrace::windowProc, kTraceSubclass, reinterpret_cast<DWORD_PTR>(trace))) {
        hints->setProperty("traceOpen", false);
        delete trace;
        diagnostics::record(u"launcher-input-trace-unavailable"_s, {{u"reason"_s, u"window-subclass"_s}});
        return false;
    }
    trace->m_hwnd = hwnd;
    trace->m_clock.start();
    trace->m_watching = true;
    trace->record(u"attached"_s);
    trace->m_watching = false;
    trace->flush();
    return true;
}

void LauncherInputTrace::beginOpening(QQuickWindow* window)
{
    if (auto* trace = window ? window->findChild<LauncherInputTrace*>() : nullptr) {
        trace->begin();
        trace->m_prepared = true;
    }
}

void LauncherInputTrace::inputModeApplied(QQuickWindow* window, const win::LettersSwitch& mode, bool wasPending, bool guard, int retries)
{
    if (auto* trace = window ? window->findChild<LauncherInputTrace*>() : nullptr; trace && trace->m_watching) {
        const auto state = [](const win::InputMode& input) {
            return QJsonObject {{u"open"_s, input.open}, {u"native"_s, (input.conversion & IME_CMODE_NATIVE) != 0},
                {u"fullShape"_s, (input.conversion & IME_CMODE_FULLSHAPE) != 0}};
        };
        trace->record(u"input-mode-applied"_s, {{u"wasPending"_s, wasPending}, {u"guard"_s, guard},
            {u"retries"_s, retries}, {u"changed"_s, mode.changed}, {u"before"_s, state(mode.before)}, {u"after"_s, state(mode.after)}});
    }
}

LauncherInputTrace::LauncherInputTrace(QQuickWindow* window, QQuickItem* field, QObject* hints, QObject* launcher)
    : QObject(window), m_window(window), m_field(field), m_hints(hints), m_launcher(launcher)
{
    window->installEventFilter(this);
    field->installEventFilter(this);
    watchProperties(field, {"inputMethodComposing", "preeditText", "text", "readOnly", "activeFocus"});
    watchProperties(hints, {"openPending", "composing", "jumping", "openPresented", "openDelayElapsed", "listening"});
    watchProperties(launcher, {"keysRouted"});
    connect(window, &QWindow::activeChanged, this, &LauncherInputTrace::stateChanged);
    connect(window, &QWindow::visibleChanged, this, [this](bool visible) {
        record(u"visibility"_s);
        if (!visible && !m_prepared) {
            m_watching = false;
            m_deadline.stop();
            flush();
        }
    });
    connect(qGuiApp, &QGuiApplication::focusObjectChanged, this, &LauncherInputTrace::stateChanged);
    m_deadline.setSingleShot(true);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        record(u"trace-timeout"_s);
        m_watching = false;
        m_prepared = false;
        flush();
    });
}

LauncherInputTrace::~LauncherInputTrace()
{
    flush();
    if (m_hwnd && ::IsWindow(m_hwnd))
        ::RemoveWindowSubclass(m_hwnd, &LauncherInputTrace::windowProc, kTraceSubclass);
}

void LauncherInputTrace::watchProperties(QObject* object, std::initializer_list<const char*> names)
{
    const QMetaMethod slot = metaObject()->method(metaObject()->indexOfSlot("stateChanged()"));
    for (const char* name : names) {
        const int index = object->metaObject()->indexOfProperty(name);
        if (index < 0)
            continue;
        const QMetaProperty property = object->metaObject()->property(index);
        if (property.hasNotifySignal())
            QObject::connect(object, property.notifySignal(), this, slot);
    }
}

void LauncherInputTrace::note(const QString& stage)
{
    if (stage == u"opened") {
        if (!m_prepared || !m_watching)
            begin();
        m_prepared = false;
    }
    record(stage);
    if (stage == u"closed") {
        m_watching = false;
        m_prepared = false;
        m_deadline.stop();
        flush();
    }
}

void LauncherInputTrace::begin()
{
    flush();
    m_records.reserve(kMaxRecords);
    ++m_opening;
    m_sequence = 0;
    m_clock.start();
    m_watching = true;
    m_deadline.start(15000);
    record(u"beginOpening"_s);
}

void LauncherInputTrace::flush()
{
    if (m_records.empty())
        return;
    auto records = std::exchange(m_records, {});
    if (auto journal = diagnostics::current()) {
        // A slow log must not turn repeated openings into an unbounded queue.
        if (m_writing->exchange(true)) {
            ++m_droppedBatches;
            return;
        }
        records.front().insert(u"droppedBatches"_s, std::exchange(m_droppedBatches, 0));
        QThreadPool::globalInstance()->start([journal = std::move(journal), records = std::move(records), writing = m_writing] {
            try {
                for (const auto& details : records)
                    journal->append(u"launcher-input-trace"_s, details);
            } catch (...) { // diagnostic I/O must not terminate the application
            }
            writing->store(false);
        });
    }
}

void LauncherInputTrace::stateChanged()
{
    record(u"state"_s);
}

QJsonObject LauncherInputTrace::snapshot() const
{
    QJsonObject state {{u"window"_s, QString::number(reinterpret_cast<quintptr>(m_hwnd), 16)},
        {u"active"_s, m_window->isActive()}, {u"visible"_s, m_window->isVisible()},
        {u"foreground"_s, ::GetForegroundWindow() == m_hwnd},
        {u"focusObjectIsField"_s, QGuiApplication::focusObject() == m_field.data()}};
    if (m_field) {
        for (const char* name : {"readOnly", "activeFocus", "inputMethodComposing"})
            state.insert(QString::fromLatin1(name), m_field->property(name).toBool());
        state.insert(u"textLength"_s, m_field->property("text").toString().size());
        state.insert(u"preeditLength"_s, m_field->property("preeditText").toString().size());
    }
    if (m_hints) {
        for (const char* name : {"openPending", "composing", "jumping", "openPresented", "openDelayElapsed", "listening", "hasRows"})
            state.insert(QString::fromLatin1(name), m_hints->property(name).toBool());
        state.insert(u"openDelayMs"_s, m_hints->property("openDelayMs").toInt());
    }
    if (m_launcher)
        state.insert(u"keysRouted"_s, m_launcher->property("keysRouted").toBool());
    return state;
}

void LauncherInputTrace::record(const QString& stage, QJsonObject details)
{
    if (!m_watching)
        return;
    details.insert(u"state"_s, snapshot());
    details.insert(u"stage"_s, m_sequence == kMaxRecords - 1 ? u"trace-limit"_s : stage);
    details.insert(u"openingId"_s, m_opening);
    details.insert(u"seq"_s, m_sequence++);
    details.insert(u"us"_s, m_clock.nsecsElapsed() / 1000);
    m_records.push_back(std::move(details));
    if (m_sequence >= kMaxRecords) {
        m_watching = false;
        m_deadline.stop();
        flush();
    }
}

bool LauncherInputTrace::eventFilter(QObject* watched, QEvent* event)
{
    if (!m_watching)
        return false;
    const QString target = watched == m_field ? u"field"_s : u"window"_s;
    if (event->type() == QEvent::InputMethod) {
        const auto* input = static_cast<QInputMethodEvent*>(event);
        QJsonArray attributes;
        for (const auto& attribute : input->attributes())
            attributes.append(int(attribute.type));
        record(u"qt-input-method"_s, {{u"target"_s, target},
            {u"preeditLength"_s, input->preeditString().size()}, {u"commitLength"_s, input->commitString().size()},
            {u"attributes"_s, attributes}});
    } else if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
        const auto* key = static_cast<QKeyEvent*>(event);
        const bool modifier = key->key() == Qt::Key_Shift || key->key() == Qt::Key_Control
            || key->key() == Qt::Key_Alt || key->key() == Qt::Key_Meta;
        record(u"qt-key"_s, {{u"target"_s, target}, {u"press"_s, event->type() == QEvent::KeyPress},
            {u"modifier"_s, modifier}, {u"repeat"_s, key->isAutoRepeat()}, {u"processKey"_s, key->nativeVirtualKey() == VK_PROCESSKEY}});
    } else if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
        record(u"qt-focus"_s, {{u"target"_s, target}, {u"in"_s, event->type() == QEvent::FocusIn}});
    }
    return false;
}

LRESULT CALLBACK LauncherInputTrace::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR data)
{
    auto* trace = reinterpret_cast<LauncherInputTrace*>(data);
    if (message == WM_NCDESTROY) {
        ::RemoveWindowSubclass(hwnd, &LauncherInputTrace::windowProc, kTraceSubclass);
        trace->m_hwnd = nullptr;
        return ::DefSubclassProc(hwnd, message, wParam, lParam);
    }
    QJsonObject details;
    bool observed = trace->m_watching;
    switch (message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
        details.insert(u"processKey"_s, wParam == VK_PROCESSKEY);
        details.insert(u"modifier"_s, wParam == VK_SHIFT || wParam == VK_CONTROL || wParam == VK_MENU
            || wParam == VK_LWIN || wParam == VK_RWIN || (wParam >= VK_LSHIFT && wParam <= VK_RMENU));
        details.insert(u"repeat"_s, (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && (lParam & (LPARAM{1} << 30)) != 0);
        break;
    case WM_IME_SETCONTEXT:
        details.insert(u"enabled"_s, wParam != FALSE);
        break;
    case WM_IME_COMPOSITION:
        details.insert(u"compositionFlags"_s, qint64(lParam));
        break;
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_ENDCOMPOSITION:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        break;
    case WM_IME_NOTIFY:
        observed = observed && (wParam == IMN_OPENCANDIDATE || wParam == IMN_CHANGECANDIDATE
            || wParam == IMN_CLOSECANDIDATE || wParam == IMN_SETOPENSTATUS || wParam == IMN_SETCONVERSIONMODE);
        details.insert(u"candidateNotice"_s, qint64(wParam));
        break;
    default:
        observed = false;
        break;
    }
    const int opening = trace->m_opening;
    if (observed) {
        details.insert(u"message"_s, int(message));
        details.insert(u"messageTime"_s, qint64(::GetMessageTime()));
        trace->record(u"native-before"_s, details);
    }
    const QPointer<LauncherInputTrace> guard(trace);
    const LRESULT result = ::DefSubclassProc(hwnd, message, wParam, lParam);
    if (observed && guard && trace->m_opening == opening)
        trace->record(u"native-after"_s, details);
    return result;
}

} // namespace ws
