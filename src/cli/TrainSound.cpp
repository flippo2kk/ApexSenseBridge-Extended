#include "cli/Commands.h"
#include "cli/BridgeRuntimeSupport.h"
#include "dualsense/Apex6EventRecognizer.h"

#include "platform/ProcessAudioCapture.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>

namespace asb::dualsense {
namespace {

using Path = std::filesystem::path;
using Bytes = std::vector<std::uint8_t>;
constexpr auto firstWater = kApex6EffectCount + 1;
constexpr std::array<std::string_view, firstWater + kExtraCount> targets{
    "clash", "strike", "swing", "shot", "step", "engine", "rhythm",
    "waterentry", "swim", "dive", "underwater", "surface", "waves", "whistle"
};

std::vector<float> readWave(const Path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto length = stream.tellg();
    if (length < 44 || length > 16 * 1024 * 1024) throw std::runtime_error("wav-size");
    Bytes bytes(static_cast<std::size_t>(length));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), length)) throw std::runtime_error("wav-read");
    const auto u16 = [&](std::size_t p) { return unsigned(bytes[p]) | (unsigned(bytes[p+1]) << 8); };
    const auto u32 = [&](std::size_t p) { return u16(p) | (u16(p+2) << 16); };
    const auto tag = [&](std::size_t p, const char* text) { return std::memcmp(&bytes[p], text, 4) == 0; };
    if (!tag(0, "RIFF") || !tag(8, "WAVE") || u32(4) != bytes.size() - 8) throw std::runtime_error("wav-header");
    unsigned format = 0, rate = 0, channels = 0, bits = 0, align = 0;
    std::size_t data = 0, size = 0;
    for (std::size_t p = 12; p + 8 <= bytes.size();) {
        const auto n = u32(p + 4);
        const auto body = p + 8;
        if (n > bytes.size() - body) throw std::runtime_error("wav-chunk");
        if (tag(p, "fmt ") && n >= 16) {
            format = u16(body);
            channels = u16(body + 2);
            rate = u32(body + 4);
            align = u16(body + 12);
            bits = u16(body + 14);
        } else if (tag(p, "data")) {
            data = body;
            size = n;
        }
        p = body + n + (n & 1);
    }
    if ((channels != 1 && channels != 2) || rate < 8000 || rate > 96000 ||
        !((format == 1 && (bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32)) ||
        align != channels * bits / 8 || size % align != 0) throw std::runtime_error("wav-format");
    const auto frames = size / align;
    if (frames < rate / 10 || frames > rate * 15) throw std::runtime_error("wav-duration");
    const auto sample = [&](std::size_t p) {
        if (format == 3) {
            const auto v = std::bit_cast<float>(u32(p));
            if (!std::isfinite(v)) throw std::runtime_error("wav-value");
            return std::clamp(v, -1.0F, 1.0F);
        }
        const unsigned word = bits == 16 ? u16(p) << 16 :
            bits == 24 ? (u16(p) << 8) | (unsigned(bytes[p+2]) << 24) : u32(p);
        return std::bit_cast<std::int32_t>(word) / 2147483648.0F;
    };
    std::vector<float> mono(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto p = data + i * align;
        mono[i] = channels == 1 ? sample(p) : (sample(p) + sample(p + bits / 8)) * 0.5F;
    }
    std::vector<float> stereo(frames * Apex6EventRecognizer::kInputRate / rate * 2);
    for (std::size_t i = 0; i < stereo.size() / 2; ++i) {
        const double at = static_cast<double>(i) * rate / Apex6EventRecognizer::kInputRate;
        const auto k = static_cast<std::size_t>(at);
        stereo[2*i] = stereo[2*i+1] = std::lerp(mono[k], mono[(std::min)(k+1, frames-1)], static_cast<float>(at-k));
    }
    return stereo;
}

struct Clip {
    bool positive;
    bool validation;
    std::vector<float> features;
};

} // namespace

