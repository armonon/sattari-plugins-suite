import Accelerate
import Foundation

/// The host-side audio transform for demixr/scnet-executorch's native Core ML core.
///
/// Reference: export_scnet_core.py, lines 160–204, commit
/// 89f043bb939eb8726e9875d05e480b2a007fabc0. The checkpoint's source order is
/// drums, bass, other, vocals. This type deliberately performs no inference.
///
/// Use one instance on a serial background worker. Methods reuse FFT scratch
/// storage, allocate result buffers, and are NOT audio-render-callback safe.
public final class SCNetDSP {
    public static let sampleRate = 44_100
    public static let segmentSamples = 343_980
    public static let fftSize = 4_096
    public static let hopSize = 1_024
    public static let frequencyBins = 2_049
    public static let timeFrames = 338
    public static let paddedSamples = 345_088
    public static let rightPadding = 1_108
    public static let spectralChannelCount = 4
    public static let spectrumElementCount = spectralChannelCount * frequencyBins * timeFrames
    public static let sourceNames = ["drums", "bass", "other", "vocals"]
    public static let normalizationEpsilon: Float = 1e-5

    public struct Normalization {
        public let mean: Float
        /// The unbiased sample standard deviation, with denominator N - 1.
        public let std: Float
        public let padding: Int

        public init(mean: Float, std: Float, padding: Int = SCNetDSP.rightPadding) {
            self.mean = mean
            self.std = std
            self.padding = padding
        }
    }

    public struct Analysis {
        /// Contiguous [1, 4, 2049, 338], ordered L.real, L.imag, R.real, R.imag.
        public let normalizedSpectrum: [Float16]
        public let normalization: Normalization
        public var mean: Float { normalization.mean }
        public var std: Float { normalization.std }
        public var padding: Int { normalization.padding }
    }

    public struct FloatAnalysis {
        public let normalizedSpectrum: [Float]
        public let normalization: Normalization
    }

    public struct StereoAudio {
        public let left: [Float]
        public let right: [Float]
    }

    public struct SelfCheckResult: Codable {
        public let directDFTMaximumError: Float
        /// Transform identity with the normalization epsilon explicitly undone.
        public let float32RoundTripMaximumError: Float
        public let float32RoundTripRMSError: Double
        /// Expected difference from input with the reference's epsilon asymmetry.
        public let referenceNormalizationMaximumError: Float
        /// FP16 quantization error relative to Float32 reference reconstruction.
        public let float16RoundTripMaximumError: Float
        public let float16RoundTripRMSError: Double
        public let silenceMaximumError: Float
        public let samplesPerChannel: Int
    }

    public enum DSPError: Error, CustomStringConvertible {
        case fftSetupFailed
        case inputLength(left: Int, right: Int)
        case nonFiniteInput
        case invalidSpectrumLength(actual: Int, expected: Int)
        case invalidNormalization
        case nonFiniteSpectrum
        case selfCheckFailed(String)

        public var description: String {
            switch self {
            case .fftSetupFailed: return "Could not create the SCNet FFT setup."
            case let .inputLength(left, right):
                return "SCNet requires exactly \(SCNetDSP.segmentSamples) samples per channel; received \(left), \(right)."
            case .nonFiniteInput: return "SCNet input contains NaN or infinity."
            case let .invalidSpectrumLength(actual, expected):
                return "SCNet spectrum contains \(actual) values; expected \(expected)."
            case .invalidNormalization: return "Invalid SCNet normalization or padding."
            case .nonFiniteSpectrum: return "SCNet output contains NaN or infinity."
            case let .selfCheckFailed(detail): return "SCNet DSP self-check failed: \(detail)"
            }
        }
    }

    private let fftSetup: FFTSetup
    private var fftReal = [Float](repeating: 0, count: fftSize)
    private var fftImaginary = [Float](repeating: 0, count: fftSize)
    private let overlapReciprocal: [Float]

    public init() throws {
        guard let setup = vDSP_create_fftsetup(12, FFTRadix(kFFTRadix2)) else {
            throw DSPError.fftSetupFailed
        }
        fftSetup = setup
        // The reference omits the STFT window: rectangular windows, not Hann.
        var windowSum = [Float](repeating: 0, count: Self.fftSize + (Self.timeFrames - 1) * Self.hopSize)
        for frame in 0..<Self.timeFrames {
            let start = frame * Self.hopSize
            for sample in start..<(start + Self.fftSize) { windowSum[sample] += 1 }
        }
        overlapReciprocal = windowSum.map { 1 / $0 }
    }

