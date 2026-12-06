# DeskRec

A tiny, **zero-dependency** native macOS menu bar app that records your entire desktop audio directly to `.mp3` — **even when your speakers are muted or set to zero volume**.

## Install (Easiest — No Security Warnings)

Open **Terminal** and run:

```bash
curl -fsSL https://raw.githubusercontent.com/thesyncim/DeskRec/main/install.sh | sh
```

This downloads the Universal binary (Apple Silicon + Intel) from the latest GitHub Release, installs `DeskRec.app` into `/Applications`, and opens it in your menu bar.

### Or Manual `.dmg` Download (No Terminal)

1. Download **`DeskRec.dmg`** from [GitHub Releases](https://github.com/thesyncim/DeskRec/releases/latest).
2. Open the `.dmg` and drag **DeskRec** into **Applications**.
3. **First launch only:** Double-click **DeskRec** in Applications. Because it is not notarized with a paid Apple Developer account, macOS will show a warning — click **Done**, then open **System Settings → Privacy & Security**, scroll to the bottom, and click **Open Anyway**.
4. Click the waveform icon in the menu bar and click **Start Recording** (allow **System Audio Recording** when macOS asks).

## Highlights

- **Zero external dependencies**: No Homebrew, no `ffmpeg`, no `libmp3lame`, no virtual audio drivers (no BlackHole/Soundflower). Compiles into a single self-contained `DeskRec.app` bundle linking only Apple system frameworks (`AppKit`, `SwiftUI`, `CoreAudio`, `AudioToolbox`).
- **Works at 0% speaker volume / muted**: Uses macOS Core Audio Process Taps (`AudioHardwareCreateProcessTap` with `CATapDescription(stereoGlobalTapButExcludeProcesses: [])`), which tap the system audio mix **pre-fader** before hardware volume/mute attenuation.
- **No Screen Recording permission required**: Uses the audio-only `NSAudioCaptureUsageDescription` permission rather than full Screen Recording.
- **Built-in C99 MP3 encoder**: Includes a self-contained MPEG-1 Layer III (MP3) CBR stereo encoder (`128` / `192` / `256` / `320 kbps`, `32` / `44.1` / `48 kHz`).
- **Native macOS Menu Bar UI**: Live elapsed timer, real-time audio level meter, bitrate selector, custom save folder, and one-click "Reveal in Finder".

## Requirements

- **macOS 14.2 (Sonoma) or later** (required for Core Audio Process Taps).
- Xcode Command Line Tools (`xcode-select --install`) to build from source.

## Build & Run

```bash
# Build native DeskRec.app
make

# Launch it
open build/DeskRec.app
```

### Other Make Targets

```bash
# Run the built-in MP3 encoder round-trip verification test (encodes -> decodes via Apple Core Audio)
make test

# Build a Universal binary (Apple Silicon + Intel) for distribution
make universal

# Package DeskRec.app into build/DeskRec.zip
make zip
```

## Permissions

On first recording, macOS will prompt you to grant **System Audio Recording** access to `DeskRec` (under **System Settings → Privacy & Security → Screen & System Audio Recording → System Audio Recording Only**).

## Project Structure

```
DeskRec/
├── Makefile
├── Resources/
│   └── Info.plist
├── Sources/
│   ├── MP3Encoder/
│   │   ├── mp3enc.h             # C API for streaming Float32 PCM -> MP3
│   │   ├── mp3enc.c             # Self-contained C99 MPEG-1 Layer III encoder
│   │   └── mp3_huff_tables.h    # ISO/IEC 11172-3 Huffman tables
│   └── DeskRec/
│       ├── main.swift           # Menu bar status item & app delegate
│       ├── MenuBarUI.swift      # SwiftUI popover UI
│       ├── RecorderViewModel.swift
│       └── AudioTapRecorder.swift  # Core Audio Process Tap + ring buffer + MP3 writer
└── Tests/
    └── test_mp3enc.c            # Round-trip encode/decode SNR test
```

## License

MIT
