import AVFoundation
import Foundation

enum StemLabError: Error, LocalizedError {
    case message(String)
    var errorDescription: String? { if case .message(let text) = self { return text }; return nil }
}

enum StemAudioIO {
    static let rate: Double = 44_100
    static let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: rate, channels: 2, interleaved: false)!
    static let maximumFrames = 44_100 * 60 * 30 // Explicit prototype limit: 30 minutes.

    static func writer(_ url: URL) throws -> AVAudioFile {
        var settings = format.settings
        // WAV storage is interleaved; the worker's processing buffers are planar.
        settings[AVLinearPCMIsNonInterleaved] = false
        return try AVAudioFile(forWriting: url, settings: settings, commonFormat: .pcmFormatFloat32, interleaved: false)
    }

    /// Bounded decode/resample, including mono duplication. Runs only on a worker.
    static func decode(_ input: URL, to output: URL, cancelled: () -> Bool) throws -> Int {
        let source = try AVAudioFile(forReading: input)
        let sourceFormat = source.processingFormat
        guard sourceFormat.channelCount == 1 || sourceFormat.channelCount == 2,
              sourceFormat.sampleRate > 0, source.length > 0 else {
            throw StemLabError.message("Choose a nonempty mono or stereo audio file.")
        }
        let estimate = Double(source.length) * rate / sourceFormat.sampleRate
        guard estimate <= Double(maximumFrames) else {
            throw StemLabError.message("This prototype supports tracks up to 30 minutes.")
        }
        let free = try FileManager.default.attributesOfFileSystem(forPath: output.deletingLastPathComponent().path)[.systemFreeSize] as? NSNumber
        guard let free, free.doubleValue > estimate * 2 * 4 * 5 + 512 * 1024 * 1024 else {
            throw StemLabError.message("Not enough free disk space for the source and four uncompressed stems.")
        }
        // Resample without a channel-layout-dependent down/upmix; duplicate mono explicitly.
        guard let convertedFormat = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: rate,
                                                   channels: sourceFormat.channelCount, interleaved: false),
              let converter = AVAudioConverter(from: sourceFormat, to: convertedFormat),
              let converted = AVAudioPCMBuffer(pcmFormat: convertedFormat, frameCapacity: 16_384),
              let stereo = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 16_384) else {
            throw StemLabError.message("Could not create the audio decoder.")
        }
        converter.sampleRateConverterQuality = AVAudioQuality.max.rawValue
        let destination = try writer(output)
        var frames = 0
        var readError: Error?
        var emptyPasses = 0
        while true {
            if cancelled() { throw CancellationError() }
            var conversionError: NSError?
            let status = converter.convert(to: converted, error: &conversionError) { requested, inputStatus in
                if source.framePosition >= source.length {
                    inputStatus.pointee = .endOfStream
                    return nil
                }
                guard let buffer = AVAudioPCMBuffer(pcmFormat: sourceFormat, frameCapacity: requested) else {
                    readError = StemLabError.message("Audio decoder allocation failed.")
                    inputStatus.pointee = .endOfStream
                    return nil
                }
                do {
                    try source.read(into: buffer, frameCount: requested)
                    inputStatus.pointee = buffer.frameLength == 0 ? .endOfStream : .haveData
                    return buffer.frameLength == 0 ? nil : buffer
                } catch {
                    readError = error
                    inputStatus.pointee = .endOfStream
                    return nil
                }
            }
            if let readError { throw readError }
            if let conversionError { throw conversionError }
            if status == .error { throw StemLabError.message("Audio conversion failed.") }
            let count = Int(converted.frameLength)
            if count > 0 {
                guard frames + count <= maximumFrames else { throw StemLabError.message("Decoded track exceeds the 30-minute prototype limit.") }
                stereo.frameLength = converted.frameLength
                for channel in 0..<2 {
                    let sourceChannel = min(channel, Int(convertedFormat.channelCount) - 1)
                    let data = converted.floatChannelData![sourceChannel]
                    guard (0..<count).allSatisfy({ data[$0].isFinite }) else { throw StemLabError.message("Input audio contains invalid samples.") }
                    stereo.floatChannelData![channel].update(from: data, count: count)
                }
                try destination.write(from: stereo)
                frames += count
                emptyPasses = 0
            } else {
                emptyPasses += 1
            }
            if status == .endOfStream { break }
            guard emptyPasses < 8 else { throw StemLabError.message("Audio decoder stopped making progress.") }
        }
        guard frames > 0 else { throw StemLabError.message("The file did not decode to any audio.") }
        return frames
    }

    static func readWindow(_ file: AVAudioFile, start: Int, count: Int, window: Int) throws -> ([Float], [Float]) {
        file.framePosition = AVAudioFramePosition(start)
        guard let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(count)) else {
            throw StemLabError.message("Could not allocate an audio window.")
        }
        try file.read(into: buffer, frameCount: AVAudioFrameCount(count))
        guard Int(buffer.frameLength) == count else { throw StemLabError.message("Unexpected end of the decoded audio file.") }
        var left = [Float](repeating: 0, count: window), right = left
        left.withUnsafeMutableBufferPointer { $0.baseAddress!.update(from: buffer.floatChannelData![0], count: count) }
        right.withUnsafeMutableBufferPointer { $0.baseAddress!.update(from: buffer.floatChannelData![1], count: count) }
        return (left, right)
    }
}
