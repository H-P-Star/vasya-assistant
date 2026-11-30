#include "core.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>

namespace vasya {
namespace {
wchar_t Lower(wchar_t c) {
    if (c == L'Ё' || c == L'ё') {
        return L'е';
    }
    if ((c >= L'А' && c <= L'Я') || (c >= L'A' && c <= L'Z')) {
        return c + (L'a' - L'A');
    }
    return static_cast<wchar_t>(std::towlower(c));
}

bool WordCharacter(wchar_t c) {
    return (c >= L'А' && c <= L'я') || c == L'Ё' || c == L'ё' || std::iswalnum(c);
}

struct Word {
    size_t begin;
    size_t end;
    std::wstring key;
};

std::vector<Word> Words(std::wstring_view text) {
    std::vector<Word> words;
    for (size_t offset = 0; offset < text.size();) {
        if (!WordCharacter(text[offset])) {
            ++offset;
            continue;
        }
        const auto begin = offset;
        while (offset < text.size() && WordCharacter(text[offset])) {
            ++offset;
        }
        words.push_back({begin, offset, SearchKey(text.substr(begin, offset - begin))});
    }
    return words;
}
}

std::wstring Track::query() const {
    return artist.empty() ? title : title + L" " + artist;
}

std::wstring Trim(std::wstring_view text) {
    constexpr std::wstring_view edge = L" \t\r\n\u00a0«»\"“”.,!?;:";
    const auto begin = text.find_first_not_of(edge);
    if (begin == text.npos) {
        return {};
    }
    return std::wstring(text.substr(begin, text.find_last_not_of(edge) - begin + 1));
}

std::wstring SearchKey(std::wstring_view text) {
    std::wstring key;
    for (wchar_t c : text) {
        if (WordCharacter(c)) {
            key.push_back(Lower(c));
        }
    }
    return key;
}

std::optional<Track> ParseVoice(std::wstring_view transcript) {
    const auto words = Words(transcript);
    if (words.empty()) {
        return std::nullopt;
    }
    size_t end = words.size();
    if (words.back().key == L"пожалуйста") {
        --end;
    }
    size_t start = 0;
    if (start < end && (words[start].key == L"вася" || words[start].key == L"вась")) {
        ++start;
    }
    if (start < end && words[start].key == L"пожалуйста") {
        ++start;
    }
    if (start == end) {
        return std::nullopt;
    }
    const auto musicNoun = [](const Word& word) { return word.key == L"трек" || word.key == L"песню"; };
    const bool explicitMusic = start + 1 < end && musicNoun(words[start + 1]);
    const bool knownMisrecognition = words[start].key == L"вклюти" && explicitMusic;
    if (words[start].key != L"включи" && words[start].key != L"поставь" && !knownMisrecognition) {
        return std::nullopt;
    }
    ++start;
    if (explicitMusic) {
        ++start;
    }
    if (start == end) {
        return std::nullopt;
    }

    const auto limit = words[end - 1].end;
    Track track;
    for (size_t i = start + 1; i < end; ++i) {
        if (words[i].key == L"исполнителя" || words[i].key == L"группы") {
            track.title = Trim(transcript.substr(words[start].begin, words[i].begin - words[start].begin));
            track.artist = Trim(transcript.substr(words[i].end, limit - words[i].end));
            return SearchKey(track.artist).empty() ? std::nullopt : std::optional<Track>(std::move(track));
        }
    }
    track.title = Trim(transcript.substr(words[start].begin, limit - words[start].begin));
    return track;
}

bool Endpoint::Feed(std::span<const int16_t, frameSamples> frame) {
    ++frames_;
    double energy = 0.0;
    for (int16_t sample : frame) {
        const double value = sample;
        energy += value * value;
    }
    const double level = std::sqrt(energy / frameSamples);
    const bool voice = level > std::clamp(floor_ * 2.6, 160.0, 1200.0);

    if (phrase_.empty()) {
        preRoll_.insert(preRoll_.end(), frame.begin(), frame.end());
        if (preRoll_.size() > 10 * frameSamples) {
            preRoll_.erase(preRoll_.begin(), preRoll_.begin() + frameSamples);
        }
        if (background_.size() == 75) {
            background_.pop_front();
        }
        background_.push_back(level);
        if (background_.size() >= 10 && frames_ % 5 == 0) {
            std::array<double, 75> sorted{};
            std::copy(background_.begin(), background_.end(), sorted.begin());
            const auto count = background_.size();
            const auto low = sorted.begin() + count / 10;
            std::nth_element(sorted.begin(), low, sorted.begin() + count);
            floor_ = *low;
        }
        onset_ = voice ? onset_ + 1 : 0;
        if (onset_ == 3) {
            phrase_.assign(preRoll_.begin(), preRoll_.end());
            voiced_ = onset_;
        }
        return phrase_.empty() && frames_ >= 250;
    }

    const auto previousSize = phrase_.size();
    phrase_.resize(previousSize + frameSamples);
    std::copy(frame.begin(), frame.end(), phrase_.begin() + previousSize);
    voiced_ += voice ? 1 : 0;
    silence_ = voice ? 0 : silence_ + 1;
    if (silence_ >= 28) {
        if (voiced_ >= 8) {
            return true;
        }
        // Drop a short impact and keep listening for a phrase.
        phrase_.clear();
        preRoll_.clear();
        onset_ = 0;
        voiced_ = 0;
        silence_ = 0;
        return frames_ >= 250;
    }
    truncated_ = phrase_.size() >= 12 * sampleRate;
    return truncated_;
}

std::vector<int16_t> Endpoint::Take() && {
    if (voiced_ < 8 || truncated_) {
        return {};
    }
    if (silence_ > 6) {
        phrase_.resize(phrase_.size() - (silence_ - 6) * frameSamples);
    }
    return std::move(phrase_);
}
}
