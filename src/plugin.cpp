// src/plugin.cpp — EDOSpread12: the CLAP plugin around SpreadCore. A note effect with one note
// input and one note output port and 17 parameters (EDO, Origin, Fill, a step for each of the 12
// keys from the origin, MPE output and MPE pass-through). Hand-written CLAP entry point, as Retune's, so the ports can speak
// MIDI 2.0.
//
// The ports advertise CLAP | MIDI | MIDI2 and prefer MIDI2 (docs/design.md: MIDI 2.0 is the base
// case). Output follows input: CLAP_EVENT_MIDI2 leaves as CLAP_EVENT_MIDI2, and CLAP note events
// as CLAP note events with the fraction as a tuning expression (uw-core's ClapNoteRemap). A
// CLAP_EVENT_MIDI note on a whole key leaves as CLAP_EVENT_MIDI; one with a fraction leaves as
// CLAP_EVENT_MIDI2, since MIDI 1.0 can't carry it (docs/design.md, "Behaviour"). That needs a host
// that takes MIDI 2.0: where the host's note dialects don't include MIDI2, MIDI 1.0 is rounded to
// the nearest key instead, as in Retune.
//
// With MPE output on, every note, whatever its dialect, leaves as MPE in CLAP_EVENT_MIDI instead
// (MpeSpread.h; docs/design.md, "MPE output"): microtones where only MIDI 1.0 goes, as in REAPER.
// A note ends the way it began, so switching it with keys held leaves none stuck.
//
// With MPE pass-through on, notes that come in on MPE's member channels, and all that goes with
// them, leave as they came (MpeInput.h; docs/design.md, "MPE pass-through").
//
// Inside clap-wrapper (the AUv2) the ports prefer MIDI 2.0 too, and MIDI 1.0 is promoted: the
// wrapper is erickampman/clap-wrapper's unlikelyware branch, whose AUv2 asks the host for
// MIDI 2.0 input and passes MIDI 2.0 output whole to a host that takes event lists (Logic). Both
// ports have id 0, as Retune's: the AUv2 wrapper sends an output event to the port whose id equals
// the event's port_index.
//
// The step parameters are named for their keys, which the origin decides ("Step A", "Step A#" …
// with an A origin). Changing Origin asks the host to rescan the parameter info.
//
// The editor (src/UI/EDOSpread12UI.cpp, DPF + NanoVG) meets this file only at plugin_gui.h: its
// edits arrive through a ring and are applied, and told to the host, at the next process or flush.

#include <clap/clap.h>
#include <strings.h>   // strcasecmp

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "MpeInput.h"
#include "MpeSpread.h"
#include "SpreadCore.h"
#include "plugin_gui.h"
#include "uw/clap/ClapNoteRemap.h"
#include "uw/ump/Ump.h"

#ifndef EDOSPREAD12_VERSION_STRING
#define EDOSPREAD12_VERSION_STRING "0.9.1"
#endif

namespace {

namespace ump = uw::ump;
namespace es  = edospread12;

// ---------------------------------------------------------------------------------------------
// Parameters (appended, never inserted: the ids are the indices)
// ---------------------------------------------------------------------------------------------

enum : uint32_t { kEdo = 0, kOrigin = 1, kFill = 2, kStep0 = 3, kMpe = kStep0 + es::kKeys, kMpeThru };

struct ParamSpec {
    const char* name;     // the step parameters' names come from the origin (stepName)
    const char* symbol;   // state file key
    double      min, max, def;
};

constexpr ParamSpec kParams[] = {
    {"EDO", "edo", es::kMinEdo, es::kMaxEdo, 12},
    {"Origin", "origin", 0, es::kKeys - 1, es::kOriginA},
    {"Fill", "fill", 0, 1, double(es::Fill::Nearest)},
    // The host sees 0 … (max N); SpreadCore clamps each step to 0 … N when it uses it.
    {"Step 1", "step1", 0, es::kMaxEdo, 0},
    {"Step 2", "step2", 0, es::kMaxEdo, 1},
    {"Step 3", "step3", 0, es::kMaxEdo, 2},
    {"Step 4", "step4", 0, es::kMaxEdo, 3},
    {"Step 5", "step5", 0, es::kMaxEdo, 4},
    {"Step 6", "step6", 0, es::kMaxEdo, 5},
    {"Step 7", "step7", 0, es::kMaxEdo, 6},
    {"Step 8", "step8", 0, es::kMaxEdo, 7},
    {"Step 9", "step9", 0, es::kMaxEdo, 8},
    {"Step 10", "step10", 0, es::kMaxEdo, 9},
    {"Step 11", "step11", 0, es::kMaxEdo, 10},
    {"Step 12", "step12", 0, es::kMaxEdo, 11},
    {"MPE output", "mpe", 0, 1, 0},
    {"MPE pass-through", "mpethru", 0, 1, 0},
};
constexpr uint32_t kParamCount = sizeof(kParams) / sizeof(kParams[0]);
static_assert(kParamCount == kMpeThru + 1);

const char* const kNoteNames[es::kKeys] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
const char* const kFillNames[]          = {"Floor", "Nearest"};
const char* const kMpeNames[]           = {"Off", "On"};

// A menu parameter's names, one per value from 0; null for a number.
const char* const* namesOf(uint32_t id) {
    return id == kOrigin ? kNoteNames : id == kFill ? kFillNames : id == kMpe || id == kMpeThru ? kMpeNames : nullptr;
}

double clampParam(uint32_t index, double value) {
    return std::clamp(std::round(value), kParams[index].min, kParams[index].max);
}

// ---------------------------------------------------------------------------------------------
// Editor edits (main thread) → the audio thread, as NoteGran's: process() and flush() are never
// concurrent, so one consumer.
// ---------------------------------------------------------------------------------------------

struct GuiEdit {
    enum Kind : uint8_t { Begin, Value, End } kind;
    uint32_t index;
    double   value;
};

class GuiEditRing {
public:
    bool push(const GuiEdit& edit) {
        const uint32_t t    = tail.load(std::memory_order_relaxed);
        const uint32_t next = (t + 1) & (kCapacity - 1);
        if (next == head.load(std::memory_order_acquire)) return false;   // full: dropped, never blocks
        buffer[t] = edit;
        tail.store(next, std::memory_order_release);
        return true;
    }
    bool pop(GuiEdit& out) {
        const uint32_t h = head.load(std::memory_order_relaxed);
        if (h == tail.load(std::memory_order_acquire)) return false;
        out = buffer[h];
        head.store((h + 1) & (kCapacity - 1), std::memory_order_release);
        return true;
    }

private:
    static constexpr uint32_t kCapacity = 512;   // a power of two; a refill is 12 values and 24 gestures
    GuiEdit                   buffer[kCapacity]{};
    std::atomic<uint32_t>     head{0};
    std::atomic<uint32_t>     tail{0};
};

// ---------------------------------------------------------------------------------------------
// The plugin
// ---------------------------------------------------------------------------------------------

struct Plugin {
    clap_plugin_t      clap{};
    const clap_host_t* host = nullptr;

