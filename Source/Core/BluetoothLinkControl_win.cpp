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

#include "BluetoothLinkControl.h"

#if !defined APD_OS_WIN
    #error "This file shouldn't be compiled."
#endif

#include <cassert>

#include "OS/Windows.h"

#include <bthsdpdef.h>
#include <bluetoothapis.h>
#include <devicetopology.h> // IKsControl; the SDK defines it here, not in ksproxy.h
#include <propkeydef.h>     // DEFINE_PROPERTYKEY for the devpkey header below
#include <Functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propvarutil.h>

#include <atomic>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../Logger.h"

namespace Core::BluetoothLink {
namespace {

// Members of the BtAudio KS property set (ksmedia.h). The existing
// QuickConnect path sends KSPROPERTY_ONESHOT_RECONNECT by name; the sibling
// disconnect id is documented in the same set but older SDK headers do not
// always export the constant, so mirror the documented values here and use
// them for both directions to keep the two call sites consistent.
constexpr ULONG kOneShotReconnectId = 0;
constexpr ULONG kOneShotDisconnectId = 1;

// Profile markers observed in BTHENUM filter device instance paths. A device
// instance for a classic audio function ends with the remote BD_ADDR in
// uppercase hex, and the device id embeds the Bluetooth service class GUID:
//   {0000110A|0000110B|0000110C} A2DP source/sink/AV distribution,
//   {0000111E} / BTHHFENUM      hands-free profile.
// Anything that matches neither stays unclassified and is never touched - the
// policy explicitly refuses to guess at unsupported services.
constexpr std::wstring_view kA2dpMarkers[] = {L"0000110A", L"0000110B", L"0000110C"};
constexpr std::wstring_view kHfpMarkers[] = {L"0000111E", L"BTHHFENUM"};

enum class Profile : uint8_t { Unclassified, A2DP, HFP };

class ScopedComApartment final
{
public:
    ScopedComApartment()
    {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        _uninitialize = SUCCEEDED(result);
    }

