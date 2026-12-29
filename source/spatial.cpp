#include "spatial.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <spatialaudioclient.h>
#include <wrl/client.h>
#include <avrt.h>
#include <xmmintrin.h>
#include <pmmintrin.h>
#include <vector>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {
constexpr HRESULT kSptlResourcesInvalidated = static_cast<HRESULT>(0x88890105L);
constexpr unsigned kPrimeFrames = 960;      // 20 ms startup cushion (2 WASAPI quanta)
constexpr unsigned kSilentTrimAbove = 2400; // 50 ms: trim surplus during silent blocks
constexpr unsigned kForceTrimAbove = 6144;  // 128 ms: crossfaded catch-up after stall
constexpr unsigned kTargetDepth = 1440;     // 30 ms target depth after catch-up
constexpr unsigned kFadeFrames = 64;        // 1.33 ms click-free edge ramp

bool IsInvalidationError(HRESULT hr) noexcept {
    return hr == AUDCLNT_E_DEVICE_INVALIDATED ||
           hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
           hr == AUDCLNT_E_SERVICE_NOT_RUNNING ||
           hr == kSptlResourcesInvalidated;
}
} // namespace

void AudioRing::Push(const float* p, unsigned n, bool silent) noexcept {
    auto w = written.load(std::memory_order_relaxed), r = read.load(std::memory_order_acquire);
    if (n > Capacity - (w - r)) { overflows.fetch_add(n, std::memory_order_relaxed); return; }
    for (unsigned f = 0; f < n; f++) {
        float* dst = &data[((w + f) % Capacity) * Channels];
        if (silent) {
            std::fill_n(dst, Channels, 0.f);
        } else {
            const float* src = p + f * Channels;
            for (unsigned c = 0; c < Channels; c++) {
                float v = src[c];
                dst[c] = std::isfinite(v) ? v : 0.f;
            }
        }
    }
    written.store(w + n, std::memory_order_release);
    auto queued = w + n - r, previous = peakQueued.load(std::memory_order_relaxed);
    if (queued > previous) peakQueued.store(queued, std::memory_order_relaxed);
}

unsigned AudioRing::Pop(float* p, unsigned n, unsigned* depth) noexcept {
    auto r = read.load(std::memory_order_relaxed), w = written.load(std::memory_order_acquire);
    if (depth) *depth = static_cast<unsigned>(w - r);
    unsigned available = static_cast<unsigned>(std::min<uint64_t>(n, w - r));
    for (unsigned f = 0; f < available; f++)
        std::copy_n(&data[((r + f) % Capacity) * Channels], Channels, p + f * Channels);
    std::fill(p + available * Channels, p + n * Channels, 0.f);
    read.store(r + available, std::memory_order_release);
    return available;
}

void AudioRing::Skip(uint64_t frames) noexcept {
    auto r = read.load(std::memory_order_relaxed), w = written.load(std::memory_order_acquire);
    auto adv = std::min<uint64_t>(frames, w - r);
    read.store(r + adv, std::memory_order_release);
}

void AudioRing::Discard() noexcept {
    read.store(written.load(std::memory_order_acquire), std::memory_order_release);
}

bool SpatialOutput::Start() {
    if (running) return active;
    if (worker.joinable()) worker.join();
    ring.Discard();
    status = E_PENDING;
    reconnecting = false;
    running = true;
    worker = std::thread(&SpatialOutput::Run, this);
    for (int i = 0; i < 500 && status == E_PENDING; i++) Sleep(10);
    return status == S_OK;
}

void SpatialOutput::Stop() {
    running = false;
    if (worker.joinable()) worker.join();
    active = false;
    reconnecting = false;
}

