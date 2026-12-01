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

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>

#include <QCoreApplication>
#include <QLocale>

#include "../Helper.h"
#include "AAPStem.h"
#include "AdaptiveNoiseLevel.h"
#include "EarDetectionDebounce.h"

namespace Core::Settings {

class Repository;

enum class TrayIconBatteryBehavior : uint32_t { Disable, WhenLowBattery, Always };
enum class TaskbarStatusBehavior : uint32_t { Disable, Text, Icon };
enum class AppearanceMode : uint32_t { System, Light, Dark };
enum class LoadResult : uint32_t { AbiIncompatible, NoAbiField, Successful };

// Receives settings side effects so that this module doesn't need to know
// about GUI or other application services.
//
class ApplyObserver
{
public:
    virtual ~ApplyObserver() = default;

    virtual void OnLanguageLocaleChanged(const QLocale &locale) = 0;
    virtual void OnAppearanceModeChanged(AppearanceMode mode) = 0;
    virtual void OnAutoRunChanged(bool enable) = 0;
    virtual void OnLowAudioLatencyChanged(bool enable) = 0;
    virtual void OnAutomaticEarDetectionChanged(bool enable) = 0;
    virtual void OnEarDetectSensitivityChanged(EarDetectSensitivity sensitivity) = 0;
    virtual void OnConversationalAwarenessChanged(bool enable) = 0;
    virtual void OnConversationalAwarenessVolumePercentChanged(uint8_t percent) = 0;
    virtual void OnPersonalizedVolumeChanged(bool enable) = 0;
    virtual void OnLoudSoundReductionChanged(bool enable) = 0;
    virtual void OnPpeCapLevelChanged(uint8_t level) = 0;
    virtual void OnAdaptiveNoiseLevelChanged(uint8_t) {}
    virtual void OnNoiseControlModeChanged(uint32_t mode) = 0;
    // Defaulted for the same reason as OnAudioAutoConnectEnabledChanged: existing observers stay
    // source-compatible when a setting is appended.
    virtual void OnHeadTrackingEnabledChanged(bool) {}
    virtual void OnRssiMinChanged(int16_t rssiMin) = 0;
    virtual void OnDeviceAddressChanged(uint64_t address) = 0;
    virtual void OnTrayIconBatteryChanged(TrayIconBatteryBehavior behavior) = 0;
    virtual void OnTrayQuickConnectEnabledChanged(bool enable) = 0;
    // Defaulted so existing observers remain source-compatible; the presentation layer opts in.
    virtual void OnAudioAutoConnectEnabledChanged(bool) {}
    virtual void OnTrayQuickConnectDeviceChanged(const QString &deviceId) = 0;
    virtual void OnTaskbarBatteryChanged(TaskbarStatusBehavior behavior) = 0;
    // Stem gestures (blueprint 2.4). The whole table is delivered at once so a partially applied
    // configuration can never reach the gesture handler. Defaulted: existing observers stay
    // source-compatible, the presentation layer opts in.
    virtual void OnStemActionsChanged(const Core::AAP::StemActionTable &) {}
    // Defaulted like the other appended settings; the application owns the update checker.
    virtual void OnAutoUpdateCheckChanged(bool) {}
};

void SetApplyObserver(ApplyObserver *observer);
void SetRepository(std::unique_ptr<Repository> repository);

// P5: `adaptive_transparency_level` is retired. Its UI once exposed a 0-50 "adaptive
// transparency" scale, but AAP wire control 0x38 is a PPE (hearing-protection) cap, 0-100.
// The old key is never migrated, scaled, or reused as the new cap: `Impl::Deprecated()`
// drops the OnApply hook so any stored legacy value stays inert, and the next Save()
// removes the key (same lifecycle as `reduce_loud_sounds`). Only-append field list plus
// name-based repository keys => old files keep loading under `kFieldsAbiVersion` 1.
//
// New keys are appended at the end; existing keys keep their name and type so ABI 1
// remains valid in both directions. A rename or type change must bump the ABI instead.

// clang-format off
#define SETTINGS_FIELDS(callback)                                                                  \
    callback(QString, language_locale, {}, Impl::OnApply(&OnApply_language_locale))                \
    callback(AppearanceMode, appearance_mode, {AppearanceMode::System},                            \
        Impl::OnApply(&OnApply_appearance_mode))                                                   \
    callback(bool, auto_run, {false}, Impl::OnApply(&OnApply_auto_run))                            \
    callback(bool, low_audio_latency, {false},                                                     \
        Impl::OnApply(&OnApply_low_audio_latency),                                                 \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Keeps the audio device awake while your AirPods are connected so short sounds start immediately. This may produce audible hiss and use more battery.")}) \
    callback(bool, automatic_ear_detection, {true},                                                \
        Impl::OnApply(&OnApply_automatic_ear_detection),                                           \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "It automatically pauses or resumes media when your AirPods are taken out or put in your ears.")}) \
    callback(bool, conversational_awareness, {false},                                              \
        Impl::OnApply(&OnApply_conversational_awareness),                                          \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Automatically lowers media volume when you start speaking (AirPods Pro/Max only).")}) \
    callback(uint8_t, conversational_awareness_volume_percent, {40},                               \
        Impl::OnApply(&OnApply_conversational_awareness_volume_percent),                           \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Volume percentage when speaking (based on your pre-speaking volume).")}) \
    callback(bool, personalized_volume, {false},                                                   \
        Impl::OnApply(&OnApply_personalized_volume),                                               \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Adjusts media volume based on your environment and listening habits.")}) \
    callback(bool, loud_sound_reduction, {false},                                                  \
        Impl::OnApply(&OnApply_loud_sound_reduction),                                              \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Protects your hearing by reducing loud sounds.")})                 \
    callback(uint8_t, adaptive_transparency_level, {25}, Impl::Deprecated())                       \
    callback(uint32_t, noise_control_mode, {1},                                                    \
        Impl::OnApply(&OnApply_noise_control_mode),                                                \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Current noise control mode (1=Off, 2=ANC, 3=Transparency, 4=Adaptive).")}) \
    callback(QString, skipped_version, {})                                                         \
    callback(int16_t, rssi_min, {-80}, Impl::OnApply(&OnApply_rssi_min))                           \
    callback(bool, reduce_loud_sounds, {false}, Impl::Deprecated())                                \
    callback(uint32_t, loud_volume_level, {40}, Impl::Deprecated())                                \
    callback(uint64_t, device_address, {0},                                                        \
        Impl::OnApply(&OnApply_device_address),                                                    \
        Impl::Sensitive{})                                                                         \
    callback(TrayIconBatteryBehavior, tray_icon_battery, {TrayIconBatteryBehavior::Disable},       \
        Impl::OnApply(&OnApply_tray_icon_battery))                                                 \
    callback(bool, tray_quick_connect_enabled, {false},                                            \
        Impl::OnApply(&OnApply_tray_quick_connect_enabled),                                         \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Single-click the tray icon to connect the selected device when disconnected, or show battery information when connected. Battery information opens automatically after a successful connection.")}) \
    callback(QString, tray_quick_connect_device_id, {},                                             \
        Impl::OnApply(&OnApply_tray_quick_connect_device_id),                                       \
        Impl::Sensitive{})                                                                          \
    callback(TaskbarStatusBehavior, battery_on_taskbar, {TaskbarStatusBehavior::Disable},          \
        Impl::OnApply(&OnApply_battery_on_taskbar))                                                \
    callback(bool, audio_auto_connect_enabled, {false},                                             \
        Impl::OnApply(&OnApply_audio_auto_connect_enabled),                                         \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject",                                                     \
            "Connect the selected device when audio starts playing and it is disconnected. "      \
            "After a failure, wait at least 30 seconds and start playback again to retry.")})       \
    callback(bool, popup_on_lid_open, {true},                                                      \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Shows the battery window when you open the case, without taking focus from the app in use. When off, open it from the tray icon.")}) \
    callback(uint8_t, ppe_cap_level, {25},                                                         \
        Impl::OnApply(&OnApply_ppe_cap_level),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Caps how loud loud sounds get, for hearing protection (0-100).")}) \
    callback(uint8_t, adaptive_noise_level, {Core::AAP::kAdaptiveNoiseLevelDefault},               \
        Impl::OnApply(&OnApply_adaptive_noise_level),                                              \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Sets Adaptive mode filtering strength (0-100): 0 lets more ambient noise through; 100 filters more. Available only while the connected device reports Adaptive mode.")}) \
    callback(bool, head_tracking, {false},                                                       \
        Impl::OnApply(&OnApply_head_tracking),                                                   \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Streams the earbuds' head-tracking sensor data and shows it on the settings page. Uses a little more battery and Bluetooth traffic while connected.")}) \
    callback(Core::AAP::StemAction, stem_left_single, {Core::AAP::DefaultStemActions()[0]},         \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a single press of the left stem.")})   \
    callback(Core::AAP::StemAction, stem_left_double, {Core::AAP::DefaultStemActions()[1]},         \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a double press of the left stem.")})  \
    callback(Core::AAP::StemAction, stem_left_triple, {Core::AAP::DefaultStemActions()[2]},     \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a triple press of the left stem.")})  \
    callback(Core::AAP::StemAction, stem_left_long, {Core::AAP::DefaultStemActions()[3]},  \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a long press of the left stem.")})    \
    callback(Core::AAP::StemAction, stem_right_single, {Core::AAP::DefaultStemActions()[4]},        \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a single press of the right stem.")}) \
    callback(Core::AAP::StemAction, stem_right_double, {Core::AAP::DefaultStemActions()[5]},        \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a double press of the right stem.")}) \
    callback(Core::AAP::StemAction, stem_right_triple, {Core::AAP::DefaultStemActions()[6]},    \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a triple press of the right stem.")}) \
    callback(Core::AAP::StemAction, stem_right_long, {Core::AAP::DefaultStemActions()[7]}, \
        Impl::OnApply(&OnApply_stem_actions),                                                     \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Action for a long press of the right stem.")}) \
    callback(EarDetectSensitivity, ear_detect_sensitivity, {EarDetectSensitivity::Normal},           \
        Impl::OnApply(&OnApply_ear_detect_sensitivity),                                           \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Ear detection debounce: Low 600 ms, Normal 300 ms, High 150 ms. Higher sensitivity reacts sooner.")}) \
    callback(bool, auto_update_check, {true},                                                      \
        Impl::OnApply(&OnApply_auto_update_check),                                                 \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Checks GitHub once an hour for a newer version and lets you know when one is available. Turn this off to stop update checks and notifications.")}) \
    callback(bool, low_battery_notification, {true},                                               \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Shows a notification when an AirPod or the case battery falls to the level below. The alert fires once per drop and rearms after the battery recovers.")}) \
    callback(uint8_t, low_battery_threshold, {20},                                                 \
        Impl::Desc{QT_TRANSLATE_NOOP("QObject", "Battery level that triggers the notification (5-50%).")})
// clang-format on

// `head_tracking` predates D5 and remains the single persisted switch. D5 deliberately reuses
// it instead of appending a duplicate key: the field name, type and position are unchanged, so
// `kFieldsAbiVersion` stays 1 and stores written before D5 keep working untouched.

struct Fields {
#define DECLARE_FIELD(type, name, dft, ...) type name dft;
    SETTINGS_FIELDS(DECLARE_FIELD)
#undef DECLARE_FIELD
};

namespace Impl {

//////////////////////////////////////////////////
// Options
//

class OnApply
{
public:
    using FnCallbackT = std::function<void(const Fields &)>;

    OnApply() = default;
    OnApply(FnCallbackT callback) : _callback{std::move(callback)} {}

    template <class... ArgsT>
    void Invoke(ArgsT &&...args) const
    {
        if (_callback) {
            _callback(std::forward<ArgsT>(args)...);
        }
    }

private:
    FnCallbackT _callback;
};

class Desc
{
public:
    Desc() = default;
    Desc(const char *sourceText) : _sourceText{sourceText} {}

    QString Description() const
    {
        return _sourceText ? QCoreApplication::translate("QObject", _sourceText) : QString{};
    }

private:
    const char *_sourceText{nullptr};
};

// clang-format off
class Sensitive {};
class Deprecated {};
// clang-format on

//////////////////////////////////////////////////

template <class T>
class MetaField
{
public:
    template <class... ArgsT>
    MetaField(std::string_view name, T member, ArgsT &&...args)
        : _name{std::move(name)}, _member{std::move(member)}
    {
        std::initializer_list<int> ignore = {(SetOption(std::forward<ArgsT>(args)), 0)...};
    }

    const std::string_view &GetName() const
    {
        return _name;
    }

    const Helper::MemberPointerType<T> &GetValue(const Fields &fields) const
    {
        return fields.*_member;
    }

    Helper::MemberPointerType<T> &GetValue(Fields &fields)
    {
        return fields.*_member;
    }

    void SetOption(OnApply onApply)
    {
        _onApply = std::move(onApply);
    }

    void SetOption(Desc description)
    {
        _description = std::move(description);
    }

    void SetOption(Sensitive)
    {
        _isSensitive = true;
    }

    void SetOption(Deprecated)
    {
        _isDeprecated = true;
    }

    const OnApply &OnApply() const
    {
        return _onApply;
    }

    QString Description() const
    {
        return _description.Description();
    }

    bool IsSensitive() const
    {
        return _isSensitive;
    }

    bool IsDeprecated() const
    {
        return _isDeprecated;
    }

private:
    std::string_view _name;
    T _member;
    Impl::OnApply _onApply;
    Impl::Desc _description;
    bool _isSensitive{false}, _isDeprecated{false};
};

template <class T>
class BasicSafeAccessor
{
public:
    BasicSafeAccessor(std::mutex &lock, T &fields) : _lock{lock}, _fields{fields} {}
    BasicSafeAccessor(const BasicSafeAccessor &rhs) = delete;

    T *operator->()
    {
        return &_fields;
    }

private:
    std::lock_guard<std::mutex> _lock;
    T &_fields;
};
} // namespace Impl

// Increase this value when the current ABI cannot be backward compatible
// For example, the name or type of an old key has changed
//
constexpr inline uint32_t kFieldsAbiVersion = 1;

void OnApply_language_locale(const Fields &newFields);
void OnApply_appearance_mode(const Fields &newFields);
void OnApply_auto_run(const Fields &newFields);
void OnApply_low_audio_latency(const Fields &newFields);
void OnApply_automatic_ear_detection(const Fields &newFields);
void OnApply_ear_detect_sensitivity(const Fields &newFields);
void OnApply_conversational_awareness(const Fields &newFields);
void OnApply_conversational_awareness_volume_percent(const Fields &newFields);
void OnApply_personalized_volume(const Fields &newFields);
void OnApply_loud_sound_reduction(const Fields &newFields);
void OnApply_noise_control_mode(const Fields &newFields);
void OnApply_rssi_min(const Fields &newFields);
void OnApply_device_address(const Fields &newFields);
void OnApply_tray_icon_battery(const Fields &newFields);
void OnApply_tray_quick_connect_enabled(const Fields &newFields);
void OnApply_audio_auto_connect_enabled(const Fields &newFields);
void OnApply_tray_quick_connect_device_id(const Fields &newFields);
void OnApply_battery_on_taskbar(const Fields &newFields);
void OnApply_ppe_cap_level(const Fields &newFields);
void OnApply_adaptive_noise_level(const Fields &newFields);
void OnApply_head_tracking(const Fields &newFields);
void OnApply_auto_update_check(const Fields &newFields);

// Stem gestures. One apply callback covers all eight fields: the table is only meaningful as a
// whole, and the change-detection in ModifiableSafeAccessor fires it for any single edit.
void OnApply_stem_actions(const Fields &newFields);

// Collects the eight persisted gesture fields into the indexed table the protocol layer uses.
Core::AAP::StemActionTable StemActionsOf(const Fields &fields) noexcept;

// Keeps a hand-edited or legacy store from making the low-battery alert absurd.
inline uint8_t NormalizeLowBatteryThreshold(uint8_t value) noexcept
{
    return std::clamp<uint8_t>(value, 5, 50);
}

struct MetaFields {
#define DECLARE_META_FIELD(type, name, dft, ...)                                                   \
    Impl::MetaField<type Fields::*> name{TO_STRING(name), &Fields::name, __VA_ARGS__};
    SETTINGS_FIELDS(DECLARE_META_FIELD)
#undef DECLARE_FIELD
};

inline const auto &GetConstMetaFields()
{
    static MetaFields i;
    return i;
}

LoadResult Load();
void Save(Fields newFields);
// Persists a device-confirmed correction without feeding it back through ApplyObserver as a new
// user command. UI controls are updated separately by the queued consumer.
void SaveWithoutApply(Fields newFields);
void Apply();
Fields GetCurrent();
Fields GetDefault();

using ConstSafeAccessor = Impl::BasicSafeAccessor<const Fields>;

class ModifiableSafeAccessor : public Impl::BasicSafeAccessor<Fields>
{
public:
    using Impl::BasicSafeAccessor<Fields>::BasicSafeAccessor;

    ModifiableSafeAccessor(std::mutex &lock, Fields &fields);
    ~ModifiableSafeAccessor();

private:
    Fields _oldFields;
};

// ConstSafeAccessor ConstAccess();
ModifiableSafeAccessor ModifiableAccess();

} // namespace Core::Settings
