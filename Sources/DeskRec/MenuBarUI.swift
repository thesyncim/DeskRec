import SwiftUI

struct MenuBarPopoverView: View {
    @ObservedObject var viewModel: RecorderViewModel

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            // Header
            HStack(spacing: 8) {
                Image(systemName: viewModel.isRecording ? "record.circle.fill" : "waveform.circle.fill")
                    .font(.system(size: 18, weight: .semibold))
                    .foregroundStyle(viewModel.isRecording ? .red : .accentColor)
                VStack(alignment: .leading, spacing: 1) {
                    Text("DeskRec")
                        .font(.system(size: 14, weight: .semibold))
                    Text(viewModel.isRecording ? "Recording desktop audio…" : "Captures even at 0% speaker volume")
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                }
                Spacer()
                if viewModel.isRecording {
                    Text(viewModel.formattedDuration)
                        .font(.system(size: 13, weight: .semibold, design: .monospaced))
                        .foregroundStyle(.red)
                }
            }

            // Live Audio Level Meter
            VStack(alignment: .leading, spacing: 4) {
                GeometryReader { geo in
                    ZStack(alignment: .leading) {
                        RoundedRectangle(cornerRadius: 4)
                            .fill(Color.primary.opacity(0.1))
                        RoundedRectangle(cornerRadius: 4)
                            .fill(
                                LinearGradient(
                                    colors: [.green, .yellow, .red],
                                    startPoint: .leading,
                                    endPoint: .trailing
                                )
                            )
                            .frame(width: max(0, geo.size.width * CGFloat(viewModel.audioLevel)))
                            .animation(.linear(duration: 0.06), value: viewModel.audioLevel)
                    }
                }
                .frame(height: 8)
            }

            // Primary Record / Stop Button
            Button(action: { viewModel.toggleRecording() }) {
                HStack(spacing: 6) {
                    Image(systemName: viewModel.isRecording ? "stop.fill" : "circle.fill")
                        .font(.system(size: 11))
                    Text(viewModel.isRecording ? "Stop & Save MP3" : "Start Recording")
                        .font(.system(size: 13, weight: .semibold))
                }
                .frame(maxWidth: .infinity)
                .padding(.vertical, 8)
            }
            .buttonStyle(.borderedProminent)
            .tint(viewModel.isRecording ? .red : .accentColor)
            .controlSize(.large)

            if let err = viewModel.errorMessage {
                Text(err)
                    .font(.system(size: 11))
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Divider()

            // Settings: Volume Boost, Bitrate & Save Folder
            VStack(alignment: .leading, spacing: 10) {
                HStack {
                    Text("Volume Boost")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                    Spacer()
                    Picker("", selection: $viewModel.gainMode) {
                        ForEach(GainMode.allCases) { mode in
                            Text(mode.label).tag(mode)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(width: 118)
                }

                HStack {
                    Text("MP3 Bitrate")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                    Spacer()
                    Picker("", selection: $viewModel.bitrateKbps) {
                        ForEach(viewModel.supportedBitrates, id: \.self) { br in
                            Text("\(br) kbps").tag(br)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(width: 118)
                    .disabled(viewModel.isRecording)
                }

                HStack {
                    Text("Save To")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button(action: { viewModel.chooseOutputFolder() }) {
                        HStack(spacing: 4) {
                            Image(systemName: "folder")
                                .font(.system(size: 11))
                            Text(viewModel.outputFolderURL.lastPathComponent)
                                .lineLimit(1)
                                .truncationMode(.middle)
                        }
                        .font(.system(size: 12))
                    }
                    .buttonStyle(.bordered)
                    .controlSize(.small)
                    .disabled(viewModel.isRecording)
                }
            }

            if let lastURL = viewModel.lastSavedURL {
                Divider()
                HStack(spacing: 6) {
                    Image(systemName: "checkmark.circle.fill")
                        .foregroundStyle(.green)
                        .font(.system(size: 12))
                    Text(lastURL.lastPathComponent)
                        .font(.system(size: 11))
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Reveal") {
                        viewModel.revealLastRecording()
                    }
                    .buttonStyle(.link)
                    .font(.system(size: 11, weight: .medium))
                }
            }

            Divider()

            // Footer
            HStack {
                Button("Open Folder") {
                    viewModel.openOutputFolder()
                }
                .buttonStyle(.plain)
                .font(.system(size: 11))
                .foregroundStyle(.secondary)

                Spacer()

                Button("Quit DeskRec") {
                    if viewModel.isRecording {
                        viewModel.stopRecording()
                    }
                    NSApp.terminate(nil)
                }
                .buttonStyle(.plain)
                .font(.system(size: 11))
                .foregroundStyle(.secondary)
            }
        }
        .padding(14)
        .frame(width: 280)
    }
}
