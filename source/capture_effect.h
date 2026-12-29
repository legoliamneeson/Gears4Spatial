class CaptureEffect final : public IXAPO {
    std::atomic<ULONG> references{1};
    LinkedLimiter nativeLimiter;
    static bool Format(const WAVEFORMATEX* f) {
        return f && f->nChannels == Channels && f->nSamplesPerSec == 48000 && f->wBitsPerSample == 32 &&
               (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || f->wFormatTag == WAVE_FORMAT_EXTENSIBLE);
    }
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** p) override {
        if (!p) return E_POINTER;
        *p = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IXAPO)) {
            *p = static_cast<IXAPO*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --references;
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetRegistrationProperties(XAPO_REGISTRATION_PROPERTIES** out) override {
        if (!out) return E_POINTER;
        auto p = static_cast<XAPO_REGISTRATION_PROPERTIES*>(CoTaskMemAlloc(sizeof(XAPO_REGISTRATION_PROPERTIES)));
        if (!p) return E_OUTOFMEMORY;
        std::memset(p, 0, sizeof(*p));
        p->clsid = {0x56262a39, 0x2cef, 0x4d40, {0x8b, 0xe1, 0x2b, 0xdf, 0x8c, 0x5c, 0x75, 0x20}};
        wcscpy_s(p->FriendlyName, L"Gears spatial capture");
        p->MajorVersion = 1;
        p->Flags = XAPO_FLAG_CHANNELS_MUST_MATCH | XAPO_FLAG_FRAMERATE_MUST_MATCH |
                   XAPO_FLAG_BITSPERSAMPLE_MUST_MATCH | XAPO_FLAG_BUFFERCOUNT_MUST_MATCH |
                   XAPO_FLAG_INPLACE_SUPPORTED;
        p->MinInputBufferCount = p->MaxInputBufferCount = p->MinOutputBufferCount = p->MaxOutputBufferCount = 1;
        *out = p;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsInputFormatSupported(const WAVEFORMATEX* a, const WAVEFORMATEX* b, WAVEFORMATEX** closest) override {
        if (closest) *closest = nullptr;
        return Format(a) && Format(b) ? S_OK : XAPO_E_FORMAT_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(const WAVEFORMATEX* a, const WAVEFORMATEX* b, WAVEFORMATEX** closest) override {
        return IsInputFormatSupported(a, b, closest);
    }
    HRESULT STDMETHODCALLTYPE Initialize(const void*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE Reset() override {}
    HRESULT STDMETHODCALLTYPE LockForProcess(UINT32 ni, const XAPO_LOCKFORPROCESS_PARAMETERS* in, UINT32 no, const XAPO_LOCKFORPROCESS_PARAMETERS* out) override {
        return ni == 1 && no == 1 && Format(in[0].pFormat) && Format(out[0].pFormat) ? S_OK : XAPO_E_FORMAT_UNSUPPORTED;
    }
    void STDMETHODCALLTYPE UnlockForProcess() override {}
    void STDMETHODCALLTYPE Process(UINT32 ni, const XAPO_PROCESS_BUFFER_PARAMETERS* in, UINT32 no, XAPO_PROCESS_BUFFER_PARAMETERS* out, BOOL) override {
        if (ni != 1 || no != 1) return;
        unsigned n = in[0].ValidFrameCount;
        out[0].ValidFrameCount = n;
        out[0].BufferFlags = in[0].BufferFlags;
        // Route to SpatialOutput only while actively rendering; during a brief device
        // reconnect or after stop, fall back seamlessly to the native downmix.
        const bool route = enabled && output.active && output.Healthy() &&
                           static_cast<LONG>(leaseDeadline.load() - GetTickCount()) > 0;
        if (route) {
            output.ring.Push(static_cast<const float*>(in[0].pBuffer), n, in[0].BufferFlags == XAPO_BUFFER_SILENT);
            tapFrames += n;
            out[0].BufferFlags = XAPO_BUFFER_SILENT;
            if (out[0].pBuffer) std::memset(out[0].pBuffer, 0, static_cast<size_t>(n) * Channels * sizeof(float));
        } else if (out[0].pBuffer) {
            if (in[0].BufferFlags == XAPO_BUFFER_SILENT) {
                std::memset(out[0].pBuffer, 0, static_cast<size_t>(n) * Channels * sizeof(float));
            } else {
                if (out[0].pBuffer != in[0].pBuffer)
                    std::memcpy(out[0].pBuffer, in[0].pBuffer, static_cast<size_t>(n) * Channels * sizeof(float));
                float* samples = static_cast<float*>(out[0].pBuffer);
                const unsigned dstCh = masterChannels.load(std::memory_order_relaxed);
                for (unsigned f = 0; f < n; f++) {
                    float* source = samples + f * Channels;
                    float folded[Channels]{};
                    if (dstCh == 2) {
                        // ITU-R BS.775 stereo fold matching HookCreate's 12->2 fallback matrix.
                        constexpr float kInvSqrt2 = 0.70710678f;
                        folded[0] = source[0] + kInvSqrt2 * (source[2] + source[4] + source[6] + source[8]) + 0.5f * source[10];
                        folded[1] = source[1] + kInvSqrt2 * (source[2] + source[5] + source[7] + source[9]) + 0.5f * source[11];
                    } else if (dstCh == 6) {
                        constexpr float kInvSqrt2 = 0.70710678f;
                        std::copy_n(source, 6, folded);
                        folded[0] += source[8] + 0.35f * source[6];
                        folded[1] += source[9] + 0.35f * source[7];
                        folded[4] += source[10] + kInvSqrt2 * source[6];
                        folded[5] += source[11] + kInvSqrt2 * source[7];
                    } else {
                        std::copy_n(source, 8, folded);
                        folded[0] += source[8];
                        folded[1] += source[9];
                        folded[4] += source[10];
                        folded[5] += source[11];
                    }
                    nativeLimiter.Process(folded, 1);
                    for (unsigned c = 0; c < Channels; c++) source[c] *= static_cast<float>(nativeLimiter.gain);
                }
            }
        }
    }
    UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 n) override { return n; }
    UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 n) override { return n; }
};
