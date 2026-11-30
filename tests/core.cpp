#include "core.h"

#include <array>
#include <cstdlib>
#include <iostream>

namespace {
void Require(bool condition, const char* reason) {
    if (!condition) {
        std::cerr << reason << '\n';
        std::exit(1);
    }
}

using Frame = std::array<int16_t, vasya::frameSamples>;

Frame Level(int16_t amplitude) {
    Frame frame{};
    for (size_t i = 0; i < frame.size(); ++i) {
        frame[i] = i % 2 ? amplitude : static_cast<int16_t>(-amplitude);
    }
    return frame;
}

void TestVoice() {
    const auto request = vasya::ParseVoice(L"Вась, включи трек «Перемен» исполнителя «Кино».");
    Require(request && request->title == L"Перемен" && request->artist == L"Кино", "title and artist parse");
    const auto english = vasya::ParseVoice(L"Поставь песню In the End группы Linkin Park.");
    Require(english && english->query() == L"In the End Linkin Park", "English names preserved");
    const auto polite = vasya::ParseVoice(L"Пожалуйста, включи трек Перемен исполнителя Кино, пожалуйста.");
    Require(polite && polite->query() == L"Перемен Кино", "politeness outside the search query");
    Require(!vasya::ParseVoice(L"Ваня, включи трек Перемен"), "different invocation");
    Require(!vasya::ParseVoice(L"Не включи песню"), "negated command");
    Require(!vasya::ParseVoice(L"Вася, включи трек"), "missing track");
    Require(!vasya::ParseVoice(L"Вася, включи Перемен исполнителя"), "missing explicit artist");
    const auto decoded = vasya::ParseVoice(L"Вклюти песню кукушка");
    Require(decoded && decoded->title == L"кукушка", "observed Whisper typo with explicit music intent");
    Require(!vasya::ParseVoice(L"Вклюти кукушка"), "uncertain verb without explicit music intent");
    Require(vasya::SearchKey(L"Всё идёт по плану!") == L"всеидетпоплану", "Russian comparison");
}

void TestEndpoint() {
    const auto silent = Level(18);
    const auto speech = Level(2300);
    vasya::Endpoint endpoint;
    for (int i = 0; i < 20; ++i) {
        Require(!endpoint.Feed(silent), "starts listening");
    }
    for (int i = 0; i < 24; ++i) {
        Require(!endpoint.Feed(speech), "speech remains open");
    }
    for (int i = 0; i < 27; ++i) {
        Require(!endpoint.Feed(silent), "does not cut the pause early");
    }
    Require(endpoint.Feed(silent), "ends after the trailing pause");
    const auto pcm = std::move(endpoint).Take();
    Require(pcm.size() == (7 + 24 + 6) * vasya::frameSamples, "keeps pre-roll and trims final silence");

    vasya::Endpoint noise;
    noise.Feed(speech);
    auto ended = false;
    for (int i = 1; i < 250; ++i) {
        ended = noise.Feed(silent);
    }
    Require(ended && std::move(noise).Take().empty(), "an isolated pop is not speech");

    vasya::Endpoint tooLong;
    for (int i = 0; i < 600; ++i) {
        ended = tooLong.Feed(speech);
    }
    Require(ended && std::move(tooLong).Take().empty(), "unfinished command at the limit is discarded");
}
}

int main() {
    TestVoice();
    TestEndpoint();
}
