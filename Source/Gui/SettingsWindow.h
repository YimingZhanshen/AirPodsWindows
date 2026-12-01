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

#include <array>
#include <functional>

#include <QLabel>
#include <QDialog>
#include <QSlider>
#include <QCheckBox>
#include <QTimer>

#include "../Core/QuickConnect.h"
#include "../Core/Settings.h"
#include "Utils.h"
// Full definition needed: the language-change lambda below calls
// DriverStatusCard::Refresh() and HeadTrackingCard::Refresh(), and the constructor signature
// names Core::AirPods::Manager.
#include "Widget/DriverStatusCard.h"
#include "Widget/HeadTrackingCard.h"
#include "Widget/DeviceInfoCard.h"

#include "ui_SettingsWindow.h"

namespace Gui {

using namespace Core::Settings;

class SettingsWindow : public QDialog
{
    Q_OBJECT

public:
    explicit SettingsWindow(
        std::function<int()> getCurrentLocaleIndex, Core::QuickConnect::Controller &quickConnect,
        std::function<Core::AirPods::Manager &()> getAirPodsManager = {},
        QWidget *parent = nullptr);
    void SetLowAudioLatencyChecked(bool checked);
    // Shared by the driver card and the tray action; the report never leaves the machine
    // unless the user picks a destination.
    void ExportDiagnostics();

    // Installs the application's AirPods manager into the driver status card.
    // MUST run after the manager is created: the tray icon builds this window
    // before ApdApplication creates the manager, so resolving it during
    // construction dereferences a null pointer (hardware-found startup crash;
    // unit tests pass no provider and never hit the path).
    void SetAirPodsManagerProvider(std::function<Core::AirPods::Manager &()> getAirPodsManager);

    int GetTabCount() const;
    int GetTabCurrentIndex() const;
    int GetTabLastVisibleIndex() const;
    void SetTabIndex(int index);

private:
    Ui::SettingsWindow _ui;
    bool _trigger{true};
    int _lastLanguageIndex{0};
    QString _aboutTextTemplate;
    std::function<int()> _getCurrentLocaleIndex;
    Core::QuickConnect::Controller &_quickConnect;
    std::function<Core::AirPods::Manager &()> _getAirPodsManager;
    DriverStatusCard *_driverStatusCard{nullptr};
    HeadTrackingCard *_headTrackingCard{nullptr};
    bool _driverCardSignalConnected{false};
    bool _aapSignalConnected{false};
    std::array<QComboBox *, Core::AAP::kStemActionCount> _stemActionCombos{};

    void InitCreditsText();
    void SetupDriverStatusCard();
    void SetupStemActionsCard();
    void RetranslateStemActions();
    void SetupHeadTrackingCard();

    DeviceInfoCard *_deviceInfoCard{nullptr};
    bool _infoCardSignalConnected{false};
    void SetupDeviceInfoCard();
    void RestoreDefaults();
    void Update(const Fields &fields, bool trigger);
    void UpdateQuickConnectDevices(const Fields &fields);
    void UpdateDescriptions();
    void UpdateStandardButtonTexts();
    void UpdateAdvOverride();
    uint32_t CurrentAapCommandValue(Core::AAP::AAPCommandKind kind) const;
    void ApplyAapCommandValue(Core::AAP::AAPCommandKind kind, uint32_t value);
    void OnAapCommandFailed(
        uint64_t generation, uint64_t requestId, int kind, uint32_t value, uint32_t rollbackValue,
        bool hasRollbackValue);
    void OnAapCommandState(uint64_t generation, int kind, uint32_t value);

    void showEvent(QShowEvent *event) override;

    // General
    void On_cbLanguages_currentIndexChanged(int index);
    void On_cbAutoRun_toggled(bool checked);
    void On_pbUnbind_clicked();

    // Visual
    void On_cbAppearanceMode_currentIndexChanged(int index);
    void On_cbDisplayBatteryOnTrayIcon_toggled(TrayIconBatteryBehavior behavior);
    void On_cbDisplayBatteryOnTaskbar_toggled(TaskbarStatusBehavior behavior);

    // Features
    void On_cbLowAudioLatency_toggled(bool checked);
    void On_cbTrayQuickConnectEnabled_toggled(bool checked);
    void On_cbAudioAutoConnectEnabled_toggled(bool checked);
    void On_cbLidPopup_toggled(bool checked);
    void On_cbTrayQuickConnectDevice_currentIndexChanged(int index);
    void On_cbAutoEarDetection_toggled(bool checked);
    void On_cbEarDetectSensitivity_currentIndexChanged(int index);
    void On_cbConversationalAwareness_toggled(bool checked);
    void On_sliderConversationalAwarenessVolume_valueChanged(int value);
    void On_cbPersonalizedVolume_toggled(bool checked);
    void On_cbLoudSoundReduction_toggled(bool checked);
    void On_cbHeadTracking_toggled(bool checked);
    void On_cbNoiseControlMode_currentIndexChanged(int index);
    void On_hsPpeCapLevel_valueChanged(int value);
    void On_hsAdaptiveNoiseLevel_valueChanged(int value);
    void On_hsMaxReceivingRange_valueChanged(int value);

    // About
    void On_pbOpenLogsDirectory_clicked();

    // Debug
    void On_cbAdvOverride_toggled(bool checked);
    void On_teAdvOverride_textChanged();

    UTILS_QT_DISABLE_ESC_QUIT(QDialog);
    UTILS_QT_REGISTER_LANGUAGECHANGE(QDialog, [this] {
        _ui.retranslateUi(this);
        RetranslateStemActions();
        _ui.cbLowAudioLatency->setAccessibleName(_ui.lbLowAudioLatency->text());
        _ui.cbAutoEarDetection->setAccessibleName(_ui.lbAutoEarDetection->text());
        _ui.cbEarDetectSensitivity->setAccessibleName(_ui.lbEarDetectSensitivity->text());
        _ui.cbConversationalAwareness->setAccessibleName(_ui.lbConversationalAwareness->text());
        _ui.cbPersonalizedVolume->setAccessibleName(_ui.lbPersonalizedVolume->text());
        _ui.cbLoudSoundReduction->setAccessibleName(_ui.lbLoudSoundReduction->text());
        _ui.cbHeadTracking->setAccessibleName(_ui.lbHeadTracking->text());
        _ui.cbLidPopup->setAccessibleName(_ui.lbLidPopup->text());
        _ui.cbTrayQuickConnectEnabled->setAccessibleName(_ui.lbTrayQuickConnect->text());
        _ui.cbAudioAutoConnectEnabled->setAccessibleName(_ui.lbAudioAutoConnect->text());
        _ui.cbAppearanceMode->setAccessibleName(_ui.lbAppearance->text());
        _aboutTextTemplate = _ui.label->text();
        InitCreditsText();
        UpdateDescriptions();
        if (_driverStatusCard != nullptr) {
            _driverStatusCard->Refresh();
        }
        if (_headTrackingCard != nullptr) {
            _headTrackingCard->Refresh();
            if (_deviceInfoCard != nullptr) {
                _deviceInfoCard->Refresh();
            }
            // QDialogButtonBox handles LanguageChange after its parent and resets standard-button
            // labels to Qt's platform text. Apply our app translations once propagation ends.
            QTimer::singleShot(0, this, [this] { UpdateStandardButtonTexts(); });
        }
    });
};
} // namespace Gui
