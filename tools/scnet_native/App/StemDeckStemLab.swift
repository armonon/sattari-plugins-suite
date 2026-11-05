import SwiftUI
import AVFoundation
import UniformTypeIdentifiers
#if os(macOS)
import AppKit
#endif

private let stemNames = ["Drums", "Bass", "Music", "Vocals"]
private let stemColors: [Color] = [.orange, .cyan, .purple, .pink]

/// File-backed, synchronized audition transport. Model inference never runs here.
@MainActor
final class StemPlayback: ObservableObject {
    @Published private(set) var isPlaying = false
    @Published private(set) var position: Double = 0
    @Published private(set) var duration: Double = 0
    @Published private(set) var levels: [Float] = [1, 1, 1, 1]
    @Published private(set) var muted: [Bool] = [false, false, false, false]
    @Published var master: Float = 0.7 {
        didSet { engine.mainMixerNode.outputVolume = master }
    }

    private let engine = AVAudioEngine()
    private let limiter = AVAudioUnitEffect(audioComponentDescription: AudioComponentDescription(
        componentType: kAudioUnitType_Effect,
        componentSubType: kAudioUnitSubType_PeakLimiter,
        componentManufacturer: kAudioUnitManufacturer_Apple,
        componentFlags: 0,
        componentFlagsMask: 0
    ))
    private let nodes = (0..<4).map { _ in AVAudioPlayerNode() }
    private var files: [AVAudioFile] = []
    private var sampleRate: Double = 44100
    private var totalFrames: AVAudioFramePosition = 0
    private var startFrame: AVAudioFramePosition = 0
    private var timer: Timer?

    init() {
        nodes.forEach { engine.attach($0) }
        engine.attach(limiter)
        engine.connect(engine.mainMixerNode, to: limiter, format: nil)
        engine.connect(limiter, to: engine.outputNode, format: nil)
        engine.mainMixerNode.outputVolume = master
    }

    func load(_ urls: [URL]) throws {
        stop(reset: true)
        engine.stop()
        files = []
        duration = 0
        guard urls.count == 4 else { throw StemLabError.message("Four separated WAV files are required.") }
        let loaded = try urls.map { try AVAudioFile(forReading: $0, commonFormat: .pcmFormatFloat32, interleaved: false) }
        guard let first = loaded.first, first.length > 0,
              loaded.allSatisfy({ $0.processingFormat.sampleRate == first.processingFormat.sampleRate &&
                  $0.processingFormat.channelCount == first.processingFormat.channelCount && $0.length == first.length }) else {
            throw StemLabError.message("Stem files must have matching lengths, sample rates and channel counts.")
        }
        for (node, file) in zip(nodes, loaded) {
            engine.disconnectNodeOutput(node)
            engine.connect(node, to: engine.mainMixerNode, format: file.processingFormat)
        }
        files = loaded
        totalFrames = first.length
        sampleRate = first.processingFormat.sampleRate
        duration = Double(totalFrames) / sampleRate
        startFrame = 0
        for index in nodes.indices { updateGain(index) }
        engine.prepare()
    }

    func play() throws {
        guard files.count == 4, !isPlaying else { return }
        if startFrame >= totalFrames { startFrame = 0; position = 0 }
        #if os(iOS)
        try AVAudioSession.sharedInstance().setCategory(.playback, mode: .default, options: [])
        try AVAudioSession.sharedInstance().setActive(true)
        #endif
        if !engine.isRunning { try engine.start() }
        let remaining = totalFrames - startFrame
        guard remaining > 0, remaining <= AVAudioFramePosition(UInt32.max) else {
            throw StemLabError.message("This audition transport supports files up to approximately 27 hours.")
        }
        for (node, file) in zip(nodes, files) {
            node.scheduleSegment(file, startingFrame: startFrame, frameCount: AVAudioFrameCount(remaining), at: nil)
        }
        // Every stem starts on exactly the same audio host clock, including muted stems.
        let when = AVAudioTime(hostTime: mach_absolute_time() + AVAudioTime.hostTime(forSeconds: 0.08))
        nodes.forEach { $0.play(at: when) }
        isPlaying = true
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 1.0 / 30, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.updatePosition() }
        }
    }

    func pause() {
        guard isPlaying else { return }
        updatePosition()
        stop(reset: false)
        startFrame = min(totalFrames, AVAudioFramePosition((position * sampleRate).rounded()))
    }

    func seek(to seconds: Double) throws {
        let resume = isPlaying
        stop(reset: false)
        position = min(duration, max(0, seconds))
        startFrame = min(totalFrames, AVAudioFramePosition((position * sampleRate).rounded()))
        if resume { try play() }
    }

    func setLevel(_ index: Int, _ level: Float) {
        levels[index] = min(1, max(0, level))
        updateGain(index)
    }

    func toggleMute(_ index: Int) {
        muted[index].toggle()
        updateGain(index)
    }

    func stop(reset: Bool = true) {
        timer?.invalidate()
        timer = nil
        nodes.forEach { $0.stop() }
        isPlaying = false
        if reset { position = 0; startFrame = 0 }
    }

    private func updateGain(_ index: Int) { nodes[index].volume = muted[index] ? 0 : levels[index] }

    private func updatePosition() {
        guard isPlaying, let renderTime = nodes[0].lastRenderTime,
              let playTime = nodes[0].playerTime(forNodeTime: renderTime) else { return }
        position = min(duration, Double(startFrame + max(0, playTime.sampleTime)) / sampleRate)
        if position >= duration { stop(reset: false); startFrame = totalFrames }
    }
}

