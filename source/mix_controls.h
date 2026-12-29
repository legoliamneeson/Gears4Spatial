#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstdint>
#include <string>

extern "C" IMAGE_DOS_HEADER __ImageBase;

struct MixSettings {
    static constexpr int ModeAuto = 0;
    static constexpr int ModeHomeTheater = 1;
    static constexpr int ModeHeadphones = 2;

    float front = 1.f, rear = 1.f, ambience = 0.f, center = 0.f;
    float bedGain = 1.f, centerGain = 1.f, lfeGain = 1.f;
    float smoothingMs = 25.f, playerRadius = 0.f, ceiling = 0.98f;
    unsigned objectLimit = 0;
    int outputMode = ModeAuto;
    bool limiter = true, diagnostics = false;

    static std::wstring IniPath() {
        wchar_t file[32768]{};
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&__ImageBase), &module)) return {};
        DWORD count = GetModuleFileNameW(module, file, 32768);
        if (!count || count >= 32768) return {};
        std::wstring path(file, count);
        auto slash = path.find_last_of(L"\\/");
        if (slash == std::wstring::npos) return {};
        path.resize(slash + 1);
        path += L"SpatialAudio.ini";
        return path;
    }

    static uint64_t IniTimestamp(const std::wstring& path) {
        if (path.empty()) return 0;
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
        return (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
    }

    void Load(bool positioned) {
        std::wstring path = IniPath();
        if (path.empty()) return;
        auto readRange = [&](const wchar_t* key, float fallback, float low, float high) {
            wchar_t raw[64]{};
            auto n = GetPrivateProfileStringW(L"SpatialAudio", key, L"", raw, 64, path.c_str());
            if (!n || n >= 63) return fallback;
            char buf[64]{};
            for (unsigned i = 0; i < n; i++) buf[i] = static_cast<char>(raw[i]);
            float value = 0.f;
            auto result = std::from_chars(buf, buf + n, value);
            return result.ec == std::errc{} && result.ptr == buf + n && std::isfinite(value)
                ? std::clamp(value, low, high) : fallback;
        };
        auto read = [&](const wchar_t* key, float fallback, float high) {
            return readRange(key, fallback, 0.f, high);
        };
        auto dbToLin = [](float db) { return std::pow(10.f, db / 20.f); };

        diagnostics = read(L"Diagnostics", 0.f, 1.f) != 0.f;
        float height = read(L"HeightGain", 1.f, 2.f);
        front = height * read(L"FrontHeightGain", 1.f, 2.f);
        rear = height * read(L"RearHeightGain", 1.f, 2.f);
        ambience = read(L"HeightAmbience", 0.f, 1.f);
        center = read(L"CenterFill", 0.f, 0.6f);
        bedGain = dbToLin(readRange(L"BedGainDb", 0.f, -12.f, 12.f));
        centerGain = dbToLin(readRange(L"CenterGainDb", 0.f, -12.f, 12.f));
        lfeGain = dbToLin(readRange(L"LfeGainDb", 0.f, -12.f, 12.f));
        smoothingMs = read(L"PositionSmoothingMs", 25.f, 150.f);
        playerRadius = read(L"PlayerRadius", 0.f, 100.f);
        limiter = read(L"PeakLimiter", 1.f, 1.f) != 0.f;
        ceiling = std::max(0.25f, read(L"LimiterCeiling", 0.98f, 1.f));
        objectLimit = positioned && read(L"DynamicObjects", 0.f, 1.f)
            ? static_cast<unsigned>(read(L"MaxDynamicObjects", 32.f, 32.f)) : 0u;

        wchar_t modeRaw[64]{};
        GetPrivateProfileStringW(L"SpatialAudio", L"OutputMode", L"Auto", modeRaw, 64, path.c_str());
        if (_wcsicmp(modeRaw, L"Headphones") == 0 || _wcsicmp(modeRaw, L"Headphone") == 0 || wcscmp(modeRaw, L"2") == 0)
            outputMode = ModeHeadphones;
        else if (_wcsicmp(modeRaw, L"HomeTheater") == 0 || _wcsicmp(modeRaw, L"Speakers") == 0 || wcscmp(modeRaw, L"1") == 0)
            outputMode = ModeHomeTheater;
        else
            outputMode = ModeAuto;
    }
};

// Envelope followers and 2nd-order Butterworth 320 Hz HPF run at 48 kHz.
// Fast ducking and slow recovery keep native center/height events in front of
// synthesized ambience; smooth per-sample parameter slewing keeps live INI
// hot-reloads completely click-free.
struct BedProcessor {
    // 2nd-order Butterworth HPF @ 320 Hz / 48 kHz (12 dB/oct, clean air without vocal/bass mud)
    double hpfZ1[4]{}, hpfZ2[4]{};
    float heightEnvelope = 0.f, centerEnvelope = 0.f;
    float curFront = 1.f, curRear = 1.f, curAmbience = 0.f, curCenter = 0.f;
    float curBed = 1.f, curCenterGain = 1.f, curLfeGain = 1.f;
    bool initialized = false;

