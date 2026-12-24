#pragma once

#include "Controller.h"
#include "HistoryStore.h"
#include "Hotkeys.h"
#include "Overlays.h"
#include "RecorderPage.h"
#include "RecordingsPage.h"
#include "SettingsPage.h"

#include <QMainWindow>
#include <QStackedWidget>
#include <QSystemTrayIcon>

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(AppSettings& settings);
    ~MainWindow() override;
    void bringToFront();

protected:
    void closeEvent(QCloseEvent*) override;
    bool eventFilter(QObject* object, QEvent* event) override;
    void changeEvent(QEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override;

private:
    void buildTray();
    void registerHotkeys();
    void applyCaptureExclusion();
    bool hidesFromCapture() const;
    void takeScreenshot();
    void stayBehindOtherPrograms();
    void showOverlays();
    void updateVisibility();
    void onStateChanged();
    void onMessage(int level, const QString& text);
    void quit();
    QRect targetRect() const;  // physical pixels

    AppSettings& settings_;
    Controller controller_;
    HistoryStore history_;
    Hotkeys hotkeys_;
    Shortcuts keys_;
    QStackedWidget* pages_;
    QToolButton* nav_[3];
    RecorderPage* recorder_;
    RecordingsPage* recordings_;
    SettingsPage* settingsPage_;
    QSystemTrayIcon tray_;
    QMenu* trayMenu_;
    QAction *trayRecord_, *trayPause_, *trayShot_;
    FloatingToolbar toolbar_;
    RecordingNotice notice_;
    RegionFrame frame_;
    CountdownOverlay countdown_;
    QTimer limitTimer_;
    bool quitting_ = false;
    bool minimisedByUs_ = false;
    bool stayBehind_ = false;  // the program in front keeps the focus when this start or stop is done
    bool overlaysWaiting_ = false;  // the toolbar and the frame are still to be shown
    QString waitingNotice_;
    bool hideForScreenshot_ = false;
    bool trayHintShown_ = false;
    QString lastRecording_;
};