// Keep the projection and recurrent layers frozen. Cache the exact states from
// the runtime recognizer once, then optimize a single logistic output.
class Apex6SoundTrainer {
public:
    void train(std::string_view target) {
        const auto it = std::find(targets.begin(), targets.end(), target);
        if (it == targets.end()) throw std::runtime_error("target");
        const auto index = static_cast<std::size_t>(it - targets.begin());
        std::string line;
        const auto path = [](const std::string& value) {
            return Path(std::u8string(value.begin(), value.end()));
        };
        if (!std::getline(std::cin, line) || line.empty()) throw std::runtime_error("source");
        Path found;
        auto model = cli::readAudioHapticModel(path(line), found);
        std::string error;
        if (!net_.parse(model, error) || !net_.hasEffects()) throw std::runtime_error("model");
        // WTR1 keeps the original ASBE payload intact. Each new head owns
        // one row of GRU weights followed by its bias, enabled by a mask bit.
        static_assert(std::endian::native == std::endian::little);
        const auto rowBytes = net_.hidden_ * sizeof(float);
        std::size_t weightsAt, biasAt;
        if (index >= firstWater) {
            const auto slot = index - firstWater;
            const auto stride = rowBytes + sizeof(float);
            model.resize(net_.baseBytes_ + 8 + kExtraCount * stride, 0);
            const auto mask = net_.waterMask_ | (1U << slot);
            std::memcpy(model.data() + net_.baseBytes_, &net_.kWaterMagic, 4);
            std::memcpy(model.data() + net_.baseBytes_ + 4, &mask, 4);
            weightsAt = net_.baseBytes_ + 8 + slot * stride;
            biasAt = weightsAt + rowBytes;
        } else {
            const auto row = index == kApex6EffectCount ? net_.rhythmOutput_ : net_.effectOutputs_[index];
            if (std::count(net_.effectOutputs_.begin(), net_.effectOutputs_.end(), row) +
                    (row == net_.rhythmOutput_) + (row == net_.secondActionOutput_) != 1)
                throw std::runtime_error("shared-output");
            const auto biases = net_.baseBytes_ - net_.outputs_ * sizeof(float);
            weightsAt = biases - (net_.outputs_ - row) * rowBytes;
            biasAt = biases + row * sizeof(float);
        }
        if (!std::getline(std::cin, line) || line.empty()) throw std::runtime_error("destination");
        const Path destination = path(line);
        if (std::filesystem::exists(destination)) throw std::runtime_error("exists");
        std::array<std::vector<Path>, 2> paths;
        while (std::getline(std::cin, line)) {
            if (line.size() < 2 || (line[0] != '+' && line[0] != '-')) throw std::runtime_error("list");
            const auto wav = std::filesystem::canonical(path(line.substr(1)));
            for (const auto& group : paths)
                for (const auto& other : group)
                    if (std::filesystem::equivalent(wav, other)) throw std::runtime_error("duplicate");
            auto& group = paths[line[0] == '+'];
            if (group.size() >= 64) throw std::runtime_error("limit");
            group.push_back(wav);
        }
        if (paths[0].empty() || paths[1].empty()) throw std::runtime_error("labels");
        const bool validate = paths[0].size() >= 3 && paths[1].size() >= 3;
        std::size_t frames = 0;
        for (unsigned label = 0; label < 2; ++label) {
            for (const auto& wav : paths[label]) {
                const auto input = readWave(wav);
                frames += input.size() / 2;
                if (frames > 120 * net_.kInputRate) throw std::runtime_error("limit");
                net_.reset();
                std::vector<float> scores, states;
                net_.process(input.data(), input.size()/2, scores, nullptr, nullptr, &states);
                Clip clip{label == 1, validate && wav == paths[label].back(), {}};
                // Exclude silence around positive events from positive labels.
                for (std::size_t t = 0; t < scores.size(); ++t) {
                    const auto begin = input.begin() + t * 960;
                    if (label && std::none_of(begin, begin + 2400, [](float v) { return std::abs(v) > 0.001F; }))
                        continue;
                    const auto start = states.begin() + t * net_.hidden_;
                    clip.features.insert(clip.features.end(), start, start + net_.hidden_);
                }
                if (clip.features.empty()) throw std::runtime_error("silent");
                clips_.push_back(std::move(clip));
            }
            counts_[label] = paths[label].size() - (validate ? 1 : 0);
        }

        std::vector<float> weights(net_.hidden_ + 1);
        std::memcpy(weights.data(), model.data() + weightsAt, rowBytes);
        std::memcpy(&weights.back(), model.data() + biasAt, sizeof(float));
        const auto original = weights;
        auto best = original;
        const double before = loss(original, validate);
        double after = before;
        for (unsigned epoch = 0; epoch < 40; ++epoch) {
            std::vector<double> gradient(weights.size());
            loss(weights, false, &gradient);
            for (std::size_t j = 0; j < weights.size(); ++j)
                weights[j] -= static_cast<float>(0.035 * (gradient[j] + 0.08 * (weights[j] - original[j])));
            const auto metric = loss(weights, validate);
            if (metric < after) {
                best = weights;
                after = metric;
            }
        }
        if (!(after < before)) throw std::runtime_error("no-improvement");

        std::memcpy(model.data() + weightsAt, best.data(), rowBytes);
        std::memcpy(model.data() + biasAt, &best.back(), sizeof(float));
        if (!net_.parse(model, error)) throw std::runtime_error("invalid-result");
        std::ofstream output(destination, std::ios::binary);
        output.write(reinterpret_cast<const char*>(model.data()), model.size());
        output.close();
        if (!output) throw std::runtime_error("write");
        std::cout << (validate ? "validation" : "training") << ' ' << before << ' ' << after << '\n';
    }

private:
    // Equal class and clip weights prevent a long background clip dominating.
    double loss(const std::vector<float>& w, bool validation, std::vector<double>* gradient = nullptr) const {
        double total = 0;
        for (const auto& clip : clips_) {
            if (clip.validation != validation) continue;
            const auto n = clip.features.size() / net_.hidden_;
            const double scale = 0.5 / n / (validation ? 1 : counts_[clip.positive]);
            for (std::size_t t = 0; t < n; ++t) {
                const auto* x = clip.features.data() + t * net_.hidden_;
                const double z = std::inner_product(x, x + net_.hidden_, w.begin(), double(w.back()));
                total += scale * ((std::max)(z, 0.0) - clip.positive * z + std::log1p(std::exp(-std::abs(z))));
                if (!gradient) continue;
                const double delta = scale * (1.0 / (1.0 + std::exp(-z)) - clip.positive);
                for (std::size_t j = 0; j < net_.hidden_; ++j) (*gradient)[j] += delta * x[j];
                gradient->back() += delta;
            }
        }
        return total;
    }

