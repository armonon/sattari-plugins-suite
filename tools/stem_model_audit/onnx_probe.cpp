// Isolated graph benchmark. Synthetic tensors do not establish musical quality.
#include <onnxruntime_cxx_api.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;
double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
std::string quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out + '"';
}
std::string shapeText(const std::vector<int64_t>& dims) {
    std::ostringstream out; out << '[';
    for (size_t i = 0; i < dims.size(); ++i) { if (i) out << ','; out << dims[i]; }
    return out.str() + ']';
}
int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "model passes [shape_override_or_dash] [threads]\n"; return 2; }
    try {
        const int passes = std::stoi(argv[2]);
        const int threads = argc > 4 ? std::stoi(argv[4]) : 2;
        const bool magnitude = std::getenv("STEM_AUDIT_NONNEGATIVE") != nullptr;
        const bool roundInput = std::getenv("STEM_AUDIT_ROUND_INPUT_F16") != nullptr;
        const char* dump = std::getenv("STEM_AUDIT_DUMP");
        const char* profile = std::getenv("STEM_AUDIT_PROFILE");
        if (passes < 0 || passes > 8 || threads < 1 || threads > 4) return 2;
        std::cout << "{\"event\":\"start\",\"runtime\":" << quote(Ort::GetVersionString())
                  << ",\"provider\":\"CPU\",\"threads\":" << threads
                  << ",\"seed\":1729,\"input_distribution\":" << quote(magnitude ? "abs(uniform(-0.5,0.5))" : "uniform(-0.5,0.5)")
                  << ",\"profiling\":" << (profile ? "true" : "false")
                  << ",\"input_rounded_to_f16\":" << (roundInput ? "true" : "false")
                  << ",\"fixture\":\"deterministic synthetic input tensor; no audio quality claim\"}" << std::endl;
        Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "stem-model-audit");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(threads);
        options.SetInterOpNumThreads(1);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.AddConfigEntry("session.intra_op.allow_spinning", "0");
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        if (profile) options.EnableProfiling(profile);
        const auto loadStart = Clock::now();
        Ort::Session session(env, argv[1], options);
        std::cout << "{\"event\":\"loaded\",\"session_ms\":" << ms(loadStart) << '}' << std::endl;
        Ort::AllocatorWithDefaultOptions allocator;
        std::vector<std::string> inputs, outputs;
        std::vector<std::vector<int64_t>> shapes;
        for (size_t i = 0; i < session.GetInputCount(); ++i) {
            auto name = session.GetInputNameAllocated(i, allocator);
            inputs.emplace_back(name.get());
            const auto type = session.GetInputTypeInfo(i);
            const auto info = type.GetTensorTypeAndShapeInfo();
            shapes.push_back(info.GetShape());
            std::cout << "{\"event\":\"input\",\"name\":" << quote(inputs.back())
                      << ",\"type\":" << info.GetElementType() << ",\"shape\":" << shapeText(shapes.back()) << '}' << std::endl;
            if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) return 3;
        }
        for (size_t i = 0; i < session.GetOutputCount(); ++i) {
            auto name = session.GetOutputNameAllocated(i, allocator);
            outputs.emplace_back(name.get());
            const auto type = session.GetOutputTypeInfo(i);
            const auto info = type.GetTensorTypeAndShapeInfo();
            std::cout << "{\"event\":\"output\",\"name\":" << quote(outputs.back())
                      << ",\"type\":" << info.GetElementType() << ",\"shape\":" << shapeText(info.GetShape()) << '}' << std::endl;
        }
        if (passes == 0) { std::cout << "{\"event\":\"complete\",\"metadata_only\":true}" << std::endl; return 0; }
        if (argc > 3 && std::string(argv[3]) != "-") {
            if (inputs.size() != 1) return 3;
            std::vector<int64_t> overrideShape;
            std::istringstream stream(argv[3]); std::string item;
            while (std::getline(stream, item, ',')) overrideShape.push_back(std::stoll(item));
            if (overrideShape.size() != shapes[0].size()) return 3;
            for (size_t j = 0; j < overrideShape.size(); ++j)
                if (shapes[0][j] > 0 && shapes[0][j] != overrideShape[j]) return 3;
            shapes[0] = overrideShape;
        }
        auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        std::vector<std::vector<float>> storage;
        std::vector<Ort::Value> tensors;
        std::vector<const char*> inNames, outNames;
        storage.reserve(inputs.size()); tensors.reserve(inputs.size());
        for (size_t i = 0; i < inputs.size(); ++i) {
            size_t count = 1;
            for (auto d : shapes[i]) {
                if (d <= 0 || static_cast<size_t>(d) > 50000000 / count) return 3;
                count *= static_cast<size_t>(d);
            }
            storage.emplace_back(count);
            uint32_t state = 1729;
            for (float& x : storage.back()) { state = 1664525 * state + 1013904223; x = float(state >> 8) / 16777216.0f - .5f; if (magnitude) x = std::abs(x); if (roundInput) x = float((_Float16)x); }
            tensors.push_back(Ort::Value::CreateTensor<float>(memory, storage.back().data(), count, shapes[i].data(), shapes[i].size()));
            inNames.push_back(inputs[i].c_str());
        }
        for (auto& name : outputs) outNames.push_back(name.c_str());
        for (int pass = 0; pass < passes; ++pass) {
            const auto start = Clock::now();
            auto result = session.Run(Ort::RunOptions{nullptr}, inNames.data(), tensors.data(), tensors.size(), outNames.data(), outNames.size());
            const double elapsed = ms(start); // excludes finite/RMS scans below
            bool finite = true; double energy = 0; size_t values = 0;
            for (auto& output : result) {
                auto info = output.GetTensorTypeAndShapeInfo();
                if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) return 4;
                const auto n = info.GetElementCount(); const float* data = output.GetTensorData<float>();
                for (size_t i = 0; i < n; ++i) { finite &= std::isfinite(data[i]); energy += double(data[i]) * data[i]; }
                values += n;
                if (dump && pass == 0) {
                    if (result.size() != 1) return 4;
                    std::ofstream file(dump, std::ios::binary);
                    file.write(reinterpret_cast<const char*>(data), n * sizeof(float));
                    if (!file) return 4;
                }
            }
            std::cout << "{\"event\":\"pass\",\"pass\":" << pass << ",\"run_ms\":" << elapsed
                      << ",\"finite\":" << (finite ? "true" : "false") << ",\"output_values\":" << values
                      << ",\"rms\":" << (finite && values ? std::sqrt(energy / values) : 0) << '}' << std::endl;
            if (!finite || values == 0) return 4;
        }
        if (profile) { auto path = session.EndProfilingAllocated(allocator); std::cout << "{\"event\":\"profile\",\"path\":" << quote(path.get()) << '}' << std::endl; }
        std::cout << "{\"event\":\"complete\"}" << std::endl;
    } catch (const std::exception& e) {
        std::cout << "{\"event\":\"error\",\"message\":" << quote(e.what()) << '}' << std::endl; return 1;
    }
}
