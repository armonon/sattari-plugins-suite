import AVFoundation
import CoreML
import Foundation

struct StemSeparationProgress: Sendable {
    let fraction: Double
    let completedWindows: Int
    let totalWindows: Int
    /// Internal processing milestone; final files are available only after completion.
    let firstRegionSeconds: Double?
}

struct StemSeparationResult: Sendable {
    let directory: URL
    let inputURL: URL
    /// Drums, bass, music (model's "other"), vocals. Never independently normalized.
    let stemURLs: [URL]
    let durationSeconds: Double
    let sampleRate: Double
    let processingSeconds: Double
    let firstRegionSeconds: Double
    let reportURL: URL
}

/// Native Core ML, bounded file-to-four-stem prototype. One serial worker per
/// instance. Never instantiate or call this from an audio render callback.
final class SCNetSeparator {
    private let model: MLModel
    private let inputName: String
    private let outputName: String
    private let dsp: SCNetDSP
    private let modelLoadSeconds: Double
    private let modelURL: URL
    static let names = ["drums", "bass", "music", "vocals"]
    private static func now() -> Double { Double(DispatchTime.now().uptimeNanoseconds) / 1e9 }

    init(modelURL: URL) throws {
        let started = Self.now()
        let configuration = MLModelConfiguration()
        configuration.computeUnits = .cpuAndGPU
        let compiled = modelURL.pathExtension == "mlpackage" ? try MLModel.compileModel(at: modelURL) : modelURL
        model = try MLModel(contentsOf: compiled, configuration: configuration)
        let inputs = model.modelDescription.inputDescriptionsByName
        let outputs = model.modelDescription.outputDescriptionsByName
        guard inputs.count == 1, outputs.count == 1,
              let input = inputs.first, let output = outputs.first,
              input.value.multiArrayConstraint?.shape.map(\.intValue) == [1, 4, 2049, 338],
              output.value.multiArrayConstraint?.shape.map(\.intValue) == [1, 4, 4, 2049, 338],
              input.value.multiArrayConstraint?.dataType == .float16,
              output.value.multiArrayConstraint?.dataType == .float16 else {
            throw StemLabError.message("This is not the supported SCNet four-stem FP16 spectral model.")
        }
        inputName = input.key
        outputName = output.key
        dsp = try SCNetDSP()
        self.modelURL = modelURL
        modelLoadSeconds = Self.now() - started
    }

    private func predict(_ normalized: [Float16]) throws -> [Float16] {
        let array = try MLMultiArray(shape: [1, 4, 2049, 338], dataType: .float16)
        guard array.strides.map(\.intValue) == [2770248, 692562, 338, 1], normalized.count == array.count else {
            throw StemLabError.message("Unexpected Core ML input storage layout.")
        }
        normalized.withUnsafeBufferPointer {
            array.dataPointer.assumingMemoryBound(to: Float16.self).update(from: $0.baseAddress!, count: $0.count)
        }
        let input = try MLDictionaryFeatureProvider(dictionary: [inputName: MLFeatureValue(multiArray: array)])
        let prediction = try model.prediction(from: input)
        guard let output = prediction.featureValue(for: outputName)?.multiArrayValue,
              output.shape.map(\.intValue) == [1, 4, 4, 2049, 338], output.dataType == .float16 else {
            throw StemLabError.message("Core ML returned an incompatible four-stem tensor.")
        }
        let strides = output.strides.map(\.intValue)
        guard strides.allSatisfy({ $0 > 0 }) else { throw StemLabError.message("Invalid Core ML output strides.") }
        let pointer = output.dataPointer.assumingMemoryBound(to: Float16.self)
        var result = [Float16](repeating: 0, count: output.count)
        // The native backend pads 338-frame rows; never treat output as contiguous.
        for stem in 0..<4 {
            for channel in 0..<4 {
                for bin in 0..<2049 {
                    let source = stem * strides[1] + channel * strides[2] + bin * strides[3]
                    let destination = ((stem * 4 + channel) * 2049 + bin) * 338
                    for frame in 0..<338 { result[destination + frame] = pointer[source + frame * strides[4]] }
                }
            }
        }
        guard result.allSatisfy(\.isFinite) else { throw StemLabError.message("The model returned non-finite audio data.") }
        return result
    }