    deinit { vDSP_destroy_fftsetup(fftSetup) }

    /// Input must already be decoded/resampled to stereo 44.1 kHz. A caller
    /// handling a partial segment must explicitly zero-pad it to segmentSamples.
    public func analyze(left: [Float], right: [Float]) throws -> Analysis {
        let fullPrecision = try analyzeFloat32(left: left, right: right)
        return Analysis(
            normalizedSpectrum: fullPrecision.normalizedSpectrum.map(Float16.init),
            normalization: fullPrecision.normalization
        )
    }

    /// Exposed for independent host-transform parity checks, before FP16 casting.
    public func analyzeFloat32(left: [Float], right: [Float]) throws -> FloatAnalysis {
        guard left.count == Self.segmentSamples, right.count == Self.segmentSamples else {
            throw DSPError.inputLength(left: left.count, right: right.count)
        }
        guard left.allSatisfy(\.isFinite), right.allSatisfy(\.isFinite) else {
            throw DSPError.nonFiniteInput
        }
        var spectrum = [Float](repeating: 0, count: Self.spectrumElementCount)
        let planeSize = Self.frequencyBins * Self.timeFrames
        let setup = fftSetup
        let channels = [left, right]
        fftReal.withUnsafeMutableBufferPointer { real in
            fftImaginary.withUnsafeMutableBufferPointer { imaginary in
                var split = DSPSplitComplex(realp: real.baseAddress!, imagp: imaginary.baseAddress!)
                for channel in 0..<2 {
                    let samples = channels[channel]
                    let realPlane = channel * 2 * planeSize
                    let imaginaryPlane = realPlane + planeSize
                    for frame in 0..<Self.timeFrames {
                        let frameStart = frame * Self.hopSize - Self.fftSize / 2
                        for index in 0..<Self.fftSize {
                            var sourceIndex = frameStart + index
                            // torch.stft(center=True) defaults to reflect padding;
                            // reflect the already zero-padded waveform, not input.
                            if sourceIndex < 0 { sourceIndex = -sourceIndex }
                            if sourceIndex >= Self.paddedSamples {
                                sourceIndex = 2 * Self.paddedSamples - 2 - sourceIndex
                            }
                            real[index] = sourceIndex < samples.count ? samples[sourceIndex] : 0
                            imaginary[index] = 0
                        }
                        vDSP_fft_zip(setup, &split, 1, 12, FFTDirection(FFT_FORWARD))
                        for frequency in 0..<Self.frequencyBins {
                            let offset = frequency * Self.timeFrames + frame
                            // normalized=True means an orthonormal FFT: sqrt(4096)=64.
                            spectrum[realPlane + offset] = real[frequency] / 64
                            spectrum[imaginaryPlane + offset] = imaginary[frequency] / 64
                        }
                    }
                }
            }
        }
        // Accumulate in Double to avoid large reductions losing precision. The
        // public scalars and every subsequent operation remain Float, as in torch.
        let mean = Float(spectrum.reduce(0.0) { $0 + Double($1) } / Double(spectrum.count))
        let variance = spectrum.reduce(0.0) {
            let difference = Double($1) - Double(mean)
            return $0 + difference * difference
        } / Double(spectrum.count - 1)
        let standardDeviation = Float(sqrt(variance))
        guard mean.isFinite, standardDeviation.isFinite else {
            throw DSPError.nonFiniteSpectrum
        }
        let denominator = standardDeviation + Self.normalizationEpsilon
        for index in spectrum.indices { spectrum[index] = (spectrum[index] - mean) / denominator }
        return FloatAnalysis(
            normalizedSpectrum: spectrum,
            normalization: Normalization(mean: mean, std: standardDeviation)
        )
    }

    /// Reconstruct contiguous model output [1, sourceCount, 4, 2049, 338].
    /// The caller must unpack Core ML strides before calling this method.
    public func synthesize<T: BinaryFloatingPoint>(
        normalizedSpectrum: [T], analysis: Analysis, sourceCount: Int = 4
    ) throws -> [StereoAudio] {
        try synthesize(
            normalizedSpectrum: normalizedSpectrum,
            normalization: analysis.normalization,
            sourceCount: sourceCount
        )
    }

