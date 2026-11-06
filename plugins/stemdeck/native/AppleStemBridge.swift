import Foundation

// Stable C ABI between the JUCE provider and the shared native SCNet engine.
// Every operation is synchronous on the provider's serial background worker.
// String pointers passed to callbacks are valid only during that callback.
public typealias AppleStemCancelCallback = @convention(c) (UnsafeMutableRawPointer?) -> Int32
public typealias AppleStemProgressCallback = @convention(c) (UnsafeMutableRawPointer?, Double) -> Void
public typealias AppleStemPlayheadCallback = @convention(c) (UnsafeMutableRawPointer?) -> Int64
public typealias AppleStemRegionCallback = @convention(c) (
    UnsafeMutableRawPointer?, Int32, Int64, Int32, Double, Int64,
    UnsafePointer<CChar>?, UnsafePointer<CChar>?, UnsafePointer<CChar>?, UnsafePointer<CChar>?, Double
) -> Int32

private final class StemAppleBundleAnchor: NSObject {}

private final class StemAppleHandle {
    let separator: SCNetSeparator
    init(model: URL, warm: Bool) throws {
        separator = try SCNetSeparator(modelURL: model)
        if warm { _ = try separator.warmUp() }
    }
}

private final class StemAppleJobHandle {
    let job: SCNetSeparationJob
    // Retain the callback lifetime explicitly: its C context belongs to the C++
    // job State, which destroys this Swift handle before releasing itself.
    let callbacks: StemAppleCallbacks
    init(job: SCNetSeparationJob, callbacks: StemAppleCallbacks) {
        self.job = job; self.callbacks = callbacks
    }
}

/// The pointers and function addresses live for the duration of one synchronous
/// C call. The shared separator invokes callbacks serially on that same worker.
private final class StemAppleCallbacks: @unchecked Sendable {
    let context: UnsafeMutableRawPointer?
    let region: AppleStemRegionCallback?
    let progress: AppleStemProgressCallback?
    let cancel: AppleStemCancelCallback?
    let playhead: AppleStemPlayheadCallback?
    private var consumerStopped = false

    init(context: UnsafeMutableRawPointer?, region: AppleStemRegionCallback?,
         progress: AppleStemProgressCallback?, cancel: AppleStemCancelCallback?, playhead: AppleStemPlayheadCallback?) {
        self.context = context; self.region = region; self.progress = progress
        self.cancel = cancel; self.playhead = playhead
    }

    func isCancelled() -> Bool { consumerStopped || (cancel?(context) ?? 0) != 0 }
    func position() -> Int64 { max(0, playhead?(context) ?? 0) }

    func publish(_ value: StemStreamRegion) {
        guard !isCancelled(), let region else { return }
        guard value.stemURLs.count == 4, value.index <= Int(Int32.max), value.frameCount <= Int(Int32.max) else {
            consumerStopped = true
            return
        }
        let names = value.stemURLs.map(\.path)
        let accepted = names[0].withCString { drums in
            names[1].withCString { bass in
                names[2].withCString { music in
                    names[3].withCString { vocals in
                        region(context, Int32(value.index), value.startFrame, Int32(value.frameCount),
                               value.sampleRate, value.totalFrames, drums, bass, music, vocals, value.elapsedSeconds)
                    }
                }
            }
        }
        if accepted == 0 { consumerStopped = true }
    }
}

private func bridgeMessage(_ text: String, into output: UnsafeMutablePointer<CChar>?, capacity: Int32) {
    guard let output, capacity > 0 else { return }
    let bytes = Array(text.utf8)
    let count = min(bytes.count, Int(capacity) - 1)
    for index in 0..<count { output[index] = CChar(bitPattern: bytes[index]) }
    output[count] = 0
}

private func bridgePath(_ pointer: UnsafePointer<CChar>?) throws -> URL {
    guard let pointer, let value = String(validatingUTF8: pointer), !value.isEmpty, value.hasPrefix("/") else {
        throw StemLabError.message("The native separator requires an absolute UTF-8 file path.")
    }
    return URL(fileURLWithPath: value)
}

@_cdecl("stemdeck_apple_default_model_path")
public func stemdeckAppleDefaultModelPath(_ output: UnsafeMutablePointer<CChar>?, _ capacity: Int32) -> Int32 {
    bridgeMessage("", into: output, capacity: capacity)
    for bundle in [Bundle(for: StemAppleBundleAnchor.self), Bundle.main] {
        if let model = bundle.url(forResource: "scnet_coreml", withExtension: "mlmodelc"),
           FileManager.default.fileExists(atPath: model.path),
           output != nil, model.path.utf8.count < Int(capacity) {
            bridgeMessage(model.path, into: output, capacity: capacity)
            return 1
        }
    }
    return 0
}

@_cdecl("stemdeck_apple_create")
public func stemdeckAppleCreate(_ model: UnsafePointer<CChar>?, _ warm: Int32,
                                _ error: UnsafeMutablePointer<CChar>?, _ errorCapacity: Int32) -> UnsafeMutableRawPointer? {
    bridgeMessage("", into: error, capacity: errorCapacity)
    do {
        let handle = try StemAppleHandle(model: bridgePath(model), warm: warm != 0)
        return Unmanaged.passRetained(handle).toOpaque()
    } catch let failure {
        bridgeMessage(failure.localizedDescription, into: error, capacity: errorCapacity)
        return nil
    }
}

@_cdecl("stemdeck_apple_destroy")
public func stemdeckAppleDestroy(_ handle: UnsafeMutableRawPointer?) {
    if let handle { Unmanaged<StemAppleHandle>.fromOpaque(handle).release() }
}

