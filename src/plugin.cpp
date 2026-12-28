#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace {

constexpr uint32_t kGameTimestamp = 0x6AF783D4u;

constexpr uint64_t kFieldChangedRva = 0x044CC950u;
constexpr uint64_t kArrayClearedRva = 0x044CC810u;
constexpr uint64_t kArrayAppendedRva = 0x044CC770u;
constexpr uint64_t kRadioTuneCallbackRva = 0x04BF0D50u;
constexpr uint64_t kRadioLoudnessRva = 0x04BF4060u;
constexpr uint64_t kSetRadioVolumeRva = 0x04BF8A10u;
constexpr uint64_t kPushRadioOverrideRva = 0x04BF73E0u;
constexpr uint64_t kCreateTextRva = 0x037589B0u;
constexpr uint64_t kPlayerPedRva = 0x04504480u;
constexpr uint64_t kVehiclePedIsUsingRva = 0x04BF5050u;
constexpr uint64_t kWearingHeadphonesRva = 0x043DD7F0u;
constexpr uint64_t kMediaVolumeRva = 0x09F15E98u;

constexpr uint32_t kWheelScript = 0x5B5EEFFEu;
constexpr uint32_t kWheelModel = 0xAAE9639Cu;
constexpr uint32_t kTabOffset = 0x08u;
constexpr uint32_t kVolumeLabelOffset = 0x78u;
constexpr uint32_t kVolumeShownOffset = 0x80u;
constexpr uint32_t kVolumeEnabledOffset = 0x81u;
constexpr uint32_t kTierTextOffset = 0x88u;
// The game updates these fields right before and after the label whenever it fills the radio tab.
constexpr uint32_t kBeforeLabelOffset = 0xE9u;
constexpr uint32_t kAfterLabelOffset = 0xD8u;

constexpr int kTiers = 3;
constexpr uint32_t kTierLabels[kTiers] = {0xD1B837ABu, 0xBEC691C8u, 0xEC91ED5Eu};
constexpr float kTierVolumes[kTiers] = {0.25f, 0.75f, 1.0f};
constexpr int32_t kTierMedia[kTiers] = {3, 8, 10};
constexpr int kDefaultTier = 1;

constexpr double kPollSeconds = 0.1;
constexpr uint64_t kLabelWatchMs = 5000u;
constexpr uint64_t kRadioStartMs = 150u;
constexpr uint64_t kRadioFadeMs = 500u;

struct EntityHandle {
    uint64_t low;
    uint64_t high;
};

struct SharedHandle {
    std::atomic<uint64_t> low{0};
    std::atomic<uint64_t> high{0};

    void set(vise::NativeHandle handle)
    {
        low.store(handle.lo, std::memory_order_relaxed);
        high.store(handle.hi, std::memory_order_relaxed);
    }

    bool is(const EntityHandle& handle) const
    {
        return handle.low != 0u && handle.low == low.load(std::memory_order_relaxed) &&
               handle.high == high.load(std::memory_order_relaxed);
    }
};

struct NativeFrame {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
};

using NativeHandler = void(NativeFrame*);
using WearingHeadphones = bool();

enum class Wheel { Other, Car, Headphones };

