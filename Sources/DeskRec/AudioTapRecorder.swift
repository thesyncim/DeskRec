import AudioToolbox
import CoreAudio
import Foundation
import os

enum GainMode: String, CaseIterable, Identifiable {
    case auto = "auto"
    case db0 = "0"
    case db6 = "6"
    case db12 = "12"
    case db18 = "18"

    var id: String { rawValue }

    var label: String {
        switch self {
        case .auto: return "Auto Boost"
        case .db0:  return "0 dB (Raw)"
        case .db6:  return "+6 dB (2×)"
        case .db12: return "+12 dB (4×)"
        case .db18: return "+18 dB (8×)"
        }
    }

    var linearMultiplier: Float {
        switch self {
        case .auto: return 1.0
        case .db0:  return 1.0
        case .db6:  return 2.0
        case .db12: return 4.0
        case .db18: return 8.0
        }
    }
}

enum RecorderError: LocalizedError {
    case tapCreationFailed(OSStatus)
    case formatQueryFailed(OSStatus)
    case aggregateCreationFailed(OSStatus)
    case ioProcCreationFailed(OSStatus)
    case deviceStartFailed(OSStatus)
    case encoderCreationFailed(Int, Int)
    case fileCreationFailed(String)

    var errorDescription: String? {
        switch self {
        case .tapCreationFailed(let status):
            return "Could not create system audio tap (OSStatus \(status)). Make sure System Audio Recording permission is granted in System Settings → Privacy & Security → Screen & System Audio Recording."
        case .formatQueryFailed(let status):
            return "Could not query audio tap format (OSStatus \(status))."
        case .aggregateCreationFailed(let status):
            return "Could not create Core Audio aggregate device (OSStatus \(status))."
        case .ioProcCreationFailed(let status):
            return "Could not attach Core Audio IO callback (OSStatus \(status))."
        case .deviceStartFailed(let status):
            return "Could not start Core Audio capture device (OSStatus \(status))."
        case .encoderCreationFailed(let sr, let br):
            return "Could not initialize MP3 encoder (\(sr) Hz, \(br) kbps)."
        case .fileCreationFailed(let path):
            return "Could not create output file at \(path)."
        }
    }
}

/// Thread-safe ring buffer for interleaved stereo Float32 PCM samples.
/// Used to decouple the real-time Core Audio IO thread from MP3 encoding & disk I/O.
final class StereoRingBuffer: @unchecked Sendable {
    private let capacitySamples: Int
    private var storage: [Float]
    private var readIndex: Int = 0
    private var writeIndex: Int = 0
    private var count: Int = 0
    private let lock = OSAllocatedUnfairLock()

    init(capacityFrames: Int) {
        self.capacitySamples = capacityFrames * 2
        self.storage = [Float](repeating: 0, count: capacityFrames * 2)
    }

    func push(interleavedStereo samples: UnsafeBufferPointer<Float>) {
        lock.withLockUnchecked {
            let n = samples.count
            guard n > 0 else { return }
            let available = capacitySamples - count
            let toWrite = min(n, available)
            guard toWrite > 0 else { return }

            let firstChunk = min(toWrite, capacitySamples - writeIndex)
            for i in 0..<firstChunk {
                storage[writeIndex + i] = samples[i]
            }
            let secondChunk = toWrite - firstChunk
            if secondChunk > 0 {
                for i in 0..<secondChunk {
                    storage[i] = samples[firstChunk + i]
                }
            }
            writeIndex = (writeIndex + toWrite) % capacitySamples
            count += toWrite
        }
    }

    func pop(into dest: inout [Float], maxSamples: Int) -> Int {
        lock.withLockUnchecked {
            let toRead = min(count, maxSamples)
            // Keep stereo frame alignment (even number of samples)
            let aligned = toRead & ~1
            guard aligned > 0 else { return 0 }
            if dest.count < aligned {
                dest = [Float](repeating: 0, count: aligned)
            }
            let firstChunk = min(aligned, capacitySamples - readIndex)
            for i in 0..<firstChunk {
                dest[i] = storage[readIndex + i]
            }
            let secondChunk = aligned - firstChunk
            if secondChunk > 0 {
                for i in 0..<secondChunk {
                    dest[firstChunk + i] = storage[i]
                }
            }
            readIndex = (readIndex + aligned) % capacitySamples
            count -= aligned
            return aligned
        }
    }
}

