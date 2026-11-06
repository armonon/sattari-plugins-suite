import AVFoundation
import CoreML
import Foundation

struct StemSeparationProgress: Sendable {
    let fraction: Double
    let completedWindows: Int
    let totalWindows: Int
    /// First committed four-stem region, including decode and file publication.
    let firstRegionSeconds: Double?
}

struct StemStreamRegion: Sendable {
    let index: Int
    let startFrame: Int64
    let frameCount: Int
    let sampleRate: Double
    /// Duration estimate until EOF; the final region/result carries the exact size.
    let totalFrames: Int64
    /// Four closed immutable chunk WAVs, drums/bass/music/vocals, published together.
    let stemURLs: [URL]
    let elapsedSeconds: Double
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
    private var modelWarmupSeconds = 0.0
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

    /// Optional app-start preparation, outside track-load timing. Retain this
    /// instance and report preparation separately from subsequent track loads.
    @discardableResult
    func warmUp() throws -> Double {
        if modelWarmupSeconds > 0 { return modelWarmupSeconds }
        let started = Self.now()
        // JUCE owns a long-lived C++ worker thread. Drain temporary Core ML /
        // Foundation objects here rather than retaining warmup tensors until exit.
        try autoreleasepool {
            _ = try predict([Float16](repeating: 0, count: SCNetDSP.spectrumElementCount))
        }
        modelWarmupSeconds = Self.now() - started
        return modelWarmupSeconds
    }

    /// Cooperative production job. Call step only from the shared serial worker.
    func makeJob(inputURL: URL, outputDirectory: URL,
                 isCancelled: @escaping @Sendable () -> Bool = { false }) throws -> SCNetSeparationJob {
        try SCNetSeparationJob(separator: self, inputURL: inputURL,
                              outputDirectory: outputDirectory, isCancelled: isCancelled)
    }

