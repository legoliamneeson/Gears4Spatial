#include "spatial.h"
#include <mmdeviceapi.h>
#include <spatialaudioclient.h>
#include <wrl/client.h>
#include <cstdio>
#include <xaudio2.h>
#include <xapo.h>
#include <MinHook.h>
#include <intrin.h>
#include <cstring>
#include <vector>
#include <mutex>
using Microsoft::WRL::ComPtr;

static SpatialOutput output;
static std::atomic<bool> enabled{false}, installed{false};
static std::atomic<DWORD> leaseDeadline{0};
static std::atomic<uint64_t> tapFrames{0}, sinkInits{0}, capturedSources{0};
static std::atomic<int> sinkResult{0};
static std::atomic<unsigned> masterChannels{8};
static std::atomic<HRESULT> lastError{S_OK};
static BYTE* gameBase = nullptr;
static thread_local bool insideSink = false;
static std::mutex control;
#include "capture_effect.h"

using CreateFn = HRESULT(STDMETHODCALLTYPE*)(IXAudio2*, IXAudio2SourceVoice**, const WAVEFORMATEX*, UINT32, float, IXAudio2VoiceCallback*, const XAUDIO2_VOICE_SENDS*, const XAUDIO2_EFFECT_CHAIN*);
static CreateFn originalCreate = nullptr;
static void* registerTarget = nullptr;
static thread_local BYTE* pendingSettings = nullptr;
static thread_local UINT32 savedSettings = 0;

static void FillFallbackMatrix(unsigned dstCh, std::vector<float>& matrix) {
    matrix.assign(static_cast<size_t>(Channels) * dstCh, 0.f);
    constexpr float kInvSqrt2 = 0.70710678f;
    if (dstCh == 2) {
        // ITU-R BS.775 7.1.4 -> 2.0 stereo downmix for Dolby Atmos for Headphones fallback.
        matrix[0 * Channels + 0] = 1.f;
        matrix[0 * Channels + 2] = kInvSqrt2;
        matrix[0 * Channels + 4] = kInvSqrt2;
        matrix[0 * Channels + 6] = kInvSqrt2;
        matrix[0 * Channels + 8] = kInvSqrt2;
        matrix[0 * Channels + 10] = 0.5f;

        matrix[1 * Channels + 1] = 1.f;
        matrix[1 * Channels + 2] = kInvSqrt2;
        matrix[1 * Channels + 5] = kInvSqrt2;
        matrix[1 * Channels + 7] = kInvSqrt2;
        matrix[1 * Channels + 9] = kInvSqrt2;
        matrix[1 * Channels + 11] = 0.5f;
    } else if (dstCh == 6) {
        // 7.1.4 -> 5.1 downmix (FL, FR, FC, LFE, BL, BR).
        for (unsigned c = 0; c < 6; c++) matrix[c * Channels + c] = 1.f;
        matrix[0 * Channels + 6] = 0.35f;
        matrix[1 * Channels + 7] = 0.35f;
        matrix[4 * Channels + 6] = kInvSqrt2;
        matrix[5 * Channels + 7] = kInvSqrt2;
        matrix[0 * Channels + 8] = 1.f;
        matrix[1 * Channels + 9] = 1.f;
        matrix[4 * Channels + 10] = 1.f;
        matrix[5 * Channels + 11] = 1.f;
    } else {
        // 7.1.4 -> 7.1 downmix (fold heights into their matching lower corners).
        for (unsigned c = 0; c < 8; c++) matrix[c * Channels + c] = 1.f;
        matrix[0 * Channels + 8] = 1.f;
        matrix[1 * Channels + 9] = 1.f;
        matrix[4 * Channels + 10] = 1.f;
        matrix[5 * Channels + 11] = 1.f;
    }
}

