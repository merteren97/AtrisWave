#include <atriswave/audio/mixer_state.hpp>
#include <atriswave/audio/com_utils.hpp>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <cmath>

namespace atriswave::audio {
namespace {
using namespace winrt::Windows::Data::Json;
// The last CoUninitialize can unload the JSON implementation between
// operations. Release cached factories before tearing down that apartment.
struct JsonApartment {
    ScopedComInit com;
    ~JsonApartment() noexcept { winrt::clear_factory_cache(); }
};
auto number(double value) { return JsonValue::CreateNumberValue(value); }
auto boolean(bool value) { return JsonValue::CreateBooleanValue(value); }
auto str(const std::string& value) { return JsonValue::CreateStringValue(winrt::to_hstring(value)); }
constexpr const wchar_t* bus_ids[]{L"A1", L"A2", L"B1", L"B2"};
}

std::string encode_state(const MixerState& state) {
    JsonApartment apartment;
    if (!apartment.com.ok()) throw winrt::hresult_error(CO_E_NOTINITIALIZED);
    JsonObject root;
    root.SetNamedValue(L"version", number(2));
    root.SetNamedValue(L"chatmix", number(state.balance));
    root.SetNamedValue(L"mic_device_id", str(state.microphone));
    root.SetNamedValue(L"mic_dsp", JsonObject::Parse(winrt::to_hstring(state.mic_json)));
    for (size_t i = 0; i < state.buses.size(); ++i) {
        const auto& bus = state.buses[i];
        const std::wstring key = bus_ids[i];
        root.SetNamedValue(key + L"_device_id", str(bus.device_id));
        root.SetNamedValue(key + L"_volume", number(bus.volume));
        root.SetNamedValue(key + L"_muted", boolean(bus.muted));
    }
    JsonArray channels;
    for (const auto& saved : state.channels) {
        JsonObject item;
        const auto& c = saved.info;
        const auto& d = c.dsp_config;
        item.SetNamedValue(L"id", number(c.channel_id));
        item.SetNamedValue(L"vad_slot", number(saved.vad_slot));
        item.SetNamedValue(L"name", str(c.name));
        item.SetNamedValue(L"source", str(c.source_type));
        item.SetNamedValue(L"device", str(c.device_id));
        item.SetNamedValue(L"color", str(c.color));
        item.SetNamedValue(L"volume", number(c.volume));
        item.SetNamedValue(L"muted", boolean(c.muted));
        item.SetNamedValue(L"solo", boolean(c.solo));
        item.SetNamedValue(L"pan", number(c.pan));
        item.SetNamedValue(L"eq_enabled", boolean(d.eq_enabled));
        item.SetNamedValue(L"eq_hpf_hz", number(d.eq_hpf_hz));
        item.SetNamedValue(L"eq_low_db", number(d.eq_low_db));
        item.SetNamedValue(L"eq_mid1_hz", number(d.eq_mid1_hz));
        item.SetNamedValue(L"eq_mid1_db", number(d.eq_mid1_db));
        item.SetNamedValue(L"eq_mid2_hz", number(d.eq_mid2_hz));
        item.SetNamedValue(L"eq_mid2_db", number(d.eq_mid2_db));
        item.SetNamedValue(L"eq_high_db", number(d.eq_high_db));
        item.SetNamedValue(L"comp_enabled", boolean(d.comp_enabled));
        item.SetNamedValue(L"comp_threshold_db", number(d.comp_threshold_db));
        item.SetNamedValue(L"comp_ratio", number(d.comp_ratio));
        item.SetNamedValue(L"comp_makeup_db", number(d.comp_makeup_db));
        item.SetNamedValue(L"duck_source_id", number(d.duck_source_id));
        item.SetNamedValue(L"duck_depth_db", number(d.duck_depth_db));
        const bool enabled[]{c.send_a1, c.send_a2, c.send_b1, c.send_b2};
        for (size_t b = 0; b < saved.gains.size(); ++b) {
            const std::wstring key = bus_ids[b];
            item.SetNamedValue(key, boolean(enabled[b]));
            item.SetNamedValue(key + L"_gain", number(saved.gains[b]));
        }
        channels.Append(item);
    }
    root.SetNamedValue(L"channels", channels);
    return winrt::to_string(root.Stringify());
}

std::optional<MixerState> decode_state(const std::string& json) {
    JsonApartment apartment;
    if (!apartment.com.ok()) return std::nullopt;
    try {
        const auto root = JsonObject::Parse(winrt::to_hstring(json));
        MixerState state;
        const auto version = root.GetNamedNumber(L"version", 1.0);
        if (version != 1 && version != 2) return std::nullopt;
        state.legacy = version == 1;
        state.microphone = winrt::to_string(root.GetNamedString(L"mic_device_id"));
        state.mic_json = winrt::to_string(root.GetNamedObject(L"mic_dsp").Stringify());
        for (size_t i = 0; i < state.buses.size(); ++i) {
            auto& bus = state.buses[i];
            const std::wstring key = bus_ids[i];
            bus.bus_id = wide_to_utf8(key);
            bus.device_id = winrt::to_string(root.GetNamedString(key + L"_device_id"));
            bus.volume = static_cast<float>(root.GetNamedNumber(key + L"_volume"));
            bus.muted = root.GetNamedBoolean(key + L"_muted");
        }
        if (state.legacy) return state;
        state.balance = static_cast<float>(root.GetNamedNumber(L"chatmix"));
        std::array<bool, ATRISWAVE_MAX_CHANNELS> seen{};
        for (const auto& value : root.GetNamedArray(L"channels")) {
            const auto item = value.GetObject();
            const double id = item.GetNamedNumber(L"id");
            if (id < 0 || id >= seen.size() || std::floor(id) != id || seen[static_cast<size_t>(id)])
                return std::nullopt;
            seen[static_cast<size_t>(id)] = true;
            auto& saved = state.channels.emplace_back();
            auto& c = saved.info;
            auto& d = c.dsp_config;
            c.channel_id = d.channel_id = static_cast<uint32_t>(id);
            const double slot = item.GetNamedNumber(L"vad_slot", -1.0);
            if (slot < -1 || slot >= ATRISWAVE_VAD_ENDPOINT_COUNT || std::floor(slot) != slot)
                return std::nullopt;
            saved.vad_slot = static_cast<int32_t>(slot);
            c.name = winrt::to_string(item.GetNamedString(L"name"));
            c.source_type = winrt::to_string(item.GetNamedString(L"source"));
            c.device_id = winrt::to_string(item.GetNamedString(L"device"));
            c.color = winrt::to_string(item.GetNamedString(L"color"));
            const auto duck_id = item.GetNamedNumber(L"duck_source_id");
            if (duck_id < -1 || duck_id >= seen.size() || std::floor(duck_id) != duck_id) return std::nullopt;
            c.volume = static_cast<float>(item.GetNamedNumber(L"volume"));
            c.muted = item.GetNamedBoolean(L"muted");
            c.solo = item.GetNamedBoolean(L"solo");
            c.pan = static_cast<float>(item.GetNamedNumber(L"pan"));
            d.eq_enabled = item.GetNamedBoolean(L"eq_enabled");
            d.eq_hpf_hz = static_cast<float>(item.GetNamedNumber(L"eq_hpf_hz"));
            d.eq_low_db = static_cast<float>(item.GetNamedNumber(L"eq_low_db"));
            d.eq_mid1_hz = static_cast<float>(item.GetNamedNumber(L"eq_mid1_hz"));
            d.eq_mid1_db = static_cast<float>(item.GetNamedNumber(L"eq_mid1_db"));
            d.eq_mid2_hz = static_cast<float>(item.GetNamedNumber(L"eq_mid2_hz"));
            d.eq_mid2_db = static_cast<float>(item.GetNamedNumber(L"eq_mid2_db"));
            d.eq_high_db = static_cast<float>(item.GetNamedNumber(L"eq_high_db"));
            d.comp_enabled = item.GetNamedBoolean(L"comp_enabled");
            d.comp_threshold_db = static_cast<float>(item.GetNamedNumber(L"comp_threshold_db"));
            d.comp_ratio = static_cast<float>(item.GetNamedNumber(L"comp_ratio"));
            d.comp_makeup_db = static_cast<float>(item.GetNamedNumber(L"comp_makeup_db"));
            d.duck_source_id = static_cast<int32_t>(item.GetNamedNumber(L"duck_source_id"));
            d.duck_depth_db = static_cast<float>(item.GetNamedNumber(L"duck_depth_db"));
            d.volume = c.volume;
            d.muted = c.muted;
            d.pan = c.pan;
            d.solo = c.solo;
            bool* sends[]{&c.send_a1, &c.send_a2, &c.send_b1, &c.send_b2};
            for (size_t b = 0; b < saved.gains.size(); ++b) {
                const std::wstring key = bus_ids[b];
                *sends[b] = item.GetNamedBoolean(key);
                saved.gains[b] = static_cast<float>(item.GetNamedNumber(key + L"_gain"));
            }
            if (id == 1 && c.source_type != "hardware_input") return std::nullopt;
        }
        if (!seen[0] || !seen[1]) return std::nullopt;
        return state;
    } catch (const winrt::hresult_error&) {
        return std::nullopt;
    }
}
} // namespace atriswave::audio