@MainActor
final class StemLabModel: ObservableObject {
    @Published var sourceURL: URL?
    @Published var modelURL: URL?
    @Published var isSeparating = false
    @Published var progress: Double = 0
    @Published var status = "Import a track and select a Core ML model to begin."
    @Published var failure: String?
    @Published var outputURL: URL?
    @Published var playbackReady = false
    @Published var measurement: String?
    let playback = StemPlayback()
    private var worker: Task<Void, Never>?
    private var runID = UUID()
    private var cancellationRequested = false

    init() {
        if let bundled = Bundle.main.url(forResource: "scnet_coreml", withExtension: "mlmodelc") {
            modelURL = bundled
        }
        let arguments = CommandLine.arguments
        if let index = arguments.firstIndex(of: "--model"), index + 1 < arguments.count {
            modelURL = URL(fileURLWithPath: arguments[index + 1])
        }
        if let index = arguments.firstIndex(of: "--audio"), index + 1 < arguments.count {
            sourceURL = URL(fileURLWithPath: arguments[index + 1])
        }
        if let index = arguments.firstIndex(of: "--stems"), index + 1 < arguments.count {
            loadPrepared(URL(fileURLWithPath: arguments[index + 1], isDirectory: true))
        }
    }

    func selectSource(_ url: URL) {
        sourceURL = url
        outputURL = nil
        playbackReady = false
        measurement = nil
        failure = nil
        playback.stop()
        status = "Ready to prepare all four stems."
    }

    func report(_ error: Error) { failure = error.localizedDescription }

    func loadPrepared(_ directory: URL) {
        guard !isSeparating else { return }
        do {
            let urls = ["drums", "bass", "music", "vocals"].map {
                directory.appendingPathComponent($0).appendingPathExtension("wav")
            }
            try playback.load(urls)
            outputURL = directory
            playbackReady = true
            failure = nil
            status = "Loaded four exported stems. Mix, mute and scrub them in sync."
            let input = directory.appendingPathComponent("input.wav")
            if FileManager.default.fileExists(atPath: input.path) { sourceURL = input }
            if let data = try? Data(contentsOf: directory.appendingPathComponent("report.json")),
               let report = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
               let seconds = report["processing_seconds"] as? Double {
                measurement = String(format: "Previous separation · Audio %.1fs · Complete %.2fs", playback.duration, seconds)
            }
        } catch { playbackReady = false; report(error); status = "Could not load exported stems." }
    }

    func separate() {
        guard !isSeparating, let input = sourceURL, let model = modelURL else { return }
        playback.stop()
        isSeparating = true
        cancellationRequested = false
        let jobID = UUID()
        runID = jobID
        progress = 0
        failure = nil
        measurement = nil
        outputURL = nil
        playbackReady = false
        status = "Loading model and preparing audio…"
        let name = input.deletingPathExtension().lastPathComponent
            .replacingOccurrences(of: "/", with: "-")
        let output = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("StemDeck Stem Lab", isDirectory: true)
            .appendingPathComponent("\(name)-\(UUID().uuidString.prefix(8))", isDirectory: true)

        worker = Task.detached(priority: .userInitiated) { [self] in
            let inputAccess = input.startAccessingSecurityScopedResource()
            let modelAccess = model.startAccessingSecurityScopedResource()
            defer {
                if inputAccess { input.stopAccessingSecurityScopedResource() }
                if modelAccess { model.stopAccessingSecurityScopedResource() }
            }
            do {
                try Task.checkCancellation()
                let separator = try SCNetSeparator(modelURL: model)
                try Task.checkCancellation()
                let result = try separator.separate(
                    inputURL: input,
                    outputDirectory: output,
                    progress: { update in
                        Task { @MainActor [weak self] in
                            guard let self, self.isSeparating, self.runID == jobID,
                                  !self.cancellationRequested else { return }
                            self.progress = min(1, max(0, update.fraction))
                            self.status = "Preparing all four stems · region \(update.completedWindows) of \(update.totalWindows)"
                        }
                    },
                    isCancelled: { Task.isCancelled }
                )
                try Task.checkCancellation()
                await MainActor.run { [weak self] in
                    guard let self, self.runID == jobID else { return }
                    do {
                        try self.playback.load(result.stemURLs)
                        self.playbackReady = true
                        self.outputURL = result.directory
                        self.progress = 1
                        self.status = "Four stems ready. Mix, mute and scrub them in sync."
                        self.measurement = String(format: "Audio %.1fs · First region %.2fs · Complete %.2fs", result.durationSeconds, result.firstRegionSeconds, result.processingSeconds)
                    } catch { self.report(error); self.status = "Stems exported, but playback could not be prepared."; self.outputURL = result.directory }
                    self.isSeparating = false
                    self.worker = nil
                }
            } catch {
                let cancelled = Task.isCancelled || error is CancellationError
                await MainActor.run { [weak self] in
                    guard let self, self.runID == jobID else { return }
                    self.isSeparating = false
                    self.worker = nil
                    self.status = cancelled ? "Cancelled. Import a track or try again." : "Separation could not finish."
                    if !cancelled { self.report(error) }
                }
            }
        }
    }

