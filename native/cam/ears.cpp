#include "ears.h"

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <cmath>
#include <utility>

extern "C" {
#include "../clean.h"
}

namespace {

constexpr int LATE = RATE * 3 / 10; /* складываем то, что было 0,3 с назад: к этому времени дошло всё */
constexpr int AHEAD = FRAME * 5;    /* на столько голос отстаёт в чистке */
constexpr UINT32 CONVERT = 0x80000000u | 0x08000000u; /* AUTOCONVERTPCM и SRC_DEFAULT_QUALITY */

int64_t samples(int64_t time) { return time * RATE / SECOND; }

/* Полоса времени: звук ложится на неё туда, когда прозвучал, а пустые места остаются тишиной. */
class Line {
public:
    Line() : data_(ROOM * 2) {}

    void put(const float *data, UINT32 count, int64_t at) {
        if (!going_ || std::llabs(at - next_) > RATE / 20) {
            going_ = true; /* звук начался или прерывался */
            next_ = at;
            drift_ = 0;
        }
        /* у звуковой карты свои часы: раз в кусок подгоняем на один отсчёт, этого не слышно */
        drift_ += ((double)(at - next_) - drift_) * 0.05;
        if (drift_ > RATE / 500 && count) write(data), drift_--;
        if (drift_ < -RATE / 500 && count) data += 2, count--, drift_++;
        for (; count; count--, data += 2) write(data);
    }

    /* Прибавляет к out то, что лежит на полосе, и освобождает место. Возвращает самое громкое. */
    float take(float *out, int64_t from, int count, float was, float now) {
        float top = 0;
        for (int i = 0; i < count; i++) {
            float *place = &data_[(size_t)((from + i) % ROOM) * 2];
            const float loud = was + (now - was) * i / count;
            for (int c = 0; c < 2; c++) {
                const float value = std::exchange(place[c], 0.0f) * loud;
                top = std::max(top, std::fabs(value));
                out[i * 2 + c] += value;
            }
        }
        read_ = from + count;
        return top;
    }

private:
    static constexpr int ROOM = RATE * 4;

    void write(const float *pair) {
        const int64_t at = next_++;
        if (at < read_ || at >= read_ + ROOM) return; /* опоздал */
        data_[(size_t)(at % ROOM) * 2] = pair[0];
        data_[(size_t)(at % ROOM) * 2 + 1] = pair[1];
    }

    std::vector<float> data_;
    int64_t next_ = 0, read_ = 0;
    double drift_ = 0;
    bool going_ = false;
};

/* Windows включает прослушивание одной программы не сразу, а через такой вызов. */
class Ready final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler *>(this);
        else if (id == __uuidof(IAgileObject)) *out = static_cast<IAgileObject *>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --count_;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation *) override {
        done.set();
        return S_OK;
    }
    Signal done{true};

private:
    std::atomic<ULONG> count_{1};
};

/* Один источник звука. Пропал или в Windows выбрали другой: сам откроется заново. */
class Source {
public:
    enum Kind { SPEAKERS, PROGRAM, MIC };

    Source(IMMDeviceEnumerator *list, Kind kind, const Listen &listen) : list_(list), kind_(kind), listen_(listen) {}

    ~Source() {
        close();
        if (cleaner_) clean_close(cleaner_);
    }

    /* Забирает всё, что накопилось. */
    void drink(Line &line, int64_t zero) {
        if (now() >= check_) check();
        if (!capture_) return;
        UINT32 count = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = capture_->GetNextPacketSize(&count)) && count) {
            BYTE *data = nullptr;
            DWORD flags = 0;
            UINT64 when = 0;
            if (FAILED(hr = capture_->GetBuffer(&data, &count, &flags, nullptr, &when))) break;
            const int64_t moment = flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR ? now() : (int64_t)when;
            const int64_t at = samples(moment - zero);
            if (kind_ == MIC) speak(line, flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : (float *)data, count, at);
            else if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) line.put((float *)data, count, at);
            capture_->ReleaseBuffer(count);
        }
        if (FAILED(hr)) lost(hr);
    }