    // Parameter values: written by process/flush and by state_load; read by the main thread.
    std::atomic<double> values[kParamCount];
    std::atomic<bool>   valuesChangedByState{false};   // state_load → process: re-apply
    std::atomic<bool>   namesChanged{false};           // Origin moved → main thread: rescan info
    std::atomic<int>    scale{0};                      // the editor's Scale menu (es::kScales); state, not a parameter

    es::SpreadCore    core;        // MIDI 1.0 and 2.0; audio thread while active, main thread otherwise
    uw::ClapNoteRemap clapNotes;   // CLAP note events; likewise
    es::MpeSpread     mpe;         // every dialect, with MPE output on; likewise
    // Notes sent through `core` or `clapNotes`, by group and channel, then key: their ends and
    // expression go the same way after MPE is switched on.
    std::bitset<128>  direct[256];
    es::MpeInput      mpeIn;       // which input channels are MPE's; likewise
    std::bitset<128>  passed[256]; // notes passed through as MPE, which end the same way
    double            sampleRate = 48000.0;
    double            blockStart = 0;       // seconds of audio processed before this block
    std::string       scratch;
    bool              wrapped = false;   // hosted by clap-wrapper (AUv2, VST3)

    void*       gui = nullptr;   // the editor's state (EDOSpread12UI.cpp); main thread
    GuiEditRing guiEdits;
    // Input keys held, on any channel: counted on the audio thread, published as bits for the editor.
    uint8_t               heldCount[128] = {};
    std::atomic<uint64_t> heldBits[2]{};
};

Plugin* self(const clap_plugin_t* plugin) { return static_cast<Plugin*>(plugin->plugin_data); }

int value(const Plugin* p, uint32_t id) { return int(p->values[id].load(std::memory_order_relaxed)); }

es::Params currentParams(const Plugin* p) {
    es::Params params;
    params.edo    = value(p, kEdo);
    params.origin = value(p, kOrigin);
    params.fill   = value(p, kFill) == 0 ? es::Fill::Floor : es::Fill::Nearest;
    for (int d = 0; d < es::kKeys; ++d) params.steps[size_t(d)] = value(p, kStep0 + uint32_t(d));
    return params;
}

void applyParams(Plugin* p) {
    const es::Params params = currentParams(p);
    p->core.setParams(params);
    int shifts[128];
    es::shifts(params, shifts);
    p->clapNotes.setShifts(shifts);
    p->mpe.setShifts(shifts);
}

// Stores a value; a new origin renames the steps, so the host is asked to rescan their info.
void storeValue(Plugin* p, uint32_t id, double value) {
    const double v = clampParam(id, value);
    if (id == kOrigin && v != p->values[kOrigin].load(std::memory_order_relaxed)) {
        p->namesChanged.store(true, std::memory_order_release);
        p->host->request_callback(p->host);
    }
    p->values[id].store(v, std::memory_order_relaxed);
}

void applyParamEvent(Plugin* p, const clap_event_param_value_t* ev) {
    if (ev->param_id >= kParamCount) return;
    storeValue(p, ev->param_id, ev->value);
    applyParams(p);
}

// The editor's edits, applied and told to the host (as param and gesture events at time 0, before
// anything else this block sends). True if any value changed.
bool applyGuiEdits(Plugin* p, const clap_output_events_t* out) {
    bool    changed = false;
    GuiEdit edit;
    while (p->guiEdits.pop(edit)) {
        if (edit.index >= kParamCount) continue;
        if (edit.kind == GuiEdit::Value) {
            storeValue(p, edit.index, edit.value);
            changed = true;
        }
        if (out == nullptr) continue;
        if (edit.kind == GuiEdit::Value) {
            clap_event_param_value_t ev{};
            ev.header     = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            ev.param_id   = edit.index;
            ev.note_id    = -1;
            ev.port_index = -1;
            ev.channel    = -1;
            ev.key        = -1;
            ev.value      = p->values[edit.index].load(std::memory_order_relaxed);
            out->try_push(out, &ev.header);
        } else {
            clap_event_param_gesture_t ev{};
            ev.header   = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID,
                           uint16_t(edit.kind == GuiEdit::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                : CLAP_EVENT_PARAM_GESTURE_END),
                           0};
            ev.param_id = edit.index;
            out->try_push(out, &ev.header);
        }
    }
    return changed;
}

