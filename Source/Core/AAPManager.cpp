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

#include "AAPManager.h"
#include "AAPMessage.h"
#include "ConnectionDiagnostics.h"
#include "../Logger.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <thread>

#if defined APD_OS_WIN

    #include "MagicAAPWinRT.h"

namespace {

// One transport attempt observes caller cancellation, Manager cancellation, and
// its retired generation through a single stop_token. Generation cancellation
// is polled at attempt boundaries; Manager::CancelConnect also requests the
// shared Manager source, which wakes a driver already blocked in Connect.
class TransportAttemptCancellation
{
public:
    TransportAttemptCancellation(
        std::stop_token callerStop, std::stop_source managerStop, uint64_t generation,
        const std::atomic<uint64_t> &cancelledGeneration)
        : _stop{}, _callerCallback{callerStop, [this] noexcept { _stop.request_stop(); }},
          _managerCallback{managerStop.get_token(), [this] noexcept { _stop.request_stop(); }},
          _generation{generation}, _cancelledGeneration{cancelledGeneration}
    {
        IsRequested();
    }

    std::stop_token Token()
    {
        IsRequested();
        return _stop.get_token();
    }

    bool IsRequested()
    {
        if (_cancelledGeneration.load() == _generation) {
            _stop.request_stop();
        }
        return _stop.stop_requested();
    }

private:
    std::stop_source _stop;
    std::stop_callback<std::function<void()>> _callerCallback;
    std::stop_callback<std::function<void()>> _managerCallback;
    uint64_t _generation;
    const std::atomic<uint64_t> &_cancelledGeneration;
};

} // namespace

namespace Core::AAP {

namespace {

const char *DescribeFailure(ConnectFailure failure)
{
    switch (failure) {
    case ConnectFailure::None:
        return "no failure recorded";
    case ConnectFailure::DriverMissing:
        return "MagicAAP driver unavailable";
    case ConnectFailure::ServiceUnavailable:
        return "device does not expose the AAP service";
    case ConnectFailure::TransportError:
        return "transport could not be established";
    case ConnectFailure::HandshakeFailure:
        return "AAP handshake did not complete";
    case ConnectFailure::NoMatch:
        return "no interface proves the bound address";
    case ConnectFailure::OpenFailed:
        return "exact target interface could not be opened";
    }
    return "unknown failure";
}

// Returns the diagnostics recorder to the preconnect phase when a Connect call ends
// without an established session; Disconnect() and the reader's unexpected end are the
// matching end points for a live one. Without it the next advertisement match would be
// attributed to the attempt that already failed, and the report would lose the evidence
// that the device was seen again.
class AttemptPhaseGuard
{
public:
    explicit AttemptPhaseGuard(AAPAttempt attempt) : _attempt(attempt) {}

    void Succeeded() noexcept
    {
        _live = true;
    }

    ~AttemptPhaseGuard()
    {
        if (!_live) {
            Diagnostics::Recorder::Instance().EndAttempt(_attempt.generation);
        }
    }

private:
    AAPAttempt _attempt;
    bool _live{false};
};

} // namespace

Manager::Manager()
    : _driverInstalledProbe([] { return MagicAAPWinRT::MagicAAPWinRTClient::IsDriverInstalled(); }),
      _driverRunningProbe([] { return MagicAAPWinRT::MagicAAPWinRTClient::IsDriverRunning(); })
{
    // The broker owns serialization and desired state; this layer only answers it with the wire
    // encoding, the connection gate, and the protocol evidence that arrives on the reader.
    _commandBroker = std::make_unique<AAPCommandBroker>(
        [this](const AAPCommand &command, uint64_t generation, std::stop_token stopToken) {
            return SendCommand(command, generation, stopToken);
        },
        [this](const AAPCommandOutcome &outcome) { HandleCommandSettled(outcome); });
}

Manager::~Manager()
{
    Disconnect();
    ShutdownCommands();
}

void Manager::CancelConnect()
{
    std::stop_source connectStop;
    {
        std::lock_guard lock{_mutex};
        if (_attempt.generation != 0) {
            _cancelledGeneration.store(_attempt.generation);
        }
        _sessionStop.request_stop();
        connectStop = _connectStop;
    }
    connectStop.request_stop();

    std::shared_ptr<AAPTransport> pending;
    {
        std::lock_guard lock{_pendingConnectMutex};
        pending = _pendingTransport;
    }
    if (pending) {
        pending->Close();
    }
}

bool Manager::Connect(AAPAttempt attempt, std::stop_token stopToken)
{
    if (attempt.generation == 0 || stopToken.stop_requested() ||
        _cancelledGeneration.load() == attempt.generation)
    {
        return false;
    }

    if (_beforeConnectLockForTest) {
        _beforeConnectLockForTest(attempt);
    }
    std::unique_lock connectLock{_connectMutex};
    const auto cancelled = [&] {
        return stopToken.stop_requested() || _connectStop.get_token().stop_requested() ||
               _cancelledGeneration.load() == attempt.generation;
    };
    Callbacks callbacks;
    std::shared_ptr<AAPTransport> previousTransport;
    std::jthread previousReader;

    {
        std::lock_guard lock{_mutex};
        if (_connected) {
            return _attempt.address == attempt.address && _attempt.generation == attempt.generation;
        }
        if (_connecting) {
            return _attempt.address == attempt.address && _attempt.generation == attempt.generation;
        }

        _connecting = true;
        _attempt = attempt;
        _sessionStop.request_stop();
        _sessionStop = std::stop_source{};
        _connectStop = std::stop_source{};
        callbacks = _callbacks;
        // A new session starts with no battery or device metadata; stale values cannot be
        // attributed to the device that starts on this generation.
        _batterySnapshot.reset();
        _deviceInfo.reset();
        _handshakeAckObserved = false;
        _featureFlagsAckObserved = false;
        _unclassifiedSensorSignatures.clear();

        // A natural EOF intentionally leaves its reader joinable. Retire it before creating the
        // replacement so assignment can never destroy a live thread.
        _readerStop.request_stop();
        previousReader = std::move(_readerThread);
        previousTransport = _transport.exchange(nullptr);
        _usingMagicAAP = false;
    }

    if (previousTransport) {
        previousTransport->Close();
    }
    if (previousReader.joinable()) {
        previousReader.request_stop();
        previousReader.join();
    }

    if (cancelled()) {
        std::lock_guard lock{_mutex};
        _connecting = false;
        _lastConnectFailure.store(ConnectFailure::TransportError);
        return false;
    }

    // BeginAttempt resets the recorder before this generation opens. AdvertisementMatched is
    // recorded afterwards so it cannot be erased by that reset or attributed to an old session.
    Diagnostics::Recorder::Instance().BeginAttempt(attempt.generation);
    Diagnostics::Recorder::Instance().RecordForAttempt(
        attempt.generation, Diagnostics::Step::AdvertisementMatched, true,
        "address=" + Diagnostics::Recorder::MaskAddress(attempt.address));
    AttemptPhaseGuard attemptPhase{attempt};

    ConnectFailure failure = ConnectFailure::None;
    auto transport = ConnectTransport(attempt, stopToken, failure);
    _lastConnectFailure.store(failure);

    if (cancelled()) {
        if (transport) {
            transport->Close();
        }
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::TransportConnect, false, "connect cancelled");
        std::lock_guard lock{_mutex};
        if (_connecting) {
            _connecting = false;
        }
        _lastConnectFailure.store(ConnectFailure::TransportError);
        return false;
    }
    if (!transport) {
        std::lock_guard lock{_mutex};
        if (_connecting) {
            _connecting = false;
        }
        // Only a transport that really came up is recorded as connected; the reason is the
        // one ConnectTransport determined, never a generic "started".
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::TransportConnect, false,
            DescribeFailure(failure));
        LOG(Error, "AAP: All supported transport methods failed");
        return false;
    }

    {
        std::lock_guard lock{_mutex};
        _transport.store(transport);
        _usingMagicAAP = transport->Kind() == AAPTransportKind::MagicAAP;
    }
    Diagnostics::Recorder::Instance().RecordForAttempt(
        attempt.generation, Diagnostics::Step::TransportConnect, true,
        transport->Kind() == AAPTransportKind::MagicAAP ? "MagicAAP device interface established"
                                                        : "L2CAP SEQPACKET link established");
    LOG(Info, "AAP: Transport connected; starting handshake");

    std::vector<std::vector<uint8_t>> pendingPackets;
    const bool initialized = InitializeConnection(transport, attempt, stopToken, pendingPackets);
    const bool connectionCancelled = cancelled();
    if (!initialized || connectionCancelled) {
        transport->Close();
        std::lock_guard lock{_mutex};
        _transport.store(std::shared_ptr<AAPTransport>{});
        _usingMagicAAP = false;
        _connecting = false;
        _lastConnectFailure.store(
            connectionCancelled ? ConnectFailure::TransportError
                                : ConnectFailure::HandshakeFailure);
        return false;
    }

    // Publish the transport gate before opening the broker, but start the reader only afterwards.
    // A submission in the intervening window is retained as desired/TransportClosed rather than
    // sent against a closed gate and misreported as Rejected.
    {
        std::lock_guard lock{_mutex};
        if (cancelled()) {
            _connecting = false;
            _lastConnectFailure.store(ConnectFailure::TransportError);
            transport->Close();
            return false;
        }
        _disconnecting = false;
        _connected = true;
        _connecting = false;
        _lastConnectFailure.store(ConnectFailure::None);
    }
    _commandBroker->BeginSession(attempt.generation);
    bool cancelledAfterOpen = false;
    std::stop_source readerStop;
    {
        std::lock_guard lock{_mutex};
        if (cancelled()) {
            _connecting = false;
            _lastConnectFailure.store(ConnectFailure::TransportError);
            cancelledAfterOpen = true;
        }
        else {
            _readerStop = std::move(readerStop);
            _readerThread = std::jthread{
                [attempt, transport, callbacks, pendingPackets = std::move(pendingPackets),
                 token = _readerStop.get_token(),
                 this] { ReaderLoop(attempt, transport, token, callbacks, pendingPackets); }};
        }
    }
    if (cancelledAfterOpen) {
        _commandBroker->EndSession();
        std::lock_guard lock{_mutex};
        _disconnecting = true;
        _connected = false;
        transport->Close();
        return false;
    }

    // The session is live: everything the user asked for while disconnected goes out in a fixed
    // order. BeginSession also accepts any evidence buffered before the reader started. D3 is
    // replayed only when Adaptive is reported or desired; otherwise it stays desired silently.
    const bool replayAdaptive = GetNoiseControlMode() == NoiseControlMode::Adaptive ||
                                _commandBroker->Desired(AAPCommandKind::SetNoiseControl) ==
                                    static_cast<uint32_t>(NoiseControlMode::Adaptive);
    _commandBroker->ReplayDesiredState(attempt.generation, [replayAdaptive](AAPCommandKind kind) {
        return kind != AAPCommandKind::SetAdaptiveNoiseLevel || replayAdaptive;
    });

    // A settings change can race the handshake replay. The revision check closes that window:
    // changes made while the gate was closed are sent immediately after it opens. This is also the
    // single bounded recovery attempt when the handshake replay failed; a new session always starts
    // with a fresh generation check, irrespective of an earlier session's success.
    {
        std::lock_guard lock{_stemConfigMutex};
        if (!_stemConfigState.Replay(attempt.generation, [&](uint8_t value) {
                return SendPacket(attempt, Packets::BuildStemConfigPacket(value), stopToken);
            }))
        {
            LOG(Warn, "AAP: Failed to send pending stem config after connection");
        }
    }

    if (callbacks.onConnected) {
        callbacks.onConnected(attempt);
    }
    // The session owns the open diagnostic attempt from here; Disconnect() and the reader's
    // unexpected end are its matching end points.
    attemptPhase.Succeeded();
    return true;
}

