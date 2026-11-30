#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace vasya {
struct Microphone {
    unsigned id;
    std::wstring name;
};

std::vector<Microphone> Microphones();
std::vector<int16_t> Record(unsigned device, std::stop_token stop);

class Voice {
public:
    Voice();
    ~Voice();
    void Load(const std::filesystem::path& model);
    std::wstring Decode(std::span<const int16_t> pcm, std::stop_token stop);
private:
    struct Model;
    std::unique_ptr<Model> model_;
};
}