    Apex6EventRecognizer net_;
    std::vector<Clip> clips_;
    std::array<std::size_t, 2> counts_{};
};

} // namespace asb::dualsense

namespace asb::cli {

int commandRecordSound(int argc, char** argv) {
    std::uint32_t pid = 0;
    const std::string_view value = argc == 3 ? argv[2] : "";
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), pid);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || pid == 0) return 2;
#ifdef _WIN32
    if (_isatty(_fileno(stdout)) || _setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
#endif
    constexpr std::size_t sampleCount = 2 * 2 * platform::ProcessAudioCapture::kSampleRate;
    std::vector<std::int16_t> pcm;
    pcm.reserve(sampleCount);
    std::string error;
    platform::ProcessAudioCapture capture;
    if (!capture.start(pid, [&](const float* input, std::size_t frames) {
            for (std::size_t i = 0; i < frames * 2 && pcm.size() < sampleCount; ++i) {
                const auto v = std::isfinite(input[i]) ? std::clamp(input[i], -1.0F, 1.0F) : 0.0F;
                pcm.push_back(static_cast<std::int16_t>(std::round(v * 32767)));
            }
        }, error)) {
        std::cerr << error << '\n';
        return 3;
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (capture.running() && capture.stats().frames < sampleCount / 2 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    capture.stop();
    if (pcm.size() != sampleCount ||
        std::none_of(pcm.begin(), pcm.end(), [](int s) { return std::abs(s) > 32; })) return 4;
    constexpr std::uint32_t bytes = sampleCount * sizeof(std::int16_t);
    const auto write = [](auto word) { std::cout.write(reinterpret_cast<const char*>(&word), sizeof(word)); };
    std::cout.write("RIFF", 4);
    write(bytes + 36U);
    std::cout.write("WAVEfmt ", 8);
    write(16U);
    write(std::uint16_t{1});
    write(std::uint16_t{2});
    write(platform::ProcessAudioCapture::kSampleRate);
    write(platform::ProcessAudioCapture::kSampleRate * 4U);
    write(std::uint16_t{4});
    write(std::uint16_t{16});
    std::cout.write("data", 4);
    write(bytes);
    std::cout.write(reinterpret_cast<const char*>(pcm.data()), bytes);
    return std::cout ? 0 : 5;
}

int commandTrainSound(int argc, char** argv) {
    try {
        dualsense::Apex6SoundTrainer trainer;
        trainer.train(argc == 3 ? argv[2] : "");
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}

} // namespace asb::cli