extern "C" __declspec(dllexport) int BridgeConfigureSettings(void* settings, IXAudio2MasteringVoice* master) {
    if (!enabled || !output.Healthy() || !settings || !master || static_cast<LONG>(leaseDeadline.load() - GetTickCount()) <= 0)
        return 0;
    XAUDIO2_VOICE_DETAILS details{};
    master->GetVoiceDetails(&details);
    DWORD mask = 0;
    const bool validChannels = (details.InputChannels == 8 || details.InputChannels == 6 || details.InputChannels == 2);
    if (!validChannels || details.InputSampleRate != 48000 || FAILED(master->GetChannelMask(&mask)) || mask == 0)
        return E_NOTIMPL;
    if (pendingSettings) return HRESULT_FROM_WIN32(ERROR_BUSY);
    masterChannels.store(details.InputChannels, std::memory_order_release);
    auto value = static_cast<BYTE*>(settings) + 4;
    std::memcpy(&savedSettings, value, 4);
    pendingSettings = value;
    // Wwise standard channel config: mask in bits 12+, type=1, count=12.
    // Restore the shared settings after initialization; the sink keeps its
    // own channel config. No on-disk game or bank data is changed.
    constexpr UINT32 layout = (0x2d63fu << 12) | 0x100u | 12u;
    std::memcpy(value, &layout, 4);
    insideSink = true;
    sinkInits++;
    return 0;
}

static void RestoreSettings() {
    if (pendingSettings) {
        std::memcpy(pendingSettings, &savedSettings, 4);
        pendingSettings = nullptr;
    }
    insideSink = false;
}

extern "C" __declspec(dllexport) void* BridgeRegisterTarget() { return registerTarget; }

static HRESULT STDMETHODCALLTYPE HookCreate(IXAudio2* engine, IXAudio2SourceVoice** voice, const WAVEFORMATEX* format, UINT32 flags, float ratio, IXAudio2VoiceCallback* callback, const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* effects) {
    if (!insideSink || !format || format->nChannels != Channels || format->nSamplesPerSec != 48000 || format->wBitsPerSample != 32 || effects) {
        const bool restore = insideSink;
        HRESULT hr = originalCreate(engine, voice, format, flags, ratio, callback, sends, effects);
        if (restore) RestoreSettings();
        return hr;
    }
    auto effect = new CaptureEffect();
    XAUDIO2_EFFECT_DESCRIPTOR descriptor{effect, TRUE, Channels};
    XAUDIO2_EFFECT_CHAIN chain{1, &descriptor};
    HRESULT hr = originalCreate(engine, voice, format, flags, ratio, callback, sends, &chain);
    effect->Release();
    RestoreSettings();
    sinkResult = SUCCEEDED(hr) ? 1 : 2;
    if (SUCCEEDED(hr)) {
        // XAudio2's default 12->N matrix discards the four height inputs.
        // Explicitly fold them into the mastering voice's channel layout for
        // the native fallback (8ch Home Theater, 6ch 5.1, or 2ch Headphones).
        unsigned dstCh = masterChannels.load(std::memory_order_acquire);
        if (dstCh != 2 && dstCh != 6 && dstCh != 8) dstCh = 8;
        std::vector<float> matrix;
        FillFallbackMatrix(dstCh, matrix);
        HRESULT mix = (*voice)->SetOutputMatrix(nullptr, Channels, dstCh, matrix.data());
        if (FAILED(mix)) {
            lastError = mix;
            enabled = false;
        }
    }
    if (SUCCEEDED(hr)) capturedSources++;
    else lastError = hr;
    return hr;
}

