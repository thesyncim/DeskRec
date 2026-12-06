#include "../Sources/MP3Encoder/mp3enc.h"
#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int test_roundtrip(int sr, int bitrate, const char *path) {
    int total_frames = sr * 2; /* 2 seconds */
    float *pcm = (float *)malloc(sizeof(float) * (size_t)total_frames * 2);
    for (int i = 0; i < total_frames; i++) {
        double t = (double)i / (double)sr;
        pcm[i * 2 + 0] = (float)(0.45 * sin(2.0 * M_PI * 440.0 * t));
        pcm[i * 2 + 1] = (float)(0.25 * sin(2.0 * M_PI * 1125.0 * t) + 0.20 * sin(2.0 * M_PI * 2625.0 * t));
    }

    mp3enc_ctx *enc = mp3enc_create(sr, 2, bitrate);
    if (!enc) {
        fprintf(stderr, "mp3enc_create failed\n");
        free(pcm);
        return 1;
    }

    int out_cap = total_frames * 4;
    uint8_t *mp3 = (uint8_t *)malloc((size_t)out_cap);
    int n1 = mp3enc_encode_float(enc, pcm, total_frames, mp3, out_cap);
    int n2 = mp3enc_flush(enc, mp3 + n1, out_cap - n1);
    mp3enc_destroy(enc);

    if (n1 < 0 || n2 < 0) {
        fprintf(stderr, "encode/flush failed\n");
        free(pcm);
        free(mp3);
        return 1;
    }
    int total_bytes = n1 + n2;

    FILE *fp = fopen(path, "wb");
    fwrite(mp3, 1, (size_t)total_bytes, fp);
    fclose(fp);
    free(mp3);

    /* Decode back using Apple's ExtAudioFile (CoreAudio MP3 decoder) */
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    ExtAudioFileRef extFile = NULL;
    OSStatus st = ExtAudioFileOpenURL(url, &extFile);
    CFRelease(url);
    if (st != noErr) {
        fprintf(stderr, "ExtAudioFileOpenURL failed: %d\n", (int)st);
        free(pcm);
        return 1;
    }

    AudioStreamBasicDescription outFmt = {0};
    outFmt.mSampleRate = (Float64)sr;
    outFmt.mFormatID = kAudioFormatLinearPCM;
    outFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    outFmt.mBytesPerPacket = 8;
    outFmt.mFramesPerPacket = 1;
    outFmt.mBytesPerFrame = 8;
    outFmt.mChannelsPerFrame = 2;
    outFmt.mBitsPerChannel = 32;
    ExtAudioFileSetProperty(extFile, kExtAudioFileProperty_ClientDataFormat, sizeof(outFmt), &outFmt);

    int dec_cap = total_frames + 8192;
    float *dec = (float *)calloc((size_t)dec_cap * 2, sizeof(float));
    int dec_total = 0;
    while (dec_total < dec_cap) {
        UInt32 frames = (UInt32)(dec_cap - dec_total);
        AudioBufferList abl;
        abl.mNumberBuffers = 1;
        abl.mBuffers[0].mNumberChannels = 2;
        abl.mBuffers[0].mDataByteSize = frames * 8;
        abl.mBuffers[0].mData = dec + dec_total * 2;
        st = ExtAudioFileRead(extFile, &frames, &abl);
        if (st != noErr || frames == 0) break;
        dec_total += (int)frames;
    }
    ExtAudioFileDispose(extFile);

    /* Measure RMS, peak, and best-aligned SNR on middle 1 second (skipping encoder/decoder delay) */
    int start = sr / 2;
    int len = sr;
    double ref_rms_l = 0, ref_rms_r = 0, dec_rms_l = 0, dec_rms_r = 0;
    for (int i = 0; i < len; i++) {
        double rl = pcm[(start + i) * 2 + 0];
        double rr = pcm[(start + i) * 2 + 1];
        double dl = dec[(start + i) * 2 + 0];
        double dr = dec[(start + i) * 2 + 1];
        ref_rms_l += rl * rl;
        ref_rms_r += rr * rr;
        dec_rms_l += dl * dl;
        dec_rms_r += dr * dr;
    }
    ref_rms_l = sqrt(ref_rms_l / len);
    ref_rms_r = sqrt(ref_rms_r / len);
    dec_rms_l = sqrt(dec_rms_l / len);
    dec_rms_r = sqrt(dec_rms_r / len);

    /* Find exact sample delay between original and decoded (search 0..2500 samples) using both L and R */
    int best_lag = 0;
    double best_corr = -1e9;
    for (int lag = 0; lag <= 2500; lag++) {
        double c = 0;
        for (int i = 0; i < 4000; i++) {
            c += (double)pcm[(start + i) * 2 + 0] * (double)dec[(start + i + lag) * 2 + 0];
            c += (double)pcm[(start + i) * 2 + 1] * (double)dec[(start + i + lag) * 2 + 1];
        }
        if (c > best_corr) {
            best_corr = c;
            best_lag = lag;
        }
    }

    double sig_pow_l = 0, sig_pow_r = 0, err_pow_l = 0, err_pow_r = 0;
    for (int i = 0; i < len; i++) {
        double rl = pcm[(start + i) * 2 + 0];
        double rr = pcm[(start + i) * 2 + 1];
        double dl = dec[(start + i + best_lag) * 2 + 0];
        double dr = dec[(start + i + best_lag) * 2 + 1];
        sig_pow_l += rl * rl;
        sig_pow_r += rr * rr;
        err_pow_l += (rl - dl) * (rl - dl);
        err_pow_r += (rr - dr) * (rr - dr);
    }
    double snr_l = 10.0 * log10(sig_pow_l / (err_pow_l + 1e-18));
    double snr_r = 10.0 * log10(sig_pow_r / (err_pow_r + 1e-18));

    printf("[%d Hz, %d kbps] bytes=%d, decoded=%d frames, gainRatio L=%.4f R=%.4f, lag=%d, SNR L=%.1f dB R=%.1f dB\n",
           sr, bitrate, total_bytes, dec_total,
           dec_rms_l / ref_rms_l, dec_rms_r / ref_rms_r,
           best_lag, snr_l, snr_r);

    free(pcm);
    free(dec);
    return (snr_l > 20.0 && snr_r > 20.0) ? 0 : 1;
}

int main(void) {
    int fail = 0;
    fail |= test_roundtrip(48000, 192, "/tmp/deskrec_test_48k.mp3");
    fail |= test_roundtrip(44100, 192, "/tmp/deskrec_test_44k.mp3");
    fail |= test_roundtrip(48000, 320, "/tmp/deskrec_test_320k.mp3");
    return fail;
}