std::shared_ptr<AAPTransport>
Manager::ConnectTransport(AAPAttempt attempt, std::stop_token stopToken, ConnectFailure &failure)
{
    auto setPending = [this](const std::shared_ptr<AAPTransport> &transport) {
        std::lock_guard lock{_pendingConnectMutex};
        _pendingTransport = transport;
    };
    auto clearPending = [this](const std::shared_ptr<AAPTransport> &transport) {
        std::lock_guard lock{_pendingConnectMutex};
        if (_pendingTransport == transport) {
            _pendingTransport.reset();
        }
    };

    TransportAttemptCancellation attemptCancellation{
        stopToken, _connectStop, attempt.generation, _cancelledGeneration};
    const auto cancelled = [&] { return attemptCancellation.IsRequested(); };

    // One transport attempt: publish it as the pending connect so CancelConnect can close
    // it while the blocking Connect is in flight, then withdraw the pending slot. Returns
    // the transport only when it connected and nobody cancelled meanwhile.
    auto openTransport = [&](std::shared_ptr<AAPTransport> transport,
                             ConnectFailure rejectedFailure) -> std::shared_ptr<AAPTransport> {
        if (_beforePendingPublishForTest) {
            _beforePendingPublishForTest();
        }
        setPending(transport);
        // CancelConnect may have marked this generation after Connect's entry check but
        // before the pending slot became visible. Do not enter a blocking transport call
        // with only the caller token in that window.
        if (cancelled()) {
            clearPending(transport);
            transport->Close();
            failure = rejectedFailure;
            return nullptr;
        }

        // The attempt token observes the caller, the manager and this generation's cancel, so
        // a Close that lands just before the transport enters its own blocking connect loop
        // still wakes it.
        const bool connected = transport->Connect(attempt.address, attemptCancellation.Token());
        clearPending(transport);
        if (connected && !cancelled()) {
            failure = ConnectFailure::None;
            return transport;
        }
        transport->Close();
        failure = rejectedFailure;
        return nullptr;
    };

    // T1 test seam: a hardware-free test parks a real Connect on this factory transport and
    // observes the same pending-publish/CancelConnect handshake the socket path uses.
    if (_transportFactoryForTest) {
        auto injected = _transportFactoryForTest();
        if (!injected) {
            failure = ConnectFailure::TransportError;
            return nullptr;
        }
        return openTransport(std::move(injected), ConnectFailure::TransportError);
    }

    LOG(Info, "AAP: Attempting L2CAP SEQPACKET connection to {} on PSM {}",
        Diagnostics::Recorder::MaskAddress(attempt.address), kPSM);
    auto seqPacket = _transportFactory
                         ? _transportFactory(AAPTransportKind::SeqPacket)
                         : std::shared_ptr<AAPTransport>(CreateSeqPacketTransport().release());
    if (auto connected = openTransport(std::move(seqPacket), ConnectFailure::ServiceUnavailable)) {
        return connected;
    }

    if (cancelled()) {
        failure = ConnectFailure::TransportError;
        return nullptr;
    }

    if (!_driverInstalledProbe()) {
        if (cancelled()) {
            failure = ConnectFailure::TransportError;
            return nullptr;
        }
        LOG(Info, "AAP: MagicAAP driver not installed");
        failure = ConnectFailure::DriverMissing;
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, false, "driver not installed");
        return nullptr;
    }
    if (cancelled()) {
        failure = ConnectFailure::TransportError;
        return nullptr;
    }
    if (!_driverRunningProbe()) {
        if (cancelled()) {
            failure = ConnectFailure::TransportError;
            return nullptr;
        }
        LOG(Warn, "AAP: MagicAAP driver installed but not running");
        failure = ConnectFailure::DriverMissing;
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, false, "driver not running");
        return nullptr;
    }

    std::shared_ptr<AAPTransport> magicAAP;
    bool magicConnected = false;
    try {
        magicAAP = _transportFactory
                       ? _transportFactory(AAPTransportKind::MagicAAP)
                       : std::shared_ptr<AAPTransport>(CreateMagicAAPTransport().release());
        if (magicAAP) {
            setPending(magicAAP);
            magicConnected = magicAAP->Connect(attempt.address, attemptCancellation.Token());
        }
    }
    catch (const std::exception &) {
        // A transport constructor/startup exception is still a failed driver
        // open unless cancellation won the race with startup.
        magicConnected = false;
    }
    clearPending(magicAAP);
    if (cancelled()) {
        if (magicAAP) {
            magicAAP->Close();
        }
        failure = ConnectFailure::TransportError;
        return nullptr;
    }
    if (magicConnected) {
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, true);
        failure = ConnectFailure::None;
        return magicAAP;
    }
    if (magicAAP) {
        magicAAP->Close();
    }
    if (cancelled()) {
        failure = ConnectFailure::TransportError;
        return nullptr;
    }
    const auto bindStatus =
        magicAAP ? magicAAP->LastBindStatus() : MagicAAPWinRT::MagicAAPBindStatus::TransportError;
    switch (bindStatus) {
    case MagicAAPWinRT::MagicAAPBindStatus::NoMatch:
        failure = ConnectFailure::NoMatch;
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, false,
            "no interface proves the bound address and ContainerId");
        break;
    case MagicAAPWinRT::MagicAAPBindStatus::OpenFailed:
        failure = ConnectFailure::OpenFailed;
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, false,
            "exact target interface open failed");
        break;
    case MagicAAPWinRT::MagicAAPBindStatus::DriverMissing:
        failure = ConnectFailure::DriverMissing;
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, false,
            "driver unavailable during bind");
        break;
    case MagicAAPWinRT::MagicAAPBindStatus::TransportError:
    case MagicAAPWinRT::MagicAAPBindStatus::Cancelled:
    default:
        failure = ConnectFailure::TransportError;
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::DriverOpen, false,
            "transport or receiver startup failed");
        break;
    }
    return nullptr;
}

void Manager::Disconnect()
{
    CancelConnect();
    std::lock_guard connectLock{_connectMutex};
    // Close the broker before _connected/_disconnecting make the loss observable. A submission in
    // this window is retained as desired/TransportClosed, and active flights settle without
    // rollback.
    _commandBroker->EndSession();
    Callbacks::FnOnDisconnectedT callback;
    AAPAttempt attempt;
    std::shared_ptr<AAPTransport> transport;
    std::jthread reader;

    {
        std::lock_guard lock{_mutex};
        _sessionStop.request_stop();
        _readerStop.request_stop();
        _disconnecting = true;
        attempt = _attempt;
        const bool wasConnected = _connected.exchange(false);
        _connecting = false;
        _headTrackingActive = false;
        _usingMagicAAP = false;
        transport = _transport.exchange(nullptr);
        reader = std::move(_readerThread);
        if (wasConnected) {
            callback = _callbacks.onDisconnected;
        }
    }

    // Fixed shutdown order: Close wakes Receive, request stop is already active, then join.
    if (transport) {
        transport->Close();
    }
    if (reader.joinable()) {
        reader.join();
    }

    {
        std::lock_guard lock{_mutex};
        ReleaseAttRead();
        _noiseControlMode.reset();
        _listeningModeConfigs.reset();
        _conversationalAwarenessState.reset();
        _personalizedVolumeState.reset();
        _automaticEarDetectionState.reset();
        _loudSoundReductionState.reset();
        _batterySnapshot.reset();
        _ppeCapLevel.reset();
        _handshakeAckObserved = false;
        _featureFlagsAckObserved = false;
        _unclassifiedSensorSignatures.clear();
        // Privacy + correctness: device information (serials) belongs to this
        // session only (blueprint 2.1).
        _deviceInfo.reset();
        _adaptiveNoiseLevel.reset();
        _attPathState.store(AttPathState::Unknown);
        _attProbeDeadlineMs.store(0);
    }

    LOG(Info, "AAP: Disconnected");
    Diagnostics::Recorder::Instance().RecordForAttempt(
        attempt.generation, Diagnostics::Step::Disconnect, true);
    // The attempt is over: the next scanner/advertisement events belong to the following
    // generation, and this one stays in the report as the most recent attempt.
    Diagnostics::Recorder::Instance().EndAttempt(attempt.generation);
    if (callback) {
        callback(attempt);
    }
}

bool Manager::IsConnected() const
{
    return _connected && !_disconnecting;
}

AAPAttempt Manager::GetLastAttempt() const
{
    std::lock_guard lock{_mutex};
    return _attempt;
}

std::optional<AAPBatterySnapshot> Manager::GetBatterySnapshot() const
{
    std::lock_guard lock{_mutex};
    return _batterySnapshot;
}

bool Manager::IsCurrentAttempt(AAPAttempt attempt) const
{
    std::lock_guard lock{_mutex};
    return IsCurrentAttemptLocked(attempt);
}

bool Manager::IsCurrentAttemptLocked(AAPAttempt attempt) const
{
    return attempt.generation != 0 && _connected && _attempt.address == attempt.address &&
           _attempt.generation == attempt.generation;
}

std::optional<uint8_t> Manager::GetListeningModeConfigs() const
{
    std::lock_guard lock{_mutex};
    return _listeningModeConfigs;
}

bool Manager::SetNoiseControlMode(NoiseControlMode mode)
{
    return SubmitCommand(
               {AAPCommandKind::SetNoiseControl, static_cast<uint32_t>(Helper::ToUnderlying(mode))})
        .accepted;
}

bool Manager::SetNoiseControlMode(
    NoiseControlMode mode, AAPAttempt attempt, std::stop_token stopToken)
{
    if (stopToken.stop_requested() || _cancelledGeneration.load() == attempt.generation) {
        return false;
    }
    if (_beforeAttemptNoiseControlLockForTest) {
        _beforeAttemptNoiseControlLockForTest();
    }
    std::lock_guard lock{_mutex};
    if (stopToken.stop_requested() || _cancelledGeneration.load() == attempt.generation ||
        !IsCurrentAttemptLocked(attempt))
    {
        return false;
    }
    return _commandBroker
        ->Submit(
            {AAPCommandKind::SetNoiseControl, static_cast<uint32_t>(Helper::ToUnderlying(mode))},
            stopToken)
        .accepted;
}

