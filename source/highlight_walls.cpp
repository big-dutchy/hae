// Highlight Aware Enemies by BigDutchy: the plugin half. Lets the entity mask that enemy_highlight.luau puts on people show through walls (build 1.0.2.1).
// The game's tagging function takes four mask channels and a through-wall strength. The script native fills one channel
// and always passes strength 0; this passes the channels and strength the script asks for, only while
// enemy_highlight.luau is making the call. It can also turn on the switch focus mode uses, and leave out layers of focus
// mode's screen effect (the tint) while our highlight is playing it.
// No game files or saved data are changed.
#include <vise.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <intrin.h>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr char kVersion[] = "1.1.0"; // the same as VERSION in enemy_highlight.luau; release.ps1 checks
constexpr uint64_t kTagger = 0x32A77F0;
constexpr uint8_t kTaggerStart[] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83,
                                    0xEC, 0x38, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20};
// Turns the focus mask on or off for one user; it stays on while any user bit is set. Ours is one the game was not seen using.
constexpr uint64_t kSwitch = 0x32A8860;
constexpr uint8_t kSwitchStart[] = {0x84, 0xC9, 0x74, 0x0A, 0x08, 0x15};
constexpr uint8_t kSwitchUser = 0x80;
// Draws one playing screen effect, layer by layer, every frame. It skips layers flagged in the byte list at effect +0xC0.
constexpr uint64_t kEffect = 0x495DE0;
constexpr uint8_t kEffectStart[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
                                    0x55, 0x53, 0x48, 0x81, 0xEC, 0x08, 0x01, 0x00, 0x00};
// Paints one overlay layer of an effect: (layer settings, strength, two colour tables).
constexpr uint64_t kOverlay = 0x58A8770;
constexpr uint8_t kOverlayStart[] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x68};
constexpr size_t kOverlaySize = 0x38;
// Hands the renderer five settings for the blur over the picture of hidden people: two blur amounts, a gain (it did
// nothing in the game's own setup) and two more. Only the renderer calls it.
constexpr uint64_t kSoften = 0x28EBD50;
constexpr uint8_t kSoftenStart[] = {0xC5, 0xFA, 0x10, 0x05, 0x08, 0x87, 0x2A, 0x05, 0x48, 0x8B, 0x44, 0x24, 0x28};
constexpr size_t kSkipList = 0xC0;
constexpr uint32_t kFocusEffect = 0x0CCBB65B;
constexpr uint32_t kFocusLayers = 13;
constexpr uint64_t kSwitchUsers = 0x8528167; // bit 1 = focus mode itself
constexpr uint64_t kNativeReturn = 0x3C38C80; // where _ADD_ENTITY_TO_ENTITY_MASK_WITH_INTENSITY carries on afterwards

// entity, mask channels, through-wall strength, also attached items, also what it is attached to (only if the same kind),
// optional filter. Focus mode marks people with 0, 0, 1; the script native with 1, 1, 1.
using Tagger = void(void*, const float*, float, uint8_t, uint8_t, uint8_t, void*);

using Effect = void(uint8_t*, uint32_t, float, uint8_t);
using Soften = void(float*, float*, float*, float*, float*);
using Overlay = void(const uint8_t*, float, const void*, const void*);

const vise_host_api_v1* g_host = nullptr;
Effect* g_effect = nullptr;
Overlay* g_overlay = nullptr;
Soften* g_soften = nullptr;
vise_handle_t g_soften_hook{};
std::atomic<float> g_blur{1.f}; // times the game's own blur
vise_handle_t g_overlay_hook{};
std::atomic<uint32_t> g_colours[7]{};   // one per overlay: alpha, blue, green, red; 0 = the effect's own paint
std::atomic<const uint8_t*> g_paint{nullptr}; // the effect's overlays, only while we draw it
vise_handle_t g_effect_hook{}, g_layers_event{};
const volatile uint8_t* g_users = nullptr;
std::atomic<uint32_t> g_layers{0}; // layers to keep, one bit each; 0 = leave the effect alone
double g_release = 0.0;            // seconds until the effect is left alone again, after ours has faded out
Tagger* g_original = nullptr;
vise_handle_t g_hook{}, g_tick{}, g_event{}, g_switch_event{};
uint64_t g_native_return = 0;
using Switch = void(uint8_t, uint8_t);
Switch* g_switch = nullptr;
bool g_switched = false; // script thread only
std::atomic<bool> g_armed{false};
// Written and read on the script thread, around one native call.
float g_mask[4] = {};
float g_strength = 0.f, g_fade = 0.f;
bool g_items = false; // also mark what the person carries
std::atomic<uint32_t> g_raised{0};
uint32_t g_reported = 0;
double g_wait = 0.0;
int g_focus = -1; // last told to the script; -1 = nothing yet

