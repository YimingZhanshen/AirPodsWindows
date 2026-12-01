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

#include "TrayIcon.h"
#include "Theme.h"
#include "Utils.h"

#include <QFont>
#include <QApplication>
#include <QDesktopServices>
#include <QPainter>
#include <QSvgRenderer>
#include <QUrl>

#include <Config.h>
#include "../Logger.h"
#include "../Core/ConnectionDiagnostics.h"
#include "MainWindow.h"

namespace Gui {

TrayIcon::TrayIcon(
    std::function<int()> getCurrentLocaleIndex, Core::QuickConnect::Controller &quickConnect,
    std::function<Core::AirPods::Manager &()> getAirPodsManager)
    : _quickConnect{quickConnect},
      _settingsWindow{std::move(getCurrentLocaleIndex), quickConnect, getAirPodsManager}
{
    _getAirPodsManager = std::move(getAirPodsManager);
    Theme::ConfigurePopupSurface(_menu);

    connect(_actionNewVersion, &QAction::triggered, this, &TrayIcon::OnNewVersionClicked);
    connect(_actionLowAudioLatency, &QAction::triggered, this, [](bool enabled) {
        Core::Settings::ModifiableAccess()->low_audio_latency = enabled;
    });
    connect(
        _actionBluetoothSettings, &QAction::triggered, this,
        &TrayIcon::OnOpenBluetoothSettings);
    connect(_actionExportDiagnostics, &QAction::triggered, this, &TrayIcon::OnExportDiagnostics);
    connect(_actionSettings, &QAction::triggered, this, &TrayIcon::OnSettingsClicked);
    connect(_actionAbout, &QAction::triggered, this, &TrayIcon::OnAboutClicked);
    connect(_actionQuit, &QAction::triggered, this, [] { Utils::Qt::QuitApplicationSafely(); });
    connect(_tray, &QSystemTrayIcon::activated, this, &TrayIcon::OnIconClicked);
    connect(
        &_quickConnect, &Core::QuickConnect::Controller::OutcomeChanged, this,
        &TrayIcon::OnQuickConnectOutcome);
    connect(_actionLinkToggle, &QAction::triggered, this, &TrayIcon::OnLinkToggleTriggered);
    connect(
        &_quickConnect, &Core::QuickConnect::Controller::LinkOutcomeChanged, this,
        &TrayIcon::OnLinkOutcome);
    connect(
        &_quickConnect, &Core::QuickConnect::Controller::LinkBusyChanged, this,
        &TrayIcon::OnLinkBusyChanged);
    connect(
        &_quickConnect, &Core::QuickConnect::Controller::LinkConnectionChanged, this,
        &TrayIcon::OnLinkConnectionChanged);

    connect(
        this, &TrayIcon::OnTrayIconBatteryChangedSafely, this, &TrayIcon::OnTrayIconBatteryChanged);
    connect(
        this, &TrayIcon::OnLowAudioLatencyChangedSafely, this, &TrayIcon::OnLowAudioLatencyChanged);

    _actionNewVersion->setVisible(false);
    _actionLowAudioLatency->setCheckable(true);

    // Setup noise control menu
    SetupNoiseControlMenu();

    _menu->addAction(_actionNewVersion);
    _menu->addSeparator();
    _menu->addAction(_actionLinkToggle);
    _menu->addSeparator();
    _menu->addAction(_actionNoiseCycle);
    _menu->addMenu(_noiseControlMenu);
    // A submenu is a separate popup window. The shared QMenu style is transparent, so only a
    // configured popup paints its own surface; without this the noise submenu's dark text lands
    // on the bare DWM shadow in light mode.
    Theme::ConfigurePopupSurface(_noiseControlMenu);
    _menu->addSeparator();
    _menu->addAction(_actionLowAudioLatency);
    _menu->addAction(_actionBluetoothSettings);
    _menu->addAction(_actionExportDiagnostics);
    _menu->addAction(_actionSettings);
    _menu->addSeparator();
    _menu->addAction(_actionAbout);
    _menu->addAction(_actionQuit);

    // Initially hide noise control entries until we have a connected ANC device
    _actionNoiseCycle->setVisible(false);
    _noiseControlMenu->menuAction()->setVisible(false);

    _tray->setContextMenu(_menu);
    _tray->setIcon(qApp->windowIcon());
    _tray->show();
}

void TrayIcon::SetAirPodsManagerProvider(
    std::function<Core::AirPods::Manager &()> getAirPodsManager)
{
    _settingsWindow.SetAirPodsManagerProvider(std::move(getAirPodsManager));
}

void TrayIcon::SetupNoiseControlMenu()
{
    // Make actions checkable
    _actionNoiseOff->setCheckable(true);
    _actionNoiseCancellation->setCheckable(true);
    _actionTransparency->setCheckable(true);
    _actionAdaptive->setCheckable(true);

    // Add to action group for mutual exclusivity
    _noiseControlGroup->addAction(_actionNoiseOff);
    _noiseControlGroup->addAction(_actionNoiseCancellation);
    _noiseControlGroup->addAction(_actionTransparency);
    _noiseControlGroup->addAction(_actionAdaptive);

    // Add to menu
    _noiseControlMenu->addAction(_actionNoiseOff);
    _noiseControlMenu->addAction(_actionNoiseCancellation);
    _noiseControlMenu->addAction(_actionTransparency);
    _noiseControlMenu->addAction(_actionAdaptive);

    // Connect signals
    connect(_actionNoiseCycle, &QAction::triggered, this, &TrayIcon::OnNoiseControlCycleTriggered);
    connect(_actionNoiseOff, &QAction::triggered, this, [this]() {
        OnNoiseControlModeSelected(Core::AAP::NoiseControlMode::Off);
    });
    connect(_actionNoiseCancellation, &QAction::triggered, this, [this]() {
        OnNoiseControlModeSelected(Core::AAP::NoiseControlMode::NoiseCancellation);
    });
    connect(_actionTransparency, &QAction::triggered, this, [this]() {
        OnNoiseControlModeSelected(Core::AAP::NoiseControlMode::Transparency);
    });
    connect(_actionAdaptive, &QAction::triggered, this, [this]() {
        OnNoiseControlModeSelected(Core::AAP::NoiseControlMode::Adaptive);
    });
}

void TrayIcon::OnNoiseControlModeSelected(Core::AAP::NoiseControlMode mode)
{
    if (!_getAirPodsManager) {
        LOG(Warn, "Noise control mode selected without an AirPods manager; ignoring.");
        return;
    }
    auto &apdMgr = _getAirPodsManager();

    // Save the previous mode to revert on failure
    auto previousMode = _currentNoiseMode;

    if (apdMgr.SetNoiseControlMode(mode)) {
        _currentNoiseMode = mode;
        UpdateNoiseControlMenuState();
    }
    else {
        // Revert the menu to the previous state on failure
        if (previousMode.has_value()) {
            _currentNoiseMode = previousMode;
            UpdateNoiseControlMenuState();
        }
        LOG(Warn, "Failed to set noise control mode");
    }
}

void TrayIcon::UpdateLowBatteryNotification(const Core::AirPods::State &state)
{
    const auto settings = Core::Settings::GetCurrent();
    if (!settings.low_battery_notification) {
        _lowBatteryMonitor.Reset();
        return;
    }

    const auto level = [](const Core::AirPods::Battery &battery) -> std::optional<uint32_t> {
        return battery.Available() ? std::optional<uint32_t>{battery.Value()} : std::nullopt;
    };
    const Core::BatteryAlert::Monitor::Levels levels{
        level(state.pods.left.battery), level(state.pods.right.battery),
        level(state.caseBox.battery)};
    const auto threshold =
        Core::Settings::NormalizeLowBatteryThreshold(settings.low_battery_threshold);
    if (const auto low = _lowBatteryMonitor.Update(levels, threshold); low.has_value()) {
        ShowMessage(
            tr("Battery low"), tr("A battery is at %1%.").arg(*low),
            QSystemTrayIcon::Information);
    }
}

void TrayIcon::OnOpenBluetoothSettings()
{
    if (!QDesktopServices::openUrl(QUrl{QStringLiteral("ms-settings:bluetooth")})) {
        LOG(Warn, "Failed to open Bluetooth settings");
        ShowMessage(
            tr("Bluetooth settings"), tr("Could not open Windows Bluetooth settings."),
            QSystemTrayIcon::Warning);
    }
}

void TrayIcon::OnExportDiagnostics()
{
    // Dialog parents to the settings window; the tray action works while it is hidden.
    _settingsWindow.ExportDiagnostics();
}

void TrayIcon::OnNoiseControlCycleTriggered()
{
    if (!_getAirPodsManager) {
        LOG(Warn, "Noise control cycle requested without an AirPods manager; ignoring.");
        return;
    }
    if (!_getAirPodsManager().CycleNoiseControl()) {
        LOG(Warn, "Failed to cycle noise control mode");
    }
}

void TrayIcon::UpdateNoiseControlMenuState()
{
    if (!_currentNoiseMode.has_value()) {
        return;
    }

    switch (_currentNoiseMode.value()) {
    case Core::AAP::NoiseControlMode::Off:
        _actionNoiseOff->setChecked(true);
        break;
    case Core::AAP::NoiseControlMode::NoiseCancellation:
        _actionNoiseCancellation->setChecked(true);
        break;
    case Core::AAP::NoiseControlMode::Transparency:
        _actionTransparency->setChecked(true);
        break;
    case Core::AAP::NoiseControlMode::Adaptive:
        _actionAdaptive->setChecked(true);
        break;
    default:
        break;
    }
}

void TrayIcon::UpdateNoiseControlMode(Core::AAP::NoiseControlMode mode)
{
    _currentNoiseMode = mode;
    UpdateNoiseControlMenuState();
}

void TrayIcon::UpdateState(const Core::AirPods::State &state)
{
    _status = Status::Updating;
    _airPodsState = state;

    // Show noise control menu for ANC-capable devices
    bool supportsANC = Core::AirPods::Manager::SupportsANC(state.model);
    _actionNoiseCycle->setVisible(supportsANC);
    _noiseControlMenu->menuAction()->setVisible(supportsANC);

    // Update noise control mode if available from state
    if (state.noiseControlMode.has_value()) {
        _currentNoiseMode = state.noiseControlMode;
        UpdateNoiseControlMenuState();
    }

    UpdateLowBatteryNotification(state);

    UpdateLinkAction();
    Repaint();
}

void TrayIcon::Unavailable()
{
    _status = Status::Unavailable;
    _airPodsState.reset();
    _lowBatteryMonitor.Reset();
    UpdateLinkAction();
    Repaint();
}

void TrayIcon::Disconnect()
{
    // No device is bound yet, so "Waiting for Binding" outranks "Disconnected". The scanner
    // reports itself available on every (re)start, and that must not overwrite this state.
    if (_status == Status::Unbind) {
        return;
    }

    _status = Status::Disconnected;
    _airPodsState.reset();
    _lowBatteryMonitor.Reset();
    _currentNoiseMode.reset();
    _actionNoiseCycle->setVisible(false);
    _noiseControlMenu->menuAction()->setVisible(false);
    UpdateLinkAction();
    Repaint();
}

void TrayIcon::Unbind()
{
    _status = Status::Unbind;
    _airPodsState.reset();
    _lowBatteryMonitor.Reset();
    _currentNoiseMode.reset();
    _actionNoiseCycle->setVisible(false);
    _noiseControlMenu->menuAction()->setVisible(false);
    UpdateLinkAction();
    Repaint();
}

void TrayIcon::VersionUpdateAvailable(const Core::Update::ReleaseInfo &releaseInfo)
{
    _updateReleaseInfo = releaseInfo;
    _actionNewVersion->setVisible(true);
    Repaint();
}

void TrayIcon::ShowMainWindow()
{
    emit ShowMainWindowRequested();
}

void TrayIcon::ShowContextMenu(const QPoint &position)
{
    _menu->popup(position);
}

void TrayIcon::Repaint()
{
    QString toolTipContent;
    Core::AirPods::Battery minBattery;

    switch (_status) {
    case Status::Unavailable:
    case Status::Disconnected:
    case Status::Unbind:
        toolTipContent = DisplayableStatus(_status);
        break;
    case Status::Updating: {
        if (!_airPodsState.has_value()) {
            break;
        }
        const auto &state = _airPodsState.value();

        toolTipContent += state.displayName;

        const auto strLeft{tr("Left")}, strRight{tr("Right")}, strCase{tr("Case")},
            strCharging{tr("charging")};

        const auto textCharging = QString{" (%1)"}.arg(strCharging),
                   textPlaceHolder = QString{"\n%1: %2%%3"};

        // D2: annotate fused rows and conflicts; BLE-only tooltips stay byte-identical to
        // the driver-less path.
        const auto sourceMarker = [](Core::AirPods::BatterySource source, bool conflict) {
            if (conflict) {
                return QStringLiteral(" (AAP / BLE)");
            }
            return source == Core::AirPods::BatterySource::AAP ? QStringLiteral(" (AAP)")
                                                               : QString{};
        };
        const auto anySourceConflict = [](const Core::AirPods::State &value) {
            return value.pods.left.sourceConflict || value.pods.right.sourceConflict ||
                   value.caseBox.sourceConflict;
        };

        if (Core::AirPods::HasSingleBattery(state.model)) {
            if (state.pods.left.battery.Available()) {
                const auto batteryValue = state.pods.left.battery.Value();
                toolTipContent +=
                    textPlaceHolder.arg(tr("Battery"))
                        .arg(batteryValue)
                        .arg(state.pods.left.isCharging ? textCharging : QString{}) +
                    sourceMarker(state.pods.left.batterySource, state.pods.left.sourceConflict);
                minBattery = batteryValue;
            }
            if (state.pods.left.sourceConflict) {
                toolTipContent += '\n' + tr("AAP and BLE report different battery values.");
            }
            break;
        }

        // clang-format off
        if (state.pods.left.battery.Available()) {
            const auto batteryValue = state.pods.left.battery.Value();

            toolTipContent += textPlaceHolder
                .arg(strLeft)
                .arg(batteryValue)
                .arg(state.pods.left.isCharging ? textCharging : QString{})
              + sourceMarker(state.pods.left.batterySource, state.pods.left.sourceConflict);

            minBattery = batteryValue;
        }

        if (state.pods.right.battery.Available()) {
            const auto batteryValue = state.pods.right.battery.Value();

            toolTipContent += textPlaceHolder
                .arg(strRight)
                .arg(batteryValue)
                .arg(state.pods.right.isCharging ? textCharging : QString{})
              + sourceMarker(state.pods.right.batterySource, state.pods.right.sourceConflict);

            if (minBattery.Available() && batteryValue < minBattery.Value() ||
                !minBattery.Available()) {
                minBattery = batteryValue;
            }
        }

        if (state.caseBox.battery.Available()) {
            toolTipContent += textPlaceHolder
                .arg(strCase)
                .arg(state.caseBox.battery.Value())
                .arg(state.caseBox.isCharging ? textCharging : QString{})
              + sourceMarker(state.caseBox.batterySource, state.caseBox.sourceConflict);
        }

        if (anySourceConflict(state)) {
            toolTipContent += '\n' + tr("AAP and BLE report different battery values.");
        }
        // clang-format on
        break;
    }
    default:
        APD_ASSERT(false);
    }

    if (_updateReleaseInfo.has_value()) {
        toolTipContent += '\n' + _actionNewVersion->text();
    }

    const auto toolTip = "AirPodsWindows\n" + toolTipContent.trimmed();
    _tray->setToolTip(toolTip);
    emit ToolTipChanged(toolTip);

    // RepaintIcon

    std::optional<QString> iconText;

    do {
        if (minBattery.Available()) {
            const auto drawBattery = [&] {
                switch (_trayIconBatteryBehavior) {
                case Core::Settings::TrayIconBatteryBehavior::Disable:
                    return false;
                case Core::Settings::TrayIconBatteryBehavior::WhenLowBattery:
                    return minBattery.IsLowBattery();
                case Core::Settings::TrayIconBatteryBehavior::Always:
                    return true;
                default:
                    return false;
                }
            }();

            if (drawBattery) {
                iconText = QString::number(minBattery.Value());
                break;
            }
        }

        iconText.reset();
    } while (false);

    static const QColor kNewVersionAvailableDot = Qt::yellow;
    const IconRenderState nextIconRenderState{
        .text = iconText,
        .showUpdateDot = _updateReleaseInfo.has_value(),
    };

    if (_lastIconRenderState == nextIconRenderState) {
        return;
    }

    auto optIcon = GenerateIcon(
        64, nextIconRenderState.text,
        nextIconRenderState.showUpdateDot ? std::optional<QColor>{kNewVersionAvailableDot}
                                          : std::nullopt);
    if (optIcon.has_value()) {
        _tray->setIcon(QIcon{QPixmap::fromImage(optIcon.value())});
        _lastIconRenderState = nextIconRenderState;
    }
}

std::optional<QImage> TrayIcon::GenerateIcon(
    int size, const std::optional<QString> &optText, const std::optional<QColor> &dot)
{
    QImage result{size, size, QImage::Format_ARGB32};
    QPainter painter{&result};

    result.fill(Qt::transparent);

    QSvgRenderer{QString{Config::QrcIconSvg}}.render(&painter);

    painter.setRenderHint(QPainter::Antialiasing);

    painter.save();
    do {
        if (!optText.has_value() || optText->isEmpty()) {
            break;
        }
        const auto &text = optText.value();

        static std::unordered_map<int, std::optional<QFont>> trayIconFonts;

        const auto &adjustFont = [](const QString &family,
                                    int desiredSize) -> std::optional<QFont> {
            int lastHeight = 0;

            for (int i = 1; i < 100; i++) {
                QFont font{family, i};
                font.setBold(true);

                int currentHeight = QFontMetrics{font}.height();
                if (currentHeight == desiredSize ||
                    lastHeight < desiredSize && currentHeight > desiredSize) [[unlikely]]
                {
                    LOG(Info,
                        "Found a suitable font for the tray icon. "
                        "Family: '{}', desiredSize: '{}', fontHeight: '{}', fontSize: '{}'",
                        family, desiredSize, currentHeight, i);
                    return font;
                }
                lastHeight = currentHeight;
            }

            LOG(Warn,
                "Cannot find a suitable font for the tray icon. Family: '{}', desiredSize: "
                "'{}'",
                family, desiredSize);

            return std::nullopt;
        };

        auto textHeight = size * 0.8;

        if (!trayIconFonts.contains(textHeight)) {
            trayIconFonts[textHeight] = adjustFont(qApp->font().family(), textHeight);
        }

        const auto &optFont = trayIconFonts[textHeight];
        if (!optFont.has_value()) {
            break;
        }
        const auto &font = optFont.value();
        const auto &fontMetrics = QFontMetrics{font};

        const auto textWidth = fontMetrics.horizontalAdvance(text);
        textHeight = fontMetrics.height();

        constexpr auto kMargin = QSizeF{2, 0};

        const auto textRect = QRectF{
            (double)size - textWidth - kMargin.width(), size - textHeight - kMargin.height(),
            (double)textWidth, textHeight};
        const auto bgRect = QRectF{
            textRect.left() - kMargin.width(), textRect.top() - kMargin.height(),
            textRect.width() + kMargin.width() * 2, textRect.height() + kMargin.height() * 2};

        painter.setPen(Qt::white);
        painter.setBrush(QColor{255, 36, 66});
        painter.setFont(font);

        painter.drawRoundedRect(bgRect, 10, 10);
        painter.drawText(textRect, text);

    } while (false);
    painter.restore();

    painter.save();
    do {
        if (!dot.has_value()) {
            break;
        }

        const double dotDiameter = size * 0.4;

        painter.setBrush(dot.value());
        painter.drawEllipse(QRectF{size - dotDiameter, 0, dotDiameter, dotDiameter});
    } while (false);
    painter.restore();

    return result;
}

void TrayIcon::OnNewVersionClicked()
{
    APD_ASSERT(_updateReleaseInfo.has_value());

    _actionNewVersion->setVisible(false);

    auto releaseInfo = std::move(_updateReleaseInfo.value());
    _updateReleaseInfo.reset();
    Repaint();

    emit UserUpdateRequested(releaseInfo);
}

void TrayIcon::OnSettingsClicked()
{
    if (!_settingsWindow.isVisible() ||
        _settingsWindow.GetTabCurrentIndex() == _settingsWindow.GetTabLastVisibleIndex())
    {
        _settingsWindow.SetTabIndex(0);
    }

    _settingsWindow.show();
    _settingsWindow.raise();
}

void TrayIcon::OnAboutClicked()
{
    _settingsWindow.SetTabIndex(_settingsWindow.GetTabLastVisibleIndex());
    _settingsWindow.show();
    _settingsWindow.raise();
}

void TrayIcon::OnIconClicked(QSystemTrayIcon::ActivationReason reason)
{
    ExecuteTrayActivation(GetTrayActivationAction(reason, _quickConnect.IsEnabled()));
}

void TrayIcon::ExecuteTrayActivation(TrayActivationAction action)
{
    if (action == TrayActivationAction::QuickConnect) {
        _quickConnect.Request();
        return;
    }

    if (action == TrayActivationAction::ShowMainWindow) {
        ShowMainWindow();
    }
}

void TrayIcon::OnQuickConnectOutcome(Core::QuickConnect::Outcome outcome, const QString &deviceName)
{
    QString text;
    QSystemTrayIcon::MessageIcon icon = QSystemTrayIcon::Information;

    switch (outcome) {
    case Core::QuickConnect::Outcome::Disabled:
        text = tr("Quick connection is disabled.");
        break;
    case Core::QuickConnect::Outcome::NoDevice:
        text = tr("Choose a Bluetooth audio device in Settings first.");
        icon = QSystemTrayIcon::Warning;
        break;
    case Core::QuickConnect::Outcome::DeviceUnavailable:
        text = tr("The selected device is not available. Turn it on or bring it into range.");
        icon = QSystemTrayIcon::Warning;
        break;
    case Core::QuickConnect::Outcome::AlreadyConnected:
    case Core::QuickConnect::Outcome::Connected:
        _notification->hide();
        ShowMainWindow();
        return;
    case Core::QuickConnect::Outcome::RequestStarted:
        text = tr("Connecting to %1...").arg(deviceName);
        break;
    case Core::QuickConnect::Outcome::TimedOut:
        text = tr("Connection to %1 timed out.").arg(deviceName);
        icon = QSystemTrayIcon::Warning;
        break;
    case Core::QuickConnect::Outcome::Failed:
        text = tr("Windows could not connect to %1.").arg(deviceName);
        icon = QSystemTrayIcon::Warning;
        break;
    default:
        return;
    }

    _notification->Show(
        tr("Quick connect"), text, icon == QSystemTrayIcon::Warning,
        outcome == Core::QuickConnect::Outcome::RequestStarted, _tray->geometry());
}

//////////////////////////////////////////////////
// Explicit link toggle (blueprint 2.8)
//

void TrayIcon::UpdateLinkAction()
{
    // The toggle only makes sense while a device binding exists.
    const bool usable = _status == Status::Updating || _status == Status::Disconnected;
    _actionLinkToggle->setVisible(usable);

    if (_linkBusy) {
        _actionLinkToggle->setText(
            _linkBusyDisconnecting ? tr("Disconnecting...") : tr("Connecting..."));
        _actionLinkToggle->setEnabled(false);
        return;
    }

    // Prefer the link read-back from the last request; fall back to the
    // advertisement-driven state until the link layer has spoken.
    const bool connected = _quickConnect.IsLinkConnected().value_or(_status == Status::Updating);
    _actionLinkToggle->setText(connected ? tr("Disconnect") : tr("Connect"));
    _actionLinkToggle->setEnabled(true);
}

void TrayIcon::OnLinkToggleTriggered()
{
    const bool connected = _quickConnect.IsLinkConnected().value_or(_status == Status::Updating);

    // RequestLink* never blocks: it starts (or joins) the worker and answers
    // with Started synchronously. The terminal result arrives on this thread
    // through OnLinkOutcome, so no widget is ever touched from the worker.
    const auto outcome =
        connected ? _quickConnect.RequestLinkDisconnect() : _quickConnect.RequestLinkConnect();
    if (outcome == Core::BluetoothLink::Outcome::Started) {
        _linkBusy = true;
        _linkBusyDisconnecting = connected;
        UpdateLinkAction();
    }
}

void TrayIcon::OnLinkBusyChanged(bool busy)
{
    _linkBusy = busy;
    if (!busy) {
        _linkBusyDisconnecting = false;
    }
    UpdateLinkAction();
}

void TrayIcon::OnLinkConnectionChanged()
{
    UpdateLinkAction();
}

void TrayIcon::OnLinkOutcome(Core::BluetoothLink::Outcome outcome, int failure)
{
    using Outcome = Core::BluetoothLink::Outcome;

    if (outcome == Outcome::Started) {
        return; // feedback for a joined request; the controls already say it
    }

    const bool wasDisconnecting = _linkBusyDisconnecting;
    _linkBusy = false;

    const bool ok = outcome == Outcome::Connected || outcome == Outcome::Disconnected ||
                    outcome == Outcome::AlreadyConnected || outcome == Outcome::AlreadyDisconnected;

    // One stable-named diagnostics line per explicit request (blueprint 1.3
    // classification, 1.4 export). Details carry outcome + failure names only;
    // no address ever reaches the recorder here.
    std::string detail{Core::BluetoothLink::OutcomeName(outcome)};
    if (!ok) {
        detail += ' ';
        detail +=
            Core::BluetoothLink::FailureName(static_cast<Core::BluetoothLink::Failure>(failure));
    }
    Core::Diagnostics::Recorder::Instance().Record(
        wasDisconnecting ? Core::Diagnostics::Step::Disconnect
                         : Core::Diagnostics::Step::ServiceEnabled,
        ok, detail);

    UpdateLinkAction();

    QString text;
    switch (outcome) {
    case Outcome::NoDevice:
        text = tr("Choose a Bluetooth audio device in Settings first.");
        break;
    case Outcome::AdapterUnavailable:
        text = tr("Bluetooth connection control is unavailable right now.");
        break;
    case Outcome::DeviceNotFound:
        text = tr("The paired Bluetooth device was not found. Pair it again in Windows settings.");
        break;
    case Outcome::NoSupportedService:
        text = tr("The device does not expose Bluetooth audio services this app can control.");
        break;
    case Outcome::TimedOut:
        text = wasDisconnecting
                   ? tr("Disconnecting timed out. The device may still be connected.")
                   : tr("Connecting timed out. Bring the device closer and try again.");
        break;
    case Outcome::Failed:
        text = failure == static_cast<int>(Core::BluetoothLink::Failure::Unreadable)
                   ? tr("Windows could not read the device connection state. Try again.")
                   : tr("Windows refused to change the device connection. Try again.");
        break;
    case Outcome::Cancelled:
        return; // superseded by a newer request or shutdown; the newer one speaks
    case Outcome::Connected:
    case Outcome::AlreadyConnected:
    case Outcome::Disconnected:
    case Outcome::AlreadyDisconnected:
    default:
        return; // menu and tooltip state update through the device state signals
    }

    _notification->Show(tr("Device link"), text, true, false, _tray->geometry());
}

void TrayIcon::ShowMessage(
    const QString &title, const QString &text, QSystemTrayIcon::MessageIcon icon)
{
    _notification->Show(
        title, text, icon == QSystemTrayIcon::Warning || icon == QSystemTrayIcon::Critical, false,
        _tray->geometry());
}

void TrayIcon::OnTrayIconBatteryChanged(Core::Settings::TrayIconBatteryBehavior value)
{
    _trayIconBatteryBehavior = value;
    Repaint();
}

void TrayIcon::OnLowAudioLatencyChanged(bool enabled)
{
    _actionLowAudioLatency->setChecked(enabled);
    _settingsWindow.SetLowAudioLatencyChecked(enabled);
}

} // namespace Gui
