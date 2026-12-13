#include "audio.hpp"
#include "audio_clock.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "common.hpp"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/implements.h>
#include <audioclientactivationparams.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

namespace lr {
namespace {
using Microsoft::WRL::ComPtr;

constexpr int64_t rate = AudioClock::rate;
constexpr int64_t blockSize = 1024;
constexpr int64_t ticksPerSec = AudioClock::ticks;
struct Stereo { int16_t left, right; };
static_assert(sizeof(Stereo) == 4);

ComPtr<IMFMediaType> mediaType(bool compressed) {
    ComPtr<IMFMediaType> t;
    check(MFCreateMediaType(&t), "MFCreateMediaType");
    check(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), "major type");
    check(t->SetGUID(MF_MT_SUBTYPE, compressed ? MFAudioFormat_AAC : MFAudioFormat_PCM), "audio format");
    check(t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16), "sample bits");
    check(t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate), "sample rate");
    check(t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2), "stereo");
    if (compressed) {
        check(t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16'000), "AAC bitrate");
        check(t->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0), "raw AAC");
    }
    return t;
}

ComPtr<IMFSample> newSample(DWORD size, ComPtr<IMFMediaBuffer>& buffer) {
    ComPtr<IMFSample> sample;
    check(MFCreateSample(&sample), "MFCreateSample");
    check(MFCreateMemoryBuffer(size, &buffer), "MFCreateMemoryBuffer");
    check(sample->AddBuffer(buffer.Get()), "AddBuffer");
    return sample;
}
struct Activation final : Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
    HANDLE ready = CreateEventW(nullptr,TRUE,FALSE,nullptr);
    ~Activation() { if (ready) CloseHandle(ready); }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        return SetEvent(ready) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
};

ComPtr<IAudioClient> appClient(DWORD pid) {
    auto callback = Microsoft::WRL::Make<Activation>();
    if (!callback) throw std::bad_alloc();
    if (!callback->ready) winError("创建应用音频事件失败");
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams = {pid,PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE};
    PROPVARIANT arg{};
    arg.vt = VT_BLOB;
    arg.blob = {sizeof(params),reinterpret_cast<BYTE*>(&params)};
    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    check(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,__uuidof(IAudioClient),
          &arg,callback.Get(),&op),"启动应用音频失败");
    auto state = WaitForSingleObject(callback->ready,5000);
    if (state == WAIT_TIMEOUT) throw std::runtime_error("等待应用音频超时");
    if (state != WAIT_OBJECT_0) winError("等待应用音频失败");
    HRESULT result;
    ComPtr<IUnknown> object;
    check(op->GetActivateResult(&result,&object),"读取应用音频状态失败");
    check(result,"无法采集所选应用声音");
    ComPtr<IAudioClient> audio;
    check(object.As(&audio),"应用音频接口不可用");
    return audio;
}

ComPtr<IAudioClient> endpoint(bool mic, const std::wstring& id) {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&devices)), "MMDeviceEnumerator");
    if (mic && !id.empty())
        check(devices->GetDevice(id.c_str(),&device),"找不到指定麦克风，请重新选择");
    else
        check(devices->GetDefaultAudioEndpoint(mic ? eCapture : eRender,eConsole,&device),
              mic ? "默认麦克风不可用" : "默认播放设备不可用");
    ComPtr<IAudioClient> client;
    check(device->Activate(__uuidof(IAudioClient),CLSCTX_INPROC_SERVER,nullptr,
                           reinterpret_cast<void**>(client.GetAddressOf())), "打开音频设备失败");
    return client;
}

struct Sum { int32_t left, right; };
struct Input {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    std::vector<Stereo> packet;
    AudioClock clock;
    int64_t packetStart = 0, packetEnd = 0;
    bool microphone;