static HRESULT Install() {
    gameBase = reinterpret_cast<BYTE*>(GetModuleHandleW(L"GearGame.exe"));
    if (!gameBase) return E_FAIL;
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(gameBase);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(gameBase + dos->e_lfanew);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.TimeDateStamp != 0x5d155372 || nt->OptionalHeader.SizeOfImage != 0xab7cc00)
        return HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
    // This build's function actually starts PUSH RBX, PUSH RBP, PUSH RDI.
    const BYTE prefix[] = {0x40, 0x53, 0x55, 0x57, 0x48, 0x81, 0xec, 0x80, 0, 0, 0};
    if (std::memcmp(gameBase + 0x4f35390, prefix, sizeof(prefix))) return HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
    // Do not reconfigure a sink that already exists in a running session.
    void* current = nullptr;
    std::memcpy(&current, gameBase + 0x9103530, 8);
    if (current) return HRESULT_FROM_WIN32(ERROR_RETRY);
    HMODULE audio = GetModuleHandleW(L"XAudio2_9.dll");
    if (!audio) audio = LoadLibraryExW(L"XAudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!audio) return HRESULT_FROM_WIN32(GetLastError());
    // Resolve the interface method on this PC instead of assuming that a
    // system DLL's code offsets match the development machine.
    using MakeEngine = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
    auto make = reinterpret_cast<MakeEngine>(GetProcAddress(audio, "XAudio2Create"));
    if (!make) return E_NOINTERFACE;
    IXAudio2* probe = nullptr;
    HRESULT hr = make(&probe, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr)) return hr;
    void* createMethod = (*reinterpret_cast<void***>(probe))[5];
    registerTarget = (*reinterpret_cast<void***>(probe))[3];
    probe->Release();
    auto mh = MH_Initialize();
    if (mh != MH_OK) return E_FAIL;
    if (MH_CreateHook(createMethod, reinterpret_cast<void*>(&HookCreate), reinterpret_cast<void**>(&originalCreate)) != MH_OK) return E_FAIL;
    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) return E_FAIL;
    HMODULE pin = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&Install), &pin);
    installed = true;
    return S_OK;
}

extern "C" __declspec(dllexport) int BridgeHeartbeat() {
    leaseDeadline = GetTickCount() + 8000;
    return 0;
}

static DWORD WINAPI Watchdog(void*) {
    std::wstring iniPath = MixSettings::IniPath();
    uint64_t lastStamp = MixSettings::IniTimestamp(iniPath);
    unsigned ticks = 0;
    for (;;) {
        Sleep(200);
        if (enabled && (static_cast<LONG>(leaseDeadline.load() - GetTickCount()) <= 0 || !output.Healthy())) {
            std::lock_guard lock(control);
            enabled = false;
            output.Stop();
        }
        // Live SpatialAudio.ini hot-reload every ~600 ms (click-free via BedProcessor slewing).
        if (enabled && (++ticks % 3 == 0) && !iniPath.empty()) {
            uint64_t stamp = MixSettings::IniTimestamp(iniPath);
            if (stamp && stamp != lastStamp) {
                lastStamp = stamp;
                MixSettings updated;
                updated.Load(false);
                output.UpdateMix(updated);
            }
        }
    }
}

extern "C" __declspec(dllexport) int BridgeArm() {
    std::lock_guard lock(control);
    if (installed || output.running) return HRESULT_FROM_WIN32(ERROR_BUSY);
    BridgeHeartbeat();
    MixSettings initial;
    initial.Load(false);
    output.UpdateMix(initial);
    if (!output.Start()) {
        lastError = output.status.load();
        return output.status.load();
    }
    BridgeHeartbeat();
    HRESULT hr = Install();
    lastError = hr;
    if (FAILED(hr)) {
        output.Stop();
        return hr;
    }
    static HANDLE watchdog = CreateThread(nullptr, 0, Watchdog, nullptr, 0, nullptr);
    if (!watchdog) {
        output.Stop();
        return HRESULT_FROM_WIN32(GetLastError());
    }
    enabled = true;
    return S_OK;
}

extern "C" __declspec(dllexport) int BridgeStop() {
    std::lock_guard lock(control);
    enabled = false;
    output.Stop();
    return 0;
}