    public func synthesize<T: BinaryFloatingPoint>(
        normalizedSpectrum: [T], normalization: Normalization, sourceCount: Int = 4
    ) throws -> [StereoAudio] {
        guard sourceCount > 0, sourceCount <= 4,
              normalizedSpectrum.count == sourceCount * Self.spectrumElementCount else {
            throw DSPError.invalidSpectrumLength(
                actual: normalizedSpectrum.count,
                expected: max(0, min(sourceCount, 4)) * Self.spectrumElementCount
            )
        }
        guard normalization.mean.isFinite, normalization.std.isFinite,
              normalization.std >= 0, normalization.padding == Self.rightPadding else {
            throw DSPError.invalidNormalization
        }
        let planeSize = Self.frequencyBins * Self.timeFrames
        let setup = fftSetup
        let reciprocal = overlapReciprocal
        var result = [StereoAudio]()
        result.reserveCapacity(sourceCount)
        for source in 0..<sourceCount {
            var channels = [[Float]]()
            for channel in 0..<2 {
                var accumulated = [Float](repeating: 0, count: reciprocal.count)
                let realPlane = source * Self.spectrumElementCount + channel * 2 * planeSize
                let imaginaryPlane = realPlane + planeSize
                try fftReal.withUnsafeMutableBufferPointer { real in
                    try fftImaginary.withUnsafeMutableBufferPointer { imaginary in
                        var split = DSPSplitComplex(realp: real.baseAddress!, imagp: imaginary.baseAddress!)
                        for frame in 0..<Self.timeFrames {
                            for frequency in 0..<Self.frequencyBins {
                                let offset = frequency * Self.timeFrames + frame
                                let r = Float(normalizedSpectrum[realPlane + offset])
                                let i = Float(normalizedSpectrum[imaginaryPlane + offset])
                                guard r.isFinite, i.isFinite else { throw DSPError.nonFiniteSpectrum }
                                // Deliberately no epsilon here: the pinned SCNet
                                // reference multiplies by std, not (std + 1e-5).
                                real[frequency] = r * normalization.std + normalization.mean
                                imaginary[frequency] = i * normalization.std + normalization.mean
                            }
                            // torch.istft uses irfft: imaginary DC/Nyquist vanish.
                            imaginary[0] = 0
                            imaginary[Self.fftSize / 2] = 0
                            for frequency in 1..<(Self.fftSize / 2) {
                                real[Self.fftSize - frequency] = real[frequency]
                                imaginary[Self.fftSize - frequency] = -imaginary[frequency]
                            }
                            vDSP_fft_zip(setup, &split, 1, 12, FFTDirection(FFT_INVERSE))
                            let start = frame * Self.hopSize
                            for index in 0..<Self.fftSize {
                                accumulated[start + index] += real[index] / 64
                            }
                        }
                    }
                }
                // No length argument in the reference ISTFT: trim 2048 samples
                // from both ends, then remove exactly the explicit right pad.
                var waveform = [Float](repeating: 0, count: Self.segmentSamples)
                for sample in waveform.indices {
                    let index = sample + Self.fftSize / 2
                    waveform[sample] = accumulated[index] * reciprocal[index]
                    guard waveform[sample].isFinite else { throw DSPError.nonFiniteSpectrum }
                }
                channels.append(waveform)
            }
            result.append(StereoAudio(left: channels[0], right: channels[1]))
        }
        return result
    }

