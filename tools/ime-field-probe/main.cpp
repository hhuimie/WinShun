#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <imm.h>
#include <msctf.h>
#include <tlhelp32.h>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaProperty>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <cstdio>
#include <iterator>
#include <memory>
using namespace Qt::StringLiterals;

class Recorder final : public QObject {
    Q_OBJECT
public:
    QPointer<QQuickItem> field;
    QQuickWindow *window = nullptr;
    HWND qtHwnd = nullptr, nativeEdit = nullptr, nativeHost = nullptr;
    QJsonArray events;
    QElapsedTimer clock;
    int dropped = 0, nativeMessages = 0, qtMessages = 0;
    bool nativeComposing = false;
    LONG nativePreeditBytes = 0;
    Recorder() { clock.start(); }
    void add(const QString &kind, const QString &source, QJsonObject data = {}) {
        if (events.size() >= 4096) { ++dropped; return; }
        data.insert(u"event"_s, kind); data.insert(u"source"_s, source);
        data.insert(u"elapsedMs"_s, clock.elapsed()); events.append(data);
    }
    bool attach(QQuickItem *item) {
        field = item; item->installEventFilter(this);
        const char *properties[] = {"text", "preeditText", "inputMethodComposing", "readOnly", "focus", "activeFocus"};
        const auto slot = metaObject()->method(metaObject()->indexOfSlot("snapshot()"));
        for (const char *name : properties) {
            const int index = item->metaObject()->indexOfProperty(name);
            if (index < 0) return false;
            const auto p = item->metaObject()->property(index);
            if (!p.hasNotifySignal() || !QObject::connect(item, p.notifySignal(), this, slot)) return false;
        }
        connect(window, &QWindow::activeChanged, this, &Recorder::snapshot);
        return true;
    }
    void nativeState() {
        if (!nativeEdit) return;
        const HIMC context = ImmGetContext(nativeEdit);
        add(u"state"_s, u"ownnativeEDIT"_s, {
            {u"textLength"_s, GetWindowTextLengthW(nativeEdit)}, {u"preeditBytes"_s, int(nativePreeditBytes)},
            {u"composing"_s, nativeComposing}, {u"readOnly"_s, bool(GetWindowLongPtrW(nativeEdit, GWL_STYLE) & ES_READONLY)},
            {u"acceptsInputMethod"_s, context != nullptr}, {u"focus"_s, GetFocus() == nativeEdit},
            {u"windowActive"_s, GetActiveWindow() == nativeHost}});
        if (context) ImmReleaseContext(nativeEdit, context);
    }
    void ime(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message != WM_IME_STARTCOMPOSITION && message != WM_IME_COMPOSITION &&
            message != WM_IME_ENDCOMPOSITION && message != WM_IME_SETCONTEXT) return;
        const bool native = hwnd == nativeEdit;
        native ? ++nativeMessages : ++qtMessages;
        QJsonObject data{{u"message"_s, int(message)}};
        if (message == WM_IME_COMPOSITION) {
            data.insert(u"flags"_s, qint64(quint32(lParam)));
            const HIMC context = ImmGetContext(hwnd);
            data.insert(u"contextAvailable"_s, context != nullptr);
            if (context) {
                if (lParam & GCS_COMPSTR) {
                    const LONG bytes = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
                    data.insert(u"preeditBytes"_s, int(bytes)); if (native) nativePreeditBytes = bytes;
                }
                if (lParam & GCS_RESULTSTR)
                    data.insert(u"commitBytes"_s, int(ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0)));
                ImmReleaseContext(hwnd, context);
            }
        }
        if (message == WM_IME_SETCONTEXT) {
            data.insert(u"active"_s, wParam != 0); data.insert(u"uiFlags"_s, qint64(quint32(lParam)));
        }
        if (native && message == WM_IME_STARTCOMPOSITION) nativeComposing = true;
        if (native && message == WM_IME_ENDCOMPOSITION) { nativeComposing = false; nativePreeditBytes = 0; }
        add(u"nativeIme"_s, native ? u"ownnativeEDIT"_s : u"ownQtwindow"_s, data);
    }
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == field && event->type() == QEvent::InputMethod) {
            const auto *ime = static_cast<QInputMethodEvent *>(event);
            add(u"qtInputMethod"_s, u"probeField"_s, {
                {u"preeditLength"_s, ime->preeditString().size()}, {u"commitLength"_s, ime->commitString().size()}});
        }
        return false;
    }
