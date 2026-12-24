#pragma once

// MpeSpread: EDOSpread12's MPE output (docs/design.md, "MPE output"), with no CLAP in it. Notes in,
// from any dialect, and an MPE lower zone out, as MIDI 1.0 in UMP (MT 0x2): each sounding note on a
// channel of its own (2-16), bent to its step's exact pitch by uw-core's MpeEncoder. For hosts and
// synths that take only MIDI 1.0, which SpreadCore has to round.
//
// - Notes are found by input channel + key, or by CLAP note id. A 16th note ends the oldest.
// - A note's own expression (poly pressure, per-note bend, Pitch 7.25, timbre) goes to its channel.
//   What's meant for the whole keyboard (pitch bend, CCs, pressure, program) goes to the master
//   channel, 1, whatever channel it came in on.
// - The zone's setup goes out before the first note, and again on a note into a silent zone, at most
//   once a second: a synth put in or switched to MPE later has missed it (as KeyboardEDO's).
// - The input is an ordinary keyboard's. Of an MPE sender's own zone, only its size is read, so that
//   its member channels' bend range isn't taken for the wheel's.
//
// Fixed size, no allocation or locking.

#include <array>
#include <cstddef>
#include <cstdint>

#include "uw/ump/MidiMessage.h"
#include "uw/ump/MpeEncoder.h"

namespace edospread12 {

class MpeSpread {
public:
    // Most messages one call can write: a setup, with room for a note or for ending all 15.
    static constexpr std::size_t kMaxOut      = uw::ump::MpeEncoder::kMaxSetup + 32;
    static constexpr double      kSetupRepeat = 1.0;   // seconds

    // The shift for each input key, in 1/512 semitone (SpreadCore's shifts()). Takes effect for
    // notes that start after the call.
    void setShifts(const int (&shift79)[128]) noexcept;

    // A channel is 0-15, plus 16 × the UMP group. -1 for a channel, key or note id means any (CLAP).
    // `now` is in seconds, from any start. Every call returns the count it wrote to `out`.
    std::size_t noteOn(double now, int channel, int key, std::int32_t noteId, std::uint16_t velocity,
                       uw::MidiMessage* out) noexcept;
    std::size_t noteOff(int channel, int key, std::int32_t noteId, uw::MidiMessage* out) noexcept;
    std::size_t tuning(int channel, int key, std::int32_t noteId, double semitones, uw::MidiMessage* out) noexcept;
    std::size_t pressure(int channel, int key, std::int32_t noteId, std::uint8_t value, uw::MidiMessage* out) noexcept;
    std::size_t timbre(int channel, int key, std::int32_t noteId, std::uint8_t value, uw::MidiMessage* out) noexcept;

    // One channel voice message, MIDI 1.0 or 2.0: a note, or anything else on a channel.
    std::size_t process(double now, const uw::MidiMessage& in, uw::MidiMessage* out) noexcept;

    // Whether a note of this address is sounding here, or any is.
    bool owns(int channel, int key, std::int32_t noteId) const noexcept;
    bool sounding() const noexcept;

    // The zone has been set up at the receiver. close() takes it down again: no member channels, and
    // the bend ranges back to ±2, so playing without MPE bends as before. Call it with nothing sounding.
    bool        open() const noexcept { return open_; }
    std::size_t close(uw::MidiMessage* out) noexcept;

    // Forget every sounding note (host reset); the setup goes out again before the next.
    void reset() noexcept;

private:
    struct Note {
        int          id      = 0;    // the encoder's; 0 is a free slot
        int          channel = 0;
        int          key     = 0;
        std::int32_t noteId  = -1;
        double       base    = 0;    // the step's pitch, semitones above MIDI note 0
        double       tuning  = 0;    // Pitch 7.9 or 7.25's offset from its key, or a CLAP tuning
        double       bend    = 0;    // per-note pitch bend
        double       pitch() const noexcept { return base + tuning + bend; }
    };
    struct Parameter {               // the RPN or NRPN a channel has selected
        std::uint8_t msb = 0x7F, lsb = 0x7F;
        bool         nrpn = false;
    };
    struct Zones {                   // the MPE zones a sender has set up on a group, by RPN 6
        std::uint8_t lower = 0, upper = 0;   // member channels: 2 and up, 15 and down
    };

    bool isMember(int channel) const noexcept;
    static bool matches(const Note& n, int channel, int key, std::int32_t noteId) noexcept;
    template <typename F> std::size_t forEach(int channel, int key, std::int32_t noteId, F&& f) noexcept;

    std::size_t strike(double now, int channel, int key, std::int32_t noteId, double tuning,
                       std::uint16_t velocity, uw::MidiMessage* out) noexcept;
    std::size_t controlChange(int channel, std::uint8_t number, std::uint8_t value, uw::MidiMessage* out) noexcept;
    std::size_t dataEntry(int channel, std::uint8_t number, std::uint8_t value, uw::MidiMessage* out) noexcept;
    std::size_t perNote(const uw::MidiMessage& in, int channel, uw::MidiMessage* out) noexcept;

    uw::ump::MpeEncoder        encoder_;
    std::array<Note, uw::ump::MpeEncoder::kMembers> notes_{};
    std::array<Parameter, 256> parameters_{};
    std::array<Zones, 16>      zones_{};               // kept over a reset, as the ranges are
    int                        shift79_[128] = {};
    int                        nextId_       = 1;
    double                     masterRange_  = 2.0;    // the master channel's bend range, semitones
    double                     perNoteRange_ = 2.0;    // MIDI 2.0's per-note bend range (RPN 0/7)
    double                     setupAt_      = 0;
    bool                       open_         = false;
    bool                       setUp_        = false;  // since the last reset
    bool                       pedal_        = false;
};

} // namespace edospread12