extern "C" __declspec(dllexport) const char* BridgeStatus() {
    static thread_local char result[49152];
    const bool spatialLive = output.active.load() || output.reconnecting.load();
    const bool hp = output.headphones.load();
    std::snprintf(result, sizeof(result),
        "{\"version\":\"gears4-0.2\",\"installed\":%s,\"enabled\":%s,\"spatial_active\":%s,\"reconnecting\":%s,\"headphones\":%s,\"master_channels\":%u,\"last_hresult\":\"0x%08lx\",\"stream_hresult\":\"0x%08lx\",\"sink_inits\":%llu,\"sink_result\":%d,\"captured_sources\":%llu,\"tap_frames\":%llu,\"render_frames\":%llu,\"underruns\":%llu,\"startup_underruns\":%llu,\"stream_restarts\":%llu,\"overflow_frames\":%llu,\"clipped_samples\":%llu,\"queued_frames\":%llu,\"peaks\":[%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f]}",
        installed ? "true" : "false",
        enabled ? "true" : "false",
        spatialLive ? "true" : "false",
        output.reconnecting ? "true" : "false",
        hp ? "true" : "false",
        masterChannels.load(),
        static_cast<unsigned long>(lastError.load()),
        static_cast<unsigned long>(output.status.load()),
        sinkInits.load(),
        sinkResult.load(),
        capturedSources.load(),
        tapFrames.load(),
        output.frames.load(),
        output.underruns.load(),
        output.startupUnderruns.load(),
        output.streamRestarts.load(),
        output.ring.overflows.load(),
        output.clipped.load(),
        output.ring.Queued(),
        output.peak[0].load(), output.peak[1].load(), output.peak[2].load(), output.peak[3].load(),
        output.peak[4].load(), output.peak[5].load(), output.peak[6].load(), output.peak[7].load(),
        output.peak[8].load(), output.peak[9].load(), output.peak[10].load(), output.peak[11].load());
    size_t end = std::strlen(result);
    if (end) std::snprintf(result + end - 1, sizeof(result) - end + 1, ",\"limited_frames\":%llu}", output.limitedFrames.load());
    if (output.SnapshotMix().diagnostics) {
        end = std::strlen(result);
        output.diagnostics.Append(result + end - 1, sizeof(result) - end + 1);
    }
    return result;
}

