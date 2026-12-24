#include "MpeSpread.h"

#include <algorithm>
#include <cmath>

#include "uw/ump/Ump.h"

namespace edospread12 {

namespace ump = uw::ump;

namespace {

constexpr std::uint8_t kTimbre = 74;

uw::MidiMessage midi1(ump::Status status, int channel, int d1, int d2) noexcept {
    uw::MidiMessage m;
    m.words[0] = 0x2000'0000u | std::uint32_t(status) << 20 | std::uint32_t(channel & 0xF) << 16 |
                 std::uint32_t(d1 & 0x7F) << 8 | std::uint32_t(d2 & 0x7F);
    m.wordCount = 1;
    return m;
}

uw::MidiMessage masterCc(int number, int value) noexcept {
    return midi1(ump::Status::ControlChange, 0, number, value);
}

std::uint8_t to7(std::uint32_t value32) noexcept { return std::uint8_t(ump::scaleDown(value32, 32, 7)); }

} // namespace

void MpeSpread::setShifts(const int (&shift79)[128]) noexcept {
    std::copy(std::begin(shift79), std::end(shift79), std::begin(shift79_));
}

bool MpeSpread::matches(const Note& n, int channel, int key, std::int32_t noteId) noexcept {
    if (n.id == 0 || (channel >= 0 && n.channel != channel) || (key >= 0 && n.key != key)) return false;
    // A note that came with no id (from MIDI) is only found by its channel and key.
    return noteId < 0 || n.noteId == noteId || (n.noteId < 0 && channel >= 0 && key >= 0);
}

template <typename F>
std::size_t MpeSpread::forEach(int channel, int key, std::int32_t noteId, F&& f) noexcept {
    std::size_t n = 0;
    for (Note& note : notes_)
        if (matches(note, channel, key, noteId)) n += f(note, n);
    return n;
}

bool MpeSpread::owns(int channel, int key, std::int32_t noteId) const noexcept {
    return std::any_of(notes_.begin(), notes_.end(), [&](const Note& n) { return matches(n, channel, key, noteId); });
}

bool MpeSpread::sounding() const noexcept { return owns(-1, -1, -1); }

std::size_t MpeSpread::strike(double now, int channel, int key, std::int32_t noteId, double tuning,
                              std::uint16_t velocity, uw::MidiMessage* out) noexcept {
    if (key < 0 || key > 127) return 0;
    // The same key again: its old note ends first.
    std::size_t n = noteOff(channel, key, -1, out);

    Note note;
    note.channel = channel;
    note.key     = key;
    note.noteId  = noteId;
    note.base    = key + shift79_[key] / 512.0;
    note.tuning  = tuning;
    if (note.pitch() < 0.0 || note.pitch() >= 128.0) return n;   // out of MIDI's range: dropped

    // Into a silent zone the setup ends nothing. Notes the pedal holds are still ringing.
    if (!setUp_ || (!sounding() && !pedal_ && now - setupAt_ >= kSetupRepeat)) {
        n += encoder_.setup(masterRange_, out + n);
        setupAt_ = now;
        open_ = setUp_ = true;
    }
    note.id = nextId_;
    nextId_ = nextId_ == 0x7FFF'FFFF ? 1 : nextId_ + 1;
    n += encoder_.noteOn(note.id, note.pitch(), velocity, out + n);
    // With all 15 in use the encoder ended the oldest, so a slot is free.
    for (Note& old : notes_)
        if (old.id != 0 && !encoder_.sounding(old.id)) old = Note{};
    for (Note& slot : notes_)
        if (slot.id == 0) {
            slot = note;
            break;
        }
    return n;
}

std::size_t MpeSpread::noteOn(double now, int channel, int key, std::int32_t noteId, std::uint16_t velocity,
                              uw::MidiMessage* out) noexcept {
    return strike(now, channel, key, noteId, 0.0, velocity, out);
}

std::size_t MpeSpread::noteOff(int channel, int key, std::int32_t noteId, uw::MidiMessage* out) noexcept {
    return forEach(channel, key, noteId, [&](Note& note, std::size_t n) {
        const std::size_t written = encoder_.noteOff(note.id, out + n);
        note = Note{};
        return written;
    });
}

std::size_t MpeSpread::tuning(int channel, int key, std::int32_t noteId, double semitones,
                              uw::MidiMessage* out) noexcept {
    return forEach(channel, key, noteId, [&](Note& note, std::size_t n) {
        note.tuning = semitones;
        return encoder_.glide(note.id, note.pitch(), out + n);
    });
}

std::size_t MpeSpread::pressure(int channel, int key, std::int32_t noteId, std::uint8_t value,
                                uw::MidiMessage* out) noexcept {
    return forEach(channel, key, noteId,
                   [&](Note& note, std::size_t n) { return encoder_.pressure(note.id, value, out + n); });
}

std::size_t MpeSpread::timbre(int channel, int key, std::int32_t noteId, std::uint8_t value,
                              uw::MidiMessage* out) noexcept {
    return forEach(channel, key, noteId,
                   [&](Note& note, std::size_t n) { return encoder_.controller(note.id, kTimbre, value, out + n); });
}

// MIDI 2.0's messages for one note.
std::size_t MpeSpread::perNote(const uw::MidiMessage& in, int channel, uw::MidiMessage* out) noexcept {
    const int           key   = ump::noteNumber(in);
    const std::uint32_t value = in.words[1];
    if (ump::status(in) == ump::Status::PerNotePitchBend)
        return forEach(channel, key, -1, [&](Note& note, std::size_t n) {
            note.bend = (double(value) - 2147483648.0) / 2147483648.0 * perNoteRange_;
            return encoder_.glide(note.id, note.pitch(), out + n);
        });
    if (ump::status(in) == ump::Status::RegisteredPerNoteController) {
        const auto index = in.words[0] & 0xFF;
        // Pitch 7.25: an absolute pitch, which moves with the key, as NoteRemap's.
        if (index == 3) return tuning(channel, key, -1, value / 33554432.0 - key, out);
        if (index == kTimbre) return timbre(channel, key, -1, to7(value), out);
    }
    return 0;   // no place in MPE
}

// Whether the channel carries single notes in a sender's own MPE zone.
bool MpeSpread::isMember(int channel) const noexcept {
    const Zones& z = zones_[std::size_t(channel / 16)];
    const int    c = channel % 16;
    return (c >= 1 && c <= z.lower) || (c <= 14 && c >= 15 - z.upper);
}

// Data entry for the RPN or NRPN the channel has selected.
std::size_t MpeSpread::dataEntry(int channel, std::uint8_t number, std::uint8_t value,
                                 uw::MidiMessage* out) noexcept {
    const Parameter& p = parameters_[std::size_t(channel)];
    if (p.msb == 0x7F && p.lsb == 0x7F) return 0;   // none selected
    if (!p.nrpn && p.msb == 0) {
        if (p.lsb == 6) {   // another MPE zone's setup: noted, not passed on, as this one is ours
            Zones&             z       = zones_[std::size_t(channel / 16)];
            const std::uint8_t members = std::min<std::uint8_t>(value, 15);
            if (number == 6 && channel % 16 == 0) z.lower = members;
            else if (number == 6 && channel % 16 == 15) z.upper = members;
            return 0;
        }
        if (p.lsb == 0 && isMember(channel)) return 0;   // its notes' range (±48), not the wheel's
        if (p.lsb == 0 || p.lsb == 7) {
            double& range = p.lsb == 0 ? masterRange_ : perNoteRange_;
            if (number == 6) range = value;
            else if (number == 38) range = std::floor(range) + std::min<int>(value, 99) / 100.0;
            if (p.lsb == 7) return 0;   // MIDI 2.0's alone
        }
    }
    // Selected afresh, since the setup selects others on the master channel.
    out[0] = masterCc(p.nrpn ? 99 : 101, p.msb);
    out[1] = masterCc(p.nrpn ? 98 : 100, p.lsb);
    out[2] = masterCc(number, value);
    return 3;
}

std::size_t MpeSpread::controlChange(int channel, std::uint8_t number, std::uint8_t value,
                                     uw::MidiMessage* out) noexcept {
    Parameter& p = parameters_[std::size_t(channel)];
    switch (number) {
        case 101: case 99: p.msb = value; p.nrpn = number == 99; return 0;
        case 100: case 98: p.lsb = value; p.nrpn = number == 98; return 0;
        case 6: case 38: case 96: case 97: return dataEntry(channel, number, value, out);
        case 64: pedal_ = value >= 64; break;
        case 121: pedal_ = false; break;   // Reset All Controllers lifts it
        case 120: case 123: {
            const std::size_t n = noteOff(channel, -1, -1, out);
            out[n] = masterCc(number, value);
            return n + 1;
        }
        case 124: case 125: case 126: case 127:   // the zone's mode is set; these end notes too
            return noteOff(channel, -1, -1, out);
        default: break;
    }
    out[0] = masterCc(number, value);
    return 1;
}

std::size_t MpeSpread::process(double now, const uw::MidiMessage& in, uw::MidiMessage* out) noexcept {
    if (!ump::isChannelVoice(in)) return 0;
    const int  channel = ump::group(in) * 16 + ump::channel(in);
    const bool midi2   = ump::messageType(in) == ump::MessageType::Midi2ChannelVoice;
    if (ump::isNoteOn(in)) {
        const int key = ump::noteNumber(in);
        // A pitch the note arrives with keeps its offset from its key.
        return strike(now, channel, key, -1, ump::notePitch79(in) / 512.0 - key, ump::velocity16(in), out);
    }
    if (ump::isNoteOff(in)) return noteOff(channel, ump::noteNumber(in), -1, out);

    switch (ump::status(in)) {
        case ump::Status::PolyPressure:
            return pressure(channel, ump::noteNumber(in), -1,
                            midi2 ? to7(in.words[1]) : std::uint8_t(in.words[0] & 0x7F), out);
        case ump::Status::RegisteredPerNoteController:
        case ump::Status::AssignablePerNoteController:
        case ump::Status::PerNotePitchBend:
        case ump::Status::PerNoteManagement:
            return perNote(in, channel, out);
        default: break;
    }

    // The keyboard's own messages, as MIDI 1.0, on the master channel.
    uw::MidiMessage   parts[ump::kMaxTranslatedMessages];
    const std::size_t count = ump::downconvert(in, parts, ump::kMaxTranslatedMessages);
    std::size_t       n     = 0;
    for (std::size_t i = 0; i < count; ++i) {
        uw::MidiMessage& m = parts[i];
        if (ump::messageType(m) != ump::MessageType::Midi1ChannelVoice) continue;
        if (ump::status(m) == ump::Status::ControlChange) {
            n += controlChange(channel, std::uint8_t((m.words[0] >> 8) & 0x7F), std::uint8_t(m.words[0] & 0x7F), out + n);
            continue;
        }
        m.words[0] &= 0xF0F0'FFFFu;   // group 0, channel 1
        out[n++] = m;
    }
    return n;
}

std::size_t MpeSpread::close(uw::MidiMessage* out) noexcept {
    if (!open_) return 0;
    std::size_t n    = 0;
    auto        rpn0 = [&](int channel, double range) {
        out[n++] = midi1(ump::Status::ControlChange, channel, 101, 0);
        out[n++] = midi1(ump::Status::ControlChange, channel, 100, 0);
        out[n++] = midi1(ump::Status::ControlChange, channel, 6, int(range));
    };
    out[n++] = masterCc(101, 0);   // RPN 6: a zone of no members is no zone
    out[n++] = masterCc(100, 6);
    out[n++] = masterCc(6, 0);
    rpn0(0, masterRange_);
    for (std::size_t c = 1; c <= ump::MpeEncoder::kMembers; ++c) {
        out[n++] = midi1(ump::Status::PitchBend, int(c), 0, 64);   // centred: the last note's is left on it
        rpn0(int(c), 2.0);
    }
    open_ = setUp_ = false;
    return n;
}

void MpeSpread::reset() noexcept {
    encoder_ = ump::MpeEncoder{};
    notes_.fill(Note{});
    parameters_.fill(Parameter{});
    setUp_ = false;
    pedal_ = false;
}

} // namespace edospread12
