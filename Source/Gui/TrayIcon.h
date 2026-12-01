//
// AirPodsWindows - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.
//

#pragma once

#include <functional>

#include <QSystemTrayIcon>
#include <QMenu>
#include <QAction>
#include <QActionGroup>

#include "../Core/AirPods.h"
#include "../Core/AAP.h"
#include "../Core/BatteryAlert.h"
#include "../Core/QuickConnect.h"
#include "../Core/Update.h"
#include "Base.h"
#include "TrayActivation.h"
#include "SettingsWindow.h"
#include "NotificationWindow.h"

namespace Gui {

class TrayIcon : public QWidget
{
    Q_OBJECT

public:
    explicit TrayIcon(
        std::function<int()> getCurrentLocaleIndex, Core::QuickConnect::Controller &quickConnect,
        std::function<Core::AirPods::Manager &()> getAirPodsManager = {});

    void ShowMessage(
        const QString &title, const QString &text,
        QSystemTrayIcon::MessageIcon icon = QSystemTrayIcon::Information);

    void UpdateState(const Core::AirPods::State &state);
    void Unavailable();
    void Disconnect();
    void Unbind();
    // Forwards the application's AirPods manager to the settings window's
    // driver status card; the application calls this after the manager exists.
    void SetAirPodsManagerProvider(std::function<Core::AirPods::Manager &()> getAirPodsManager);
    void VersionUpdateAvailable(const Core::Update::ReleaseInfo &releaseInfo);
    void UpdateNoiseControlMode(Core::AAP::NoiseControlMode mode);
    void ShowContextMenu(const QPoint &position);

Q_SIGNALS:
    void OnTrayIconBatteryChangedSafely(Core::Settings::TrayIconBatteryBehavior value);
    void OnLowAudioLatencyChangedSafely(bool enabled);
    void ShowMainWindowRequested();
    void UserUpdateRequested(const Core::Update::ReleaseInfo &releaseInfo);
    void ToolTipChanged(const QString &text);

private:
    struct IconRenderState {
        std::optional<QString> text;
        bool showUpdateDot{false};

        bool operator==(const IconRenderState &rhs) const = default;
    };

    QSystemTrayIcon *_tray = new QSystemTrayIcon{this};
    QMenu *_menu = new QMenu{this};
    QAction *_actionNewVersion = new QAction{tr("New version available!"), this};
    // Explicit link toggle (blueprint 2.8). The text reflects the current
    // state, and a request in flight disables the item and shows its own
    // progress text so a double-click can no-op visibly instead of stacking.
    QAction *_actionLinkToggle = new QAction{tr("Connect"), this};
    bool _linkBusy{};
    bool _linkBusyDisconnecting{};

    // Noise Control Menu
    QAction *_actionNoiseCycle = new QAction{tr("Cycle Noise Control"), this};
    QMenu *_noiseControlMenu = new QMenu{tr("Noise Control"), this};
    QActionGroup *_noiseControlGroup = new QActionGroup{this};
    QAction *_actionNoiseOff = new QAction{tr("Off"), this};
    QAction *_actionNoiseCancellation = new QAction{tr("Noise Cancellation"), this};
    QAction *_actionTransparency = new QAction{tr("Transparency"), this};
    QAction *_actionAdaptive = new QAction{tr("Adaptive"), this};
    QAction *_actionLowAudioLatency = new QAction{tr("Low audio latency (may cause hiss)"), this};
    QAction *_actionBluetoothSettings = new QAction{tr("Bluetooth settings"), this};
    QAction *_actionExportDiagnostics = new QAction{tr("Export diagnostics"), this};
    QAction *_actionSettings = new QAction{tr("Settings"), this};
    QAction *_actionAbout = new QAction{tr("About"), this};
    QAction *_actionQuit = new QAction{tr("Quit"), this};
    Core::Settings::TrayIconBatteryBehavior _trayIconBatteryBehavior{
        Core::Settings::TrayIconBatteryBehavior::Disable};
    Core::BatteryAlert::Monitor _lowBatteryMonitor;
    Status _status{Status::Unavailable};
    std::optional<Core::AirPods::State> _airPodsState;
    std::optional<QString> _displayName;
    std::optional<Core::Update::ReleaseInfo> _updateReleaseInfo;
    std::optional<Core::AAP::NoiseControlMode> _currentNoiseMode;
    // Resolves the application's AirPods manager lazily so `apd_gui` stays free of a hard
    // dependency on the application object (the unit tests link apd_gui without it).
    std::function<Core::AirPods::Manager &()> _getAirPodsManager;
    std::optional<IconRenderState> _lastIconRenderState;
    Core::QuickConnect::Controller &_quickConnect;
    NotificationWindow *_notification = new NotificationWindow{this};

    void ShowMainWindow();
    void Repaint();
    void SetupNoiseControlMenu();
    void UpdateNoiseControlMenuState();
    void UpdateLowBatteryNotification(const Core::AirPods::State &state);
    void ExecuteTrayActivation(TrayActivationAction action);

    static std::optional<QImage>
    GenerateIcon(int size, const std::optional<QString> &optText, const std::optional<QColor> &dot);

    void OnNewVersionClicked();
    void OnSettingsClicked();
    void OnAboutClicked();
    void OnIconClicked(QSystemTrayIcon::ActivationReason reason);
    void OnQuickConnectOutcome(Core::QuickConnect::Outcome outcome, const QString &deviceName);
    void OnLinkToggleTriggered();
    void OnLinkBusyChanged(bool busy);
    void OnLinkConnectionChanged();
    void OnLinkOutcome(Core::BluetoothLink::Outcome outcome, int failure);
    void UpdateLinkAction();
    void OnTrayIconBatteryChanged(Core::Settings::TrayIconBatteryBehavior value);
    void OnNoiseControlModeSelected(Core::AAP::NoiseControlMode mode);
    void OnNoiseControlCycleTriggered();
    void OnOpenBluetoothSettings();
    void OnExportDiagnostics();
    void OnLowAudioLatencyChanged(bool enabled);

protected:
    SettingsWindow _settingsWindow;

    UTILS_QT_REGISTER_LANGUAGECHANGE(QWidget, [this] { Repaint(); });
};
} // namespace Gui