extern "C" __declspec(dllexport) int BridgeSelfTest() {
    if (GetModuleHandleW(L"GearGame.exe")) return E_ACCESSDENIED;
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return com;
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
    auto run = [&]() -> HRESULT {
        auto module = LoadLibraryExW(L"XAudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return E_FAIL;
        using MakeEngine = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
        auto make = reinterpret_cast<MakeEngine>(GetProcAddress(module, "XAudio2Create"));
        HRESULT hr = make(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR);
        if (FAILED(hr)) return hr;

        // 1) Test 8-channel mastering voice (Dolby Atmos for Home Theater)
        hr = engine->CreateMasteringVoice(&master, 8, 48000);
        if (FAILED(hr)) return hr;
        hr = master->SetVolume(0);
        if (FAILED(hr)) return hr;
        originalCreate = reinterpret_cast<CreateFn>((*reinterpret_cast<void***>(engine))[5]);
        masterChannels.store(8, std::memory_order_release);
        WAVEFORMATEXTENSIBLE format{};
        format.Format = {WAVE_FORMAT_EXTENSIBLE, Channels, 48000, 48000 * Channels * 4, Channels * 4, 32, 22};
        format.Samples.wValidBitsPerSample = 32;
        format.dwChannelMask = 0x2d63f;
        format.SubFormat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
        insideSink = true;
        hr = HookCreate(engine, &voice, &format.Format, 0, 2, nullptr, nullptr, nullptr);
        insideSink = false;
        if (FAILED(hr)) return hr;
        float matrix[Channels * 8]{};
        voice->GetOutputMatrix(nullptr, Channels, 8, matrix);
        for (unsigned c = 0; c < Channels; c++) {
            float gain = 0;
            for (unsigned d = 0; d < 8; d++) gain += std::abs(matrix[d * Channels + c]);
            std::printf("Native fallback source channel %u total gain %.4f\n", c, gain);
            if (gain == 0) return E_NOTIMPL;
        }
        output.running = true;
        output.active = true;
        output.heartbeat = GetTickCount();
        enabled = true;
        BridgeHeartbeat();
        UINT32 settings[2] = {0, 0x63f108};
        if (BridgeConfigureSettings(settings, master) != 0 || settings[1] != ((0x2d63fu << 12) | 0x100u | 12u) || !insideSink) return E_FAIL;
        RestoreSettings();
        if (settings[1] != 0x63f108 || insideSink) return E_FAIL;
        std::vector<float> samples(4800 * Channels);
        for (unsigned f = 0; f < 4800; f++)
            for (unsigned c = 0; c < Channels; c++)
                samples[f * Channels + c] = .001f * (c + 1) * std::sin(float(f) * 6.2831853f * 440.f / 48000.f);
        XAUDIO2_BUFFER buffer{};
        buffer.AudioBytes = static_cast<UINT32>(samples.size() * 4);
        buffer.pAudioData = reinterpret_cast<const BYTE*>(samples.data());
        buffer.LoopCount = XAUDIO2_LOOP_INFINITE;
        hr = voice->SubmitSourceBuffer(&buffer);
        if (FAILED(hr)) return hr;
        hr = voice->Start();
        if (FAILED(hr)) return hr;
        Sleep(100);
        voice->Stop();
        voice->FlushSourceBuffers();
        voice->DestroyVoice();
        voice = nullptr;
        std::vector<float> captured(8192 * Channels);
        unsigned n = output.ring.Pop(captured.data(), 8192);
        if (!n) return E_FAIL;
        for (unsigned c = 0; c < Channels; c++) {
            float peak = 0;
            for (unsigned f = 0; f < n; f++) peak = std::max(peak, std::abs(captured[f * Channels + c]));
            if (peak < .0005f * (c + 1)) return E_FAIL;
        }
        enabled = false;
        output.active = false;
        output.running = false;
        CaptureEffect effect;
        float input[Channels]{}, copy[Channels]{};
        for (unsigned c = 0; c < Channels; c++) input[c] = .01f * (c + 1);
        XAPO_PROCESS_BUFFER_PARAMETERS in{input, XAPO_BUFFER_VALID, 1}, out{copy, XAPO_BUFFER_SILENT, 0};
        effect.Process(1, &in, 1, &out, TRUE);
        for (unsigned c = 0; c < Channels; c++) if (copy[c] != input[c]) return E_FAIL;
        float overload[Channels]{};
        overload[0] = 2;
        overload[8] = 2;
        in = {overload, XAPO_BUFFER_VALID, 1};
        out = {copy, XAPO_BUFFER_SILENT, 0};
        effect.Process(1, &in, 1, &out, TRUE);
        if (std::abs(copy[0] + copy[8]) > .980001f) return E_FAIL;

        // 2) Test 2-channel mastering voice (Dolby Atmos for Headphones fallback)
        master->DestroyVoice();
        master = nullptr;
        hr = engine->CreateMasteringVoice(&master, 2, 48000);
        if (FAILED(hr)) return hr;
        hr = master->SetVolume(0);
        if (FAILED(hr)) return hr;
        output.running = true;
        output.active = true;
        output.heartbeat = GetTickCount();
        enabled = true;
        BridgeHeartbeat();
        UINT32 hpSettings[2] = {0, 0x3102};
        if (BridgeConfigureSettings(hpSettings, master) != 0 || hpSettings[1] != ((0x2d63fu << 12) | 0x100u | 12u) || masterChannels.load() != 2) return E_FAIL;
        hr = HookCreate(engine, &voice, &format.Format, 0, 2, nullptr, nullptr, nullptr);
        if (FAILED(hr)) return hr;
        float stereoMat[Channels * 2]{};
        voice->GetOutputMatrix(nullptr, Channels, 2, stereoMat);
        for (unsigned c = 0; c < Channels; c++) {
            if (c == 3) continue; // LFE excluded from stereo ITU downmix
            if (std::abs(stereoMat[c]) + std::abs(stereoMat[Channels + c]) < 0.4f) return E_FAIL;
        }
        voice->DestroyVoice();
        voice = nullptr;
        enabled = false;
        output.active = false;
        output.running = false;

        // 3) Verify BedProcessor 320 Hz Butterworth HPF rejects DC and passes 2 kHz, and suppresses ambience on Headphones.
        BedProcessor bp;
        MixSettings ms{};
        ms.ambience = 0.5f;
        std::vector<float> testBlk(960 * Channels, 0.f);
        for (unsigned f = 0; f < 960; f++) {
            testBlk[f * Channels + 6] = 1.0f; // pure DC on SL
            testBlk[f * Channels + 7] = std::sin(float(f) * 6.2831853f * 2000.f / 48000.f); // 2 kHz on SR
        }
        bp.Process(testBlk.data(), 960, ms, false);
        float dcTail = std::abs(testBlk[959 * Channels + 8]);
        float hfPeak = 0.f;
        for (unsigned f = 480; f < 960; f++) hfPeak = std::max(hfPeak, std::abs(testBlk[f * Channels + 9]));
        if (dcTail > 0.01f || hfPeak < 0.35f) return E_FAIL;

        // Headphones mode must keep synthesized ambience silent.
        bp.Reset();
        std::fill(testBlk.begin(), testBlk.end(), 0.f);
        for (unsigned f = 0; f < 480; f++)
            testBlk[f * Channels + 7] = std::sin(float(f) * 6.2831853f * 2000.f / 48000.f);
        bp.Process(testBlk.data(), 480, ms, true);
        for (unsigned f = 0; f < 480; f++)
            if (std::abs(testBlk[f * Channels + 9]) > 1e-6f) return E_FAIL;

        return S_OK;
    };
    HRESULT hr = run();
    enabled = false;
    output.active = false;
    output.running = false;
    if (voice) voice->DestroyVoice();
    if (master) master->DestroyVoice();
    if (engine) engine->Release();
    if (SUCCEEDED(com)) CoUninitialize();
    return hr;
}

extern "C" __declspec(dllexport) const char* BridgeQuery() {
    static thread_local char result[512];
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hr = com;
    unsigned mask = 0, dynamic = 0;
    auto query = [&]() -> HRESULT {
        if (FAILED(com) && com != RPC_E_CHANGED_MODE) return com;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<ISpatialAudioClient> client;
        HRESULT h = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&enumerator));
        if (FAILED(h)) return h;
        h = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
        if (FAILED(h)) h = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(h)) return h;
        h = device->Activate(__uuidof(ISpatialAudioClient), CLSCTX_INPROC_SERVER, nullptr, &client);
        if (FAILED(h)) return h;
        h = client->GetNativeStaticObjectTypeMask(reinterpret_cast<AudioObjectType*>(&mask));
        if (FAILED(h)) return h;
        h = client->GetMaxDynamicObjectCount(&dynamic);
        if (FAILED(h)) return h;
        WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 1, 48000, 192000, 4, 32, 0};
        return client->IsAudioObjectFormatSupported(&format);
    };
    hr = query();
    if (SUCCEEDED(com)) CoUninitialize();
    const bool hp = (dynamic >= 64u) || ((mask & 0x3C000u) != 0);
    std::snprintf(result, sizeof(result),
        "{\"query_hresult\":\"0x%08lx\",\"static_mask\":%u,\"max_dynamic_objects\":%u,\"detected_headphones\":%s}",
        static_cast<unsigned long>(hr), mask, dynamic, hp ? "true" : "false");
    return result;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