// --- held keys, for the editor ---

void hold(Plugin* p, int key, bool on) {
    if (key < 0 || key > 127) return;
    uint8_t& n = p->heldCount[key];
    if (on && n < 255) ++n;
    else if (!on && n > 0) --n;
}

void releaseAll(Plugin* p) { std::memset(p->heldCount, 0, sizeof(p->heldCount)); }

void publishHeld(Plugin* p) {
    uint64_t words[2] = {0, 0};
    for (int k = 0; k < 128; ++k)
        if (p->heldCount[k] != 0) words[k / 64] |= uint64_t(1) << (k % 64);
    p->heldBits[0].store(words[0], std::memory_order_relaxed);
    p->heldBits[1].store(words[1], std::memory_order_relaxed);
}

// A UMP note on or off (MIDI 1.0 or 2.0), or All Sound / Notes Off.
void trackHeld(Plugin* p, const uw::MidiMessage& m) {
    if (!ump::isChannelVoice(m)) return;
    if (ump::isNoteOn(m)) hold(p, ump::noteNumber(m), true);
    else if (ump::isNoteOff(m)) hold(p, ump::noteNumber(m), false);
    else if (ump::status(m) == ump::Status::ControlChange) {
        const auto index = (m.words[0] >> 8) & 0x7F;
        if (index == 120 || index == 123) releaseAll(p);
    }
}

// "Step A", with an A origin, for the first step parameter.
void stepName(const Plugin* p, uint32_t id, char* out, size_t size) {
    const int key = (value(p, kOrigin) + int(id - kStep0)) % es::kKeys;
    std::snprintf(out, size, "Step %s", kNoteNames[key]);
}

// ---------------------------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------------------------

bool push(const clap_output_events_t* out, const clap_event_header_t* h) {
    return out != nullptr && out->try_push != nullptr && out->try_push(out, h);
}

// Push UMP messages at `in`'s time: MIDI 1.0 (MT 0x2) as CLAP_EVENT_MIDI, MIDI 2.0 (MT 0x4,
// including a promoted MIDI 1.0 note) as CLAP_EVENT_MIDI2.
void pushMessages(const clap_event_header_t* in, uint16_t port, const uw::MidiMessage* results, std::size_t n,
                  const clap_output_events_t* out) {
    for (std::size_t i = 0; i < n; ++i) {
        if (ump::messageType(results[i]) == ump::MessageType::Midi1ChannelVoice) {
            clap_event_midi_t ev{};
            ev.header = {sizeof(ev), in->time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, in->flags};
            ev.port_index = port;
            if (ump::toMidi1Bytes(results[i], ev.data) == 0) continue;
            push(out, &ev.header);
        } else {
            clap_event_midi2_t ev{};
            ev.header = {sizeof(ev), in->time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI2, in->flags};
            ev.port_index = port;
            std::memcpy(ev.data, results[i].words, sizeof(ev.data));
            push(out, &ev.header);
        }
    }
}

bool mpeOn(const Plugin* p) { return value(p, kMpe) != 0; }

// Seconds from the start of processing to this event.
double secondsAt(const Plugin* p, const clap_event_header_t* h) { return p->blockStart + h->time / p->sampleRate; }

// Is this one of MIDI 2.0's or MIDI 1.0's messages for one note, other than its Note On?
bool isForOneNote(const uw::MidiMessage& m) {
    switch (ump::status(m)) {
        case ump::Status::RegisteredPerNoteController:
        case ump::Status::AssignablePerNoteController:
        case ump::Status::PerNotePitchBend:
        case ump::Status::PerNoteManagement:
        case ump::Status::PolyPressure: return true;
        default:                        return ump::isNoteOff(m);
    }
}

bool thruOn(const Plugin* p) { return value(p, kMpeThru) != 0; }

// The end of a note, in `m`'s protocol.
uw::MidiMessage endOf(const uw::MidiMessage& m) {
    const auto group = ump::group(m), channel = ump::channel(m), key = ump::noteNumber(m);
    return ump::messageType(m) == ump::MessageType::Midi2ChannelVoice ? ump::midi2NoteOff(group, channel, key)
                                                                      : ump::midi1NoteOff(group, channel, key);
}

