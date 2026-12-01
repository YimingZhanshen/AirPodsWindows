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

#include "Settings.h"

#include <mutex>
#include <boost/pfr.hpp>
#include <magic_enum.hpp>

#include "../Logger.h"
#include "AdaptiveNoiseLevel.h"
#include "SettingsRepository.h"

using namespace boost;

namespace Core::Settings {

namespace {

ApplyObserver *_applyObserver = nullptr;

} // namespace

void SetApplyObserver(ApplyObserver *observer)
{
    _applyObserver = observer;
}

template <class T>
std::string_view LogSensitiveData(const T &value)
{
    return value != std::decay_t<T>{} ? "** MAYBE HAVE VALUE **" : "** MAYBE NO VALUE **";
}

namespace Impl {

ApplyObserver *GetApplyObserver()
{
    return _applyObserver;
}

void NotifyApplyObserver(auto &&invoke)
{
    if (auto *observer = GetApplyObserver(); observer) {
        invoke(*observer);
    }
}

} // namespace Impl

void OnApply_language_locale(const Fields &newFields)
{
    LOG(Info, "OnApply_language_locale: {}", newFields.language_locale);

    const QLocale locale =
        newFields.language_locale.isEmpty() ? QLocale{} : QLocale{newFields.language_locale};
    Impl::NotifyApplyObserver(
        [&](ApplyObserver &observer) { observer.OnLanguageLocaleChanged(locale); });
}

void OnApply_appearance_mode(const Fields &newFields)
{
    LOG(Info, "OnApply_appearance_mode: {}", newFields.appearance_mode);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnAppearanceModeChanged(newFields.appearance_mode);
    });
}

void OnApply_auto_run(const Fields &newFields)
{
    LOG(Info, "OnApply_auto_run: {}", newFields.auto_run);

    Impl::NotifyApplyObserver(
        [&](ApplyObserver &observer) { observer.OnAutoRunChanged(newFields.auto_run); });
}

void OnApply_low_audio_latency(const Fields &newFields)
{
    LOG(Info, "OnApply_low_audio_latency: {}", newFields.low_audio_latency);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnLowAudioLatencyChanged(newFields.low_audio_latency);
    });
}

void OnApply_automatic_ear_detection(const Fields &newFields)
{
    LOG(Info, "OnApply_automatic_ear_detection: {}", newFields.automatic_ear_detection);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnAutomaticEarDetectionChanged(newFields.automatic_ear_detection);
    });
}

void OnApply_ear_detect_sensitivity(const Fields &newFields)
{
    LOG(Info, "OnApply_ear_detect_sensitivity: {}",
        static_cast<int>(newFields.ear_detect_sensitivity));

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnEarDetectSensitivityChanged(newFields.ear_detect_sensitivity);
    });
}

void OnApply_conversational_awareness(const Fields &newFields)
{
    LOG(Info, "OnApply_conversational_awareness: {}", newFields.conversational_awareness);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnConversationalAwarenessChanged(newFields.conversational_awareness);
    });
}

void OnApply_conversational_awareness_volume_percent(const Fields &newFields)
{
    LOG(Info, "OnApply_conversational_awareness_volume_percent: {}",
        newFields.conversational_awareness_volume_percent);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnConversationalAwarenessVolumePercentChanged(
            newFields.conversational_awareness_volume_percent);
    });
}

void OnApply_personalized_volume(const Fields &newFields)
{
    LOG(Info, "OnApply_personalized_volume: {}", newFields.personalized_volume);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnPersonalizedVolumeChanged(newFields.personalized_volume);
    });
}

void OnApply_loud_sound_reduction(const Fields &newFields)
{
    LOG(Info, "OnApply_loud_sound_reduction: {}", newFields.loud_sound_reduction);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnLoudSoundReductionChanged(newFields.loud_sound_reduction);
    });
}

void OnApply_ppe_cap_level(const Fields &newFields)
{
    LOG(Info, "OnApply_ppe_cap_level: {}", newFields.ppe_cap_level);

    Impl::NotifyApplyObserver(
        [&](ApplyObserver &observer) { observer.OnPpeCapLevelChanged(newFields.ppe_cap_level); });
}

