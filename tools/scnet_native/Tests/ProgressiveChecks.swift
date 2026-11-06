import AVFoundation
import Foundation

private func clockSeconds() -> Double { Double(DispatchTime.now().uptimeNanoseconds) / 1e9 }

private func emit(_ object: [String: Any]) {
    if let data = try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys]),
       let line = String(data: data, encoding: .utf8) { print(line); fflush(stdout) }
}

private func require(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    if !condition() { throw StemLabError.message("Progressive check failed: " + message) }
}

/// The separator calls this serially. The lock also makes cancellation polling
/// and the final result inspection safe if the worker's implementation changes.
private final class RegionRecorder: @unchecked Sendable {
    private let lock = NSLock()
    private var regions: [StemStreamRegion] = []
    private var callbackTimes: [Double] = []
    private var validationTimes: [Double] = []
    private var firstFailure: String?
    private var firstPublishedWavCount: Int?
    private let outputDirectory: URL
    let processingStart: Double

    init(processingStart: Double, outputDirectory: URL) {
        self.processingStart = processingStart
        self.outputDirectory = outputDirectory
    }

    func receive(_ region: StemStreamRegion) {
        let callbackTime = clockSeconds() - processingStart
        let validationStart = clockSeconds()
        lock.lock()
        defer { lock.unlock() }
        guard firstFailure == nil else { return }
        do {
            let expectedStart = regions.last.map { $0.startFrame + Int64($0.frameCount) } ?? 0
            try require(region.index == regions.count, "region indexes must be contiguous")
            try require(region.startFrame == expectedStart, "regions must not overlap or leave gaps")
            try require(region.frameCount > 0 && region.startFrame + Int64(region.frameCount) <= region.totalFrames,
                        "region must be within the track")
            try require(region.sampleRate == 44_100, "region sample rate")
            try require(region.stemURLs.count == 4 && Set(region.stemURLs).count == 4, "four distinct stem files published atomically")
            if let prior = regions.last {
                try require(region.elapsedSeconds >= prior.elapsedSeconds, "publication timestamps must be monotonic")
            }
            for url in region.stemURLs {
                // Open and read during the callback, before the producer resumes.
                // A path to an unfinished WAV header will fail this check.
                let file = try AVAudioFile(forReading: url, commonFormat: .pcmFormatFloat32, interleaved: false)
                try require(file.length == Int64(region.frameCount), "published file must already have its final frame count")
                try require(file.processingFormat.sampleRate == region.sampleRate && file.processingFormat.channelCount == 2,
                            "published file format")
                let buffer = AVAudioPCMBuffer(pcmFormat: file.processingFormat, frameCapacity: 16_384)!
                var read = 0
                while read < region.frameCount {
                    let count = min(16_384, region.frameCount - read)
                    try file.read(into: buffer, frameCount: AVAudioFrameCount(count))
                    try require(Int(buffer.frameLength) == count, "published WAV must be fully readable immediately")
                    for channel in 0..<2 {
                        let values = buffer.floatChannelData![channel]
                        for sample in 0..<count { try require(values[sample].isFinite, "published samples must be finite") }
                    }
                    read += count
                }
            }
            if regions.isEmpty {
                let regionRoot = outputDirectory.appendingPathComponent("regions")
                let files = FileManager.default.enumerator(at: regionRoot, includingPropertiesForKeys: [.isRegularFileKey])
                firstPublishedWavCount = (files?.allObjects as? [URL] ?? []).filter { $0.pathExtension.lowercased() == "wav" }.count
            }
            regions.append(region)
            callbackTimes.append(callbackTime)
            validationTimes.append(clockSeconds() - validationStart)
            emit(["event": "region_verified", "index": region.index, "start_frame": region.startFrame,
                  "frames": region.frameCount, "callback_seconds": callbackTime,
                  "total_frames": region.totalFrames, "four_complete_wavs_read_before_callback_return": true])
        } catch { firstFailure = error.localizedDescription }
    }

    var failed: Bool { lock.lock(); defer { lock.unlock() }; return firstFailure != nil }