    Input(ComPtr<IAudioClient> source,bool mic) : client(std::move(source)),microphone(mic) {
        WAVEFORMATEX format{WAVE_FORMAT_PCM,2,rate,rate*sizeof(Stereo),sizeof(Stereo),16,0};
        DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (!mic) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,flags,ticksPerSec/5,0,&format,nullptr),
              mic ? "无法录制麦克风，请检查设备和 Windows 麦克风权限" : "初始化应用或系统音频失败");
        UINT32 size;
        check(client->GetBufferSize(&size),"GetBufferSize");
        packet.resize(size);
        check(client->GetService(IID_PPV_ARGS(&capture)),"IAudioCaptureClient");
    }

    bool readPacket(int64_t target,int64_t written) {
        BYTE* data;
        UINT32 count;
        DWORD flags;
        UINT64 qpc100ns;
        HRESULT hr = capture->GetBuffer(&data, &count, &flags, nullptr, &qpc100ns);
        if (hr == AUDCLNT_S_BUFFER_EMPTY) return false;
        check(hr, "WASAPI GetBuffer");
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
            std::fill_n(packet.data(), count, Stereo{});
        else
            std::memcpy(packet.data(), data, count * sizeof(Stereo));
        check(capture->ReleaseBuffer(count), "WASAPI ReleaseBuffer");

        packetStart = clock.position(static_cast<int64_t>(qpc100ns), target, packet.size(),
                                     written, packetEnd,
                                     (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0,
                                     (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0);
        packetEnd = packetStart + count;
        return true;
    }

    void mix(Sum* out,int64_t from,int64_t until,int64_t target,int& micPeak) {
        auto pos = from;
        while (pos < until) {
            if (packetEnd <= pos && !readPacket(target,pos)) break;
            pos = std::max(pos,packetStart);
            const auto end = std::min(until,packetEnd);
            for (; pos < end; ++pos) {
                const auto s = packet[size_t(pos-packetStart)];
                auto& dest = out[pos-from];
                dest.left += s.left;
                dest.right += s.right;
                if (microphone)
                    micPeak = std::max(micPeak,std::max(std::abs(int(s.left)),std::abs(int(s.right))));
            }
        }
    }
};
}

