#include <atriswave/audio/audio_engine.hpp>
#include <atriswave/audio/com_utils.hpp>
#include <atriswave/audio/config_store.hpp>
#include <atriswave/audio/mixer_state.hpp>
#include <atriswave/ipc_protocol.h>
#include <atriswave/rt_safety.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

namespace atriswave {
namespace {

dsp::MicDspParams to_dsp_params(const MicDspConfig& cfg) noexcept {
    dsp::MicDspParams p{};
    p.input_channel = cfg.input_channel;
    p.bypass_all = cfg.bypass_all;
    p.direct_monitor = cfg.direct_monitor;
    p.monitor_processed = cfg.monitor_processed;
    p.monitor_gain = cfg.monitor_gain;
    p.denoise_enabled = cfg.denoise_enabled;
    p.denoise_strength = cfg.denoise_strength;
    p.gate_enabled = cfg.gate_enabled;
    p.gate_threshold_db = cfg.gate_threshold_db;
    p.gate_close_threshold_db = cfg.gate_threshold_db - 6.0f;
    p.eq_enabled = cfg.eq_enabled;
    p.eq_hpf_hz = cfg.eq_hpf_hz;
    p.eq_low_db = cfg.eq_low_db;
    p.eq_mid1_hz = cfg.eq_mid1_hz;
    p.eq_mid1_db = cfg.eq_mid1_db;
    p.eq_mid2_hz = cfg.eq_mid2_hz;
    p.eq_mid2_db = cfg.eq_mid2_db;
    p.eq_high_db = cfg.eq_high_db;
    p.comp_enabled = cfg.comp_enabled;
    p.comp_threshold_db = cfg.comp_threshold_db;
    p.comp_ratio = cfg.comp_ratio;
    p.comp_makeup_db = cfg.comp_makeup_db;
    p.ducking_enabled = cfg.ducking_enabled;
    p.ducking_depth_db = cfg.ducking_depth_db;
    p.reverb_enabled = cfg.reverb_enabled;
    p.reverb_wet = cfg.reverb_wet;
    p.reverb_room = cfg.reverb_room;
    p.reverb_damp = cfg.reverb_damp;
    p.reverb_mode = cfg.reverb_mode;
    p.pitch_enabled = cfg.pitch_enabled;
    p.pitch_semitones = cfg.pitch_semitones;
    p.limiter_enabled = cfg.limiter_enabled;
    p.limiter_ceiling_db = cfg.limiter_ceiling_db;
    return p;
}

} // namespace

std::string serialize_mic_cfg_json(const MicDspConfig& c) {
    char buf[2048]{};
    std::snprintf(
        buf,
        sizeof(buf),
        "{\"bypass_all\":%s,\"direct_monitor\":%s,\"monitor_processed\":%s,\"monitor_gain\":%.4f,\"denoise_enabled\":%s,\"denoise_strength\":%.4f,"
        "\"gate_enabled\":%s,\"gate_threshold_db\":%.4f,\"eq_enabled\":%s,\"eq_hpf_hz\":%.4f,"
        "\"eq_low_db\":%.4f,\"eq_mid1_hz\":%.4f,\"eq_mid1_db\":%.4f,\"eq_mid2_hz\":%.4f,"
        "\"eq_mid2_db\":%.4f,\"eq_high_db\":%.4f,\"comp_enabled\":%s,\"comp_threshold_db\":%.4f,"
        "\"comp_ratio\":%.4f,\"comp_makeup_db\":%.4f,\"ducking_enabled\":%s,\"ducking_depth_db\":%.4f,"
        "\"reverb_enabled\":%s,\"reverb_wet\":%.4f,\"reverb_room\":%.4f,\"reverb_damp\":%.4f,"
        "\"reverb_mode\":%u,\"pitch_enabled\":%s,\"pitch_semitones\":%.4f,"
        "\"limiter_enabled\":%s,\"limiter_ceiling_db\":%.4f,\"input_channel\":%u}",
        c.bypass_all ? "true" : "false",
        c.direct_monitor ? "true" : "false",
        c.monitor_processed ? "true" : "false",
        c.monitor_gain,
        c.denoise_enabled ? "true" : "false", c.denoise_strength,
        c.gate_enabled ? "true" : "false", c.gate_threshold_db,
        c.eq_enabled ? "true" : "false", c.eq_hpf_hz,
        c.eq_low_db, c.eq_mid1_hz, c.eq_mid1_db, c.eq_mid2_hz, c.eq_mid2_db, c.eq_high_db,
        c.comp_enabled ? "true" : "false", c.comp_threshold_db, c.comp_ratio, c.comp_makeup_db,
        c.ducking_enabled ? "true" : "false", c.ducking_depth_db,
        c.reverb_enabled ? "true" : "false", c.reverb_wet, c.reverb_room, c.reverb_damp,
        c.reverb_mode, c.pitch_enabled ? "true" : "false", c.pitch_semitones,
        c.limiter_enabled ? "true" : "false", c.limiter_ceiling_db, c.input_channel);
    return std::string(buf);
}

namespace {
std::optional<double> find_number(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const size_t kp = json.find(needle);
    if (kp == std::string_view::npos) return std::nullopt;
    size_t pos = json.find(':', kp + needle.size());
    if (pos == std::string_view::npos) return std::nullopt;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    char* end = nullptr;
    const double val = std::strtod(json.data() + pos, &end);
    if (end == json.data() + pos) return std::nullopt;
    return val;
}

std::optional<bool> find_bool(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const size_t kp = json.find(needle);
    if (kp == std::string_view::npos) return std::nullopt;
    size_t pos = json.find(':', kp + needle.size());
    if (pos == std::string_view::npos) return std::nullopt;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    const auto tail = json.substr(pos);
    if (tail.starts_with("true")) return true;
    if (tail.starts_with("false")) return false;
    return std::nullopt;
}

MicDspConfig parse_mic_cfg_json(std::string_view json) {
    MicDspConfig c{};
    if (auto v = find_number(json, "input_channel"); v && (*v == 1 || *v == 2)) {
        c.input_channel = static_cast<uint32_t>(*v);
    }
    if (auto v = find_bool(json, "bypass_all")) c.bypass_all = *v;
    if (auto v = find_bool(json, "direct_monitor")) c.direct_monitor = *v;
    if (auto v = find_bool(json, "monitor_processed")) c.monitor_processed = *v;
    if (auto v = find_number(json, "monitor_gain")) c.monitor_gain = static_cast<float>(*v);
    if (auto v = find_bool(json, "denoise_enabled")) c.denoise_enabled = *v;
    if (auto v = find_number(json, "denoise_strength")) c.denoise_strength = static_cast<float>(*v);
    if (auto v = find_bool(json, "gate_enabled")) c.gate_enabled = *v;
    if (auto v = find_number(json, "gate_threshold_db")) c.gate_threshold_db = static_cast<float>(*v);
    if (auto v = find_bool(json, "eq_enabled")) c.eq_enabled = *v;
    if (auto v = find_number(json, "eq_hpf_hz")) c.eq_hpf_hz = static_cast<float>(*v);
    if (auto v = find_number(json, "eq_low_db")) c.eq_low_db = static_cast<float>(*v);
    if (auto v = find_number(json, "eq_mid1_hz")) c.eq_mid1_hz = static_cast<float>(*v);
    if (auto v = find_number(json, "eq_mid1_db")) c.eq_mid1_db = static_cast<float>(*v);
    if (auto v = find_number(json, "eq_mid2_hz")) c.eq_mid2_hz = static_cast<float>(*v);
    if (auto v = find_number(json, "eq_mid2_db")) c.eq_mid2_db = static_cast<float>(*v);
    if (auto v = find_number(json, "eq_high_db")) c.eq_high_db = static_cast<float>(*v);
    if (auto v = find_bool(json, "comp_enabled")) c.comp_enabled = *v;
    if (auto v = find_number(json, "comp_threshold_db")) c.comp_threshold_db = static_cast<float>(*v);
    if (auto v = find_number(json, "comp_ratio")) c.comp_ratio = static_cast<float>(*v);
    if (auto v = find_number(json, "comp_makeup_db")) c.comp_makeup_db = static_cast<float>(*v);
    if (auto v = find_bool(json, "ducking_enabled")) c.ducking_enabled = *v;
    if (auto v = find_number(json, "ducking_depth_db")) c.ducking_depth_db = static_cast<float>(*v);
    if (auto v = find_bool(json, "reverb_enabled")) c.reverb_enabled = *v;
    if (auto v = find_number(json, "reverb_wet")) c.reverb_wet = static_cast<float>(*v);
    if (auto v = find_number(json, "reverb_room")) c.reverb_room = static_cast<float>(*v);
    if (auto v = find_number(json, "reverb_damp")) c.reverb_damp = static_cast<float>(*v);
    if (auto v = find_number(json, "reverb_mode")) c.reverb_mode = static_cast<uint32_t>(*v);
    if (auto v = find_bool(json, "pitch_enabled")) c.pitch_enabled = *v;
    if (auto v = find_number(json, "pitch_semitones")) c.pitch_semitones = static_cast<float>(*v);
    if (auto v = find_bool(json, "limiter_enabled")) c.limiter_enabled = *v;
    if (auto v = find_number(json, "limiter_ceiling_db")) c.limiter_ceiling_db = static_cast<float>(*v);
    return c;
}

} // namespace

AudioEngine::~AudioEngine() {
    stop();
}

void AudioEngine::init_default_slots() {
    for (size_t i = 0; i < dsp::kDynamicMaxChannels; ++i) {
        dynamic_mixer_.set_mic_duck_target(i, i == 2);
        channels_[i].vad_endpoint_id.store(-1);
        channels_[i].occupied = false;
        channels_[i].stream_active.store(false, std::memory_order_relaxed);
        channels_[i].send_a1_rt.store(false, std::memory_order_relaxed);
        channels_[i].dsp_config = {};
        channels_[i].desired_input_id.clear();
        channels_[i].send_gains.fill(1.f);
        for (size_t b = 0; b < dsp::kDynamicMaxBuses; ++b)
            dynamic_mixer_.set_channel_send(i, b, false, 1.f);
        channels_[i].info = DynamicChannelInfo{};
        channels_[i].info.channel_id = static_cast<uint32_t>(i);
        channels_[i].pair_group.clear();
        channels_[i].pll_l.reset();
        channels_[i].leftover_count = 0;
        dynamic_mixer_.set_channel_active(i, false);
        dynamic_mixer_.set_channel_balance_gain(i, 1.0f);
    }

    // Slot 0: System / Master (All Unrouted Apps)
    {
        auto& sys = channels_[0];
        sys.occupied = true;
        sys.info.channel_id = 0;
        sys.info.name = "System";
        sys.info.source_type = "app_group";
        sys.info.color = "#6366F1";
        sys.info.is_system = true;
        sys.info.send_a1 = true;
        sys.info.send_b2 = true;
        sys.send_a1_rt.store(true, std::memory_order_relaxed);
        dynamic_mixer_.set_channel_active(0, true);
        dynamic_mixer_.set_channel_mix(0, 1.0f, false, false, 0.0f);
        dynamic_mixer_.set_channel_send(0, 0, true, 1.0f);
        dynamic_mixer_.set_channel_send(0, 3, true, 1.0f);
    }

    // Slot 1: Microphone (Hardware Input + DSP)
    {
        auto& mic = channels_[1];
        mic.occupied = true;
        mic.info.channel_id = 1;
        mic.info.name = "Microphone";
        mic.info.source_type = "hardware_input";
        mic.info.color = "#F59E0B";
        mic.info.is_system = false;
        mic.info.muted = true;
        mic.info.send_b1 = true;
        mic.info.send_b2 = true;
        dynamic_mixer_.set_channel_active(1, true);
        dynamic_mixer_.set_channel_mix(1, 1.0f, true, false, 0.0f);
        dynamic_mixer_.set_channel_send(1, 2, true, 1.0f);
        dynamic_mixer_.set_channel_send(1, 3, true, 1.0f);
    }

    // Slot 2: Game (Dedicated Virtual Channel)
    {
        auto& game = channels_[2];
        game.occupied = true;
        game.info.channel_id = 2;
        game.info.name = "Game";
        game.info.source_type = "app_group";
        game.info.color = "#10B981";
        game.info.is_system = false;
        game.info.send_a1 = true;
        game.info.send_b2 = true;
        game.send_a1_rt.store(true, std::memory_order_relaxed);
        dynamic_mixer_.set_channel_active(2, true);
        dynamic_mixer_.set_channel_mix(2, 1.0f, false, false, 0.0f);
        dynamic_mixer_.set_channel_send(2, 0, true, 1.0f);
        dynamic_mixer_.set_channel_send(2, 3, true, 1.0f);
    }

    // Slot 3: Chat (Dedicated Virtual Channel — Discord / Voice)
    {
        auto& chat = channels_[3];
        chat.occupied = true;
        chat.info.channel_id = 3;
        chat.info.name = "Chat";
        chat.info.source_type = "app_group";
        chat.info.color = "#38BDF8";
        chat.info.is_system = false;
        chat.info.send_a1 = true;
        chat.info.send_b2 = true;
        chat.send_a1_rt.store(true, std::memory_order_relaxed);
        dynamic_mixer_.set_channel_active(3, true);
        dynamic_mixer_.set_channel_mix(3, 1.0f, false, false, 0.0f);
        dynamic_mixer_.set_channel_send(3, 0, true, 1.0f);
        dynamic_mixer_.set_channel_send(3, 3, true, 1.0f);
    }

    // 4 Output Buses: A1, A2, B1, B2
    const char* bus_ids[4] = {"A1", "A2", "B1", "B2"};
    const char* bus_names[4] = {"Headphones", "Speakers", "Mic Out", "Stream Mix"};
    for (size_t b = 0; b < dsp::kDynamicMaxBuses; ++b) {
        buses_[b].desired_output_id.clear();
        buses_[b].info = OutputBusInfo{};
        buses_[b].info.bus_id = bus_ids[b];
        buses_[b].info.role = bus_ids[b];
        buses_[b].info.name = bus_names[b];
        buses_[b].pair_group.clear();
        buses_[b].stream_active.store(false, std::memory_order_relaxed);
        buses_[b].pll_l.reset();
        dynamic_mixer_.set_bus_mix(b, 1.0f, false);
    }
}

bool AudioEngine::start(void* shutdown_event, bool headless_test) {
    stop();
    shutdown_event_ = shutdown_event;
    headless_mode_ = headless_test;
    routing_rules_.reset_storage(headless_test);
    test_presets_.clear();
    last_recovery_check_ms_ = GetTickCount64();
    last_state_save_ms_ = last_recovery_check_ms_;
    state_dirty_.store(false, std::memory_order_relaxed);

    if (!headless_test) {
        (void)failsafe_.restore_if_needed();
    }

    for (size_t ch = 0; ch < dsp::kDynamicMaxChannels; ++ch) {
        ch_in_l_[ch].assign(kMasterTickFrames, 0.0f);
        ch_in_r_[ch].assign(kMasterTickFrames, 0.0f);
    }
    pll_in_l_.assign(4096, 0.0f);
    pll_in_r_.assign(4096, 0.0f);
    pll_out_l_.assign(4096, 0.0f);
    pll_out_r_.assign(4096, 0.0f);
    mic_mono_scratch_.assign(kMasterTickFrames, 0.0f);
    mic_mon_l_.assign(kMasterTickFrames, 0.0f);
    mic_mon_r_.assign(kMasterTickFrames, 0.0f);
    mic_bcast_l_.assign(kMasterTickFrames, 0.0f);
    mic_bcast_r_.assign(kMasterTickFrames, 0.0f);
    for (size_t b = 0; b < dsp::kDynamicMaxBuses; ++b) {
        bus_out_l_[b].assign(kMasterTickFrames, 0.0f);
        bus_out_r_[b].assign(kMasterTickFrames, 0.0f);
    }

    mic_pipeline_.prepare(48000.0, kMasterTickFrames);
    dynamic_mixer_.prepare(48000.0);
    spectrum_analyzer_.prepare(48000.0);
    mic_pipeline_.set_params(to_dsp_params(current_mic_cfg_));

    {
        std::lock_guard lock(state_mutex_);
        init_default_slots();
    }

    if (!headless_test) {
        launch_watchdog_if_present();
        setup_vad_bridge_if_installed();
        if (!load_persistent_state()) {
            (void)auto_setup_defaults();
        }
    }

    const std::wstring suffix = headless_test ? L".test." + std::to_wstring(GetCurrentProcessId()) : L"";
    if (!control_server_.start((ATRISWAVE_PIPE_NAME_W + suffix).c_str(), this)) {
        stop();
        return false;
    }

    if (!telemetry_.open((ATRISWAVE_TELEMETRY_SHM_NAME_W + suffix).c_str())) {
        stop();
        return false;
    }

    master_stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (master_stop_event_ == nullptr) {
        stop();
        return false;
    }

    engine_state_.store(ATRISWAVE_ENGINE_STATE_RUNNING, std::memory_order_release);

    master_running_.store(true, std::memory_order_release);
    master_thread_ = std::thread(&AudioEngine::master_clock_loop, this);

    return true;
}

void AudioEngine::stop() {
    if (!shutdown_event_ && !master_running_.load() && !master_stop_event_) return;
    control_server_.stop();
    if (!headless_mode_ && state_dirty_.exchange(false, std::memory_order_acq_rel)) {
        save_persistent_state();
    }
    engine_state_.store(ATRISWAVE_ENGINE_STATE_STOPPED, std::memory_order_release);
    master_running_.store(false, std::memory_order_release);
    if (master_stop_event_ != nullptr) {
        SetEvent(static_cast<HANDLE>(master_stop_event_));
    }
    if (master_thread_.joinable()) {
        master_thread_.join();
    }
    if (master_stop_event_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(master_stop_event_));
        master_stop_event_ = nullptr;
    }

