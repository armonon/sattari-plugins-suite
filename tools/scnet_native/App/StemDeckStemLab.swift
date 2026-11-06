import SwiftUI
import AVFoundation
import UniformTypeIdentifiers
#if os(macOS)
import AppKit
#endif

private let stemNames = ["Drums", "Bass", "Music", "Vocals"]
private let stemColors: [Color] = [.orange, .cyan, .purple, .pink]

/// The actor owns one reusable model; its synchronous work stays off the UI/audio threads.
private actor StemSeparatorSession {
    private var separator: SCNetSeparator?
    private var modelURL: URL?

    func prepare(_ url: URL) throws {
        if modelURL == url, separator != nil { return }
        let prepared = try SCNetSeparator(modelURL: url)
        _ = try prepared.warmUp()
        separator = prepared
        modelURL = url
    }

    func separate(model url: URL, input: URL, output: URL,
                  onRegion: @escaping @Sendable (StemStreamRegion) -> Void,
                  progress: @escaping @Sendable (StemSeparationProgress) -> Void) throws -> StemSeparationResult {
        try prepare(url)
        try Task.checkCancellation()
        return try separator!.separate(inputURL: input, outputDirectory: output,
            onRegion: onRegion, progress: progress, isCancelled: { Task.isCancelled })
    }
}

@MainActor
final class StemLabModel: ObservableObject {
    @Published var sourceURL: URL?
    @Published var modelURL: URL? { didSet { if modelURL != oldValue { preloadModel() } } }
    @Published var isSeparating = false
    @Published var modelReady = false
    @Published var progress: Double = 0
    @Published var status = "Warming the separator. Import a DJ track when ready."
    @Published var failure: String?
    @Published var outputURL: URL?
    @Published var playbackReady = false
    @Published var measurement: String?
    let playback = StemPlayback()
    private let session = StemSeparatorSession()
    private var worker: Task<Void, Never>?
    private var preloader: Task<Void, Never>?
    private var runID = UUID()
    private var cancellationRequested = false
    private var trackStarted: Double?
    private var firstPlayableSeconds: Double?
    private var pendingRegions: [Int: StemStreamRegion] = [:]
    private var nextRegion = 0
    private var pendingResult: StemSeparationResult?
    private var activeOutput: URL?
    private var modelWarmAtImport = false
    private var firstRenderSeconds: Double?
    private var firstRenderPosition: Double?
    private var firstRenderProgress: Double?
    private let evidenceWriter = DispatchQueue(label: "audio.sattari.stemlab.readiness-evidence")
    private static func now() -> Double { Double(DispatchTime.now().uptimeNanoseconds) / 1e9 }

    init() {
        if let bundled = Bundle.main.url(forResource: "scnet_coreml", withExtension: "mlmodelc") { modelURL = bundled }
        let arguments = CommandLine.arguments
        if let index = arguments.firstIndex(of: "--model"), index + 1 < arguments.count {
            modelURL = URL(fileURLWithPath: arguments[index + 1])
        }
        playback.onFirstPlayable = { [weak self] in self?.becamePlayable() }
        playback.onFirstRenderObserved = { [weak self] position in
            guard let self, let started = self.trackStarted else { return }
            self.firstRenderSeconds = Self.now() - started
            self.firstRenderPosition = position
            self.firstRenderProgress = self.progress
            self.saveReadinessEvidence()
        }
        playback.onFailure = { [weak self] error in self?.failed(error) }
        preloadModel()
        if let index = arguments.firstIndex(of: "--audio"), index + 1 < arguments.count {
            sourceURL = URL(fileURLWithPath: arguments[index + 1])
        }
        if let index = arguments.firstIndex(of: "--stems"), index + 1 < arguments.count {
            loadPrepared(URL(fileURLWithPath: arguments[index + 1], isDirectory: true))
        }
    }

    private func preloadModel() {
        guard let url = modelURL else { modelReady = false; return }
        modelReady = false
        preloader?.cancel()
        let session = self.session
        preloader = Task { [weak self] in
            let access = url.startAccessingSecurityScopedResource()
            defer { if access { url.stopAccessingSecurityScopedResource() } }
            do {
                try await session.prepare(url)
                guard let self, self.modelURL == url else { return }
                self.modelReady = true
                if !self.isSeparating && !self.playbackReady { self.status = "Separator ready. Drop or import a DJ track." }
            } catch {
                guard let self, self.modelURL == url, !self.isSeparating else { return }
                self.status = "The separator could not warm up."
                self.failure = error.localizedDescription
            }
        }
    }

    func selectSource(_ url: URL) {
        guard !isSeparating else { return }
        sourceURL = url
        outputURL = nil; playbackReady = false; measurement = nil; failure = nil
        playback.reset()
        if modelURL != nil { separate() }
        else { status = "Choose the supplied model to prepare this track." }
    }

    func report(_ error: Error) { failure = error.localizedDescription }

