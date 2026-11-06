import AVFoundation
import SwiftUI

/// PCM reads happen on a background loader. Only complete four-stem sets
/// cross onto the transport, and no model work runs in the render callback.
@MainActor
final class StemPlayback: ObservableObject {
    @Published private(set) var isPlaying = false
    @Published private(set) var isBuffering = false
    @Published private(set) var isReady = false
    @Published private(set) var isComplete = false
    @Published private(set) var position: Double = 0
    @Published private(set) var duration: Double = 0
    @Published private(set) var preparedDuration: Double = 0
    @Published private(set) var underrunCount = 0
    @Published private(set) var residentRegionCount = 0
    @Published private(set) var maxResidentRegionCount = 0
    @Published private(set) var levels: [Float] = [1, 1, 1, 1]
    @Published private(set) var muted: [Bool] = [false, false, false, false]
    @Published var master: Float = 0.7 {
        didSet { engine.mainMixerNode.outputVolume = master }
    }
    var onFirstPlayable: (() -> Void)?
    var onFirstRenderObserved: ((Double) -> Void)?
    var onFailure: ((Error) -> Void)?

    private struct Region: Sendable {
        let index: Int
        let start: Int64
        let count: Int
        let fileOffset: Int64
        let urls: [URL]
        var end: Int64 { start + Int64(count) }
    }
    private final class Buffers: @unchecked Sendable {
        let index: Int
        let start: Int64
        let count: Int
        let audio: [AVAudioPCMBuffer]
        init(index: Int, start: Int64, count: Int, audio: [AVAudioPCMBuffer]) {
            self.index = index; self.start = start; self.count = count; self.audio = audio
        }
        var end: Int64 { start + Int64(count) }
    }
    private let rate = 44_100.0
    private let engine = AVAudioEngine()
    private let limiter = AVAudioUnitEffect(audioComponentDescription: AudioComponentDescription(
        componentType: kAudioUnitType_Effect, componentSubType: kAudioUnitSubType_PeakLimiter,
        componentManufacturer: kAudioUnitManufacturer_Apple, componentFlags: 0, componentFlagsMask: 0))
    private let nodes = (0..<4).map { _ in AVAudioPlayerNode() }
    private var regions: [Region] = []
    private var buffers: [Int: Buffers] = [:]
    private var loading = false
    private var generation = UUID()
    private var nextLoadIndex = 0
    private var nextScheduleIndex = 0
    private var startFrame: Int64 = 0
    private var preparedFrames: Int64 = 0
    private var totalFrames: Int64 = 0
    private var scheduledEndFrame: Int64 = 0
    private var wantsPlayback = false
    private var firstPlayableDelivered = false
    private var firstRenderDelivered = false
    private var timer: Timer?
    private let capacity = 3 // Bounded PCM cache; older regions remain file-backed.

    #if STEMLAB_TESTING
    var diagnosticNodePlaying: [Bool] { nodes.map { $0.isPlaying } }
    func diagnosticNodeClockSnapshots() -> [(sampleTime: Int64, hostTime: UInt64)] {
        nodes.compactMap {
            guard let render = $0.lastRenderTime, let player = $0.playerTime(forNodeTime: render) else { return nil }
            return (player.sampleTime, render.hostTime)
        }
    }
    #endif

