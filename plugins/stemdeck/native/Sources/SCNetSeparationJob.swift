import AVFoundation
import Foundation

/// A single track's state, stepped by the product's shared serial model worker.
/// A step never prepares an entire song: ordinary progression uses one model
/// window, a cold seek uses two. Cached target regions can be republished.
final class SCNetSeparationJob {
    private let separator: SCNetSeparator
    private let directory: URL
    private let decodedURL: URL
    private let stemURLs: [URL]
    private let cancellation: @Sendable () -> Bool
    private let started = ProcessInfo.processInfo.systemUptime
    private let hop = SCNetDSP.segmentSamples / 2
    private var source: StemWindowSource?
    private var writers: [AVAudioFile] = []
    private var frames = 0
    private var modelCount = 0
    private var chunks: [Int: StemStreamRegion] = [:]
    private var nextExport = 0
    private var exportedFrames = 0
    private var cachedModelIndex = -1
    private var cachedModel: [SCNetDSP.StereoAudio] = []
    private var lastTarget = -1
    private var replayedLastStep = false
    private var cancelled = false
    private var firstReady: Double?
    private var firstDecodedFrames = 0
    private(set) var result: StemSeparationResult?
    var isComplete: Bool { result != nil }
    var progress: StemSeparationProgress {
        StemSeparationProgress(fraction: Double(chunks.count) / Double(max(1, modelCount)),
                               completedWindows: chunks.count, totalWindows: modelCount,
                               firstRegionSeconds: firstReady)
    }

    init(separator: SCNetSeparator, inputURL: URL, outputDirectory: URL,
         isCancelled: @escaping @Sendable () -> Bool) throws {
        self.separator = separator
        directory = outputDirectory
        decodedURL = outputDirectory.appendingPathComponent("input.wav")
        stemURLs = SCNetSeparator.names.map { outputDirectory.appendingPathComponent($0 + ".wav") }
        cancellation = isCancelled
        let fm = FileManager.default
        guard !fm.fileExists(atPath: directory.path) else { throw StemLabError.message("Output directory already exists.") }
        try fm.createDirectory(at: directory.appendingPathComponent("regions"), withIntermediateDirectories: true)
        do {
            source = try StemWindowSource(input: inputURL, decodedOutput: decodedURL, cancelled: isCancelled)
            frames = source!.estimatedFrames
            modelCount = Self.windowCount(frames)
            writers = try stemURLs.map(StemAudioIO.writer)
        } catch {
            writers.removeAll(); source = nil
            try? fm.removeItem(at: directory)
            throw error
        }
    }

    deinit { if !isComplete { cancel() } }

    func cancel() {
        guard !cancelled, !isComplete else { return }
        cancelled = true
        writers.removeAll(); source = nil; cachedModel.removeAll()
        // Staging ownership belongs to the provider. Published immutable files
        // remain valid until that owner has stopped all consumers and removes it.
        try? Data("Incomplete cooperative stem job.\n".utf8).write(to: directory.appendingPathComponent("INCOMPLETE.txt"))
    }

    private static func windowCount(_ frames: Int) -> Int {
        let n = SCNetDSP.segmentSamples, h = n / 2
        return frames <= n ? 1 : 1 + (frames - n + h - 1) / h
    }

    private func checkCancellation() throws {
        if cancelled || cancellation() { cancel(); throw CancellationError() }
    }

    private func modelWindow(_ index: Int) throws -> [SCNetDSP.StereoAudio] {
        if index == cachedModelIndex { return cachedModel }
        try checkCancellation()
        guard let source else { throw CancellationError() }
        let input = try source.window(start: index * hop, count: SCNetDSP.segmentSamples)
        frames = input.totalFrames
        modelCount = Self.windowCount(frames)
        let rendered = try separator.renderWindow(left: input.left, right: input.right)
        try checkCancellation()
        cachedModelIndex = index; cachedModel = rendered
        return rendered
    }

    /// priorityFrame is on the 44.1 kHz model clock. All state/model calls are
    /// serial; no work from this object belongs on the audio callback.
    func step(priorityFrame: Int64? = nil) throws -> StemStreamRegion? {
        // One pool per cooperative turn is essential on the long-lived C++
        // provider worker: prediction/decode temporaries must not accumulate
        // for the length of a DJ set. Returned Swift PCM and region URLs survive.
        try autoreleasepool { try stepInPool(priorityFrame: priorityFrame) }
    }