    private func becamePlayable() {
        guard !cancellationRequested else { return }
        playbackReady = true
        if let started = trackStarted, firstPlayableSeconds == nil {
            firstPlayableSeconds = Self.now() - started
            measurement = String(format: "All four playable in %.2fs", firstPlayableSeconds!)
        }
        status = isSeparating ? "Four stems ready to play. Preparing the rest ahead of you…" : "Four stems ready. Mix, mute and scrub them in sync."
        saveReadinessEvidence()
    }

    func loadPrepared(_ directory: URL) {
        guard !isSeparating else { return }
        trackStarted = nil; firstPlayableSeconds = nil
        activeOutput = nil
        cancellationRequested = false
        playbackReady = false
        do {
            let urls = ["drums", "bass", "music", "vocals"].map { directory.appendingPathComponent($0 + ".wav") }
            try playback.load(urls)
            outputURL = directory; failure = nil
            status = "Loading the first four-stem region…"
            let input = directory.appendingPathComponent("input.wav")
            if FileManager.default.fileExists(atPath: input.path) { sourceURL = input }
            measurement = "Loaded prepared stems from disk"
        } catch { failed(error) }
    }

    func separate() {
        guard !isSeparating, let input = sourceURL, let model = modelURL else { return }
        playback.reset()
        isSeparating = true; cancellationRequested = false
        let jobID = UUID(); runID = jobID
        trackStarted = Self.now(); firstPlayableSeconds = nil
        firstRenderSeconds = nil; firstRenderPosition = nil; firstRenderProgress = nil
        modelWarmAtImport = modelReady
        pendingRegions.removeAll(); nextRegion = 0; pendingResult = nil
        progress = 0; failure = nil; measurement = nil; outputURL = nil; playbackReady = false
        status = modelReady ? "Preparing the first four stems…" : "Warming the separator, then preparing four stems…"
        let name = input.deletingPathExtension().lastPathComponent.replacingOccurrences(of: "/", with: "-")
        let output = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("StemDeck Stem Lab", isDirectory: true)
            .appendingPathComponent("\(name)-\(UUID().uuidString.prefix(8))", isDirectory: true)
        activeOutput = output
        let session = self.session
        worker = Task.detached(priority: .userInitiated) { [weak self] in
            let inputAccess = input.startAccessingSecurityScopedResource()
            let modelAccess = model.startAccessingSecurityScopedResource()
            defer {
                if inputAccess { input.stopAccessingSecurityScopedResource() }
                if modelAccess { model.stopAccessingSecurityScopedResource() }
            }
            do {
                try Task.checkCancellation()
                let result = try await session.separate(model: model, input: input, output: output,
                    onRegion: { [weak self] region in
                        Task { @MainActor [weak self] in self?.received(region, job: jobID) }
                    }, progress: { [weak self] update in
                        Task { @MainActor [weak self] in
                            guard let self, self.runID == jobID, self.isSeparating, !self.cancellationRequested else { return }
                            self.progress = min(1, max(0, update.fraction))
                        }
                    })
                try Task.checkCancellation()
                await MainActor.run { [weak self] in
                    guard let self, self.runID == jobID, !self.cancellationRequested else { return }
                    self.pendingResult = result
                    self.finishIfDelivered()
                }
            } catch {
                let cancelled = Task.isCancelled || error is CancellationError
                await MainActor.run { [weak self] in
                    guard let self, self.runID == jobID else { return }
                    self.playback.reset()
                    self.playbackReady = false; self.isSeparating = false; self.worker = nil
                    self.pendingRegions.removeAll(); self.pendingResult = nil
                    self.status = cancelled ? "Cancelled. Import another track or try again." : "Preparation stopped."
                    if !cancelled { self.report(error) }
                }
            }
        }
    }

    private func received(_ region: StemStreamRegion, job: UUID) {
        guard runID == job, isSeparating, !cancellationRequested else { return }
        pendingRegions[region.index] = region
        do {
            while let ready = pendingRegions.removeValue(forKey: nextRegion) {
                try playback.append(ready)
                nextRegion += 1
            }
            finishIfDelivered()
        } catch { failed(error) }
    }

    private func finishIfDelivered() {
        guard let result = pendingResult else { return }
        let frames = Int64((result.durationSeconds * result.sampleRate).rounded())
        guard Int64((playback.preparedDuration * result.sampleRate).rounded()) == frames else { return }
        do {
            try playback.finish(totalFrames: frames)
            outputURL = result.directory; progress = 1
            isSeparating = false; worker = nil; pendingResult = nil
            status = "Track fully prepared. All four stems stay in sync."
            if let first = firstPlayableSeconds {
                measurement = String(format: "All four playable %.2fs · Full track %.2fs", first, Self.now() - (trackStarted ?? Self.now()))
            }
            saveReadinessEvidence()
        } catch { failed(error) }
    }

    private func failed(_ error: Error) {
        // Stop/reset transport before cancellation may retire the region files.
        playback.reset()
        playbackReady = false; cancellationRequested = true
        worker?.cancel()
        isSeparating = false; pendingRegions.removeAll(); pendingResult = nil
        failure = error.localizedDescription; status = "Playback preparation stopped."
    }