// The game marks doors and other usable objects itself, and a marked object in front of somebody cuts them out of our picture. So while
// ours is shown, objects lose their mark; each gets back exactly what the game last asked for.
constexpr uint64_t kPools = 0xABBE7C0;        // one entity pool per kind: +0 entities, +8 size of one, +0xC how many, +0x28 a use count each
constexpr uint8_t kPerson = 3;
constexpr uint8_t kObjectKinds[] = {1, 2, 4, 10};
constexpr uint32_t kSweepPerTick = 2000;      // entities looked at per tick; there are some 55,000
struct Kept {
    uint32_t use;
    float mask[6], strength;
    uint8_t attached, a, b;
    void* filter;
};
std::mutex g_kept_lock;
std::unordered_map<uint8_t*, Kept> g_kept;
std::atomic<bool> g_clearing{false};
uint64_t g_base = 0;
uint32_t g_sweep_kind = 0, g_sweep_at = 0;

// People the script has marked. Their mark is ours alone: the game's own changes to it are dropped (it wipes the mark of anybody
// knocked out), except in focus mode. A mark that gets weaker does so over the seconds the script asks for; a stronger one is instant.
struct Held {
    uint32_t use;
    float now[4], target[4], step[4]; // step = change per second, 0 = there
    float strength;
    bool items;
};
std::mutex g_held_lock; // changed on the script thread only
std::unordered_map<uint8_t*, Held> g_held;

template <class T> T at(const uint8_t* p, size_t offset) {
    T value;
    std::memcpy(&value, p + offset, sizeof value);
    return value;
}

const uint8_t* pool_of(uint8_t kind) { return *reinterpret_cast<const uint8_t* const*>(g_base + kPools + 8 * kind); }

// Changes when the entity's place is given to another one. Only the bits the game itself puts in its references to entities.
uint32_t use_of(const uint8_t* entity) {
    const uint8_t* pool = pool_of(entity[0x30]);
    const auto index = static_cast<uint64_t>(entity - at<const uint8_t*>(pool, 0)) / at<uint32_t>(pool, 8);
    return at<const uint32_t*>(pool, 0x28)[index] & 0x07FE0000;
}

// What the renderer reads the mark from, or null.
const uint8_t* draw_data(const uint8_t* entity) {
    const uint8_t* holder = at<const uint8_t*>(entity, 0x28);
    if (!holder) return nullptr;
    const uint32_t count = at<uint32_t>(holder, 0x1C);
    const auto* items = at<const uint8_t* const*>(holder, 0x20);
    for (uint32_t i = 0; items && i < count && i < 32; ++i)
        if (items[i] && at<uint32_t>(items[i], 0x10) == 9) return items[i];
    return nullptr;
}

void unmark(uint8_t* entity, uint8_t attached, uint8_t a, uint8_t b, void* filter) {
    alignas(16) const float none[8] = {};
    g_original(entity, none, 0.f, attached, a, b, filter);
}

// Script thread. Takes marks that were there before ours was shown.
void sweep_objects() {
    uint32_t left = kSweepPerTick;
    while (left) {
        const uint8_t kind = kObjectKinds[g_sweep_kind];
        const uint8_t* pool = pool_of(kind);
        const uint32_t count = pool ? at<uint32_t>(pool, 0xC) : 0;
        if (g_sweep_at >= count) {
            g_sweep_at = 0;
            g_sweep_kind = (g_sweep_kind + 1) % sizeof kObjectKinds;
            if (!g_sweep_kind) return;
            continue;
        }
        --left;
        auto* entity = const_cast<uint8_t*>(at<const uint8_t*>(pool, 0)) + uint64_t{g_sweep_at++} * at<uint32_t>(pool, 8);
        if (entity[0x30] != kind || !(entity[0x99] & 8)) continue; // 8 = marked
        const uint8_t* data = draw_data(entity);
        if (!data || !at<uint32_t>(data, 0x30)) continue;
        Kept kept{use_of(entity), {}, data[0x26] / 255.f, 0, 0, 1, nullptr};
        for (int i = 0; i < 4; ++i) kept.mask[i] = data[0x30 + i] / 255.f;
        {
            const std::lock_guard lock(g_kept_lock);
            g_kept.insert_or_assign(entity, kept);
        }
        unmark(entity, 0, 0, 1, nullptr);
    }
}

