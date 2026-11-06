import AppKit
import AVFoundation
import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    if !condition() { throw StemLabError.message("Playback check failed: " + message) }
}

@MainActor
private func waitFor(_ label: String, seconds: Double = 3, _ predicate: () -> Bool) async throws {
    let deadline = ProcessInfo.processInfo.systemUptime + seconds
    while !predicate() {
        if ProcessInfo.processInfo.systemUptime >= deadline { throw StemLabError.message("Timed out: " + label) }
        try await Task.sleep(nanoseconds: 10_000_000)
    }
}

private func fixture(_ directory: URL, index: Int, count: Int, total: Int64) throws -> StemStreamRegion {
    let format = StemAudioIO.format
    let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(count))!
    buffer.frameLength = AVAudioFrameCount(count)
    var urls: [URL] = []
    for stem in 0..<4 {
        for channel in 0..<2 {
            for frame in 0..<count {
                let frequency = Double(220 + stem * 110 + channel * 55)
                buffer.floatChannelData![channel][frame] = Float(0.02 * sin(2 * .pi * frequency * Double(frame) / 44_100))
            }
        }
        let url = directory.appendingPathComponent("\(index)-\(stem).wav")
        do { let file = try StemAudioIO.writer(url); try file.write(from: buffer) }
        urls.append(url)
    }
    return StemStreamRegion(index: index, startFrame: Int64(index * count), frameCount: count,
                            sampleRate: 44_100, totalFrames: total, stemURLs: urls, elapsedSeconds: Double(index))
}

