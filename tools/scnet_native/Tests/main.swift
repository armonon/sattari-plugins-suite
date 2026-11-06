import AVFoundation
import Foundation

func require(_ condition: Bool, _ message: String) throws {
    if !condition { throw StemLabError.message("Check failed: " + message) }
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
    print("PASS all native host checks (no inference or music-quality claim)")
} catch {
    fputs(error.localizedDescription + "\n", stderr)
    exit(1)
}