    func separate(inputURL: URL, outputDirectory: URL,
                  progress: @escaping @Sendable (StemSeparationProgress) -> Void,
                  isCancelled: @escaping @Sendable () -> Bool = { false }) throws -> StemSeparationResult {
        let started = Self.now()
        let manager = FileManager.default
        // Only a new directory is accepted. Failure cleanup can never remove user files.
        guard !manager.fileExists(atPath: outputDirectory.path) else {
            throw StemLabError.message("Choose a new output directory; existing files will not be overwritten.")
        }
        try manager.createDirectory(at: outputDirectory, withIntermediateDirectories: true)
        var succeeded = false
        defer { if !succeeded { try? manager.removeItem(at: outputDirectory) } }
        if isCancelled() { throw CancellationError() }
        let decodedURL = outputDirectory.appendingPathComponent("input.wav")
        let frames = try StemAudioIO.decode(inputURL, to: decodedURL, cancelled: isCancelled)
        let decodeSeconds = Self.now() - started
        let source = try AVAudioFile(forReading: decodedURL)
        let stemURLs = Self.names.map { outputDirectory.appendingPathComponent($0 + ".wav") }
        var writers = try stemURLs.map(StemAudioIO.writer)
        let window = SCNetDSP.segmentSamples, hop = window / 2
        // Weighted, normalized 50% overlap. Positive edge weights preserve the
        // beginning/end of a file. This is an explicit host chunking policy.
        let weights = (0..<window).map { Float(min($0 + 1, window - $0)) / Float(hop) }
        var accumulated = Array(repeating: [Float](repeating: 0, count: window), count: 8)
        var denominator = [Float](repeating: 0, count: window)
        let totalWindows = frames <= window ? 1 : 1 + (frames - window + hop - 1) / hop
        var timings: [[String: Any]] = []
        var peaks = [Double](repeating: 0, count: 4)
        var energy = [Double](repeating: 0, count: 4)
        var residualEnergy = 0.0, inputEnergy = 0.0
        var firstRegionSeconds = 0.0
        var written = 0
        progress(StemSeparationProgress(fraction: 0, completedWindows: 0, totalWindows: totalWindows, firstRegionSeconds: nil))
        for index in 0..<totalWindows {
            if isCancelled() { throw CancellationError() }
            let start = index * hop
            let count = min(window, frames - start)
            let timing: [String: Any] = try autoreleasepool {
                let readStarted = Self.now()
                let (left, right) = try StemAudioIO.readWindow(source, start: start, count: count, window: window)
                let analysisStarted = Self.now()
                let analysis = try dsp.analyze(left: left, right: right)
                let predictionStarted = Self.now()
                let spectrum = try predict(analysis.normalizedSpectrum)
                if isCancelled() { throw CancellationError() }
                let synthesisStarted = Self.now()
                let stems = try dsp.synthesize(normalizedSpectrum: spectrum, analysis: analysis, sourceCount: 4)
                let writeStarted = Self.now()
                for sample in 0..<count {
                    denominator[sample] += weights[sample]
                    for stem in 0..<4 {
                        accumulated[stem * 2][sample] += stems[stem].left[sample] * weights[sample]
                        accumulated[stem * 2 + 1][sample] += stems[stem].right[sample] * weights[sample]
                    }
                }
                let outputCount = index == totalWindows - 1 ? frames - written : hop
                guard let buffer = AVAudioPCMBuffer(pcmFormat: StemAudioIO.format, frameCapacity: AVAudioFrameCount(outputCount)) else {
                    throw StemLabError.message("Could not allocate output buffer.")
                }
                buffer.frameLength = AVAudioFrameCount(outputCount)
                for stem in 0..<4 {
                    for channel in 0..<2 {
                        for sample in 0..<outputCount {
                            let value = accumulated[stem * 2 + channel][sample] / denominator[sample]
                            guard value.isFinite else { throw StemLabError.message("Invalid reconstructed waveform.") }
                            accumulated[stem * 2 + channel][sample] = value
                            buffer.floatChannelData![channel][sample] = value
                            peaks[stem] = max(peaks[stem], abs(Double(value)))
                            energy[stem] += Double(value) * Double(value)
                        }
                    }
                    try writers[stem].write(from: buffer)
                }
                // Reconstruction residual is a technical diagnostic, not stem quality.
                for channel in 0..<2 {
                    let original = channel == 0 ? left : right
                    for sample in 0..<outputCount {
                        let sum = (0..<4).reduce(Float(0)) { $0 + accumulated[$1 * 2 + channel][sample] }
                        let difference = Double(sum - original[sample])
                        residualEnergy += difference * difference
                        inputEnergy += Double(original[sample]) * Double(original[sample])
                    }
                }
                written += outputCount
                if index < totalWindows - 1 {
                    for channel in 0..<8 {
                        for sample in 0..<hop { accumulated[channel][sample] = accumulated[channel][sample + hop] }
                        for sample in hop..<window { accumulated[channel][sample] = 0 }
                    }
                    for sample in 0..<hop { denominator[sample] = denominator[sample + hop] }
                    for sample in hop..<window { denominator[sample] = 0 }
                }
                return ["index": index, "source_start_frame": start, "source_frames": count,
                        "read_seconds": analysisStarted - readStarted,
                        "analysis_seconds": predictionStarted - analysisStarted,
                        "prediction_and_copy_seconds": synthesisStarted - predictionStarted,
                        "synthesis_seconds": writeStarted - synthesisStarted,
                        "write_and_metrics_seconds": Self.now() - writeStarted]
            }
            timings.append(timing)
            if index == 0 { firstRegionSeconds = Self.now() - started }
            progress(StemSeparationProgress(fraction: Double(written) / Double(frames), completedWindows: index + 1,
                                           totalWindows: totalWindows, firstRegionSeconds: firstRegionSeconds))
        }
        // Close WAV writers before validating or exposing them to the player.
        writers.removeAll()
        for url in stemURLs {
            let check = try AVAudioFile(forReading: url)
            guard check.length == AVAudioFramePosition(frames), check.processingFormat.sampleRate == StemAudioIO.rate,
                  check.processingFormat.channelCount == 2 else { throw StemLabError.message("Stem file validation failed.") }
        }
        guard written == frames else { throw StemLabError.message("Incorrect output length.") }
        if isCancelled() { throw CancellationError() }
        let seconds = Self.now() - started
        let duration = Double(frames) / StemAudioIO.rate
        let reportURL = outputDirectory.appendingPathComponent("report.json")
        let report: [String: Any] = [
            "schema": "StemDeck.native-four-stem.v1", "created_utc": ISO8601DateFormatter().string(from: Date()),
            "model": modelURL.lastPathComponent, "compute_units_requested": "cpuAndGPU", "model_load_seconds": modelLoadSeconds,
            "sample_rate": StemAudioIO.rate, "channels": 2, "frames_per_stem": frames, "duration_seconds": duration,
            "stem_order": Self.names, "model_other_maps_to": "music", "decode_seconds": decodeSeconds,
            "processing_seconds": seconds, "load_and_processing_seconds": modelLoadSeconds + seconds,
            "processing_to_audio_ratio": seconds / duration,
            "first_processed_region_seconds": firstRegionSeconds, "first_processed_region_frames": totalWindows == 1 ? frames : hop,
            "first_processed_region_is_auditionable_before_completion": false,
            "files_ready_seconds_excluding_model_load": seconds, "window_samples": window, "window_hop_samples": hop,
            "overlap_policy": "positive triangular weights, normalized overlap-add; 50 percent overlap",
            "stem_peaks": peaks, "stem_rms": energy.map { sqrt($0 / Double(frames * 2)) },
            "reconstruction_residual_rms": sqrt(residualEnergy / Double(frames * 2)),
            "input_rms": sqrt(inputEnergy / Double(frames * 2)), "finite_and_lengths_verified": true,
            "windows": timings,
            "limitations": ["File-based prototype, not causal microphone separation.", "No iPhone latency, thermal, battery, or music-quality qualification implied.", "Four complete files become available together after processing."]
        ]
        try JSONSerialization.data(withJSONObject: report, options: [.prettyPrinted, .sortedKeys]).write(to: reportURL, options: .atomic)
        succeeded = true
        return StemSeparationResult(directory: outputDirectory, inputURL: decodedURL, stemURLs: stemURLs,
                                    durationSeconds: duration, sampleRate: StemAudioIO.rate,
                                    processingSeconds: seconds, firstRegionSeconds: firstRegionSeconds, reportURL: reportURL)
    }
}