// MPE pass-through: true if `m` is MPE's, and has gone out as it came. A note ends the way it began,
// so switching with keys held leaves none stuck.
bool passMpe(Plugin* p, const clap_event_header_t* in, uint16_t port, const uw::MidiMessage& m,
             const clap_output_events_t* out) {
    p->mpeIn.watch(m);
    if (!ump::isChannelVoice(m)) return false;   // passes anyway
    const int         channel = ump::group(m) * 16 + ump::channel(m);
    std::bitset<128>& passed  = p->passed[channel];
    std::bitset<128>& direct  = p->direct[channel];
    const bool        on      = thruOn(p);
    uw::MidiMessage   results[es::MpeSpread::kMaxOut];

    if (ump::isNoteOn(m)) {
        const int  key  = ump::noteNumber(m);
        const bool pass = on && p->mpeIn.isMember(channel);   // a master channel's notes are a keyboard's
        const auto end  = endOf(m);
        if (!pass) {
            if (passed[size_t(key)]) {   // the same key, from before the switch: ended first
                pushMessages(in, port, &end, 1, out);
                passed[size_t(key)] = false;
            }
            return false;
        }
        if (direct[size_t(key)]) {
            pushMessages(in, port, results, p->core.process(end, results), out);
            direct[size_t(key)] = false;
        }
        pushMessages(in, port, results, p->mpe.noteOff(channel, key, -1, results), out);
        passed[size_t(key)] = true;
    } else if (isForOneNote(m)) {
        const auto key = size_t(ump::noteNumber(m));
        if (!passed[key]) return false;
        if (ump::isNoteOff(m)) passed[key] = false;
    } else {
        // The channel's own: bends, pressure, CC 74, the zone's setup. Also while a note from before
        // it was switched off is held.
        if (!(on && p->mpeIn.covers(channel)) && passed.none()) return false;
        const auto number = (m.words[0] >> 8) & 0x7F;
        if (ump::status(m) == ump::Status::ControlChange && (number == 120 || number >= 123)) {
            // Ends the channel's notes, whichever way they went.
            pushMessages(in, port, results, p->mpe.noteOff(channel, -1, -1, results), out);
            passed.reset();
            direct.reset();
            pushMessages(in, port, results, p->core.process(m, results), out);
            return true;
        }
    }
    push(out, in);
    return true;
}

// Run one UMP through MPE output or the core, and push what comes out.
void spreadAndPush(Plugin* p, const clap_event_header_t* in, uint16_t port, const uw::MidiMessage& m,
                   const clap_output_events_t* out) {
    if (passMpe(p, in, port, m, out)) return;
    bool viaMpe = false;
    if (ump::isChannelVoice(m)) {
        const int         channel = ump::group(m) * 16 + ump::channel(m);
        const int         key     = ump::noteNumber(m);
        std::bitset<128>& direct  = p->direct[channel];
        viaMpe = mpeOn(p);
        if (ump::isNoteOn(m)) {
            if (viaMpe && direct[size_t(key)]) {   // the same key, from before the switch: ended first
                uw::MidiMessage results[es::kMaxOut];
                pushMessages(in, port, results, p->core.process(endOf(m), results), out);
            } else if (!viaMpe && p->mpe.owns(channel, key, -1)) {
                uw::MidiMessage results[es::MpeSpread::kMaxOut];
                pushMessages(in, port, results, p->mpe.noteOff(channel, key, -1, results), out);
            }
            direct[size_t(key)] = !viaMpe;
        } else if (isForOneNote(m)) {
            viaMpe = p->mpe.owns(channel, key, -1) || (viaMpe && !direct[size_t(key)]);
            if (ump::isNoteOff(m)) direct[size_t(key)] = false;
        } else if (ump::status(m) == ump::Status::ControlChange) {
            const auto number = (m.words[0] >> 8) & 0x7F;
            if (number == 120 || number >= 123) {   // ends the channel's notes, whichever way they went
                if (viaMpe && direct.any()) {
                    uw::MidiMessage results[es::kMaxOut];
                    pushMessages(in, port, results, p->core.process(m, results), out);
                } else if (!viaMpe && p->mpe.owns(channel, -1, -1)) {
                    uw::MidiMessage results[es::MpeSpread::kMaxOut];
                    pushMessages(in, port, results, p->mpe.noteOff(channel, -1, -1, results), out);
                }
                direct.reset();
            }
        }
    }
    if (viaMpe) {
        uw::MidiMessage results[es::MpeSpread::kMaxOut];
        pushMessages(in, port, results, p->mpe.process(secondsAt(p, in), m, results), out);
    } else {
        uw::MidiMessage results[es::kMaxOut];
        pushMessages(in, port, results, p->core.process(m, results), out);
    }
}

