// ClapTests: drives the built EDOSpread12.clap through the CLAP C API, with no DAW: dlopen,
// clap_entry, factory, then events in and the output events checked. SpreadCoreTests covers the
// mapping; this covers the CLAP side: the descriptor, note ports and dialects, the 17 parameters
// (names following the origin, text, flush), MIDI 1.0 promotion and when it's off, CLAP notes,
// MPE output from every dialect, MPE pass-through, and state.
//
// Usage: edospread12-clap-tests /path/to/EDOSpread12.clap. Silent unless a check fails.

#include <clap/clap.h>

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "uw/ump/Ump.h"

namespace {

int failures = 0;

#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// --- host ------------------------------------------------------------------------------------

int gRescans = 0;
clap_param_rescan_flags gRescanFlags = 0;
void hostRescan(const clap_host_t*, clap_param_rescan_flags flags) {
    ++gRescans;
    gRescanFlags |= flags;
}
void hostClear(const clap_host_t*, clap_id, clap_param_clear_flags) {}
void hostRequestFlush(const clap_host_t*) {}
const clap_host_params_t kHostParams = {hostRescan, hostClear, hostRequestFlush};

uint32_t hostDialects(const clap_host_t*) { return CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI2; }
uint32_t hostDialectsMidi1(const clap_host_t*) { return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI; }
void hostNotePortsRescan(const clap_host_t*, uint32_t) {}
const clap_host_note_ports_t kHostNotePorts      = {hostDialects, hostNotePortsRescan};
const clap_host_note_ports_t kHostNotePortsMidi1 = {hostDialectsMidi1, hostNotePortsRescan};

const void* hostGetExtension(const clap_host_t*, const char* id) {
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &kHostParams;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &kHostNotePorts;
    return nullptr;
}
// A host that takes no MIDI 2.0 from plugins (as Bitwig: CLAP | MIDI | MIDI_MPE).
const void* hostGetExtensionMidi1(const clap_host_t*, const char* id) {
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &kHostParams;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &kHostNotePortsMidi1;
    return nullptr;
}
void hostNoop(const clap_host_t*) {}
int gCallbacks = 0;
void hostRequestCallback(const clap_host_t*) { ++gCallbacks; }

const clap_host_t kHost = {
    .clap_version     = CLAP_VERSION_INIT,
    .host_data        = nullptr,
    .name             = "edospread12-clap-tests",
    .vendor           = "Unlikelyware",
    .url              = "",
    .version          = "0",
    .get_extension    = hostGetExtension,
    .request_restart  = hostNoop,
    .request_process  = hostNoop,
    .request_callback = hostRequestCallback,
};

const clap_host_t kMidi1Host = {
    .clap_version     = CLAP_VERSION_INIT,
    .host_data        = nullptr,
    .name             = "edospread12-clap-tests (no MIDI 2.0)",
    .vendor           = "Unlikelyware",
    .url              = "",
    .version          = "0",
    .get_extension    = hostGetExtensionMidi1,
    .request_restart  = hostNoop,
    .request_process  = hostNoop,
    .request_callback = hostNoop,
};

// The same host as clap-wrapper reports itself (clap_proxy.cpp): the real host's name, its url.
const clap_host_t kWrapperHost = {
    .clap_version     = CLAP_VERSION_INIT,
    .host_data        = nullptr,
    .name             = "Logic Pro",
    .vendor           = "The CLAP Wrapper Team",
    .url              = "https://github.com/free-audio/clap-wrapper",
    .version          = "0.16.0",
    .get_extension    = hostGetExtension,
    .request_restart  = hostNoop,
    .request_process  = hostNoop,
    .request_callback = hostNoop,
};

// --- events ----------------------------------------------------------------------------------

// Owns copies of the input events, in order.
struct Input {
    std::vector<std::vector<uint8_t>> storage;