    init() {
        let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: rate, channels: 2, interleaved: false)!
        nodes.forEach { engine.attach($0); engine.connect($0, to: engine.mainMixerNode, format: format) }
        engine.attach(limiter)
        engine.connect(engine.mainMixerNode, to: limiter, format: nil)
        engine.connect(limiter, to: engine.outputNode, format: nil)
        engine.mainMixerNode.outputVolume = master
        engine.prepare()
    }

    /// Invalidate pending reads and completions before a job is cancelled/deleted.
    func reset(totalFrames: Int64 = 0) {
        halt(at: 0, keepIntent: false)
        regions.removeAll()
        nextLoadIndex = 0; nextScheduleIndex = 0
        preparedFrames = 0
        self.totalFrames = max(0, totalFrames)
        duration = Double(self.totalFrames) / rate
        preparedDuration = 0
        isComplete = false
        isReady = false
        firstPlayableDelivered = false
        firstRenderDelivered = false
        underrunCount = 0
        maxResidentRegionCount = 0
    }

    func append(_ region: StemStreamRegion) throws {
        guard !isComplete, region.index == regions.count, region.startFrame == preparedFrames,
              region.frameCount > 0, region.frameCount <= SCNetDSP.segmentSamples,
              region.sampleRate == rate, region.stemURLs.count == 4,
              Set(region.stemURLs).count == 4,
              region.totalFrames >= region.startFrame + Int64(region.frameCount) else {
            throw StemLabError.message("A complete, contiguous four-stem region is required.")
        }
        regions.append(Region(index: region.index, start: region.startFrame, count: region.frameCount,
                              fileOffset: 0, urls: region.stemURLs))
        preparedFrames += Int64(region.frameCount)
        totalFrames = max(preparedFrames, region.totalFrames)
        duration = Double(totalFrames) / rate
        preparedDuration = Double(preparedFrames) / rate
        pump()
    }

    func finish(totalFrames: Int64) throws {
        guard totalFrames > 0, preparedFrames == totalFrames else {
            throw StemLabError.message("Completed stems do not cover the complete track.")
        }
        self.totalFrames = totalFrames
        duration = Double(totalFrames) / rate
        isComplete = true
        if isBuffering && startFrame >= totalFrames { finishPlayback() }
        pump()
    }

    /// Backwards-compatible cache audition; even whole WAVs load in bounded chunks.
    func load(_ urls: [URL]) throws {
        reset()
        guard urls.count == 4 else { throw StemLabError.message("Four separated WAV files are required.") }
        let files = try urls.map { try AVAudioFile(forReading: $0) }
        guard let first = files.first, first.length > 0,
              files.allSatisfy({ $0.length == first.length && $0.processingFormat.sampleRate == rate && $0.processingFormat.channelCount == 2 }) else {
            throw StemLabError.message("Stem files must have matching stereo 44.1 kHz audio.")
        }
        let frames = Int64(first.length), size = SCNetDSP.segmentSamples / 2
        var start: Int64 = 0
        while start < frames {
            let count = min(size, Int(frames - start))
            regions.append(Region(index: regions.count, start: start, count: count, fileOffset: start, urls: urls))
            start += Int64(count)
        }
        preparedFrames = frames; totalFrames = frames
        duration = Double(frames) / rate; preparedDuration = duration; isComplete = true
        pump()
    }

    func play() throws {
        guard !isPlaying else { return }
        if isComplete && startFrame >= totalFrames { halt(at: 0, keepIntent: true) }
        wantsPlayback = true
        if let first = buffers[nextScheduleIndex], first.start == startFrame {
            try beginPlayback()
        } else {
            isBuffering = true
            pump()
        }
    }

    func pause() {
        wantsPlayback = false
        let frame = currentFrame()
        halt(at: min(preparedFrames, frame), keepIntent: false)
        pump()
    }

    func seek(to seconds: Double) throws {
        guard seconds.isFinite else { return }
        let resume = wantsPlayback
        let bounded = min(preparedDuration, max(0, seconds))
        let frame = min(preparedFrames, Int64((bounded * rate).rounded()))
        halt(at: frame, keepIntent: resume)
        if isComplete && frame >= totalFrames { finishPlayback(); return }
        if resume { isBuffering = true }
        pump()
    }

    func stop(reset: Bool = true) {
        halt(at: reset ? 0 : min(preparedFrames, currentFrame()), keepIntent: false)
        pump()
    }

    func setLevel(_ index: Int, _ level: Float) {
        guard nodes.indices.contains(index), level.isFinite else { return }
        levels[index] = min(1, max(0, level)); updateGain(index)
    }
    func toggleMute(_ index: Int) {
        guard nodes.indices.contains(index) else { return }
        muted[index].toggle(); updateGain(index)
    }
    private func updateGain(_ index: Int) { nodes[index].volume = muted[index] ? 0 : levels[index] }

    private func halt(at frame: Int64, keepIntent: Bool) {
        generation = UUID() // Old loader/completion callbacks cannot affect this timeline.
        timer?.invalidate(); timer = nil
        nodes.forEach { $0.stop() }
        buffers.removeAll(); residentRegionCount = 0; loading = false
        startFrame = frame; scheduledEndFrame = frame
        position = Double(frame) / rate
        nextLoadIndex = regions.firstIndex(where: { $0.end > frame }) ?? regions.count
        nextScheduleIndex = nextLoadIndex
        isPlaying = false; isBuffering = false; wantsPlayback = keepIntent
    }

    private func currentFrame() -> Int64 {
        guard isPlaying, let time = nodes[0].lastRenderTime,
              let player = nodes[0].playerTime(forNodeTime: time) else { return startFrame }
        return min(scheduledEndFrame, startFrame + max(0, player.sampleTime))
    }

    private func pump() {
        guard !loading, buffers.count < capacity, nextLoadIndex < regions.count else { return }
        let region = regions[nextLoadIndex]
        let offset = max(0, startFrame - region.start)
        guard offset < Int64(region.count) else { return }
        let token = generation
        loading = true
        Task.detached(priority: .userInitiated) { [weak self] in
            do {
                let loaded = try Self.read(region, skip: Int(offset))
                await self?.accept(loaded, generation: token)
            } catch {
                await self?.loadFailed(error, generation: token)
            }
        }
    }

    nonisolated private static func read(_ region: Region, skip: Int) throws -> Buffers {
        let count = region.count - skip
        let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 44_100, channels: 2, interleaved: false)!
        var audio: [AVAudioPCMBuffer] = []
        for url in region.urls {
            let file = try AVAudioFile(forReading: url, commonFormat: .pcmFormatFloat32, interleaved: false)
            guard file.processingFormat.sampleRate == 44_100, file.processingFormat.channelCount == 2,
                  file.length >= region.fileOffset + Int64(region.count),
                  let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(count)) else {
                throw StemLabError.message("A prepared stem region is incomplete or incompatible.")
            }
            file.framePosition = region.fileOffset + Int64(skip)
            try file.read(into: buffer, frameCount: AVAudioFrameCount(count))
            guard Int(buffer.frameLength) == count else { throw StemLabError.message("A prepared stem region ended unexpectedly.") }
            audio.append(buffer)
        }
        return Buffers(index: region.index, start: region.start + Int64(skip), count: count, audio: audio)
    }

    private func accept(_ loaded: Buffers, generation token: UUID) {
        guard generation == token, loaded.index == nextLoadIndex else { return }
        // A delayed main-thread delivery must not schedule any lane in the past.
        if isPlaying { updatePosition() }
        guard generation == token else { return }
        loading = false
        buffers[loaded.index] = loaded
        nextLoadIndex += 1
        residentRegionCount = buffers.count
        maxResidentRegionCount = max(maxResidentRegionCount, residentRegionCount)
        isReady = true
        if !firstPlayableDelivered { firstPlayableDelivered = true; onFirstPlayable?() }
        do {
            if wantsPlayback && !isPlaying { try beginPlayback() }
            else if isPlaying { scheduleReady() }
        } catch { loadFailed(error, generation: token); return }
        pump()
    }

    private func loadFailed(_ error: Error, generation token: UUID) {
        guard generation == token else { return }
        halt(at: min(preparedFrames, currentFrame()), keepIntent: false)
        isReady = false
        onFailure?(error)
    }

    private func beginPlayback() throws {
        guard buffers[nextScheduleIndex]?.start == startFrame else { isBuffering = true; return }
        #if os(iOS)
        try AVAudioSession.sharedInstance().setCategory(.playback, mode: .default, options: [])
        try AVAudioSession.sharedInstance().setActive(true)
        #endif
        if !engine.isRunning { try engine.start() }
        scheduleReady()
        let when = AVAudioTime(hostTime: mach_absolute_time() + AVAudioTime.hostTime(forSeconds: 0.08))
        nodes.forEach { $0.play(at: when) }
        isPlaying = true; isBuffering = false
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.updatePosition() }
        }
    }

    private func scheduleReady() {
        while let region = buffers[nextScheduleIndex] {
            let sampleTime = region.start - startFrame
            guard sampleTime >= 0 else { return }
            let when = AVAudioTime(sampleTime: sampleTime, atRate: rate)
            let token = generation
            for index in 0..<4 {
                if index == 3 {
                    nodes[index].scheduleBuffer(region.audio[index], at: when, options: [], completionCallbackType: .dataPlayedBack) { [weak self] _ in
                        Task { @MainActor in self?.completed(region.index, end: region.end, generation: token) }
                    }
                } else {
                    nodes[index].scheduleBuffer(region.audio[index], at: when, options: [])
                }
            }
            scheduledEndFrame = region.end
            nextScheduleIndex += 1
        }
    }

    private func completed(_ index: Int, end: Int64, generation token: UUID) {
        guard generation == token else { return }
        buffers.removeValue(forKey: index)
        residentRegionCount = buffers.count
        updatePosition()
        pump()
    }

    private func updatePosition() {
        guard isPlaying, let render = nodes[0].lastRenderTime,
              let player = nodes[0].playerTime(forNodeTime: render) else { return }
        let raw = startFrame + max(0, player.sampleTime)
        position = Double(min(raw, scheduledEndFrame)) / rate
        if !firstRenderDelivered && player.sampleTime > 0 {
            firstRenderDelivered = true
            onFirstRenderObserved?(position)
        }
        if raw >= scheduledEndFrame {
            if isComplete && scheduledEndFrame >= totalFrames { finishPlayback() }
            else {
                let boundary = scheduledEndFrame
                underrunCount += 1
                halt(at: boundary, keepIntent: wantsPlayback)
                isBuffering = wantsPlayback
                pump()
            }
        }
    }

    private func finishPlayback() {
        halt(at: totalFrames, keepIntent: false)
        isBuffering = false
    }
}