/// Captures entire macOS desktop audio via Core Audio Process Taps (macOS 14.2+)
/// and streams directly to an MP3 file using the built-in zero-dependency MP3 encoder.
/// Works even when speakers are muted or output volume is zero.
final class AudioTapRecorder: @unchecked Sendable {
    private var tapID: AudioObjectID = kAudioObjectUnknown
    private var aggregateDeviceID: AudioObjectID = kAudioObjectUnknown
    private var ioProcID: AudioDeviceIOProcID?
    private var ioScratchPtr: UnsafeMutablePointer<Float>?

    private var encoder: OpaquePointer?
    private var fileHandle: FileHandle?
    private var outputURL: URL?

    private let ringBuffer = StereoRingBuffer(capacityFrames: 48000 * 3)
    private let encodeQueue = DispatchQueue(label: "com.thesyncim.deskrec.encoder", qos: .userInitiated)
    private var encodeTimer: DispatchSourceTimer?

    private var sourceSampleRate: Double = 48000.0
    private var targetSampleRate: Int = 48000
    private var resamplePhase: Double = 0.0
    private var prevSampleL: Float = 0.0
    private var prevSampleR: Float = 0.0

    private let levelLock = OSAllocatedUnfairLock()
    private var latestLevel: Float = 0.0
    private var gainMode: GainMode = .auto
    private var agcGain: Float = 2.0

    private var isRunning: Bool = false

    /// Current audio level in [0.0, 1.0] (smoothed RMS/peak for UI meter).
    var currentLevel: Float {
        levelLock.withLock { latestLevel }
    }

    func updateGainMode(_ mode: GainMode) {
        levelLock.withLock {
            self.gainMode = mode
        }
    }