std::optional<NoiseControlMode> Manager::GetNoiseControlMode() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _noiseControlMode;
}

bool Manager::SetConversationalAwareness(bool enable)
{
    return SubmitCommand({AAPCommandKind::SetConversationalAwareness,
                          static_cast<uint32_t>(enable ? 0x01 : 0x02)})
        .accepted;
}

std::optional<ConversationalAwarenessState> Manager::GetConversationalAwarenessState() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _conversationalAwarenessState;
}

bool Manager::SetPersonalizedVolume(bool enable)
{
    return SubmitCommand(
               {AAPCommandKind::SetPersonalizedVolume, static_cast<uint32_t>(enable ? 0x01 : 0x02)})
        .accepted;
}

std::optional<PersonalizedVolumeState> Manager::GetPersonalizedVolumeState() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _personalizedVolumeState;
}

bool Manager::SetAutomaticEarDetection(bool enable)
{
    return SubmitCommand({AAPCommandKind::SetAutomaticEarDetection,
                          static_cast<uint32_t>(enable ? 0x01 : 0x02)})
        .accepted;
}

std::optional<bool> Manager::GetAutomaticEarDetectionState() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _automaticEarDetectionState;
}

bool Manager::SetLoudSoundReduction(bool enable)
{
    return SubmitCommand(
               {AAPCommandKind::SetLoudSoundReduction, static_cast<uint32_t>(enable ? 0x01 : 0x00)})
        .accepted;
}

std::optional<LoudSoundReductionState> Manager::GetLoudSoundReductionState() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _loudSoundReductionState;
}

bool Manager::SetPpeCapLevel(uint8_t level)
{
    return SubmitCommand({AAPCommandKind::SetPpeCapLevel, NormalizePpeCapLevel(level)}).accepted;
}

std::optional<uint8_t> Manager::GetPpeCapLevel() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _ppeCapLevel;
}

std::optional<AAPDeviceInfo> Manager::GetDeviceInfo() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _deviceInfo;
}

std::optional<uint8_t> Manager::GetAdaptiveNoiseLevel() const
{
    std::lock_guard<std::mutex> lock{_mutex};
    return _adaptiveNoiseLevel;
}

bool Manager::SetAdaptiveNoiseLevel(uint8_t level)
{
    return SubmitCommand({AAPCommandKind::SetAdaptiveNoiseLevel, FilteringStrengthToWire(level)})
        .accepted;
}

bool Manager::SetStemConfig(uint8_t mask)
{
    std::lock_guard lock{_stemConfigMutex};
    _stemConfigState.SetMask(mask);
    if (!_connected) {
        LOG(Info, "AAP: Saved stem config mask 0x{:02X} for the next connection",
            _stemConfigState.Mask());
        return true;
    }

    const auto attempt = GetLastAttempt();
    if (!_stemConfigState.Replay(attempt.generation, [&](uint8_t value) {
            return SendPacket(attempt, Packets::BuildStemConfigPacket(value), {});
        }))
    {
        LOG(Warn, "AAP: Failed to send stem config mask 0x{:02X}", _stemConfigState.Mask());
        return false;
    }
    LOG(Info, "AAP: Set stem config mask to 0x{:02X}", _stemConfigState.Mask());
    return true;
}

bool Manager::IsHeadTrackingActive() const
{
    return _headTrackingActive;
}

AAPCommandResult Manager::SubmitCommand(AAPCommand command, std::stop_token stopToken)
{
    if (!_connected && stopToken.stop_requested()) {
        return {false, false, AAPCommandFailure::Rejected};
    }
    CommandMode(command.kind, command.value);
    if (!_connected) {
        // A disconnected submit is desired-state bookkeeping, never a late write on a retiring
        // session. Serialize it with settlement application so an offline replacement cannot race
        // a cache update from the previous request.
        std::lock_guard lock{_mutex};
        if (stopToken.stop_requested()) {
            return {false, false, AAPCommandFailure::Rejected};
        }
        if (!_connected) {
            return _commandBroker->RecordDesired(command);
        }
    }
    if (command.kind == AAPCommandKind::SetAdaptiveNoiseLevel && IsConnected()) {
        std::optional<NoiseControlMode> reportedMode;
        {
            std::lock_guard lock{_mutex};
            reportedMode = _noiseControlMode;
        }
        if (_beforeAdaptiveEligibilityForTest) {
            _beforeAdaptiveEligibilityForTest();
        }
        // Mode notifications take this same lock before touching desired/queued state. Keeping
        // the eligibility decision and desired recording in one critical section prevents an
        // Adaptive notification from observing the old desired/cache pair and queueing nothing.
        // Re-read after the test rendezvous: the notification may have changed the mode since the
        // first snapshot. Lock order is always Manager -> Broker; the broker never calls back while
        // holding its mutex, and its wire worker takes the manager lock after releasing it.
        std::lock_guard lock{_mutex};
        if (stopToken.stop_requested()) {
            return {false, false, AAPCommandFailure::Rejected};
        }
        if (!_connected) {
            return _commandBroker->Submit(command, stopToken);
        }
        reportedMode = _noiseControlMode;
        const bool pendingAdaptive =
            !reportedMode.has_value() && _commandBroker->Desired(AAPCommandKind::SetNoiseControl) ==
                                             static_cast<uint32_t>(NoiseControlMode::Adaptive);
        if (reportedMode != NoiseControlMode::Adaptive && !pendingAdaptive) {
            // Settings may change while disconnected/Off/unknown. Remember the desired filtering
            // strength without queueing a command that can only produce a false rejection.
            auto result = _commandBroker->RecordDesired(command);
            if (result.failure == AAPCommandFailure::TransportClosed) {
                return {false, false, std::nullopt, result.requestId};
            }
            return result;
        }
        return _commandBroker->Submit(command, stopToken);
    }
    // Submit and HandleCommandSettled share this lock: a newer request cannot be installed between
    // the settlement's identity check and its cache update.
    if (_beforeCommandSubmitLockForTest) {
        _beforeCommandSubmitLockForTest();
    }
    std::lock_guard lock{_mutex};
    if (stopToken.stop_requested()) {
        return {false, false, AAPCommandFailure::Rejected};
    }
    if (!_connected) {
        return _commandBroker->RecordDesired(command);
    }
    return _commandBroker->Submit(command, stopToken);
}

std::optional<uint32_t> Manager::DesiredCommand(AAPCommandKind kind) const
{
    return _commandBroker->Desired(kind);
}

std::optional<uint32_t> Manager::ConfirmedCommand(AAPCommandKind kind) const
{
    return _commandBroker->Confirmed(kind);
}

uint64_t Manager::LatestCommandRequest(AAPCommandKind kind) const
{
    return _commandBroker->LatestRequest(kind);
}

bool Manager::IsCurrentCommandRequest(AAPCommandKind kind, uint64_t requestId) const
{
    return _commandBroker->IsCurrentRequest(kind, requestId);
}

bool Manager::HasPendingCommand(AAPCommandKind kind) const
{
    return _commandBroker->HasPendingCommand(kind);
}

void Manager::RefreshCommand(AAPCommandKind kind)
{
    std::shared_ptr<AAPTransport> transport;
    AAPAttempt attempt;
    {
        std::lock_guard lock{_mutex};
        if (!_connected || _disconnecting) {
            return;
        }
        transport = _transport.load();
        attempt = _attempt;
    }
    if (kind == AAPCommandKind::SetLoudSoundReduction) {
        const auto readToken = AcquireAttRead(attempt, 0, {});
        if (readToken != 0) {
            if (!SendPacket(transport, Att::BuildReadRequest(Att::kLoudSoundReductionHandle), {})) {
                ReleaseAttRead(readToken);
            }
            // The response releases the owner and is treated as baseline evidence.
        }
        return;
    }
    // Re-subscribing requests current settings notifications without inventing a desired value.
    SendPacket(transport, Packets::RequestNotifications, {});
}

AAPConfirmMode Manager::CommandMode(AAPCommandKind kind, uint32_t value) const
{
    // ATT-on-AAP is unverified on Windows. Without a proven read path, silence cannot distinguish
    // an applied LSR write from an ignored one, so do not manufacture a timeout/rollback.
    if (kind == AAPCommandKind::SetLoudSoundReduction &&
        GetAttPathState() != AttPathState::Confirmed)
    {
        _commandBroker->SetConfirmMode(kind, AAPConfirmMode::Unverifiable);
    }
    return _commandBroker->Mode(kind, value);
}

bool Manager::WaitForCommandsIdle(std::chrono::milliseconds timeout)
{
    return _commandBroker->WaitForIdle(timeout);
}

void Manager::ShutdownCommands()
{
    _commandBroker->Shutdown();
}

bool Manager::SendCommand(const AAPCommand &command, uint64_t generation, std::stop_token stopToken)
{
    AAPAttempt attempt;
    {
        std::lock_guard lock{_mutex};
        if (!_connected || _disconnecting || _attempt.generation != generation ||
            stopToken.stop_requested())
        {
            return false;
        }
        attempt = _attempt;
    }

    std::vector<uint8_t> packet;
    switch (command.kind) {
    case AAPCommandKind::SetNoiseControl:
        if (command.value < 0x01 || command.value > 0x04) {
            return false;
        }
        packet = Packets::BuildNoiseControlPacket(static_cast<NoiseControlMode>(command.value));
        break;
    case AAPCommandKind::SetConversationalAwareness:
        if (command.value < 0x01 || command.value > 0x02) {
            return false;
        }
        packet = Packets::BuildConversationalAwarenessPacket(command.value == 0x01);
        break;
    case AAPCommandKind::SetPersonalizedVolume:
        if (command.value < 0x01 || command.value > 0x02) {
            return false;
        }
        packet = Packets::BuildPersonalizedVolumePacket(command.value == 0x01);
        break;
    case AAPCommandKind::SetLoudSoundReduction:
        if (command.value > 0x01) {
            return false;
        }
        packet = Packets::BuildLoudSoundReductionPacket(command.value == 0x01);
        break;
    case AAPCommandKind::SetPpeCapLevel:
        packet =
            Packets::BuildPpeCapLevelPacket(static_cast<uint8_t>(std::min(command.value, 100U)));
        break;
    case AAPCommandKind::SetAdaptiveNoiseLevel:
        packet = Packets::BuildAdaptiveNoisePacket(
            FilteringStrengthToWire(static_cast<uint8_t>(std::min(command.value, 100U))));
        break;
    case AAPCommandKind::SetAutomaticEarDetection:
        if (command.value < 0x01 || command.value > 0x02) {
            return false;
        }
        packet = Packets::BuildAutomaticEarDetectionPacket(command.value == 0x01);
        break;
    case AAPCommandKind::SetHeadTracking:
        if (command.value > 0x01) {
            return false;
        }
        packet = command.value ? Packets::StartHeadTracking : Packets::StopHeadTracking;
        break;
    default:
        return false;
    }

    const bool adaptive = command.kind == AAPCommandKind::SetAdaptiveNoiseLevel;
    if (!SendPacketForAttempt(
            attempt, packet, stopToken,
            adaptive ? std::optional{NoiseControlMode::Adaptive} : std::nullopt, adaptive))
    {
        return false;
    }
    if (command.kind == AAPCommandKind::SetLoudSoundReduction) {
        // The write has no response. A read in the same serial slot supplies the readback; failure
        // to issue that read is not proof that the already-written value was rejected. The startup
        // probe and this read share one pending-ATT owner so responses cannot confirm each other.
        const auto readToken = AcquireAttRead(attempt, command.requestId, stopToken);
        if (readToken != 0) {
            if (!SendPacketForAttempt(
                    attempt, Att::BuildReadRequest(Att::kLoudSoundReductionHandle), stopToken))
            {
                ReleaseAttRead(readToken);
            }
        }
    }
    // A successful write only starts the confirmation window. IsHeadTrackingActive changes in
    // HandleCommandSettled, never optimistically here.
    return true;
}