// D3: the stored key is user-editable on disk, so hand-set values above 100 are normalized
// here (pure, Qt-free policy) before any observer sees them.
void OnApply_adaptive_noise_level(const Fields &newFields)
{
    const auto level = Core::AAP::NormalizeAdaptiveNoiseLevel(newFields.adaptive_noise_level);
    LOG(Info, "OnApply_adaptive_noise_level: {}", level);

    Impl::NotifyApplyObserver(
        [&](ApplyObserver &observer) { observer.OnAdaptiveNoiseLevelChanged(level); });
}

void OnApply_head_tracking(const Fields &newFields)
{
    LOG(Info, "OnApply_head_tracking: {}", newFields.head_tracking);

    // The persisted field is `head_tracking`; settings changes flow through the intent-driven
    // manager entry point so exactly one send path receives the switch.
    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnHeadTrackingEnabledChanged(newFields.head_tracking);
    });
}

void OnApply_noise_control_mode(const Fields &newFields)
{
    LOG(Info, "OnApply_noise_control_mode: {}", newFields.noise_control_mode);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnNoiseControlModeChanged(newFields.noise_control_mode);
    });
}

void OnApply_rssi_min(const Fields &newFields)
{
    LOG(Info, "OnApply_rssi_min: {}", newFields.rssi_min);

    Impl::NotifyApplyObserver(
        [&](ApplyObserver &observer) { observer.OnRssiMinChanged(newFields.rssi_min); });
}

void OnApply_device_address(const Fields &newFields)
{
    LOG(Info, "OnApply_device_address: {}", LogSensitiveData(newFields.device_address));

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnDeviceAddressChanged(newFields.device_address);
    });
}

void OnApply_tray_icon_battery(const Fields &newFields)
{
    LOG(Info, "OnApply_tray_icon_battery: {}", newFields.tray_icon_battery);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnTrayIconBatteryChanged(newFields.tray_icon_battery);
    });
}

void OnApply_tray_quick_connect_enabled(const Fields &newFields)
{
    LOG(Info, "OnApply_tray_quick_connect_enabled: {}", newFields.tray_quick_connect_enabled);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnTrayQuickConnectEnabledChanged(newFields.tray_quick_connect_enabled);
    });
}

void OnApply_audio_auto_connect_enabled(const Fields &newFields)
{
    LOG(Info, "OnApply_audio_auto_connect_enabled: {}", newFields.audio_auto_connect_enabled);
    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnAudioAutoConnectEnabledChanged(newFields.audio_auto_connect_enabled);
    });
}

void OnApply_auto_update_check(const Fields &newFields)
{
    LOG(Info, "OnApply_auto_update_check: {}", newFields.auto_update_check);
    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnAutoUpdateCheckChanged(newFields.auto_update_check);
    });
}

void OnApply_tray_quick_connect_device_id(const Fields &newFields)
{
    LOG(Info, "OnApply_tray_quick_connect_device_id: {}",
        LogSensitiveData(newFields.tray_quick_connect_device_id));

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnTrayQuickConnectDeviceChanged(newFields.tray_quick_connect_device_id);
    });
}

void OnApply_battery_on_taskbar(const Fields &newFields)
{
    LOG(Info, "OnApply_battery_on_taskbar: {}", newFields.battery_on_taskbar);

    Impl::NotifyApplyObserver([&](ApplyObserver &observer) {
        observer.OnTaskbarBatteryChanged(newFields.battery_on_taskbar);
    });
}

Core::AAP::StemActionTable StemActionsOf(const Fields &fields) noexcept
{
    // Index order is [side][press] with side in {left, right} and press in {single, double,
    // triple, long}; keep it in sync with Core::AAP::StemActionIndex.
    return {
        fields.stem_left_single,  fields.stem_left_double,  fields.stem_left_triple,
        fields.stem_left_long,    fields.stem_right_single, fields.stem_right_double,
        fields.stem_right_triple, fields.stem_right_long,
    };
}

void OnApply_stem_actions(const Fields &newFields)
{
    const auto table = StemActionsOf(newFields);
    LOG(Info, "OnApply_stem_actions: left[{}/{}/{}/{}] right[{}/{}/{}/{}]",
        Core::AAP::StemActionName(table[0]), Core::AAP::StemActionName(table[1]),
        Core::AAP::StemActionName(table[2]), Core::AAP::StemActionName(table[3]),
        Core::AAP::StemActionName(table[4]), Core::AAP::StemActionName(table[5]),
        Core::AAP::StemActionName(table[6]), Core::AAP::StemActionName(table[7]));

    Impl::NotifyApplyObserver(
        [&](ApplyObserver &observer) { observer.OnStemActionsChanged(table); });
}