// Script thread.
void give_marks_back() {
    g_clearing = false;
    std::unordered_map<uint8_t*, Kept> kept;
    {
        const std::lock_guard lock(g_kept_lock);
        kept.swap(g_kept);
    }
    for (const auto& [entity, k] : kept) {
        if (use_of(entity) != k.use || !draw_data(entity)) continue; // gone meanwhile
        alignas(16) float mask[8] = {};
        std::memcpy(mask, k.mask, sizeof k.mask);
        g_original(entity, mask, k.strength, k.attached, k.a, k.b, k.filter);
    }
    g_sweep_kind = g_sweep_at = 0;
}

void show(uint8_t* entity, const Held& h) {
    alignas(16) const float mask[8] = {h.now[0], h.now[1], h.now[2], h.now[3]}; // two more channels stay 0
    if (h.items) g_original(entity, mask, h.strength, 1, 1, 1, nullptr);
    else g_original(entity, mask, h.strength, 0, 0, 1, nullptr);
}

bool empty(const float* mask) { return mask[0] == 0.f && mask[1] == 0.f && mask[2] == 0.f && mask[3] == 0.f; }

// Script thread. Gives somebody the mark the script asked for; an empty one takes it away.
void hold(uint8_t* entity) {
    Held h{};
    {
        const std::lock_guard lock(g_held_lock);
        const auto old = g_held.find(entity);
        if (old != g_held.end() && old->second.use == use_of(entity)) h = old->second;
    }
    h.use = use_of(entity);
    bool weaker = g_fade > 0.f;
    for (int i = 0; i < 4; ++i) weaker = weaker && g_mask[i] <= h.now[i];
    const bool gone = empty(g_mask);
    for (int i = 0; i < 4; ++i) {
        h.target[i] = g_mask[i];
        h.step[i] = weaker ? (h.now[i] - g_mask[i]) / g_fade : 0.f;
        if (!weaker) h.now[i] = g_mask[i];
    }
    if (!gone || empty(h.now)) h.strength = gone ? 0.f : g_strength; // somebody fading out keeps theirs
    h.items = g_items;
    {
        const std::lock_guard lock(g_held_lock);
        if (empty(h.now)) g_held.erase(entity);
        else g_held.insert_or_assign(entity, h);
    }
    show(entity, h);
}

// Script thread, every tick: moves the fades on, and puts back a mark that was changed or could not be set earlier.
void tend_people(float dt) {
    std::vector<std::pair<uint8_t*, Held>> write;
    {
        const std::lock_guard lock(g_held_lock);
        for (auto it = g_held.begin(); it != g_held.end();) {
            auto& [entity, h] = *it;
            if (use_of(entity) != h.use) { // the person is gone
                it = g_held.erase(it);
                continue;
            }
            bool changed = false;
            for (int i = 0; i < 4; ++i) {
                if (h.step[i] == 0.f) continue;
                h.now[i] -= h.step[i] * dt;
                if (h.now[i] <= h.target[i]) h.now[i] = h.target[i], h.step[i] = 0.f;
                changed = true;
            }
            const uint8_t* data = draw_data(entity);
            if (data && !changed) {
                for (int i = 0; i < 4; ++i) changed = changed || std::abs(data[0x30 + i] - static_cast<int>(h.now[i] * 255.f)) > 1;
                changed = changed || std::abs(data[0x26] - static_cast<int>(h.strength * 255.f)) > 1;
            }
            const bool done = empty(h.now);
            if (done) h.strength = 0.f;
            if (changed || done) write.emplace_back(entity, h);
            it = done ? g_held.erase(it) : std::next(it);
        }
    }
    for (const auto& [entity, h] : write) show(entity, h);
}