void Manager::RouteCommandEcho(AAPCommand command, AAPAttempt attempt)
{
    if (IsCurrentAttempt(attempt)) {
        _commandBroker->OnEcho(command, attempt.generation);
    }
}

void Manager::HandleCommandSettled(const AAPCommandOutcome &outcome)
{
    const auto isCurrentRequest = [&] {
        return outcome.requestId == 0
                   ? _commandBroker->LatestRequest(outcome.command.kind) == 0
                   : _commandBroker->IsCurrentRequest(outcome.command.kind, outcome.requestId);
    };
    const bool showValue = outcome.settlement == AAPCommandSettlement::Confirmed ||
                           outcome.settlement == AAPCommandSettlement::AppliedUnconfirmed ||
                           outcome.rollBackDesired;
    const auto value = outcome.rollBackDesired ? outcome.rollbackValue
                                               : std::optional<uint32_t>{outcome.command.value};
    if (!showValue || !value.has_value()) {
        Callbacks callbacks;
        AAPAttempt attempt;
        {
            std::lock_guard lock{_mutex};
            const bool transportClosed =
                outcome.settlement == AAPCommandSettlement::TransportClosed;
            if (!_connected || outcome.generation != _attempt.generation) {
                if (!transportClosed || outcome.generation != _attempt.generation ||
                    !isCurrentRequest())
                {
                    return;
                }
            }
            else if (!isCurrentRequest()) {
                return;
            }
            if (_afterCommandIdentityCheckForTest) {
                _afterCommandIdentityCheckForTest();
            }
            callbacks = _callbacks;
            attempt = {_attempt.address, outcome.generation};
            if (outcome.command.kind == AAPCommandKind::SetHeadTracking &&
                (_connected && _attempt.generation == outcome.generation) &&
                (outcome.settlement == AAPCommandSettlement::TimedOut ||
                 outcome.settlement == AAPCommandSettlement::Rejected))
            {
                _headTrackingActive.store(false);
            }
        }
        if (callbacks.onCommandSettled) {
            callbacks.onCommandSettled(outcome, attempt);
        }
        return;
    }

    AAPAttempt attempt{0, outcome.generation};
    Callbacks callbacks;
    std::optional<NoiseControlMode> noise;
    std::optional<ConversationalAwarenessState> conversation;
    std::optional<PersonalizedVolumeState> personalized;
    std::optional<LoudSoundReductionState> loudSound;
    std::optional<uint8_t> ppe;
    std::optional<uint8_t> adaptive;
    std::optional<bool> earDetection;
    {
        std::lock_guard lock{_mutex};
        if (!_connected || outcome.generation != _attempt.generation || !isCurrentRequest()) {
            return;
        }
        if (_afterCommandIdentityCheckForTest) {
            _afterCommandIdentityCheckForTest();
        }
        attempt.address = _attempt.address;
        callbacks = _callbacks;
        switch (outcome.command.kind) {
        case AAPCommandKind::SetNoiseControl:
            if (*value >= 0x01 && *value <= 0x04) {
                _noiseControlMode = static_cast<NoiseControlMode>(*value);
                noise = _noiseControlMode;
            }
            break;
        case AAPCommandKind::SetConversationalAwareness:
            if (*value >= 0x01 && *value <= 0x02) {
                _conversationalAwarenessState = *value == 0x01
                                                    ? ConversationalAwarenessState::Enabled
                                                    : ConversationalAwarenessState::Disabled;
                conversation = _conversationalAwarenessState;
            }
            break;
        case AAPCommandKind::SetPersonalizedVolume:
            if (*value >= 0x01 && *value <= 0x02) {
                _personalizedVolumeState = *value == 0x01 ? PersonalizedVolumeState::Enabled
                                                          : PersonalizedVolumeState::Disabled;
                personalized = _personalizedVolumeState;
            }
            break;
        case AAPCommandKind::SetLoudSoundReduction:
            _loudSoundReductionState = *value == 0x01 ? LoudSoundReductionState::Enabled
                                                      : LoudSoundReductionState::Disabled;
            loudSound = _loudSoundReductionState;
            break;
        case AAPCommandKind::SetPpeCapLevel:
            _ppeCapLevel = static_cast<uint8_t>(std::min(*value, 100U));
            ppe = _ppeCapLevel;
            break;
        case AAPCommandKind::SetAdaptiveNoiseLevel:
            _adaptiveNoiseLevel =
                FilteringStrengthFromWire(static_cast<uint8_t>(std::min(*value, 100U)));
            adaptive = _adaptiveNoiseLevel;
            break;
        case AAPCommandKind::SetAutomaticEarDetection:
            if (*value >= 0x01 && *value <= 0x02) {
                _automaticEarDetectionState = *value == 0x01;
                earDetection = _automaticEarDetectionState;
            }
            break;
        case AAPCommandKind::SetHeadTracking:
            if (_connected && _attempt.generation == outcome.generation) {
                _headTrackingActive.store(*value != 0);
            }
            break;
        default:
            break;
        }
    }

    switch (outcome.command.kind) {
    case AAPCommandKind::SetNoiseControl:
        if (callbacks.onNoiseControlChanged && noise) {
            callbacks.onNoiseControlChanged(*noise, attempt);
        }
        break;
    case AAPCommandKind::SetConversationalAwareness:
        if (callbacks.onConversationalAwarenessChanged && conversation) {
            callbacks.onConversationalAwarenessChanged(*conversation, attempt);
        }
        break;
    case AAPCommandKind::SetPersonalizedVolume:
        if (callbacks.onPersonalizedVolumeChanged && personalized) {
            callbacks.onPersonalizedVolumeChanged(*personalized, attempt);
        }
        break;
    case AAPCommandKind::SetLoudSoundReduction:
        if (callbacks.onLoudSoundReductionChanged && loudSound) {
            callbacks.onLoudSoundReductionChanged(*loudSound, attempt);
        }
        break;
    case AAPCommandKind::SetPpeCapLevel:
        if (callbacks.onPpeCapLevelChanged && ppe) {
            callbacks.onPpeCapLevelChanged(*ppe, attempt);
        }
        break;
    case AAPCommandKind::SetAdaptiveNoiseLevel:
        if (callbacks.onAdaptiveNoiseLevelChanged && adaptive) {
            callbacks.onAdaptiveNoiseLevelChanged(*adaptive, attempt);
        }
        break;
    case AAPCommandKind::SetAutomaticEarDetection:
        if (callbacks.onAutomaticEarDetectionChanged && earDetection) {
            callbacks.onAutomaticEarDetectionChanged(*earDetection, attempt);
        }
        break;
    default:
        break;
    }
    if (callbacks.onCommandSettled) {
        callbacks.onCommandSettled(outcome, attempt);
    }
}

void Manager::SetCallbacks(Callbacks callbacks)
{
    std::lock_guard<std::mutex> lock{_mutex};
    _callbacks = std::move(callbacks);
}

//////////////////////////////////////////////////
// ATT path probe (blueprint 0.3)
//

AttPathState Manager::GetAttPathState() const
{
    // Snapshot the attempt before taking _attReadMutex: every other path nests those two
    // locks in this order, so inverting them here could deadlock a concurrent Disconnect.
    AAPAttempt attempt;
    {
        std::lock_guard<std::mutex> attemptLock{_mutex};
        attempt = _attempt;
    }
    std::unique_lock<std::mutex> lock{_attReadMutex};
    auto state = _attPathState.load();
    if (state == AttPathState::Pending) {
        // Lazily resolve the probe outcome once its 500ms window has passed.
        auto nowMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(AttNow().time_since_epoch())
                .count();
        if (nowMs >= _attProbeDeadlineMs.load()) {
            _attPathState.store(AttPathState::Unconfirmed);
            if (_attReadOwner && _attReadOwner->probe) {
                _attReadOwner.reset();
                _attReadCondition.notify_all();
            }
            Diagnostics::Recorder::Instance().RecordForAttempt(
                attempt.generation, Diagnostics::Step::AttProbe, false,
                "no ATT answer within 500ms");
            state = AttPathState::Unconfirmed;
        }
    }
    return state;
}

uint64_t Manager::AcquireAttRead(AAPAttempt attempt, uint64_t requestId, std::stop_token stopToken)
{
    std::unique_lock<std::mutex> lock{_attReadMutex};
    while (_attReadOwner && !stopToken.stop_requested()) {
        if (_attReadOwner->attempt.address != attempt.address ||
            _attReadOwner->attempt.generation != attempt.generation || _disconnecting)
        {
            return 0;
        }
        const auto now = AttNow();
        if (_attReadOwner->probe || now >= _attReadOwner->expiresAt) {
            if (_attReadOwner->probe && now < _attReadOwner->expiresAt) {
                _attReadCondition.wait_for(lock, std::chrono::milliseconds{10});
                continue;
            }
            if (!_attReadOwner->probe) {
                // ATT read responses carry no handle or token, so a late answer to the unanswered
                // read would be attributed to any successor reservation. Drop the stale owner and
                // refuse this read: the command settles AppliedUnconfirmed, and the next command
                // gets a clean reservation.
                _commandBroker->SetConfirmMode(
                    AAPCommandKind::SetLoudSoundReduction, AAPConfirmMode::Unverifiable);
                _attReadOwner.reset();
                _attReadCondition.notify_all();
                return 0;
            }
            _attPathState.store(AttPathState::Unconfirmed);
            // Once the probe is late its answer cannot be told apart from a command readback
            // (0x0B carries no handle), so refuse this read instead of installing a successor
            // reservation that the stale answer could falsely confirm. Withdraw evidence so a
            // replayed LSR flight settles as applied-unconfirmed instead of timing out.
            _commandBroker->SetConfirmMode(
                AAPCommandKind::SetLoudSoundReduction, AAPConfirmMode::Unverifiable);
            _attReadOwner.reset();
            _attReadCondition.notify_all();
            return 0;
        }
        _attReadCondition.wait_for(lock, std::chrono::milliseconds{10});
    }
    if (stopToken.stop_requested() || _disconnecting || _attReadOwner) {
        return 0;
    }
    do {
        ++_nextAttReadToken;
    } while (_nextAttReadToken == 0);
    const auto token = _nextAttReadToken;
    _attReadOwner =
        AttReadOwner{attempt, requestId, false, AttNow() + std::chrono::seconds{2}, token};
    return token;
}

