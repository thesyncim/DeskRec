#ifndef MP3ENC_H
#define MP3ENC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mp3enc_ctx mp3enc_ctx;

/**
 * Create a new MPEG-1 Layer III (MP3) encoder instance.
 *
 * @param sample_rate  Supported rates: 32000, 44100, 48000 Hz.
 * @param channels     1 (mono) or 2 (stereo). Output is always stereo MPEG-1 Layer III
 *                     (mono input is duplicated to both channels).
 * @param bitrate_kbps Supported bitrates: 128, 160, 192, 224, 256, 320 kbps.
 * @return             Opaque encoder context, or NULL on invalid parameters / OOM.
 */
mp3enc_ctx *mp3enc_create(int sample_rate, int channels, int bitrate_kbps);

/**
 * Destroy an encoder instance and free its memory.
 */
void mp3enc_destroy(mp3enc_ctx *ctx);

/**
 * Encode interleaved float32 PCM samples (in [-1.0, 1.0]) into MP3 frames.
 *
 * @param ctx            Encoder context.
 * @param pcm            Interleaved float32 PCM input (frame_count * channels samples).
 * @param frame_count    Number of PCM frames (samples per channel).
 * @param out_buf        Caller-provided output buffer for encoded MP3 bytes.
 * @param out_buf_size   Size of out_buf in bytes (recommended: >= 8192 + frame_count * 2).
 * @return               Number of MP3 bytes written to out_buf, or -1 if out_buf is too small.
 */
int mp3enc_encode_float(
    mp3enc_ctx *ctx,
    const float *pcm,
    int frame_count,
    uint8_t *out_buf,
    int out_buf_size
);

/**
 * Flush any remaining buffered PCM samples (padded with silence to a full 1152-sample frame).
 *
 * @param ctx          Encoder context.
 * @param out_buf      Output buffer (at least 4096 bytes recommended).
 * @param out_buf_size Size of out_buf in bytes.
 * @return             Number of MP3 bytes written, or -1 on error.
 */
int mp3enc_flush(mp3enc_ctx *ctx, uint8_t *out_buf, int out_buf_size);

#ifdef __cplusplus
}
#endif

#endif /* MP3ENC_H */