@_cdecl("stemdeck_apple_begin_job")
public func stemdeckAppleBeginJob(_ handle: UnsafeMutableRawPointer?, _ input: UnsafePointer<CChar>?,
                                  _ output: UnsafePointer<CChar>?, _ context: UnsafeMutableRawPointer?,
                                  _ shouldCancel: AppleStemCancelCallback?,
                                  _ error: UnsafeMutablePointer<CChar>?, _ errorCapacity: Int32) -> UnsafeMutableRawPointer? {
    bridgeMessage("", into: error, capacity: errorCapacity)
    guard let handle else { bridgeMessage("The native stem model is not prepared.", into: error, capacity: errorCapacity); return nil }
    let callbacks = StemAppleCallbacks(context: context, region: nil, progress: nil, cancel: shouldCancel, playhead: nil)
    do {
        if callbacks.isCancelled() { throw CancellationError() }
        let engine = Unmanaged<StemAppleHandle>.fromOpaque(handle).takeUnretainedValue().separator
        let job = try engine.makeJob(inputURL: bridgePath(input), outputDirectory: bridgePath(output),
                                     isCancelled: { callbacks.isCancelled() })
        return Unmanaged.passRetained(StemAppleJobHandle(job: job, callbacks: callbacks)).toOpaque()
    } catch is CancellationError {
        bridgeMessage("Native stem preparation cancelled.", into: error, capacity: errorCapacity)
        return nil
    } catch let failure {
        bridgeMessage(failure.localizedDescription, into: error, capacity: errorCapacity)
        return nil
    }
}

@_cdecl("stemdeck_apple_step_job")
public func stemdeckAppleStepJob(_ handle: UnsafeMutableRawPointer?, _ priorityFrame: Int64,
                                 _ context: UnsafeMutableRawPointer?, _ onRegion: AppleStemRegionCallback?,
                                 _ onProgress: AppleStemProgressCallback?, _ shouldCancel: AppleStemCancelCallback?,
                                 _ error: UnsafeMutablePointer<CChar>?, _ errorCapacity: Int32) -> Int32 {
    bridgeMessage("", into: error, capacity: errorCapacity)
    guard let handle else { bridgeMessage("The native separation job is unavailable.", into: error, capacity: errorCapacity); return 0 }
    let owner = Unmanaged<StemAppleJobHandle>.fromOpaque(handle).takeUnretainedValue()
    let callbacks = StemAppleCallbacks(context: context, region: onRegion, progress: onProgress, cancel: shouldCancel, playhead: nil)
    do {
        if owner.callbacks.isCancelled() || callbacks.isCancelled() { throw CancellationError() }
        if let region = try owner.job.step(priorityFrame: priorityFrame < 0 ? nil : priorityFrame) {
            callbacks.publish(region)
        }
        if owner.callbacks.isCancelled() || callbacks.isCancelled() { throw CancellationError() }
        callbacks.progress?(callbacks.context, owner.job.progress.fraction)
        if callbacks.isCancelled() { throw CancellationError() }
        return owner.job.isComplete ? 2 : 1
    } catch is CancellationError {
        owner.job.cancel()
        bridgeMessage("Native stem preparation cancelled.", into: error, capacity: errorCapacity)
        return -1
    } catch let failure {
        owner.job.cancel()
        bridgeMessage(failure.localizedDescription, into: error, capacity: errorCapacity)
        return 0
    }
}

@_cdecl("stemdeck_apple_destroy_job")
public func stemdeckAppleDestroyJob(_ handle: UnsafeMutableRawPointer?) {
    guard let handle else { return }
    let unmanaged = Unmanaged<StemAppleJobHandle>.fromOpaque(handle)
    if !unmanaged.takeUnretainedValue().job.isComplete { unmanaged.takeUnretainedValue().job.cancel() }
    unmanaged.release()
}

@_cdecl("stemdeck_apple_separate")
public func stemdeckAppleSeparate(_ handle: UnsafeMutableRawPointer?, _ input: UnsafePointer<CChar>?,
                                  _ output: UnsafePointer<CChar>?, _ context: UnsafeMutableRawPointer?,
                                  _ onRegion: AppleStemRegionCallback?, _ onProgress: AppleStemProgressCallback?,
                                  _ shouldCancel: AppleStemCancelCallback?, _ currentPlayhead: AppleStemPlayheadCallback?,
                                  _ error: UnsafeMutablePointer<CChar>?, _ errorCapacity: Int32) -> Int32 {
    bridgeMessage("", into: error, capacity: errorCapacity)
    guard let handle else { bridgeMessage("The native stem model is not prepared.", into: error, capacity: errorCapacity); return 0 }
    let callbacks = StemAppleCallbacks(context: context, region: onRegion, progress: onProgress,
                                       cancel: shouldCancel, playhead: currentPlayhead)
    do {
        if callbacks.isCancelled() { throw CancellationError() }
        let engine = Unmanaged<StemAppleHandle>.fromOpaque(handle).takeUnretainedValue().separator
        let publish: (@Sendable (StemStreamRegion) -> Void)?
        if onRegion == nil { publish = nil }
        else { publish = { (region: StemStreamRegion) in callbacks.publish(region) } }
        // The playhead callback is carried by this ABI for the shared engine's
        // region-priority scheduler. Sequential processing does not query it yet.
        _ = try engine.separate(inputURL: bridgePath(input), outputDirectory: bridgePath(output),
                                onRegion: publish, progress: { callbacks.progress?(callbacks.context, $0.fraction) },
                                isCancelled: { callbacks.isCancelled() })
        if callbacks.isCancelled() { throw CancellationError() }
        return 1
    } catch is CancellationError {
        bridgeMessage("Native stem preparation cancelled.", into: error, capacity: errorCapacity)
        return -1
    } catch let failure {
        bridgeMessage(failure.localizedDescription, into: error, capacity: errorCapacity)
        return 0
    }
}