class Manager : public Helper::Singleton<Manager>
{
protected:
    Manager() : _repository{CreatePersistentRepository()} {}
    friend Helper::Singleton<Manager>;

public:
    LoadResult Load()
    {
        const auto &loadKey = [&](const std::string_view &keyName, auto &value,
                                  bool isSensitive = false) {
            using ValueType = std::decay_t<decltype(value)>;
            using ValueStorageType =
                std::conditional_t<!std::is_enum_v<ValueType>, ValueType, QString>;

            QString qstrKeyName = QString::fromStdString(std::string{keyName});
            if (!_repository->Contains(qstrKeyName)) {
                if (!isSensitive) {
                    LOG(Warn, "The setting key '{}' not found. Current value '{}'.", keyName,
                        value);
                }
                else {
                    LOG(Warn, "The setting key '{}' not found. Current value '{}'.", keyName,
                        LogSensitiveData(value));
                }
                return false;
            }

            QVariant var = _repository->Read(qstrKeyName);
            if (!var.canConvert<ValueStorageType>() ||
                !var.convert(qMetaTypeId<ValueStorageType>()))
            {
                LOG(Warn, "The value of the key '{}' cannot be convert.", keyName);
                return false;
            }

            if constexpr (!std::is_enum_v<ValueType>) {
                value = var.value<ValueStorageType>();
            }
            else {
                auto optValue =
                    magic_enum::enum_cast<ValueType>(var.value<ValueStorageType>().toStdString());
                if (!optValue.has_value()) {
                    LOG(Warn, "enum_cast the value of the key '{}' failed.", keyName);
                    return false;
                }
                value = optValue.value();
            }

            if (!isSensitive) {
                LOG(Info, "Load key succeeded. Key: '{}', Value: '{}'", keyName, value);
            }
            else {
                LOG(Info, "Load key succeeded. Key: '{}', Value: '{}'", keyName,
                    LogSensitiveData(value));
            }
            return true;
        };

        std::lock_guard<std::mutex> lock{_mutex};

        // Load is allowed to retain untouched keys, but never a previous D3 value. A missing or
        // invalid adaptive_noise_level must converge to the compiled default on every load.
        _fields.adaptive_noise_level = Core::AAP::kAdaptiveNoiseLevelDefault;

        std::decay_t<decltype(kFieldsAbiVersion)> abi_version = 0;
        if (!loadKey("abi_version", abi_version)) {
            LOG(Warn, "No abi_version key. Load default settings.");
            _fields = Fields{};
            return LoadResult::NoAbiField;
        }
        else {
            if (abi_version != kFieldsAbiVersion) {
                LOG(Warn, "The settings abi version is incompatible. Local: '{}', Expect: '{}'",
                    abi_version, kFieldsAbiVersion);
                return LoadResult::AbiIncompatible;
            }

            pfr::for_each_field(_fieldsMeta, [&](auto &field) {
                loadKey(field.GetName(), field.GetValue(_fields), field.IsSensitive());
            });
            _fields.adaptive_noise_level =
                Core::AAP::NormalizeAdaptiveNoiseLevel(_fields.adaptive_noise_level);
            _fields.low_battery_threshold =
                NormalizeLowBatteryThreshold(_fields.low_battery_threshold);
            return LoadResult::Successful;
        }
    }

    void Save(Fields newFields)
    {
        std::lock_guard<std::mutex> lock{_mutex};

        newFields.adaptive_noise_level =
            Core::AAP::NormalizeAdaptiveNoiseLevel(newFields.adaptive_noise_level);
        _fields = std::move(newFields);
        SaveWithoutLock();
        ApplyWithoutLock();
    }

    void SaveWithoutApply(Fields newFields)
    {
        std::lock_guard<std::mutex> lock{_mutex};
        _fields = std::move(newFields);
        SaveWithoutLock();
    }

    void Apply()
    {
        std::lock_guard<std::mutex> lock{_mutex};

        ApplyWithoutLock();
    }

    Fields GetCurrent()
    {
        std::lock_guard<std::mutex> lock{_mutex};

        return _fields;
    }

