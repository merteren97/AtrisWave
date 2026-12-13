#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include "atriswave/audio/com_utils.hpp"
#include <algorithm>
#include <cmath>
#include <array>
#include <memory>
#include "atriswave/dsp/mic_pipeline.hpp"
#include <complex>
#include <numbers>
#include <iostream>
#include <string_view>
#include "atriswave/audio/wasapi_devices.hpp"
#include "atriswave/audio/wasapi_stream.hpp"

using namespace atriswave::audio;

static void report_volume(const AudioDeviceInfo& d) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioEndpointVolume> volume;
    BOOL mute = FALSE;
    float level = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), enumerator.put_void()))
        && SUCCEEDED(enumerator->GetDevice(utf8_to_wide(d.id).c_str(), device.put()))
        && SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, volume.put_void()))
        && SUCCEEDED(volume->GetMute(&mute)) && SUCCEEDED(volume->GetMasterVolumeLevelScalar(&level))) {
        std::cout << " mute=" << mute << " volume=" << level;
    }
}

// Only aggregate statistics leave the callback. No monitoring or disk recording.
static bool probe(const AudioDeviceInfo& d) {
    uint64_t frames = 0;
    float peak = 0;
    bool finite = true;
    WasapiStream stream;
    auto mic = std::make_unique<atriswave::dsp::MicPipeline>();
    float left = 0, right = 0, processed = 0, monitor = 0;
    if (!stream.open(d.id, d.is_capture ? StreamDirection::Capture : StreamDirection::Render)) return false;
    if (d.is_capture) mic->prepare(stream.sample_rate(), 256);
    if (!stream.start([&](float* data, uint32_t n, uint32_t channels) {
            frames += n;
            const auto count = static_cast<size_t>(n) * channels;
            if (!d.is_capture) {
                std::fill_n(data, count, 0.f);
                return;
            }
            std::array<float, 256> mono{}, mon{}, broadcast{};
            for (uint32_t offset = 0; offset < n; offset += 256) {
                const auto len = std::min(256u, n - offset);
                for (uint32_t i = 0; i < len; ++i) {
                    const auto* frame = data + (offset + i) * channels;
                    const float r = channels > 1 ? frame[1] : frame[0];
                    left = std::max(left, std::abs(frame[0]));
                    right = std::max(right, std::abs(r));
                    mono[i] = mic->select_input(2, frame[0], r);
                }
                mic->process(mono.data(), mon.data(), nullptr, broadcast.data(), nullptr, len);
                for (uint32_t i = 0; i < len; ++i) {
                    finite &= std::isfinite(broadcast[i]) && std::isfinite(mon[i]);
                    processed = std::max(processed, std::abs(broadcast[i]));
                    monitor = std::max(monitor, std::abs(mon[i]));
                }
            }
            for (size_t i = 0; i < count; ++i) {
                finite &= std::isfinite(data[i]);
                peak = std::max(peak, std::abs(data[i]));
            }
        })) return false;
    Sleep(1200);
    stream.stop();
    std::cout << " frames=" << frames << " rate=" << stream.sample_rate()
              << " channels=" << stream.channels();
    if (d.is_capture) std::cout << " peak=" << peak << (peak == 0 ? " SILENT" : "");
    if (d.is_capture) std::cout << " L=" << left << " R=" << right << " dsp=" << processed << " monitor=" << monitor;
    return finite && monitor == 0 && (peak == 0 || processed > 0) && !stream.is_device_invalidated() && frames >= stream.sample_rate()
           && frames <= stream.sample_rate() * 3ULL / 2;
}

// Opt-in low-level stereo signal. Measure two Fourier bins per side in memory.
static bool stereo(const AudioDeviceInfo& d) {
    WasapiStream render, loop;
    if (!render.open(d.id, StreamDirection::Render) || render.channels() < 2 ||
        !loop.open(d.id, StreamDirection::Loopback) || loop.channels() < 2 ||
        render.sample_rate() != loop.sample_rate()) return false;
    const auto rate = render.sample_rate();
    const double omega[] = {2 * std::numbers::pi * 631 / rate, 2 * std::numbers::pi * 947 / rate};
    uint32_t sent = 0, received = 0;
    std::complex<double> bins[2][2]{};
    if (!loop.start([&](float* data, uint32_t n, uint32_t channels) {
        for (uint32_t i = 0; i < n; ++i, ++received) {
            for (int k = 0; k < 2; ++k) {
                const auto ref = std::polar(1., omega[k] * received);
                for (uint32_t c = 0; c < 2; ++c)
                    bins[c][k] += ref * static_cast<double>(data[i * channels + c]);
            }
        }
    })) return false;
    if (!render.start([&](float* data, uint32_t n, uint32_t channels) {
        std::fill_n(data, static_cast<size_t>(n) * channels, 0.f);
        for (uint32_t i = 0; i < n; ++i, ++sent) {
            if (sent < rate / 10 || sent >= rate / 2) continue;
            const auto ramp = std::min({sent - rate / 10, rate / 2 - sent, rate / 50});
            const auto gain = 0.003 * ramp / (rate / 50);
            for (uint32_t c = 0; c < 2; ++c)
                data[i * channels + c] = static_cast<float>(gain * std::sin(omega[c] * sent));
        }
    })) {
        loop.stop();
        return false;
    }
    Sleep(800);
    render.stop();
    loop.stop();
    bool ok = received >= rate / 2 && sent >= rate / 2;
    std::cout << " loopback_frames=" << received;
    for (int c = 0; c < 2; ++c) {
        const auto own = std::abs(bins[c][c]);
        const auto other = std::abs(bins[c][1-c]);
        std::cout << (c ? " R=" : " L=") << own << " cross=" << other;
        ok &= own > rate * 0.000005 && own > 10 * other;
    }
    return ok;
}

int main(int argc, char** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    const auto devices = WasapiDeviceEnumerator::enumerate_devices();
    bool ok = !devices.empty();
    bool tested = false;
    for (const auto& d : devices) {
        std::cout << (d.is_capture ? "IN " : "OUT ") << d.name
                  << (d.is_default ? " [default]" : "");
        report_volume(d);
        const bool tone = argc == 3 && std::string_view(argv[1]) == "--stereo";
        if (argc == 3 && (tone ? !d.is_capture : std::string_view(argv[1]) == "--probe") && argv[2][0]
            && d.name.find(argv[2]) != std::string::npos) {
            tested = true;
            const bool passed = tone ? stereo(d) : probe(d);
            std::cout << (passed ? " PASS" : " FAIL");
            ok &= passed;
        }
        std::cout << std::endl;
    }
    CoUninitialize();
    return ok && (argc == 1 || tested) ? 0 : 1;
}