void Manager::ReleaseAttRead(std::optional<uint64_t> token)
{
    std::lock_guard lock{_attReadMutex};
    if (_attReadOwner && (!token || _attReadOwner->token == *token)) {
        _attReadOwner.reset();
        _attReadCondition.notify_all();
    }
}

std::chrono::steady_clock::time_point Manager::AttNow() const
{
    return _attNowForTest ? _attNowForTest() : std::chrono::steady_clock::now();
}

void Manager::StartAttProbe(
    const std::shared_ptr<AAPTransport> &transport, std::stop_token stopToken)
{
    // One-shot probe: ask for the loud-sound-reduction value. Any ATT answer
    // (even an error response) proves the firmware accepts ATT on this pipe;
    // no answer within the window marks the path unconfirmed. Never retried.
    auto packet = Att::BuildReadRequest(Att::kLoudSoundReductionHandle);
    AAPAttempt attempt;
    {
        std::lock_guard lock{_mutex};
        attempt = _attempt;
    }
    const auto now = AttNow();
    const auto expiresAt = now + std::chrono::milliseconds{500};
    const auto nowMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    _attProbeDeadlineMs.store(nowMs + 500);
    uint64_t token{0};
    {
        std::lock_guard lock{_attReadMutex};
        do {
            ++_nextAttReadToken;
        } while (_nextAttReadToken == 0);
        token = _nextAttReadToken;
        _attReadOwner = AttReadOwner{attempt, 0, true, expiresAt, token};
    }
    // Pending is published before the write: a device that answers immediately confirms the
    // path while SendPacket is still on the stack, and only the failure path below may
    // downgrade it to Unconfirmed.
    _attPathState.store(AttPathState::Pending);
    if (!SendPacket(transport, packet, stopToken)) {
        ReleaseAttRead(token);
        _attPathState.store(AttPathState::Unconfirmed);
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::AttProbe, false, "send failed");
        return;
    }

    Diagnostics::Recorder::Instance().RecordPendingForAttempt(
        attempt.generation, Diagnostics::Step::AttProbe, "probe sent, waiting up to 500ms");
    LOG(Info, "AAP: Sent ATT probe (read handle 0x{:02X}), waiting up to 500ms",
        Att::kLoudSoundReductionHandle);
}

void Manager::ProcessAttFrame(
    const std::vector<uint8_t> &packet, AAPAttempt attempt, const Callbacks &callbacks)
{
    // A retired session's late answer must not touch the current session's probe state:
    // drop it before the reservation, the cache or the diagnostic log can be written on
    // behalf of an attempt that is no longer current.
    if (!IsCurrentAttempt(attempt)) {
        return;
    }

    const auto takeOwner = [&](std::optional<uint16_t> handle) -> std::optional<AttReadOwner> {
        std::lock_guard lock{_attReadMutex};
        if (!_attReadOwner || _attReadOwner->attempt.address != attempt.address ||
            _attReadOwner->attempt.generation != attempt.generation ||
            AttNow() >= _attReadOwner->expiresAt ||
            (handle && *handle != Att::kLoudSoundReductionHandle))
        {
            return std::nullopt;
        }
        auto owner = *_attReadOwner;
        _attReadOwner.reset();
        _attReadCondition.notify_all();
        return owner;
    };

    // Read response (0x0B): we only ever issue one kind of read — handle 0x1B —
    // so the value belongs to loud sound reduction only while that read is pending.
    if (Att::IsReadResponse(packet)) {
        const auto owner = takeOwner(std::nullopt);
        if (!owner) {
            return;
        }
        auto previous = _attPathState.exchange(AttPathState::Confirmed);
        _commandBroker->SetConfirmMode(
            AAPCommandKind::SetLoudSoundReduction, AAPConfirmMode::Readback);
        if (previous != AttPathState::Confirmed && callbacks.onAttProbeResult) {
            callbacks.onAttProbeResult(AttPathState::Confirmed, attempt);
        }
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::AttProbe, true, "confirmed");
        LOG(Info, "AAP: ATT path confirmed (read response, {} value bytes)", packet.size() - 1);

        auto value = Att::ParseReadResponse(packet);
        if (value.has_value() && !value->empty()) {
            std::optional<LoudSoundReductionState> state;
            if ((*value)[0] == 0x01) {
                state = LoudSoundReductionState::Enabled;
            }
            else if ((*value)[0] == 0x00) {
                state = LoudSoundReductionState::Disabled;
            }
            if (state.has_value()) {
                const AAPCommand command{
                    AAPCommandKind::SetLoudSoundReduction,
                    static_cast<uint32_t>(Helper::ToUnderlying(*state))};
                if (owner->probe || owner->requestId == 0 ||
                    owner->attempt.generation != attempt.generation)
                {
                    _commandBroker->OnObserved(command, attempt.generation);
                }
                else {
                    _commandBroker->OnEcho(command, attempt.generation, owner->requestId);
                }
                {
                    std::lock_guard<std::mutex> lock{_mutex};
                    _loudSoundReductionState = state;
                }
                if (callbacks.onLoudSoundReductionChanged) {
                    callbacks.onLoudSoundReductionChanged(state.value(), attempt);
                }
            }
        }
        return;
    }

    // Error response (0x01): only the pending read's opcode and handle can prove that the ATT
    // stack answered this reservation. Unrelated errors are dropped without consuming it.
    if (Att::IsErrorResponse(packet)) {
        const auto error = Att::ParseErrorResponse(packet);
        if (!error || error->requestOpcode != Att::kOpcodeReadRequest) {
            return;
        }
        if (!takeOwner(error->handle)) {
            return;
        }
        auto previous = _attPathState.exchange(AttPathState::Confirmed);
        _commandBroker->SetConfirmMode(
            AAPCommandKind::SetLoudSoundReduction, AAPConfirmMode::Unverifiable);
        if (previous != AttPathState::Confirmed && callbacks.onAttProbeResult) {
            callbacks.onAttProbeResult(AttPathState::Confirmed, attempt);
        }
        LOG(Info, "AAP: ATT path confirmed (error response, opcode 0x{:02X}, code 0x{:02X})",
            packet.size() > 1 ? packet[1] : 0, packet.size() > 4 ? packet[4] : 0);
        return;
    }

    // Handle Value Notification (0x1B) for the loud-sound-reduction handle.
    if (Att::IsNotification(packet)) {
        auto notification = Att::ParseNotification(packet);
        if (notification.has_value() && notification->first == Att::kLoudSoundReductionHandle &&
            !notification->second.empty())
        {
            std::optional<LoudSoundReductionState> state;
            if (notification->second[0] == 0x01) {
                state = LoudSoundReductionState::Enabled;
            }
            else if (notification->second[0] == 0x00) {
                state = LoudSoundReductionState::Disabled;
            }
            if (state.has_value()) {
                RouteCommandEcho(
                    {AAPCommandKind::SetLoudSoundReduction,
                     static_cast<uint32_t>(Helper::ToUnderlying(*state))},
                    attempt);
                {
                    std::lock_guard<std::mutex> lock{_mutex};
                    _loudSoundReductionState = state;
                }
                LOG(Info, "AAP: Loud sound reduction (ATT notify): {}",
                    static_cast<int>(state.value()));
                if (callbacks.onLoudSoundReductionChanged) {
                    callbacks.onLoudSoundReductionChanged(state.value(), attempt);
                }
            }
        }
        return;
    }
}

bool Manager::SendPacket(const std::vector<uint8_t> &packet)
{
    AAPAttempt attempt;
    std::shared_ptr<AAPTransport> transport;
    std::stop_source connectStop;
    {
        // The connected decision, attempt identity, and transport pin are one snapshot.
        // A public command must never return to _transport later and pick up a replacement.
        std::lock_guard lock{_mutex};
        if (!_connected || _cancelledGeneration.load() == _attempt.generation) {
            return false;
        }
        attempt = _attempt;
        transport = _transport.load();
        connectStop = _connectStop;
    }
    if (!transport || connectStop.get_token().stop_requested()) {
        return false;
    }

    {
        // The barrier/teardown can retire this session after the snapshot. Revalidate the
        // pinned attempt and cancellation state immediately before entering the raw sender.
        std::lock_guard lock{_mutex};
        if (!_connected || attempt.address != _attempt.address ||
            attempt.generation != _attempt.generation ||
            _cancelledGeneration.load() == attempt.generation || _transport.load() != transport ||
            connectStop.get_token().stop_requested())
        {
            return false;
        }
    }
    return SendPacket(transport, packet, connectStop.get_token());
}

// Initialization-only raw sender. Public commands must use the attempt-bound overload
// above; the handshake and ATT probe deliberately run before the connected gate opens.
bool Manager::SendPacket(
    AAPAttempt attempt, const std::vector<uint8_t> &packet, std::stop_token stopToken)
{
    std::shared_ptr<AAPTransport> transport;
    {
        std::lock_guard lock{_mutex};
        if (attempt.generation == 0 || !_connected || _attempt.address != attempt.address ||
            _attempt.generation != attempt.generation ||
            _cancelledGeneration.load() == attempt.generation || stopToken.stop_requested())
        {
            return false;
        }
        // Pin the validated session's pipe. A later reconnect may replace _transport, but this
        // dispatch can only reach the transport that passed the identity gate above.
        transport = _transport.load();
    }

    // The barrier/teardown can retire this session after the snapshot. Revalidate the pinned
    // attempt and cancellation state immediately before entering the raw sender.
    {
        std::lock_guard lock{_mutex};
        if (!_connected || attempt.address != _attempt.address ||
            attempt.generation != _attempt.generation ||
            _cancelledGeneration.load() == attempt.generation || _transport.load() != transport ||
            stopToken.stop_requested())
        {
            return false;
        }
    }

    // Cancellation may have arrived while the snapshot was being taken. This is the latest check
    // before the transport write; a write already handed to the OS cannot be recalled.
    if (stopToken.stop_requested() || _cancelledGeneration.load() == attempt.generation) {
        return false;
    }
    return SendPacket(transport, packet, stopToken);
}