struct Mod {
    vise::Host host{nullptr};
    uintptr_t base = 0;
    uintptr_t image_size = 0;
    vise_handle_t tick{};
    vise_handle_t hooks[7]{};
    NativeHandler* field_changed = nullptr;
    NativeHandler* array_cleared = nullptr;
    NativeHandler* array_appended = nullptr;
    NativeHandler* radio_tune_callback = nullptr;
    NativeHandler* radio_loudness = nullptr;
    NativeHandler* set_radio_volume = nullptr;
    NativeHandler* push_radio_override = nullptr;
    NativeHandler* create_text = nullptr;
    NativeHandler* player_ped = nullptr;
    NativeHandler* vehicle_ped_is_using = nullptr;
    WearingHeadphones* wearing_headphones = nullptr;
    std::atomic<int> tls_slot{-1};
    std::atomic<uintptr_t> block{0};
    std::atomic<int> tabs{0};
    std::atomic<Wheel> wheel{Wheel::Other};
    std::atomic<int> label_tier{-1};
    std::atomic<uint64_t> last_wheel_event{0};
    std::atomic<uint64_t> recent_fields[2]{};
    std::atomic<bool> radio_on{false};
    std::atomic<int> starting_tier{-1};
    std::atomic<uint64_t> starting_time{0};
    uint64_t radio_heard_time = 0;
    SRWLOCK media_lock = SRWLOCK_INIT;
    EntityHandle wheel_entity{};
    SharedHandle ped;
    SharedHandle vehicle;
    std::atomic<int> headphone_tier{kDefaultTier};
    std::atomic<bool> wearing{false};
    double since_poll = 0.0;
    int car_tier = -1;
    bool swapped = false;
    int32_t user_volume = 0;
    int32_t written_volume = 0;
};

Mod g_mod;

template <typename T>
bool safe_read(uintptr_t address, T& out)
{
    SIZE_T got = 0;
    return address >= 0x10000u &&
           ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &out, sizeof(out), &got) &&
           got == sizeof(out);
}