    /// Exercises spectral packing, reflect/tail padding, FFT scaling, stereo,
    /// endpoint impulses, unbiased normalization and overlap/crop. These are
    /// synthetic DSP checks, not evidence of neural separation quality.
    public func selfCheck() throws -> SelfCheckResult {
        var left = [Float](repeating: 0, count: Self.segmentSamples)
        var right = left
        var state: UInt64 = 0x53434E4554
        for sample in left.indices {
            state = state &* 6_364_136_223_846_793_005 &+ 1
            let noise = Double(state >> 40) / Double(1 << 24) - 0.5
            let time = Double(sample) / Double(Self.sampleRate)
            left[sample] = Float(0.17 * sin(2 * .pi * 440 * time) + 0.07 * noise + 0.021)
            right[sample] = Float(0.13 * cos(2 * .pi * 1237 * time) - 0.04 * noise - 0.013)
        }
        for index in [0, 1, 1023, 2047, 2048, Self.segmentSamples - 2, Self.segmentSamples - 1] {
            left[index] += 0.31
            right[index] -= 0.23
        }
        let analysis = try analyzeFloat32(left: left, right: right)
        let statistics = analysis.normalization
        let spectrum = analysis.normalizedSpectrum

        // A direct, Double-precision DFT of selected frames is independent of
        // Accelerate. Include both reflected boundaries and positive/negative
        // phase to catch paired FFT mistakes that a round trip can conceal.
        var directError: Float = 0
        for channel in 0..<2 {
            let samples = channel == 0 ? left : right
            for frame in [0, 1, 29, 336, 337] {
                for frequency in [0, 1, 17, 257, 2048] {
                    var real = 0.0
                    var imaginary = 0.0
                    for index in 0..<Self.fftSize {
                        var source = frame * Self.hopSize - Self.fftSize / 2 + index
                        if source < 0 { source = -source }
                        if source >= Self.paddedSamples { source = 2 * Self.paddedSamples - 2 - source }
                        let value = source < samples.count ? Double(samples[source]) : 0
                        let angle = 2 * Double.pi * Double(frequency * index) / Double(Self.fftSize)
                        real += value * cos(angle)
                        imaginary -= value * sin(angle)
                    }
                    let base = (channel * 2 * Self.frequencyBins + frequency) * Self.timeFrames + frame
                    let r = spectrum[base] * (statistics.std + Self.normalizationEpsilon) + statistics.mean
                    let i = spectrum[base + Self.frequencyBins * Self.timeFrames] * (statistics.std + Self.normalizationEpsilon) + statistics.mean
                    directError = max(directError, abs(r - Float(real / 64)), abs(i - Float(imaginary / 64)))
                }
            }
        }
        // Undo the epsilon only for this transform-identity test. Production
        // synthesize below still uses the exact asymmetric reference formula.
        let exactInverseNormalization = Normalization(
            mean: statistics.mean, std: statistics.std + Self.normalizationEpsilon
        )
        let exact = try synthesize(normalizedSpectrum: spectrum, normalization: exactInverseNormalization, sourceCount: 1)[0]
        let reference = try synthesize(normalizedSpectrum: spectrum, normalization: statistics, sourceCount: 1)[0]
        let half = try synthesize(normalizedSpectrum: spectrum.map(Float16.init), normalization: statistics, sourceCount: 1)[0]
        let exactError = Self.error(exact, against: StereoAudio(left: left, right: right))
        let referenceError = Self.error(reference, against: StereoAudio(left: left, right: right))
        let halfError = Self.error(half, against: reference)
        let zeros = [Float](repeating: 0, count: Self.segmentSamples)
        let silentAnalysis = try analyze(left: zeros, right: zeros)
        let silent = try synthesize(normalizedSpectrum: silentAnalysis.normalizedSpectrum, analysis: silentAnalysis, sourceCount: 1)[0]
        let silenceError = Self.error(silent, against: StereoAudio(left: zeros, right: zeros))
        guard directError < 2e-5, exactError.maximum < 2e-6,
              referenceError.maximum < 2e-4, halfError.maximum < 5e-4,
              halfError.rms < 5e-5, silenceError.maximum == 0 else {
            throw DSPError.selfCheckFailed(
                "DFT=\(directError), identity=\(exactError.maximum), reference=\(referenceError.maximum), FP16=\(halfError.maximum), silence=\(silenceError.maximum)"
            )
        }
        return SelfCheckResult(
            directDFTMaximumError: directError,
            float32RoundTripMaximumError: exactError.maximum,
            float32RoundTripRMSError: exactError.rms,
            referenceNormalizationMaximumError: referenceError.maximum,
            float16RoundTripMaximumError: halfError.maximum,
            float16RoundTripRMSError: halfError.rms,
            silenceMaximumError: silenceError.maximum,
            samplesPerChannel: Self.segmentSamples
        )
    }

    private static func error(_ actual: StereoAudio, against expected: StereoAudio) -> (maximum: Float, rms: Double) {
        var maximum: Float = 0
        var sum = 0.0
        for (a, e) in [(actual.left, expected.left), (actual.right, expected.right)] {
            for index in a.indices {
                let difference = a[index] - e[index]
                maximum = max(maximum, abs(difference))
                sum += Double(difference) * Double(difference)
            }
        }
        return (maximum, sqrt(sum / Double(actual.left.count + actual.right.count)))
    }
}