// Script thread. Lets go of everybody; focus mode takes the marks over, otherwise they are taken off.
void release_people(bool wipe) {
    std::unordered_map<uint8_t*, Held> held;
    {
        const std::lock_guard lock(g_held_lock);
        held.swap(g_held);
    }
    if (!wipe) return;
    for (const auto& [entity, h] : held)
        if (use_of(entity) == h.use) show(entity, Held{h.use, {}, {}, {}, 0.f, h.items});
}

vise_str_view_t view(const char* text) { return vise_str_view_t{text, std::strlen(text)}; }

void log_line(const char* text) {
    char line[160];
    std::snprintf(line, sizeof line, "[highlight-walls] %s", text);
    g_host->log(g_host->ctx, VISE_LOG_INFO, view(line));
}

// Runs on game threads, outside VISE's fault guard: only atomics, the two lists of marks and the original here.
void on_tag(void* entity, const float* mask, float strength, uint8_t attached, uint8_t a, uint8_t b, void* filter) {
    if (g_armed.load(std::memory_order_relaxed) &&
        reinterpret_cast<uint64_t>(_ReturnAddress()) == g_native_return) {
        if (!entity) return;
        g_raised.fetch_add(1, std::memory_order_relaxed);
        hold(static_cast<uint8_t*>(entity));
        return;
    }
    auto* object = static_cast<uint8_t*>(entity);
    if (object && object[0x30] == kPerson && g_users && !(*g_users & 1)) {
        const std::lock_guard lock(g_held_lock);
        const auto held = g_held.find(object);
        if (held != g_held.end() && held->second.use == use_of(object)) return;
    }
    if (g_clearing && object && object[0x30] != kPerson) {
        bool any = false;
        for (int i = 0; i < 6; ++i) any = any || mask[i] != 0.f;
        {
            const std::lock_guard lock(g_kept_lock);
            if (any) {
                Kept kept{use_of(object), {}, strength, attached, a, b, filter};
                std::memcpy(kept.mask, mask, sizeof kept.mask);
                g_kept.insert_or_assign(object, kept);
            } else {
                g_kept.erase(object);
            }
        }
        unmark(object, attached, a, b, filter);
        return;
    }
    g_original(entity, mask, strength, attached, a, b, filter);
}

// Runs on a game thread, like on_tag. The list is only lent for the length of the call, so the game never owns our memory.
void on_effect(uint8_t* effect, uint32_t now, float strength, uint8_t flag) {
    const uint32_t keep = g_layers.load(std::memory_order_relaxed);
    if (keep && !(*g_users & 1)) {
        const uint8_t* stack = **reinterpret_cast<const uint8_t***>(effect);
        if (*reinterpret_cast<const uint32_t*>(stack) == kFocusEffect &&
            *reinterpret_cast<const uint32_t*>(stack + 0x11C) == kFocusLayers) {
            uint8_t skip[kFocusLayers];
            for (uint32_t i = 0; i < kFocusLayers; ++i) skip[i] = (keep >> i & 1) ? 0 : 1;
            auto& list = *reinterpret_cast<const uint8_t**>(effect + kSkipList);
            const uint8_t* before = list;
            list = skip;
            g_paint = *reinterpret_cast<const uint8_t* const*>(stack + 0x30);
            g_effect(effect, now, strength, flag);
            g_paint = nullptr;
            list = before;
            return;
        }
    }
    g_effect(effect, now, strength, flag);
}

// The effect's overlays each paint one slot: 0 hidden people (with a faint picture), 1, 4, 5 and 6 a solid colour for one kind of
// mark each. While we draw the effect they get the script's colours, through a copy of the settings; the game's own are not touched.
void on_overlay(const uint8_t* layer, float strength, const void* a, const void* b) {
    const uint8_t* ours = g_paint.load(std::memory_order_relaxed);
    const uint32_t colour = ours && layer >= ours && layer < ours + 7 * kOverlaySize
        ? g_colours[(layer - ours) / kOverlaySize].load(std::memory_order_relaxed) : 0;
    if (!colour) {
        g_overlay(layer, strength, a, b);
        return;
    }
    alignas(8) uint8_t copy[kOverlaySize];
    std::memcpy(copy, layer, sizeof copy);
    std::memset(copy, 0, 8); // no picture
    copy[0x0C] = 0;
    copy[0x0D] = 1; // solid colour
    const float brightness = 1.f;
    const int32_t own_colour = -1; // not one from the colour tables
    std::memcpy(copy + 0x10, &colour, 4);
    std::memcpy(copy + 0x14, &brightness, 4);
    std::memcpy(copy + 0x18, &own_colour, 4);
    g_overlay(copy, strength, a, b);
}