    auto ConstAccess()
    {
        return ConstSafeAccessor{_mutex, _fields};
    }

    auto ModifiableAccess()
    {
        return ModifiableSafeAccessor{_mutex, _fields};
    }

    void SetRepository(std::unique_ptr<Repository> repository)
    {
        if (!repository) {
            return;
        }
        std::lock_guard<std::mutex> lock{_mutex};
        _repository = std::move(repository);
        _fields = Fields{};
    }

private:
    MetaFields _fieldsMeta;

    std::mutex _mutex;
    Fields _fields;
    std::unique_ptr<Repository> _repository;

    void SaveWithoutLock()
    {
        const auto &saveKey = [&]<class T>(
                                  const std::string_view &keyName, const T &value,
                                  bool isSensitive = false, bool isDeprecated = false) {
            QString qstrKeyName = QString::fromStdString(std::string{keyName});

            if (isDeprecated) {
                _repository->Remove(qstrKeyName);
                LOG(Info, "Remove deprecated key succeeded. Key: '{}'", keyName);
                return;
            }

            if constexpr (!std::is_enum_v<T>) {
                _repository->Write(qstrKeyName, value);
            }
            else {
                _repository->Write(
                    qstrKeyName, QString::fromStdString(std::string{magic_enum::enum_name(value)}));
            }

            if (!isSensitive) {
                LOG(Info, "Save key succeeded. Key: '{}', Value: {}", keyName, value);
            }
            else {
                LOG(Info, "Save key succeeded. Key: '{}', Value: {}", keyName,
                    LogSensitiveData(value));
            }
        };

        saveKey("abi_version", kFieldsAbiVersion);

        pfr::for_each_field(_fieldsMeta, [&](const auto &fieldMeta) {
            saveKey(
                fieldMeta.GetName(), fieldMeta.GetValue(_fields), fieldMeta.IsSensitive(),
                fieldMeta.IsDeprecated());
        });
    }

    void ApplyWithoutLock()
    {
        LOG(Info, "ApplyWithoutLock");

        pfr::for_each_field(_fieldsMeta, [&](const auto &fieldMeta) {
            fieldMeta.OnApply().Invoke(std::cref(_fields));
        });
    }

    void ApplyChangedFieldsOnlyWithoutLock(const Fields &oldFields)
    {
        LOG(Info, "ApplyChangedFieldsOnlyWithoutLock");

        pfr::for_each_field(_fieldsMeta, [&](const auto &fieldMeta) {
            if (fieldMeta.GetValue(oldFields) != fieldMeta.GetValue(_fields)) {
                LOG(Info, "Changed field: {}", fieldMeta.GetName());
                fieldMeta.OnApply().Invoke(std::cref(_fields));
            }
        });
    }

    friend class ModifiableSafeAccessor;
};

ModifiableSafeAccessor::ModifiableSafeAccessor(std::mutex &lock, Fields &fields)
    : Impl::BasicSafeAccessor<Fields>{lock, fields}, _oldFields{fields}
{
}

ModifiableSafeAccessor::~ModifiableSafeAccessor()
{
    Manager::GetInstance()._fields.adaptive_noise_level =
        Core::AAP::NormalizeAdaptiveNoiseLevel(Manager::GetInstance()._fields.adaptive_noise_level);
    Manager::GetInstance().SaveWithoutLock();
    Manager::GetInstance().ApplyChangedFieldsOnlyWithoutLock(_oldFields);
}

LoadResult Load()
{
    return Manager::GetInstance().Load();
}

void Save(Fields newFields)
{
    return Manager::GetInstance().Save(std::move(newFields));
}

void SaveWithoutApply(Fields newFields)
{
    return Manager::GetInstance().SaveWithoutApply(std::move(newFields));
}

void Apply()
{
    return Manager::GetInstance().Apply();
}

Fields GetCurrent()
{
    return Manager::GetInstance().GetCurrent();
}

Fields GetDefault()
{

    return Fields{};
}

ConstSafeAccessor ConstAccess()
{
    return Manager::GetInstance().ConstAccess();
}

ModifiableSafeAccessor ModifiableAccess()
{
    return Manager::GetInstance().ModifiableAccess();
}

void SetRepository(std::unique_ptr<Repository> repository)
{
    Manager::GetInstance().SetRepository(std::move(repository));
}
} // namespace Core::Settings