private:
    /* Голос чистим кусками по 10 мс и кладём туда, где он был до чистки. */
    void speak(Line &line, const float *data, UINT32 count, int64_t at) {
        for (UINT32 i = 0; i < count; i++) {
            if (!have_) piece_at_ = at + i;
            piece_[have_++] = data ? data[i] : 0;
            if (have_ < FRAME) continue;
            have_ = 0;
            clean_frame(cleaner_, piece_, listen_.clean, 1, 1);
            float both[FRAME * 2];
            for (int k = 0; k < FRAME; k++) both[k * 2] = both[k * 2 + 1] = piece_[k];
            line.put(both, FRAME, piece_at_ - AHEAD - (listen_.clean ? FRAME : 0));
        }
    }

    void check() {
        check_ = now() + SECOND;
        if (kind_ == PROGRAM) {
            if (!client_) attempt();
            return;
        }
        ComPtr<IMMDevice> device;
        LPWSTR name = nullptr;
        HRESULT hr = kind_ == MIC && !listen_.voice.empty()
                         ? list_->GetDevice(listen_.voice.c_str(), &device)
                         : list_->GetDefaultAudioEndpoint(kind_ == MIC ? eCapture : eRender, kind_ == MIC ? eCommunications : eConsole, &device);
        if (SUCCEEDED(hr)) hr = device->GetId(&name);
        if (FAILED(hr)) return lost(hr);
        const std::wstring fresh = name;
        CoTaskMemFree(name);
        if (client_ && fresh == name_) return;
        name_ = fresh;
        device_ = device;
        attempt();
    }

    void attempt() {
        close();
        const HRESULT hr = open();
        if (FAILED(hr)) return lost(hr);
        if (std::exchange(silent_, false)) say("back %s", word());
    }

    HRESULT open() {
        const WORD channels = kind_ == MIC ? 1 : 2;
        const WAVEFORMATEX form{WAVE_FORMAT_IEEE_FLOAT, channels, RATE, (DWORD)RATE * channels * 4, (WORD)(channels * 4), 32, 0};
        HRESULT hr = kind_ == PROGRAM ? activate() : device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)client_.GetAddressOf());
        if (SUCCEEDED(hr))
            hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, CONVERT | (kind_ == MIC ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK), SECOND, 0, &form, nullptr);
        if (SUCCEEDED(hr)) hr = client_->GetService(IID_PPV_ARGS(&capture_));
        if (SUCCEEDED(hr) && kind_ == MIC && !cleaner_ && !(cleaner_ = clean_open())) hr = E_OUTOFMEMORY;
        if (SUCCEEDED(hr)) hr = client_->Start();
        have_ = 0;
        return hr;
    }

    /* Звук одной программы: есть с Windows 10 2004. */
    HRESULT activate() {
        struct { /* AUDIOCLIENT_ACTIVATION_PARAMS */
            int type;
            DWORD process;
            int mode;
        } wish{1, listen_.program, 0}; /* прослушать процесс вместе с его детьми */
        PROPVARIANT box{};
        box.vt = VT_BLOB;
        box.blob.cbSize = sizeof wish;
        box.blob.pBlobData = (BYTE *)&wish;
        using Activate = HRESULT(WINAPI *)(LPCWSTR, REFIID, PROPVARIANT *, IActivateAudioInterfaceCompletionHandler *,
                                           IActivateAudioInterfaceAsyncOperation **);
        const HMODULE library = GetModuleHandleW(L"mmdevapi.dll");
        const Activate call = library ? (Activate)(void *)GetProcAddress(library, "ActivateAudioInterfaceAsync") : nullptr;
        if (!call) return E_NOTIMPL;
        ComPtr<Ready> ready;
        ready.Attach(new Ready);
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        ComPtr<IUnknown> given;
        HRESULT hr = call(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &box, ready.Get(), &operation), result = E_FAIL;
        if (SUCCEEDED(hr) && !ready->done.wait(2000)) hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (SUCCEEDED(hr)) hr = operation->GetActivateResult(&result, &given);
        if (SUCCEEDED(hr)) hr = result;
        return SUCCEEDED(hr) ? given.As(&client_) : hr;
    }

    void lost(HRESULT hr) {
        close();
        if (!std::exchange(silent_, true)) say("trouble %s %08lx", word(), (unsigned long)hr);
    }

    void close() {
        if (client_) client_->Stop();
        capture_.Reset();
        client_.Reset();
    }

    const char *word() const { return kind_ == MIC ? "mic" : kind_ == PROGRAM ? "program" : "sound"; }

    IMMDeviceEnumerator *list_;
    const Kind kind_;
    const Listen listen_;
    std::wstring name_;
    ComPtr<IMMDevice> device_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    int64_t check_ = 0;
    bool silent_ = false; /* о пропаже уже сказано */
    Cleaner *cleaner_ = nullptr;
    float piece_[FRAME];
    int have_ = 0;
    int64_t piece_at_ = 0;
};

void louder(std::atomic<float> &peak, float value) {
    float was = peak;
    while (value > was && !peak.compare_exchange_weak(was, value)) {}
}

}  // namespace

int64_t Ears::block_of(int64_t moment) { return (samples(moment) + PRIMING + BLOCK / 2) / BLOCK; }

Ears::Ears(const Listen &listen, int64_t zero, Press::Take take) : loud(listen.loud), mine(listen.mine), take_(std::move(take)) {
    worker_ = std::thread([this, listen, zero] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            work(listen, zero);
        } catch (const Fail &fail) {
            say("trouble %s %08lx", fail.where, (unsigned long)fail.code);
        }
        CoUninitialize();
    });
}

Ears::~Ears() {
    over_.set();
    worker_.join();
}

void Ears::work(Listen listen, int64_t zero) {
    Hurry hurry(L"Audio");
    ComPtr<IMMDeviceEnumerator> list;
    need(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&list)), "sound");
    const std::unique_ptr<Aac> aac = open_aac(listen.rate);
    Line sound, voice;
    std::unique_ptr<Source> heard, said;
    if (listen.sound) heard = std::make_unique<Source>(list.Get(), listen.program ? Source::PROGRAM : Source::SPEAKERS, listen);
    if (listen.mic) said = std::make_unique<Source>(list.Get(), Source::MIC, listen);
    float loud_was = loud, mine_was = mine, block[BLOCK * 2];
    int64_t mixed = 0;
    for (bool last = false; !last;) {
        last = over_.wait(10);
        if (heard) heard->drink(sound, zero);
        if (said) said->drink(voice, zero);
        const int64_t until = samples(now() - zero) - LATE;
        for (; mixed + BLOCK <= until; mixed += BLOCK) {
            const float loud_now = loud, mine_now = mine;
            std::fill(std::begin(block), std::end(block), 0.0f);
            if (heard) louder(sound_peak_, sound.take(block, mixed, BLOCK, loud_was, loud_now));
            if (said) louder(voice_peak_, voice.take(block, mixed, BLOCK, mine_was, mine_now));
            loud_was = loud_now, mine_was = mine_now;
            aac->put(block, take_);
        }
    }
}