// The same for a CLAP note event. An address part of -1 means any.
void spreadClapNote(Plugin* p, const clap_event_header_t* h, const clap_output_events_t* out) {
    uw::MidiMessage results[es::MpeSpread::kMaxOut];
    if (h->type == CLAP_EVENT_NOTE_EXPRESSION) {
        const auto* ev = reinterpret_cast<const clap_event_note_expression_t*>(h);
        if (p->mpe.owns(ev->channel, ev->key, ev->note_id)) {
            const auto  v7 = uint8_t(std::lround(std::clamp(ev->value, 0.0, 1.0) * 127.0));
            std::size_t n  = 0;   // MPE has no place for the others
            if (ev->expression_id == CLAP_NOTE_EXPRESSION_TUNING)
                n = p->mpe.tuning(ev->channel, ev->key, ev->note_id, ev->value, results);
            else if (ev->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE)
                n = p->mpe.pressure(ev->channel, ev->key, ev->note_id, v7, results);
            else if (ev->expression_id == CLAP_NOTE_EXPRESSION_BRIGHTNESS)
                n = p->mpe.timbre(ev->channel, ev->key, ev->note_id, v7, results);
            pushMessages(h, uint16_t(std::max<int>(ev->port_index, 0)), results, n, out);
            if (ev->key >= 0 && ev->channel >= 0) return;   // that one note
        }
        if (!mpeOn(p)) {
            p->clapNotes.process(h, out);
            return;
        }
        for (int c = 0; c < 16; ++c)   // only to notes from before the switch
            if ((ev->channel < 0 || ev->channel == c) &&
                (ev->key < 0 ? p->direct[c].any() : ev->key < 128 && p->direct[c][size_t(ev->key)])) {
                p->clapNotes.process(h, out);
                return;
            }
        return;
    }

    const auto* ev   = reinterpret_cast<const clap_event_note_t*>(h);
    const auto  port = uint16_t(std::max<int>(ev->port_index, 0));
    if (h->type == CLAP_EVENT_NOTE_ON) {
        if (ev->key < 0 || ev->key > 127 || ev->channel < 0 || ev->channel > 15) {   // no one note
            if (!mpeOn(p)) p->clapNotes.process(h, out);
            return;
        }
        std::bitset<128>& direct = p->direct[ev->channel];
        if (!mpeOn(p)) {
            pushMessages(h, port, results, p->mpe.noteOff(ev->channel, ev->key, -1, results), out);
            direct[size_t(ev->key)] = true;
            p->clapNotes.process(h, out);
            return;
        }
        if (direct[size_t(ev->key)]) {
            clap_event_note_t end = *ev;
            end.header.type       = CLAP_EVENT_NOTE_OFF;
            end.note_id           = -1;
            p->clapNotes.process(&end.header, out);
            direct[size_t(ev->key)] = false;
        }
        const auto velocity = uint16_t(std::lround(std::clamp(ev->velocity, 0.0, 1.0) * 65535.0));
        pushMessages(h, port, results,
                     p->mpe.noteOn(secondsAt(p, h), ev->channel, ev->key, ev->note_id, velocity, results), out);
        return;
    }

    // An end: to MPE's notes, and to the others, unless it's for one note of MPE's, or MPE is on and
    // none of the others match.
    const bool one = ev->key >= 0 && ev->channel >= 0 && p->mpe.owns(ev->channel, ev->key, ev->note_id);
    pushMessages(h, port, results, p->mpe.noteOff(ev->channel, ev->key, ev->note_id, results), out);
    bool others = !mpeOn(p) && !one;
    for (int c = 0; c < 16; ++c) {
        if (ev->channel >= 0 && ev->channel != c) continue;
        if (ev->key < 0) {
            others |= p->direct[c].any();
            if (ev->note_id < 0) p->direct[c].reset();
        } else if (ev->key < 128) {
            others |= p->direct[c][size_t(ev->key)];
            p->direct[c][size_t(ev->key)] = false;
        }
    }
    if (others) p->clapNotes.process(h, out);
}

// MPE was switched off and its last note has ended: the zone is taken down. Not while MPE passes
// through, which needs it.
void closeMpe(Plugin* p, const clap_output_events_t* out) {
    if (mpeOn(p) || thruOn(p) || !p->mpe.open() || p->mpe.sounding()) return;
    uw::MidiMessage           results[es::MpeSpread::kMaxOut];
    const clap_event_header_t start{sizeof(start), 0, CLAP_CORE_EVENT_SPACE_ID, 0, 0};
    pushMessages(&start, 0, results, p->mpe.close(results), out);
}

void resetNotes(Plugin* p) {
    p->core.reset();
    p->clapNotes.reset();
    p->mpe.reset();
    for (auto& keys : p->direct) keys.reset();
    for (auto& keys : p->passed) keys.reset();
    releaseAll(p);
    publishHeld(p);
}

void handleEvent(Plugin* p, const clap_event_header_t* h, const clap_output_events_t* out) {
    if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
    switch (h->type) {
        case CLAP_EVENT_PARAM_VALUE:
            applyParamEvent(p, reinterpret_cast<const clap_event_param_value_t*>(h));
            break;

        case CLAP_EVENT_MIDI2: {
            const auto* ev = reinterpret_cast<const clap_event_midi2_t*>(h);
            uw::MidiMessage m;
            std::memcpy(m.words, ev->data, sizeof(m.words));
            m.wordCount = ump::wordCountForType(uint8_t(m.words[0] >> 28));
            trackHeld(p, m);
            spreadAndPush(p, h, ev->port_index, m, out);
            break;
        }

        case CLAP_EVENT_MIDI: {
            const auto* ev = reinterpret_cast<const clap_event_midi_t*>(h);
            if (ev->data[0] >= 0x80 && ev->data[0] < 0xF0) {
                // Channel voice: wrap as MT 0x2 (group 0), the core's MIDI 1.0 form.
                uw::MidiMessage m;
                m.words[0]  = 0x2000'0000u | (uint32_t(ev->data[0]) << 16) |
                              (uint32_t(ev->data[1] & 0x7F) << 8) | uint32_t(ev->data[2] & 0x7F);
                m.wordCount = 1;
                trackHeld(p, m);
                spreadAndPush(p, h, ev->port_index, m, out);
            } else {
                push(out, h);   // system messages pass through as they are
            }
            break;
        }

        case CLAP_EVENT_NOTE_ON:
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE: {
            const auto* ev = reinterpret_cast<const clap_event_note_t*>(h);
            if (ev->key < 0) {
                if (h->type != CLAP_EVENT_NOTE_ON) releaseAll(p);   // a wildcard end
            } else {
                hold(p, ev->key, h->type == CLAP_EVENT_NOTE_ON);
            }
            spreadClapNote(p, h, out);
            break;
        }
        case CLAP_EVENT_NOTE_EXPRESSION:
            spreadClapNote(p, h, out);
            break;

        case CLAP_EVENT_MIDI_SYSEX:
            push(out, h);   // SysEx passes through
            break;

        default:
            break;
    }
}

// ---------------------------------------------------------------------------------------------
// clap_plugin
// ---------------------------------------------------------------------------------------------