    {
        std::lock_guard lock(state_mutex_);
        for (auto& ch : channels_) {
            ch.stream_active.store(false, std::memory_order_release);
            ch.vad_endpoint_id.store(-1, std::memory_order_release);
            ch.loopback_capture.stop();
            ch.capture_stream->close();
        }
        for (auto& bus : buses_) {
            bus.stream_active.store(false, std::memory_order_release);
            bus.render_stream->close();
        }
    }
    vad_b1_active_.store(false, std::memory_order_release);
    vad_b2_active_.store(false, std::memory_order_release);
    vad_client_.close();

    telemetry_.close();
    if (!headless_mode_) (void)failsafe_.restore_if_needed();
    if (watchdog_process_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(watchdog_process_));
        watchdog_process_ = nullptr;
    }
    shutdown_event_ = nullptr;
}

void AudioEngine::launch_watchdog_if_present() noexcept {
    wchar_t exe_path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return;
    }
    const std::filesystem::path watchdog_exe =
        std::filesystem::path(exe_path).parent_path() / L"AtrisWaveWatchdog.exe";
    std::error_code ec;
    if (!std::filesystem::exists(watchdog_exe, ec)) {
        return;
    }

    const std::wstring cmd =
        L"\"" + watchdog_exe.wstring() + L"\" --watch-pid " + std::to_wstring(GetCurrentProcessId());
    std::wstring cmd_mutable = cmd;

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(
            watchdog_exe.c_str(),
            cmd_mutable.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &si,
            &pi)) {
        CloseHandle(pi.hThread);
        watchdog_process_ = pi.hProcess;
    }
}