public slots:
    void snapshot() {
        if (!field) return;
        add(u"state"_s, u"probeField"_s, {
            {u"textLength"_s, field->property("text").toString().size()},
            {u"preeditLength"_s, field->property("preeditText").toString().size()},
            {u"composing"_s, field->property("inputMethodComposing").toBool()},
            {u"readOnly"_s, field->property("readOnly").toBool()},
            {u"acceptsInputMethod"_s, field->flags().testFlag(QQuickItem::ItemAcceptsInputMethod)},
            {u"focus"_s, field->hasFocus()}, {u"activeFocus"_s, field->hasActiveFocus()},
            {u"windowActive"_s, window->isActive()},
            {u"focusWindowIsTarget"_s, QGuiApplication::focusWindow() == window},
            {u"focusObjectIsField"_s, QGuiApplication::focusObject() == field.data()},
            {u"nativeFocusIsTarget"_s, qtHwnd && GetFocus() == qtHwnd}});
    }
};

static LRESULT CALLBACK observe(HWND hwnd, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto *rec = reinterpret_cast<Recorder *>(ref);
    rec->ime(hwnd, message, wp, lp);
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, observe, id);
        if (hwnd == rec->qtHwnd) rec->qtHwnd = nullptr;
        if (hwnd == rec->nativeEdit) rec->nativeEdit = nullptr;
    }
    const LRESULT result = DefSubclassProc(hwnd, message, wp, lp);
    if (hwnd == rec->nativeEdit && (message == WM_SETFOCUS || message == WM_KILLFOCUS ||
        message == WM_IME_STARTCOMPOSITION || message == WM_IME_COMPOSITION || message == WM_IME_ENDCOMPOSITION)) rec->nativeState();
    return result;
}

static LRESULT CALLBACK hostProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(hwnd, GWLP_USERDATA,
        reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams));
    auto *rec = reinterpret_cast<Recorder *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (rec) {
        if (message == WM_CLOSE) QGuiApplication::quit();
        if (message == WM_COMMAND && reinterpret_cast<HWND>(lp) == rec->nativeEdit && HIWORD(wp) == EN_CHANGE) rec->nativeState();
        if (message == WM_SIZE && rec->nativeEdit) MoveWindow(rec->nativeEdit, 24, 24, qMax(48, int(LOWORD(lp)) - 48), 44, TRUE);
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

struct TsfPrewarm {
    ITfThreadMgr *manager = nullptr;
    bool active = false;
    HRESULT start() {
        HRESULT hr = CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&manager));
        if (SUCCEEDED(hr)) { TfClientId id = TF_CLIENTID_NULL; hr = manager->Activate(&id); active = SUCCEEDED(hr); }
        return hr;
    }
    HRESULT stop() {
        HRESULT hr = S_OK;
        if (active) { hr = manager->Deactivate(); active = false; }
        if (manager) { manager->Release(); manager = nullptr; }
        return hr;
    }
    ~TsfPrewarm() { stop(); }
};

static bool save(QFile &file, const QByteArray &bytes) {
    const bool ok = file.write(bytes) == bytes.size() && file.flush();
    file.close(); return ok;
}

