import AVFoundation
import Foundation

func require(_ condition: Bool, _ message: String) throws {
    if !condition { throw StemLabError.message("Check failed: " + message) }
}

func writeSeekFixture(_ url: URL, rate: Double, frames: Int) throws {
    let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: rate, channels: 2, interleaved: false)!
    var settings = format.settings
    settings[AVLinearPCMIsNonInterleaved] = false
    let writer = try AVAudioFile(forWriting: url, settings: settings, commonFormat: .pcmFormatFloat32, interleaved: false)
    let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 16_384)!
    var offset = 0
    while offset < frames {
        let count = min(16_384, frames - offset)
        buffer.frameLength = AVAudioFrameCount(count)
        for channel in 0..<2 {
            for index in 0..<count {
                let frame = offset + index
                buffer.floatChannelData![channel][index] = Float(0.17 * sin(Double(frame) * Double(channel + 1) * 0.031)
                    + Double((frame * (channel + 3)) % 251) / 2000)
            }
        }
        try writer.write(from: buffer)
        offset += count
    }
}

func verifyWindow(_ actual: StemWindowSource.Window, against reference: AVAudioFile,
                  start: Int, frames: Int) throws {
    let n = SCNetDSP.segmentSamples
    let valid = min(n, frames - start)
    let expected = try StemAudioIO.readWindow(reference, start: start, count: valid, window: n)
    try require(actual.validFrames == valid && actual.totalFrames == frames, "random window duration and position")
    try require(actual.left == expected.0 && actual.right == expected.1, "random source read is bit-identical to continuous decode")
    try require(actual.isLast == (start + n >= frames), "exact EOF flag for random window")
}

func checkRandomSource(_ temporary: URL, rate: Double) throws {
    let input = temporary.appendingPathComponent("seek-\(Int(rate)).wav")
    let decoded = temporary.appendingPathComponent("seek-reference-\(Int(rate)).wav")
    let streamOutput = temporary.appendingPathComponent("seek-stream-\(Int(rate)).wav")
    try writeSeekFixture(input, rate: rate, frames: Int(rate * 36))
    let frames = try StemAudioIO.decode(input, to: decoded, cancelled: { false })
    try require(frames == 36 * 44_100, "36-second continuous resampling duration")
    let reference = try AVAudioFile(forReading: decoded)
    var streaming: StemWindowSource? = try StemWindowSource(input: input, decodedOutput: streamOutput, cancelled: { false })
    let n = SCNetDSP.segmentSamples, h = n / 2
    // Backward reads must use the durable raw spool while the source WAV is open;
    // forward cues must decode only the requested prefix, including converter lookahead.
    for start in [0, 3 * h, h / 2, 5 * h, 0, frames - h + 37, 2 * h] {
        let before = streaming!.decodedFrames
        let window = try streaming!.window(start: start, count: n)
        try verifyWindow(window, against: reference, start: start, frames: frames)
        let after = streaming!.decodedFrames
        if start + n < before { try require(after == before, "backward reads do not decode again") }
        try require(after <= min(frames, max(before, start + n + 16_384)), "decode availability stays bounded to requested prefix")
        if start == 0 && before == 0 { try require(after < frames, "first window does not wait for the whole track") }
    }
    try require(streaming!.decodedFrames == frames, "random final window reaches exact EOF")
    streaming = nil
    try require(!FileManager.default.fileExists(atPath: streamOutput.deletingPathExtension().appendingPathExtension("seek-pcm").path),
                "completed source releases its temporary raw seek spool")
    let closed = try AVAudioFile(forReading: streamOutput)
    try require(closed.length == Int64(frames), "source WAV is complete and readable after random seeks")
    print("PASS \(Int(rate))Hz forward/backward seek parity, bounded decode prefix and seek-spool cleanup")
}

