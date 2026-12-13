#include <windows.h>
#include <objbase.h>
#include <atriswave/audio/driver_bridge.hpp>
#include <atriswave/audio/wasapi_devices.hpp>
#include <atriswave/audio/wasapi_stream.hpp>
#include <atriswave/dsp/mic_pipeline.hpp>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>

using namespace atriswave::audio;
namespace {
constexpr std::array<const char*, 16> names{"System","Mic","Stream Mix","Game","Chat","Media","Aux",
    "Ch 8","Ch 9","Ch 10","Ch 11","Ch 12","Ch 13","Ch 14","Ch 15","Ch 16"};
static_assert(names.size() == ATRISWAVE_VAD_ENDPOINT_COUNT);
using Ids = std::array<std::string, names.size()>;
bool capture(unsigned i) { return i == 1 || i == 2; }

bool wait_mask(DriverBridgeClient& bridge, unsigned mask, Ids& ids) {
    for (int retry = 0; retry < 60; ++retry) {
        ids = {};
        unsigned active = 0;
        for (const auto& d : WasapiDeviceEnumerator::enumerate_devices(false)) {
            for (unsigned i = 0; i < names.size(); ++i) {
                if (capture(i) != d.is_capture ||
                    d.name.find(std::string("AtrisWave ") + names[i]) == std::string::npos) continue;
                if (!ids[i].empty() || d.id.empty()) return false;
                active |= 1u << i;
                ids[i] = d.id;
            }
        }
        AtrisWaveVadEndpointStateMask state{};
        if (!bridge.get_endpoint_states(state)) return false;
        if (active == mask && state.connected_mask == mask) return true;
        if (retry == 59) {
            std::cout << "Expected " << mask << " driver=" << state.connected_mask
                      << " WASAPI=" << active << std::endl;
            for (const auto& d : WasapiDeviceEnumerator::enumerate_devices(false))
                std::cout << d.name << std::endl;
        }
        Sleep(100);
    }
    return false;
}

struct Signal {
    uint64_t frames{};
    double energy{};
    unsigned crossings{};
    float previous{};
    bool finite{true};
    void add(const float* data, unsigned n) {
        for (unsigned i = 0; i < n; ++i) {
            const float x = data[2*i];
            finite &= std::isfinite(x) && std::isfinite(data[2*i+1]);
            energy += x*x;
            crossings += previous <= 0 && x > 0;
            previous = x;
        }
        frames += n;
    }
    bool check(unsigned hz) const {
        const double rms = std::sqrt(energy / std::max<uint64_t>(frames, 1));
        const double frequency = crossings * 48000.0 / std::max<uint64_t>(frames, 1);
        std::cout << " frames=" << frames << " rms=" << rms << " Hz=" << frequency;
        return finite && frames > 12000 && (hz ? rms > 0.0001 && std::abs(frequency-hz) < hz*0.18 : rms < 0.00001);
    }
};

float tone(unsigned frame, unsigned hz) {
    return static_cast<float>(0.04 * std::sin(2 * std::numbers::pi * hz * frame / 48000));
}

bool render_test(DriverBridgeClient& bridge, const Ids& ids, unsigned slot) {
    const unsigned hz = 400 + 100 * slot;
    unsigned pos = 0;
    WasapiStream stream;
    if (!stream.open(ids[slot], StreamDirection::Render) || stream.channels()!=2 ||
        stream.sample_rate()!=48000 || !stream.start([&](float* data, unsigned n, unsigned) {
            for (unsigned i=0; i<n; ++i) data[2*i]=data[2*i+1]=tone(pos++,hz);
        })) return false;
    Signal measured;
    std::array<float,4096> pcm{};
    const auto start = GetTickCount64();
    while (GetTickCount64()-start < 850) {
        unsigned n = 0;
        if (!bridge.read_render_pcm(slot,pcm.data(),2048,n) || n>2048) return false;
        if (GetTickCount64()-start > 180) measured.add(pcm.data(),n);
        Sleep(4);
    }
    stream.stop();
    return measured.check(hz);
}

// Send an artificial microphone through the production DSP to exactly one capture bus.
bool mic_test(DriverBridgeClient& bridge, const Ids& ids, unsigned target) {
    const unsigned hz = 700;
    auto mic = std::make_unique<atriswave::dsp::MicPipeline>();
    mic->prepare(48000,480);
    Signal measured[2];
    const auto start = GetTickCount64();
    WasapiStream streams[2];
    for (unsigned b=0; b<2; ++b) {
        auto& s=streams[b];
        if (!s.open(ids[b+1],StreamDirection::Capture) || s.channels()!=2 || s.sample_rate()!=48000 ||
            !s.start([&,b](float* data, unsigned n, unsigned) {
                if (GetTickCount64()-start>300) measured[b].add(data,n);
            })) return false;
    }
    std::array<float,480> mono{}, left{}, right{};
    std::array<float,960> pcm{}, silence{};
    unsigned pos=0;
    const auto begin = GetTickCount64();
    for (unsigned tick=0; tick<110; ++tick) {
        for (auto& x : mono) x=tone(pos++,hz);
        mic->process(mono.data(),nullptr,nullptr,left.data(),right.data(),480);
        for (unsigned i=0; i<480; ++i) { pcm[2*i]=left[i]; pcm[2*i+1]=right[i]; }
        for (unsigned b=1; b<=2; ++b)
            if (!bridge.write_capture_pcm(b,b==target ? pcm.data() : silence.data(),480)) return false;
        while (GetTickCount64()-begin < (tick+1)*10) Sleep(1);
    }
    for (auto& s : streams) s.stop();
    const bool first = measured[0].check(target==1 ? hz : 0);
    return measured[1].check(target==2 ? hz : 0) && first;
}

int run() {
    DriverBridgeClient bridge;
    if (!DriverBridge::probe_driver().driver_installed || !bridge.open()) {
        std::cout << "FAIL: native VAD missing or ABI mismatch. No fallback." << std::endl;
        return 2;
    }
    Ids ids;
    if (!wait_mask(bridge,31,ids)) return 3;
    bool ok=true;
    for (unsigned i=5;i<16;++i) ok &= bridge.set_endpoint_connected(i,true);
    if (wait_mask(bridge,65535,ids)) {
        for (unsigned i=0;i<16;++i) {
            std::cout << names[i] << std::flush;
            const bool pass=capture(i) ? mic_test(bridge,ids,i) : render_test(bridge,ids,i);
            std::cout << (pass ? " PASS" : " FAIL") << std::endl;
            ok &= pass;
        }
    } else ok=false;
    for (unsigned i=5;i<16;++i) ok &= bridge.set_endpoint_connected(i,false);
    ok &= wait_mask(bridge,31,ids);
    return ok ? 0 : 4;
}
}

int main(int argc, char** argv) {
    if (argc!=2 || std::string_view(argv[1])!="--isolated-guest") return 1;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    const int result=run();
    CoUninitialize();
    return result;
}
