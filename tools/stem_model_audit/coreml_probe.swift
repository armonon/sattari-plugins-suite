// Isolated spectral-core benchmark; no audio pipeline or quality claim.
import Foundation
import CoreML
import Darwin

func emit(_ data: [String: Any]) {
    let bytes = try! JSONSerialization.data(withJSONObject: data, options: [.sortedKeys])
    print(String(data: bytes, encoding: .utf8)!)
    fflush(stdout)
}
func now() -> Double { Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000 }

guard CommandLine.arguments.count >= 3,
      let passes = Int(CommandLine.arguments[2]), (1...8).contains(passes) else { exit(2) }
let url = URL(fileURLWithPath: CommandLine.arguments[1])
let compute = CommandLine.arguments.count > 3 ? CommandLine.arguments[3] : "cpuAndGPU"
let config = MLModelConfiguration()
switch compute {
case "cpuOnly": config.computeUnits = .cpuOnly
case "cpuAndGPU": config.computeUnits = .cpuAndGPU
case "all": config.computeUnits = .all
default: exit(2)
}
do {
    emit(["event": "start", "runtime": "native CoreML", "compute_units_requested": compute,
          "seed": 1729, "input_distribution": "uniform(-0.5,0.5), rounded to model input type",
          "fixture": "deterministic synthetic input tensor; no audio quality claim"])
    let loadStart = now()
    let model = try MLModel(contentsOf: url, configuration: config)
    emit(["event": "loaded", "session_ms": now() - loadStart])
    var features: [String: MLFeatureValue] = [:]
    for (name, description) in model.modelDescription.inputDescriptionsByName {
        guard let constraint = description.multiArrayConstraint else { throw NSError(domain: "audit", code: 1) }
        let shape = constraint.shape.map { $0.intValue }
        guard shape.allSatisfy({ $0 > 0 }), shape.reduce(1, *) <= 50_000_000 else { throw NSError(domain: "audit", code: 2) }
        emit(["event": "input", "name": name, "shape": shape, "type": constraint.dataType.rawValue])
        guard constraint.dataType == .float32 || constraint.dataType == .float16 else { throw NSError(domain: "audit-float-input-required", code: 3) }
        let array = try MLMultiArray(shape: constraint.shape, dataType: constraint.dataType)
        var state: UInt32 = 1729
        if constraint.dataType == .float16 {
            let pointer = array.dataPointer.bindMemory(to: Float16.self, capacity: array.count)
            for i in 0..<array.count { state = 1664525 &* state &+ 1013904223; pointer[i] = Float16(Float(state >> 8) / 16777216 - 0.5) }
        } else {
            let pointer = array.dataPointer.bindMemory(to: Float.self, capacity: array.count)
            for i in 0..<array.count { state = 1664525 &* state &+ 1013904223; pointer[i] = Float(state >> 8) / 16777216 - 0.5 }
        }
        features[name] = MLFeatureValue(multiArray: array)
    }
    let provider = try MLDictionaryFeatureProvider(dictionary: features)
    for pass in 0..<passes {
        try autoreleasepool {
            let start = now()
            let output = try model.prediction(from: provider)
            let elapsed = now() - start // excludes output scans and logging
            let materializeStart = now()
            for name in output.featureNames {
                if let array = output.featureValue(for: name)?.multiArrayValue, array.count > 0 {
                    // Force CPU-visible output before a separate validation scan.
                    _ = array.dataPointer
                    _ = array[0].doubleValue
                    _ = array[array.count - 1].doubleValue
                }
            }
            let materializeMs = now() - materializeStart
            var finite = true, energy: Double = 0
            var values = 0
            for name in output.featureNames {
                guard let array = output.featureValue(for: name)?.multiArrayValue else { continue }
                emit(["event": "output", "pass": pass, "name": name, "shape": array.shape.map { $0.intValue },
                      "strides": array.strides.map { $0.intValue }, "type": array.dataType.rawValue])
                let shape = array.shape.map { $0.intValue }, strides = array.strides.map { $0.intValue }
                guard !shape.isEmpty, strides.allSatisfy({ $0 >= 0 }),
                      array.dataType == .float32 || array.dataType == .float16 else {
                    throw NSError(domain: "audit-output-layout", code: 5)
                }
                let storageCount = 1 + zip(shape, strides).reduce(0) { $0 + ($1.0 - 1) * $1.1 }
                let f32 = array.dataPointer.assumingMemoryBound(to: Float.self)
                let f16 = array.dataPointer.assumingMemoryBound(to: Float16.self)
                let dumpPath = pass == 0 ? ProcessInfo.processInfo.environment["STEM_AUDIT_DUMP"] : nil
                var dump = dumpPath != nil ? [Float](repeating: 0, count: array.count) : []
                let width = shape.last!, rows = array.count / width
                // CoreML pads each time row (e.g. stride352 for338 values). Respect
                // those strides with typed access instead of millions of NSNumbers.
                for row in 0..<rows {
                    var index = row, offset = 0
                    if shape.count > 1 {
                        for d in (0..<(shape.count - 1)).reversed() {
                            offset += (index % shape[d]) * strides[d]; index /= shape[d]
                        }
                    }
                    for column in 0..<width {
                        let position = offset + column * strides.last!
                        precondition(position < storageCount)
                        let value = array.dataType == .float16 ? Float(f16[position]) : f32[position]
                        let x = Double(value); finite = finite && x.isFinite; energy += x * x
                        if dumpPath != nil { dump[row * width + column] = value }
                    }
                }
                if let path = dumpPath {
                    guard output.featureNames.count == 1 else { throw NSError(domain: "audit-single-output-dump", code: 6) }
                    try dump.withUnsafeBytes { try Data($0).write(to: URL(fileURLWithPath: path)) }
                }
                values += array.count
            }
            emit(["event": "pass", "pass": pass, "run_ms": elapsed, "finite": finite,
                  "materialize_ms": materializeMs, "predict_and_materialize_ms": elapsed + materializeMs,
                  "output_values": values, "rms": finite && values > 0 ? sqrt(energy / Double(values)) : 0])
            if !finite || values == 0 { throw NSError(domain: "audit-invalid-output", code: 4) }
        }
    }
    emit(["event": "complete"])
} catch {
    emit(["event": "error", "message": String(describing: error)])
    exit(1)
}