    func cancel() {
        cancellationRequested = true
        worker?.cancel()
        status = "Cancelling after the current model operation…"
    }
}

struct StemLabView: View {
    @StateObject private var model = StemLabModel()
    @State private var importingAudio = false
    @State private var importingModel = false
    @State private var showingSetup = false

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 24) {
                VStack(alignment: .leading, spacing: 8) {
                    Text("STEMDECK").font(.caption.weight(.bold)).tracking(4).foregroundStyle(.mint)
                    Text("Four-stem lab").font(.largeTitle.weight(.semibold))
                    Text("Native Core ML separation · synchronized stem playback")
                        .font(.subheadline).foregroundStyle(.secondary)
                }
                if !model.playbackReady || showingSetup {
                  VStack(alignment: .leading, spacing: 16) {
                    HStack(alignment: .top) {
                        Image(systemName: "waveform").font(.title2).foregroundStyle(.mint)
                        VStack(alignment: .leading, spacing: 4) {
                            Text(model.sourceURL?.lastPathComponent ?? "Choose a track")
                                .font(.headline).lineLimit(2)
                            Text("WAV, AIFF, MP3, M4A and other system-supported audio")
                                .font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer(minLength: 0)
                    }
                    Button("Import audio", systemImage: "folder") { importingModel = false; importingAudio = true }
                        .buttonStyle(.bordered).disabled(model.isSeparating)
                    Divider()
                    Text(model.modelURL?.lastPathComponent ?? "No model selected")
                        .font(.subheadline.monospaced()).lineLimit(2)
                    Button("Choose Core ML model", systemImage: "cpu") { chooseModel() }
                        .buttonStyle(.bordered).disabled(model.isSeparating)
                    Text("Use the SCNet model supplied with this prototype. Model variants with different inputs are not interchangeable.")
                        .font(.caption).foregroundStyle(.secondary)
                }
                  .padding(20).background(.white.opacity(0.04), in: RoundedRectangle(cornerRadius: 20))
                } else {
                    HStack {
                        Label(model.sourceURL?.lastPathComponent ?? "Prepared stems", systemImage: "waveform")
                            .font(.subheadline).lineLimit(1)
                        Spacer()
                        Button("Change track") { showingSetup = true }.buttonStyle(.bordered)
                    }
                }

                VStack(alignment: .leading, spacing: 12) {
                    if !model.playbackReady || showingSetup {
                      HStack {
                        Button(model.isSeparating ? "Preparing stems…" : "Prepare four stems", systemImage: "sparkles") {
                            model.separate()
                        }
                        .buttonStyle(.borderedProminent).tint(.mint).foregroundStyle(.black)
                        .disabled(model.sourceURL == nil || model.modelURL == nil || model.isSeparating)
                        if model.isSeparating { Button("Cancel") { model.cancel() } }
                      }
                    }
                    if model.isSeparating { ProgressView(value: model.progress).tint(.mint) }
                    Text(model.status).font(.subheadline).foregroundStyle(.secondary)
                    if let measurement = model.measurement {
                        Text(measurement).font(.caption.monospaced()).foregroundStyle(.mint)
                    }
                    if let failure = model.failure {
                        Label(failure, systemImage: "exclamationmark.triangle")
                            .font(.subheadline).foregroundStyle(.orange).textSelection(.enabled)
                    }
                }
                if model.playbackReady {
                    StemMixerView(playback: model.playback, reportError: model.report)
                }
                if model.outputURL != nil {
                    #if os(macOS)
                    Button("Show exported stems", systemImage: "folder") {
                        if let url = model.outputURL { NSWorkspace.shared.open(url) }
                    }.buttonStyle(.bordered)
                    #else
                    if let url = model.outputURL {
                        ShareLink(item: url) { Label("Share exported stems", systemImage: "square.and.arrow.up") }
                    }
                    #endif
                }
                Text("This lab measures file separation before playback. It does not claim zero-latency live input or instant performance on iPhone.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            .padding(24).frame(maxWidth: 760)
            .frame(maxWidth: .infinity)
        }
        .background(Color(red: 0.035, green: 0.045, blue: 0.065))
        .preferredColorScheme(.dark)
        .fileImporter(isPresented: $importingAudio, allowedContentTypes: importingModel ? [.folder] : [.audio]) { result in
            switch result {
            case .success(let url):
                if importingModel { model.modelURL = url } else { model.selectSource(url) }
            case .failure(let error): model.report(error)
            }
        }
        #if os(macOS)
        .frame(minWidth: 560, minHeight: 680)
        #endif
    }

    private func chooseModel() {
        #if os(macOS)
        let panel = NSOpenPanel()
        panel.title = "Choose the SCNet .mlmodelc directory or .mlpackage"
        panel.canChooseDirectories = true
        panel.canChooseFiles = true
        panel.allowsMultipleSelection = false
        panel.treatsFilePackagesAsDirectories = false
        if panel.runModal() == .OK { model.modelURL = panel.url }
        #else
        importingModel = true
        importingAudio = true
        #endif
    }
}