bool plug_init(const clap_plugin_t* plugin) {
    Plugin* p = self(plugin);
    // Promote MIDI 1.0 to MIDI 2.0 only where MIDI 2.0 can leave: a host whose note dialects
    // include MIDI2, or the AUv2 wrapper (its MIDI 2.0 output patch).
    const auto* notePorts = static_cast<const clap_host_note_ports_t*>(
        p->host->get_extension(p->host, CLAP_EXT_NOTE_PORTS));
    const bool hostMidi2 = notePorts != nullptr && notePorts->supported_dialects != nullptr &&
                           (notePorts->supported_dialects(p->host) & CLAP_NOTE_DIALECT_MIDI2) != 0;
    p->core.setPromoteMidi1(hostMidi2 || p->wrapped);
    return true;
}

void plug_destroy(const clap_plugin_t* plugin) { delete self(plugin); }

bool plug_activate(const clap_plugin_t* plugin, double sampleRate, uint32_t, uint32_t) {
    Plugin* p = self(plugin);
    if (sampleRate > 0) p->sampleRate = sampleRate;
    resetNotes(p);
    applyParams(p);
    p->valuesChangedByState.store(false, std::memory_order_relaxed);
    return true;
}

void plug_deactivate(const clap_plugin_t*) {}
bool plug_start_processing(const clap_plugin_t*) { return true; }
void plug_stop_processing(const clap_plugin_t*) {}

void plug_reset(const clap_plugin_t* plugin) { resetNotes(self(plugin)); }

clap_process_status plug_process(const clap_plugin_t* plugin, const clap_process_t* process) {
    Plugin* p = self(plugin);
    const bool fromGui = applyGuiEdits(p, process->out_events);
    if (p->valuesChangedByState.exchange(false, std::memory_order_acquire) || fromGui)
        applyParams(p);
    closeMpe(p, process->out_events);

    const clap_input_events_t* in = process->in_events;
    const uint32_t count = in != nullptr ? in->size(in) : 0;
    for (uint32_t i = 0; i < count; ++i)
        handleEvent(p, in->get(in, i), process->out_events);
    p->blockStart += process->frames_count / p->sampleRate;
    publishHeld(p);
    return CLAP_PROCESS_CONTINUE;
}

void plug_on_main_thread(const clap_plugin_t* plugin) {
    Plugin* p = self(plugin);
    if (!p->namesChanged.exchange(false, std::memory_order_acquire)) return;
    const auto* hostParams = static_cast<const clap_host_params_t*>(
        p->host->get_extension(p->host, CLAP_EXT_PARAMS));
    if (hostParams != nullptr && hostParams->rescan != nullptr)
        hostParams->rescan(p->host, CLAP_PARAM_RESCAN_INFO);
}

// ---------------------------------------------------------------------------------------------
// audio-ports extension: none (a note effect)
// ---------------------------------------------------------------------------------------------

uint32_t audio_ports_count(const clap_plugin_t*, bool) { return 0; }
bool audio_ports_get(const clap_plugin_t*, uint32_t, bool, clap_audio_port_info_t*) { return false; }
const clap_plugin_audio_ports_t kAudioPorts = {audio_ports_count, audio_ports_get};

// ---------------------------------------------------------------------------------------------
// note-ports extension: one in, one out
// ---------------------------------------------------------------------------------------------

uint32_t note_ports_count(const clap_plugin_t*, bool) { return 1; }

bool note_ports_get(const clap_plugin_t*, uint32_t index, bool isInput, clap_note_port_info_t* info) {
    if (index != 0) return false;
    std::memset(info, 0, sizeof(*info));
    info->id                 = 0;   // ids may overlap between inputs and outputs
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI2;
    info->preferred_dialect  = CLAP_NOTE_DIALECT_MIDI2;
    std::snprintf(info->name, sizeof(info->name), "%s", isInput ? "Notes in" : "Notes out");
    return true;
}

const clap_plugin_note_ports_t kNotePorts = {note_ports_count, note_ports_get};

// ---------------------------------------------------------------------------------------------
// params extension
// ---------------------------------------------------------------------------------------------

uint32_t params_count(const clap_plugin_t*) { return kParamCount; }

bool params_get_info(const clap_plugin_t* plugin, uint32_t index, clap_param_info_t* info) {
    if (index >= kParamCount) return false;
    std::memset(info, 0, sizeof(*info));
    info->id            = index;
    info->flags         = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
    if (namesOf(index) != nullptr) info->flags |= CLAP_PARAM_IS_ENUM;
    info->min_value     = kParams[index].min;
    info->max_value     = kParams[index].max;
    info->default_value = kParams[index].def;
    if (index >= kStep0 && index < kMpe) {
        stepName(self(plugin), index, info->name, sizeof(info->name));
        std::snprintf(info->module, sizeof(info->module), "Steps");
    } else {
        std::snprintf(info->name, sizeof(info->name), "%s", kParams[index].name);
    }
    return true;
}

bool params_get_value(const clap_plugin_t* plugin, clap_id id, double* out) {
    if (id >= kParamCount) return false;
    *out = self(plugin)->values[id].load(std::memory_order_relaxed);
    return true;
}

bool params_value_to_text(const clap_plugin_t*, clap_id id, double value, char* out, uint32_t size) {
    if (id >= kParamCount) return false;
    const int v = int(clampParam(id, value));
    if (const char* const* names = namesOf(id)) std::snprintf(out, size, "%s", names[v]);
    else                                        std::snprintf(out, size, "%d", v);
    return true;
}

