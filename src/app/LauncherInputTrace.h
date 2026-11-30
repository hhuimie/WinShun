#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <initializer_list>
#include <memory>
#include <vector>
#include <windows.h>

QT_BEGIN_NAMESPACE
class QQuickItem;
class QQuickWindow;
QT_END_NAMESPACE

namespace ws {
namespace win { struct LettersSwitch; }

// Opt-in observation of an isolated launcher's own input. No text or key identities.
class LauncherInputTrace : public QObject {
    Q_OBJECT
public:
    static bool attach(QQuickWindow* window, QQuickItem* field, QObject* hints, QObject* launcher, bool isolatedProfile);
    static void beginOpening(QQuickWindow* window);
    static void inputModeApplied(QQuickWindow* window, const win::LettersSwitch& mode, bool wasPending, bool guard, int retries);
    ~LauncherInputTrace() override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void note(const QString& stage);
    void stateChanged();

private:
    LauncherInputTrace(QQuickWindow* window, QQuickItem* field, QObject* hints, QObject* launcher);
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data);
    void watchProperties(QObject* object, std::initializer_list<const char*> names);
    void record(const QString& stage, QJsonObject details = {});
    QJsonObject snapshot() const;
    void begin();
    void flush();

    QQuickWindow* m_window;
    QPointer<QQuickItem> m_field;
    QPointer<QObject> m_hints;
    QPointer<QObject> m_launcher;
    HWND m_hwnd = nullptr;
    QElapsedTimer m_clock;
    QTimer m_deadline;
    int m_opening = 0;
    int m_sequence = 0;
    bool m_watching = false;
    bool m_prepared = false;
    std::vector<QJsonObject> m_records;
    std::shared_ptr<std::atomic<bool>> m_writing = std::make_shared<std::atomic<bool>>(false);
    int m_droppedBatches = 0;
};

} // namespace ws
