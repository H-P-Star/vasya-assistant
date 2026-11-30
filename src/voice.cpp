#include "voice.h"
#include "core.h"

#include "whisper.h"
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace vasya {
namespace {
class Input {
public:
    explicit Input(unsigned device) {
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event_) {
            throw std::runtime_error("audio event");
        }
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, sampleRate, sampleRate * 2, 2, 16, 0};
        if (waveInOpen(&handle_, device, &format, reinterpret_cast<DWORD_PTR>(event_), 0, CALLBACK_EVENT)
            != MMSYSERR_NOERROR) {
            CloseHandle(event_);
            throw std::runtime_error("microphone unavailable");
        }
    }

    ~Input() {
        waveInReset(handle_);
        for (auto& packet : packets_) {
            if (packet.header.dwFlags & WHDR_PREPARED) {
                waveInUnprepareHeader(handle_, &packet.header, sizeof(packet.header));
            }
        }
        waveInClose(handle_);
        CloseHandle(event_);
    }

    std::vector<int16_t> Listen(std::stop_token stop) {
        for (auto& packet : packets_) {
            packet.header.lpData = reinterpret_cast<LPSTR>(packet.samples.data());
            packet.header.dwBufferLength = sizeof(packet.samples);
            if (waveInPrepareHeader(handle_, &packet.header, sizeof(packet.header)) != MMSYSERR_NOERROR) {
                throw std::runtime_error("prepare microphone buffer");
            }
            Queue(packet);
        }
        if (waveInStart(handle_) != MMSYSERR_NOERROR) {
            throw std::runtime_error("start microphone");
        }

        Endpoint endpoint;
        size_t packetIndex = 0;
        const auto deadline = GetTickCount64() + 18'000;
        while (!stop.stop_requested() && GetTickCount64() < deadline) {
            auto& packet = packets_[packetIndex];
            if (!(packet.header.dwFlags & WHDR_DONE)) {
                WaitForSingleObject(event_, 40);
                continue;
            }
            // A driver can complete a partial buffer when its stream stops.
            if (packet.header.dwBytesRecorded != sizeof(packet.samples)) {
                throw std::runtime_error("incomplete microphone buffer");
            }
            if (endpoint.Feed(packet.samples)) {
                return std::move(endpoint).Take();
            }
            Queue(packet);
            packetIndex = (packetIndex + 1) % packets_.size();
        }
        return {};
    }

private:
    struct Packet {
        std::array<int16_t, frameSamples> samples{};
        WAVEHDR header{};
    };

    void Queue(Packet& packet) {
        if (waveInAddBuffer(handle_, &packet.header, sizeof(packet.header)) != MMSYSERR_NOERROR) {
            throw std::runtime_error("queue microphone buffer");
        }
    }

    HANDLE event_;
    HWAVEIN handle_{};
    std::array<Packet, 12> packets_{};
};

std::wstring Utf16(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const auto size = static_cast<int>(utf8.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), size, nullptr, 0);
    if (count == 0) {
        throw std::runtime_error("invalid Whisper UTF-8");
    }
    std::wstring value(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), size, value.data(), count);
    return value;
}
}

std::vector<Microphone> Microphones() {
    std::vector<Microphone> result{{WAVE_MAPPER, L"Микрофон Windows по умолчанию"}};
    const auto count = waveInGetNumDevs();
    for (unsigned id = 0; id < count; ++id) {
        WAVEINCAPSW capabilities{};
        if (waveInGetDevCapsW(id, &capabilities, sizeof(capabilities)) == MMSYSERR_NOERROR) {
            result.push_back({id, capabilities.szPname});
        }
    }
    return result;
}

std::vector<int16_t> Record(unsigned device, std::stop_token stop) {
    return Input(device).Listen(stop);
}

struct Voice::Model {
    std::unique_ptr<whisper_context, decltype(&whisper_free)> context{nullptr, whisper_free};
};

Voice::Voice() = default;
Voice::~Voice() = default;

void Voice::Load(const std::filesystem::path& path) {
    if (model_) {
        return;
    }
    const auto close = [](FILE* fd) { fclose(fd); };
    std::unique_ptr<FILE, decltype(close)> file(_wfopen(path.c_str(), L"rb"), close);
    if (!file) {
        throw std::runtime_error("missing Whisper model");
    }
    whisper_model_loader loader{
        file.get(),
        [](void* fd, void* dst, size_t bytes) { return fread(dst, 1, bytes, static_cast<FILE*>(fd)); },
        [](void* fd) { return feof(static_cast<FILE*>(fd)) != 0; },
        [](void*) {},
    };
    auto parameters = whisper_context_default_params();
    parameters.use_gpu = false;
    auto model = std::make_unique<Model>();
    model->context.reset(whisper_init_with_params(&loader, parameters));
    if (!model->context) {
        throw std::runtime_error("Whisper model failed");
    }
    model_ = std::move(model);
}

std::wstring Voice::Decode(std::span<const int16_t> pcm, std::stop_token stop) {
    if (pcm.empty() || stop.stop_requested()) {
        return {};
    }
    auto* ctx = model_->context.get();
    std::vector<float> samples;
    samples.reserve(pcm.size());
    for (int16_t sample : pcm) {
        samples.push_back(sample / 32768.0f);
    }

    auto params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.language = "ru";
    params.n_threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1u, 6u));
    params.no_context = true;
    params.no_timestamps = true;
    params.print_progress = false;
    params.print_realtime = false;
    params.print_timestamps = false;
    params.temperature_inc = 0.0f;
    params.greedy.best_of = 1;
    const int audioFrames = static_cast<int>((pcm.size() + 319) / 320);
    params.audio_ctx = std::min(whisper_n_audio_ctx(ctx), audioFrames + 128);
    params.abort_callback = [](void* data) { return static_cast<const std::stop_token*>(data)->stop_requested(); };
    params.abort_callback_user_data = &stop;
    const auto decode = [&] {
        std::string text;
        if (whisper_full(ctx, params, samples.data(), static_cast<int>(samples.size())) != 0) {
            if (stop.stop_requested()) {
                return text;
            }
            throw std::runtime_error("Whisper decoding failed");
        }
        for (int i = 0; i < whisper_full_n_segments(ctx); ++i) {
            text += whisper_full_get_segment_text(ctx, i);
        }
        return text;
    };
    auto text = decode();
    if (pcm.size() >= 6 * sampleRate && text.size() < 12 && !stop.stop_requested()) {
        params.audio_ctx = 0;
        text = decode();
    }
    return Trim(Utf16(text));
}
}