    void add(const clap_event_header_t& h) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(&h);
        storage.emplace_back(bytes, bytes + h.size);
    }
    void midi1(uint32_t time, uint8_t s, uint8_t d1, uint8_t d2) {
        clap_event_midi_t ev{};
        ev.header = {sizeof(ev), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
        ev.data[0] = s; ev.data[1] = d1; ev.data[2] = d2;
        add(ev.header);
    }
    void midi2(uint32_t time, uint32_t w0, uint32_t w1 = 0) {
        clap_event_midi2_t ev{};
        ev.header = {sizeof(ev), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI2, 0};
        ev.data[0] = w0; ev.data[1] = w1;
        add(ev.header);
    }
    void note(uint16_t type, uint32_t time, int32_t noteId, int16_t channel, int16_t key,
              double velocity = 0.8) {
        clap_event_note_t ev{};
        ev.header   = {sizeof(ev), time, CLAP_CORE_EVENT_SPACE_ID, type, 0};
        ev.note_id  = noteId; ev.port_index = 0; ev.channel = channel; ev.key = key;
        ev.velocity = velocity;
        add(ev.header);
    }
    void expression(uint32_t time, clap_note_expression id, int32_t noteId, int16_t channel,
                    int16_t key, double value) {
        clap_event_note_expression_t ev{};
        ev.header        = {sizeof(ev), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_EXPRESSION, 0};
        ev.expression_id = id;
        ev.note_id = noteId; ev.port_index = 0; ev.channel = channel; ev.key = key;
        ev.value = value;
        add(ev.header);
    }
    void param(uint32_t time, clap_id id, double value) {
        clap_event_param_value_t ev{};
        ev.header   = {sizeof(ev), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        ev.param_id = id;
        ev.note_id  = -1; ev.port_index = -1; ev.channel = -1; ev.key = -1;
        ev.value    = value;
        add(ev.header);
    }

    static uint32_t size(const clap_input_events_t* list) {
        return uint32_t(static_cast<const Input*>(list->ctx)->storage.size());
    }
    static const clap_event_header_t* get(const clap_input_events_t* list, uint32_t i) {
        return reinterpret_cast<const clap_event_header_t*>(
            static_cast<const Input*>(list->ctx)->storage[i].data());
    }
};

struct Output {
    struct Event {
        uint32_t time; uint16_t type; uint32_t words[4]; uint8_t bytes[3];
        // CLAP note events and expressions; value is the velocity or the expression value
        int32_t noteId; int16_t channel, key; int32_t expressionId; double value;
    };
    std::vector<Event> events;

    static bool tryPush(const clap_output_events_t* list, const clap_event_header_t* h) {
        auto* self = static_cast<Output*>(list->ctx);
        Event e{h->time, h->type, {}, {}, -1, -1, -1, -1, 0};
        if (h->type == CLAP_EVENT_MIDI2)
            std::memcpy(e.words, reinterpret_cast<const clap_event_midi2_t*>(h)->data, sizeof(e.words));
        else if (h->type == CLAP_EVENT_MIDI)
            std::memcpy(e.bytes, reinterpret_cast<const clap_event_midi_t*>(h)->data, 3);
        else if (h->type == CLAP_EVENT_NOTE_EXPRESSION) {
            const auto* x = reinterpret_cast<const clap_event_note_expression_t*>(h);
            e.noteId = x->note_id; e.channel = x->channel; e.key = x->key;
            e.expressionId = x->expression_id; e.value = x->value;
        } else if (h->type <= CLAP_EVENT_NOTE_END) {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(h);
            e.noteId = n->note_id; e.channel = n->channel; e.key = n->key; e.value = n->velocity;
        }
        self->events.push_back(e);
        return true;
    }
};

bool isMidi1(const Output::Event& e, uint32_t time, uint8_t s, uint8_t d1, uint8_t d2) {
    return e.type == CLAP_EVENT_MIDI && e.time == time && e.bytes[0] == s && e.bytes[1] == d1 &&
           e.bytes[2] == d2;
}
bool isMidi2(const Output::Event& e, uint32_t time, uint32_t w0, uint32_t w1) {
    return e.type == CLAP_EVENT_MIDI2 && e.time == time && e.words[0] == w0 && e.words[1] == w1;
}
bool isNote(const Output::Event& e, uint16_t type, uint32_t time, int32_t noteId, int16_t channel,
            int16_t key) {
    return e.type == type && e.time == time && e.noteId == noteId && e.channel == channel &&
           e.key == key;
}
bool isExpression(const Output::Event& e, uint32_t time, int32_t expressionId, int32_t noteId,
                  int16_t channel, int16_t key, double value) {
    return e.type == CLAP_EVENT_NOTE_EXPRESSION && e.time == time && e.expressionId == expressionId &&
           e.noteId == noteId && e.channel == channel && e.key == key &&
           std::fabs(e.value - value) < 1e-9;
}

// --- the plugin under test -------------------------------------------------------------------

const clap_plugin_entry_t* gEntry = nullptr;
const clap_plugin_factory_t* gFactory = nullptr;

struct Instance {
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    const clap_plugin_note_ports_t* notePorts = nullptr;

    explicit Instance(const clap_host_t* host = &kHost) {
        plugin = gFactory->create_plugin(gFactory, host, "com.unlikelyware.edospread12");
        if (plugin == nullptr || !plugin->init(plugin)) return;
        params    = static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
        state     = static_cast<const clap_plugin_state_t*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
        notePorts = static_cast<const clap_plugin_note_ports_t*>(plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS));
        plugin->activate(plugin, 48000.0, 1, 512);
        plugin->start_processing(plugin);
    }
    ~Instance() {
        if (plugin == nullptr) return;
        plugin->stop_processing(plugin);
        plugin->deactivate(plugin);
        plugin->destroy(plugin);
    }
    bool ok() const { return plugin != nullptr && params != nullptr && state != nullptr && notePorts != nullptr; }

    std::vector<Output::Event> process(Input& in) {
        Output out;
        const clap_input_events_t inList = {&in, Input::size, Input::get};
        const clap_output_events_t outList = {&out, Output::tryPush};
        clap_process_t p{};
        p.steady_time = -1;
        p.frames_count = 512;
        p.in_events = &inList;
        p.out_events = &outList;
        CHECK(plugin->process(plugin, &p) == CLAP_PROCESS_CONTINUE);
        return out.events;
    }

    double value(clap_id id) {
        double v = -1000;
        params->get_value(plugin, id, &v);
        return v;
    }
};

bool openLibrary(const std::string& path) {
    std::string binary = path;
    const std::string name = path.substr(path.find_last_of('/') + 1);
    if (name.size() > 5 && name.compare(name.size() - 5, 5, ".clap") == 0)
        binary = path + "/Contents/MacOS/" + name.substr(0, name.size() - 5);
    void* handle = dlopen(binary.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) return false;
    gEntry = static_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
    if (gEntry == nullptr || !gEntry->init(path.c_str())) return false;
    gFactory = static_cast<const clap_plugin_factory_t*>(gEntry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    return gFactory != nullptr;
}

// --- tests -----------------------------------------------------------------------------------

namespace ump = uw::ump;

enum : clap_id { kEdo = 0, kOrigin = 1, kFill = 2, kStep0 = 3, kMpe = 15, kMpeThru = 16 };

// 19-EDO from A, Nearest: the steps for keys A … G#.
const int kNearest19[12] = {0, 2, 3, 5, 6, 8, 10, 11, 13, 14, 16, 17};

void set19(Input& in) {
    in.param(0, kEdo, 19);
    for (clap_id d = 0; d < 12; ++d) in.param(0, kStep0 + d, kNearest19[d]);
}

// C5 (72) in 19-EDO from A: step 5, 69 + 60/19 semitones.
constexpr uint32_t kC5Pitch79 = 69 * 512 + 1617;

void testDescriptor() {
    CHECK(gFactory->get_plugin_count(gFactory) == 1);
    const clap_plugin_descriptor_t* d = gFactory->get_plugin_descriptor(gFactory, 0);
    CHECK(d != nullptr && std::strcmp(d->id, "com.unlikelyware.edospread12") == 0 &&
          std::strcmp(d->name, "EDOSpread12") == 0);
    bool noteEffect = false;
    for (const char* const* f = d->features; *f != nullptr; ++f)
        noteEffect |= std::strcmp(*f, CLAP_PLUGIN_FEATURE_NOTE_EFFECT) == 0;
    CHECK(noteEffect);
}

void testNotePorts() {
    Instance r;
    CHECK(r.ok());
    if (!r.ok()) return;
    for (bool input : {true, false}) {
        CHECK(r.notePorts->count(r.plugin, input) == 1);
        clap_note_port_info_t info{};
        CHECK(r.notePorts->get(r.plugin, 0, input, &info));
        CHECK(info.supported_dialects ==
              (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI2));
        CHECK(info.preferred_dialect == CLAP_NOTE_DIALECT_MIDI2);
        CHECK(info.id == 0);
    }
    Instance w(&kWrapperHost);
    if (!w.ok()) return;
    clap_note_port_info_t info{};
    CHECK(w.notePorts->get(w.plugin, 0, true, &info) && info.preferred_dialect == CLAP_NOTE_DIALECT_MIDI2);
}

void testParams() {
    Instance r;
    if (!r.ok()) return;
    CHECK(r.params->count(r.plugin) == 17);
    const char* names[] = {"EDO", "Origin", "Fill", "Step A", "Step A#", "Step B", "Step C", "Step C#",
                           "Step D", "Step D#", "Step E", "Step F", "Step F#", "Step G", "Step G#", "MPE output",
                           "MPE pass-through"};
    for (clap_id i = 0; i < 17; ++i) {
        clap_param_info_t info{};
        CHECK(r.params->get_info(r.plugin, i, &info));
        CHECK(info.id == i && std::strcmp(info.name, names[i]) == 0);
        CHECK((info.flags & CLAP_PARAM_IS_STEPPED) != 0);
        CHECK(r.value(i) == info.default_value);
        if (i >= kStep0 && i < kMpe) CHECK(info.min_value == 0 && info.max_value == 96 && info.default_value == i - kStep0);
    }
    clap_param_info_t info{};
    CHECK(r.params->get_info(r.plugin, kEdo, &info) && info.min_value == 1 && info.max_value == 96 &&
          info.default_value == 12);
    CHECK(r.params->get_info(r.plugin, kOrigin, &info) && info.default_value == 9 &&
          (info.flags & CLAP_PARAM_IS_ENUM) != 0);
    CHECK(r.params->get_info(r.plugin, kFill, &info) && info.default_value == 1 &&
          (info.flags & CLAP_PARAM_IS_ENUM) != 0);

    CHECK(r.params->get_info(r.plugin, kMpe, &info) && info.default_value == 0 && info.max_value == 1 &&
          (info.flags & CLAP_PARAM_IS_ENUM) != 0);

    char text[64];
    double v = 0;
    CHECK(r.params->value_to_text(r.plugin, kMpe, 1, text, sizeof(text)) && std::strcmp(text, "On") == 0);
    CHECK(r.params->text_to_value(r.plugin, kMpe, "on", &v) && v == 1);
    CHECK(r.params->get_info(r.plugin, kMpeThru, &info) && info.default_value == 0 && info.max_value == 1 &&
          (info.flags & CLAP_PARAM_IS_ENUM) != 0);
    CHECK(r.params->text_to_value(r.plugin, kMpeThru, "on", &v) && v == 1);
    CHECK(r.params->value_to_text(r.plugin, kOrigin, 9, text, sizeof(text)) && std::strcmp(text, "A") == 0);
    CHECK(r.params->value_to_text(r.plugin, kFill, 0, text, sizeof(text)) && std::strcmp(text, "Floor") == 0);
    CHECK(r.params->value_to_text(r.plugin, kStep0 + 3, 5, text, sizeof(text)) && std::strcmp(text, "5") == 0);
    CHECK(r.params->text_to_value(r.plugin, kOrigin, "c#", &v) && v == 1);
    CHECK(r.params->text_to_value(r.plugin, kOrigin, "4", &v) && v == 4);
    CHECK(r.params->text_to_value(r.plugin, kFill, "Nearest", &v) && v == 1);
    CHECK(r.params->text_to_value(r.plugin, kEdo, "500", &v) && v == 96);   // clamped
    CHECK(!r.params->text_to_value(r.plugin, kOrigin, "H", &v));

    // Changing the origin renames the steps, through a main-thread rescan.
    gCallbacks = 0;
    gRescanFlags = 0;
    Input in;
    in.param(0, kOrigin, 0);
    r.process(in);
    CHECK(gCallbacks == 1);
    r.plugin->on_main_thread(r.plugin);
    CHECK((gRescanFlags & CLAP_PARAM_RESCAN_INFO) != 0);
    CHECK(r.params->get_info(r.plugin, kStep0, &info) && std::strcmp(info.name, "Step C") == 0);
    CHECK(r.params->get_info(r.plugin, kStep0 + 11, &info) && std::strcmp(info.name, "Step B") == 0);
}

void testDefaultPassesThrough() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    in.midi1(0, 0x90, 61, 100);
    in.midi1(1, 0xB0, 7, 64);
    in.midi1(2, 0xF8, 0, 0);
    in.midi1(3, 0x80, 61, 0);
    in.midi2(4, 0x40903C00, 0x8000'0000);
    const auto out = r.process(in);
    CHECK(out.size() == 5);
    if (out.size() == 5) {
        CHECK(isMidi1(out[0], 0, 0x90, 61, 100));
        CHECK(isMidi1(out[1], 1, 0xB0, 7, 64));
        CHECK(out[2].type == CLAP_EVENT_MIDI && out[2].bytes[0] == 0xF8);
        CHECK(isMidi1(out[3], 3, 0x80, 61, 0));
        // The same pitch, now stated: uw-core's transposeNote79 always writes the attribute.
        CHECK(isMidi2(out[4], 4, 0x40903C03, 0x8000'0000u + (60u << 9)));
    }
}

void testMidi2() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.midi2(5, 0x40904800, 0x8000'0000);   // C5
    in.midi2(6, 0x40804800, 0);
    in.midi2(7, 0x40904500, 0x8000'0000);   // A4, the origin: no attribute needed, but one is set
    const auto out = r.process(in);
    CHECK(out.size() == 3);
    if (out.size() == 3) {
        CHECK(isMidi2(out[0], 5, 0x40904803, 0x8000'0000u + kC5Pitch79));
        CHECK(isMidi2(out[1], 6, 0x40804800, 0));
        CHECK(out[2].words[0] == 0x40904503 && (out[2].words[1] & 0xFFFF) == 69u * 512);
    }
}

void testMidi1Promoted() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.midi1(10, 0x90, 72, 127);   // a fraction: out as MIDI 2.0
    in.midi1(11, 0xA0, 72, 127);   // its poly pressure follows, as MIDI 2.0
    in.midi1(12, 0x80, 72, 0);
    in.midi1(13, 0x90, 69, 100);   // the origin, a whole key: stays MIDI 1.0
    const auto out = r.process(in);
    CHECK(out.size() == 4);
    if (out.size() == 4) {
        CHECK(isMidi2(out[0], 10, 0x40904803, 0xFFFF'0000u + kC5Pitch79));
        CHECK(isMidi2(out[1], 11, 0x40A04800, 0xFFFF'FFFFu));
        CHECK(isMidi2(out[2], 12, 0x40804800, 0));
        CHECK(isMidi1(out[3], 13, 0x90, 69, 100));
    }
}

void testMidi1RoundedWithoutMidi2() {
    // C up to step 7 of 19 from A: 69 + 84/19 = 73.42, rounded to 73. No MIDI 2.0 out, because
    // the host takes none.
    Instance r(&kMidi1Host);
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.param(0, kStep0 + 3, 7);
    in.midi1(0, 0x90, 72, 100);
    in.midi1(1, 0x80, 72, 0);
    const auto out = r.process(in);
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        CHECK(isMidi1(out[0], 0, 0x90, 73, 100));
        CHECK(isMidi1(out[1], 1, 0x80, 73, 0));
    }
}

void testMidi1PromotedInWrapper() {
    // Inside clap-wrapper (the AUv2, whose patched output passes MIDI 2.0 whole) the same note is
    // promoted: MIDI 2.0 on key 73 with Pitch 7.9 for 73.42, its Note Off following.
    Instance r(&kWrapperHost);
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.param(0, kStep0 + 3, 7);
    in.midi1(0, 0x90, 72, 100);
    in.midi1(1, 0x80, 72, 0);
    const auto out = r.process(in);
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        const uint32_t pitch = 69 * 512 + (84 * 512 + 9) / 19;   // 73.42 in 1/512 semitone
        CHECK(out[0].type == CLAP_EVENT_MIDI2 && (out[0].words[0] & 0xFFFFFF00u) == 0x40904900u &&
              (out[0].words[1] & 0xFFFF) + 1 >= pitch && (out[0].words[1] & 0xFFFF) <= pitch + 1);
        CHECK(out[1].type == CLAP_EVENT_MIDI2 && (out[1].words[0] & 0xFFFFFF00u) == 0x40804900u);
    }
}

void testHeldNoteAcrossBlocks() {
    Instance r;
    if (!r.ok()) return;
    Input a;
    set19(a);
    a.midi2(0, 0x40904800, 0x8000'0000);
    CHECK(r.process(a).size() == 1);

    Input b;
    b.param(0, kEdo, 12);               // back toward 12-EDO while C5 is held
    for (clap_id d = 0; d < 12; ++d) b.param(0, kStep0 + d, d);
    b.midi2(100, 0x40804800, 0);
    b.midi2(200, 0x40904800, 0x8000'0000);
    const auto out = r.process(b);
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        CHECK(isMidi2(out[0], 100, 0x40804800, 0));
        CHECK(out[1].time == 200 && (out[1].words[1] & 0xFFFF) == 72u * 512);
    }
}

void testClapNotes() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.note(CLAP_EVENT_NOTE_ON, 10, 7, 0, 72);
    in.expression(20, CLAP_NOTE_EXPRESSION_VOLUME, 7, 0, 72, 0.5);
    in.note(CLAP_EVENT_NOTE_OFF, 30, 7, 0, 72);
    const auto out = r.process(in);
    CHECK(out.size() == 4);
    if (out.size() == 4) {
        CHECK(isNote(out[0], CLAP_EVENT_NOTE_ON, 10, 7, 0, 72));
        CHECK(isExpression(out[1], 10, CLAP_NOTE_EXPRESSION_TUNING, 7, 0, 72, (1617 - 3 * 512) / 512.0));
        CHECK(isExpression(out[2], 20, CLAP_NOTE_EXPRESSION_VOLUME, 7, 0, 72, 0.5));
        CHECK(isNote(out[3], CLAP_EVENT_NOTE_OFF, 30, 7, 0, 72));
    }
}

struct Sink {
    std::string bytes;
    static int64_t write(const clap_ostream_t* s, const void* buffer, uint64_t size) {
        static_cast<Sink*>(s->ctx)->bytes.append(static_cast<const char*>(buffer), size_t(size));
        return int64_t(size);
    }
};
struct Source {
    std::string bytes;
    size_t pos = 0;
    static int64_t read(const clap_istream_t* s, void* buffer, uint64_t size) {
        auto* self = static_cast<Source*>(s->ctx);
        const size_t n = std::min<size_t>(size_t(size), self->bytes.size() - self->pos);
        std::memcpy(buffer, self->bytes.data() + self->pos, n);
        self->pos += n;
        return int64_t(n);
    }
};

void testState() {
    Sink sink;
    {
        Instance r;
        if (!r.ok()) return;
        Input in;
        set19(in);
        in.param(0, kOrigin, 0);
        in.param(0, kFill, 0);
        r.process(in);
        const clap_ostream_t os = {&sink, Sink::write};
        CHECK(r.state->save(r.plugin, &os));
    }
    CHECK(sink.bytes == "EDOSpread12 1\nedo 19\norigin 0\nfill 0\nstep1 0\nstep2 2\nstep3 3\nstep4 5\n"
                        "step5 6\nstep6 8\nstep7 10\nstep8 11\nstep9 13\nstep10 14\nstep11 16\nstep12 17\nmpe 0\nmpethru 0\nscale None\n");

    Instance r;
    if (!r.ok()) return;
    gRescans = 0;
    gRescanFlags = 0;
    Source source{sink.bytes};
    const clap_istream_t is = {&source, Source::read};
    CHECK(r.state->load(r.plugin, &is));
    CHECK(gRescans == 1 && (gRescanFlags & CLAP_PARAM_RESCAN_VALUES) != 0 &&
          (gRescanFlags & CLAP_PARAM_RESCAN_INFO) != 0);
    CHECK(r.value(kEdo) == 19 && r.value(kOrigin) == 0 && r.value(kFill) == 0 && r.value(kStep0 + 3) == 5);
    Input in;
    in.midi2(0, 0x40904500, 0x8000'0000);   // A4 from C: step 14 of 19, 60 + 168/19
    const auto out = r.process(in);
    CHECK(out.size() == 1 && (out[0].words[1] & 0xFFFF) == 60u * 512 + (2 * 512 * 12 * 14 + 19) / 38);

    // The Scale menu's choice, kept in the state by name; unknown or missing, it's None.
    auto scaleAfterLoading = [&r](const char* text) {
        Source source{text};
        const clap_istream_t is = {&source, Source::read};
        if (!r.state->load(r.plugin, &is)) return std::string("load failed");
        Sink out;
        const clap_ostream_t os = {&out, Sink::write};
        if (!r.state->save(r.plugin, &os)) return std::string("save failed");
        const size_t at = out.bytes.find("\nscale ");
        return at == std::string::npos ? std::string("none") : out.bytes.substr(at + 1, out.bytes.find('\n', at + 1) - at - 1);
    };
    CHECK(scaleAfterLoading("EDOSpread12 1\nedo 12\nscale Lydian dominant\n") == "scale Lydian dominant");
    CHECK(scaleAfterLoading("EDOSpread12 1\nscale Diminished (from the 2nd)\n") == "scale Diminished (from the 2nd)");
    CHECK(scaleAfterLoading("EDOSpread12 1\nscale Lydian\n") == "scale Lydian");   // not Lydian #2 or the rest
    CHECK(scaleAfterLoading("EDOSpread12 1\nscale Hungarian\n") == "scale None");
    CHECK(scaleAfterLoading("EDOSpread12 1\nedo 12\n") == "scale None");

    Source bad{"Retune 1\n"};
    const clap_istream_t badStream = {&bad, Source::read};
    CHECK(!r.state->load(r.plugin, &badStream));
}

// --- MPE output ------------------------------------------------------------------------------

// What an MPE synth makes of MIDI 1.0: bend ranges from RPN 0 and 6, and the notes sounding.
struct Receiver {
    struct Note { int channel, key, velocity; };
    double range[16], bend[16] = {};
    int rpnMsb[16], rpnLsb[16], members = -1, setups = 0, pressure[16] = {}, timbre[16] = {};
    std::vector<Note> notes;
    std::vector<Output::Event> master;   // what channel 1 got, but for RPNs
    bool clean = true;                   // MIDI 1.0 only, no Note Off without its note

    Receiver() {
        for (int c = 0; c < 16; ++c) range[c] = 2, rpnMsb[c] = rpnLsb[c] = 127;
    }
    void take(const std::vector<Output::Event>& events) {
        for (const auto& e : events) {
            if (e.type == CLAP_EVENT_PARAM_VALUE) continue;
            if (e.type != CLAP_EVENT_MIDI) { clean = false; continue; }
            const int s = e.bytes[0] >> 4, c = e.bytes[0] & 15, d1 = e.bytes[1], d2 = e.bytes[2];
            if (s == 0x9 && d2 > 0) notes.push_back({c, d1, d2});
            else if (s == 0x8 || s == 0x9) {
                bool found = false;
                for (size_t i = 0; i < notes.size(); ++i)
                    if (notes[i].channel == c && notes[i].key == d1) {
                        notes.erase(notes.begin() + long(i));
                        found = true;
                        break;
                    }
                clean = clean && found;
            } else if (s == 0xE) bend[c] = ((d2 << 7 | d1) - 8192) / 8192.0;
            else if (s == 0xD) pressure[c] = d1;
            else if (s == 0xB && d1 == 74) timbre[c] = d2;
            if (s == 0xB && d1 == 101) rpnMsb[c] = d2;
            else if (s == 0xB && d1 == 100) rpnLsb[c] = d2;
            else if (s == 0xB && d1 == 6 && rpnMsb[c] == 0 && rpnLsb[c] == 0) range[c] = d2;
            else if (s == 0xB && d1 == 6 && rpnMsb[c] == 0 && rpnLsb[c] == 6) {
                members = d2;
                if (d2 > 0) ++setups;
                for (int k = 0; k < 16; ++k) range[k] = k == 0 || d2 == 0 ? 2 : 48;
            } else if (c == 0 && !(s == 0xB && d1 == 38)) master.push_back(e);
        }
    }
    double pitch(size_t i) const {
        const Note& n = notes[i];
        return n.key + bend[n.channel] * range[n.channel];
    }
    bool hears(size_t i, double wanted) const { return i < notes.size() && std::fabs(pitch(i) - wanted) < 0.0035; }
};

void setMpe19(Input& in) {
    set19(in);
    in.param(0, kMpe, 1);
}
constexpr double kC5 = 69 + 60.0 / 19;   // C5's step

void testMpeFromEveryDialect() {
    Instance r(&kMidi1Host);
    if (!r.ok()) return;
    Receiver synth;
    Input in;
    setMpe19(in);
    in.midi1(1, 0x90, 72, 100);
    in.midi2(2, 0x40904500, 0x8000'0000);                              // A4, the origin
    in.midi2(3, 0x40904903, 0x8000'0000u + (73u * 512 + 128));         // C#5 and a quarter semitone
    in.note(CLAP_EVENT_NOTE_ON, 4, 7, 0, 74);                          // D5
    synth.take(r.process(in));
    CHECK(synth.clean && synth.notes.size() == 4 && synth.members == 15);
    CHECK(synth.hears(0, kC5) && synth.hears(1, 69));
    CHECK(synth.hears(2, 69 + 12 * 6 / 19.0 + 0.25) && synth.hears(3, 69 + 12 * 8 / 19.0));
    CHECK(synth.notes.size() == 4 && synth.notes[0].velocity == 100);
    for (size_t i = 0; i < synth.notes.size(); ++i) {
        CHECK(synth.notes[i].channel >= 1);
        for (size_t j = 0; j < i; ++j) CHECK(synth.notes[i].channel != synth.notes[j].channel);
    }
    Input off;
    off.midi1(0, 0x80, 72, 0);
    off.midi2(1, 0x40804500, 0);
    off.midi1(2, 0x90, 73, 0);   // a Note On of velocity 0
    off.note(CLAP_EVENT_NOTE_OFF, 3, 7, -1, -1);
    synth.take(r.process(off));
    CHECK(synth.clean && synth.notes.empty());
}

void testMpeKeyboardMessages() {
    Instance r;
    if (!r.ok()) return;
    Receiver synth;
    Input in;
    setMpe19(in);
    in.midi1(1, 0x92, 72, 100);      // played on channel 3
    synth.take(r.process(in));
    synth.master.clear();
    Input more;
    more.midi1(0, 0xE2, 0, 96);      // its wheel, pedal and pressure go to the master channel
    more.midi1(1, 0xB2, 64, 127);
    more.midi1(2, 0xD2, 50, 0);
    more.midi1(3, 0xC2, 5, 0);
    more.midi1(4, 0xF8, 0, 0);       // clock passes
    const auto out = r.process(more);
    CHECK(out.size() == 5);
    if (out.size() == 5) {
        CHECK(isMidi1(out[0], 0, 0xE0, 0, 96) && isMidi1(out[1], 1, 0xB0, 64, 127));
        CHECK(isMidi1(out[2], 2, 0xD0, 50, 0) && isMidi1(out[3], 3, 0xC0, 5, 0));
        CHECK(out[4].bytes[0] == 0xF8);
    }
    // The keyboard's bend range is the master channel's; another zone's setup is dropped.
    Input rpn;
    rpn.midi1(0, 0xB2, 101, 0); rpn.midi1(0, 0xB2, 100, 0); rpn.midi1(0, 0xB2, 6, 12);
    rpn.midi1(1, 0xB0, 101, 0); rpn.midi1(1, 0xB0, 100, 6); rpn.midi1(1, 0xB0, 6, 5);
    synth.take(r.process(rpn));
    CHECK(synth.range[0] == 12 && synth.range[3] == 48 && synth.members == 15);
    CHECK(synth.hears(0, kC5));
    // MIDI 2.0's wheel and controllers arrive as MIDI 1.0.
    Input two;
    two.midi2(0, 0x40E20000, 0xC000'0000);
    two.midi2(1, 0x40B20B00, 0xFFFF'FFFF);
    const auto out2 = r.process(two);
    CHECK(out2.size() == 2 && isMidi1(out2[0], 0, 0xE0, 0, 96) && isMidi1(out2[1], 1, 0xB0, 11, 127));
    // All Notes Off ends the note itself, then goes on.
    Input end;
    end.midi1(0, 0xB2, 123, 0);
    synth.take(r.process(end));
    CHECK(synth.clean && synth.notes.empty() && synth.master.back().bytes[1] == 123);
}

// An RPN's selection and data entry, as MIDI 1.0.
void rpn(Input& in, uint8_t channel, uint8_t lsb, uint8_t value) {
    in.midi1(0, uint8_t(0xB0 | channel), 101, 0);
    in.midi1(0, uint8_t(0xB0 | channel), 100, lsb);
    in.midi1(0, uint8_t(0xB0 | channel), 6, value);
}

// A sender with its own MPE on (KeyboardEDO) gives its member channels ±48. That isn't its wheel's
// range, which is the master channel's.
void testMpeFromAnMpeSender() {
    Instance r;
    if (!r.ok()) return;
    Receiver synth;
    Input in;
    setMpe19(in);
    rpn(in, 0, 6, 15);                                                // a lower zone of 15 members
    rpn(in, 0, 0, 2);
    for (uint8_t c = 1; c < 16; ++c) rpn(in, c, 0, 48);
    in.midi1(1, 0x91, 72, 100);
    synth.take(r.process(in));
    CHECK(synth.range[0] == 2 && synth.range[1] == 48 && synth.members == 15);
    Input wheel;
    wheel.midi1(0, 0xE0, 0, 96);                                      // half up
    synth.take(r.process(wheel));
    CHECK(synth.bend[0] * synth.range[0] == 1.0 && synth.hears(0, kC5));
    // A member channel's fine and stepped data entry are no more the wheel's than its coarse one.
    Input fine;
    for (uint8_t number : {38, 96, 97}) fine.midi1(0, 0xB1, number, 50);
    CHECK(r.process(fine).empty());
    // The wheel's own range still counts, and other parameters still pass.
    Input own;
    rpn(own, 0, 0, 7);
    rpn(own, 1, 1, 64);
    const auto out = r.process(own);
    synth.take(out);
    CHECK(synth.range[0] == 7 && out.size() == 6);
    // The zone taken down (its MPE switched off): any channel's range is the keyboard's again.
    Input down;
    rpn(down, 0, 6, 0);
    rpn(down, 1, 0, 12);
    synth.take(r.process(down));
    CHECK(synth.range[0] == 12 && synth.members == 15);
    // An upper zone's master is channel 16, its members below it.
    Input upper;
    rpn(upper, 15, 6, 3);
    rpn(upper, 14, 0, 48);
    rpn(upper, 12, 0, 48);
    synth.take(r.process(upper));
    CHECK(synth.range[0] == 12);
    Input outside;
    rpn(outside, 11, 0, 5);
    synth.take(r.process(outside));
    CHECK(synth.range[0] == 5);
}

void testMpeExpression() {
    Instance r;
    if (!r.ok()) return;
    Receiver synth;
    Input in;
    setMpe19(in);
    in.midi1(1, 0x90, 72, 100);
    in.midi2(2, 0x40904500, 0x8000'0000);
    in.note(CLAP_EVENT_NOTE_ON, 3, 7, 0, 60);
    in.midi1(4, 0xA0, 72, 90);                                    // the first note's pressure
    in.midi2(5, 0x40604500, 0xC000'0000);                         // the second's bend: half of ±2, up
    in.midi2(6, 0x40004500 + 74, 0xFFFF'FFFF);                    // and timbre
    in.expression(7, CLAP_NOTE_EXPRESSION_TUNING, 7, 0, 60, -0.5);
    in.expression(8, CLAP_NOTE_EXPRESSION_PRESSURE, 7, -1, -1, 1.0);
    in.expression(9, CLAP_NOTE_EXPRESSION_VOLUME, 7, 0, 60, 1.0);   // no place in MPE
    synth.take(r.process(in));
    CHECK(synth.clean && synth.notes.size() == 3);
    if (synth.notes.size() != 3) return;
    const int a = synth.notes[0].channel, b = synth.notes[1].channel, c = synth.notes[2].channel;
    CHECK(synth.hears(0, kC5) && synth.hears(1, 70) && synth.hears(2, 57 + 60 / 19.0 - 0.5));
    CHECK(synth.pressure[a] == 90 && synth.pressure[b] == 0 && synth.pressure[c] == 127);
    CHECK(synth.timbre[a] == 0 && synth.timbre[b] == 127);
    // Pitch 7.25: an absolute pitch, which moves with its key (C5 told to sound at C#5).
    Input glide;
    glide.midi2(0, 0x40004800 + 3, 73u << 25);
    synth.take(r.process(glide));
    CHECK(synth.hears(0, kC5 + 1));
}

// One block's audio at the tests' 512 frames and 48 kHz is 10.7 ms.
void silence(Instance& r, int blocks) {
    Input none;
    for (int i = 0; i < blocks; ++i) CHECK(r.process(none).empty());
}

void testMpeSetup() {
    Instance r;
    if (!r.ok()) return;
    Receiver synth;
    auto play = [&](uint8_t key, bool on) {
        Input in;
        in.midi1(0, on ? 0x90 : 0x80, key, 100);
        synth.take(r.process(in));
    };
    Input on;
    setMpe19(on);
    synth.take(r.process(on));
    CHECK(synth.setups == 0);
    play(72, true);
    CHECK(synth.setups == 1);
    play(72, false);
    play(72, true);                 // at once: not again
    CHECK(synth.setups == 1);
    silence(r, 100);
    play(74, true);                 // a second on, but a note is held
    CHECK(synth.setups == 1);
    play(72, false);
    play(74, false);
    synth = Receiver{};             // a new synth, which knows nothing of the zone
    play(72, true);
    CHECK(synth.setups == 1 && synth.hears(0, kC5));
    play(72, false);
    silence(r, 100);
    Input pedal;
    pedal.midi1(0, 0xB0, 64, 127);
    synth.take(r.process(pedal));
    play(72, true);                 // the pedal may be holding notes
    CHECK(synth.setups == 1);
    play(72, false);
    r.plugin->reset(r.plugin);
    play(72, true);
    CHECK(synth.setups == 2);
}

void testMpePolyphony() {
    Instance r;
    if (!r.ok()) return;
    Receiver synth;
    Input in;
    setMpe19(in);
    for (uint8_t k = 0; k < 16; ++k) in.midi1(k, 0x90, uint8_t(60 + k), 100);
    synth.take(r.process(in));
    CHECK(synth.clean && synth.notes.size() == 15 && synth.hears(0, 57 + 12 * 6 / 19.0));   // C4's is gone
    Input off;
    for (uint8_t k = 0; k < 16; ++k) off.midi1(k, 0x80, uint8_t(60 + k), 0);
    synth.take(r.process(off));
    CHECK(synth.clean && synth.notes.empty());

    // 5-EDO: keys sharing a step both sound. The same key struck again ends its first note.
    Input five;
    five.param(0, kEdo, 5);
    for (clap_id d = 0; d < 12; ++d) five.param(0, kStep0 + d, 0);
    five.midi1(1, 0x90, 69, 100);
    five.midi1(2, 0x90, 70, 100);
    five.midi1(3, 0x90, 70, 100);
    synth.take(r.process(five));
    CHECK(synth.clean && synth.notes.size() == 2 && synth.hears(0, 69) && synth.hears(1, 69));
}

void testMpeSwitchedWithKeysHeld() {
    for (bool clapNotes : {false, true}) {
        Instance r(&kMidi1Host);
        if (!r.ok()) return;
        auto play = [&](Input& in, uint32_t t, int16_t key, bool on) {
            if (clapNotes) in.note(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF, t, key, 0, key);
            else in.midi1(t, on ? 0x90 : 0x80, uint8_t(key), 100);
        };
        Input in;
        set19(in);
        play(in, 1, 72, true);                        // without MPE: rounded, on channel 1
        const auto first = r.process(in);
        CHECK(!first.empty() && (clapNotes ? isNote(first[0], CLAP_EVENT_NOTE_ON, 1, 72, 0, 72)
                                           : isMidi1(first[0], 1, 0x90, 72, 100)));
        Input on;
        on.param(0, kMpe, 1);
        play(on, 1, 74, true);
        play(on, 2, 72, false);                       // ends as it began
        const auto second = r.process(on);
        CHECK(!second.empty() && (clapNotes ? isNote(second.back(), CLAP_EVENT_NOTE_OFF, 2, 72, 0, 72)
                                            : isMidi1(second.back(), 2, 0x80, 72, 100)));
        Receiver synth;
        synth.take({second.begin(), second.end() - 1});
        CHECK(synth.clean && synth.hears(0, 69 + 12 * 8 / 19.0));

        Input off;
        off.param(0, kMpe, 0);
        synth.take(r.process(off));
        CHECK(synth.notes.size() == 1 && synth.members == 15);   // held: the zone stays
        Input release;
        play(release, 0, 74, false);
        synth.take(r.process(release));
        CHECK(synth.clean && synth.notes.empty());
        Input none;
        synth.take(r.process(none));                  // then it's taken down, once
        CHECK(synth.members == 0 && synth.range[5] == 2 && synth.bend[5] == 0);
        CHECK(synth.bend[1] == 0);
        CHECK(r.process(none).empty());
    }
}

struct Buffer {
    std::string bytes;
    size_t pos = 0;
    static int64_t write(const clap_ostream_t* s, const void* data, uint64_t size) {
        static_cast<Buffer*>(s->ctx)->bytes.append(static_cast<const char*>(data), size);
        return int64_t(size);
    }
    static int64_t read(const clap_istream_t* s, void* data, uint64_t size) {
        auto* self = static_cast<Buffer*>(s->ctx);
        const size_t n = std::min<size_t>(size, self->bytes.size() - self->pos);
        std::memcpy(data, self->bytes.data() + self->pos, n);
        self->pos += n;
        return int64_t(n);
    }
};

void testMpeState() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    in.param(0, kMpe, 1);
    r.process(in);
    Buffer saved;
    const clap_ostream_t out = {&saved, Buffer::write};
    CHECK(r.state->save(r.plugin, &out) && saved.bytes.find("\nmpe 1\n") != std::string::npos);
    Instance other;
    const clap_istream_t back = {&saved, Buffer::read};
    CHECK(other.state->load(other.plugin, &back) && other.value(kMpe) == 1);
    Buffer old;   // saved before there was MPE output: off
    old.bytes = "EDOSpread12 1\nedo 19\n";
    const clap_istream_t before = {&old, Buffer::read};
    CHECK(other.state->load(other.plugin, &before) && other.value(kMpe) == 0 && other.value(kEdo) == 19);
}

// --- MPE pass-through ------------------------------------------------------------------------

// MPE in, as KeyboardEDO's, comes out event for event, with MPE output on or off. What's played on
// channel 1 is still spread.
void testThruPassesMpe() {
    for (bool output : {false, true}) {
        Instance r(&kMidi1Host);
        if (!r.ok()) return;
        Input set;
        set19(set);
        set.param(0, kMpe, output);
        set.param(0, kMpeThru, 1);
        r.process(set);
        Input in;
        rpn(in, 0, 6, 15);
        rpn(in, 0, 0, 2);
        for (uint8_t c = 1; c < 16; ++c) rpn(in, c, 0, 48);
        in.midi1(1, 0xE1, 11, 65);       // a note's bend, before it
        in.midi1(1, 0x91, 72, 100);
        in.midi1(2, 0xE2, 3, 60);
        in.midi1(2, 0x92, 72, 90);       // the same key on another channel
        in.midi1(3, 0xD1, 50, 0);
        in.midi1(4, 0xB2, 74, 33);
        in.midi1(5, 0xE0, 0, 96);        // the master's wheel and pedal
        in.midi1(6, 0xB0, 64, 127);
        in.midi1(7, 0x81, 72, 40);
        in.midi1(8, 0x92, 72, 0);        // a Note On of velocity 0 stays one
        const auto out = r.process(in);
        CHECK(out.size() == in.storage.size());
        if (out.size() != in.storage.size()) continue;
        for (size_t i = 0; i < out.size(); ++i) {
            const auto* sent = reinterpret_cast<const clap_event_midi_t*>(in.storage[i].data());
            CHECK(out[i].type == CLAP_EVENT_MIDI && out[i].time == sent->header.time &&
                  std::memcmp(out[i].bytes, sent->data, 3) == 0);
        }
        Input keyboard;
        keyboard.midi1(0, 0x90, 74, 100);   // D5: step 8 of 19, 74.05, so 74 without MPE output
        keyboard.midi1(1, 0x90, 80, 100);   // G#5: step 17, 79.74, so 80
        const auto spread = r.process(keyboard);
        CHECK(!spread.empty());
        if (!output) CHECK(spread.size() == 2 && isMidi1(spread[0], 0, 0x90, 74, 100));
        else {
            Receiver synth;
            synth.take(spread);
            CHECK(synth.hears(0, 69 + 12 * 8 / 19.0));
        }
    }
}

// The same in MIDI 2.0, as a host that converts MPE sends it.
void testThruMidi2() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.param(0, kMpeThru, 1);
    in.midi2(1, 0x40200006, 5u << 25);         // a lower zone of 5 members: channels 2-6
    in.midi2(2, 0x40E30000, 0x9000'0000);
    in.midi2(2, 0x40934800, 0x8000'0000);      // channel 4
    in.midi2(3, 0x40964800, 0x8000'0000);      // channel 7: outside the zone, so spread
    in.midi2(4, 0x40834800, 0);
    const auto out = r.process(in);
    CHECK(out.size() == 5);
    if (out.size() != 5) return;
    CHECK(out[1].words[0] == 0x40E30000 && out[1].words[1] == 0x9000'0000);
    CHECK(out[2].words[0] == 0x40934800 && out[2].words[1] == 0x8000'0000);
    CHECK((out[3].words[1] & 0xFFFF) == kC5Pitch79);
    CHECK(out[4].words[0] == 0x40834800);
}

// Off, or with the sender's zone taken down, nothing is passed over.
void testThruOffAndNoZone() {
    Instance r;
    if (!r.ok()) return;
    Input in;
    set19(in);
    in.midi1(1, 0x91, 72, 100);
    auto out = r.process(in);
    CHECK(out.size() == 1 && out[0].type == CLAP_EVENT_MIDI2 && (out[0].words[1] & 0xFFFF) == kC5Pitch79);
    Input down;
    down.midi1(0, 0x81, 72, 0);
    down.param(0, kMpeThru, 1);
    rpn(down, 0, 6, 0);
    r.process(down);
    Input again;
    again.midi1(0, 0x91, 72, 100);
    out = r.process(again);
    CHECK(out.size() == 1 && out[0].type == CLAP_EVENT_MIDI2);
}

// Switched with keys held, each note ends the way it began, and a key struck again ends the first.
void testThruSwitchedWithKeysHeld() {
    for (bool output : {false, true})
        for (bool restrike : {false, true}) {
            Instance r(&kMidi1Host);
            if (!r.ok()) return;
            Receiver synth;
            Input in;
            set19(in);
            in.param(0, kMpe, output);
            in.param(0, kMpeThru, 1);
            in.midi1(1, 0x91, 72, 100);
            synth.take(r.process(in));
            CHECK(synth.notes.size() == 1);
            Input off;
            off.param(0, kMpeThru, 0);
            if (restrike) off.midi1(1, 0x91, 72, 100);
            synth.take(r.process(off));
            CHECK(synth.notes.size() == 1);
            Input on;
            if (!restrike) on.midi1(0, 0x81, 72, 0);
            on.param(1, kMpeThru, 1);
            if (restrike) on.midi1(2, 0x91, 72, 100), on.midi1(3, 0x81, 72, 0);
            synth.take(r.process(on));
            CHECK(synth.clean && synth.notes.empty());
            // All Notes Off ends a passed note too: its key can start afresh.
            Input all;
            all.midi1(0, 0x91, 60, 100);
            all.midi1(1, 0xB1, 123, 0);
            all.param(2, kMpeThru, 0);
            const auto ended = r.process(all);
            CHECK(ended.size() == 2 && isMidi1(ended[1], 1, 0xB1, 123, 0));
        }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: edospread12-clap-tests /path/to/EDOSpread12.clap\n");
        return 2;
    }
    if (!openLibrary(argv[1])) {
        std::fprintf(stderr, "can't load %s\n", argv[1]);
        return 1;
    }
    testDescriptor();
    testNotePorts();
    testParams();
    testDefaultPassesThrough();
    testMidi2();
    testMidi1Promoted();
    testMidi1RoundedWithoutMidi2();
    testMidi1PromotedInWrapper();
    testHeldNoteAcrossBlocks();
    testClapNotes();
    testMpeFromEveryDialect();
    testMpeKeyboardMessages();
    testMpeFromAnMpeSender();
    testMpeExpression();
    testMpeSetup();
    testMpePolyphony();
    testMpeSwitchedWithKeysHeld();
    testMpeState();
    testThruPassesMpe();
    testThruMidi2();
    testThruOffAndNoZone();
    testThruSwitchedWithKeysHeld();
    testState();
    gEntry->deinit();
    if (failures != 0) {
        std::fprintf(stderr, "EDOSpread12 CLAP: %d check(s) failed\n", failures);
        return 1;
    }
    return 0;
}