    func verifyFinal(_ result: StemSeparationResult, loadSeconds: Double, completionSeconds: Double) throws -> [String: Any] {
        lock.lock()
        defer { lock.unlock() }
        if let firstFailure { throw StemLabError.message(firstFailure) }
        try require(!regions.isEmpty, "at least one region must be delivered")
        try require(result.stemURLs.count == 4, "four final files")
        let firstOutput = try AVAudioFile(forReading: result.stemURLs[0])
        let total = firstOutput.length
        try require(regions.last!.totalFrames == total, "final region must carry the exact track length")
        try require(regions.last!.startFrame + Int64(regions.last!.frameCount) == total, "all regions must cover the complete track exactly")
        try require(callbackTimes[0] < completionSeconds, "first callback must happen before completion")
        if total > Int64(SCNetDSP.segmentSamples) {
            try require(regions.count > 1 && Int64(regions[0].frameCount) < total, "a long track must publish before the whole track is available")
            try require(firstPublishedWavCount == 4, "later chunk WAVs must not already exist at the first callback")
        }
        var comparedSamples: Int64 = 0
        for stem in 0..<4 {
            let whole = try AVAudioFile(forReading: result.stemURLs[stem], commonFormat: .pcmFormatFloat32, interleaved: false)
            try require(whole.length == total, "final output length")
            let wholeBuffer = AVAudioPCMBuffer(pcmFormat: whole.processingFormat, frameCapacity: 16_384)!
            for region in regions {
                let part = try AVAudioFile(forReading: region.stemURLs[stem], commonFormat: .pcmFormatFloat32, interleaved: false)
                let partBuffer = AVAudioPCMBuffer(pcmFormat: part.processingFormat, frameCapacity: 16_384)!
                var consumed = 0
                while consumed < region.frameCount {
                    let count = min(16_384, region.frameCount - consumed)
                    try whole.read(into: wholeBuffer, frameCount: AVAudioFrameCount(count))
                    try part.read(into: partBuffer, frameCount: AVAudioFrameCount(count))
                    try require(wholeBuffer.frameLength == partBuffer.frameLength && Int(partBuffer.frameLength) == count,
                                "concatenated region read length")
                    for channel in 0..<2 {
                        let a = wholeBuffer.floatChannelData![channel], b = partBuffer.floatChannelData![channel]
                        for frame in 0..<count {
                            try require(a[frame].bitPattern == b[frame].bitPattern,
                                        "region PCM must be bit-identical to final PCM, including chunk boundaries")
                        }
                    }
                    comparedSamples += Int64(count * 2)
                    consumed += count
                }
            }
            try require(whole.framePosition == whole.length, "no missing final tail")
        }
        // This is a producer-deadline calculation, not an audio-device test.
        // Real transport/audible start is measured separately in the app.
        let hypotheticalStart = callbackTimes[0] + 0.080
        let margins = regions.indices.dropFirst().map { index in
            hypotheticalStart + Double(regions[index].startFrame) / 44_100 - callbackTimes[index]
        }
        return [
            "schema": "StemDeck.progressive-pipeline-validation.v1",
            "region_count": regions.count, "frames_per_stem": total,
            "all_four_regions_contiguous_and_playable_during_callback": true,
            "first_callback_before_track_completion": true,
            "only_first_chunk_set_existed_at_first_callback": firstPublishedWavCount == 4,
            "region_pcm_bit_identical_to_final_wavs": true,
            "pcm_samples_compared": comparedSamples,
            "first_region_callback_seconds_model_already_constructed": callbackTimes[0],
            "model_construction_seconds": loadSeconds,
            "model_construction_plus_first_region_callback_seconds": loadSeconds + callbackTimes[0],
            "callback_validation_seconds": validationTimes.reduce(0, +),
            "complete_processing_seconds_including_callback_validation": completionSeconds,
            "producer_deadline_assumed_audio_start_seconds": hypotheticalStart,
            "producer_deadline_minimum_margin_seconds": margins.min() as Any? ?? NSNull(),
            "producer_deadline_misses": margins.filter { $0 < 0 }.count,
            "producer_deadline_is_actual_device_playback_measurement": false,
            "scope": "Single real inference run with immediate in-callback file validation and final PCM parity. No second model run. Model/OS caches uncontrolled; model construction does not imply cold OS caches. This test adds measured callback verification overhead. Audio-device start and underruns require separate transport measurements."
        ]
    }
}

@main
struct ProgressiveChecks {
    static func main() {
        do {
            guard CommandLine.arguments.count == 4 else {
                throw StemLabError.message("Usage: progressive-checks MODEL.mlmodelc INPUT_AUDIO NEW_OUTPUT_DIRECTORY")
            }
            emit(["event": "start", "mode": "real progressive four-stem pipeline verification"])
            let loadStart = clockSeconds()
            let separator = try SCNetSeparator(modelURL: URL(fileURLWithPath: CommandLine.arguments[1]))
            let loadSeconds = clockSeconds() - loadStart
            let processingStart = clockSeconds()
            let output = URL(fileURLWithPath: CommandLine.arguments[3])
            let recorder = RegionRecorder(processingStart: processingStart, outputDirectory: output)
            let result = try separator.separate(
                inputURL: URL(fileURLWithPath: CommandLine.arguments[2]),
                outputDirectory: output,
                onRegion: { recorder.receive($0) }, progress: { _ in }, isCancelled: { recorder.failed }
            )
            let completionSeconds = clockSeconds() - processingStart
            let report = try recorder.verifyFinal(result, loadSeconds: loadSeconds, completionSeconds: completionSeconds)
            let url = result.directory.appendingPathComponent("progressive-validation.json")
            try JSONSerialization.data(withJSONObject: report, options: [.prettyPrinted, .sortedKeys]).write(to: url, options: .atomic)
            emit(["event": "complete", "report": url.path, "validation": report])
        } catch {
            emit(["event": "error", "message": error.localizedDescription])
            exit(1)
        }
    }
}