bool params_text_to_value(const clap_plugin_t*, clap_id id, const char* text, double* out) {
    if (id >= kParamCount) return false;
    // Origin, Fill and the MPE switches take their names too ("A#", "nearest", "on"), ignoring case.
    if (const char* const* names = namesOf(id)) {
        const int count = int(kParams[id].max) + 1;
        for (int i = 0; i < count; ++i)
            if (strcasecmp(text, names[i]) == 0) {
                *out = i;
                return true;
            }
    }
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text) return false;
    *out = clampParam(id, value);
    return true;
}

void params_flush(const clap_plugin_t* plugin, const clap_input_events_t* in,
                  const clap_output_events_t* out) {
    // Never concurrent with process, so the core can be updated here too.
    Plugin* p = self(plugin);
    if (applyGuiEdits(p, out)) applyParams(p);
    const uint32_t count = in != nullptr ? in->size(in) : 0;
    for (uint32_t i = 0; i < count; ++i) {
        const clap_event_header_t* h = in->get(in, i);
        if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE)
            applyParamEvent(p, reinterpret_cast<const clap_event_param_value_t*>(h));
    }
}

const clap_plugin_params_t kParamsExt = {params_count, params_get_info, params_get_value,
                                         params_value_to_text, params_text_to_value, params_flush};

// ---------------------------------------------------------------------------------------------
// state extension: "EDOSpread12 1" then "<symbol> <value>" lines; unknown symbols are ignored.
// "scale <name>" is the editor's Scale menu (es::kScales), not a parameter
// ---------------------------------------------------------------------------------------------

bool state_save(const clap_plugin_t* plugin, const clap_ostream_t* stream) {
    Plugin* p = self(plugin);
    p->scratch = "EDOSpread12 1\n";
    char line[64];
    for (uint32_t i = 0; i < kParamCount; ++i) {
        std::snprintf(line, sizeof(line), "%s %d\n", kParams[i].symbol, value(p, i));
        p->scratch += line;
    }
    // The Scale menu's choice by name, so a change to the menu moves no saved choice.
    p->scratch += std::string("scale ") + es::kScales[std::clamp(p->scale.load(std::memory_order_relaxed), 0, es::kScaleCount - 1)].name + "\n";
    const auto* bytes = reinterpret_cast<const uint8_t*>(p->scratch.data());
    for (uint64_t done = 0; done < p->scratch.size();) {
        const int64_t written = stream->write(stream, bytes + done, p->scratch.size() - done);
        if (written <= 0) return false;
        done += uint64_t(written);
    }
    return true;
}

bool state_load(const clap_plugin_t* plugin, const clap_istream_t* stream) {
    Plugin* p = self(plugin);
    std::string text;
    char buffer[256];
    for (;;) {
        const int64_t read = stream->read(stream, buffer, sizeof(buffer));
        if (read < 0) return false;
        if (read == 0) break;
        text.append(buffer, size_t(read));
    }
    if (text.rfind("EDOSpread12 ", 0) != 0) return false;   // empty, or not ours
    p->scale.store(0, std::memory_order_relaxed);            // a state saved before Scale has none
    p->values[kMpe].store(0, std::memory_order_relaxed);     // nor before MPE output
    p->values[kMpeThru].store(0, std::memory_order_relaxed); // or pass-through

    size_t pos = text.find('\n');
    while (pos != std::string::npos && pos + 1 < text.size()) {
        const size_t start = pos + 1;
        pos = text.find('\n', start);
        const std::string line = text.substr(start, pos == std::string::npos ? std::string::npos
                                                                              : pos - start);
        const size_t space = line.find(' ');
        if (space == std::string::npos) continue;
        if (line.compare(0, space, "scale") == 0)   // by name; one not in the menu is None
            for (int i = 0; i < es::kScaleCount; ++i)
                if (line.compare(space + 1, std::string::npos, es::kScales[i].name) == 0)
                    p->scale.store(i, std::memory_order_relaxed);
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (line.compare(0, space, kParams[i].symbol) == 0)
                p->values[i].store(clampParam(i, std::strtod(line.c_str() + space + 1, nullptr)),
                                   std::memory_order_relaxed);
    }
    p->valuesChangedByState.store(true, std::memory_order_release);

    // The step names follow the origin, so the info may have changed with the values.
    const auto* hostParams = static_cast<const clap_host_params_t*>(
        p->host->get_extension(p->host, CLAP_EXT_PARAMS));
    if (hostParams != nullptr && hostParams->rescan != nullptr)
        hostParams->rescan(p->host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_INFO);
    return true;
}

const clap_plugin_state_t kStateExt = {state_save, state_load};

void plug_on_timer(const clap_plugin_t* plugin, clap_id timerId) { es_gui_on_timer(plugin, timerId); }

const clap_plugin_timer_support_t kTimerExt = {plug_on_timer};