bool Manager::SendPacketForAttempt(
    const AAPAttempt &attempt, const std::vector<uint8_t> &packet, std::stop_token stopToken,
    std::optional<NoiseControlMode> requiredMode, bool allowPendingAdaptive)
{
    const bool pendingAdaptive = allowPendingAdaptive &&
                                 requiredMode == NoiseControlMode::Adaptive &&
                                 _commandBroker->Desired(AAPCommandKind::SetNoiseControl) ==
                                     static_cast<uint32_t>(NoiseControlMode::Adaptive);
    const auto modeMatches = [&] {
        return !requiredMode || _noiseControlMode == *requiredMode ||
               (pendingAdaptive && !_noiseControlMode.has_value());
    };

    std::shared_ptr<AAPTransport> transport;
    std::stop_source attemptStop;
    {
        std::lock_guard lock{_mutex};
        if (!_connected || attempt.generation == 0 || _attempt.address != attempt.address ||
            _attempt.generation != attempt.generation || !modeMatches())
        {
            return false;
        }
        transport = _transport.load();
        attemptStop = _sessionStop;
        if (!transport) {
            return false;
        }
    }

    // The transport and cancellation source are pinned together. Retiring the attempt stops this
    // send even if a replacement transport is installed before a blocked driver write returns.
    std::stop_source sendStop;
    std::stop_callback attemptCallback{
        attemptStop.get_token(), [&sendStop] { sendStop.request_stop(); }};
    std::stop_callback callerCallback{stopToken, [&sendStop] { sendStop.request_stop(); }};

    auto publicSendBarrier = _publicSendBarrierForTest;
    _publicSendBarrierForTest = {};
    if (publicSendBarrier) {
        publicSendBarrier();
    }
    {
        std::lock_guard lock{_mutex};
        if (!_connected || attempt.generation == 0 || _attempt.address != attempt.address ||
            _attempt.generation != attempt.generation || _transport.load() != transport ||
            attemptStop.get_token().stop_requested() || stopToken.stop_requested() ||
            !modeMatches())
        {
            return false;
        }
    }

    // The transport and cancellation source are pinned together. Retiring the attempt stops this
    // send even if a replacement transport is installed before a blocked driver write returns.
    if (!SendPacket(transport, packet, sendStop.get_token())) {
        return false;
    }

    std::lock_guard lock{_mutex};
    return _connected && _attempt.address == attempt.address &&
           _attempt.generation == attempt.generation && modeMatches();
}

bool Manager::SendPacket(
    const std::shared_ptr<AAPTransport> &transport, const std::vector<uint8_t> &packet,
    std::stop_token stopToken)
{
    if (!transport || stopToken.stop_requested()) {
        return false;
    }
    {
        // Connect replaces this source under _mutex; never read its token unlocked.
        std::lock_guard lock{_mutex};
        if (_connectStop.get_token().stop_requested()) {
            return false;
        }
    }

    std::lock_guard sendLock{_sendMutex};
    if (!transport->Send(packet, stopToken)) {
        return false;
    }

    LOG(Trace, "AAP: Sent {} bytes via {}", packet.size(),
        transport->Kind() == AAPTransportKind::MagicAAP ? "MagicAAP" : "SEQPACKET");
    return true;
}

void Manager::ProcessPacket(const std::vector<uint8_t> &packet)
{
    AAPAttempt attempt;
    Callbacks callbacks;
    {
        std::lock_guard lock{_mutex};
        attempt = _attempt;
        callbacks = _callbacks;
    }
    ProcessPacket(packet, attempt, callbacks);
}

void Manager::ProcessPacket(
    const std::vector<uint8_t> &packet, AAPAttempt attempt, const Callbacks &callbacks)
{
    if (!IsCurrentAttempt(attempt)) {
        return;
    }

    const auto validation = AAPMessage::Validate(packet);
    if (validation != AAPMessage::ValidationResult::Valid) {
        LOG(Warn, "AAP: Rejected invalid {}-byte record before processing: {}", packet.size(),
            AAPMessage::Describe(validation));
        return;
    }

    // ATT frames on the AAP pipe (blueprint 0.3): anything that is not an
    // L2CAP AAP frame (`04 00 04 00` header) and matches a known ATT opcode is
    // routed to the ATT handlers first, so ATT responses can never be
    // misparsed as settings notifications.
    if (Att::IsAttFrame(packet)) {
        ProcessAttFrame(packet, attempt, callbacks);
        return;
    }

    if (IsHandshakeAck(packet)) {
        bool firstObservation = false;
        {
            std::lock_guard<std::mutex> lock{_mutex};
            if (!IsCurrentAttemptLocked(attempt)) {
                return;
            }
            firstObservation = !_handshakeAckObserved;
            _handshakeAckObserved = true;
        }
        if (firstObservation) {
            LOG(Info, "AAP: Handshake acknowledged by the device");
            Diagnostics::Recorder::Instance().RecordForAttempt(
                attempt.generation, Diagnostics::Step::Handshake, true, "device ACK observed");
        }
        return;
    }

    if (IsFeatureFlagsAck(packet)) {
        bool firstObservation = false;
        {
            std::lock_guard<std::mutex> lock{_mutex};
            if (!IsCurrentAttemptLocked(attempt)) {
                return;
            }
            firstObservation = !_featureFlagsAckObserved;
            _featureFlagsAckObserved = true;
        }
        if (firstObservation) {
            LOG(Info, "AAP: Feature flags acknowledged by the device");
            Diagnostics::Recorder::Instance().RecordForAttempt(
                attempt.generation, Diagnostics::Step::FeatureFlags, true, "device ACK observed");
        }
        return;
    }

    // Device information notification (opcode 0x001D, blueprint 2.1): pushed by
    // the accessory upon connection. Privacy rule: the raw record and the
    // serials it carries must never reach the log, so only the record size and
    // the parse outcome are reported. A failed parse keeps the previous cache.
    // The callback carries only the attempt; consumers pull the cached value.
    if (packet[0] == 0x04 && packet[1] == 0x00 && packet[2] == 0x04 && packet[3] == 0x00 &&
        packet[4] == 0x1D && packet[5] == 0x00)
    {
        const auto info = ParseDeviceInfo(packet);
        if (!info.has_value()) {
            LOG(Warn, "AAP: Device information record rejected (malformed payload, {} bytes)",
                packet.size());
            return;
        }
        {
            std::lock_guard<std::mutex> lock{_mutex};
            _deviceInfo = info;
        }
        LOG(Info, "AAP: Device information updated ({} bytes)", packet.size());
        if (callbacks.onDeviceInfoChanged) {
            callbacks.onDeviceInfoChanged(attempt);
        }
        return;
    }

    // Noise control notification
    if (IsNoiseControlNotification(packet)) {
        auto mode = ParseNoiseControlNotification(packet);
        if (mode.has_value()) {
            {
                std::lock_guard<std::mutex> lock{_mutex};
                _noiseControlMode = mode;
                if (*mode != NoiseControlMode::Unknown) {
                    _commandBroker->OnEcho(
                        {AAPCommandKind::SetNoiseControl,
                         static_cast<uint32_t>(Helper::ToUnderlying(*mode))},
                        attempt.generation);
                }
                if (*mode == NoiseControlMode::Adaptive) {
                    if (const auto desired =
                            _commandBroker->Desired(AAPCommandKind::SetAdaptiveNoiseLevel);
                        desired && _adaptiveNoiseLevel != desired)
                    {
                        _commandBroker->Submit({AAPCommandKind::SetAdaptiveNoiseLevel, *desired});
                    }
                }
            }
            LOG(Info, "AAP: Noise control mode changed to {}",
                Helper::ToString(mode.value()).toStdString());
            if (callbacks.onNoiseControlChanged) {
                callbacks.onNoiseControlChanged(mode.value(), attempt);
            }
        }
        return;
    }

    // Enabled listening-mode mask (0x1A). The accessory owns which modes its long press cycles
    // through; this app only reads the mask and keeps its own writes on 0x0D.
    if (const auto mask = ParseListeningModeConfigsNotification(packet); mask.has_value()) {
        bool changed = false;
        {
            std::lock_guard lock{_mutex};
            if (!IsCurrentAttemptLocked(attempt)) {
                return;
            }
            changed = _listeningModeConfigs != mask;
            _listeningModeConfigs = mask;
        }
        if (changed) {
            LOG(Info, "AAP: Listening mode configs 0x{:02X}", mask.value());
        }
        return;
    }

    // Optional adaptive filtering-strength echo (0x2E). It is distinct from PPE cap 0x38;
    // silence is not success, so a missing echo remains a broker timeout/rollback.
    if (IsAdaptiveNoiseLevelNotification(packet)) {
        auto level = ParseAdaptiveNoiseLevelNotification(packet);
        if (level.has_value()) {
            {
                std::lock_guard lock{_mutex};
                if (!_connected || _attempt.address != attempt.address ||
                    _attempt.generation != attempt.generation ||
                    _noiseControlMode != NoiseControlMode::Adaptive)
                {
                    return;
                }
                _adaptiveNoiseLevel = level;
            }
            RouteCommandEcho({AAPCommandKind::SetAdaptiveNoiseLevel, *level}, attempt);
            LOG(Info, "AAP: Adaptive filtering strength: {}", level.value());
            if (callbacks.onAdaptiveNoiseLevelChanged) {
                callbacks.onAdaptiveNoiseLevelChanged(*level, attempt);
            }
        }
        return;
    }

    // Conversational awareness notification
    if (IsConversationalAwarenessNotification(packet)) {
        auto state = ParseConversationalAwarenessState(packet);
        if (state.has_value()) {
            {
                std::lock_guard<std::mutex> lock{_mutex};
                _conversationalAwarenessState = state;
            }
            if (*state != ConversationalAwarenessState::Unknown) {
                RouteCommandEcho(
                    {AAPCommandKind::SetConversationalAwareness,
                     static_cast<uint32_t>(Helper::ToUnderlying(*state))},
                    attempt);
            }
            LOG(Info, "AAP: Conversational awareness state: {}",
                Helper::ToString(state.value()).toStdString());
            if (callbacks.onConversationalAwarenessChanged) {
                callbacks.onConversationalAwarenessChanged(state.value(), attempt);
            }
        }
        return;
    }

    // Personalized volume notification
    if (IsPersonalizedVolumeNotification(packet)) {
        auto state = ParsePersonalizedVolumeState(packet);
        if (state.has_value()) {
            {
                std::lock_guard<std::mutex> lock{_mutex};
                _personalizedVolumeState = state;
            }
            if (*state != PersonalizedVolumeState::Unknown) {
                RouteCommandEcho(
                    {AAPCommandKind::SetPersonalizedVolume,
                     static_cast<uint32_t>(Helper::ToUnderlying(*state))},
                    attempt);
            }
            LOG(Info, "AAP: Personalized volume state: {}", static_cast<int>(state.value()));
            if (callbacks.onPersonalizedVolumeChanged) {
                callbacks.onPersonalizedVolumeChanged(state.value(), attempt);
            }
        }
        return;
    }

    // Automatic ear detection notification
    if (IsAutomaticEarDetectionNotification(packet)) {
        auto state = ParseAutomaticEarDetectionState(packet);
        if (state.has_value()) {
            {
                std::lock_guard<std::mutex> lock{_mutex};
                _automaticEarDetectionState = state;
            }
            RouteCommandEcho(
                {AAPCommandKind::SetAutomaticEarDetection,
                 static_cast<uint32_t>(state ? 0x01 : 0x02)},
                attempt);
            LOG(Info, "AAP: Automatic ear detection: {}", state.value() ? "enabled" : "disabled");
            if (callbacks.onAutomaticEarDetectionChanged) {
                callbacks.onAutomaticEarDetectionChanged(state.value(), attempt);
            }
        }
        return;
    }

    // Loud sound reduction uses ATT readback/notification, never control id 0x25.
    if (IsLoudSoundReductionNotification(packet)) {
        LOG(Trace, "AAP: Ignoring VolumeSwipe record 0x25 (not loud sound reduction)");
        return;
    }

    // PPE cap level notification (control 0x38)
    if (IsPpeCapLevelNotification(packet)) {
        auto level = ParsePpeCapLevel(packet);
        if (level.has_value()) {
            {
                std::lock_guard<std::mutex> lock{_mutex};
                _ppeCapLevel = level;
            }
            RouteCommandEcho({AAPCommandKind::SetPpeCapLevel, *level}, attempt);
            LOG(Info, "AAP: PPE cap level: {}", level.value());
            if (callbacks.onPpeCapLevelChanged) {
                callbacks.onPpeCapLevelChanged(level.value(), attempt);
            }
        }
        return;
    }

    // Speaking level notification (conversational awareness active)
    if (IsSpeakingLevelNotification(packet)) {
        auto level = ParseSpeakingLevel(packet);
        if (level.has_value() && callbacks.onSpeakingLevelChanged) {
            callbacks.onSpeakingLevelChanged(level.value(), attempt);
        }
        return;
    }

    // Ear detection notification
    if (IsEarDetectionNotification(packet)) {
        auto earStatus = ParseEarDetection(packet);
        if (earStatus.has_value() && callbacks.onEarDetectionChanged) {
            callbacks.onEarDetectionChanged(earStatus->first, earStatus->second, attempt);
        }
        return;
    }

    // Battery notification (opcode 0x0004, 1% precision). Malformed records never
    // touch the cache or reach the fusion consumer.
    if (IsBatteryNotification(packet)) {
        auto snapshot = ParseBatteryNotification(packet);
        if (snapshot.has_value()) {
            {
                std::lock_guard<std::mutex> lock{_mutex};
                _batterySnapshot = snapshot;
            }
            LOG(Trace, "AAP: Battery notification ({} bytes)", packet.size());
            if (callbacks.onBatteryChanged) {
                callbacks.onBatteryChanged(snapshot.value(), attempt);
            }
        }
        return;
    }

    // Stem press notification (opcode 0x0019). A transient gesture: nothing is cached and no
    // state is echoed. ParseStemEvent only accepts the exact eight-byte record documented in
    // AAPStem.h, so a truncated or unknown-field frame reaches no consumer at all.
    if (auto stemEvent = ParseStemEvent(packet); stemEvent.has_value()) {
        LOG(Info, "AAP: Stem press - bud: {}, gesture: {}", StemSideName(stemEvent->side),
            StemPressName(stemEvent->press));
        if (callbacks.onStemPress) {
            callbacks.onStemPress(*stemEvent, attempt);
        }
        return;
    }

    // Only the shared 0x17 classifier can turn a record into head-tracking data. In particular,
    // a Start/Stop command with the same opcode and a malformed prefix never reach the parser.
    if (IsHeadTrackingStreamRecord(packet)) {
        auto trackingData = ParseHeadTrackingData(packet);
        if (trackingData.has_value()) {
            {
                std::lock_guard lock{_mutex};
                if (!IsCurrentAttemptLocked(attempt) ||
                    _commandBroker->Desired(AAPCommandKind::SetHeadTracking) !=
                        static_cast<uint32_t>(0x01))
                {
                    return;
                }
                // Every accepted desired-start record is evidence. The first may arrive while
                // Start is still queued behind another broker flight; later records must keep
                // confirming it until the queued Start becomes active.
                _headTrackingActive.store(true);
                _commandBroker->OnEcho({AAPCommandKind::SetHeadTracking, 0x01}, attempt.generation);
            }
            if (callbacks.onHeadTrackingData) {
                callbacks.onHeadTrackingData(trackingData.value(), attempt);
            }
        }
        return;
    }

    // A sensor-shaped frame this build cannot classify (a length-consistent future variant) is
    // reported once per signature per attempt with framing bytes only, so owners of other models
    // get an actionable log without the payload ever reaching it. Truncated records never get
    // here: AAPMessage::Validate rejects a 0x43 frame below its declared length first.
    if (const auto unclassified = DescribeUnclassifiedSensorFrame(packet);
        unclassified.has_value())
    {
        const std::uint32_t signature =
            (static_cast<std::uint32_t>(unclassified->size & 0xFFFF) << 16) |
            (static_cast<std::uint32_t>(unclassified->byte10) << 8) |
            static_cast<std::uint32_t>(unclassified->byte11);
        bool firstObservation = false;
        {
            std::lock_guard lock{_mutex};
            firstObservation = _unclassifiedSensorSignatures.insert(signature).second;
        }
        if (firstObservation) {
            LOG(Warn, "AAP: Unclassified 0x17 sensor frame ({} bytes, byte10=0x{:02X})",
                unclassified->size, unclassified->byte10);
        }
        return;
    }

    // Log unknown packets for debugging
    LOG(Trace, "AAP: Received unknown packet ({} bytes)", packet.size());
}