void AudioEngine::master_clock_loop() {
    MmcssGuard mmcss(L"Pro Audio");
    DenormalGuard denormal;

    HANDLE timer = CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
    if (timer == nullptr) {
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    if (timer != nullptr) {
        LARGE_INTEGER due{};
        due.QuadPart = -100000LL; // 10ms
        SetWaitableTimer(timer, &due, 10, nullptr, nullptr, FALSE);
    }

    HANDLE handles[2] = {
        static_cast<HANDLE>(master_stop_event_),
        timer
    };

    LARGE_INTEGER qpc_freq{};
    QueryPerformanceFrequency(&qpc_freq);
    const double inv_freq = (qpc_freq.QuadPart > 0) ? (1.0 / static_cast<double>(qpc_freq.QuadPart)) : 0.0;

    while (master_running_.load(std::memory_order_acquire)) {
        if (timer != nullptr) {
            const DWORD res = WaitForMultipleObjects(2, handles, FALSE, 100);
            if (res == WAIT_OBJECT_0) {
                break;
            }
        } else {
            if (WaitForSingleObject(static_cast<HANDLE>(master_stop_event_), 10) == WAIT_OBJECT_0) {
                break;
            }
        }
        LARGE_INTEGER t0{};
        LARGE_INTEGER t1{};
        QueryPerformanceCounter(&t0);
        process_master_tick(kMasterTickFrames);
        QueryPerformanceCounter(&t1);
        if (inv_freq > 0.0) {
            const double elapsed_s = static_cast<double>(t1.QuadPart - t0.QuadPart) * inv_freq;
            const float load_pct = std::clamp(static_cast<float>((elapsed_s / 0.010) * 100.0), 0.0f, 100.0f);
            const float prev = cpu_load_percent_.load(std::memory_order_relaxed);
            cpu_load_percent_.store(prev * 0.85f + load_pct * 0.15f, std::memory_order_relaxed);
        }
    }

    if (timer != nullptr) {
        CancelWaitableTimer(timer);
        CloseHandle(timer);
    }
}

void AudioEngine::process_master_tick(size_t frames) noexcept {
    std::array<const float*, dsp::kDynamicMaxChannels> in_l{};
    std::array<const float*, dsp::kDynamicMaxChannels> in_r{};

    for (size_t ch = 0; ch < dsp::kDynamicMaxChannels; ++ch) {
        const int32_t vad_ep = channels_[ch].vad_endpoint_id.load(std::memory_order_acquire);
        if (vad_ep >= 0 && vad_client_.is_open()) {
            uint32_t got = 0u;
            if (!vad_client_.read_render_pcm(
                static_cast<uint32_t>(vad_ep),
                vad_pcm_scratch_.data(),
                static_cast<uint32_t>(frames),
                got)) xrun_count_.fetch_add(1, std::memory_order_relaxed);
            for (size_t i = 0; i < got; ++i) {
                ch_in_l_[ch][i] = vad_pcm_scratch_[i * 2];
                ch_in_r_[ch][i] = vad_pcm_scratch_[i * 2 + 1];
            }
            for (size_t i = got; i < frames; ++i) {
                ch_in_l_[ch][i] = 0.0f;
                ch_in_r_[ch][i] = 0.0f;
            }
            in_l[ch] = ch_in_l_[ch].data();
            in_r[ch] = ch_in_r_[ch].data();
            continue;
        }

        if (!channels_[ch].stream_active.load(std::memory_order_acquire)) {
            continue;
        }
        auto& ring = channels_[ch].input_ring;
        const size_t avail = ring.available_read();
        const uint32_t ch_sr = channels_[ch].capture_sr.load(std::memory_order_relaxed);
        const size_t prime_frames = std::max<size_t>(ch_sr / 50u, 256u);

        if (!channels_[ch].primed.load(std::memory_order_acquire)) {
            if (avail < prime_frames) {
                std::fill_n(ch_in_l_[ch].data(), frames, 0.0f);
                std::fill_n(ch_in_r_[ch].data(), frames, 0.0f);
                continue;
            }
            channels_[ch].primed.store(true, std::memory_order_release);
        }

        const float target_fill =
            static_cast<float>(prime_frames + ch_sr / 100u) / static_cast<float>(ring.capacity());
        const float fill_ratio = static_cast<float>(avail) / static_cast<float>(ring.capacity());
        channels_[ch].pll_l.update_pll(fill_ratio, target_fill);

        size_t total_in = channels_[ch].leftover_count;
        for (size_t i = 0; i < total_in; ++i) {
            pll_in_l_[i] = channels_[ch].leftover_l[i];
            pll_in_r_[i] = channels_[ch].leftover_r[i];
        }

        const size_t needed_total =
            static_cast<size_t>(std::ceil(static_cast<double>(frames) * channels_[ch].pll_l.current_ratio())) + 4;
        const size_t to_pop = (needed_total > total_in)
            ? std::min({avail, needed_total - total_in, pll_in_l_.size() - total_in})
            : 0;

        for (size_t i = 0; i < to_pop; ++i) {
            StereoFrame f{};
            if (!ring.try_pop(f)) {
                f = StereoFrame{};
            }
            pll_in_l_[total_in + i] = f.l;
            pll_in_r_[total_in + i] = f.r;
        }
        total_in += to_pop;

        if (total_in > 0) {
            size_t produced = 0;
            const size_t consumed = channels_[ch].pll_l.process_stereo(
                pll_in_l_.data(),
                pll_in_r_.data(),
                total_in,
                ch_in_l_[ch].data(),
                ch_in_r_[ch].data(),
                frames,
                produced);
            const size_t rem = (total_in > consumed) ? std::min<size_t>(total_in - consumed, 64) : 0;
            for (size_t i = 0; i < rem; ++i) {
                channels_[ch].leftover_l[i] = pll_in_l_[consumed + i];
                channels_[ch].leftover_r[i] = pll_in_r_[consumed + i];
            }
            channels_[ch].leftover_count = rem;
            if (produced > 0) {
                channels_[ch].last_in_l = ch_in_l_[ch][produced - 1];
                channels_[ch].last_in_r = ch_in_r_[ch][produced - 1];
            }
            if (produced < frames) {
                const size_t decay_len = std::min<size_t>(frames - produced, 32);
                for (size_t k = 0; k < decay_len; ++k) {
                    const float att = 1.0f - static_cast<float>(k + 1) / static_cast<float>(decay_len);
                    ch_in_l_[ch][produced + k] = channels_[ch].last_in_l * att;
                    ch_in_r_[ch][produced + k] = channels_[ch].last_in_r * att;
                }
                for (size_t i = produced + decay_len; i < frames; ++i) {
                    ch_in_l_[ch][i] = 0.0f;
                    ch_in_r_[ch][i] = 0.0f;
                }
                channels_[ch].last_in_l = 0.0f;
                channels_[ch].last_in_r = 0.0f;
            }
        } else {
            const size_t decay_len = std::min<size_t>(frames, 32);
            for (size_t k = 0; k < decay_len; ++k) {
                const float att = 1.0f - static_cast<float>(k + 1) / static_cast<float>(decay_len);
                ch_in_l_[ch][k] = channels_[ch].last_in_l * att;
                ch_in_r_[ch][k] = channels_[ch].last_in_r * att;
            }
            for (size_t i = decay_len; i < frames; ++i) {
                ch_in_l_[ch][i] = 0.0f;
                ch_in_r_[ch][i] = 0.0f;
            }
            channels_[ch].last_in_l = 0.0f;
            channels_[ch].last_in_r = 0.0f;
        }

        if (ch == 1) {
            const auto input = mic_pipeline_.atomic_params().input_channel.load(std::memory_order_relaxed);
            for (size_t i = 0; i < frames; ++i) {
                mic_mono_scratch_[i] = dsp::MicPipeline::select_input(input, ch_in_l_[1][i], ch_in_r_[1][i]);
            }
            mic_pipeline_.process(
                mic_mono_scratch_.data(),
                mic_mon_l_.data(),
                mic_mon_r_.data(),
                mic_bcast_l_.data(),
                mic_bcast_r_.data(),
                frames);
            in_l[1] = mic_bcast_l_.data();
            in_r[1] = mic_bcast_r_.data();
        } else {
            in_l[ch] = ch_in_l_[ch].data();
            in_r[ch] = ch_in_r_[ch].data();
        }
    }

    if (spectrum_reset_pending_.exchange(false, std::memory_order_acq_rel)) {
        spectrum_analyzer_.reset();
    }
    const uint32_t spec_ch = spectrum_source_ch_.load(std::memory_order_relaxed);
    if (spec_ch < dsp::kDynamicMaxChannels && in_l[spec_ch] != nullptr) {
        spectrum_analyzer_.push_block(in_l[spec_ch], in_r[spec_ch], frames);
    }

    std::array<float*, dsp::kDynamicMaxBuses> out_l{};
    std::array<float*, dsp::kDynamicMaxBuses> out_r{};
    for (size_t b = 0; b < dsp::kDynamicMaxBuses; ++b) {
        out_l[b] = bus_out_l_[b].data();
        out_r[b] = bus_out_r_[b].data();
    }

    for (size_t b = 0; b < dsp::kDynamicMaxBuses; ++b) {
        std::fill_n(out_l[b], frames, 0.0f);
        std::fill_n(out_r[b], frames, 0.0f);
    }

    // Mix Soundboard polyphonic voices into A1, B1, B2
    soundboard_.mix_into_buses(
        bus_out_l_[0].data(), bus_out_r_[0].data(),
        bus_out_l_[2].data(), bus_out_r_[2].data(),
        bus_out_l_[3].data(), bus_out_r_[3].data(),
        frames);

    // Include every source before bus gain, mute, limiting and metering.
    const bool monitor = in_l[1] == mic_bcast_l_.data() &&
                         !channels_[1].send_a1_rt.load(std::memory_order_acquire);
    dynamic_mixer_.process(in_l, in_r, out_l, out_r, frames, true,
                           monitor ? mic_mon_l_.data() : nullptr,
                           monitor ? mic_mon_r_.data() : nullptr);

    for (size_t b = 0; b < dsp::kDynamicMaxBuses; ++b) {
        if (!buses_[b].stream_active.load(std::memory_order_acquire)) {
            continue;
        }
        auto& ring = buses_[b].output_ring;
        const uint32_t bus_sr = buses_[b].render_sr.load(std::memory_order_relaxed);
        const float target_fill =
            static_cast<float>(bus_sr / 40u) / static_cast<float>(ring.capacity());
        const float fill_ratio = static_cast<float>(ring.available_read()) / static_cast<float>(ring.capacity());
        buses_[b].pll_l.update_pll(fill_ratio, target_fill);

        size_t total_in = buses_[b].leftover_count;
        for (size_t i = 0; i < total_in; ++i) {
            pll_in_l_[i] = buses_[b].leftover_l[i];
            pll_in_r_[i] = buses_[b].leftover_r[i];
        }
        const size_t to_copy = std::min(frames, pll_in_l_.size() - total_in);
        std::copy_n(bus_out_l_[b].data(), to_copy, pll_in_l_.data() + total_in);
        std::copy_n(bus_out_r_[b].data(), to_copy, pll_in_r_.data() + total_in);
        total_in += to_copy;

        const size_t max_out = std::min<size_t>(
            pll_out_l_.size(),
            static_cast<size_t>(std::ceil(static_cast<double>(total_in) / buses_[b].pll_l.current_ratio())) + 4);
        size_t produced = 0;
        const size_t consumed = buses_[b].pll_l.process_stereo(
            pll_in_l_.data(),
            pll_in_r_.data(),
            total_in,
            pll_out_l_.data(),
            pll_out_r_.data(),
            max_out,
            produced);

        const size_t rem = (total_in > consumed) ? std::min<size_t>(total_in - consumed, 64) : 0;
        for (size_t i = 0; i < rem; ++i) {
            buses_[b].leftover_l[i] = pll_in_l_[consumed + i];
            buses_[b].leftover_r[i] = pll_in_r_[consumed + i];
        }
        buses_[b].leftover_count = rem;

        for (size_t i = 0; i < produced; ++i) {
            if (!ring.try_push(StereoFrame{pll_out_l_[i], pll_out_r_[i]})) {
                xrun_count_.fetch_add(1, std::memory_order_relaxed);
                break;
            }
        }
    }

    // Feed native AtrisWaveVAD capture endpoints directly:
    //   B1 (bus 2) -> Endpoint 1 ("AtrisWave Mic" for Discord/OBS)
    //   B2 (bus 3) -> Endpoint 2 ("AtrisWave Stream Mix" for OBS)
    if (vad_client_.is_open()) {
        if (vad_b1_active_.load(std::memory_order_acquire)) {
            for (size_t i = 0; i < frames; ++i) {
                vad_pcm_scratch_[i * 2] = bus_out_l_[2][i];
                vad_pcm_scratch_[i * 2 + 1] = bus_out_r_[2][i];
            }
            (void)vad_client_.write_capture_pcm(
                static_cast<uint32_t>(AtrisWaveVadEndpointId::MicOut),
                vad_pcm_scratch_.data(),
                static_cast<uint32_t>(frames));
        }
        if (vad_b2_active_.load(std::memory_order_acquire)) {
            for (size_t i = 0; i < frames; ++i) {
                vad_pcm_scratch_[i * 2] = bus_out_l_[3][i];
                vad_pcm_scratch_[i * 2 + 1] = bus_out_r_[3][i];
            }
            (void)vad_client_.write_capture_pcm(
                static_cast<uint32_t>(AtrisWaveVadEndpointId::StreamMix),
                vad_pcm_scratch_.data(),
                static_cast<uint32_t>(frames));
        }
    }

    master_tick_epoch_.fetch_add(1, std::memory_order_release);
}

void AudioEngine::wait_for_master_tick_quiesce() noexcept {
    if (!master_running_.load(std::memory_order_acquire)) {
        return;
    }
    const uint64_t start_epoch = master_tick_epoch_.load(std::memory_order_acquire);
    const uint64_t deadline = GetTickCount64() + 50;
    while (master_running_.load(std::memory_order_acquire)) {
        if (master_tick_epoch_.load(std::memory_order_acquire) != start_epoch) {
            break;
        }
        if (GetTickCount64() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void AudioEngine::publish_telemetry_tick() noexcept {
    if (!headless_mode_) {
        const uint64_t now_ms = GetTickCount64();
        if (now_ms - last_recovery_check_ms_ >= 2000) {
            last_recovery_check_ms_ = now_ms;
            try {
                check_invalidated_streams();
            } catch (...) {
            }
        }
        if (now_ms - last_state_save_ms_ >= 2000 &&
            state_dirty_.exchange(false, std::memory_order_acq_rel)) {
            last_state_save_ms_ = now_ms;
            try {
                save_persistent_state();
            } catch (...) {
            }
        }
    }

    if (!telemetry_.is_open()) {
        return;
    }

    TelemetrySnapshot snap{};
    snap.header.version = ATRISWAVE_TELEMETRY_VERSION;
    snap.header.sample_rate = sample_rate_.load(std::memory_order_relaxed);
    snap.header.buffer_frames = buffer_frames_.load(std::memory_order_relaxed);
    snap.header.engine_state = engine_state_.load(std::memory_order_acquire);
    snap.header.timestamp_qpc = TelemetryPublisher::query_qpc();
    snap.header.cpu_load_percent = cpu_load_percent_.load(std::memory_order_relaxed);
    snap.header.xrun_count = xrun_count_.load(std::memory_order_relaxed);
    snap.header.bus_count = ATRISWAVE_MAX_BUSES;
    snap.header.spectrum_bins = ATRISWAVE_SPECTRUM_BINS;

    uint32_t active_ch = 0;
    dynamic_mixer_.fill_telemetry(snap.channels, active_ch, snap.buses);
    snap.header.channel_count = active_ch;
    snap.channels[1].gain_reduction_db = mic_pipeline_.gain_reduction_db();
    spectrum_analyzer_.read_bins(snap.spectrum_db, ATRISWAVE_SPECTRUM_BINS);

    telemetry_.publish(snap, snap.spectrum_db);
}

int AudioEngine::bus_index_from_id(const std::string& bus_id) noexcept {
    if (bus_id == "A1" || bus_id == "a1") return 0;
    if (bus_id == "A2" || bus_id == "a2") return 1;
    if (bus_id == "B1" || bus_id == "b1") return 2;
    if (bus_id == "B2" || bus_id == "b2") return 3;
    return -1;
}

std::string AudioEngine::resolve_pair_group(const std::string& device_id) const {
    if (device_id.empty()) {
        return {};
    }
    const auto devices = audio::WasapiDeviceEnumerator::enumerate_devices(false);
    for (const auto& d : devices) {
        if (d.id == device_id) {
            return d.virtual_pair_group;
        }
    }
    return {};
}

bool AudioEngine::would_create_feedback_loop_locked(
    uint32_t /*ch_idx*/,
    const std::string& ch_device_id,
    const std::string& ch_pair_group,
    size_t /*bus_idx*/,
    const std::string& bus_device_id,
    const std::string& bus_pair_group) const {
    if (!ch_device_id.empty() && !bus_device_id.empty() && ch_device_id == bus_device_id) {
        return true;
    }
    if (!ch_pair_group.empty() && !bus_pair_group.empty() && ch_pair_group == bus_pair_group) {
        return true;
    }
    return false;
}

ControlServer::StatusSnapshot AudioEngine::get_status() {
    ControlServer::StatusSnapshot s{};
    s.engine_state = engine_state_.load(std::memory_order_acquire);
    s.sample_rate = sample_rate_.load(std::memory_order_relaxed);
    s.buffer_frames = buffer_frames_.load(std::memory_order_relaxed);
    std::lock_guard lock(state_mutex_);
    uint32_t count = 0;
    for (const auto& ch : channels_) {
        if (ch.occupied) ++count;
    }
    s.channel_count = count;
    return s;
}

void AudioEngine::on_shutdown() {
    if (shutdown_event_ != nullptr) {
        SetEvent(static_cast<HANDLE>(shutdown_event_));
    }
}

std::vector<audio::AudioDeviceInfo> AudioEngine::list_devices() {
    if (headless_mode_) return {};
    return audio::WasapiDeviceEnumerator::enumerate_devices(false);
}

std::vector<audio::AudioSessionInfo> AudioEngine::list_sessions() {
    if (headless_mode_) return {};
    return audio::AppRouter::list_sessions();
}

bool AudioEngine::set_channel(const ChannelConfig& cfg) {
    if (cfg.channel_id >= dsp::kDynamicMaxChannels) {
        return false;
    }
    std::lock_guard lock(state_mutex_);
    if (!channels_[cfg.channel_id].occupied) {
        return false;
    }
    channels_[cfg.channel_id].info.volume = cfg.volume;
    channels_[cfg.channel_id].info.muted = cfg.muted;
    channels_[cfg.channel_id].info.solo = cfg.solo;
    dynamic_mixer_.set_channel_mix(
        cfg.channel_id, cfg.volume, cfg.muted, cfg.solo, channels_[cfg.channel_id].info.pan);

    mark_state_dirty();
    if (!headless_mode_ && channels_[cfg.channel_id].info.source_type == "app_group") {
        for (const auto& proc : channels_[cfg.channel_id].info.bound_apps) {
            (void)audio::AppRouter::set_app_session_volume_mute(proc, cfg.volume, cfg.muted);
        }
    }
    return true;
}

MicDspConfig AudioEngine::get_mic_dsp() {
    std::lock_guard lock(config_mutex_);
    return current_mic_cfg_;
}

bool AudioEngine::set_mic_dsp(const MicDspConfig& cfg) {
    {
        std::lock_guard lock(config_mutex_);
        current_mic_cfg_ = cfg;
        mic_pipeline_.set_params(to_dsp_params(cfg));
        dynamic_mixer_.set_mic_duck_depth(cfg.ducking_enabled && !cfg.bypass_all ? cfg.ducking_depth_db : 0.0f);
    }
    mark_state_dirty();
    return true;
}

bool AudioEngine::select_devices(const std::string& input_id,
                                 const std::string& monitor_id,
                                 const std::string& output_id) {
    bool ok = true;
    if (!input_id.empty()) {
        ok = bind_channel_source(1, "hardware_input", input_id).ok && ok;
    }
    if (!monitor_id.empty()) {
        ok = bind_output_bus("A1", monitor_id, 1.0f, false).ok && ok;
    }
    if (!output_id.empty()) {
        ok = bind_output_bus("B1", output_id, 1.0f, false).ok && ok;
    }
    return ok;
}

bool AudioEngine::start_loopback_locked(uint32_t channel_id, uint32_t pid) {
    auto& ch = channels_[channel_id];
    if (ch.loopback_capture.is_running() && ch.loopback_capture.target_pid() == pid) {
        return true;
    }
    ch.stream_active.store(false, std::memory_order_release);
    wait_for_master_tick_quiesce();
    ch.loopback_capture.stop();
    ch.input_ring.reset();
    ch.pll_l.prepare(48000.0, 48000.0);
    ch.capture_sr.store(48000, std::memory_order_relaxed);
    ch.primed.store(false, std::memory_order_relaxed);
    ch.leftover_count = 0;
    ch.last_in_l = ch.last_in_r = 0.f;
    const bool ok = !headless_mode_ && ch.loopback_capture.start(
        pid, true, [this, channel_id](const float* data, uint32_t frames, uint32_t nch) {
            on_channel_loopback(channel_id, data, frames, nch);
        });
    ch.stream_active.store(ok, std::memory_order_release);
    return ok;
}

audio::RouteResult AudioEngine::route_app(uint32_t pid,
                                          const std::string& target_device_id,
                                          bool loopback_capture) {
    if (headless_mode_ || !pid) return {false, "unsupported", "No live target"};
    if (!loopback_capture) {
        return audio::AppRouter::route_app_to_device(pid, target_device_id);
    }
    // Reuse a running capture on repeated requests and release failed slots.
    {
        std::lock_guard lock(state_mutex_);
        for (const auto& ch : channels_) {
            if (ch.occupied && ch.loopback_capture.is_running() && ch.loopback_capture.target_pid() == pid) {
                return {true, "loopback_capture", "Process loopback capture active"};
            }
        }
    }
    const auto created = create_channel("Loopback " + std::to_string(pid), "process_loopback", {});
    if (!created.ok) return {false, "unsupported", created.error};
    {
        std::lock_guard stream_lock(stream_config_mutex_);
        std::lock_guard lock(state_mutex_);
        if (start_loopback_locked(created.channel_id, pid)) {
            return {true, "loopback_capture", "Process loopback capture active"};
        }
    }
    (void)delete_channel(created.channel_id);
    return {false, "unsupported", "Process loopback unavailable"};
}

bool AudioEngine::save_preset(const std::string& name) {
    MicDspConfig copy{};
    {
        std::lock_guard lock(config_mutex_);
        copy = current_mic_cfg_;
        if (headless_mode_) {
            if (name.empty()) return false;
            test_presets_[name] = copy;
            return true;
        }
    }
    return audio::ConfigStore::save_preset(name, serialize_mic_cfg_json(copy));
}

std::optional<MicDspConfig> AudioEngine::load_preset(const std::string& name) {
    if (headless_mode_) {
        MicDspConfig copy{};
        {
            std::lock_guard lock(config_mutex_);
            auto it = test_presets_.find(name);
            if (it == test_presets_.end()) return std::nullopt;
            copy = it->second;
        }
        (void)set_mic_dsp(copy);
        return copy;
    }
    const auto json = audio::ConfigStore::load_preset(name);
    if (!json.has_value()) {
        return std::nullopt;
    }
    const MicDspConfig cfg = parse_mic_cfg_json(*json);
    (void)set_mic_dsp(cfg);
    return cfg;
}

std::vector<std::string> AudioEngine::list_presets() {
    if (headless_mode_) {
        std::lock_guard lock(config_mutex_);
        std::vector<std::string> names;
        for (const auto& item : test_presets_) names.push_back(item.first);
        return names;
    }
    return audio::ConfigStore::list_presets();
}

audio::DriverStatus AudioEngine::get_driver_status() {
    if (headless_mode_) return {};
    auto status = audio::DriverBridge::probe_driver();
    if (status.driver_installed && !vad_client_.is_open()) {
        status.driver_installed = false;
        status.fallback_mode = "vad_endpoints_unavailable";
    }
    return status;
}

std::vector<audio::RoutingRule> AudioEngine::list_routing_rules() {
    return routing_rules_.list_rules();
}

ControlServer::RoutingRuleApplyResult AudioEngine::set_routing_rule(const audio::RoutingRule& rule) {
    ControlServer::RoutingRuleApplyResult result{};
    result.saved = routing_rules_.set_rule(rule);
    if (!result.saved || headless_mode_) {
        return result;
    }
    const auto sessions = audio::AppRouter::list_sessions();
    for (const auto& s : sessions) {
        if (!s.is_capture && _stricmp(s.process_name.c_str(), rule.process_name.c_str()) == 0) {
            const auto route_res = route_app(s.pid, rule.target_device_id, rule.loopback_capture);
            result.applied = route_res.ok;
            result.method = route_res.method;
            break;
        }
    }
    return result;
}

bool AudioEngine::delete_routing_rule(const std::string& process_name) {
    for (const auto& channel : list_channels()) {
        if (std::any_of(channel.bound_apps.begin(), channel.bound_apps.end(), [&](const auto& name) {
                return _stricmp(name.c_str(), process_name.c_str()) == 0;
            })) return unbind_app_from_channel(process_name, channel.channel_id).ok;
    }
    return routing_rules_.delete_rule(process_name);
}

uint32_t AudioEngine::apply_routing_rules() {
    if (headless_mode_) return 0;
    const auto rules = routing_rules_.list_rules();
    if (rules.empty()) {
        return 0;
    }
    const auto sessions = audio::AppRouter::list_sessions();
    uint32_t applied_count = 0;
    for (const auto& s : sessions) {
        if (s.is_capture) continue;
        for (const auto& r : rules) {
            if (_stricmp(s.process_name.c_str(), r.process_name.c_str()) == 0) {
                // Only reapply a rule to its original live slot. Reusing a deleted ID
                // must never move an app onto a different device.
                const auto channels = list_channels();
                const auto ch = std::find_if(channels.begin(), channels.end(), [&](const auto& item) {
                    return item.channel_id == r.channel_id && item.channel_id >= 2 &&
                        (r.loopback_capture ? item.source_type == "process_loopback"
                                            : !r.target_device_id.empty() && item.device_id == r.target_device_id);
                });
                if (ch == channels.end()) break;
                const auto res = bind_app_to_channel(r.process_name, r.channel_id);
                if (res.ok) {
                    ++applied_count;
                }
                break;
            }
        }
    }
    return applied_count;
}

std::vector<DynamicChannelInfo> AudioEngine::list_channels() {
    std::lock_guard lock(state_mutex_);
    std::vector<DynamicChannelInfo> out;
    for (const auto& ch : channels_) {
        if (ch.occupied) {
            out.push_back(ch.info);
            out.back().dsp_config = ch.dsp_config;
            out.back().source_ready = ch.stream_active.load(std::memory_order_acquire);
            out.back().chatmix = chatmix_balance_.load(std::memory_order_acquire);
        }
    }
    return out;
}

namespace {
bool is_duck_target(std::string_view name) {
    return name == "Game" || name == "Media" || name == "Oyun" || name == "Medya";
}
}

V2CommandResult AudioEngine::create_channel(const std::string& name,
                                            const std::string& source_type,
                                            const std::string& color) {
    return create_channel_at(name, source_type, color, UINT32_MAX);
}

V2CommandResult AudioEngine::create_channel_at(const std::string& name,
                                               const std::string& source_type,
                                               const std::string& color,
                                               uint32_t preferred_id, int32_t preferred_slot) {
    if (name.empty()) return {false, "invalid_name", 0};
    const std::string type = source_type.empty() ? "app_group" : source_type;
    const bool group = type == "app_group" || type == "virtual_endpoint";
    if (!group && type != "hardware_input" && type != "process_loopback") {
        return {false, "invalid_source_type", 0};
    }
    std::lock_guard stream_lock(stream_config_mutex_);
    uint32_t id = 4;
    int32_t slot = -1;
    {
        std::lock_guard lock(state_mutex_);
        for (; id < channels_.size(); ++id) {
            if (!channels_[id].occupied && (preferred_id == UINT32_MAX || preferred_id == id)) break;
        }
        if (id >= channels_.size()) return {false, "max_channels_reached", 0};
        if (group && vad_client_.is_open()) {
            if (preferred_slot >= 5 && preferred_slot < static_cast<int32_t>(ATRISWAVE_VAD_ENDPOINT_COUNT)) {
                if (std::any_of(channels_.begin(), channels_.end(), [&](const auto& ch) {
                        return ch.occupied && ch.vad_endpoint_id.load() == preferred_slot;
                    })) return {false, "virtual_endpoint_in_use", 0};
                slot = preferred_slot;
            } else {
                slot = allocate_vad_render_slot_locked(name);
            }
            if (slot < 0) return {false, "no_virtual_endpoint_available", 0};
        }
    }

    std::string device_id;
    if (slot >= 0) {
        const auto endpoint = static_cast<uint32_t>(slot);
        if (!vad_client_.set_endpoint_connected(endpoint, true)) {
            return {false, "virtual_endpoint_connect_failed", 0};
        }
        // The MMDevice notification can arrive after the jack state changes.
        for (int attempt = 0; attempt < 10; ++attempt) {
            if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            device_id = find_vad_mmdevice_id(endpoint);
            if (!device_id.empty()) break;
        }
        if (device_id.empty()) {
            if (slot >= 5) (void)vad_client_.set_endpoint_connected(endpoint, false);
            return {false, "virtual_endpoint_not_found", 0};
        }
    } else if (headless_mode_ && group) {
        device_id = "mock:channel-" + std::to_string(id);
    } else if (type == "virtual_endpoint") {
        return {false, "virtual_driver_unavailable", 0};
    }

    std::lock_guard lock(state_mutex_);
    auto& ch = channels_[id];
    ch.occupied = true;
    ch.pair_group.clear();
    ch.desired_input_id.clear();
    ch.dsp_config = ChannelDspConfig{};
    ch.dsp_config.channel_id = id;
    ch.send_gains.fill(1.f);
    ch.info = DynamicChannelInfo{};
    ch.info.channel_id = id;
    ch.info.name = name;
    ch.info.source_type = type;
    ch.info.color = color.empty() ? "#6366F1" : color;
    ch.info.echo_locked_a1_a2 = type == "process_loopback";
    ch.info.device_id = device_id;
    ch.info.send_a1 = !ch.info.echo_locked_a1_a2;
    ch.info.send_b2 = true;
    ch.send_a1_rt.store(ch.info.send_a1, std::memory_order_release);
    dynamic_mixer_.set_channel_mix(id, 1.f, false, false, 0.f);
    dynamic_mixer_.set_channel_balance_gain(id, 1.f);
    dynamic_mixer_.set_mic_duck_target(id, is_duck_target(name));
    dynamic_mixer_.set_channel_dsp(id, false, 30.f, 0.f, 500.f, 0.f, 2500.f, 0.f, 0.f,
                                   false, -18.f, 3.f, 0.f, -1, -12.f);
    dynamic_mixer_.set_channel_send(id, 0, ch.info.send_a1, 1.f);
    dynamic_mixer_.set_channel_send(id, 1, false, 1.f);
    dynamic_mixer_.set_channel_send(id, 2, false, 1.f);
    dynamic_mixer_.set_channel_send(id, 3, true, 1.f);
    dynamic_mixer_.set_channel_active(id, true);
    ch.vad_endpoint_id.store(slot, std::memory_order_release);
    ch.stream_active.store(slot >= 0, std::memory_order_release);
    mark_state_dirty();
    return {true, {}, id};
}

V2CommandResult AudioEngine::delete_channel(uint32_t channel_id) {
    if (channel_id < 4) return {false, "cannot_delete_system_channel", channel_id};
    if (channel_id >= channels_.size()) return {false, "invalid_channel_id", channel_id};

    std::lock_guard stream_lock(stream_config_mutex_);
    std::lock_guard lock(state_mutex_);
    auto& ch = channels_[channel_id];
    if (!ch.occupied) return {false, "channel_not_found", channel_id};
    for (const auto& proc : ch.info.bound_apps) {
        if (ch.info.source_type != "process_loopback" &&
            !route_process_instances_to_device(proc, channels_[0].info.device_id)) {
            return {false, "return_to_system_failed", channel_id};
        }
        if (routing_rules_.find_rule(proc) && !routing_rules_.delete_rule(proc)) {
            return {false, "routing_rule_delete_failed", channel_id};
        }
    }
    const int32_t slot = ch.vad_endpoint_id.exchange(-1, std::memory_order_acq_rel);
    ch.stream_active.store(false, std::memory_order_release);
    ch.active_capture.store(nullptr, std::memory_order_release);
    dynamic_mixer_.set_channel_active(channel_id, false);
    wait_for_master_tick_quiesce();
    ch.loopback_capture.stop();
    ch.capture_stream->close();
    ch.occupied = false;
    ch.info = DynamicChannelInfo{};
    ch.pair_group.clear();
    ch.desired_input_id.clear();
    mark_state_dirty();
    if (slot >= 5 && vad_client_.is_open()) {
        (void)vad_client_.set_endpoint_connected(static_cast<uint32_t>(slot), false);
    }
    return {true, {}, channel_id};
}

V2CommandResult AudioEngine::rename_channel(uint32_t channel_id, const std::string& name) {
    if (channel_id >= channels_.size() || name.empty()) return {false, "invalid_params", channel_id};
    std::lock_guard lock(state_mutex_);
    if (!channels_[channel_id].occupied) return {false, "channel_not_found", channel_id};
    channels_[channel_id].info.name = name;
    dynamic_mixer_.set_mic_duck_target(channel_id, channel_id == 2 || is_duck_target(name));
    mark_state_dirty();
    return {true, {}, channel_id};
}

V2CommandResult AudioEngine::bind_channel_source(uint32_t channel_id,
                                                 const std::string& source_type,
                                                 const std::string& device_id) {
    std::lock_guard stream_lock(stream_config_mutex_);
    return bind_input_locked(channel_id, source_type, device_id);
}

V2CommandResult AudioEngine::bind_input_locked(uint32_t channel_id,
                                               const std::string& source_type,
                                               const std::string& device_id) {
    if (channel_id >= channels_.size()) return {false, "invalid_channel_id", channel_id};
    if (source_type != "hardware_input" && source_type != "virtual_endpoint" && source_type != "app_group") {
        return {false, "invalid_source_type", channel_id};
    }
    std::lock_guard lock(state_mutex_);
    auto& ch = channels_[channel_id];
    if (!ch.occupied) return {false, "channel_not_found", channel_id};
    if (ch.vad_endpoint_id.load() >= 0) {
        if (ch.info.device_id == device_id && ch.info.source_type == source_type) return {true, {}, channel_id};
        return {false, "native_source_reserved", channel_id};
    }
    auto fail = [&](const char* error) -> V2CommandResult {
        // Never replace a working stream on a failed user selection. An
        // invalidated stream keeps its desired ID to survive an unplug.
        if (!headless_mode_ && !ch.capture_stream->is_running()) {
            ch.stream_active.store(false, std::memory_order_release);
            ch.info.device_id.clear();
            ch.desired_input_id = device_id;
        }
        return {false, error, channel_id};
    };
    const bool mock = headless_mode_ && device_id.starts_with("mock:");
    std::string pair;
    auto direction = audio::StreamDirection::Capture;
    if (!device_id.empty() && !mock) {
        if (headless_mode_) return {false, "input_device_not_found", channel_id};
        const auto devices = audio::WasapiDeviceEnumerator::enumerate_devices(false);
        const auto it = std::find_if(devices.begin(), devices.end(), [&](const auto& d) { return d.id == device_id; });
        if (it == devices.end()) return fail("input_device_not_found");
        if (it->is_capture && it->virtual_pair_group.starts_with("atriswave-vad-"))
            return {false, "feedback_loop_detected", channel_id};
        if (!it->is_capture && channel_id == 1) return {false, "microphone_requires_capture", channel_id};
        if (!it->is_capture) direction = audio::StreamDirection::Loopback;
        pair = it->virtual_pair_group;
    }
    const bool sends[] = {ch.info.send_a1, ch.info.send_a2, ch.info.send_b1, ch.info.send_b2};
    for (size_t b = 0; b < buses_.size(); ++b) {
        if (sends[b] && would_create_feedback_loop_locked(
                channel_id, device_id, pair, b, buses_[b].info.device_id, buses_[b].pair_group)) {
            return {false, "feedback_loop_detected", channel_id};
        }
    }
    if (ch.info.source_type != source_type || (!ch.info.bound_apps.empty() &&
            device_id != ch.info.device_id && device_id != ch.desired_input_id)) {
        return {false, "source_in_use", channel_id};
    }

    auto next = std::make_unique<audio::WasapiStream>();
    const bool live = !device_id.empty() && !mock;
    if (live) {
        if (!next->open(device_id, direction)) return fail("input_open_failed");
        if (!next->start([this, channel_id, token = next.get()](float* data, uint32_t frames, uint32_t nch) {
                if (channels_[channel_id].active_capture.load(std::memory_order_acquire) == token) {
                    on_channel_capture(channel_id, data, frames, nch);
                }
            })) return fail("input_start_failed");
    }

    ch.stream_active.store(false, std::memory_order_release);
    ch.active_capture.store(nullptr, std::memory_order_release);
    wait_for_master_tick_quiesce();
    ch.capture_stream = std::move(next);
    ch.info.device_id = device_id;
    ch.desired_input_id = device_id;
    ch.pair_group = pair;
    if (live) {
        const auto rate = ch.capture_stream->sample_rate();
        ch.pll_l.prepare(static_cast<double>(rate), 48000.0);
        ch.input_ring.reset();
        ch.leftover_count = 0;
        ch.last_in_l = ch.last_in_r = 0.f;
        ch.primed.store(false, std::memory_order_relaxed);
        ch.capture_sr.store(rate, std::memory_order_relaxed);
        ch.active_capture.store(ch.capture_stream.get(), std::memory_order_release);
        ch.stream_active.store(true, std::memory_order_release);
    }
    mark_state_dirty();
    return {true, {}, channel_id};
}

std::vector<OutputBusInfo> AudioEngine::list_output_buses() {
    std::lock_guard lock(state_mutex_);
    std::vector<OutputBusInfo> out;
    out.reserve(dsp::kDynamicMaxBuses);
    for (const auto& b : buses_) {
        out.push_back(b.info);
    }
    return out;
}

V2CommandResult AudioEngine::bind_output_bus(const std::string& bus_id,
                                             const std::string& device_id,
                                             float volume,
                                             bool muted) {
    const int idx = bus_index_from_id(bus_id);
    if (idx < 0) return {false, "invalid_bus_id", 0};
    std::lock_guard stream_lock(stream_config_mutex_);
    return bind_output_locked(static_cast<size_t>(idx), device_id, volume, muted);
}

V2CommandResult AudioEngine::bind_output_locked(size_t bus_idx, const std::string& device_id,
                                                float volume, bool muted) {
    std::lock_guard lock(state_mutex_);
    auto& bus = buses_[bus_idx];
    const auto gain = std::clamp(volume, 0.f, 2.f);
    const bool native_active = (bus_idx == 2 && vad_b1_active_.load()) ||
                               (bus_idx == 3 && vad_b2_active_.load());
    const bool healthy = native_active || bus.render_stream->is_running();
    auto update_mix = [&] {
        bus.info.volume = gain;
        bus.info.muted = muted;
        dynamic_mixer_.set_bus_mix(bus_idx, gain, muted);
        mark_state_dirty();
    };
    if (bus.info.device_id == device_id && !device_id.empty() && healthy) {
        update_mix();
        return {true, {}, 0};
    }
    auto fail = [&](const char* error) -> V2CommandResult {
        if (!headless_mode_ && !healthy) {
            bus.stream_active.store(false, std::memory_order_release);
            bus.info.active = false;
            bus.info.device_id.clear();
            bus.info.device_name.clear();
            bus.desired_output_id = device_id;
            bus.info.volume = gain;
            bus.info.muted = muted;
        }
        return {false, error, 0};
    };

    const bool mock = headless_mode_ && device_id.starts_with("mock:");
    bool native = false;
    audio::AudioDeviceInfo device{};
    if (!device_id.empty() && !mock) {
        if (headless_mode_) return {false, "output_device_not_found", 0};
        const auto devices = audio::WasapiDeviceEnumerator::enumerate_devices(false);
        const auto it = std::find_if(devices.begin(), devices.end(), [&](const auto& d) { return d.id == device_id; });
        if (it == devices.end()) return fail("output_device_not_found");
        device = *it;
        if (device.is_capture) {
            native = bus_idx >= 2 && vad_client_.is_open() &&
                     device_id == find_vad_mmdevice_id(static_cast<uint32_t>(bus_idx - 1));
            if (!native) return {false, "invalid_output_direction", 0};
        } else if (device.virtual_pair_group.starts_with("atriswave-vad-")) {
            // A render slot is a mixer input. Feeding it from an output bus
            // can create a loop through System, Game or Chat.
            return {false, "feedback_loop_detected", 0};
        }
    }
    for (uint32_t c = 0; c < channels_.size(); ++c) {
        const auto& ch = channels_[c];
        if (!ch.occupied) continue;
        const auto& ci = ch.info;
        const bool sends[] = {ci.send_a1, ci.send_a2, ci.send_b1, ci.send_b2};
        if (sends[bus_idx] && would_create_feedback_loop_locked(
                c, ci.device_id, ch.pair_group, bus_idx, device_id, device.virtual_pair_group)) {
            return {false, "feedback_loop_detected", c};
        }
    }

    const bool live = !device_id.empty() && !native && !mock;
    auto next = std::make_unique<audio::WasapiStream>();
    if (live) {
        if (!next->open(device_id, audio::StreamDirection::Render)) return fail("output_open_failed");
        if (!next->start([this, bus_idx, token = next.get()](float* data, uint32_t frames, uint32_t nch) {
                if (buses_[bus_idx].active_render.load(std::memory_order_acquire) == token) {
                    on_bus_render(bus_idx, data, frames, nch);
                } else {
                    std::fill_n(data, static_cast<size_t>(frames) * nch, 0.f);
                }
            })) return fail("output_start_failed");
    }

    bus.stream_active.store(false, std::memory_order_release);
    bus.active_render.store(nullptr, std::memory_order_release);
    if (bus_idx == 2) vad_b1_active_.store(false, std::memory_order_release);
    if (bus_idx == 3) vad_b2_active_.store(false, std::memory_order_release);
    wait_for_master_tick_quiesce();
    bus.render_stream = std::move(next);
    bus.desired_output_id = device_id;
    bus.info.device_id = device_id;
    bus.info.device_name = device.name;
    bus.info.is_virtual = device.is_virtual;
    bus.pair_group = device.virtual_pair_group;
    bus.info.active = live || native || mock;
    update_mix();
    if (native) {
        (bus_idx == 2 ? vad_b1_active_ : vad_b2_active_).store(true, std::memory_order_release);
    } else if (live) {
        const auto rate = bus.render_stream->sample_rate();
        bus.pll_l.prepare(48000.0, static_cast<double>(rate));
        bus.output_ring.reset();
        bus.leftover_count = 0;
        bus.last_out_l = bus.last_out_r = 0.f;
        bus.render_sr.store(rate, std::memory_order_relaxed);
        const auto prefill = std::min<size_t>(rate / 50u, 2048u);
        for (size_t i = 0; i < prefill; ++i) (void)bus.output_ring.try_push(StereoFrame{});
        bus.active_render.store(bus.render_stream.get(), std::memory_order_release);
        bus.stream_active.store(true, std::memory_order_release);
    }
    return {true, {}, 0};
}

OutputBusMixResult AudioEngine::set_output_bus_mix(const std::string& bus_id,
                                                   float volume,
                                                   bool muted) {
    const int b_idx = bus_index_from_id(bus_id);
    if (b_idx < 0) {
        return {false, bus_id, volume, muted, "invalid_bus_id"};
    }
    const size_t bus_idx = static_cast<size_t>(b_idx);
    const float clamped_vol = std::clamp(volume, 0.0f, 2.0f);

    std::string canonical_id;
    {
        std::lock_guard lock(state_mutex_);
        buses_[bus_idx].info.volume = clamped_vol;
        buses_[bus_idx].info.muted = muted;
        canonical_id = buses_[bus_idx].info.bus_id;
    }
    dynamic_mixer_.set_bus_mix(bus_idx, clamped_vol, muted);
    mark_state_dirty();
    return {true, canonical_id, clamped_vol, muted, {}};
}

V2CommandResult AudioEngine::set_channel_send(uint32_t channel_id,
                                              const std::string& bus_id,
                                              bool enabled,
                                              float send_gain) {
    if (channel_id >= dsp::kDynamicMaxChannels) {
        return {false, "invalid_channel_id", channel_id};
    }
    const int b_idx = bus_index_from_id(bus_id);
    if (b_idx < 0) {
        return {false, "invalid_bus_id", channel_id};
    }
    const size_t bus_idx = static_cast<size_t>(b_idx);

    std::lock_guard lock(state_mutex_);
    auto& ch = channels_[channel_id];
    if (!ch.occupied) {
        return {false, "channel_not_found", channel_id};
    }

    if (enabled && ch.info.source_type == "process_loopback" && (bus_idx == 0 || bus_idx == 1)) {
        return {false, "echo_lock_process_loopback", channel_id};
    }

    if (enabled && would_create_feedback_loop_locked(
                       channel_id,
                       ch.info.device_id,
                       ch.pair_group,
                       bus_idx,
                       buses_[bus_idx].info.device_id,
                       buses_[bus_idx].pair_group)) {
        return {false, "feedback_loop_detected", channel_id};
    }

    if (bus_idx == 0) {
        ch.info.send_a1 = enabled;
        ch.send_a1_rt.store(enabled, std::memory_order_release);
    }
    else if (bus_idx == 1) ch.info.send_a2 = enabled;
    else if (bus_idx == 2) ch.info.send_b1 = enabled;
    else if (bus_idx == 3) ch.info.send_b2 = enabled;

    send_gain = std::clamp(send_gain, 0.f, 2.f);
    dynamic_mixer_.set_channel_send(channel_id, bus_idx, enabled, send_gain);
    ch.send_gains[bus_idx] = send_gain;
    mark_state_dirty();
    return {true, {}, channel_id};
}

V2CommandResult AudioEngine::set_channel_dsp(const ChannelDspConfig& cfg) {
    if (cfg.channel_id >= dsp::kDynamicMaxChannels) {
        return {false, "invalid_channel_id", cfg.channel_id};
    }
    std::lock_guard lock(state_mutex_);
    if (!channels_[cfg.channel_id].occupied) {
        return {false, "channel_not_found", cfg.channel_id};
    }
    auto& info = channels_[cfg.channel_id].info;
    info.volume = cfg.volume;
    info.muted = cfg.muted;
    info.solo = cfg.solo;
    info.pan = cfg.pan;

    dynamic_mixer_.set_channel_mix(cfg.channel_id, cfg.volume, cfg.muted, cfg.solo, cfg.pan);
    auto& saved = channels_[cfg.channel_id].dsp_config;
    mark_state_dirty();
    if (cfg.mix_only) {
        saved.channel_id = cfg.channel_id;
        saved.volume = cfg.volume;
        saved.muted = cfg.muted;
        saved.solo = cfg.solo;
        saved.pan = cfg.pan;
        return {true, {}, cfg.channel_id};
    }
    saved = cfg;
    dynamic_mixer_.set_channel_dsp(
        cfg.channel_id,
        cfg.eq_enabled,
        cfg.eq_hpf_hz,
        cfg.eq_low_db,
        cfg.eq_mid1_hz,
        cfg.eq_mid1_db,
        cfg.eq_mid2_hz,
        cfg.eq_mid2_db,
        cfg.eq_high_db,
        cfg.comp_enabled,
        cfg.comp_threshold_db,
        cfg.comp_ratio,
        cfg.comp_makeup_db,
        cfg.duck_source_id,
        cfg.duck_depth_db);
    return {true, {}, cfg.channel_id};
}

V2CommandResult AudioEngine::bind_app_to_channel(const std::string& process_name,
                                                 uint32_t channel_id) {
    if (process_name.empty() || channel_id >= channels_.size()) {
        return {false, "invalid_params", channel_id};
    }
    std::lock_guard stream_lock(stream_config_mutex_);
    std::lock_guard lock(state_mutex_);
    auto& target = channels_[channel_id];
    if (!target.occupied) return {false, "channel_not_found", channel_id};
    const bool system = channel_id == 0;
    const bool loopback = target.info.source_type == "process_loopback";
    const auto& device = target.info.device_id;
    if (target.info.source_type == "hardware_input") return {false, "invalid_route_target", channel_id};
    if (!system && !loopback && device.empty()) return {false, "channel_device_unavailable", channel_id};

    const auto matches = [&](const std::string& name) {
        return _stricmp(name.c_str(), process_name.c_str()) == 0;
    };
    const auto previous = routing_rules_.find_rule(process_name);
    if (loopback) {
        if (!target.info.bound_apps.empty() && !matches(target.info.bound_apps.front())) {
            return {false, "loopback_channel_in_use", channel_id};
        }
        const auto sessions = list_sessions();
        const auto it = std::find_if(sessions.begin(), sessions.end(), [&](const auto& s) {
            return !s.is_capture && matches(s.process_name);
        });
        if (it == sessions.end()) return {false, "render_session_not_found", channel_id};
        if (!start_loopback_locked(channel_id, it->pid)) return {false, "loopback_start_failed", channel_id};
        // A process already routed into a virtual mixer input would be heard
        // twice. Release its prior render preference when moving to loopback.
        if (previous && !previous->loopback_capture && !route_process_instances_to_device(process_name, {})) {
            target.stream_active.store(false);
            target.loopback_capture.stop();
            return {false, "app_route_failed", channel_id};
        }
    } else if (!(system && previous && previous->loopback_capture) &&
               !route_process_instances_to_device(process_name, device)) {
        return {false, "app_route_failed", channel_id};
    }

    const bool saved = system ? (!previous || routing_rules_.delete_rule(process_name))
                              : routing_rules_.set_rule({process_name, channel_id, device, loopback});
    if (!saved) {
        if (loopback) {
            target.stream_active.store(false);
            target.loopback_capture.stop();
        }
        if (!loopback || (previous && !previous->loopback_capture)) {
            (void)route_process_instances_to_device(process_name, previous ? previous->target_device_id : "");
        }
        return {false, "routing_rule_save_failed", channel_id};
    }
    for (auto& ch : channels_) {
        if (!ch.occupied) continue;
        if (std::erase_if(ch.info.bound_apps, matches) && &ch != &target &&
            ch.info.source_type == "process_loopback") {
            ch.stream_active.store(false);
            ch.loopback_capture.stop();
        }
    }
    if (!system) target.info.bound_apps.push_back(process_name);
    mark_state_dirty();
    return {true, {}, channel_id};
}

V2CommandResult AudioEngine::unbind_app_from_channel(const std::string& process_name,
                                                     uint32_t channel_id) {
    {
        std::lock_guard lock(state_mutex_);
        if (channel_id >= channels_.size() || !channels_[channel_id].occupied) {
            return {false, "channel_not_found", channel_id};
        }
        const auto& apps = channels_[channel_id].info.bound_apps;
        if (std::none_of(apps.begin(), apps.end(), [&](const auto& app) {
                return _stricmp(process_name.c_str(), app.c_str()) == 0;
            })) return {false, "app_not_bound", channel_id};
    }
    auto result = bind_app_to_channel(process_name, 0);
    result.channel_id = channel_id;
    return result;
}

void AudioEngine::setup_vad_bridge_if_installed() {
    if (headless_mode_ || !vad_client_.open()) return;
    // The control device alone is insufficient. Only publish endpoints that
    // Windows actually exposes in the expected direction.
    std::array<std::string, 5> core;
    for (uint32_t i = 0; i < core.size(); ++i) {
        core[i] = find_vad_mmdevice_id(i);
        if (core[i].empty()) {
            vad_client_.close();
            return;
        }
    }
    const auto bind_native_input = [&](size_t channel, AtrisWaveVadEndpointId slot) {
        std::lock_guard lock(state_mutex_);
        auto& ch = channels_[channel];
        if (!ch.occupied) return;
        ch.info.device_id = core[static_cast<size_t>(slot)];
        ch.vad_endpoint_id.store(static_cast<int32_t>(slot), std::memory_order_release);
        ch.stream_active.store(true, std::memory_order_release);
    };
    bind_native_input(0, AtrisWaveVadEndpointId::System);
    bind_native_input(2, AtrisWaveVadEndpointId::Game);
    bind_native_input(3, AtrisWaveVadEndpointId::Chat);
    for (uint32_t endpoint = 1; endpoint <= 2; ++endpoint) {
        (void)bind_output_bus(endpoint == 1 ? "B1" : "B2", core[endpoint], 1.f, false);
    }
}

int32_t AudioEngine::allocate_vad_render_slot_locked(const std::string& channel_name) const {
    auto is_slot_used = [&](int32_t slot) {
        if (slot < 5) return true; // System, Mic, Mix, Game and Chat are reserved.
        for (const auto& ch : channels_) {
            if (ch.occupied && ch.vad_endpoint_id.load(std::memory_order_relaxed) == slot) {
                return true;
            }
        }
        return false;
    };

    std::string lower(channel_name);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    auto try_preferred = [&](int32_t slot) -> int32_t {
        return (!is_slot_used(slot)) ? slot : -1;
    };

    if (lower.find("media") != std::string::npos || lower.find("medya") != std::string::npos ||
        lower.find("music") != std::string::npos || lower.find("spotify") != std::string::npos) {
        if (const int32_t s = try_preferred(static_cast<int32_t>(AtrisWaveVadEndpointId::Media)); s >= 0) return s;
    }
    if (lower.find("aux") != std::string::npos || lower.find("browser") != std::string::npos) {
        if (const int32_t s = try_preferred(static_cast<int32_t>(AtrisWaveVadEndpointId::Aux)); s >= 0) return s;
    }

    for (int32_t slot = 5; slot < static_cast<int32_t>(ATRISWAVE_VAD_ENDPOINT_COUNT); ++slot) {
        if (!is_slot_used(slot)) {
            return slot;
        }
    }
    return -1;
}

std::string AudioEngine::find_vad_mmdevice_id(uint32_t endpoint_id) {
    static constexpr const char* kNames[ATRISWAVE_VAD_ENDPOINT_COUNT] = {
        "AtrisWave System",
        "AtrisWave Mic",
        "AtrisWave Stream Mix",
        "AtrisWave Game",
        "AtrisWave Chat",
        "AtrisWave Media",
        "AtrisWave Aux",
        "AtrisWave Ch 8",
        "AtrisWave Ch 9",
        "AtrisWave Ch 10",
        "AtrisWave Ch 11",
        "AtrisWave Ch 12",
        "AtrisWave Ch 13",
        "AtrisWave Ch 14",
        "AtrisWave Ch 15",
        "AtrisWave Ch 16"
    };
    if (endpoint_id >= ATRISWAVE_VAD_ENDPOINT_COUNT) {
        return {};
    }
    const bool want_capture = (endpoint_id == 1u || endpoint_id == 2u);
    std::string needle(kNames[endpoint_id]);
    std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    const auto devices = audio::WasapiDeviceEnumerator::enumerate_devices(false);
    for (const auto& d : devices) {
        if (d.is_capture != want_capture) {
            continue;
        }
        std::string lower(d.name);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (lower.find(needle) != std::string::npos) {
            return d.id;
        }
    }
    return {};
}

bool AudioEngine::route_process_instances_to_device(const std::string& process_name,
                                                    const std::string& target_device_id) {
    if (process_name.empty()) return false;
    if (headless_mode_) return target_device_id.empty() || target_device_id.starts_with("mock:");
    const auto sessions = audio::AppRouter::list_sessions(false);
    bool matched = false;
    for (const auto& s : sessions) {
        if (!s.is_capture && _stricmp(s.process_name.c_str(), process_name.c_str()) == 0) {
            if (!audio::AppRouter::route_app_to_device(s.pid, target_device_id).ok) return false;
            matched = true;
        }
    }
    // A closed app has no PID whose Windows preference can be reset. Report
    // failure rather than claiming its route changed.
    return matched;
}

V2CommandResult AudioEngine::set_chatmix(float balance) {
    const float clamped = std::clamp(balance, -1.0f, 1.0f);
    mark_state_dirty();
    chatmix_balance_.store(clamped, std::memory_order_release);

    // -1.0 = full Game / muted Chat, 0.0 = 100%/100%, +1.0 = muted Game / full Chat
    const float game_scale = (clamped <= 0.0f) ? 1.0f : std::max(0.0f, 1.0f - clamped);
    const float chat_scale = (clamped >= 0.0f) ? 1.0f : std::max(0.0f, 1.0f + clamped);

    std::lock_guard lock(state_mutex_);
    for (size_t i = 0; i < dsp::kDynamicMaxChannels; ++i) {
        if (!channels_[i].occupied) {
            continue;
        }
        const auto& name = channels_[i].info.name;
        if (i == 2 || _stricmp(name.c_str(), "Game") == 0) {
            dynamic_mixer_.set_channel_balance_gain(i, game_scale);
        } else if (i == 3 || _stricmp(name.c_str(), "Chat") == 0) {
            dynamic_mixer_.set_channel_balance_gain(i, chat_scale);
        }
    }
    return {true, {}, 0};
}

V2CommandResult AudioEngine::set_system_default_virtual(bool enabled) {
    if (headless_mode_) return {false, "headless", 0};
    if (!enabled) {
        if (!failsafe_.restore_if_needed()) return {false, "restore_defaults_failed", 0};
        return {true, {}, 0};
    }
    if (!vad_client_.is_open() || !buses_[0].stream_active.load() || !watchdog_process_ ||
        WaitForSingleObject(static_cast<HANDLE>(watchdog_process_), 0) != WAIT_TIMEOUT)
        return {false, "virtual_output_not_ready", 0};

    const std::string sys_id = find_vad_mmdevice_id(static_cast<uint32_t>(AtrisWaveVadEndpointId::System));
    if (sys_id.empty()) {
        return {false, "atriswave_system_endpoint_not_found", 0};
    }

    if (!failsafe_.arm_current_system_defaults(sys_id)) return {false, "snapshot_failed", 0};
    if (!audio::FailsafeWatchdog::set_system_default_endpoint(sys_id)) {
        (void)failsafe_.restore_if_needed();
        return {false, "set_default_endpoint_failed", 0};
    }
    return {true, {}, 0};
}

void AudioEngine::mark_state_dirty() noexcept {
    if (!headless_mode_ && !loading_state_.load(std::memory_order_acquire)) {
        state_dirty_.store(true, std::memory_order_release);
    }
}

void AudioEngine::auto_setup_missing_defaults(bool fill_a1, bool fill_mic, bool fill_b1) {
    if (headless_mode_ || (!fill_a1 && !fill_mic && !fill_b1)) {
        return;
    }
    const auto devices = audio::WasapiDeviceEnumerator::enumerate_devices(false);
    if (fill_a1) {
        const std::string default_render = audio::WasapiDeviceEnumerator::setup_endpoint(devices, false);
        if (!default_render.empty()) {
            (void)bind_output_bus("A1", default_render, 1.0f, false);
        }
    }
    if (fill_mic) {
        const std::string default_capture = audio::WasapiDeviceEnumerator::setup_endpoint(devices, true);
        if (!default_capture.empty()) {
            (void)bind_channel_source(1, "hardware_input", default_capture);
        }
    }
    if (fill_b1 && vad_client_.is_open()) {
        const auto id = find_vad_mmdevice_id(static_cast<uint32_t>(AtrisWaveVadEndpointId::MicOut));
        if (!id.empty()) (void)bind_output_bus("B1", id, 1.f, false);
    }
}

V2CommandResult AudioEngine::auto_setup_defaults() {
    if (headless_mode_) return {false, "headless", 0};
    auto_setup_missing_defaults(true, true, true);
    if (!buses_[0].stream_active.load()) return {false, "output_unavailable", 0};
    if (!channels_[1].stream_active.load()) return {false, "microphone_unavailable", 1};
    return {true, {}, 0};
}

void AudioEngine::check_invalidated_streams() {
    if (headless_mode_) return;
    // Serialize discovery and repair with user edits. A failed attempt leaves
    // desired_* intact for subsequent polls, even after stream_active drops.
    std::unique_lock stream_lock(stream_config_mutex_, std::try_to_lock);
    if (!stream_lock.owns_lock()) return;
    std::optional<std::vector<audio::AudioSessionInfo>> sessions;
    for (uint32_t c = 0; c < channels_.size(); ++c) {
        std::string type;
        std::string id;
        {
            std::lock_guard lock(state_mutex_);
            auto& ch = channels_[c];
            if (!ch.occupied || ch.vad_endpoint_id.load() >= 0) continue;
            if (ch.info.source_type == "process_loopback" && !ch.info.bound_apps.empty()) {
                if (!sessions) sessions = list_sessions();
                const auto it = std::find_if(sessions->begin(), sessions->end(), [&](const auto& s) {
                    return !s.is_capture && _stricmp(s.process_name.c_str(), ch.info.bound_apps.front().c_str()) == 0;
                });
                if (it == sessions->end() && ch.stream_active.exchange(false)) {
                    ch.loopback_capture.stop();
                }
                if (it != sessions->end() && (!ch.loopback_capture.is_running() ||
                        ch.loopback_capture.target_pid() != it->pid)) {
                    (void)start_loopback_locked(c, it->pid);
                }
                continue;
            }
            if (ch.desired_input_id.empty() || ch.capture_stream->is_running()) continue;
            type = ch.info.source_type;
            id = ch.desired_input_id;
        }
        (void)bind_input_locked(c, type, id);
    }
    for (size_t b = 0; b < buses_.size(); ++b) {
        std::string id;
        float volume;
        bool muted;
        {
            std::lock_guard lock(state_mutex_);
            const auto& bus = buses_[b];
            if (bus.desired_output_id.empty() || bus.render_stream->is_running() ||
                (b == 2 && vad_b1_active_.load()) || (b == 3 && vad_b2_active_.load())) continue;
            id = bus.desired_output_id;
            volume = bus.info.volume;
            muted = bus.info.muted;
        }
        (void)bind_output_locked(b, id, volume, muted);
    }
}

namespace {

std::optional<std::filesystem::path> engine_state_file_path() {
    PWSTR local_app_data = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) ||
        local_app_data == nullptr) {
        return std::nullopt;
    }
    std::filesystem::path p(local_app_data);
    CoTaskMemFree(local_app_data);
    p /= L"AtrisWave";
    p /= L"engine_state.json";
    return p;
}

} // namespace

void AudioEngine::save_persistent_state() const {
    const auto path_opt = engine_state_file_path();
    if (!path_opt.has_value()) {
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(path_opt->parent_path(), ec);
    if (ec) {
        return;
    }

    audio::MixerState state;
    {
        std::lock_guard lock(state_mutex_);
        for (size_t b = 0; b < buses_.size(); ++b) {
            state.buses[b] = buses_[b].info;
            if (state.buses[b].device_id.empty()) state.buses[b].device_id = buses_[b].desired_output_id;
        }
        for (const auto& ch : channels_) {
            if (!ch.occupied) continue;
            auto& saved = state.channels.emplace_back();
            saved.vad_slot = ch.vad_endpoint_id.load();
            saved.info = ch.info;
            saved.info.dsp_config = ch.dsp_config;
            saved.gains = ch.send_gains;
            if (saved.info.device_id.empty()) saved.info.device_id = ch.desired_input_id;
            if (ch.info.channel_id == 1) state.microphone = saved.info.device_id;
        }
        state.balance = chatmix_balance_.load();
    }
    {
        std::lock_guard lock(config_mutex_);
        state.mic_json = serialize_mic_cfg_json(current_mic_cfg_);
    }
    std::string encoded;
    try {
        encoded = audio::encode_state(state);
    } catch (...) {
        return; // Preserve the previous atomic snapshot on serialization failure.
    }

    std::filesystem::path tmp = *path_opt;
    tmp += L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return;
        }
        out << encoded;
        out.flush();
        if (!out.good()) {
            return;
        }
    }
    (void)MoveFileExW(tmp.c_str(), path_opt->c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool AudioEngine::load_persistent_state() {
    struct LoadingGuard {
        std::atomic<bool>& flag;
        explicit LoadingGuard(std::atomic<bool>& f) noexcept : flag(f) {
            flag.store(true, std::memory_order_release);
        }
        ~LoadingGuard() noexcept {
            flag.store(false, std::memory_order_release);
        }
    } loading_guard(loading_state_);

    const auto path_opt = engine_state_file_path();
    if (!path_opt.has_value()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(*path_opt, ec)) {
        return false;
    }
    std::ifstream in(*path_opt, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string json = ss.str();
    if (json.empty()) {
        return false;
    }

    const auto saved = audio::decode_state(json);
    if (!saved) return false;
    (void)set_mic_dsp(parse_mic_cfg_json(saved->mic_json));

    // Restore topology before the master thread starts. Keep the original IDs even
    // when the user has deleted an intermediate channel.
    for (const auto& entry : saved->channels) {
        const auto& c = entry.info;
        const auto id = c.channel_id;
        if (id >= 4) {
            if (!create_channel_at(c.name, c.source_type, c.color, id, entry.vad_slot).ok) continue;
        } else if (id >= 2 && c.name != channels_[id].info.name) {
            (void)rename_channel(id, c.name);
        }
        if (id != 1 && !c.device_id.empty() && channels_[id].vad_endpoint_id.load() < 0 &&
            (c.source_type == "hardware_input" || c.source_type == "app_group"))
            (void)bind_channel_source(id, c.source_type, c.device_id);
        (void)set_channel_dsp(c.dsp_config);
        const bool sends[]{c.send_a1, c.send_a2, c.send_b1, c.send_b2};
        for (size_t b = 0; b < buses_.size(); ++b)
            (void)set_channel_send(id, buses_[b].info.bus_id, sends[b], entry.gains[b]);
    }
    for (const auto& rule : routing_rules_.list_rules()) {
        if (rule.channel_id == 0 || rule.channel_id >= channels_.size()) continue;
        auto& ch = channels_[rule.channel_id];
        if (!ch.occupied || ch.info.source_type == "hardware_input") continue;
        if (rule.loopback_capture != (ch.info.source_type == "process_loopback")) continue;
        if (!rule.loopback_capture && (rule.target_device_id.empty() ||
            ch.info.device_id != rule.target_device_id)) continue;
        ch.info.bound_apps.push_back(rule.process_name);
    }
    (void)set_chatmix(saved->balance);
    if (!saved->microphone.empty())
        (void)bind_channel_source(1, "hardware_input", saved->microphone);
    for (size_t b = 0; b < buses_.size(); ++b) {
        const auto& bus = saved->buses[b];
        if (b >= 2 && !bus.device_id.empty() && bus.device_id != buses_[b].info.device_id)
            (void)bind_output_bus(bus.bus_id, "", bus.volume, bus.muted);
        // A legacy empty B bus was never an explicit request to disconnect VAD.
        if (b >= 2 && bus.device_id.empty() && saved->legacy) {
            (void)set_output_bus_mix(bus.bus_id, bus.volume, bus.muted);
        } else if (!bind_output_bus(bus.bus_id, bus.device_id, bus.volume, bus.muted).ok) {
            (void)set_output_bus_mix(bus.bus_id, bus.volume, bus.muted);
        }
    }
    // Never silently substitute a different microphone for an unplugged one.
    if (saved->legacy) auto_setup_missing_defaults(saved->buses[0].device_id.empty(),
                                                      saved->microphone.empty(), false);
    return true;
}

SoundboardPlayResult AudioEngine::play_soundboard(const std::string& path,
                                                  float gain,
                                                  bool send_a1,
                                                  bool send_b1,
                                                  bool send_b2,
                                                  bool loop) {
    dsp::SoundboardEngine::PlayRequest req{};
    req.wav_path = audio::utf8_to_wide(path);
    req.gain = gain;
    req.send_a1 = send_a1;
    req.send_b1 = send_b1;
    req.send_b2 = send_b2;
    req.loop = loop;
    const auto res = soundboard_.play(req);
    return {res.ok, res.slot, res.duration_ms};
}

bool AudioEngine::stop_soundboard(int slot) {
    soundboard_.stop(slot);
    return true;
}

SoundboardStatus AudioEngine::get_soundboard_status() {
    return {soundboard_.active_voices(), static_cast<uint32_t>(dsp::SoundboardEngine::kMaxVoices)};
}

V2CommandResult AudioEngine::set_spectrum_source(uint32_t channel_id) {
    if (channel_id >= dsp::kDynamicMaxChannels) {
        return {false, "invalid_channel_id", channel_id};
    }
    spectrum_source_ch_.store(channel_id, std::memory_order_release);
    spectrum_reset_pending_.store(true, std::memory_order_release);
    return {true, {}, channel_id};
}

void AudioEngine::on_channel_capture(uint32_t ch_idx,
                                     float* data,
                                     uint32_t frames,
                                     uint32_t channels) noexcept {
    if (data == nullptr || frames == 0 || channels == 0 || ch_idx >= dsp::kDynamicMaxChannels) {
        return;
    }
    auto& ring = channels_[ch_idx].input_ring;
    for (uint32_t i = 0; i < frames; ++i) {
        const float l = data[i * channels];
        const float r = (channels > 1) ? data[i * channels + 1] : l;
        if (!ring.try_push(StereoFrame{l, r})) {
            break;
        }
    }
}

void AudioEngine::on_channel_loopback(uint32_t ch_idx,
                                      const float* data,
                                      uint32_t frames,
                                      uint32_t channels) noexcept {
    if (data == nullptr || frames == 0 || channels == 0 || ch_idx >= dsp::kDynamicMaxChannels) {
        return;
    }
    auto& ring = channels_[ch_idx].input_ring;
    for (uint32_t i = 0; i < frames; ++i) {
        const float l = data[i * channels];
        const float r = (channels > 1) ? data[i * channels + 1] : l;
        if (!ring.try_push(StereoFrame{l, r})) {
            break;
        }
    }
}

void AudioEngine::on_bus_render(size_t bus_idx,
                                float* data,
                                uint32_t frames,
                                uint32_t channels) noexcept {
    if (data == nullptr || frames == 0 || channels == 0 || bus_idx >= dsp::kDynamicMaxBuses) {
        return;
    }
    auto& bus = buses_[bus_idx];
    auto& ring = bus.output_ring;
    for (uint32_t i = 0; i < frames; ++i) {
        StereoFrame f{};
        if (ring.try_pop(f)) {
            bus.last_out_l = f.l;
            bus.last_out_r = f.r;
        } else {
            bus.last_out_l *= 0.96f;
            bus.last_out_r *= 0.96f;
            f.l = bus.last_out_l;
            f.r = bus.last_out_r;
        }
        if (channels == 1) {
            data[i] = 0.5f * (f.l + f.r);
        } else {
            data[i * channels] = f.l;
            data[i * channels + 1] = f.r;
            for (uint32_t c = 2; c < channels; ++c) {
                data[i * channels + c] = 0.0f;
            }
        }
    }
}

} // namespace atriswave