const void* plug_get_extension(const clap_plugin_t*, const char* id) {
    if (std::strcmp(id, CLAP_EXT_GUI) == 0) return es_gui_extension();
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &kTimerExt;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kAudioPorts;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &kNotePorts;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &kParamsExt;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &kStateExt;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------
// descriptor + factory + entry
// ---------------------------------------------------------------------------------------------

const char* kFeatures[] = {
    CLAP_PLUGIN_FEATURE_NOTE_EFFECT,
    CLAP_PLUGIN_FEATURE_UTILITY,
    nullptr,
};

const clap_plugin_descriptor_t kDescriptor = {
    .clap_version = CLAP_VERSION_INIT,
    .id           = "com.unlikelyware.edospread12",
    .name         = "EDOSpread12",
    .vendor       = "Unlikelyware",
    .url          = "https://unlikelyware.com",
    .manual_url   = "",
    .support_url  = "",
    .version      = EDOSPREAD12_VERSION_STRING,
    .description  = "Plays an equal division of the octave from a 12-key keyboard: each key of the "
                    "octave is given its own step.",
    .features     = kFeatures,
};

const clap_plugin_t* factory_create(const clap_plugin_factory_t*, const clap_host_t* host,
                                    const char* id) {
    if (std::strcmp(id, kDescriptor.id) != 0) return nullptr;
    auto* p = new (std::nothrow) Plugin();
    if (p == nullptr) return nullptr;
    p->host = host;
    // clap-wrapper's host names the plugin's real host but keeps its own url (clap_proxy.cpp).
    p->wrapped = host->url != nullptr &&
                 std::strcmp(host->url, "https://github.com/free-audio/clap-wrapper") == 0;
    for (uint32_t i = 0; i < kParamCount; ++i)
        p->values[i].store(kParams[i].def, std::memory_order_relaxed);
    applyParams(p);
    p->clap = clap_plugin_t{
        .desc             = &kDescriptor,
        .plugin_data      = p,
        .init             = plug_init,
        .destroy          = plug_destroy,
        .activate         = plug_activate,
        .deactivate       = plug_deactivate,
        .start_processing = plug_start_processing,
        .stop_processing  = plug_stop_processing,
        .reset            = plug_reset,
        .process          = plug_process,
        .get_extension    = plug_get_extension,
        .on_main_thread   = plug_on_main_thread,
    };
    return &p->clap;
}

uint32_t factory_count(const clap_plugin_factory_t*) { return 1; }

const clap_plugin_descriptor_t* factory_get(const clap_plugin_factory_t*, uint32_t index) {
    return index == 0 ? &kDescriptor : nullptr;
}

const clap_plugin_factory_t kFactory = {factory_count, factory_get, factory_create};

bool entry_init(const char*) { return true; }
void entry_deinit() {}

const void* entry_get_factory(const char* factoryId) {
    return std::strcmp(factoryId, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// The seam the editor calls (plugin_gui.h)
// ---------------------------------------------------------------------------------------------

extern "C" {

const clap_host_t* es_plugin_host(const clap_plugin_t* plugin) { return self(plugin)->host; }

void  es_plugin_set_gui(const clap_plugin_t* plugin, void* gui) { self(plugin)->gui = gui; }
void* es_plugin_get_gui(const clap_plugin_t* plugin) { return self(plugin)->gui; }

uint32_t es_param_count(const clap_plugin_t*) { return kParamCount; }

bool es_param_info(const clap_plugin_t* plugin, uint32_t index, es_param_info_t* info) {
    if (index >= kParamCount) return false;
    static thread_local char names[kParamCount][CLAP_NAME_SIZE];   // the main thread's, for a step
    clap_param_info_t clap{};
    params_get_info(plugin, index, &clap);
    std::snprintf(names[index], sizeof(names[index]), "%s", clap.name);
    info->name   = names[index];
    info->min    = kParams[index].min;
    info->max    = kParams[index].max;
    info->def    = kParams[index].def;
    info->labels = namesOf(index);
    return true;
}

double es_param_value(const clap_plugin_t* plugin, uint32_t index) {
    return index < kParamCount ? self(plugin)->values[index].load(std::memory_order_relaxed) : 0.0;
}

void es_param_text(const clap_plugin_t* plugin, uint32_t index, double v, char* out, uint32_t size) {
    if (size == 0) return;
    out[0] = 0;
    params_value_to_text(plugin, index, v, out, size);
}

void es_param_begin_gesture(const clap_plugin_t* plugin, uint32_t index) {
    self(plugin)->guiEdits.push({GuiEdit::Begin, index, 0.0});
}

void es_param_set_from_gui(const clap_plugin_t* plugin, uint32_t index, double v) {
    Plugin* p = self(plugin);
    if (index >= kParamCount) return;
    // Stored at once, so the editor's next read shows it; applied at the next process() or flush.
    storeValue(p, index, v);   // a new origin asks for the steps' names to be rescanned
    p->guiEdits.push({GuiEdit::Value, index, v});
    const auto* hostParams = static_cast<const clap_host_params_t*>(p->host->get_extension(p->host, CLAP_EXT_PARAMS));
    if (hostParams != nullptr && hostParams->request_flush != nullptr) hostParams->request_flush(p->host);
}

void es_param_end_gesture(const clap_plugin_t* plugin, uint32_t index) {
    self(plugin)->guiEdits.push({GuiEdit::End, index, 0.0});
}

int es_scale(const clap_plugin_t* plugin) { return self(plugin)->scale.load(std::memory_order_relaxed); }

void es_set_scale(const clap_plugin_t* plugin, int index) {
    Plugin* p = self(plugin);
    index     = std::clamp(index, 0, es::kScaleCount - 1);
    if (p->scale.exchange(index, std::memory_order_relaxed) == index) return;
    // Not a parameter, so the host learns of it only as a change of state.
    const auto* hostState = static_cast<const clap_host_state_t*>(p->host->get_extension(p->host, CLAP_EXT_STATE));
    if (hostState != nullptr && hostState->mark_dirty != nullptr) hostState->mark_dirty(p->host);
}

void es_held_keys(const clap_plugin_t* plugin, uint64_t words[2]) {
    words[0] = self(plugin)->heldBits[0].load(std::memory_order_relaxed);
    words[1] = self(plugin)->heldBits[1].load(std::memory_order_relaxed);
}

} // extern "C"

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    .clap_version = CLAP_VERSION_INIT,
    .init         = entry_init,
    .deinit       = entry_deinit,
    .get_factory  = entry_get_factory,
};