func checkExactSourceEdges(_ temporary: URL) throws {
    let n = SCNetDSP.segmentSamples
    for frames in [1, n, n + 1] {
        let input = temporary.appendingPathComponent("edge-\(frames).wav")
        let decoded = temporary.appendingPathComponent("edge-reference-\(frames).wav")
        try writeSeekFixture(input, rate: 44_100, frames: frames)
        let count = try StemAudioIO.decode(input, to: decoded, cancelled: { false })
        try require(count == frames, "tiny/exact-size continuous source length")
        let reference = try AVAudioFile(forReading: decoded)
        let streaming = try StemWindowSource(input: input,
            decodedOutput: temporary.appendingPathComponent("edge-stream-\(frames).wav"), cancelled: { false })
        let first = try streaming.window(start: 0, count: n)
        try verifyWindow(first, against: reference, start: 0, frames: frames)
        if frames > n {
            try require(!first.isLast, "one extra sample prevents premature finalization")
            let last = try streaming.window(start: n / 2, count: n)
            try verifyWindow(last, against: reference, start: n / 2, frames: frames)
            let back = try streaming.window(start: 0, count: n)
            try verifyWindow(back, against: reference, start: 0, frames: frames)
        } else { try require(first.isLast, "single-sample/exact-window EOF recognized immediately") }
        do {
            _ = try streaming.window(start: frames, count: n)
            throw StemLabError.message("Check failed: read beyond EOF accepted")
        } catch let error as StemLabError {
            try require(error.localizedDescription == "The file did not decode to audio.", "EOF request fails clearly without out-of-bounds PCM")
        }
    }
    print("PASS one-sample, exact-model-window, one-extra-sample and out-of-range EOF cases")
}
let temporary = FileManager.default.temporaryDirectory.appendingPathComponent("stemlab-check-" + UUID().uuidString)
do {
    try FileManager.default.createDirectory(at: temporary, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: temporary) }
    let dsp = try SCNetDSP().selfCheck()
    print("PASS independent DFT, Float32 and Float16 reconstruction, normalization and silence")
    print(String(data: try JSONEncoder().encode(dsp), encoding: .utf8)!)

    for (rate, channels) in [(48_000.0, 1), (44_100.0, 2)] {
        let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: rate, channels: AVAudioChannelCount(channels), interleaved: false)!
        let count = Int(rate)
        let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(count))!
        buffer.frameLength = AVAudioFrameCount(count)
        for channel in 0..<channels {
            for frame in 0..<count {
                buffer.floatChannelData![channel][frame] = Float(0.25 * sin(2 * .pi * (channel == 0 ? 480 : 960) * Double(frame) / rate))
            }
        }
        let input = temporary.appendingPathComponent("input-\(channels).wav")
        var settings = format.settings
        settings[AVLinearPCMIsNonInterleaved] = false
        do {
            let writer = try AVAudioFile(forWriting: input, settings: settings, commonFormat: .pcmFormatFloat32, interleaved: false)
            try writer.write(from: buffer)
        }
        let output = temporary.appendingPathComponent("converted-\(channels).wav")
        let frames = try StemAudioIO.decode(input, to: output, cancelled: { false })
        try require(frames == 44_100, "resampler must produce exactly one second")
        let file = try AVAudioFile(forReading: output)
        let (left, right) = try StemAudioIO.readWindow(file, start: 0, count: frames, window: SCNetDSP.segmentSamples)
        var maximumError: Float = 0
        for frame in 256..<(frames - 256) {
            let expected = Float(0.25 * sin(2 * .pi * 480 * Double(frame) / 44_100))
            maximumError = max(maximumError, abs(left[frame] - expected))
            if channels == 1 { try require(left[frame] == right[frame], "mono duplication must be exact") }
            else { try require(right[frame] == buffer.floatChannelData![1][frame], "stereo channel preservation") }
        }
        try require(maximumError < 0.001, "resampled waveform accuracy")
        try require(left[frames...].allSatisfy({ $0 == 0 }) && right[frames...].allSatisfy({ $0 == 0 }), "partial window zero padding")
        print("PASS \(Int(rate))Hz \(channels)-channel decode: 44100 stereo frames, max error \(maximumError)")
        let streaming = try StemWindowSource(input: input, decodedOutput: temporary.appendingPathComponent("stream-\(channels).wav"), cancelled: { false })
        let streamed = try streaming.window(start: 0, count: SCNetDSP.segmentSamples)
        try require(streamed.isLast && streamed.validFrames == frames, "streaming resampler final length")
        try require(streamed.left == left && streamed.right == right, "streaming decoder exactly matches full decode")
        print("PASS streaming decode parity and short-file EOF")
        do {
            _ = try StemAudioIO.decode(input, to: temporary.appendingPathComponent("cancelled.wav"), cancelled: { true })
            throw StemLabError.message("Check failed: cancellation was ignored")
        } catch is CancellationError { print("PASS cooperative decode cancellation") }
    }
    let longFrames = 441_000
    let longBuffer = AVAudioPCMBuffer(pcmFormat: StemAudioIO.format, frameCapacity: AVAudioFrameCount(longFrames))!
    longBuffer.frameLength = AVAudioFrameCount(longFrames)
    for channel in 0..<2 {
        for frame in 0..<longFrames {
            longBuffer.floatChannelData![channel][frame] = Float((frame * (channel + 1)) % 251) / 1000
        }
    }
    let longInput = temporary.appendingPathComponent("ten-second-input.wav")
    do { let file = try StemAudioIO.writer(longInput); try file.write(from: longBuffer) }
    let streaming = try StemWindowSource(input: longInput, decodedOutput: temporary.appendingPathComponent("stream-long.wav"), cancelled: { false })
    let first = try streaming.window(start: 0, count: SCNetDSP.segmentSamples)
    try require(!first.isLast && streaming.decodedFrames < longFrames, "first window must not decode whole track")
    try require(streaming.decodedFrames <= SCNetDSP.segmentSamples + 16_384, "bounded decoder prefix")
    let second = try streaming.window(start: SCNetDSP.segmentSamples / 2, count: SCNetDSP.segmentSamples)
    try require(second.isLast && second.totalFrames == longFrames, "streaming EOF exact")
    for frame in 0..<second.validFrames {
        try require(second.left[frame] == longBuffer.floatChannelData![0][frame + SCNetDSP.segmentSamples / 2], "overlapping streaming window left alignment")
        try require(second.right[frame] == longBuffer.floatChannelData![1][frame + SCNetDSP.segmentSamples / 2], "overlapping streaming window right alignment")
    }
    print("PASS prefix-only decode and overlapping-window sample alignment")
    try checkRandomSource(temporary, rate: 44_100)
    try checkRandomSource(temporary, rate: 48_000)
    try checkExactSourceEdges(temporary)
    print("PASS all native host checks (no inference or music-quality claim)")
} catch {
    fputs(error.localizedDescription + "\n", stderr)
    exit(1)
}