    func start(outputURL: URL, bitrateKbps: Int, gainMode: GainMode = .auto) throws {
        guard !isRunning else { return }
        levelLock.withLock {
            self.gainMode = gainMode
        }
        self.agcGain = 2.0

        // 1. Create a global stereo process tap excluding no processes (captures all desktop audio).
        //    muteBehavior = .unmuted keeps normal speaker playback working while capturing
        //    pre-fader audio even when system volume is 0 or muted.
        let tapDescription = CATapDescription(stereoGlobalTapButExcludeProcesses: [])
        tapDescription.uuid = UUID()
        tapDescription.name = "DeskRec Global Tap"
        tapDescription.muteBehavior = .unmuted
        tapDescription.isPrivate = true

        var createdTapID: AudioObjectID = kAudioObjectUnknown
        var status = AudioHardwareCreateProcessTap(tapDescription, &createdTapID)
        guard status == noErr, createdTapID != kAudioObjectUnknown else {
            throw RecorderError.tapCreationFailed(status)
        }
        self.tapID = createdTapID

        do {
            // 2. Query the tap's audio stream format
            var streamFormat = AudioStreamBasicDescription()
            var propSize = UInt32(MemoryLayout<AudioStreamBasicDescription>.size)
            var formatAddr = AudioObjectPropertyAddress(
                mSelector: kAudioTapPropertyFormat,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            status = AudioObjectGetPropertyData(createdTapID, &formatAddr, 0, nil, &propSize, &streamFormat)
            guard status == noErr else {
                throw RecorderError.formatQueryFailed(status)
            }

            let srcSR = streamFormat.mSampleRate > 0 ? streamFormat.mSampleRate : 48000.0
            self.sourceSampleRate = srcSR
            // MPEG-1 Layer III natively supports 32000, 44100, and 48000 Hz.
            if abs(srcSR - 44100.0) < 1.0 {
                self.targetSampleRate = 44100
            } else if abs(srcSR - 32000.0) < 1.0 {
                self.targetSampleRate = 32000
            } else {
                self.targetSampleRate = 48000
            }
            self.resamplePhase = 0.0
            self.prevSampleL = 0.0
            self.prevSampleR = 0.0

            // 3. Create output MP3 file
            FileManager.default.createFile(atPath: outputURL.path, contents: nil)
            guard let fh = FileHandle(forWritingAtPath: outputURL.path) else {
                throw RecorderError.fileCreationFailed(outputURL.path)
            }
            self.fileHandle = fh
            self.outputURL = outputURL

            // 4. Initialize zero-dependency C MP3 encoder
            guard let enc = mp3enc_create(Int32(self.targetSampleRate), 2, Int32(bitrateKbps)) else {
                throw RecorderError.encoderCreationFailed(self.targetSampleRate, bitrateKbps)
            }
            self.encoder = enc

            // 5. Create private Core Audio Aggregate Device wrapping the tap
            let aggregateUID = "com.thesyncim.deskrec.agg.\(UUID().uuidString)"
            let aggDesc: [String: Any] = [
                kAudioAggregateDeviceNameKey: "DeskRec Tap Aggregate",
                kAudioAggregateDeviceUIDKey: aggregateUID,
                kAudioAggregateDeviceIsPrivateKey: true,
                kAudioAggregateDeviceIsStackedKey: false,
                kAudioAggregateDeviceTapAutoStartKey: true,
                kAudioAggregateDeviceTapListKey: [
                    [
                        kAudioSubTapUIDKey: tapDescription.uuid.uuidString,
                        kAudioSubTapDriftCompensationKey: true
                    ]
                ]
            ]

            var createdAggID: AudioObjectID = kAudioObjectUnknown
            status = AudioHardwareCreateAggregateDevice(aggDesc as CFDictionary, &createdAggID)
            guard status == noErr, createdAggID != kAudioObjectUnknown else {
                throw RecorderError.aggregateCreationFailed(status)
            }
            self.aggregateDeviceID = createdAggID

            // 6. Attach real-time IOProc
            let isNonInterleaved = (streamFormat.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0
            let channelCount = Int(max(1, streamFormat.mChannelsPerFrame))

            // Pre-allocate scratch buffer for the IO thread (avoids heap allocations in real-time callback)
            let scratchCapacity = 16384 * 2
            let scratchPtr = UnsafeMutablePointer<Float>.allocate(capacity: scratchCapacity)
            self.ioScratchPtr = scratchPtr

            var createdIOProcID: AudioDeviceIOProcID?
            status = AudioDeviceCreateIOProcIDWithBlock(&createdIOProcID, createdAggID, nil) { [weak self] _, inInputData, _, _, _ in
                guard let self = self else { return }
                let bufferList = UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: inInputData))
                guard bufferList.count > 0 else { return }

                var frames = 0
                if isNonInterleaved && bufferList.count >= 2 {
                    let bufL = bufferList[0]
                    let bufR = bufferList[1]
                    guard let dataL = bufL.mData?.assumingMemoryBound(to: Float.self),
                          let dataR = bufR.mData?.assumingMemoryBound(to: Float.self) else { return }
                    frames = min(Int(bufL.mDataByteSize) / MemoryLayout<Float>.size, scratchCapacity / 2)
                    for i in 0..<frames {
                        scratchPtr[i * 2] = dataL[i]
                        scratchPtr[i * 2 + 1] = dataR[i]
                    }
                } else {
                    let buf0 = bufferList[0]
                    guard let data = buf0.mData?.assumingMemoryBound(to: Float.self) else { return }
                    let totalFloats = Int(buf0.mDataByteSize) / MemoryLayout<Float>.size
                    let ch = max(1, Int(buf0.mNumberChannels))
                    frames = min(totalFloats / ch, scratchCapacity / 2)
                    if ch == 1 {
                        for i in 0..<frames {
                            let s = data[i]
                            scratchPtr[i * 2] = s
                            scratchPtr[i * 2 + 1] = s
                        }
                    } else if ch == 2 {
                        scratchPtr.update(from: data, count: frames * 2)
                    } else {
                        let stride = max(ch, channelCount)
                        for i in 0..<frames {
                            scratchPtr[i * 2] = data[i * stride]
                            scratchPtr[i * 2 + 1] = data[i * stride + 1]
                        }
                    }
                }

                guard frames > 0 else { return }

                let bufPtr = UnsafeBufferPointer(start: scratchPtr, count: frames * 2)
                self.ringBuffer.push(interleavedStereo: bufPtr)
            }
            guard status == noErr, let procID = createdIOProcID else {
                throw RecorderError.ioProcCreationFailed(status)
            }
            self.ioProcID = procID

            // 7. Start background MP3 encoding timer
            let timer = DispatchSource.makeTimerSource(queue: encodeQueue)
            timer.schedule(deadline: .now() + .milliseconds(25), repeating: .milliseconds(25))
            var popBuf = [Float](repeating: 0, count: 16384 * 2)
            var mp3Buf = [UInt8](repeating: 0, count: 65536)
            timer.setEventHandler { [weak self] in
                self?.drainAndEncode(popBuf: &popBuf, mp3Buf: &mp3Buf)
            }
            self.encodeTimer = timer
            timer.resume()

            // 8. Start Core Audio device
            status = AudioDeviceStart(createdAggID, procID)
            guard status == noErr else {
                throw RecorderError.deviceStartFailed(status)
            }
            self.isRunning = true
        } catch {
            cleanupResources()
            throw error
        }
    }