    func renderWindow(left: [Float], right: [Float]) throws -> [SCNetDSP.StereoAudio] {
        let analysis = try dsp.analyze(left: left, right: right)
        return try dsp.synthesize(normalizedSpectrum: predict(analysis.normalizedSpectrum), analysis: analysis, sourceCount: 4)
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
                  onRegion: (@Sendable (StemStreamRegion) -> Void)? = nil,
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
        var publishedRegions = 0
        defer {
            if !succeeded {
                if publishedRegions == 0 { try? manager.removeItem(at: outputDirectory) }
                else {
                    // A player may still hold these immutable files. Do not unlink
                    // published audio under a running transport after cancellation.
                    try? Data("Incomplete separation; retained published regions for safe playback shutdown.\n".utf8)
                        .write(to: outputDirectory.appendingPathComponent("INCOMPLETE.txt"))
                }
            }
        }
        if isCancelled() { throw CancellationError() }
        let decodedURL = outputDirectory.appendingPathComponent("input.wav")
        let source = try StemWindowSource(input: inputURL, decodedOutput: decodedURL, cancelled: isCancelled)
        var frames = source.estimatedFrames
        let regionsDirectory = outputDirectory.appendingPathComponent("regions", isDirectory: true)
        if onRegion != nil { try manager.createDirectory(at: regionsDirectory, withIntermediateDirectories: false) }
        let stemURLs = Self.names.map { outputDirectory.appendingPathComponent($0 + ".wav") }
        var writers = try stemURLs.map(StemAudioIO.writer)
        let window = SCNetDSP.segmentSamples, hop = window / 2
        // Weighted, normalized 50% overlap. Positive edge weights preserve the
        // beginning/end of a file. This is an explicit host chunking policy.
        let weights = (0..<window).map { Float(min($0 + 1, window - $0)) / Float(hop) }
        var accumulated = Array(repeating: [Float](repeating: 0, count: window), count: 8)
        var denominator = [Float](repeating: 0, count: window)
        var totalWindows = frames <= window ? 1 : 1 + (frames - window + hop - 1) / hop
        var timings: [[String: Any]] = []
        var peaks = [Double](repeating: 0, count: 4)
        var energy = [Double](repeating: 0, count: 4)
        var residualEnergy = 0.0, inputEnergy = 0.0
        var firstRegionSeconds = 0.0
        var decodedFramesAtFirstRegion = 0
        var firstRegionFrames = 0
        var decodeSeconds = 0.0
        var written = 0
        var index = 0
        var lastWindow = false
        var regionReadyTimes: [Double] = []
        progress(StemSeparationProgress(fraction: 0, completedWindows: 0, totalWindows: totalWindows, firstRegionSeconds: nil))
        while !lastWindow {
            if isCancelled() { throw CancellationError() }
            let start = index * hop
            let timing: [String: Any] = try autoreleasepool {
                let readStarted = Self.now()
                let decoded = try source.window(start: start, count: window)
                let left = decoded.left, right = decoded.right, count = decoded.validFrames
                frames = decoded.totalFrames
                lastWindow = decoded.isLast
                totalWindows = frames <= window ? 1 : 1 + (frames - window + hop - 1) / hop
                let analysisStarted = Self.now()
                decodeSeconds += analysisStarted - readStarted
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
                let outputCount = lastWindow ? count : hop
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
                if let onRegion {
                    var urls: [URL] = []
                    for stem in 0..<4 {
                        let url = regionsDirectory.appendingPathComponent(String(format: "%06d-%@.wav", index, Self.names[stem]))
                        for channel in 0..<2 {
                            for sample in 0..<outputCount { buffer.floatChannelData![channel][sample] = accumulated[stem * 2 + channel][sample] }
                        }
                        try autoreleasepool {
                            let file = try StemAudioIO.writer(url)
                            try file.write(from: buffer)
                        }
                        urls.append(url)
                    }
                    // All four writers are closed; future overlap cannot modify this prefix.
                    let ready = Self.now() - started
                    regionReadyTimes.append(ready)
                    publishedRegions += 1
                    onRegion(StemStreamRegion(index: index, startFrame: Int64(start), frameCount: outputCount,
                                              sampleRate: StemAudioIO.rate, totalFrames: Int64(frames),
                                              stemURLs: urls, elapsedSeconds: ready))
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
                if index == 0 { firstRegionFrames = outputCount }
                if !lastWindow {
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
            if index == 0 {
                firstRegionSeconds = regionReadyTimes.first ?? (Self.now() - started)
                decodedFramesAtFirstRegion = source.decodedFrames
            }
            progress(StemSeparationProgress(fraction: Double(written) / Double(frames), completedWindows: index + 1,
                                           totalWindows: totalWindows, firstRegionSeconds: firstRegionSeconds))
            index += 1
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
            "schema": "StemDeck.native-four-stem.v2", "created_utc": ISO8601DateFormatter().string(from: Date()),
            "model": modelURL.lastPathComponent, "compute_units_requested": "cpuAndGPU", "model_load_seconds": modelLoadSeconds,
            "model_warmup_seconds": modelWarmupSeconds,
            "sample_rate": StemAudioIO.rate, "channels": 2, "frames_per_stem": frames, "duration_seconds": duration,
            "stem_order": Self.names, "model_other_maps_to": "music", "decode_seconds": decodeSeconds,
            "processing_seconds": seconds, "load_and_processing_seconds": modelLoadSeconds + modelWarmupSeconds + seconds,
            "processing_to_audio_ratio": seconds / duration,
            "first_processed_region_seconds": firstRegionSeconds, "first_processed_region_frames": firstRegionFrames,
            "first_processed_region_is_auditionable_before_completion": onRegion != nil,
            "first_playable_region_seconds": onRegion != nil ? firstRegionSeconds as Any : NSNull(),
            "model_preparation_plus_first_region_seconds": modelLoadSeconds + modelWarmupSeconds + firstRegionSeconds,
            "decoded_frames_at_first_region": decodedFramesAtFirstRegion,
            "published_regions": publishedRegions, "region_ready_seconds": regionReadyTimes,
            "files_ready_seconds_excluding_model_load": seconds, "window_samples": window, "window_hop_samples": hop,
            "overlap_policy": "positive triangular weights, normalized overlap-add; 50 percent overlap",
            "stem_peaks": peaks, "stem_rms": energy.map { sqrt($0 / Double(frames * 2)) },
            "reconstruction_residual_rms": sqrt(residualEnergy / Double(frames * 2)),
            "input_rms": sqrt(inputEnergy / Double(frames * 2)), "finite_and_lengths_verified": true,
            "windows": timings,
            "limitations": ["DJ file playback only; not microphone separation.", "No iPhone latency, thermal, battery, or music-quality qualification implied.", "Progressive chunks are playable before complete exports; app scheduling latency is measured separately."]
        ]
        try JSONSerialization.data(withJSONObject: report, options: [.prettyPrinted, .sortedKeys]).write(to: reportURL, options: .atomic)
        succeeded = true
        return StemSeparationResult(directory: outputDirectory, inputURL: decodedURL, stemURLs: stemURLs,
                                    durationSeconds: duration, sampleRate: StemAudioIO.rate,
                                    processingSeconds: seconds, firstRegionSeconds: firstRegionSeconds, reportURL: reportURL)
    }
}
