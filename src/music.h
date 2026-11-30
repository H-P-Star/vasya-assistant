#pragma once

#include "core.h"

#include <filesystem>
#include <functional>
#include <stop_token>

namespace vasya {
enum class Playback {
    Playing,
    Cancelled,
    AppMissing,
    WindowUnavailable,
    SearchUnavailable,
    NoExactMatch,
    NotConfirmed,
};

Playback Play(const std::filesystem::path& player, const Track& track, std::stop_token stop,
              const std::function<void(std::wstring_view)>& status);
}