    func stop() -> URL? {
        guard isRunning else { return nil }
        isRunning = false

        // 1. Stop Core Audio capture first
        if aggregateDeviceID != kAudioObjectUnknown, let procID = ioProcID {
            AudioDeviceStop(aggregateDeviceID, procID)
            AudioDeviceDestroyIOProcID(aggregateDeviceID, procID)
            self.ioProcID = nil
        }
        if aggregateDeviceID != kAudioObjectUnknown {
            AudioHardwareDestroyAggregateDevice(aggregateDeviceID)
            self.aggregateDeviceID = kAudioObjectUnknown
        }
        if tapID != kAudioObjectUnknown {
            AudioHardwareDestroyProcessTap(tapID)
            self.tapID = kAudioObjectUnknown
        }
        if let ptr = ioScratchPtr {
            ptr.deallocate()
            self.ioScratchPtr = nil
        }

        // 2. Stop timer and drain + flush remaining PCM synchronously on encodeQueue
        encodeTimer?.cancel()
        encodeTimer = nil

        encodeQueue.sync {
            var popBuf = [Float](repeating: 0, count: 16384 * 2)
            var mp3Buf = [UInt8](repeating: 0, count: 65536)
            while self.drainAndEncode(popBuf: &popBuf, mp3Buf: &mp3Buf) > 0 {}

            if let enc = self.encoder, let fh = self.fileHandle {
                let flushed = mp3Buf.withUnsafeMutableBufferPointer { ptr in
                    Int(mp3enc_flush(enc, ptr.baseAddress, Int32(ptr.count)))
                }
                if flushed > 0 {
                    fh.write(Data(mp3Buf[0..<flushed]))
                }
            }
            try? self.fileHandle?.synchronize()
            try? self.fileHandle?.close()
            self.fileHandle = nil

            if let enc = self.encoder {
                mp3enc_destroy(enc)
                self.encoder = nil
            }
        }

        levelLock.withLock { latestLevel = 0.0 }
        let saved = outputURL
        outputURL = nil
        return saved
    }

    private static func softLimit(_ x: Float) -> Float {
        let a = abs(x)
        if a <= 0.85 { return x }
        let limited = 0.85 + 0.15 * tanhf((a - 0.85) / 0.15)
        return x < 0 ? -limited : limited
    }

    private func applyGainAndMeter(samples: inout [Float], count: Int) {
        guard count > 0 else { return }
        let mode = levelLock.withLock { self.gainMode }

        // Measure pre-gain RMS
        var sumSq: Float = 0.0
        for i in 0..<count {
            let s = samples[i]
            sumSq += s * s
        }
        let rms = sqrtf(sumSq / Float(count))

        let gain: Float
        if mode == .auto {
            // Smooth Automatic Gain Control targeting -12 dBFS (RMS 0.25) with noise gate at -55 dBFS
            if rms > 0.0018 {
                let desired = min(10.0, max(1.0, 0.25 / rms))
                let alpha: Float = (desired < agcGain) ? 0.35 : 0.08
                agcGain += alpha * (desired - agcGain)
            }
            gain = agcGain
        } else {
            gain = mode.linearMultiplier
        }

        var postSumSq: Float = 0.0
        for i in 0..<count {
            let boosted = Self.softLimit(samples[i] * gain)
            samples[i] = boosted
            postSumSq += boosted * boosted
        }

        let postRms = sqrtf(postSumSq / Float(count))
        let db = 20.0 * log10f(max(postRms, 1e-5))
        let normalized = max(0.0, min(1.0, (db + 55.0) / 55.0))
        levelLock.withLock {
            self.latestLevel = self.latestLevel * 0.55 + normalized * 0.45
        }
    }