template <typename T>
bool safe_write(uintptr_t address, T value)
{
    __try {
        *reinterpret_cast<T*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t script_thread_in_slot(uintptr_t slots, int slot)
{
    uintptr_t block = 0, thread = 0, vtable = 0;
    if (!safe_read(slots + static_cast<uintptr_t>(slot) * sizeof(uintptr_t), block) ||
        !safe_read(block + 0x1478u, thread) || !safe_read(thread, vtable) || vtable < g_mod.base ||
        vtable >= g_mod.base + g_mod.image_size)
        return 0u;
    return thread;
}

uint32_t running_script()
{
    const uintptr_t slots = static_cast<uintptr_t>(__readgsqword(0x58u));
    const int slot = g_mod.tls_slot.load(std::memory_order_relaxed);
    uintptr_t thread = slot >= 0 ? script_thread_in_slot(slots, slot) : 0u;
    for (int i = 0; thread == 0u && i < 128; ++i) {
        thread = script_thread_in_slot(slots, i);
        if (thread != 0u)
            g_mod.tls_slot.store(i, std::memory_order_relaxed);
    }
    uintptr_t owner = 0;
    uint32_t hash = 0;
    if (thread != 0u && safe_read(thread + 0x08u, owner))
        safe_read(owner + 0x2B8u, hash);
    return hash;
}

// A car can start between two levels, and the game's button then goes to the next level above.
// Rounding down makes the first press change the level that is shown.
int tier_of(float volume)
{
    return volume < kTierVolumes[1] ? 0 : volume < kTierVolumes[2] ? 1 : 2;
}

bool own_headphones(const EntityHandle& entity)
{
    return g_mod.wearing.load(std::memory_order_relaxed) && g_mod.ped.is(entity) && running_script() == kWheelScript;
}

EntityHandle entity_argument(const NativeFrame* frame)
{
    return frame->arg_count >= 2 ? EntityHandle{frame->args[0], frame->args[1]} : EntityHandle{};
}

float radio_loudness(const EntityHandle& entity)
{
    uint64_t args[2] = {entity.low, entity.high};
    uint64_t result = 0;
    NativeFrame frame{args, &result, 2};
    g_mod.radio_loudness(&frame);
    float loudness = 0.0f;
    std::memcpy(&loudness, &result, sizeof(loudness));
    return loudness;
}

// VISE only allows natives inside its own tick, so the hooks call the game's handlers directly.
// They may write more than a handle with aligned AVX stores, hence the large aligned buffers.
vise::NativeHandle call_for_handle(NativeHandler* handler, const uint64_t* values, int32_t count)
{
    alignas(32) uint64_t args[4]{};
    alignas(32) uint64_t result[16]{};
    for (int32_t i = 0; i < count; ++i)
        args[i] = values[i];
    NativeFrame frame{args, result, count};
    handler(&frame);
    vise::NativeHandle handle{};
    handle.lo = result[0];
    handle.hi = result[1];
    return handle;
}

// The tick may not have run yet the first time the wheel opens.
void refresh_player()
{
    g_mod.wearing.store(g_mod.wearing_headphones(), std::memory_order_relaxed);
    const vise::NativeHandle ped = call_for_handle(g_mod.player_ped, nullptr, 0);
    vise::NativeHandle vehicle{};
    if (ped.valid()) {
        const uint64_t args[3] = {ped.lo, ped.hi, 0u};
        vehicle = call_for_handle(g_mod.vehicle_ped_is_using, args, 3);
    }
    g_mod.ped.set(ped);
    g_mod.vehicle.set(vehicle);
}

void* localized_text(uint32_t label)
{
    uint64_t args[3] = {0u, label, 0u};
    uint64_t result = 0;
    NativeFrame frame{args, &result, 3};
    g_mod.create_text(&frame);
    return reinterpret_cast<void*>(result);
}

int wheel_tier()
{
    if (g_mod.wheel.load(std::memory_order_relaxed) == Wheel::Headphones)
        return g_mod.headphone_tier.load(std::memory_order_relaxed);
    return tier_of(radio_loudness(g_mod.wheel_entity));
}

void notify(uintptr_t field)
{
    uint64_t args[2] = {kWheelModel, field};
    uint64_t result = 0;
    NativeFrame frame{args, &result, 2};
    g_mod.field_changed(&frame);
}

// The radio tab is the one before the last. The other tabs use the same slot for their own buttons.
bool on_radio_tab(uintptr_t block)
{
    int32_t tab = -1;
    return safe_read(block + kTabOffset, tab) && tab == g_mod.tabs.load(std::memory_order_relaxed) - 2;
}

void set_row_flags(uintptr_t block, uint8_t shown)
{
    safe_write(block + kVolumeShownOffset, shown);
    safe_write(block + kVolumeEnabledOffset, shown);
}

void notify_row_flags(uintptr_t block)
{
    notify(block + kVolumeShownOffset);
    notify(block + kVolumeEnabledOffset);
}

void notify_tier_text(uintptr_t block)
{
    const int tier = wheel_tier();
    g_mod.label_tier.store(tier, std::memory_order_relaxed);
    void* const text = localized_text(kTierLabels[tier]);
    if (text != nullptr && safe_write(block + kTierTextOffset, text))
        notify(block + kTierTextOffset);
}

void show_row(uintptr_t block)
{
    set_row_flags(block, 1u);
    notify_row_flags(block);
    notify_tier_text(block);
}

// A car's volume can settle just after the player gets in, with nothing telling the wheel about it.
// Only looks shortly after the wheel was last updated, so a closed wheel is left alone.
void refresh_outdated_label()
{
    const uintptr_t block = g_mod.block.load(std::memory_order_relaxed);
    uint8_t shown = 0u;
    if (block == 0u || g_mod.wheel.load(std::memory_order_relaxed) != Wheel::Car ||
        !g_mod.vehicle.is(g_mod.wheel_entity) ||
        GetTickCount64() - g_mod.last_wheel_event.load(std::memory_order_relaxed) > kLabelWatchMs ||
        running_script() != kWheelScript || !on_radio_tab(block) ||
        !safe_read(block + kVolumeShownOffset, shown) || shown == 0u)
        return;
    if (wheel_tier() != g_mod.label_tier.load(std::memory_order_relaxed))
        notify_tier_text(block);
}

bool wheel_event(const NativeFrame* frame, uint64_t& address)
{
    if (frame->arg_count < 2 || static_cast<uint32_t>(frame->args[0]) != kWheelModel)
        return false;
    address = frame->args[1];
    return true;
}

// The game can move the wheel's data just after filling it, without clearing the tabs again.
// The order in which it updates the fields around the label gives the new place away.
bool follow_moved_wheel(uint64_t field)
{
    const uint64_t label = g_mod.recent_fields[1].exchange(field, std::memory_order_relaxed);
    const uint64_t before = g_mod.recent_fields[0].exchange(label, std::memory_order_relaxed);
    if (before - label != kBeforeLabelOffset - kVolumeLabelOffset ||
        field - label != kAfterLabelOffset - kVolumeLabelOffset)
        return false;
    const uintptr_t block = static_cast<uintptr_t>(field) - kAfterLabelOffset;
    int32_t tab = -1;
    if (block == g_mod.block.load(std::memory_order_relaxed) || !safe_read(block + kTabOffset, tab) || tab < 0 ||
        tab >= g_mod.tabs.load(std::memory_order_relaxed))
        return false;
    g_mod.block.store(block, std::memory_order_relaxed);
    return true;
}

void field_changed_detour(NativeFrame* frame)
{
    const uintptr_t block = g_mod.block.load(std::memory_order_relaxed);
    uint64_t field = 0;
    if (block == 0u || g_mod.wheel.load(std::memory_order_relaxed) == Wheel::Other || !wheel_event(frame, field)) {
        g_mod.field_changed(frame);
        return;
    }
    g_mod.last_wheel_event.store(GetTickCount64(), std::memory_order_relaxed);
    if (follow_moved_wheel(field)) {
        g_mod.field_changed(frame);
        const uintptr_t moved = g_mod.block.load(std::memory_order_relaxed);
        if (on_radio_tab(moved))
            show_row(moved);
        return;
    }
    const uintptr_t offset = static_cast<uintptr_t>(field) - block;
    if (offset != kVolumeLabelOffset && offset != kTabOffset) {
        g_mod.field_changed(frame);
        return;
    }
    const bool radio_tab = on_radio_tab(block);
    if (offset == kVolumeLabelOffset && radio_tab)
        set_row_flags(block, 1u);
    g_mod.field_changed(frame);
    if (offset == kVolumeLabelOffset && radio_tab) {
        show_row(block);
    } else if (offset == kTabOffset && !radio_tab) {
        set_row_flags(block, 0u);
        notify_row_flags(block);
    }
}

void array_cleared_detour(NativeFrame* frame)
{
    uint64_t array = 0;
    if (wheel_event(frame, array)) {
        g_mod.block.store(static_cast<uintptr_t>(array), std::memory_order_relaxed);
        g_mod.tabs.store(0, std::memory_order_relaxed);
    }
    g_mod.array_cleared(frame);
}

void array_appended_detour(NativeFrame* frame)
{
    uint64_t array = 0;
    if (wheel_event(frame, array) && static_cast<uintptr_t>(array) == g_mod.block.load(std::memory_order_relaxed))
        g_mod.tabs.fetch_add(1, std::memory_order_relaxed);
    g_mod.array_appended(frame);
}

void radio_tune_callback_detour(NativeFrame* frame)
{
    const EntityHandle entity = entity_argument(frame);
    if (entity.low != 0u && running_script() == kWheelScript) {
        refresh_player();
        Wheel wheel = Wheel::Other;
        if (g_mod.ped.is(entity))
            wheel = g_mod.wearing.load(std::memory_order_relaxed) ? Wheel::Headphones : Wheel::Other;
        else if (g_mod.vehicle.is(entity))
            wheel = Wheel::Car;
        g_mod.wheel_entity = entity;
        g_mod.wheel.store(wheel, std::memory_order_relaxed);
    }
    g_mod.radio_tune_callback(frame);
}

void radio_loudness_detour(NativeFrame* frame)
{
    if (!own_headphones(entity_argument(frame))) {
        g_mod.radio_loudness(frame);
        return;
    }
    const float volume = kTierVolumes[g_mod.headphone_tier.load(std::memory_order_relaxed)];
    uint64_t cell = 0;
    std::memcpy(&cell, &volume, sizeof(volume));
    *frame->result = cell;
}

void set_radio_volume_detour(NativeFrame* frame)
{
    if (frame->arg_count < 3 || !own_headphones(entity_argument(frame))) {
        g_mod.set_radio_volume(frame);
        return;
    }
    float volume = 0.0f;
    std::memcpy(&volume, &frame->args[2], sizeof(volume));
    g_mod.headphone_tier.store(tier_of(volume), std::memory_order_relaxed);
    *frame->result = 1u;
}

void apply_media_volume_locked(int tier)
{
    int32_t* const media = reinterpret_cast<int32_t*>(g_mod.base + kMediaVolumeRva);
    const int32_t live = *media;
    if (tier < 0) {
        if (g_mod.swapped && live == g_mod.written_volume)
            *media = g_mod.user_volume;
        g_mod.swapped = false;
        return;
    }
    if (!g_mod.swapped || live != g_mod.written_volume)
        g_mod.user_volume = live;
    g_mod.swapped = true;
    g_mod.written_volume = kTierMedia[tier];
    if (live != g_mod.written_volume)
        *media = g_mod.written_volume;
}

void apply_media_volume(int tier)
{
    AcquireSRWLockExclusive(&g_mod.media_lock);
    apply_media_volume_locked(tier);
    ReleaseSRWLockExclusive(&g_mod.media_lock);
}

// The wheel turns a car radio on with this call, about a frame before the music starts.
// It is also used when the wheel opens, so the level only stays if the radio does come on.
void push_radio_override_detour(NativeFrame* frame)
{
    const EntityHandle entity = entity_argument(frame);
    if (g_mod.vehicle.is(entity) && !g_mod.radio_on.load(std::memory_order_relaxed) &&
        !g_mod.wearing.load(std::memory_order_relaxed) && running_script() == kWheelScript) {
        const float loudness = radio_loudness(entity);
        if (loudness > 0.0f) {
            const int tier = tier_of(loudness);
            g_mod.starting_tier.store(tier, std::memory_order_relaxed);
            g_mod.starting_time.store(GetTickCount64(), std::memory_order_relaxed);
            apply_media_volume(tier);
        }
    }
    g_mod.push_radio_override(frame);
}

// The level stays for a moment after the radio is turned off, while the music fades out.
int tier_without_radio(bool in_car)
{
    const uint64_t started = g_mod.starting_time.load(std::memory_order_relaxed);
    const uint64_t now = GetTickCount64();
    if (!in_car)
        return -1;
    if (now - started < kRadioStartMs)
        return g_mod.starting_tier.load(std::memory_order_relaxed);
    return now - g_mod.radio_heard_time < kRadioFadeMs ? g_mod.car_tier : -1;
}

void VISE_CALL on_tick(void*, double dt_seconds)
{
    const bool wearing = g_mod.wearing_headphones();
    g_mod.wearing.store(wearing, std::memory_order_relaxed);

    g_mod.since_poll += dt_seconds;
    // A car can already be playing when the player gets in, so this looks every frame.
    if (g_mod.host.has_natives()) {
        namespace natives = vise::natives;
        const vise::game::NativeInvoker inv(g_mod.host);
        const auto ped = inv.call<vise::NativeHandle>(natives::PLAYER::PLAYER_PED_ID);
        vise::NativeHandle vehicle{};
        if (ped.valid())
            vehicle = inv.call<vise::NativeHandle>(natives::PED::GET_VEHICLE_PED_IS_USING, ped, false);
        g_mod.ped.set(ped);
        g_mod.vehicle.set(vehicle);
        const bool radio_on =
            vehicle.valid() && inv.call<bool>(natives::AUDIO::_GET_ENTITY_RADIO_IS_ON, vehicle, false);
        g_mod.radio_on.store(radio_on, std::memory_order_relaxed);
        if (radio_on) {
            g_mod.car_tier = tier_of(inv.call<float>(natives::AUDIO::_GET_ENTITY_RADIO_LOUDNESS, vehicle));
            g_mod.radio_heard_time = GetTickCount64();
        } else {
            g_mod.car_tier = tier_without_radio(vehicle.valid());
        }
        if (g_mod.since_poll >= kPollSeconds) {
            g_mod.since_poll = 0.0;
            refresh_outdated_label();
        }
    }
    apply_media_volume(wearing ? g_mod.headphone_tier.load(std::memory_order_relaxed) : g_mod.car_tier);
}

bool hook(int index, uint64_t rva, NativeHandler* detour, NativeHandler** original)
{
    return g_mod.host.register_hook(rva, detour, original, &g_mod.hooks[index]) == VISE_OK && *original != nullptr;
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (g_mod.host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto status = vise::fill_info(info, "VolumeTiers", "1.0.0", "realdegrees"); status != VISE_OK)
        return status;

    g_mod.host = api;

    vise_target_image_info_v1 image{};
    image.size = sizeof(image);
    if (!api.has_hooks() || !api.has_natives() || api.target_image(&image) != VISE_OK || image.base_address == 0u) {
        api.log(VISE_LOG_WARN, "volumetiers: no hooks, natives or game image; inactive");
        return VISE_OK;
    }
    if (image.coff_timestamp != kGameTimestamp) {
        api.log(VISE_LOG_WARN, "volumetiers: not game build 1.0.2.1; inactive");
        return VISE_OK;
    }
    g_mod.base = static_cast<uintptr_t>(image.base_address);
    g_mod.image_size = static_cast<uintptr_t>(image.image_size);
    g_mod.create_text = reinterpret_cast<NativeHandler*>(g_mod.base + kCreateTextRva);
    g_mod.player_ped = reinterpret_cast<NativeHandler*>(g_mod.base + kPlayerPedRva);
    g_mod.vehicle_ped_is_using = reinterpret_cast<NativeHandler*>(g_mod.base + kVehiclePedIsUsingRva);
    g_mod.wearing_headphones = reinterpret_cast<WearingHeadphones*>(g_mod.base + kWearingHeadphonesRva);

    if (!hook(0, kFieldChangedRva, &field_changed_detour, &g_mod.field_changed) ||
        !hook(1, kArrayClearedRva, &array_cleared_detour, &g_mod.array_cleared) ||
        !hook(2, kArrayAppendedRva, &array_appended_detour, &g_mod.array_appended) ||
        !hook(3, kRadioTuneCallbackRva, &radio_tune_callback_detour, &g_mod.radio_tune_callback) ||
        !hook(4, kRadioLoudnessRva, &radio_loudness_detour, &g_mod.radio_loudness) ||
        !hook(5, kSetRadioVolumeRva, &set_radio_volume_detour, &g_mod.set_radio_volume) ||
        !hook(6, kPushRadioOverrideRva, &push_radio_override_detour, &g_mod.push_radio_override)) {
        for (vise_handle_t& handle : g_mod.hooks) {
            if (handle.id != 0u)
                (void)api.unregister_hook(handle);
            handle = {};
        }
        api.log(VISE_LOG_WARN, "volumetiers: a hook failed; inactive");
        return VISE_OK;
    }

    (void)api.register_tick(&on_tick, nullptr, &g_mod.tick);
    api.log(VISE_LOG_INFO, "volumetiers: ready");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_mod.host.get() != host)
        return;
    (void)g_mod.host.unregister_tick(g_mod.tick);
    for (vise_handle_t& handle : g_mod.hooks) {
        if (handle.id != 0u)
            (void)g_mod.host.unregister_hook(handle);
        handle = {};
    }
    if (g_mod.base != 0u && g_mod.swapped)
        apply_media_volume(-1);
    g_mod.tick = {};
    g_mod.host = vise::Host(nullptr);
}
