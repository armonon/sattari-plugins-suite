// Isolated four-model acquisition benchmark. No STFT, ratio masks, reconstruction,
// playback or musical-quality measurement is performed here.
#include <onnxruntime_cxx_api.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr std::array<const char*, 4> stems { "vocals", "drums", "bass", "other" };
constexpr std::array<int64_t, 4> inputShape { 2, 1, 512, 1024 };
constexpr size_t inputValues = 2u * 512u * 1024u;

double milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::string quote(const std::string& value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') {
            result += '\\';
            result += static_cast<char>(c);
        } else if (c < 0x20) {
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else {
            result += static_cast<char>(c);
        }
    }
    return result + '"';
}

template <typename T>
void arrayJson(const std::array<T, 4>& values) {
    std::cout << '[';
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) std::cout << ',';
        std::cout << values[i];
    }
    std::cout << ']';
}

void validateSession(Ort::Session& session, const std::string& stem) {
    if (session.GetInputCount() != 1 || session.GetOutputCount() != 1)
        throw std::runtime_error(stem + ": expected exactly one input and one output");
    Ort::AllocatorWithDefaultOptions allocator;
    const auto inputName = session.GetInputNameAllocated(0, allocator);
    const auto outputName = session.GetOutputNameAllocated(0, allocator);
    if (std::string(inputName.get()) != "x" || std::string(outputName.get()) != "y")
        throw std::runtime_error(stem + ": expected input x and output y");
    const auto inputType = session.GetInputTypeInfo(0);
    const auto outputType = session.GetOutputTypeInfo(0);
    const auto inputInfo = inputType.GetTensorTypeAndShapeInfo();
    const auto outputInfo = outputType.GetTensorTypeAndShapeInfo();
    if (inputInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
        || outputInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)
        throw std::runtime_error(stem + ": expected float32 input and output");
    if (inputInfo.GetShape() != std::vector<int64_t> { 2, -1, 512, 1024 })
        throw std::runtime_error(stem + ": expected declared input shape [2,-1,512,1024]");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: spleeter_four_probe model_directory passes\n";
        return 2;
    }
    try {
        size_t parsed = 0;
        const int passes = std::stoi(argv[2], &parsed);
        if (parsed != std::string(argv[2]).size() || passes < 1 || passes > 8)
            throw std::runtime_error("passes must be an integer from 1 through 8");
        const std::filesystem::path directory(argv[1]);
        std::array<std::filesystem::path, 4> paths;
        for (size_t i = 0; i < stems.size(); ++i) {
            paths[i] = directory / (std::string(stems[i]) + ".onnx");
            if (!std::filesystem::is_regular_file(paths[i]))
                throw std::runtime_error("missing model: " + paths[i].string());
        }

        std::cout << std::setprecision(12);
        std::cout << "{\"event\":\"start\",\"runtime\":" << quote(Ort::GetVersionString())
                  << ",\"provider\":\"CPU\",\"threads_per_session\":2,\"sessions\":4"
                  << ",\"passes\":" << passes << ",\"seed\":1729"
                  << ",\"input_distribution\":\"abs(uniform(-0.5,0.5))\""
                  << ",\"input_shape\":[2,1,512,1024]"
                  << ",\"stem_order\":[\"vocals\",\"drums\",\"bass\",\"other\"]"
                  << ",\"model_directory\":" << quote(directory.string())
                  << ",\"fixture\":\"synthetic magnitude tensor; no masks, reconstruction or quality claim\""
                  << ",\"timing\":\"sequential four-model acquisition; output checks excluded\"}"
                  << std::endl;

        Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "spleeter-four-audit");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(2);
        options.SetInterOpNumThreads(1);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.AddConfigEntry("session.intra_op.allow_spinning", "0");
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

        std::array<std::unique_ptr<Ort::Session>, 4> sessions;
        std::array<double, 4> loadTimes {};
        const auto loadStart = Clock::now();
        for (size_t i = 0; i < stems.size(); ++i) {
            const auto start = Clock::now();
            sessions[i] = std::make_unique<Ort::Session>(env, paths[i].c_str(), options);
            loadTimes[i] = milliseconds(start);
            validateSession(*sessions[i], stems[i]);
        }
        const double totalLoad = milliseconds(loadStart);
        std::cout << "{\"event\":\"loaded\",\"total_ms\":" << totalLoad
                  << ",\"per_stem_session_ms\":";
        arrayJson(loadTimes);
        std::cout << ",\"all_four_sessions_resident\":true}" << std::endl;

        std::vector<float> input(inputValues);
        std::uint32_t state = 1729;
        for (float& value : input) {
            state = 1664525u * state + 1013904223u;
            value = std::abs(static_cast<float>(state >> 8) / 16777216.0f - 0.5f);
        }
        auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto tensor = Ort::Value::CreateTensor<float>(memory, input.data(), input.size(),
                                                     inputShape.data(), inputShape.size());
        const char* inputNames[] { "x" };
        const char* outputNames[] { "y" };
        const std::vector<int64_t> expectedOutput(inputShape.begin(), inputShape.end());

        for (int pass = 0; pass < passes; ++pass) {
            // Keep every result alive until all four predictions and scans finish.
            // All four sessions also remain resident for the entire process.
            std::vector<Ort::Value> retained;
            retained.reserve(stems.size());
            std::array<double, 4> runTimes {};
            const auto passStart = Clock::now();
            for (size_t i = 0; i < stems.size(); ++i) {
                const auto start = Clock::now();
                auto result = sessions[i]->Run(Ort::RunOptions { nullptr }, inputNames,
                                               &tensor, 1, outputNames, 1);
                runTimes[i] = milliseconds(start);
                if (result.size() != 1)
                    throw std::runtime_error(std::string(stems[i]) + ": missing prediction");
                retained.push_back(std::move(result.front()));
            }
            const double elapsed = milliseconds(passStart);

            bool finite = true;
            std::array<size_t, 4> outputValues {};
            std::array<double, 4> rms {};
            for (size_t i = 0; i < stems.size(); ++i) {
                if (!retained[i].IsTensor())
                    throw std::runtime_error(std::string(stems[i]) + ": output is not a tensor");
                const auto info = retained[i].GetTensorTypeAndShapeInfo();
                if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
                    || info.GetShape() != expectedOutput
                    || info.GetElementCount() != inputValues)
                    throw std::runtime_error(std::string(stems[i]) + ": unexpected or empty output");
                outputValues[i] = info.GetElementCount();
                const float* samples = retained[i].GetTensorData<float>();
                bool stemFinite = true;
                double energy = 0;
                for (size_t j = 0; j < outputValues[i]; ++j) {
                    const double value = samples[j];
                    stemFinite &= std::isfinite(value);
                    energy += value * value;
                }
                finite &= stemFinite;
                rms[i] = stemFinite ? std::sqrt(energy / outputValues[i]) : 0;
            }
            std::cout << "{\"event\":\"pass\",\"pass\":" << pass
                      << ",\"run_ms\":" << elapsed << ",\"per_stem_run_ms\":";
            arrayJson(runTimes);
            std::cout << ",\"finite\":" << (finite ? "true" : "false")
                      << ",\"output_values\":";
            arrayJson(outputValues);
            std::cout << ",\"per_stem_rms\":";
            arrayJson(rms);
            std::cout << ",\"all_four_outputs_retained\":true}" << std::endl;
            if (!finite) return 4;
        }
        std::cout << "{\"event\":\"complete\",\"passes\":" << passes << '}' << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cout << "{\"event\":\"error\",\"message\":" << quote(error.what()) << '}' << std::endl;
        return 1;
    }
}