struct Audio::Impl {
    Emit emit;
    bool testTone;
    std::vector<Input> inputs;
    int micPeak = 0;
    ComPtr<IMFTransform> encoder;
    ComPtr<IMFMediaBuffer> output;
    ComPtr<IMFSample> outSample;
    std::array<Stereo, blockSize> pcm;
    int peak = 0;
    int64_t written = 0, emitted = 0;
    Impl(Emit callback, bool tone,const SoundOptions& sound,const std::vector<unsigned long>& pids)
        : emit(std::move(callback)), testTone(tone) {
        if (!testTone) {
            if (sound.system) inputs.emplace_back(endpoint(false,{}),false);
            for (DWORD pid : pids) inputs.emplace_back(appClient(pid),false);
            if (sound.mic) inputs.emplace_back(endpoint(true,sound.micId),true);
            if (inputs.empty()) throw std::runtime_error("没有可录制的声源");
        }
        check(CoCreateInstance(CLSID_AACMFTEncoder, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&encoder)), "AAC 编码器");
        check(encoder->SetInputType(0, mediaType(false).Get(), 0), "PCM 输入");
        check(encoder->SetOutputType(0, mediaType(true).Get(), 0), "AAC 输出");
        MFT_OUTPUT_STREAM_INFO info{};
        check(encoder->GetOutputStreamInfo(0, &info), "GetOutputStreamInfo");
        outSample = newSample(info.cbSize, output);
        check(encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "BEGIN_STREAMING");
        check(encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "START_OF_STREAM");
    }

    void receive() {
        for (;;) {
            MFT_OUTPUT_DATA_BUFFER result{};
            result.pSample = outSample.Get();
            DWORD status;
            HRESULT hr = encoder->ProcessOutput(0, 1, &result, &status);
            if (result.pEvents) result.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            check(hr, "AAC ProcessOutput");
            DWORD length;
            check(output->GetCurrentLength(&length), "AAC length");
            std::vector<uint8_t> bytes(length);
            BYTE* source;
            check(output->Lock(&source, nullptr, nullptr), "AAC Lock");
            std::memcpy(bytes.data(), source, length);
            check(output->Unlock(), "AAC Unlock");
            emit(emitted, std::move(bytes));
            emitted += blockSize;
        }
    }

    void encodeBlock() {
        // Measure what actually reaches the encoder, including any silence
        // inserted on the video timeline. No separate meter thread.
        int blockPeak = 0;
        for (const auto& s : pcm)
            blockPeak = std::max(blockPeak, std::max(std::abs(int(s.left)), std::abs(int(s.right))));
        peak = std::max(peak, blockPeak);
        ComPtr<IMFMediaBuffer> buffer;
        auto sample = newSample(sizeof(pcm), buffer);
        BYTE* dest;
        check(buffer->Lock(&dest, nullptr, nullptr), "PCM Lock");
        std::memcpy(dest, pcm.data(), sizeof(pcm));
        check(buffer->Unlock(), "PCM Unlock");
        check(buffer->SetCurrentLength(sizeof(pcm)), "PCM length");
        const int64_t start = (written - blockSize) * ticksPerSec / rate;
        check(sample->SetSampleTime(start), "PCM timestamp");
        check(sample->SetSampleDuration(written * ticksPerSec / rate - start), "PCM duration");
        check(encoder->ProcessInput(0, sample.Get(), 0), "AAC ProcessInput");
        receive();
    }

    void append(int64_t until, const Stereo* source = nullptr) {
        while (written < until) {
            const int64_t offset = written % blockSize;
            const int64_t count = std::min(blockSize - offset, until - written);
            auto dest = pcm.data() + offset;
            if (source) {
                std::copy_n(source, count, dest);
                source += count;
            } else {
                std::fill_n(dest, count, Stereo{});
            }
            written += count;
            if (offset + count == blockSize) encodeBlock();
        }
    }

    void pump(int64_t target, bool final = false) {
        if (testTone) {
            // Synthetic 1 kHz, dual mono. No endpoint opened or sound played.
            constexpr double step = 6.283185307179586 / 48;
            while (written < target) {
                auto v = static_cast<int16_t>(4096 * std::sin(step * (written % 48)));
                pcm[written++ % blockSize] = {v, v};
                if (written % blockSize == 0) encodeBlock();
            }
            return;
        }
        // Keep a single 30 ms delivery margin for all sources. The output
        // timestamps stay on the video timeline even if an application is idle.
        const auto until = final ? target : target - rate * 30 / 1000;
        while (written < until) {
            std::array<Sum,blockSize> sum{};
            std::array<Stereo,blockSize> mixed;
            const auto end = std::min(until,written+blockSize);
            for (auto& input : inputs) input.mix(sum.data(),written,end,target,micPeak);
            for (size_t i=0;i<size_t(end-written);++i) {
                auto clip = [](int value) { return int16_t(std::clamp(value,-32768,32767)); };
                mixed[i] = {clip(sum[i].left),clip(sum[i].right)};
            }
            append(end,mixed.data());
        }
    }
};

Audio::Audio(Emit emit,bool testTone,const SoundOptions& sound,const std::vector<unsigned long>& pids)
    : impl_(std::make_unique<Impl>(std::move(emit),testTone,sound,pids)) {}
Audio::~Audio() = default;

void Audio::start(int64_t qpcStart) {
    const auto hz = freq();
    for (auto& input : impl_->inputs) {
        input.clock.origin = qpcStart / hz * ticksPerSec + qpcStart % hz * ticksPerSec / hz;
        check(input.client->Start(),input.microphone ? "启动麦克风失败" : "启动声音采集失败");
    }
}

void Audio::pump(int64_t targetSamples) { impl_->pump(targetSamples); }

int Audio::takePeak() { return std::exchange(impl_->peak, 0); }

int Audio::takeMicPeak() { return std::exchange(impl_->micPeak,0); }

void Audio::finish(int64_t targetSamples) {
    auto& a = *impl_;
    a.pump(targetSamples,true);
    for (auto& input : a.inputs) check(input.client->Stop(), "WASAPI Stop");
    a.append((targetSamples + blockSize - 1) / blockSize * blockSize);
    check(a.encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0), "END_OF_STREAM");
    check(a.encoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0), "AAC drain");
    a.receive();
    check(a.encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0), "END_STREAMING");
}

}