void Manager::ReaderLoop(
    AAPAttempt attempt, std::shared_ptr<AAPTransport> transport, std::stop_token stopToken,
    Callbacks callbacks, std::vector<std::vector<uint8_t>> pendingPackets)
{
    for (const auto &packet : pendingPackets) {
        if (stopToken.stop_requested()) {
            return;
        }
        ProcessPacket(packet, attempt, callbacks);
    }

    while (transport && !stopToken.stop_requested()) {
        auto packet = transport->Receive(stopToken);
        if (!packet.has_value()) {
            if (!stopToken.stop_requested()) {
                LOG(Info, "AAP: Transport receive ended");
            }
            break;
        }
        ProcessPacket(*packet, attempt, callbacks);
    }

    if (stopToken.stop_requested()) {
        return;
    }

    AAPAttempt active;
    Callbacks::FnOnDisconnectedT callback;
    {
        std::lock_guard lock{_mutex};
        _sessionStop.request_stop();
        const bool current =
            _attempt.address == attempt.address && _attempt.generation == attempt.generation;
        if (!current || !_connected) {
            return;
        }
        // Privacy + correctness: device information (serials) belongs to this
        // session only (blueprint 2.1).
        _deviceInfo.reset();
        _batterySnapshot.reset();
        _handshakeAckObserved = false;
        _featureFlagsAckObserved = false;
        _unclassifiedSensorSignatures.clear();
        active = _attempt;
        callback = _callbacks.onDisconnected;
    }

    // Close the broker before publishing disconnection to senders.
    _commandBroker->EndSession();
    {
        std::lock_guard lock{_mutex};
        _disconnecting = true;
        _connected = false;
        _usingMagicAAP = false;
        _headTrackingActive = false;
        _transport.store(std::shared_ptr<AAPTransport>{});
        ReleaseAttRead();
        _noiseControlMode.reset();
        _listeningModeConfigs.reset();
        _conversationalAwarenessState.reset();
        _personalizedVolumeState.reset();
        _automaticEarDetectionState.reset();
        _loudSoundReductionState.reset();
        _batterySnapshot.reset();
        _ppeCapLevel.reset();
        _adaptiveNoiseLevel.reset();
        _attPathState.store(AttPathState::Unknown);
        _attProbeDeadlineMs.store(0);
    }

    // Unexpected loss closes the diagnostic sequence too, so the next advertisement match is
    // recorded for the attempt it leads to rather than for the session that just ended.
    Diagnostics::Recorder::Instance().RecordForAttempt(
        active.generation, Diagnostics::Step::Disconnect, true, "transport closed by device");
    Diagnostics::Recorder::Instance().EndAttempt(active.generation);

    if (callback) {
        callback(active);
    }
}

bool Manager::WaitCancellable(std::chrono::milliseconds delay, std::stop_token callerStop)
{
    const auto deadline = std::chrono::steady_clock::now() + delay;
    while (std::chrono::steady_clock::now() < deadline) {
        if (callerStop.stop_requested() || _connectStop.get_token().stop_requested()) {
            return false;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::min(remaining, std::chrono::milliseconds{10}));
    }
    return !callerStop.stop_requested() && !_connectStop.get_token().stop_requested();
}

// Protocol timing constants
constexpr auto kPacketProcessingDelay = std::chrono::milliseconds(100);
constexpr size_t kMaxPendingInitializationPackets = 64;

bool Manager::WaitForHandshakeAck(
    const std::shared_ptr<AAPTransport> &transport, AAPAttempt attempt, std::stop_token stopToken,
    std::vector<std::vector<uint8_t>> &pendingPackets)
{
    if (stopToken.stop_requested() || _connectStop.get_token().stop_requested()) {
        return false;
    }

    std::stop_source receiveStop;
    std::stop_callback callerStopCallback{
        stopToken, [&receiveStop] noexcept { receiveStop.request_stop(); }};
    std::stop_callback managerStopCallback{
        _connectStop.get_token(), [&receiveStop] noexcept { receiveStop.request_stop(); }};
    const auto deadlineAt = std::chrono::steady_clock::now() + kPacketProcessingDelay;
    std::jthread deadline{[this, &receiveStop](std::stop_token timerStop) {
        if (WaitCancellable(kPacketProcessingDelay, timerStop)) {
            if (_beforeHandshakeDeadlineStopForTest) {
                _beforeHandshakeDeadlineStopForTest(timerStop);
            }
            std::lock_guard lock{_mutex};
            receiveStop.request_stop();
        }
    }};

    while (!receiveStop.stop_requested()) {
        auto packet = transport->Receive(receiveStop.get_token());
        if (!packet.has_value() || stopToken.stop_requested() ||
            _connectStop.get_token().stop_requested() || receiveStop.stop_requested())
        {
            break;
        }
        if (IsHandshakeAck(*packet) &&
            AAPMessage::Validate(*packet) == AAPMessage::ValidationResult::Valid)
        {
            bool accepted = false;
            {
                std::lock_guard lock{_mutex};
                if (std::chrono::steady_clock::now() < deadlineAt &&
                    !receiveStop.stop_requested() && !stopToken.stop_requested() &&
                    !_connectStop.get_token().stop_requested() && _connecting &&
                    _attempt.address == attempt.address &&
                    _attempt.generation == attempt.generation)
                {
                    _handshakeAckObserved = true;
                    accepted = true;
                }
            }
            if (accepted) {
                LOG(Info, "AAP: Handshake acknowledged by the device");
                Diagnostics::Recorder::Instance().RecordForAttempt(
                    attempt.generation, Diagnostics::Step::Handshake, true, "device ACK observed");
            }
            break;
        }
        if (pendingPackets.size() >= kMaxPendingInitializationPackets) {
            LOG(Warn, "AAP: Too many records arrived before the handshake ACK");
            break;
        }
        pendingPackets.push_back(std::move(*packet));
    }

    deadline.request_stop();
    deadline.join();
    std::lock_guard lock{_mutex};
    return _handshakeAckObserved;
}