// Runs on a render thread. Only the renderer's own copies of the settings change, and not while focus mode itself is on.
void on_soften(float* blur, float* amount, float* gain, float* low, float* high) {
    g_soften(blur, amount, gain, low, high);
    if (!g_layers.load(std::memory_order_relaxed) || (*g_users & 1)) return;
    const float scale = g_blur.load(std::memory_order_relaxed);
    *blur *= scale;
    *amount *= scale;
}

// The script sends the layers to keep, the blur and the colours of overlays 0, 1, 4, 5 and 6 ("1032 0.1 FF0000FF 0 0 0 FF0000FF"),
// or false once it has stopped the effect.
void VISE_CALL on_layers(void*, vise_str_view_t, vise_str_view_t payload) {
    char text[96] = {};
    if (payload.len < sizeof text) std::memcpy(text, payload.data, payload.len);
    unsigned keep = 0, c[5] = {};
    float blur = 0.f;
    if (std::sscanf(text, "\"%u %f %x %x %x %x %x\"", &keep, &blur, &c[0], &c[1], &c[2], &c[3], &c[4]) == 7 && keep && blur >= 0.f &&
        blur <= 1.f) {
        constexpr int overlay[5] = {0, 1, 4, 5, 6};
        for (int i = 0; i < 5; ++i) g_colours[overlay[i]] = c[i];
        g_blur = blur;
        g_layers = keep;
        g_release = 0.0;
    } else if (g_layers && g_release <= 0.0) {
        g_release = 1.5; // the effect takes a second to fade out
    }
}

// The script sends four channels, the strength, whether to mark carried items and the seconds a weaker mark takes to get
// there ("0.75 0 0.35 0 0.85 0 0.5") just before it tags somebody, and false straight after.
void VISE_CALL on_event(void*, vise_str_view_t, vise_str_view_t payload) {
    char text[64] = {};
    if (payload.len < sizeof text) std::memcpy(text, payload.data, payload.len);
    float m[6] = {}, fade = 0.f;
    bool good = std::sscanf(text, "\"%f %f %f %f %f %f %f\"", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &fade) == 7;
    for (float v : m) good = good && v >= 0.f && v <= 1.f;
    good = good && fade >= 0.f && fade <= 5.f;
    if (good) {
        std::memcpy(g_mask, m, sizeof g_mask);
        g_strength = m[4];
        g_items = m[5] != 0.f;
        g_fade = fade;
    }
    g_armed = good;
}

void set_switch(bool on) {
    if (!g_switch || on == g_switched) return;
    g_switched = on;
    g_switch(on ? 1 : 0, kSwitchUser);
}

void VISE_CALL on_switch(void*, vise_str_view_t, vise_str_view_t payload) {
    set_switch(payload.len == 4 && std::memcmp(payload.data, "true", 4) == 0);
}