    private func stepInPool(priorityFrame: Int64?) throws -> StemStreamRegion? {
        try checkCancellation()
        if isComplete { return nil }
        let free = try FileManager.default.attributesOfFileSystem(forPath: directory.path)[.systemFreeSize] as? NSNumber
        guard let free, free.int64Value >= 64 * 1024 * 1024 else {
            throw StemLabError.message("Not enough free disk space to continue stem preparation.")
        }
        let target = min(modelCount - 1, max(0, Int(min(Int64(max(0, frames - 1)), max(0, priorityFrame ?? 0))) / hop))
        if target != lastTarget, !replayedLastStep, let ready = chunks[target] {
            lastTarget = target; replayedLastStep = true
            return ready
        }
        // A replay deferred for fairness is still pending next turn. Do not mark
        // an unpublished target served merely because its PCM exists on disk.
        replayedLastStep = false
        if chunks.count == modelCount {
            try flushOneExportRegion()
            if nextExport == modelCount { try finish() }
            return nil
        }
        let index = (target..<modelCount).first(where: { chunks[$0] == nil })
            ?? (0..<target).first(where: { chunks[$0] == nil })!
        let previous = index > 0 ? try modelWindow(index - 1) : nil
        let current = try modelWindow(index)
        guard index < modelCount else { throw StemLabError.message("Decoded source duration changed unexpectedly.") }
        let count = index == modelCount - 1 ? frames - index * hop : hop
        guard count > 0, count <= SCNetDSP.segmentSamples,
              let buffer = AVAudioPCMBuffer(pcmFormat: StemAudioIO.format, frameCapacity: AVAudioFrameCount(count)) else {
            throw StemLabError.message("Invalid native stem region size.")
        }
        buffer.frameLength = AVAudioFrameCount(count)
        var urls: [URL] = []
        for stem in 0..<4 {
            for channel in 0..<2 {
                let now = channel == 0 ? current[stem].left : current[stem].right
                let before = previous.map { channel == 0 ? $0[stem].left : $0[stem].right }
                for sample in 0..<count {
                    let currentWeight = Float(min(sample + 1, SCNetDSP.segmentSamples - sample)) / Float(hop)
                    var weighted = now[sample] * currentWeight
                    var denominator = currentWeight
                    if let before, sample < hop {
                        let previousWeight = Float(min(sample + hop + 1, hop - sample)) / Float(hop)
                        // Preserve the sequential host's previous-then-current sum.
                        weighted = before[sample + hop] * previousWeight + weighted
                        denominator = previousWeight + currentWeight
                    }
                    let value = weighted / denominator
                    guard value.isFinite else { throw StemLabError.message("Non-finite native stem audio.") }
                    buffer.floatChannelData![channel][sample] = value
                }
            }
            let url = directory.appendingPathComponent("regions").appendingPathComponent(String(format: "%06d-%@.wav", index, SCNetSeparator.names[stem]))
            try autoreleasepool { let writer = try StemAudioIO.writer(url); try writer.write(from: buffer) }
            urls.append(url)
        }
        let elapsed = ProcessInfo.processInfo.systemUptime - started
        let region = StemStreamRegion(index: index, startFrame: Int64(index * hop), frameCount: count,
                                      sampleRate: StemAudioIO.rate, totalFrames: Int64(frames),
                                      stemURLs: urls, elapsedSeconds: elapsed)
        chunks[index] = region
        if index == target { lastTarget = target }
        if firstReady == nil { firstReady = elapsed; firstDecodedFrames = source?.decodedFrames ?? 0 }
        try flushOneExportRegion()
        if chunks.count == modelCount && nextExport == modelCount { try finish() }
        return region
    }

    /// At most one region is appended per step so closing a large seek gap does
    /// not monopolize the shared worker with hundreds of MB of export I/O.
    private func flushOneExportRegion() throws {
        guard let ready = chunks[nextExport] else { return }
        for stem in 0..<4 {
            let file = try AVAudioFile(forReading: ready.stemURLs[stem])
            guard file.length == Int64(ready.frameCount),
                  let buffer = AVAudioPCMBuffer(pcmFormat: StemAudioIO.format, frameCapacity: AVAudioFrameCount(ready.frameCount)) else {
                throw StemLabError.message("Prepared region is incomplete.")
            }
            try file.read(into: buffer, frameCount: AVAudioFrameCount(ready.frameCount))
            guard Int(buffer.frameLength) == ready.frameCount else { throw StemLabError.message("Prepared region is truncated.") }
            try writers[stem].write(from: buffer)
        }
        exportedFrames += ready.frameCount
        nextExport += 1
    }

    private func finish() throws {
        try checkCancellation()
        writers.removeAll()
        guard exportedFrames == frames else { throw StemLabError.message("Native export coverage is incomplete.") }
        for url in stemURLs {
            let file = try AVAudioFile(forReading: url)
            guard file.length == Int64(frames), file.processingFormat.sampleRate == StemAudioIO.rate,
                  file.processingFormat.channelCount == 2 else { throw StemLabError.message("Native stem export validation failed.") }
        }
        let elapsed = ProcessInfo.processInfo.systemUptime - started
        let reportURL = directory.appendingPathComponent("report.json")
        let report: [String: Any] = ["schema": "StemDeck.cooperative-stems.v3", "frames_per_stem": frames,
            "sample_rate": StemAudioIO.rate, "channels": 2, "duration_seconds": Double(frames) / StemAudioIO.rate,
            "processing_seconds": elapsed, "first_playable_region_seconds": firstReady ?? elapsed,
            "decoded_frames_at_first_region": firstDecodedFrames, "published_regions": chunks.count,
            "stem_order": SCNetSeparator.names, "finite_and_lengths_verified": true,
            "priority_seeks": true, "cooperative_steps": true]
        try JSONSerialization.data(withJSONObject: report, options: [.sortedKeys, .prettyPrinted]).write(to: reportURL, options: .atomic)
        // The decoded source is complete; drop its extra raw seek spool now.
        source = nil; cachedModel.removeAll()
        result = StemSeparationResult(directory: directory, inputURL: decodedURL, stemURLs: stemURLs,
            durationSeconds: Double(frames) / StemAudioIO.rate, sampleRate: StemAudioIO.rate,
            processingSeconds: elapsed, firstRegionSeconds: firstReady ?? elapsed, reportURL: reportURL)
    }
}