    void Reset() noexcept {
        for (int c = 0; c < 4; ++c) { hpfZ1[c] = 0.0; hpfZ2[c] = 0.0; }
        heightEnvelope = 0.f;
        centerEnvelope = 0.f;
        initialized = false;
    }

    void Process(float* block, unsigned frames, const MixSettings& mix, bool headphones = false) noexcept {
        constexpr double b0 =  0.9708150393215836;
        constexpr double b1 = -1.9416300786431673;
        constexpr double b2 =  0.9708150393215836;
        constexpr double a1 = -1.9407781337209493;
        constexpr double a2 =  0.9424820235653852;
        constexpr float kSlew = 0.0014f; // ~15 ms @ 48 kHz for click-free hot-reload

        const float tgtFront = mix.front;
        const float tgtRear = mix.rear;
        // On Dolby Atmos for Headphones, disable synthesized speaker ambience and
        // phantom center fill so native 7.1.4 binaural imaging stays uncolored.
        const float tgtAmbience = headphones ? 0.f : mix.ambience;
        const float tgtCenter = headphones ? 0.f : mix.center;
        const float tgtBed = mix.bedGain;
        const float tgtCenterGain = mix.centerGain;
        const float tgtLfeGain = mix.lfeGain;

        if (!initialized) {
            curFront = tgtFront;
            curRear = tgtRear;
            curAmbience = tgtAmbience;
            curCenter = tgtCenter;
            curBed = tgtBed;
            curCenterGain = tgtCenterGain;
            curLfeGain = tgtLfeGain;
            initialized = true;
        }

        for (unsigned i = 0; i < frames; i++) {
            curFront += (tgtFront - curFront) * kSlew;
            curRear += (tgtRear - curRear) * kSlew;
            curAmbience += (tgtAmbience - curAmbience) * kSlew;
            curCenter += (tgtCenter - curCenter) * kSlew;
            curBed += (tgtBed - curBed) * kSlew;
            curCenterGain += (tgtCenterGain - curCenterGain) * kSlew;
            curLfeGain += (tgtLfeGain - curLfeGain) * kSlew;

            auto p = block + i * 12;
            for (int c = 0; c < 12; c++) {
                if (!std::isfinite(p[c])) p[c] = 0.f;
            }
            if (curCenter > 1e-5f) {
                centerEnvelope = std::max(std::abs(p[2]), centerEnvelope * 0.9999f);
                if (p[0] * p[1] > 0.f) {
                    float common = std::copysign(std::min(std::abs(p[0]), std::abs(p[1])), p[0]);
                    float fill = curCenter * std::max(0.f, 1.f - centerEnvelope * 1000.f);
                    p[2] += common * fill;
                    float reduction = common * (1.f - std::sqrt(std::max(0.f, 1.f - 0.5f * fill * fill)));
                    p[0] -= reduction;
                    p[1] -= reduction;
                }
            }
            if (curAmbience > 1e-5f) {
                heightEnvelope *= 0.99985f;
                for (int c = 8; c < 12; c++) heightEnvelope = std::max(heightEnvelope, std::abs(p[c]));
                float send = curAmbience * std::max(0.f, 1.f - heightEnvelope * 100.f);
                for (int c = 0; c < 4; c++) {
                    double x = static_cast<double>(p[c < 2 ? 6 + c : 2 + c]);
                    double y = b0 * x + hpfZ1[c];
                    hpfZ1[c] = b1 * x - a1 * y + hpfZ2[c];
                    hpfZ2[c] = b2 * x - a2 * y;
                    if (std::abs(hpfZ1[c]) < 1e-24) hpfZ1[c] = 0.0;
                    if (std::abs(hpfZ2[c]) < 1e-24) hpfZ2[c] = 0.0;
                    p[8 + c] += static_cast<float>(y) * send;
                }
            }
            if (std::abs(curBed - 1.f) > 1e-5f) {
                for (int c = 0; c < 12; c++) {
                    if (c != 3) p[c] *= curBed;
                }
            }
            if (std::abs(curCenterGain - 1.f) > 1e-5f) p[2] *= curCenterGain;
            if (std::abs(curLfeGain - 1.f) > 1e-5f) p[3] *= curLfeGain;
            p[8] *= curFront;
            p[9] *= curFront;
            p[10] *= curRear;
            p[11] *= curRear;
        }
    }
};
