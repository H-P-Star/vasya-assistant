#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vasya {
inline constexpr unsigned sampleRate = 16000;
inline constexpr unsigned frameSamples = 320;

struct Track {
    std::wstring title;
    std::wstring artist;
    std::wstring query() const;
};

std::wstring Trim(std::wstring_view text);
std::wstring SearchKey(std::wstring_view text);
std::optional<Track> ParseVoice(std::wstring_view transcript);

class Endpoint {
public:
    // Feed consecutive 20 ms frames, from one microphone.
    bool Feed(std::span<const int16_t, frameSamples> frame);
    std::vector<int16_t> Take() &&;

private:
    std::deque<double> background_;
    std::deque<int16_t> preRoll_;
    std::vector<int16_t> phrase_;
    double floor_ = 0.0;
    unsigned onset_ = 0;
    unsigned voiced_ = 0;
    unsigned silence_ = 0;
    unsigned frames_ = 0;
    bool truncated_ = false;
};
}
