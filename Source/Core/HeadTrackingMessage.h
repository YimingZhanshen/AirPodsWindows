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
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace Core::AAP {

// The five sensor counts exactly as the device sends them. Kept in this Qt-free header so the
// transport and presentation layers use one classifier and one parser, including their rejection
// rules. A 0x17 command shares the opcode but is not sensor data.
struct HeadTrackingData {
    std::int16_t orientation1{0};
    std::int16_t orientation2{0};
    std::int16_t orientation3{0};
    std::int16_t horizontalAcceleration{0};
    std::int16_t verticalAcceleration{0};
};

// Documented sensor records are at least 70 bytes. Pro 3 firmware 9B47 declares a 67-byte
// payload (0x43), so its frame is 79 bytes, while the iOS 26.5 captures used 0x44/0x45 with the
// 70-byte floor. Fields end at byte 55, but accepting a short 0x17 prefix would let a truncated
// command masquerade as a pose.
inline constexpr std::size_t kHeadTrackingRecordSize = 70;
inline constexpr std::size_t kHeadTrackingPro3RecordSize = 79;
inline constexpr std::size_t kHeadTrackingOrientationOffset = 43;
inline constexpr std::size_t kHeadTrackingHorizontalAccelerationOffset = 51;
inline constexpr std::size_t kHeadTrackingVerticalAccelerationOffset = 53;

inline bool HasHeadTrackingSensorPrefix(std::span<const std::uint8_t> packet) noexcept
{
    static constexpr std::array<std::uint8_t, 10> kPrefix{0x04, 0x00, 0x04, 0x00, 0x17,
                                                          0x00, 0x00, 0x00, 0x10, 0x00};
    if (packet.size() < kPrefix.size()) {
        return false;
    }
    for (std::size_t index = 0; index < kPrefix.size(); ++index) {
        if (packet[index] != kPrefix[index]) {
            return false;
        }
    }
    return true;
}

inline bool IsHeadTrackingStreamRecord(std::span<const std::uint8_t> packet) noexcept
{
    if (packet.size() < kHeadTrackingRecordSize || !HasHeadTrackingSensorPrefix(packet)) {
        return false;
    }

    // Byte 10 is the declared record length. The reserved byte must stay zero; accepting an
    // arbitrary value would turn malformed or future commands into poses. Each variant keeps
    // its own wire length so a truncated Pro 3 record cannot pass the shared 70-byte floor.
    if (packet[11] != 0x00) {
        return false;
    }
    switch (packet[10]) {
    case 0x43:
        return packet.size() >= kHeadTrackingPro3RecordSize;
    case 0x44:
    case 0x45:
        return true;
    default:
        return false;
    }
}

// A sensor-shaped 0x17 frame this build does not classify: a future length, a truncated Pro 3
// record, or another firmware's variant. Only framing bytes are exposed; the payload may carry
// device data and must never be logged or persisted.
struct UnclassifiedSensorFrame {
    std::size_t size{0};
    std::uint8_t byte10{0};
    std::uint8_t byte11{0};

    bool operator==(const UnclassifiedSensorFrame &) const = default;
};

inline std::optional<UnclassifiedSensorFrame>
DescribeUnclassifiedSensorFrame(std::span<const std::uint8_t> packet) noexcept
{
    // Start/stop commands are shorter than the documented sensor floor and stay out of this
    // diagnostic on purpose, so a firmware answering with a command cannot spam the log.
    if (packet.size() < kHeadTrackingRecordSize || !HasHeadTrackingSensorPrefix(packet) ||
        IsHeadTrackingStreamRecord(packet))
    {
        return std::nullopt;
    }
    return UnclassifiedSensorFrame{packet.size(), packet[10], packet[11]};
}

inline std::int16_t
ReadHeadTrackingInt16LE(std::span<const std::uint8_t> packet, std::size_t offset) noexcept
{
    const auto bits = static_cast<std::uint16_t>(packet[offset]) |
                      (static_cast<std::uint16_t>(packet[offset + 1]) << 8);
    return static_cast<std::int16_t>(bits);
}

inline std::optional<HeadTrackingData>
ParseHeadTrackingData(std::span<const std::uint8_t> packet) noexcept
{
    if (!IsHeadTrackingStreamRecord(packet)) {
        return std::nullopt;
    }

    return HeadTrackingData{
        ReadHeadTrackingInt16LE(packet, kHeadTrackingOrientationOffset),
        ReadHeadTrackingInt16LE(packet, kHeadTrackingOrientationOffset + 2),
        ReadHeadTrackingInt16LE(packet, kHeadTrackingOrientationOffset + 4),
        ReadHeadTrackingInt16LE(packet, kHeadTrackingHorizontalAccelerationOffset),
        ReadHeadTrackingInt16LE(packet, kHeadTrackingVerticalAccelerationOffset)};
}

} // namespace Core::AAP