    @discardableResult
    private func drainAndEncode(popBuf: inout [Float], mp3Buf: inout [UInt8]) -> Int {
        guard let enc = encoder, let fh = fileHandle else { return 0 }
        let popped = ringBuffer.pop(into: &popBuf, maxSamples: 8192 * 2)
        guard popped > 0 else { return 0 }

        applyGainAndMeter(samples: &popBuf, count: popped)

        let inFrames = popped / 2
        if abs(sourceSampleRate - Double(targetSampleRate)) < 1.0 {
            let written = popBuf.withUnsafeBufferPointer { pcmPtr in
                mp3Buf.withUnsafeMutableBufferPointer { outPtr in
                    Int(mp3enc_encode_float(enc, pcmPtr.baseAddress, Int32(inFrames), outPtr.baseAddress, Int32(outPtr.count)))
                }
            }
            if written > 0 {
                fh.write(Data(mp3Buf[0..<written]))
            }
        } else {
            // Simple linear resampler for non-standard sample rates (e.g. 96 kHz -> 48 kHz)
            let ratio = sourceSampleRate / Double(targetSampleRate)
            var resampled = [Float]()
            resampled.reserveCapacity(Int(Double(inFrames) / ratio + 4) * 2)
            var phase = resamplePhase
            while phase < Double(inFrames) {
                let idx = Int(phase)
                let frac = Float(phase - Double(idx))
                let l0 = (idx == 0) ? prevSampleL : popBuf[(idx - 1) * 2]
                let r0 = (idx == 0) ? prevSampleR : popBuf[(idx - 1) * 2 + 1]
                let l1 = popBuf[idx * 2]
                let r1 = popBuf[idx * 2 + 1]
                resampled.append(l0 + (l1 - l0) * frac)
                resampled.append(r0 + (r1 - r0) * frac)
                phase += ratio
            }
            resamplePhase = phase - Double(inFrames)
            prevSampleL = popBuf[(inFrames - 1) * 2]
            prevSampleR = popBuf[(inFrames - 1) * 2 + 1]

            let outFrames = resampled.count / 2
            if outFrames > 0 {
                let written = resampled.withUnsafeBufferPointer { pcmPtr in
                    mp3Buf.withUnsafeMutableBufferPointer { outPtr in
                        Int(mp3enc_encode_float(enc, pcmPtr.baseAddress, Int32(outFrames), outPtr.baseAddress, Int32(outPtr.count)))
                    }
                }
                if written > 0 {
                    fh.write(Data(mp3Buf[0..<written]))
                }
            }
        }
        return popped
    }

    private func cleanupResources() {
        encodeTimer?.cancel()
        encodeTimer = nil
        if aggregateDeviceID != kAudioObjectUnknown, let procID = ioProcID {
            AudioDeviceStop(aggregateDeviceID, procID)
            AudioDeviceDestroyIOProcID(aggregateDeviceID, procID)
            ioProcID = nil
        }
        if aggregateDeviceID != kAudioObjectUnknown {
            AudioHardwareDestroyAggregateDevice(aggregateDeviceID)
            aggregateDeviceID = kAudioObjectUnknown
        }
        if tapID != kAudioObjectUnknown {
            AudioHardwareDestroyProcessTap(tapID)
            tapID = kAudioObjectUnknown
        }
        if let ptr = ioScratchPtr {
            ptr.deallocate()
            ioScratchPtr = nil
        }
        try? fileHandle?.close()
        fileHandle = nil
        if let enc = encoder {
            mp3enc_destroy(enc)
            encoder = nil
        }
        isRunning = false
    }
}