struct StemMixerView: View {
    @ObservedObject var playback: StemPlayback
    let reportError: (Error) -> Void
    @State private var scrubbing = false
    @State private var scrubPosition: Double = 0

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            HStack {
                Text("STEMS READY").font(.caption.weight(.bold)).tracking(2).foregroundStyle(.mint)
                Spacer()
                Text("44.1 kHz · Stereo").font(.caption).foregroundStyle(.secondary)
            }
            ForEach(stemNames.indices, id: \.self) { index in
                VStack(alignment: .leading, spacing: 8) {
                    HStack {
                        Circle().fill(stemColors[index]).frame(width: 8, height: 8)
                        Text(stemNames[index]).font(.headline)
                        Spacer()
                        Text("\(Int(playback.levels[index] * 100))%").font(.caption.monospacedDigit())
                        Button(playback.muted[index] ? "Unmute" : "Mute") { playback.toggleMute(index) }
                            .buttonStyle(.bordered).tint(playback.muted[index] ? .orange : .gray)
                            .accessibilityLabel("\(playback.muted[index] ? "Unmute" : "Mute") \(stemNames[index])")
                    }
                    Slider(value: Binding(get: { playback.levels[index] }, set: { playback.setLevel(index, $0) }), in: 0...1)
                        .tint(stemColors[index]).accessibilityLabel("\(stemNames[index]) level")
                }
            }
            Divider()
            HStack(spacing: 18) {
                Button {
                    do {
                        if playback.isPlaying { playback.pause() } else { try playback.play() }
                    } catch { reportError(error) }
                } label: {
                    Image(systemName: playback.isPlaying ? "pause.fill" : "play.fill")
                        .font(.title2).frame(width: 44, height: 44)
                }.buttonStyle(.borderedProminent).tint(.mint).foregroundStyle(.black)
                    .accessibilityLabel(playback.isPlaying ? "Pause all stems" : "Play all stems")
                Button { do { try playback.seek(to: 0) } catch { reportError(error) } } label: {
                    Image(systemName: "backward.end.fill").frame(width: 32, height: 44)
                }.buttonStyle(.bordered).accessibilityLabel("Return to start")
                Spacer()
                Text("\(time(scrubbing ? scrubPosition : playback.position)) / \(time(playback.duration))")
                    .font(.subheadline.monospacedDigit())
            }
            Slider(value: $scrubPosition, in: 0...max(playback.duration, 0.01)) { editing in
                scrubbing = editing
                if !editing { do { try playback.seek(to: scrubPosition) } catch { reportError(error) } }
            }.tint(.mint).accessibilityLabel("Playback position")
            HStack {
                Image(systemName: "speaker.wave.2")
                Text("Master").font(.subheadline)
                Slider(value: $playback.master, in: 0...1).tint(.mint).accessibilityLabel("Master level")
            }
        }
        .padding(20).background(.white.opacity(0.04), in: RoundedRectangle(cornerRadius: 20))
        .onReceive(playback.$position) { if !scrubbing { scrubPosition = $0 } }
    }

    private func time(_ seconds: Double) -> String {
        let total = max(0, Int(seconds))
        return String(format: "%d:%02d", total / 60, total % 60)
    }
}

@main
struct StemDeckStemLabApp: App {
    var body: some Scene {
        WindowGroup("StemDeck · Four-stem Lab") { StemLabView() }
        #if os(macOS)
            .defaultSize(width: 720, height: 900)
        #endif
    }
}
