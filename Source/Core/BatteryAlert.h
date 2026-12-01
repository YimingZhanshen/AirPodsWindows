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
#include <optional>

namespace Core::BatteryAlert {

// One notification per crossing, re-armed only after every reported battery has
// climbed clear of the threshold. The gap stops a 19% <-> 20% wobble from producing
// an alert per advertisement.
class Monitor
{
public:
    static constexpr uint8_t kRearmHysteresis = 5;

    struct Levels {
        std::optional<uint32_t> left;
        std::optional<uint32_t> right;
        std::optional<uint32_t> caseBox;
    };

    // Returns the lowest level that triggered a new alert, or nullopt. A threshold of 0
    // disables notifications and also re-arms the monitor.
    std::optional<uint8_t> Update(const Levels &levels, uint8_t threshold)
    {
        if (threshold == 0) {
            _armed = true;
            return std::nullopt;
        }

        bool anyKnown = false;
        bool anyLow = false;
        uint32_t lowest = 0;
        bool rearmed = true;
        for (const auto &level : {levels.left, levels.right, levels.caseBox}) {
            if (!level.has_value()) {
                // Unknown batteries neither trigger nor block re-arming.
                continue;
            }
            anyKnown = true;
            if (*level <= threshold) {
                if (!anyLow || *level < lowest) {
                    lowest = *level;
                }
                anyLow = true;
            }
            if (*level <= std::min<uint32_t>(threshold + kRearmHysteresis, 100)) {
                rearmed = false;
            }
        }

        if (!anyKnown) {
            return std::nullopt;
        }
        if (!anyLow) {
            _armed = rearmed;
            return std::nullopt;
        }
        if (!_armed) {
            return std::nullopt;
        }
        _armed = false;
        return static_cast<uint8_t>(lowest);
    }

    void Reset()
    {
        _armed = true;
    }

private:
    bool _armed{true};
};

} // namespace Core::BatteryAlert
