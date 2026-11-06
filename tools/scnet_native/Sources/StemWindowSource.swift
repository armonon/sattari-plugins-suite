import AVFoundation
import Foundation

/// Sequential decode with a bounded rolling window. The first model window does
/// not wait for the rest of the song to decode. Called only by the model worker.
final class StemWindowSource {
    struct Window {
        let left: [Float]
        let right: [Float]
        let validFrames: Int
        let isLast: Bool
        let totalFrames: Int
    }
    private let source: AVAudioFile
    private let converter: AVAudioConverter
    private let converted: AVAudioPCMBuffer
    private let stereo: AVAudioPCMBuffer
    private var writer: AVAudioFile?
    private let cancelled: () -> Bool
    private var left: [Float] = []
    private var right: [Float] = []
    private var bufferStart = 0
    private var ended = false
    private var emptyPasses = 0
    private(set) var decodedFrames = 0
    let estimatedFrames: Int

    init(input: URL, decodedOutput: URL, cancelled: @escaping () -> Bool) throws {
        source = try AVAudioFile(forReading: input)
        let format = source.processingFormat
        guard (1...2).contains(format.channelCount), format.sampleRate > 0, source.length > 0 else {
            throw StemLabError.message("Choose a nonempty mono or stereo audio file.")
        }
        let estimate = (Double(source.length) * StemAudioIO.rate / format.sampleRate).rounded(.up)
        guard estimate > 0, estimate <= Double(StemAudioIO.maximumFrames) else {
            throw StemLabError.message("This prototype supports tracks up to 30 minutes.")
        }
        estimatedFrames = Int(estimate)
        let free = try FileManager.default.attributesOfFileSystem(forPath: decodedOutput.deletingLastPathComponent().path)[.systemFreeSize] as? NSNumber
        // Source + four complete exports + four immutable progressive region caches.
        guard let free, free.doubleValue > estimate * 2 * 4 * 9 + 512 * 1024 * 1024 else {
            throw StemLabError.message("Not enough disk space for the track, stems and progressive playback cache.")
        }
        let convertedFormat = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: StemAudioIO.rate,
                                            channels: format.channelCount, interleaved: false)!
        guard let converter = AVAudioConverter(from: format, to: convertedFormat),
              let converted = AVAudioPCMBuffer(pcmFormat: convertedFormat, frameCapacity: 16_384),
              let stereo = AVAudioPCMBuffer(pcmFormat: StemAudioIO.format, frameCapacity: 16_384) else {
            throw StemLabError.message("Could not create the streaming decoder.")
        }
        self.converter = converter
        self.converted = converted
        self.stereo = stereo
        self.cancelled = cancelled
        converter.sampleRateConverterQuality = AVAudioQuality.max.rawValue
        writer = try StemAudioIO.writer(decodedOutput)
        left.reserveCapacity(SCNetDSP.segmentSamples + 32_768)
        right.reserveCapacity(SCNetDSP.segmentSamples + 32_768)
    }

    private func decodeBlock() throws {
        if cancelled() { throw CancellationError() }
        var readError: Error?
        var conversionError: NSError?
        let status = converter.convert(to: converted, error: &conversionError) { [source] requested, inputStatus in
            if source.framePosition >= source.length {
                inputStatus.pointee = .endOfStream
                return nil
            }
            guard let buffer = AVAudioPCMBuffer(pcmFormat: source.processingFormat, frameCapacity: requested) else {
                readError = StemLabError.message("Streaming decoder allocation failed.")
                inputStatus.pointee = .endOfStream
                return nil
            }
            do {
                try source.read(into: buffer, frameCount: requested)
                inputStatus.pointee = buffer.frameLength > 0 ? .haveData : .endOfStream
                return buffer.frameLength > 0 ? buffer : nil
            } catch {
                readError = error
                inputStatus.pointee = .endOfStream
                return nil
            }
        }
        if let readError { throw readError }
        if let conversionError { throw conversionError }
        if status == .error { throw StemLabError.message("Streaming audio conversion failed.") }
        let count = Int(converted.frameLength)
        if count > 0 {
            guard decodedFrames + count <= StemAudioIO.maximumFrames else {
                throw StemLabError.message("Decoded track exceeds the 30-minute limit.")
            }
            stereo.frameLength = converted.frameLength
            for channel in 0..<2 {
                let pointer = converted.floatChannelData![min(channel, Int(converted.format.channelCount) - 1)]
                guard (0..<count).allSatisfy({ pointer[$0].isFinite }) else { throw StemLabError.message("Input contains invalid samples.") }
                stereo.floatChannelData![channel].update(from: pointer, count: count)
            }
            left.append(contentsOf: UnsafeBufferPointer(start: stereo.floatChannelData![0], count: count))
            right.append(contentsOf: UnsafeBufferPointer(start: stereo.floatChannelData![1], count: count))
            try writer!.write(from: stereo)
            decodedFrames += count
            emptyPasses = 0
        } else { emptyPasses += 1 }
        if status == .endOfStream { ended = true; writer = nil }
        guard ended || emptyPasses < 8 else { throw StemLabError.message("Streaming decoder stopped making progress.") }
    }

    func window(start: Int, count: Int) throws -> Window {
        guard start >= bufferStart, start <= decodedFrames else { throw StemLabError.message("Nonsequential audio window request.") }
        let discard = start - bufferStart
        if discard > 0 {
            left.removeFirst(discard)
            right.removeFirst(discard)
            bufferStart = start
        }
        // One extra frame distinguishes an exact-size final window from a track
        // with more audio, without waiting for full-song decoding.
        while !ended && decodedFrames < start + count + 1 { try decodeBlock() }
        let valid = min(count, decodedFrames - start)
        guard valid > 0 else { throw StemLabError.message("The file did not decode to audio.") }
        var l = [Float](repeating: 0, count: count), r = l
        for index in 0..<valid { l[index] = left[index]; r[index] = right[index] }
        return Window(left: l, right: r, validFrames: valid, isLast: ended && decodedFrames - start <= count,
                      totalFrames: ended ? decodedFrames : max(estimatedFrames, decodedFrames))
    }
}