@MainActor
private func checks() async throws {
    let directory = FileManager.default.temporaryDirectory.appendingPathComponent("stemlab-transport-" + UUID().uuidString)
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: directory) }
    let count = 8_820, total = Int64(8_820 * 4)
    let chunks = try (0..<4).map { try fixture(directory, index: $0, count: count, total: total) }
    let player = StemPlayback()
    player.master = 0 // Actual device graph is exercised without audible playback.
    var failure: String?
    var playableNotifications = 0
    var maximumClockSpread = 0.0
    func verifyFourClocks() throws {
        try require(player.diagnosticNodePlaying == [true, true, true, true], "all four nodes must be running")
        let clocks = player.diagnosticNodeClockSnapshots()
        try require(clocks.count == 4, "all four nodes must expose a rendered sample clock")
        let origins = clocks.map { Double($0.sampleTime) - AVAudioTime.seconds(forHostTime: $0.hostTime) * 44_100 }
        let spread = origins.max()! - origins.min()!
        maximumClockSpread = max(maximumClockSpread, spread)
        try require(spread <= 1, "four host-normalized sample clocks must agree within one frame")
    }
    player.onFailure = { failure = $0.localizedDescription }
    player.onFirstPlayable = { playableNotifications += 1 }
    player.reset(totalFrames: total)

    // Invalid metadata must not mutate the prepared range or enqueue partial lanes.
    var rejectedGap = false
    do {
        let wrong = StemStreamRegion(index: 0, startFrame: 1, frameCount: count, sampleRate: 44_100,
                                     totalFrames: total, stemURLs: chunks[0].stemURLs, elapsedSeconds: 0)
        try player.append(wrong)
    } catch { rejectedGap = true }
    try require(rejectedGap && player.preparedDuration == 0, "gap must be rejected without mutating state")
    var rejectedDuplicate = false
    do {
        let wrong = StemStreamRegion(index: 0, startFrame: 0, frameCount: count, sampleRate: 44_100,
                                     totalFrames: total, stemURLs: Array(repeating: chunks[0].stemURLs[0], count: 4), elapsedSeconds: 0)
        try player.append(wrong)
    } catch { rejectedDuplicate = true }
    try require(rejectedDuplicate && player.preparedDuration == 0, "duplicate lanes must be rejected without mutating state")
    print("PASS malformed/gapped/duplicate-lane regions rejected atomically")

    try player.append(chunks[0])
    try await waitFor("four buffers ready") { player.isReady || failure != nil }
    try require(failure == nil && playableNotifications == 1, "first playable event requires all four buffers")
    try player.play()
    try await waitFor("initial playback clock") { (player.isPlaying && player.position > 0.02) || failure != nil }
    try verifyFourClocks()
    try await waitFor("deliberate starvation") { player.isBuffering || failure != nil }
    try require(failure == nil && !player.isPlaying && player.diagnosticNodePlaying == [false, false, false, false],
                "underflow must stop all four nodes")
    try require(abs(player.position - 0.2) < 1.0 / 44_100, "underflow must hold the exact prepared boundary")
    try require(player.underrunCount == 1, "one deliberately withheld chunk produces one underrun")
    print("PASS withheld next region buffers at 0.200s without dry fallback or rewind")

    try player.append(chunks[1])
    try await waitFor("resume from next complete set") { (player.isPlaying && player.position > 0.23) || failure != nil }
    try require(failure == nil && player.position >= 0.2, "resume must not rewind")
    try verifyFourClocks()
    player.pause()
    let paused = player.position
    try await Task.sleep(nanoseconds: 80_000_000)
    try require(!player.isPlaying && abs(player.position - paused) < 1.0 / 44_100, "pause freezes timeline")
    try player.seek(to: Double.greatestFiniteMagnitude)
    try require(abs(player.position - 0.4) < 1.0 / 44_100, "seek clamps to prepared range before integer conversion")
    try player.play()
    try require(player.isBuffering && !player.isPlaying && abs(player.position - 0.4) < 1.0 / 44_100,
                "play at an incomplete boundary must buffer instead of wrapping to start")
    print("PASS pause, extreme seek clamp, and incomplete-end rebuffer")

    try player.append(chunks[2])
    try await waitFor("resume at prepared boundary") { player.isPlaying || failure != nil }
    try player.append(chunks[3])
    try player.finish(totalFrames: total)
    try await waitFor("complete track EOF") { (!player.isPlaying && !player.isBuffering && player.position >= 0.8) || failure != nil }
    try require(failure == nil && player.isComplete, "complete track stops without a new underrun")
    try require(playableNotifications == 1, "first playable event is delivered once per track")
    try require(player.maxResidentRegionCount <= 3, "resident PCM cache stays bounded")
    print("PASS resumed playback reaches exact EOF; bounded cache and one readiness event")

    // Queue a load then invalidate it before it can publish on the main actor.
    player.reset(totalFrames: total)
    try player.append(chunks[0])
    player.reset()
    try await Task.sleep(nanoseconds: 200_000_000)
    try require(!player.isReady && !player.isPlaying && !player.isBuffering && player.preparedDuration == 0 && player.residentRegionCount == 0,
                "a cancelled load must not repopulate the next timeline")
    try require(playableNotifications == 1, "stale loader cannot deliver a readiness event")
    print("PASS reset invalidates an in-flight loader")

    // Fill many more metadata regions than the PCM cache can hold, then require
    // continuous playback across cache turnover without any intentional delay.
    let queuedTotal = Int64(count * 12)
    let queued = try (0..<12).map { try fixture(directory, index: $0, count: count, total: queuedTotal) }
    player.reset(totalFrames: queuedTotal)
    for region in queued { try player.append(region) }
    try player.finish(totalFrames: queuedTotal)
    try await waitFor("bounded prefetch fills") { player.residentRegionCount == 3 || failure != nil }
    try require(failure == nil && player.maxResidentRegionCount == 3, "only three complete PCM regions resident before playback")
    try player.play()
    try await waitFor("continuous cache turnover clocks") { (player.isPlaying && player.position > 0.5) || failure != nil }
    try verifyFourClocks()
    try await waitFor("continuous cache turnover reaches EOF", seconds: 5) {
        (!player.isPlaying && !player.isBuffering && player.position >= 2.4) || failure != nil
    }
    try require(failure == nil && player.underrunCount == 0 && player.maxResidentRegionCount == 3,
                "queued regions must render continuously through bounded cache turnover")
    print("PASS twelve queued regions render through a three-region cache with zero underruns")
    try player.play()
    try await waitFor("completed track replay") { player.isPlaying && player.position > 0.02 }
    try player.seek(to: player.duration)
    try require(!player.isPlaying && !player.isBuffering && player.position == player.duration,
                "seeking to completed EOF while playing must stop, not buffer forever")
    try require(player.diagnosticNodePlaying == [false, false, false, false], "completed EOF seek stops all four nodes")
    print("PASS completed EOF seek stops all four nodes without buffering")
    print("PASS four actual rendered sample clocks align; maximum host-normalized spread \(maximumClockSpread) frames")
    player.reset()
    print("PASS actual muted AVAudioEngine transport checks; synthetic audio only, no separation-quality or iPhone claim")
}

@main
struct ProgressivePlaybackChecks {
    static func main() {
        let application = NSApplication.shared
        application.setActivationPolicy(.prohibited)
        Task { @MainActor in
            do { try await checks(); exit(0) }
            catch { fputs(error.localizedDescription + "\n", stderr); exit(1) }
        }
        application.run() // Real main run loop services the transport's Timer.
    }
}