bool Manager::InitializeConnection(
    const std::shared_ptr<AAPTransport> &transport, AAPAttempt attempt, std::stop_token stopToken,
    std::vector<std::vector<uint8_t>> &pendingPackets)
{
    if (stopToken.stop_requested() || _connectStop.get_token().stop_requested()) {
        return false;
    }

    // The connection gate remains closed until the handshake completes. Use the pinned
    // session transport directly; SendPacket would reject these pre-connected packets.
    if (!SendPacket(transport, Packets::Handshake, stopToken)) {
        LOG(Error, "AAP: Failed to send handshake");
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::Handshake, false, "send failed");
        return false;
    }
    LOG(Info, "AAP: Sent handshake");
    Diagnostics::Recorder::Instance().RecordPendingForAttempt(
        attempt.generation, Diagnostics::Step::Handshake, "send accepted, ACK unconfirmed");

    if (!WaitForHandshakeAck(transport, attempt, stopToken, pendingPackets)) {
        if (stopToken.stop_requested() || _connectStop.get_token().stop_requested()) {
            return false;
        }
        // Real firmware does not have to answer the handshake: v1.3.x never waited for the ACK
        // and controlled noise modes fine on the same driver/device pair. Keep observing the
        // ACK for diagnostics (a late one is still recognised by the reader), but a missing
        // ACK must not sink a session the device otherwise services.
        LOG(Warn, "AAP: Handshake ACK not observed within {} ms; continuing",
            kPacketProcessingDelay.count());
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::Handshake, true, "ACK unconfirmed; continuing");
    }

    // Subscribe to raw stem gestures only after the handshake. Failure is non-fatal: the desired
    // mask remains pending for one bounded recovery after the gate opens and for the next session.
    {
        std::lock_guard stemConfigLock{_stemConfigMutex};
        if (_beforeStemReplayForTest) {
            _beforeStemReplayForTest();
        }
        const auto mask = _stemConfigState.Mask();
        if (!_stemConfigState.Replay(attempt.generation, [&](uint8_t value) {
                return SendPacket(transport, Packets::BuildStemConfigPacket(value), stopToken);
            }))
        {
            LOG(Warn, "AAP: Failed to replay stem config mask 0x{:02X}", mask);
        }
    }

    // Enable features (Conversational Awareness, Adaptive Transparency)
    if (!SendPacket(transport, Packets::EnableFeatures, stopToken)) {
        LOG(Warn, "AAP: Failed to send enable features packet");
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::FeatureFlags, false, "send failed");
    }
    else {
        LOG(Info, "AAP: Sent enable features");
        Diagnostics::Recorder::Instance().RecordPendingForAttempt(
            attempt.generation, Diagnostics::Step::FeatureFlags, "send accepted, ACK unconfirmed");
    }

    if (!WaitCancellable(kPacketProcessingDelay, stopToken)) {
        return false;
    }

    // Request notifications (battery, ear detection, noise control, etc.)
    if (!SendPacket(transport, Packets::RequestNotifications, stopToken)) {
        LOG(Error, "AAP: Failed to send request notifications");
        Diagnostics::Recorder::Instance().RecordForAttempt(
            attempt.generation, Diagnostics::Step::NotificationSubscribe, false, "send failed");
        return false;
    }
    LOG(Info, "AAP: Sent request notifications");
    Diagnostics::Recorder::Instance().RecordPendingForAttempt(
        attempt.generation, Diagnostics::Step::NotificationSubscribe,
        "send accepted, ACK unconfirmed");

    // Blueprint 0.3: probe whether the firmware answers ATT frames on this
    // pipe. Fire-and-forget; the outcome lands in _attPathState and is
    // surfaced through onAttProbeResult.
    StartAttProbe(transport, stopToken);

    return true;
}

bool Manager::IsMagicAAPDriverAvailable()
{
    return MagicAAPWinRT::MagicAAPWinRTClient::IsDriverInstalled() &&
           MagicAAPWinRT::MagicAAPWinRTClient::IsDriverRunning();
}

} // namespace Core::AAP

#else
// Stub implementation for non-Windows platforms
namespace Core::AAP {

Manager::Manager()
{
    _commandBroker = std::make_unique<AAPCommandBroker>(
        [](const AAPCommand &, uint64_t, std::stop_token) { return false; });
}
Manager::~Manager()
{
    Disconnect();
    ShutdownCommands();
}
bool Manager::Connect(AAPAttempt, std::stop_token)
{
    return false;
}
void Manager::CancelConnect() {}
void Manager::Disconnect() {}
bool Manager::IsConnected() const
{
    return false;
}
AAPAttempt Manager::GetLastAttempt() const
{
    return {};
}
std::optional<AAPBatterySnapshot> Manager::GetBatterySnapshot() const
{
    return std::nullopt;
}
bool Manager::SetNoiseControlMode(NoiseControlMode)
{
    return false;
}
bool Manager::SetNoiseControlMode(NoiseControlMode, AAPAttempt, std::stop_token)
{
    return false;
}
std::optional<NoiseControlMode> Manager::GetNoiseControlMode() const
{
    return std::nullopt;
}
bool Manager::SetConversationalAwareness(bool)
{
    return false;
}
std::optional<ConversationalAwarenessState> Manager::GetConversationalAwarenessState() const
{
    return std::nullopt;
}
bool Manager::SetPersonalizedVolume(bool)
{
    return false;
}
std::optional<PersonalizedVolumeState> Manager::GetPersonalizedVolumeState() const
{
    return std::nullopt;
}
bool Manager::SetAutomaticEarDetection(bool)
{
    return false;
}
std::optional<bool> Manager::GetAutomaticEarDetectionState() const
{
    return std::nullopt;
}
bool Manager::SetLoudSoundReduction(bool)
{
    return false;
}
std::optional<LoudSoundReductionState> Manager::GetLoudSoundReductionState() const
{
    return std::nullopt;
}
bool Manager::SetPpeCapLevel(uint8_t)
{
    return false;
}

std::optional<uint8_t> Manager::GetPpeCapLevel() const
{
    return std::nullopt;
}
std::optional<AAPDeviceInfo> Manager::GetDeviceInfo() const
{
    return std::nullopt;
}

std::optional<uint8_t> Manager::GetAdaptiveNoiseLevel() const
{
    return std::nullopt;
}
bool Manager::SetAdaptiveNoiseLevel(uint8_t)
{
    return false;
}
bool Manager::SetStemConfig(uint8_t)
{
    return false;
}
bool Manager::IsHeadTrackingActive() const
{
    return false;
}
void Manager::SetCallbacks(Callbacks) {}
AAPCommandResult Manager::SubmitCommand(AAPCommand command, std::stop_token stopToken)
{
    if (stopToken.stop_requested()) {
        return {false, false, AAPCommandFailure::Rejected};
    }
    return _commandBroker->RecordDesired(command);
}
uint64_t Manager::LatestCommandRequest(AAPCommandKind kind) const
{
    return _commandBroker->LatestRequest(kind);
}
bool Manager::IsCurrentCommandRequest(AAPCommandKind kind, uint64_t requestId) const
{
    return _commandBroker->IsCurrentRequest(kind, requestId);
}
bool Manager::HasPendingCommand(AAPCommandKind kind) const
{
    return _commandBroker->HasPendingCommand(kind);
}
void Manager::RefreshCommand(AAPCommandKind) {}
std::optional<uint32_t> Manager::DesiredCommand(AAPCommandKind kind) const
{
    return _commandBroker->Desired(kind);
}
std::optional<uint32_t> Manager::ConfirmedCommand(AAPCommandKind kind) const
{
    return _commandBroker->Confirmed(kind);
}
AAPConfirmMode Manager::CommandMode(AAPCommandKind kind, uint32_t value) const
{
    return _commandBroker->Mode(kind, value);
}
bool Manager::WaitForCommandsIdle(std::chrono::milliseconds timeout)
{
    return _commandBroker->WaitForIdle(timeout);
}

void Manager::ShutdownCommands()
{
    _commandBroker->Shutdown();
}
bool Manager::IsMagicAAPDriverAvailable()
{
    return false;
}
AttPathState Manager::GetAttPathState() const
{
    return AttPathState::Unconfirmed;
}
void Manager::StartAttProbe(const std::shared_ptr<AAPTransport> &, std::stop_token) {}
uint64_t Manager::AcquireAttRead(AAPAttempt, uint64_t, std::stop_token)
{
    return 0;
}
void Manager::ReleaseAttRead(std::optional<uint64_t>) {}
bool Manager::IsCurrentAttempt(AAPAttempt) const
{
    return false;
}
bool Manager::IsCurrentAttemptLocked(AAPAttempt) const
{
    return false;
}
void Manager::ProcessAttFrame(const std::vector<uint8_t> &, AAPAttempt, const Callbacks &) {}
bool Manager::SendPacket(const std::vector<uint8_t> &)
{
    return false;
}
bool Manager::SendPacket(AAPAttempt, const std::vector<uint8_t> &, std::stop_token)
{
    return false;
}
bool Manager::SendPacketForAttempt(
    const AAPAttempt &, const std::vector<uint8_t> &, std::stop_token,
    std::optional<NoiseControlMode>, bool)
{
    return false;
}
bool Manager::SendPacket(
    const std::shared_ptr<AAPTransport> &, const std::vector<uint8_t> &, std::stop_token)
{
    return false;
}
void Manager::ProcessPacket(const std::vector<uint8_t> &) {}
void Manager::ProcessPacket(const std::vector<uint8_t> &, AAPAttempt, const Callbacks &) {}
void Manager::ReaderLoop(
    AAPAttempt, std::shared_ptr<AAPTransport>, std::stop_token, Callbacks,
    std::vector<std::vector<uint8_t>>)
{
}
bool Manager::WaitForHandshakeAck(
    const std::shared_ptr<AAPTransport> &, AAPAttempt, std::stop_token,
    std::vector<std::vector<uint8_t>> &)
{
    return false;
}
bool Manager::WaitCancellable(std::chrono::milliseconds, std::stop_token)
{
    return false;
}
bool Manager::InitializeConnection(
    const std::shared_ptr<AAPTransport> &, AAPAttempt, std::stop_token,
    std::vector<std::vector<uint8_t>> &)
{
    return false;
}
std::shared_ptr<AAPTransport>
Manager::ConnectTransport(AAPAttempt, std::stop_token, ConnectFailure &)
{
    return nullptr;
}

} // namespace Core::AAP

#endif
