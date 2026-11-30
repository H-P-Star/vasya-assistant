#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif

#include "whisper.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace {
constexpr uint32_t kSampleRate = 16000;

// One worker serves multiple frames with the same model, language and hint.
int Run(FILE* model, const std::string& language, const std::string& hint) {
    if (!model) {
        return 2;
    }
    const auto close = [](FILE* stream) { fclose(stream); };
    std::unique_ptr<FILE, decltype(close)> file(model, close);
    whisper_model_loader loader{
        file.get(),
        [](void* context, void* out, size_t size) {
            return fread(out, 1, size, static_cast<FILE*>(context));
        },
        [](void* context) { return feof(static_cast<FILE*>(context)) != 0; },
        [](void*) {},
    };
    auto options = whisper_context_default_params();
    options.use_gpu = false;
    const std::unique_ptr<whisper_context, decltype(&whisper_free)>
        ctx(whisper_init_with_params(&loader, options), whisper_free);
    file.reset();
    if (!ctx) {
        return 3;
    }
    if (fputc('R', stdout) == EOF || fflush(stdout) != 0) {
        return 4;
    }

    uint32_t count = 0;
    while (fread(&count, sizeof(count), 1, stdin) == 1) {
        if (count == 0 || count > 30 * kSampleRate) {
            return 5;
        }
        std::vector<int16_t> pcm(count);
        if (fread(pcm.data(), sizeof(int16_t), count, stdin) != count) {
            return 5;
        }
        std::vector<float> samples(count);
        std::transform(pcm.begin(), pcm.end(), samples.begin(), [](int16_t value) {
            return value / 32768.0f;
        });

        auto params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        params.language = language.c_str();
        params.initial_prompt = hint.empty() ? nullptr : hint.c_str();
        params.no_context = true;
        params.no_timestamps = true;
        params.print_progress = false;
        params.print_realtime = false;
        params.print_timestamps = false;
        params.greedy.best_of = 1;
        params.temperature_inc = 0;
        // Reuse Ghost's short acoustic window to avoid encoding 30 seconds for a short command.
        params.audio_ctx = std::min(whisper_n_audio_ctx(ctx.get()), int((count + 319) / 320) + 128);
        std::string text;
        const auto decode = [&] {
            if (whisper_full(ctx.get(), params, samples.data(), static_cast<int>(count)) != 0) {
                return false;
            }
            text.clear();
            for (int i = 0; i < whisper_full_n_segments(ctx.get()); ++i) {
                text += whisper_full_get_segment_text(ctx.get(), i);
            }
            return true;
        };
        if (!decode()) {
            return 6;
        }
        if (count >= 6 * kSampleRate && text.size() < 12
            && params.audio_ctx < whisper_n_audio_ctx(ctx.get())) {
            params.audio_ctx = 0;
            params.temperature_inc = 0.2f;
            params.greedy.best_of = 5;
            if (!decode()) {
                return 6;
            }
        }
        const auto size = static_cast<uint32_t>(text.size());
        if (fwrite(&size, sizeof(size), 1, stdout) != 1
            || fwrite(text.data(), 1, size, stdout) != size || fflush(stdout) != 0) {
            return 4;
        }
    }
    return ferror(stdin) ? 5 : 0;
}
}

#ifdef _WIN32
static std::string Utf8(const wchar_t* wide) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (size == 0) {
        return {};
    }
    std::string text(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, text.data(), size, nullptr, nullptr);
    text.pop_back();
    return text;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) {
        return 2;
    }
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    return Run(_wfopen(argv[1], L"rb"), Utf8(argv[2]), Utf8(argv[3]));
}
#else
int main(int argc, char** argv) {
    return argc == 4 ? Run(fopen(argv[1], "rb"), argv[2], argv[3]) : 2;
}
#endif