void SpatialOutput::Run() {
    // Eliminate x64 denormal CPU spikes in IIR filters on the real-time audio thread.
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);

    // Preallocate outside the render loop; zero heap allocations while streaming.
    std::vector<float> block(8192 * Channels);
    std::vector<float> xfadeOld(kFadeFrames * Channels);
    LinkedLimiter limiter;
    BedProcessor bed;

    static constexpr AudioObjectType types[Channels] = {
        AudioObjectType_FrontLeft, AudioObjectType_FrontRight,
        AudioObjectType_FrontCenter, AudioObjectType_LowFrequency,
        AudioObjectType_BackLeft, AudioObjectType_BackRight,
        AudioObjectType_SideLeft, AudioObjectType_SideRight,
        AudioObjectType_TopFrontLeft, AudioObjectType_TopFrontRight,
        AudioObjectType_TopBackLeft, AudioObjectType_TopBackRight
    };
    unsigned wantMask = 0;
    for (auto t : types) wantMask |= static_cast<unsigned>(t);

    auto runSession = [&](bool& shouldRetry) -> HRESULT {
        shouldRetry = false;
        if (FAILED(com) && com != RPC_E_CHANGED_MODE) return com;
        if (!event) return HRESULT_FROM_WIN32(GetLastError());

        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        ComPtr<ISpatialAudioClient> client;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&en));
        if (FAILED(hr)) return hr;
        hr = en->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev);
        if (FAILED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        if (FAILED(hr)) return hr;
        hr = dev->Activate(__uuidof(ISpatialAudioClient), CLSCTX_INPROC_SERVER, nullptr, &client);
        if (FAILED(hr)) return hr;

        AudioObjectType nativeMask = AudioObjectType_None;
        UINT32 maxDyn = 0;
        hr = client->GetNativeStaticObjectTypeMask(&nativeMask);
        if (FAILED(hr)) return hr;
        if ((static_cast<unsigned>(nativeMask) & wantMask) != wantMask)
            return AUDCLNT_E_UNSUPPORTED_FORMAT;
        std::ignore = client->GetMaxDynamicObjectCount(&maxDyn);
        const bool detectedHp = (maxDyn >= 64u) || ((static_cast<unsigned>(nativeMask) & 0x3C000u) != 0);

        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = 1;
        fmt.nSamplesPerSec = 48000;
        fmt.nAvgBytesPerSec = 192000;
        fmt.nBlockAlign = 4;
        fmt.wBitsPerSample = 32;
        hr = client->IsAudioObjectFormatSupported(&fmt);
        if (hr != S_OK) return FAILED(hr) ? hr : AUDCLNT_E_UNSUPPORTED_FORMAT;

        SpatialAudioObjectRenderStreamActivationParams params{};
        params.ObjectFormat = &fmt;
        params.StaticObjectTypeMask = static_cast<AudioObjectType>(wantMask);
        params.Category = AudioCategory_GameEffects;
        params.EventHandle = event;
        PROPVARIANT pv{};
        pv.vt = VT_BLOB;
        pv.blob.cbSize = sizeof(params);
        pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
        ComPtr<ISpatialAudioObjectRenderStream> stream;
        hr = client->ActivateSpatialAudioStream(&pv, __uuidof(ISpatialAudioObjectRenderStream), &stream);
        if (FAILED(hr)) return hr;

        hr = stream->Start();
        if (FAILED(hr)) return hr;

        std::array<ComPtr<ISpatialAudioObject>, Channels> objects;
        std::array<float, Channels> lastSample{};
        bool hasStarted = false;
        bool primed = false;
        bool needFadeIn = true;
        unsigned consecutiveErrors = 0;
        bed.Reset();

        auto curMix = SnapshotMix();
        bool effHp = (curMix.outputMode == MixSettings::ModeHeadphones) ||
                     (curMix.outputMode == MixSettings::ModeAuto && detectedHp);
        headphones.store(effHp, std::memory_order_relaxed);

        reconnecting = false;
        status = S_OK;
        active = true;
        heartbeat = GetTickCount();
        HRESULT result = S_OK;

        while (running) {
            DWORD waited = WaitForSingleObject(event, 100);
            if (waited == WAIT_TIMEOUT) continue;
            if (waited != WAIT_OBJECT_0) { result = E_FAIL; break; }

            UINT32 dynamic = 0, n = 0;
            hr = stream->BeginUpdatingAudioObjects(&dynamic, &n);
            if (FAILED(hr)) {
                if (IsInvalidationError(hr) || ++consecutiveErrors >= 10) {
                    result = hr;
                    shouldRetry = true;
                    break;
                }
                continue;
            }
            consecutiveErrors = 0;

            if (n > 8192) {
                stream->EndUpdatingAudioObjects();
                result = E_UNEXPECTED;
                break;
            }

            curMix = SnapshotMix();
            effHp = (curMix.outputMode == MixSettings::ModeHeadphones) ||
                    (curMix.outputMode == MixSettings::ModeAuto && detectedHp);
            headphones.store(effHp, std::memory_order_relaxed);

            unsigned depth = static_cast<unsigned>(ring.Queued());
            unsigned got = 0;

            if (!primed) {
                if (depth >= kPrimeFrames) {
                    primed = true;
                    needFadeIn = true;
                }
            }

            if (primed) {
                if (depth > kForceTrimAbove && n > 0) {
                    // Click-free crossfaded catch-up after a loading screen / alt-tab stall.
                    const unsigned xf = std::min<unsigned>(kFadeFrames, n);
                    const unsigned oldGot = ring.Pop(xfadeOld.data(), xf);
                    const uint64_t qNow = ring.Queued();
                    if (qNow > kTargetDepth) ring.Skip(qNow - kTargetDepth);
                    got = ring.Pop(block.data(), n, &depth);
                    if (oldGot == xf && got >= xf) {
                        for (unsigned f = 0; f < xf; f++) {
                            const float a = static_cast<float>(f + 1) / static_cast<float>(xf + 1);
                            const float b = 1.f - a;
                            for (unsigned c = 0; c < Channels; c++) {
                                block[f * Channels + c] = xfadeOld[f * Channels + c] * b + block[f * Channels + c] * a;
                            }
                        }
                        needFadeIn = false;
                    } else {
                        needFadeIn = true;
                    }
                } else {
                    got = ring.Pop(block.data(), n, &depth);
                }

                // Silently reclaim small queue drift during pure-silence passages.
                if (got == n && depth > kSilentTrimAbove) {
                    float blkPeak = 0.f;
                    for (unsigned i = 0; i < n * Channels; i++)
                        blkPeak = std::max(blkPeak, std::abs(block[i]));
                    if (blkPeak < 1e-4f) {
                        const uint64_t qNow = ring.Queued();
                        if (qNow > kTargetDepth)
                            ring.Skip(std::min<uint64_t>(qNow - kTargetDepth, 480));
                    }
                }
            } else {
                std::fill_n(block.data(), static_cast<size_t>(n) * Channels, 0.f);
            }

            inputFrames += got;
            if (got > 0) hasStarted = true;
            if (got < n) {
                if (hasStarted) underruns++;
                else startupUnderruns++;
            }

            if (curMix.diagnostics)
                diagnostics.Observe(block.data(), n, got, depth, ring.overflows.load());

            if (got > 0 && needFadeIn) {
                const unsigned fi = std::min<unsigned>(got, kFadeFrames);
                for (unsigned f = 0; f < fi; f++) {
                    const float ramp = static_cast<float>(f + 1) / static_cast<float>(fi);
                    for (unsigned c = 0; c < Channels; c++) block[f * Channels + c] *= ramp;
                }
                needFadeIn = false;
            }

            if (got > 0) {
                for (unsigned c = 0; c < Channels; c++)
                    lastSample[c] = block[(got - 1) * Channels + c];
            }
            if (got < n) {
                // Click-free exponential tail decay instead of a hard zero-step pop.
                float maxTail = 0.f;
                for (unsigned c = 0; c < Channels; c++) {
                    float lv = lastSample[c];
                    for (unsigned f = got; f < n; f++) {
                        lv *= 0.94f;
                        block[f * Channels + c] = lv;
                    }
                    lastSample[c] = (std::abs(lv) < 1e-6f) ? 0.f : lv;
                    maxTail = std::max(maxTail, std::abs(lastSample[c]));
                }
                needFadeIn = true;
                if (got == 0 && maxTail < 1e-5f) primed = false;
            }

            bed.Process(block.data(), n, curMix, effHp);
            if (curMix.limiter)
                limitedFrames += limiter.Process(block.data(), n, curMix.ceiling);

            bool failed = false;
            for (unsigned c = 0; c < Channels; c++) {
                if (objects[c]) {
                    BOOL isActive = FALSE;
                    if (FAILED(objects[c]->IsActive(&isActive)) || !isActive) {
                        objects[c].Reset();
                    }
                }
                if (!objects[c]) {
                    hr = stream->ActivateSpatialAudioObject(types[c], &objects[c]);
                    if (FAILED(hr)) {
                        failed = true;
                        result = hr;
                        if (IsInvalidationError(hr)) shouldRetry = true;
                        break;
                    }
                }
                BYTE* bytes = nullptr;
                UINT32 count = 0;
                hr = objects[c]->GetBuffer(&bytes, &count);
                if (FAILED(hr) || !bytes || count < n * sizeof(float)) {
                    failed = true;
                    result = FAILED(hr) ? hr : E_UNEXPECTED;
                    if (IsInvalidationError(result)) shouldRetry = true;
                    objects[c].Reset();
                    break;
                }
                float* dst = reinterpret_cast<float*>(bytes);
                float largest = 0.f;
                for (unsigned f = 0; f < n; f++) {
                    float v = block[f * Channels + c];
                    if (!std::isfinite(v)) v = 0.f;
                    if (std::abs(v) > 0.985f) {
                        if (std::abs(v) > 1.f) clipped++;
                        v = SoftClipC1(v, 0.98f, 0.999f);
                    }
                    dst[f] = v;
                    largest = std::max(largest, std::abs(v));
                }
                float previous = peak[c].load(std::memory_order_relaxed);
                if (largest > previous) peak[c].store(largest, std::memory_order_relaxed);
            }
            hr = stream->EndUpdatingAudioObjects();
            if (failed || FAILED(hr)) {
                if (FAILED(hr)) {
                    result = hr;
                    if (IsInvalidationError(hr)) shouldRetry = true;
                }
                break;
            }
            frames += n;
            heartbeat = GetTickCount();
        }

        active = false;
        for (auto& obj : objects) {
            if (obj) {
                std::ignore = obj->SetEndOfStream(0);
                obj.Reset();
            }
        }
        stream->Stop();
        return result;
    };

    HRESULT hr = E_FAIL;
    unsigned retries = 0;
    while (running) {
        bool shouldRetry = false;
        hr = runSession(shouldRetry);
        if (!running || !shouldRetry || retries >= 6) break;
        retries++;
        streamRestarts++;
        reconnecting = true;
        reconnectDeadline = GetTickCount() + 4000;
        heartbeat = GetTickCount();
        ring.Discard();
        for (int wait = 0; wait < 30 && running; ++wait) Sleep(10);
    }

    active = false;
    reconnecting = false;
    running = false;
    if (FAILED(hr) || status == E_PENDING) status = hr;
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (event) CloseHandle(event);
    if (SUCCEEDED(com)) CoUninitialize();
}
