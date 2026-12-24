#include "MainWindow.h"
#include "Theme.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

extern "C" {
#include <libavutil/log.h>
}

namespace {

constexpr wchar_t kInstanceName[] = L"Local\\PixelCapture-5B7C2C1E";

// Helper process: prints the encoder test results as JSON and exits.
int probeEncoders() {
    QJsonArray list;
    for (const auto& e : pc::probeEncoders()) {
        QJsonObject o;
        o[QStringLiteral("name")] = QString::fromStdString(e.name);
        o[QStringLiteral("available")] = e.available;
        o[QStringLiteral("detail")] = QString::fromStdString(e.detail);
        list.append(o);
    }
    QJsonObject root;
    root[QStringLiteral("encoders")] = list;
    const auto json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), json.constData(), DWORD(json.size()), &written, nullptr);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    _putenv_s("SVT_LOG", "1");
    av_log_set_level(AV_LOG_ERROR);
    if (argc > 1 && qstrcmp(argv[1], "--probe-encoders") == 0) {
        pc::ComScope com;
        return probeEncoders();
    }
    // Run by Setup and by the uninstaller.
    if (argc > 1 && (qstrcmp(argv[1], "--install-camera") == 0 || qstrcmp(argv[1], "--remove-camera") == 0)) {
        try {
            if (qstrcmp(argv[1], "--install-camera") == 0) pc::installCamera(pc::cameraDirectory());
            else pc::removeCamera();
            return 0;
        } catch (const std::exception&) {
            return 1;
        }
    }
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("PixelCapture"));
    QCoreApplication::setApplicationVersion(QStringLiteral(PIXELCAPTURE_VERSION));
    QApplication::setQuitOnLastWindowClosed(false);

    // One instance per user session: a second start brings the first one to the front.
    // Tests bring their own data folder and may run next to it.
    std::wstring name = kInstanceName;
    if (qEnvironmentVariableIsSet("PIXELCAPTURE_DATA_DIR")) name += L"-test";
    const UINT showMessageId = RegisterWindowMessageW(name.c_str());
    const HANDLE instance = CreateMutexW(nullptr, FALSE, name.c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        AllowSetForegroundWindow(ASFW_ANY);
        PostMessageW(HWND_BROADCAST, showMessageId, 0, 0);
        CloseHandle(instance);
        return 0;
    }

    pc::setLogFile((AppSettings::dataDir() + QStringLiteral("/pixelcapture.log")).toStdWString());
    pc::logInfo("PixelCapture {} on Windows build {}", PIXELCAPTURE_VERSION, pc::windowsBuild());
    theme::apply(app);
    int code = 0;
    {
        AppSettings settings;
        MainWindow window(settings);

        class ShowFilter : public QAbstractNativeEventFilter {
        public:
            ShowFilter(UINT id, MainWindow& w) : id_(id), window_(w) {}
            bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override {
                const auto* msg = static_cast<const MSG*>(message);
                if (msg->message == id_ && msg->hwnd == reinterpret_cast<HWND>(window_.winId())) window_.bringToFront();
                return false;
            }
        private:
            UINT id_;
            MainWindow& window_;
        } filter(showMessageId, window);
        app.installNativeEventFilter(&filter);
        window.show();
        code = QApplication::exec();
        app.removeNativeEventFilter(&filter);
    }
    CloseHandle(instance);
    return code;
}