    ~ScopedComApartment()
    {
        if (_uninitialize) {
            CoUninitialize();
        }
    }

private:
    bool _uninitialize{};
};

std::wstring ToUpper(std::wstring value)
{
    for (auto &ch : value) {
        if (ch >= L'a' && ch <= L'z') {
            ch = ch - L'a' + L'A';
        }
    }
    return value;
}

std::wstring AddressToken(uint64_t address)
{
    wchar_t buffer[17]{};
    swprintf(buffer, 17, L"%012llX", static_cast<unsigned long long>(address));
    return buffer;
}

// Device addresses identify the user's hardware; log just enough to correlate
// lines inside one session (same policy as the diagnostics recorder).
std::string MaskAddressShort(uint64_t address)
{
    wchar_t buffer[17]{};
    swprintf(buffer, 17, L"%012llX", static_cast<unsigned long long>(address));
    std::string suffix;
    suffix.reserve(4);
    for (size_t i = 8; i < 12; ++i) {
        suffix.push_back(static_cast<char>(buffer[i]));
    }
    return "***" + suffix;
}

Profile ClassifyFilter(const std::wstring &filterIdUpper)
{
    for (const auto &marker : kHfpMarkers) {
        if (filterIdUpper.find(marker) != std::wstring::npos) {
            return Profile::HFP;
        }
    }
    for (const auto &marker : kA2dpMarkers) {
        if (filterIdUpper.find(marker) != std::wstring::npos) {
            return Profile::A2DP;
        }
    }
    return Profile::Unclassified;
}

bool FilterBelongsToAddress(const std::wstring &filterIdUpper, const std::wstring &addressToken)
{
    return !addressToken.empty() && filterIdUpper.find(addressToken) != std::wstring::npos;
}

OS::Windows::Com::UniquePtr<IMMDeviceEnumerator> CreateDeviceEnumerator()
{
    OS::Windows::Com::UniquePtr<IMMDeviceEnumerator> enumerator;
    const HRESULT result = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, enumerator.GetIID(),
        reinterpret_cast<void **>(enumerator.ReleaseAndAddressOf()));
    if (FAILED(result)) {
        LOG(Warn, "Create MMDeviceEnumerator failed. HRESULT: {:#x}", result);
        return {};
    }
    return enumerator;
}

// Bluetooth audio endpoints resolve through IConnector::GetDeviceIdConnectedTo
// to the audio driver's KS filter, whose device id has the MMDevice-accepted
// "{2}.\\?\bthenum..." / "{2}.\\?\bthhfenum..." shape. This holds for
// UNPLUGGED (paired, link down) endpoints too - verified on Windows 11 with a
// disconnected headset - which is what makes the one-shot reachable offline.
bool IsBluetoothAudioFilterId(const std::wstring &filterIdUpper)
{
    return filterIdUpper.rfind(L"{2}.\\\\?\\BTH", 0) == 0;
}

// PKEY_Device_ContainerId groups every audio function of one device; the A2DP
// filter id embeds the remote address while the hands-free one does not, so the
// container is how the HFP companion endpoint is tied to the bound device.
std::wstring ReadContainerId(IMMDevice *device)
{
    OS::Windows::Com::UniquePtr<IPropertyStore> store;
    if (device == nullptr ||
        FAILED(device->OpenPropertyStore(STGM_READ, store.ReleaseAndAddressOf())) || !store)
    {
        return {};
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring id;
    if (SUCCEEDED(store->GetValue(PKEY_Device_ContainerId, &value)) && value.vt == VT_CLSID &&
        value.puuid != nullptr)
    {
        wchar_t buffer[64]{};
        if (StringFromGUID2(*value.puuid, buffer, static_cast<int>(std::size(buffer))) > 0) {
            id = ToUpper(buffer);
        }
    }
    PropVariantClear(&value);
    return id;
}

// KSPROPERTY_TYPE_BASICSUPPORT probe for one one-shot id; the BtAudio driver
// advertises support on the GET bit before it will honour the request. A failed
// or short query is unreadable evidence, not proof that the profile is absent.
std::optional<bool> SupportsOneShot(IKsControl &ksControl, ULONG propertyId)
{
    KSPROPERTY property{KSPROPSETID_BtAudio, propertyId, KSPROPERTY_TYPE_BASICSUPPORT};
    ULONG supported{};
    ULONG returned{};
    const HRESULT result = ksControl.KsProperty(
        reinterpret_cast<PKSPROPERTY>(&property), sizeof(property), &supported, sizeof(supported),
        &returned);
    if (FAILED(result) || returned < sizeof(supported)) {
        return std::nullopt;
    }
    return (supported & KSPROPERTY_TYPE_GET) != 0;
}

HRESULT SendOneShot(IKsControl &ksControl, ULONG propertyId)
{
    KSPROPERTY property{KSPROPSETID_BtAudio, propertyId, KSPROPERTY_TYPE_GET};
    ULONG returned{};
    return ksControl.KsProperty(
        reinterpret_cast<PKSPROPERTY>(&property), sizeof(property), nullptr, 0, &returned);
}

// One audio-function filter row of the target device, resolved on the worker.
struct FilterRow {
    Profile profile{Profile::Unclassified};
    DWORD state{};
    std::wstring filterId;
    std::optional<bool> profileConnected;
    std::optional<bool> reconnectSupported;
    std::optional<bool> disconnectSupported;
};

struct FilterCollection {
    std::vector<FilterRow> rows;
    bool readable{};
};

FilterCollection CollectFilters(uint64_t address, bool probeKs, std::stop_token stopToken)
{
    FilterCollection collection;
    collection.readable = true;
    const auto addressToken = AddressToken(address);
    // This runs on every poll of a link attempt; log the generic causes of
    // "unreadable" once per process so a user report can be diagnosed from the
    // log without flooding it.
    static std::atomic<bool> loggedIncompleteCapability{false};
    static std::atomic<bool> loggedFilterOpen{false};
    static std::atomic<bool> loggedEndpointEnumeration{false};

    auto enumerator = CreateDeviceEnumerator();
    if (!enumerator) {
        collection.readable = false;
        return collection;
    }

    // Enumerate paired endpoints in both live states: ACTIVE while the link is
    // up, UNPLUGGED while the paired device is disconnected. The topology
    // connector still resolves to the audio driver's filter in both states.
    OS::Windows::Com::UniquePtr<IMMDeviceCollection> endpoints;
    HRESULT result = enumerator->EnumAudioEndpoints(
        eAll, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED, endpoints.ReleaseAndAddressOf());
    UINT endpointCount{};
    if (FAILED(result) || !endpoints || FAILED(result = endpoints->GetCount(&endpointCount))) {
        if (!loggedEndpointEnumeration.exchange(true)) {
            LOG(Warn, "Audio endpoint enumeration failed. HRESULT: {:#x}", result);
        }
        collection.readable = false;
        return collection;
    }

    struct FilterCandidate {
        std::wstring filterId;
        std::wstring containerId;
        Profile profile;
        bool endpointActive;
        bool addressMatched;
    };
    std::vector<FilterCandidate> candidates;
    for (UINT index = 0; index < endpointCount; ++index) {
        if (stopToken.stop_requested()) {
            collection.readable = false;
            return collection;
        }
        OS::Windows::Com::UniquePtr<IMMDevice> endpoint;
        if (FAILED(endpoints->Item(index, endpoint.ReleaseAndAddressOf())) || !endpoint) {
            continue;
        }
        DWORD endpointState{};
        if (FAILED(endpoint->GetState(&endpointState))) {
            continue;
        }
        auto containerId = ReadContainerId(endpoint.operator->());

        OS::Windows::Com::UniquePtr<IDeviceTopology> topology;
        if (FAILED(endpoint->Activate(
                topology.GetIID(), CLSCTX_ALL, nullptr,
                reinterpret_cast<void **>(topology.ReleaseAndAddressOf()))) ||
            !topology)
        {
            continue;
        }
        UINT connectorCount{};
        if (FAILED(topology->GetConnectorCount(&connectorCount))) {
            continue;
        }
        for (UINT connectorIndex = 0; connectorIndex < connectorCount; ++connectorIndex) {
            OS::Windows::Com::UniquePtr<IConnector> connector;
            if (FAILED(topology->GetConnector(connectorIndex, connector.ReleaseAndAddressOf())) ||
                !connector)
            {
                continue;
            }
            LPWSTR rawId{};
            if (FAILED(connector->GetDeviceIdConnectedTo(&rawId)) || rawId == nullptr) {
                continue;
            }
            std::wstring filterId{rawId};
            CoTaskMemFree(rawId);
            const auto filterIdUpper = ToUpper(filterId);
            if (!IsBluetoothAudioFilterId(filterIdUpper)) {
                continue;
            }
            const auto profile = ClassifyFilter(filterIdUpper);
            if (profile == Profile::Unclassified) {
                continue; // Never touch functions whose service we cannot name.
            }
            candidates.push_back({
                std::move(filterId), containerId, profile,
                endpointState == DEVICE_STATE_ACTIVE,
                FilterBelongsToAddress(filterIdUpper, addressToken)});
        }
    }

    // The A2DP filter id embeds the remote address; every other function of the
    // same device (hands-free in particular) shares its container id instead.
    std::set<std::wstring> boundContainers;
    for (const auto &candidate : candidates) {
        if (candidate.addressMatched && !candidate.containerId.empty()) {
            boundContainers.insert(candidate.containerId);
        }
    }

    struct MergedRow {
        Profile profile{Profile::Unclassified};
        std::wstring filterId;
        bool endpointActive{};
    };
    std::map<std::wstring, MergedRow> mergedRows;
    for (auto &candidate : candidates) {
        const bool bound = candidate.addressMatched ||
                           (!candidate.containerId.empty() &&
                            boundContainers.find(candidate.containerId) != boundContainers.end());
        if (!bound) {
            continue;
        }
        auto &merged = mergedRows[ToUpper(candidate.filterId)];
        merged.profile = candidate.profile;
        merged.filterId = std::move(candidate.filterId);
        merged.endpointActive = merged.endpointActive || candidate.endpointActive;
    }

    for (auto &entry : mergedRows) {
        auto &merged = entry.second;
        if (stopToken.stop_requested()) {
            collection.readable = false;
            return collection;
        }

        // Endpoint state is the link truth Windows itself presents: ACTIVE only
        // while the Bluetooth audio link is up, UNPLUGGED for a paired device
        // whose link is down. The filter device state is not used - it stays
        // ACTIVE even while the link is down.
        FilterRow row;
        row.profile = merged.profile;
        row.filterId = merged.filterId;
        row.state = merged.endpointActive ? DEVICE_STATE_ACTIVE : DEVICE_STATE_UNPLUGGED;
        row.profileConnected = merged.endpointActive;
        if (probeKs) {
            OS::Windows::Com::UniquePtr<IMMDevice> filter;
            HRESULT open =
                enumerator->GetDevice(merged.filterId.c_str(), filter.ReleaseAndAddressOf());
            OS::Windows::Com::UniquePtr<IKsControl> ksControl;
            if (SUCCEEDED(open) && filter) {
                open = filter->Activate(
                    ksControl.GetIID(), CLSCTX_ALL, nullptr,
                    reinterpret_cast<void **>(ksControl.ReleaseAndAddressOf()));
            }
            if (FAILED(open) || !ksControl) {
                if (!loggedFilterOpen.exchange(true)) {
                    LOG(Warn, "BtAudio filter open failed. HRESULT: {:#x}", open);
                }
                collection.readable = false;
                continue;
            }
            auto *control = ksControl.operator->();
            row.reconnectSupported = SupportsOneShot(*control, kOneShotReconnectId);
            row.disconnectSupported = SupportsOneShot(*control, kOneShotDisconnectId);
            if ((!row.reconnectSupported.has_value() || !row.disconnectSupported.has_value()) &&
                !loggedIncompleteCapability.exchange(true))
            {
                // Drivers do not reliably answer BASICSUPPORT for the one-shot
                // properties; an unknown answer must not read as "unreadable".
                // The request itself is the authoritative test.
                LOG(Info,
                    "BtAudio one-shot capability query incomplete (reconnect known: {}, "
                    "disconnect known: {}); relying on the request result",
                    row.reconnectSupported.has_value(), row.disconnectSupported.has_value());
            }
        }
        collection.rows.push_back(std::move(row));
    }

    return collection;
}

void AggregateProfile(
    const std::vector<FilterRow> &rows, Profile profile, ServiceStatus &statusOut)
{
    std::vector<EndpointEvidence> evidence;
    for (const auto &row : rows) {
        if (row.profile != profile) {
            continue;
        }
        const bool available = row.state == DEVICE_STATE_ACTIVE ||
                               row.state == DEVICE_STATE_UNPLUGGED ||
                               row.state == DEVICE_STATE_NOTPRESENT;
        // Unknown capability (no BASICSUPPORT answer) stays controllable: the
        // request itself decides, and only an explicit "unsupported" refuses.
        const auto notRefused = [](std::optional<bool> supported) {
            return supported != std::optional<bool>{false};
        };
        const bool controllable = notRefused(row.reconnectSupported) ||
                                  notRefused(row.disconnectSupported);
        evidence.push_back({true, controllable, row.profileConnected, available, true});
    }
    statusOut = AggregateEndpointEvidence(evidence);
}

struct PairedLink {
    bool known{};
    bool readable{};
    bool connected{};
};

// bthprops read-back of the classic link: fConnected only reports true while
// the ACL link to this exact address is up. Every local radio is inspected; a
// device paired to a later radio must not look absent merely because the first
// radio did not contain it.
PairedLink ReadPairedLink(uint64_t address, std::stop_token stopToken)
{
    PairedLink link;
    if (stopToken.stop_requested()) {
        return link;
    }

    BLUETOOTH_FIND_RADIO_PARAMS radioSearch{};
    radioSearch.dwSize = sizeof(radioSearch);
    bool sawRadio{};
    bool missingOnly = true;
    const auto enumeration = Details::EnumerateRadioHandles<HBLUETOOTH_RADIO_FIND, HANDLE>(
        [&](HANDLE *radio) { return BluetoothFindFirstRadio(&radioSearch, radio); },
        [](HBLUETOOTH_RADIO_FIND search, HANDLE *radio) {
            return BluetoothFindNextRadio(search, radio);
        },
        [](HBLUETOOTH_RADIO_FIND search) { BluetoothFindRadioClose(search); },
        [](HANDLE radio) { CloseHandle(radio); }, [] { return GetLastError(); },
        [&](HANDLE radio) {
            sawRadio = true;
            if (stopToken.stop_requested()) {
                return false;
            }

            BLUETOOTH_DEVICE_INFO info{};
            info.dwSize = sizeof(info);
            info.Address.ullLong = address;
            const auto result = BluetoothGetDeviceInfo(radio, &info);
            if (result == ERROR_SUCCESS) {
                link.readable = true;
                link.known = info.fRemembered != FALSE || info.fAuthenticated != FALSE;
                link.connected = link.connected || info.fConnected != FALSE;
            }
            else if (result == ERROR_NOT_FOUND) {
                link.readable = true;
            }
            else {
                static std::atomic<bool> loggedDeviceInfoFailure{false};
                if (!loggedDeviceInfoFailure.exchange(true)) {
                    LOG(Warn, "BluetoothGetDeviceInfo failed. Error: {}", result);
                }
                missingOnly = false;
            }
            return true;
        });

    if (stopToken.stop_requested()) {
        return {};
    }
    if (!enumeration.started || !enumeration.completed) {
        static std::atomic<bool> loggedRadioFailure{false};
        if (!loggedRadioFailure.exchange(true)) {
            LOG(Warn, "Bluetooth radio enumeration failed (started: {}, completed: {}). Error: {}",
                enumeration.started, enumeration.completed, enumeration.lastError);
        }
        return {};
    }
    if (sawRadio && missingOnly) {
        link.readable = true;
    }
    if (!link.known && !missingOnly) {
        link.readable = false;
    }
    return link;
}

class WindowsAdapter final : public Adapter
{
public:
    std::optional<DeviceLinkState> Query(uint64_t address, std::stop_token stopToken) override
    {
        if (stopToken.stop_requested() || address == 0) {
            return std::nullopt;
        }

        ScopedComApartment apartment;

        const auto link = ReadPairedLink(address, stopToken);
        if (stopToken.stop_requested()) {
            return std::nullopt;
        }
        if (!link.readable) {
            return std::nullopt;
        }
        if (!link.known) {
            DeviceLinkState state;
            state.deviceKnown = false;
            state.linkReadable = link.readable;
            state.linkConnected = link.connected;
            return state;
        }

        // Read-back only needs endpoint state; skip the per-filter KS capability
        // probe. The poll runs every 200 ms for up to fifteen seconds, and a
        // filter that dislikes activation must not make the whole read-back
        // unreadable mid-attempt. Submit still probes before sending.
        const auto filters = CollectFilters(address, false, stopToken);
        if (stopToken.stop_requested()) {
            return std::nullopt;
        }
        if (!filters.readable) {
            return std::nullopt;
        }

        DeviceLinkState state;
        state.deviceKnown = link.known;
        state.linkReadable = link.readable;
        state.linkConnected = link.connected;
        AggregateProfile(filters.rows, Profile::A2DP, state.a2dp);
        AggregateProfile(filters.rows, Profile::HFP, state.hfp);
        return state;
    }

    Failure Submit(uint64_t address, const ActionPlan &plan, std::stop_token stopToken) override
    {
        if (stopToken.stop_requested() || address == 0) {
            return Failure::Cancelled;
        }
        if (!plan.connectA2DP && !plan.connectHFP && !plan.disconnectA2DP && !plan.disconnectHFP) {
            return Failure::NoSupportedService;
        }

        ScopedComApartment apartment;

        // Resolve everything before the first state-changing request, then
        // send one request per driver filter. A rejection on some filters
        // still counts as submitted when another filter accepted: the polling
        // read-back, not this return code, decides the final outcome.
        const auto filters = CollectFilters(address, true, stopToken);
        if (stopToken.stop_requested()) {
            return Failure::Cancelled;
        }
        if (!filters.readable) {
            return Failure::Unreadable;
        }
        auto enumerator = CreateDeviceEnumerator();
        if (!enumerator) {
            return Failure::Unreadable;
        }

        int sent{};
        int rejected{};
        std::set<std::wstring> done;
        for (const auto &row : filters.rows) {
            if (stopToken.stop_requested()) {
                return Failure::Cancelled;
            }

            const bool wantConnect = (row.profile == Profile::A2DP && plan.connectA2DP) ||
                                     (row.profile == Profile::HFP && plan.connectHFP);
            const bool wantDisconnect = (row.profile == Profile::A2DP && plan.disconnectA2DP) ||
                                        (row.profile == Profile::HFP && plan.disconnectHFP);
            if (!wantConnect && !wantDisconnect) {
                continue;
            }
            // Never enable user-disabled functions. UNPLUGGED and NOTPRESENT
            // are valid reconnect targets (notably HFP), while ACTIVE is only
            // skipped when driver evidence proves the profile already up.
            if (row.state != DEVICE_STATE_ACTIVE && row.state != DEVICE_STATE_UNPLUGGED &&
                row.state != DEVICE_STATE_NOTPRESENT)
            {
                continue;
            }
            if (wantConnect && row.profileConnected == std::optional<bool>{true}) {
                continue;
            }
            if (wantDisconnect && row.profileConnected == std::optional<bool>{false}) {
                continue;
            }
            const ULONG propertyId = wantConnect ? kOneShotReconnectId : kOneShotDisconnectId;
            const auto supported = wantConnect ? row.reconnectSupported : row.disconnectSupported;
            if (supported == std::optional<bool>{false}) {
                ++rejected;
                continue;
            }
            if (!done.insert(row.filterId).second) {
                continue;
            }

            // The reconnect path in QuickConnect_win activates IKsControl on
            // exactly this filter device; reuse that shape so a request can
            // only ever reach the target device's own driver instance.
            OS::Windows::Com::UniquePtr<IMMDevice> adapter;
            if (FAILED(enumerator->GetDevice(row.filterId.c_str(), adapter.ReleaseAndAddressOf())))
            {
                ++rejected;
                continue;
            }
            OS::Windows::Com::UniquePtr<IKsControl> ksControl;
            if (FAILED(adapter->Activate(
                    ksControl.GetIID(), CLSCTX_ALL, nullptr,
                    reinterpret_cast<void **>(ksControl.ReleaseAndAddressOf()))) ||
                !ksControl)
            {
                ++rejected;
                continue;
            }
            auto *rawKsControl = ksControl.operator->();
            if (SupportsOneShot(*rawKsControl, propertyId) == std::optional<bool>{false}) {
                ++rejected;
                continue;
            }

            const HRESULT result = SendOneShot(*rawKsControl, propertyId);
            if (FAILED(result)) {
                LOG(Warn, "BtAudio one-shot {} request failed. Device: {}, HRESULT: {:#x}",
                    wantConnect ? "reconnect" : "disconnect", MaskAddressShort(address), result);
                ++rejected;
            }
            else {
                ++sent;
            }
        }

        if (sent == 0) {
            return rejected == 0 ? Failure::NoSupportedService : Failure::RequestRejected;
        }
        return Failure::None;
    }
};

} // namespace

std::unique_ptr<Adapter> CreateWindowsAdapter()
{
    return std::make_unique<WindowsAdapter>();
}

} // namespace Core::BluetoothLink
