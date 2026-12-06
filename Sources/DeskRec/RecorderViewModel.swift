import AppKit
import Combine
import Foundation

@MainActor
final class RecorderViewModel: ObservableObject {
    @Published var isRecording: Bool = false
    @Published var elapsedSeconds: Int = 0
    @Published var audioLevel: Float = 0.0
    @Published var bitrateKbps: Int {
        didSet { UserDefaults.standard.set(bitrateKbps, forKey: "DeskRec.bitrateKbps") }
    }
    @Published var gainMode: GainMode {
        didSet {
            UserDefaults.standard.set(gainMode.rawValue, forKey: "DeskRec.gainMode")
            recorder.updateGainMode(gainMode)
        }
    }
    @Published var outputFolderURL: URL {
        didSet { UserDefaults.standard.set(outputFolderURL.path, forKey: "DeskRec.outputFolder") }
    }
    @Published var lastSavedURL: URL?
    @Published var errorMessage: String?

    let supportedBitrates = [128, 192, 256, 320]

    private let recorder = AudioTapRecorder()
    private var uiTimer: Timer?
    private var startDate: Date?

    var onRecordingStateChanged: ((Bool, String) -> Void)?

    init() {
        let savedBitrate = UserDefaults.standard.integer(forKey: "DeskRec.bitrateKbps")
        self.bitrateKbps = [128, 192, 256, 320].contains(savedBitrate) ? savedBitrate : 192

        if let savedGain = UserDefaults.standard.string(forKey: "DeskRec.gainMode"),
           let mode = GainMode(rawValue: savedGain) {
            self.gainMode = mode
        } else {
            self.gainMode = .auto
        }

        if let savedPath = UserDefaults.standard.string(forKey: "DeskRec.outputFolder"),
           FileManager.default.fileExists(atPath: savedPath) {
            self.outputFolderURL = URL(fileURLWithPath: savedPath, isDirectory: true)
        } else {
            self.outputFolderURL = FileManager.default.urls(for: .desktopDirectory, in: .userDomainMask).first
                ?? FileManager.default.homeDirectoryForCurrentUser
        }
    }

    var formattedDuration: String {
        let hrs = elapsedSeconds / 3600
        let mins = (elapsedSeconds % 3600) / 60
        let secs = elapsedSeconds % 60
        if hrs > 0 {
            return String(format: "%d:%02d:%02d", hrs, mins, secs)
        }
        return String(format: "%02d:%02d", mins, secs)
    }

    func toggleRecording() {
        if isRecording {
            stopRecording()
        } else {
            startRecording()
        }
    }

    func startRecording() {
        errorMessage = nil
        let formatter = DateFormatter()
        formatter.dateFormat = "yyyy-MM-dd_HH-mm-ss"
        let filename = "DeskRec-\(formatter.string(from: Date())).mp3"
        let targetURL = outputFolderURL.appendingPathComponent(filename)

        do {
            try recorder.start(outputURL: targetURL, bitrateKbps: bitrateKbps, gainMode: gainMode)
            isRecording = true
            startDate = Date()
            elapsedSeconds = 0
            audioLevel = 0.0
            onRecordingStateChanged?(true, "00:00")

            uiTimer?.invalidate()
            uiTimer = Timer.scheduledTimer(withTimeInterval: 0.06, repeats: true) { [weak self] _ in
                Task { @MainActor [weak self] in
                    guard let self = self, self.isRecording else { return }
                    self.audioLevel = self.recorder.currentLevel
                    if let start = self.startDate {
                        let secs = Int(Date().timeIntervalSince(start))
                        if secs != self.elapsedSeconds {
                            self.elapsedSeconds = secs
                            self.onRecordingStateChanged?(true, self.formattedDuration)
                        }
                    }
                }
            }
        } catch {
            errorMessage = error.localizedDescription
            isRecording = false
            onRecordingStateChanged?(false, "")
        }
    }

    func stopRecording() {
        uiTimer?.invalidate()
        uiTimer = nil
        let saved = recorder.stop()
        isRecording = false
        audioLevel = 0.0
        if let saved = saved {
            lastSavedURL = saved
        }
        onRecordingStateChanged?(false, "")
    }

    func chooseOutputFolder() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        panel.directoryURL = outputFolderURL
        panel.prompt = "Choose Folder"

        NSApp.activate(ignoringOtherApps: true)
        if panel.runModal() == .OK, let url = panel.url {
            outputFolderURL = url
        }
    }

    func revealLastRecording() {
        guard let url = lastSavedURL else { return }
        NSWorkspace.shared.activateFileViewerSelecting([url])
    }

    func openOutputFolder() {
        NSWorkspace.shared.open(outputFolderURL)
    }
}
