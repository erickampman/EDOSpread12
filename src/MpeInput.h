#pragma once

// MpeInput: which input channels carry MPE, for MPE pass-through (docs/design.md, "MPE
// pass-through"), with no CLAP in it. A sender says so with an MPE Configuration Message (RPN 6 on
// channel 1 or 16), which not every host passes on. Until one has come in on a group, it's taken for
// MPE's usual zone, the lower one of 15 members, so only channel 1 is a keyboard's.
//
// Fixed size, no allocation or locking.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "uw/ump/MidiMessage.h"
#include "uw/ump/Ump.h"

namespace edospread12 {

class MpeInput {
public:
    // Every message in, whether or not pass-through is on, so the zones are known when it's switched on.
    void watch(const uw::MidiMessage& m) noexcept {
        namespace ump = uw::ump;
        if (!ump::isChannelVoice(m)) return;
        const int     group = ump::group(m), channel = ump::channel(m);
        const uint8_t index = (m.words[0] >> 8) & 0x7F;
        if (ump::messageType(m) == ump::MessageType::Midi2ChannelVoice) {   // an RPN in one message
            if (ump::status(m) == ump::Status::RegisteredController && index == 0 && (m.words[0] & 0x7F) == 6)
                configure(group, channel, int(m.words[1] >> 25));
            return;
        }
        if (ump::status(m) != ump::Status::ControlChange) return;
        const uint8_t value    = m.words[0] & 0x7F;
        Selected&     selected = selected_[std::size_t(group * 16 + channel)];
        switch (index) {
            case 101: selected.msb = value; selected.rpn = true; break;
            case 100: selected.lsb = value; selected.rpn = true; break;
            case 99: case 98: selected.rpn = false; break;
            case 6: if (selected.rpn && selected.msb == 0 && selected.lsb == 6) configure(group, channel, value); break;
            default: break;
        }
    }

    // `channel` is 0-15, plus 16 x the UMP group. A member channel carries single notes.
    bool isMember(int channel) const noexcept {
        const Zones& z = zones_[std::size_t(channel / 16)];
        const int    c = channel % 16;
        return (c >= 1 && c <= z.lower) || (c <= 14 && c >= 15 - z.upper);
    }
    // A member, or a zone's master channel.
    bool covers(int channel) const noexcept {
        const Zones& z = zones_[std::size_t(channel / 16)];
        return isMember(channel) || (channel % 16 == 0 && z.lower > 0) || (channel % 16 == 15 && z.upper > 0);
    }

private:
    struct Selected { std::uint8_t msb = 0x7F, lsb = 0x7F; bool rpn = false; };
    struct Zones { int lower = 15, upper = 0; bool declared = false; };

    void configure(int group, int channel, int members) noexcept {
        if (channel != 0 && channel != 15) return;
        Zones& z = zones_[std::size_t(group)];
        if (!z.declared) z = Zones{0, 0, true};
        members = std::min(members, 15);
        // The newer zone takes channels from the other, as MPE says.
        (channel == 0 ? z.lower : z.upper) = members;
        int& other = channel == 0 ? z.upper : z.lower;
        if (members > 0) other = std::min(other, std::max(14 - members, 0));
    }

    std::array<Selected, 256> selected_{};
    std::array<Zones, 16>     zones_{};
};

} // namespace edospread12