    private func saveReadinessEvidence() {
        guard let output = activeOutput, let started = trackStarted, let first = firstPlayableSeconds else { return }
        let record: [String: Any] = [
            "schema": "StemDeck.progressive-app-readiness.v1",
            "created_utc": ISO8601DateFormatter().string(from: Date()),
            "model_warm_when_track_chosen": modelWarmAtImport,
            "track_chosen_to_four_stems_playable_seconds": first,
            "readiness_definition": "All four first-region PCM buffers loaded in bounded player; user can press Play. This is not measured speaker latency.",
            "track_chosen_to_first_render_clock_observed_seconds": firstRenderSeconds as Any? ?? NSNull(),
            "first_observed_render_position_seconds": firstRenderPosition as Any? ?? NSNull(),
            "separation_progress_at_first_render_observation": firstRenderProgress as Any? ?? NSNull(),
            "elapsed_seconds_at_report": Self.now() - started,
            "prepared_seconds_at_report": playback.preparedDuration,
            "playback_position_seconds_at_report": playback.position,
            "separation_complete_at_report": !isSeparating,
            "underrun_count_at_report": playback.underrunCount,
            "maximum_resident_regions": playback.maxResidentRegionCount,
            "automatic_playback": false
        ]
        guard let data = try? JSONSerialization.data(withJSONObject: record, options: [.prettyPrinted, .sortedKeys]) else { return }
        let destination = output.appendingPathComponent("app-readiness.json")
        evidenceWriter.async { try? data.write(to: destination, options: .atomic) }
    }

    func cancel() {
        playback.reset()
        playbackReady = false; cancellationRequested = true
        pendingRegions.removeAll(); pendingResult = nil
        worker?.cancel()
        status = "Stopping after the current separation operation…"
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
                    Text("Progressive DJ stems").font(.largeTitle.weight(.semibold))
                    Text("Start with four stems. The rest prepares ahead of playback.")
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
                    Button("Import DJ track", systemImage: "folder") { importingModel = false; importingAudio = true }
                        .buttonStyle(.bordered).disabled(model.isSeparating)
                    Text(model.modelReady ? "Separator warm · importing starts preparation automatically" : "Warming the separator · an early import includes this wait")
                        .font(.caption).foregroundStyle(model.modelReady ? .mint : .secondary)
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
                        Button(model.isSeparating ? "Preparing stems…" : "Prepare track", systemImage: "sparkles") {
                            model.separate()
                        }
                        .buttonStyle(.borderedProminent).tint(.mint).foregroundStyle(.black)
                        .disabled(model.sourceURL == nil || model.modelURL == nil || model.isSeparating)
                      }
                    }
                    if model.isSeparating {
                        HStack {
                            ProgressView(value: model.progress).tint(.mint)
                            Button("Stop preparation") { model.cancel() }.buttonStyle(.bordered)
                        }
                    }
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
                Text("All four stems become playable together. During preparation, you can seek within the ready range. If playback catches up, all four pause together until the next region arrives.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            .padding(24).frame(maxWidth: 760)
            .frame(maxWidth: .infinity)
        }
        .background(Color(red: 0.035, green: 0.045, blue: 0.065))
        .preferredColorScheme(.dark)
        .dropDestination(for: URL.self) { urls, _ in
            guard !model.isSeparating, let url = urls.first, url.isFileURL else { return false }
            model.selectSource(url)
            return true
        }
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
                Text(playback.isBuffering ? "BUFFERING FOUR STEMS" : "FOUR STEMS READY")
                    .font(.caption.weight(.bold)).tracking(2).foregroundStyle(playback.isBuffering ? .orange : .mint)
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
                        if playback.isPlaying || playback.isBuffering { playback.pause() } else { try playback.play() }
                    } catch { reportError(error) }
                } label: {
                    Image(systemName: playback.isPlaying || playback.isBuffering ? "pause.fill" : "play.fill")
                        .font(.title2).frame(width: 44, height: 44)
                }.buttonStyle(.borderedProminent).tint(.mint).foregroundStyle(.black)
                    .accessibilityLabel(playback.isPlaying || playback.isBuffering ? "Pause all stems" : "Play all stems")
                Button { do { try playback.seek(to: 0) } catch { reportError(error) } } label: {
                    Image(systemName: "backward.end.fill").frame(width: 32, height: 44)
                }.buttonStyle(.bordered).accessibilityLabel("Return to start")
                Spacer()
                Text("\(time(scrubbing ? scrubPosition : playback.position)) / \(time(playback.duration))")
                    .font(.subheadline.monospacedDigit())
            }
            Text(playback.isComplete ? "Full track ready" : "Ready to \(time(playback.preparedDuration)) of \(time(playback.duration))")
                .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
            Slider(value: $scrubPosition, in: 0...max(playback.preparedDuration, 0.01)) { editing in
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