static bool deployedRuntimeIsLocal() {
    const HANDLE modules = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (modules == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry{}; entry.dwSize = sizeof(entry);
    const QString prefix = QDir::cleanPath(QCoreApplication::applicationDirPath()) + u"/"_s;
    bool core = false, platform = false, local = true;
    if (!Module32FirstW(modules, &entry)) { CloseHandle(modules); return false; }
    do {
        const QString name = QString::fromWCharArray(entry.szModule).toLower();
        const bool qtLibrary = name.startsWith(u"qt6"_s) && name.endsWith(u".dll"_s);
        const bool plugin = name == u"qwindows.dll"_s || name.endsWith(u"plugin.dll"_s);
        if (qtLibrary || plugin) {
            const QString loaded = QDir::fromNativeSeparators(QString::fromWCharArray(entry.szExePath));
            local &= QDir::cleanPath(loaded).startsWith(prefix, Qt::CaseInsensitive);
            core |= name == u"qt6core.dll"_s;
            platform |= name == u"qwindows.dll"_s;
        }
    } while (Module32NextW(modules, &entry));
    const DWORD error = GetLastError();
    CloseHandle(modules);
    return local && core && platform && error == ERROR_NO_MORE_FILES;
}

static int selfTest(Recorder &rec, QJsonArray &checks, bool verifyDeployed) {
    bool passed = true;
    auto check = [&](const QString &name, bool ok) {
        checks.append(QJsonObject{{u"name"_s, name}, {u"passed"_s, ok}}); passed &= ok;
    };
    const QString preedit = u"probe-private-preedit-72f1"_s, commit = u"probe-private-commit-93a2"_s;
    const wchar_t nativeText[] = L"probe-private-native-14b3";
    check(u"controls_available_initially_editable"_s, rec.field && IsWindow(rec.nativeEdit) &&
        !rec.field->property("readOnly").toBool() && rec.field->isEnabled() &&
        rec.field->flags().testFlag(QQuickItem::ItemAcceptsInputMethod) && IsWindowEnabled(rec.nativeEdit) &&
        !(GetWindowLongPtrW(rec.nativeEdit, GWL_STYLE) & ES_READONLY) &&
        rec.field->property("text").toString().isEmpty() && GetWindowTextLengthW(rec.nativeEdit) == 0);
    QInputMethodEvent composing(preedit, {});
    QGuiApplication::sendEvent(rec.field, &composing);
    check(u"qt_preedit_delivered"_s, rec.field->property("preeditText").toString() == preedit && rec.field->property("inputMethodComposing").toBool());
    QInputMethodEvent committed; committed.setCommitString(commit);
    QGuiApplication::sendEvent(rec.field, &committed);
    check(u"qt_commit_delivered"_s, rec.field->property("text").toString() == commit && rec.field->property("preeditText").toString().isEmpty());
    const bool set = SetWindowTextW(rec.nativeEdit, nativeText);
    check(u"native_edit_text_length"_s, set && GetWindowTextLengthW(rec.nativeEdit) == int(std::size(nativeText) - 1));
    for (HWND hwnd : {rec.nativeEdit, rec.qtHwnd}) {
        SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
        SendMessageW(hwnd, WM_IME_COMPOSITION, 0, 0);
        SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
        SendMessageW(hwnd, WM_IME_SETCONTEXT, FALSE, 0);
    }
    check(u"own_native_messages_observed"_s, rec.nativeMessages >= 4 && rec.qtMessages >= 4);
    bool preeditLogged = false, commitLogged = false;
    for (const auto &entry : rec.events) {
        const auto e = entry.toObject();
        if (e.value(u"event"_s) == u"qtInputMethod"_s) {
            preeditLogged |= e.value(u"preeditLength"_s).toInteger() == preedit.size();
            commitLogged |= e.value(u"commitLength"_s).toInteger() == commit.size();
        }
    }
    check(u"qt_input_method_lengths_observed"_s, preeditLogged && commitLogged);
    const QByteArray log = QJsonDocument(rec.events).toJson(QJsonDocument::Compact);
    check(u"log_excludes_sensitive_test_text"_s, !log.contains(preedit.toUtf8()) && !log.contains(commit.toUtf8()) && !log.contains("probe-private-native-14b3"));
    check(u"self_test_windows_hidden_inactive"_s, !rec.window->isVisible() && !rec.window->isActive() &&
        !IsWindowVisible(rec.nativeHost) && GetActiveWindow() != rec.nativeHost && GetFocus() != rec.nativeEdit);
    Recorder budget;
    for (int i = 0; i < 5000; ++i) budget.add(u"budget"_s, u"self-test"_s);
    check(u"record_budget_is_bounded"_s, budget.events.size() == 4096 && budget.dropped == 904);
    if (verifyDeployed) check(u"deployed_qt_libraries_and_plugins_are_local"_s, deployedRuntimeIsLocal());
    return passed ? 0 : 1;
}

int main(int argc, char **argv) {
    // Keep Qt-generated disk caches out of the host profile.
    QCoreApplication::setAttribute(Qt::AA_DisableShaderDiskCache);
    if (!qputenv("QML_DISABLE_DISK_CACHE", "1") || !qputenv("QSG_RHI_SHADER_DISK_CACHE", "0")) {
        std::fputs("Cannot disable disk caches.\n", stderr); return 2;
    }
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(u"WinShunImeProbe"_s);
    QCommandLineParser parser;
    parser.addOption({u"output"_s, u"Required output directory"_s, u"directory"_s});
    parser.addOption({u"self-test"_s, u"Test hidden controls without system input"_s});
    parser.addOption({u"verify-deployed"_s, u"Require loaded Qt libraries and plugins beside the executable (self-test only)"_s});
    parser.addOption({u"tsf-prewarm"_s, u"Activate a TSF thread manager once before showing windows"_s});
    if (!parser.parse(app.arguments()) || !parser.positionalArguments().isEmpty() ||
        parser.values(u"output"_s).size() != 1 || parser.value(u"output"_s).isEmpty()) {
        std::fputs("Usage: WinShunImeProbe --output <directory> [--tsf-prewarm] [--self-test]\n", stderr); return 2;
    }
    const bool test = parser.isSet(u"self-test"_s), prewarm = parser.isSet(u"tsf-prewarm"_s);
    const bool verifyDeployed = parser.isSet(u"verify-deployed"_s);
    if (verifyDeployed && !test) return 2;
    const QString mode = prewarm ? u"tsf-prewarm"_s : u"default-qt"_s;
    QDir output(parser.value(u"output"_s));
    QFile eventsFile(output.filePath(u"events.jsonl"_s)), testFile(output.filePath(u"self-test.json"_s));
    if (QFileInfo::exists(eventsFile.fileName()) || QFileInfo::exists(testFile.fileName()) || !output.mkpath(u"."_s) ||
        !eventsFile.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        (test && !testFile.open(QIODevice::WriteOnly | QIODevice::NewOnly))) {
        std::fputs("Output unavailable or reserved files already exist.\n", stderr); return 2;
    }
    Recorder rec;
    QJsonArray checks;
    auto fail = [&](const QString &stage) { rec.add(u"failure"_s, u"probe"_s, {{u"stage"_s, stage}}); return 1; };
    int result = 0;
    {
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl(u"qrc:/Probe.qml"_s));
        std::unique_ptr<QObject> root;
        TsfPrewarm tsf;
        HWND native = nullptr;
        auto run = [&]() -> int {
            HANDLE token = nullptr; TOKEN_ELEVATION elevation{}; DWORD size = 0;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return fail(u"process_token"_s);
            const bool queried = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
            CloseHandle(token);
            if (!queried) return fail(u"token_elevation"_s);
            rec.add(u"metadata"_s, u"probe"_s, {{u"qtVersion"_s, QString::fromLatin1(qVersion())},
                {u"mode"_s, mode}, {u"pid"_s, QCoreApplication::applicationPid()}, {u"elevated"_s, elevation.TokenIsElevated != 0},
                {u"QT_IM_MODULE_set"_s, qEnvironmentVariableIsSet("QT_IM_MODULE")},
                {u"QT_IM_MODULES_set"_s, qEnvironmentVariableIsSet("QT_IM_MODULES")},
                {u"QT_QPA_PLATFORM_set"_s, qEnvironmentVariableIsSet("QT_QPA_PLATFORM")}});
            if (QGuiApplication::platformName() != u"windows"_s) return fail(u"windows_platform_required"_s);
            root.reset(component.create());
            rec.window = qobject_cast<QQuickWindow *>(root.get());
            if (!rec.window) return fail(u"qml_window"_s);
            rec.window->setProperty("modeLabel", prewarm ? u"TSF 预热"_s : u"默认 Qt"_s);
            rec.window->setTitle(u"WinShun IME Probe · Qt Quick · "_s + (prewarm ? u"TSF 预热"_s : u"默认 Qt"_s));
            auto *field = root->findChild<QQuickItem *>(u"probeField"_s);
            if (!field || !rec.attach(field)) return fail(u"qml_field_notifications"_s);
            rec.qtHwnd = reinterpret_cast<HWND>(rec.window->winId());
            if (!rec.qtHwnd || !SetWindowSubclass(rec.qtHwnd, observe, 1, reinterpret_cast<DWORD_PTR>(&rec))) return fail(u"qt_subclass"_s);
            WNDCLASSW wc{}; wc.lpfnWndProc = hostProc; wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"WinShunImeProbe.Native"; wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32513));
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
            if (!RegisterClassW(&wc)) return fail(u"native_class"_s);
            const QString title = u"WinShun IME Probe · Native EDIT · "_s + (prewarm ? u"TSF 预热"_s : u"默认 Qt"_s);
            native = CreateWindowExW(0, wc.lpszClassName, reinterpret_cast<LPCWSTR>(title.utf16()), WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT, CW_USEDEFAULT, 560, 180, nullptr, nullptr, wc.hInstance, &rec);
            if (!native) return fail(u"native_window"_s);
            rec.nativeHost = native;
            rec.nativeEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                24, 24, 480, 44, native, nullptr, wc.hInstance, nullptr);
            if (!rec.nativeEdit || !SetWindowSubclass(rec.nativeEdit, observe, 1, reinterpret_cast<DWORD_PTR>(&rec))) return fail(u"edit_subclass"_s);
            if (prewarm) {
                const HRESULT hr = tsf.start();
                rec.add(u"tsfPrewarm"_s, u"probe"_s, {{u"hresult"_s, qint64(hr)}, {u"active"_s, tsf.active}});
                if (FAILED(hr)) return fail(u"tsf_prewarm"_s);
            }
            rec.snapshot(); rec.nativeState();
            if (test) return selfTest(rec, checks, verifyDeployed);
            QObject::connect(&app, &QGuiApplication::lastWindowClosed, &app, &QGuiApplication::quit);
            rec.window->show(); ShowWindow(native, SW_SHOWNORMAL);
            return app.exec();
        };
        result = run();
        if (native && IsWindow(native)) DestroyWindow(native);
        root.reset(); rec.window = nullptr;
        if (FAILED(tsf.stop())) result = fail(u"tsf_deactivate"_s);
    }
    if (rec.events.size() == 4096) { rec.events.removeLast(); ++rec.dropped; }
    rec.add(u"finished"_s, u"probe"_s, {{u"exitCode"_s, result}, {u"droppedEvents"_s, rec.dropped},
        {u"maxEvents"_s, 4096}, {u"limitReached"_s, rec.dropped > 0}});
    QByteArray jsonl;
    for (const auto &event : rec.events) { jsonl += QJsonDocument(event.toObject()).toJson(QJsonDocument::Compact); jsonl += '\n'; }
    if (!save(eventsFile, jsonl)) { std::fputs("Cannot write events log.\n", stderr); result = 2; }
    if (test) {
        checks.append(QJsonObject{{u"name"_s, u"probe_completed"_s}, {u"passed"_s, result == 0}});
        const QJsonObject report{{u"passed"_s, result == 0}, {u"mode"_s, mode}, {u"checks"_s, checks}, {u"realImeTested"_s, false}};
        if (!save(testFile, QJsonDocument(report).toJson())) { std::fputs("Cannot write self-test report.\n", stderr); result = 2; }
    }
    return result;
}

#include "main.moc"