// Tells the script that the plugin is there, and how many tags it has raised.
void VISE_CALL on_tick(void*, double dt) {
    if (g_release > 0.0 && (g_release -= dt) <= 0.0) {
        g_layers = 0;
        release_people(true);
    }
    // Focus mode plays the same effect and marks the same people, and ends both for us too, so the script has to step aside.
    if (g_users) {
        const int focus = *g_users & 1;
        if (focus != g_focus) {
            g_focus = focus;
            if (focus) release_people(false);
            g_host->emit_event(g_host->ctx, view("enemy_highlight:focus"), view(focus ? "true" : "false"),
                               VISE_EVENT_EMIT_EXCLUDE_SELF);
        }
    }
    tend_people(static_cast<float>(dt));
    const bool clear = g_layers && g_users && !(*g_users & 1);
    if (clear) {
        g_clearing = true;
        sweep_objects();
    } else if (g_clearing) {
        give_marks_back();
    }
    g_wait -= dt;
    if (g_wait > 0.0) return;
    g_wait = 1.0;
    const uint32_t raised = g_raised;
    char text[64];
    std::snprintf(text, sizeof text, "%u", raised);
    g_host->emit_event(g_host->ctx, view("enemy_highlight:raised"), view(text), VISE_EVENT_EMIT_EXCLUDE_SELF);
    if (raised && !g_reported) log_line("first person tagged for through walls");
    g_reported = raised;
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!vise_host_compatible(host)) return VISE_ERR_ABI_MISMATCH;
    if (!info) return VISE_ERR_INVALID_ARG;
    info->size = sizeof(vise_plugin_info_v1);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = view("highlight-walls");
    info->version = view(kVersion);
    info->author = view("BigDutchy");
    g_host = host;

    vise_target_image_info_v1 image{};
    image.size = sizeof image;
    vise_status_t result = host->target_image(host->ctx, &image);
    if (result != VISE_OK) return result;
    g_base = image.base_address;
    g_native_return = image.base_address + kNativeReturn;

    result = host->subscribe_event(host->ctx, view("enemy_highlight:arm"), &on_event, nullptr, &g_event);
    if (result != VISE_OK) return result;
    result = host->subscribe_event(host->ctx, view("enemy_highlight:switch"), &on_switch, nullptr, &g_switch_event);
    if (result != VISE_OK) return result;
    result = host->subscribe_event(host->ctx, view("enemy_highlight:layers"), &on_layers, nullptr, &g_layers_event);
    if (result != VISE_OK) return result;
    result = host->register_tick(host->ctx, &on_tick, nullptr, &g_tick);
    if (result != VISE_OK) return result;

    vise_hook_desc_v1 hook{};
    hook.size = sizeof hook;
    hook.target_rva = kTagger;
    hook.detour = reinterpret_cast<void*>(&on_tag);
    hook.original = reinterpret_cast<void**>(&g_original);
    hook.expected = kTaggerStart; // refuses any other build of the game
    hook.expected_len = sizeof kTaggerStart;
    result = host->register_hook(host->ctx, &hook, &g_hook);
    if (result != VISE_OK) {
        log_line("the game function could not be hooked: nothing changed");
        return result;
    }
    g_users = reinterpret_cast<const uint8_t*>(image.base_address + kSwitchUsers);
    vise_hook_desc_v1 layers{};
    layers.size = sizeof layers;
    layers.target_rva = kEffect;
    layers.detour = reinterpret_cast<void*>(&on_effect);
    layers.original = reinterpret_cast<void**>(&g_effect);
    layers.expected = kEffectStart;
    layers.expected_len = sizeof kEffectStart;
    if (host->register_hook(host->ctx, &layers, &g_effect_hook) != VISE_OK)
        log_line("the screen effect could not be hooked: the tint stays");
    vise_hook_desc_v1 paint{};
    paint.size = sizeof paint;
    paint.target_rva = kOverlay;
    paint.detour = reinterpret_cast<void*>(&on_overlay);
    paint.original = reinterpret_cast<void**>(&g_overlay);
    paint.expected = kOverlayStart;
    paint.expected_len = sizeof kOverlayStart;
    if (host->register_hook(host->ctx, &paint, &g_overlay_hook) != VISE_OK)
        log_line("the paint could not be hooked: hidden people stay faint");
    vise_hook_desc_v1 soften{};
    soften.size = sizeof soften;
    soften.target_rva = kSoften;
    soften.detour = reinterpret_cast<void*>(&on_soften);
    soften.original = reinterpret_cast<void**>(&g_soften);
    soften.expected = kSoftenStart;
    soften.expected_len = sizeof kSoftenStart;
    if (host->register_hook(host->ctx, &soften, &g_soften_hook) != VISE_OK)
        log_line("the blur could not be hooked: edges stay soft");
    // The hook's check has proven the game build; this confirms the second function too.
    const auto* start = reinterpret_cast<const uint8_t*>(image.base_address + kSwitch);
    if (std::memcmp(start, kSwitchStart, sizeof kSwitchStart) == 0)
        g_switch = reinterpret_cast<Switch*>(image.base_address + kSwitch);
    char text[64];
    std::snprintf(text, sizeof text, "loaded %s%s", kVersion, g_switch ? "" : ", focus switch not recognised");
    log_line(text);
    return VISE_OK;
}

// VISE has already removed the hook, tick and event by now, but the game's own function can still be called.
VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1*) {
    g_original = reinterpret_cast<Tagger*>(g_base + kTagger);
    if (g_clearing) give_marks_back();
    release_people(false); // the marks stay for the next version of the plugin
    g_armed = false;
    g_layers = 0;
    for (auto& colour : g_colours) colour = 0;
    set_switch(false);
}
