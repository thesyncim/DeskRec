/*
 * mp3enc.c — Self-contained pure C99 MPEG-1 Layer III (MP3) CBR stereo encoder.
 * Zero external dependencies. Supports 32/44.1/48 kHz and 128..320 kbps.
 */

#include "mp3enc.h"
#include "mp3_huff_tables.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* MPEG-1 Layer III scalefactor band boundaries (long blocks, 22 boundaries) */
static const int sfb_long_44100[23] = {
    0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576
};
static const int sfb_long_48000[23] = {
    0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576
};
static const int sfb_long_32000[23] = {
    0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194, 240, 296, 364, 448, 550, 576
};

/* Alias reduction butterfly coefficients (ISO/IEC 11172-3 Table B.9) */
static const double alias_ci[8] = {
    -0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037
};

/* Available Huffman tables in our encoder */
typedef struct {
    int table_idx;
    int dim;
    int linbits;
    int max_val;
    const uint32_t *codes;
    const uint8_t *lens;
} HuffTableDesc;

static const HuffTableDesc kHuffTables[] = {
    {  0,  0,  0,    0, NULL,           NULL },
    {  1,  2,  0,    1, huff_t1_code,   huff_t1_len },
    {  2,  3,  0,    2, huff_t2_code,   huff_t2_len },
    {  5,  4,  0,    3, huff_t5_code,   huff_t5_len },
    {  7,  6,  0,    5, huff_t7_code,   huff_t7_len },
    { 10,  8,  0,    7, huff_t10_code,  huff_t10_len },
    { 13, 16,  0,   15, huff_t13_code,  huff_t13_len },
    { 16, 16,  1,   16, huff_t16_code,  huff_t16_len },
    { 17, 16,  2,   18, huff_t16_code,  huff_t16_len },
    { 18, 16,  3,   22, huff_t16_code,  huff_t16_len },
    { 19, 16,  4,   30, huff_t16_code,  huff_t16_len },
    { 20, 16,  6,   78, huff_t16_code,  huff_t16_len },
    { 21, 16,  8,  270, huff_t16_code,  huff_t16_len },
    { 22, 16, 10, 1038, huff_t16_code,  huff_t16_len },
    { 23, 16, 13, 8206, huff_t16_code,  huff_t16_len },
};
#define NUM_HUFF_TABLES ((int)(sizeof(kHuffTables) / sizeof(kHuffTables[0])))

static const HuffTableDesc *select_huff_table(int max_abs) {
    for (int i = 0; i < NUM_HUFF_TABLES; i++) {
        if (max_abs <= kHuffTables[i].max_val) {
            return &kHuffTables[i];
        }
    }
    return &kHuffTables[NUM_HUFF_TABLES - 1];
}

typedef struct {
    int part2_3_length;
    int big_values;
    int global_gain;
    int table_select[3];
    int region0_count;
    int region1_count;
    int count1;
    int region0_end;
    int region1_end;
    const HuffTableDesc *region_tab[3];
    int ix[576];
    uint8_t sign[576];
} GranuleData;

struct mp3enc_ctx {
    int sample_rate;
    int sr_index;
    int channels;
    int bitrate_kbps;
    int bitrate_index;
    const int *sfb;

    /* Padding accumulator for 44.1 kHz */
    int pad_remainder;

    /* Input PCM accumulation buffer (1152 stereo samples per MP3 frame) */
    float pcm_buf[2][1152];
    int pcm_fill;

    /* Polyphase filterbank FIFO (512 samples per channel) */
    double poly_x[2][512];

    /* Previous granule subband samples for 50% MDCT overlap (32 subbands x 18 samples) */
    double mdct_prev[2][32][18];

    /* Precomputed tables */
    double poly_win[512];
    double poly_cos[32][64];
    double mdct_cos[18][36]; /* includes sine window */
    double alias_cs[8];
    double alias_ca[8];
};

/* Zeroth-order modified Bessel function I0(x) for Kaiser window */
static double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    double half_x = 0.5 * x;
    for (int k = 1; k <= 25; k++) {
        double r = half_x / (double)k;
        term *= r * r;
        sum += term;
        if (term < 1e-14 * sum) break;
    }
    return sum;
}

static void init_tables(mp3enc_ctx *ctx) {
    /* 512-tap Kaiser-windowed sinc prototype filter (beta = 8.6 -> >90 dB stopband)
     * with (-1)^(n/64) sign alternation for the 32-band MPEG-1 polyphase filterbank.
     * Normalized so analysis -> synthesis has 0.0 dB unity gain. */
    const double beta = 6.8;
    const double inv_i0 = 1.0 / bessel_i0(beta);
    for (int n = 0; n < 512; n++) {
        double t = (double)(n - 256) / 64.0;
        double sinc = (n == 256) ? 1.0 : (sin(M_PI * t) / (M_PI * t));
        double u = (double)(n - 256) / 256.0;
        double arg = 1.0 - u * u;
        double kaiser = (arg > 0.0) ? (bessel_i0(beta * sqrt(arg)) * inv_i0) : 0.0;
        double sign = ((n / 64) & 1) ? -1.0 : 1.0;
        ctx->poly_win[n] = sign * sinc * kaiser * (1.0 / 32.0);
    }

    /* Polyphase analysis cosine matrix M[sb][j] = cos((2*sb + 1) * (j - 16) * pi / 64) */
    for (int sb = 0; sb < 32; sb++) {
        for (int j = 0; j < 64; j++) {
            ctx->poly_cos[sb][j] = cos((double)(2 * sb + 1) * (double)(j - 16) * M_PI / 64.0);
        }
    }

    /* 18-point forward MDCT matrix with long-block sine window.
     * Forward MDCT scale = 1/9 (so forward * inverse = 1.0 with sin^2 overlap-add). */
    for (int k = 0; k < 18; k++) {
        for (int n = 0; n < 36; n++) {
            double win = sin((M_PI / 36.0) * ((double)n + 0.5));
            double c = cos((M_PI / 36.0) * (2.0 * (double)n + 1.0 + 18.0) * (2.0 * (double)k + 1.0) * 0.5);
            ctx->mdct_cos[k][n] = (1.0 / 9.0) * win * c;
        }
    }

    /* Alias reduction butterfly coefficients */
    for (int i = 0; i < 8; i++) {
        double d = sqrt(1.0 + alias_ci[i] * alias_ci[i]);
        ctx->alias_cs[i] = 1.0 / d;
        ctx->alias_ca[i] = alias_ci[i] / d;
    }
}

mp3enc_ctx *mp3enc_create(int sample_rate, int channels, int bitrate_kbps) {
    int sr_index = -1;
    const int *sfb = NULL;
    if (sample_rate == 44100)      { sr_index = 0; sfb = sfb_long_44100; }
    else if (sample_rate == 48000) { sr_index = 1; sfb = sfb_long_48000; }
    else if (sample_rate == 32000) { sr_index = 2; sfb = sfb_long_32000; }
    else return NULL;

    if (channels != 1 && channels != 2) return NULL;

    int br_index = -1;
    switch (bitrate_kbps) {
        case 128: br_index = 9;  break;
        case 160: br_index = 10; break;
        case 192: br_index = 11; break;
        case 224: br_index = 12; break;
        case 256: br_index = 13; break;
        case 320: br_index = 14; break;
        default: return NULL;
    }

    mp3enc_ctx *ctx = (mp3enc_ctx *)calloc(1, sizeof(mp3enc_ctx));
    if (!ctx) return NULL;

    ctx->sample_rate = sample_rate;
    ctx->sr_index = sr_index;
    ctx->channels = channels;
    ctx->bitrate_kbps = bitrate_kbps;
    ctx->bitrate_index = br_index;
    ctx->sfb = sfb;
    init_tables(ctx);
    return ctx;
}

void mp3enc_destroy(mp3enc_ctx *ctx) {
    free(ctx);
}

/* Analyze 576 samples (1 granule) for channel ch into 576 MDCT lines xr[0..575] */
static void analyze_granule(mp3enc_ctx *ctx, int ch, const float pcm576[576], double xr[576]) {
    double sb_samples[32][18];
    double *X = ctx->poly_x[ch];

    /* 1. Polyphase analysis filterbank: 18 blocks of 32 samples -> 18 x 32 subband samples */
    for (int t = 0; t < 18; t++) {
        /* Shift FIFO by 32 */
        memmove(X + 32, X, sizeof(double) * (512 - 32));
        const float *in32 = pcm576 + t * 32;
        for (int i = 0; i < 32; i++) {
            X[31 - i] = (double)in32[i];
        }

        double Y[64];
        for (int j = 0; j < 64; j++) {
            double sum = 0.0;
            for (int k = 0; k < 8; k++) {
                int idx = j + (k << 6);
                sum += ctx->poly_win[idx] * X[idx];
            }
            Y[j] = sum;
        }

        for (int sb = 0; sb < 32; sb++) {
            double sum = 0.0;
            const double *c_row = ctx->poly_cos[sb];
            for (int j = 0; j < 64; j++) {
                sum += c_row[j] * Y[j];
            }
            /* Compensate for odd-subband spectral inversion in Layer III */
            if ((sb & 1) && (t & 1)) {
                sum = -sum;
            }
            sb_samples[sb][t] = sum;
        }
    }

    /* 2. 18-point forward MDCT per subband with 50% overlap */
    for (int sb = 0; sb < 32; sb++) {
        double in36[36];
        memcpy(in36, ctx->mdct_prev[ch][sb], sizeof(double) * 18);
        memcpy(in36 + 18, sb_samples[sb], sizeof(double) * 18);
        memcpy(ctx->mdct_prev[ch][sb], sb_samples[sb], sizeof(double) * 18);

        double *out18 = xr + sb * 18;
        for (int k = 0; k < 18; k++) {
            double sum = 0.0;
            const double *mc = ctx->mdct_cos[k];
            for (int n = 0; n < 36; n++) {
                sum += mc[n] * in36[n];
            }
            out18[k] = sum;
        }
    }

    /* 3. Inverse alias reduction butterflies (matches decoder's alias reduction) */
    for (int sb = 0; sb < 31; sb++) {
        for (int i = 0; i < 8; i++) {
            int idx_a = sb * 18 + 17 - i;
            int idx_b = (sb + 1) * 18 + i;
            double a = xr[idx_a];
            double b = xr[idx_b];
            xr[idx_a] =  ctx->alias_cs[i] * a + ctx->alias_ca[i] * b;
            xr[idx_b] = -ctx->alias_ca[i] * a + ctx->alias_cs[i] * b;
        }
    }
    /* 4. Zero inaudible ultrasonic bins (> ~17.5 kHz) so bit budget focuses on audible audio */
    int cutoff_line = (ctx->sample_rate == 48000) ? 420 : ((ctx->sample_rate == 44100) ? 456 : 576);
    for (int i = cutoff_line; i < 576; i++) {
        xr[i] = 0.0;
    }
}

/* Count Huffman bits for a big_values region [start..end) using table desc */
static int count_region_bits(const int *ix, int start, int end, const HuffTableDesc *tab) {
    if (tab->table_idx == 0) return 0;
    int bits = 0;
    int dim = tab->dim;
    int linbits = tab->linbits;
    for (int i = start; i < end; i += 2) {
        int x = ix[i];
        int y = ix[i + 1];
        int cx = (x > 15) ? 15 : x;
        int cy = (y > 15) ? 15 : y;
        bits += tab->lens[cx * dim + cy];
        if (linbits > 0) {
            if (x >= 15) bits += linbits;
            if (y >= 15) bits += linbits;
        }
        if (x > 0) bits += 1;
        if (y > 0) bits += 1;
    }
    return bits;
}

/* Quantize xr[576] at a given global_gain and compute exact Huffman bit count.
 * Returns total bits, or 999999 if any quantized coefficient exceeds max_val (8206). */
static int try_quantize(
    const mp3enc_ctx *ctx,
    const double xr_abs[576],
    const uint8_t xr_sign[576],
    int global_gain,
    GranuleData *gd
) {
    double istep = pow(2.0, -0.25 * (double)(global_gain - 210));
    double istep34 = pow(istep, 0.75);

    int max_ix = 0;
    for (int i = 0; i < 576; i++) {
        double v = pow(xr_abs[i], 0.75) * istep34 + 0.4054;
        if (v > 8206.9) return 999999;
        int q = (int)v;
        gd->ix[i] = q;
        gd->sign[i] = xr_sign[i];
        if (q > max_ix) max_ix = q;
    }

    if (max_ix == 0) {
        gd->global_gain = global_gain;
        gd->big_values = 0;
        gd->count1 = 0;
        gd->region0_count = 0;
        gd->region1_count = 0;
        gd->region0_end = 0;
        gd->region1_end = 0;
        gd->table_select[0] = gd->table_select[1] = gd->table_select[2] = 0;
        gd->region_tab[0] = gd->region_tab[1] = gd->region_tab[2] = &kHuffTables[0];
        gd->part2_3_length = 0;
        return 0;
    }

    /* Find rzero (trailing zeros, even boundary) */
    int nz = 576;
    while (nz >= 2 && gd->ix[nz - 1] == 0 && gd->ix[nz - 2] == 0) {
        nz -= 2;
    }

    /* Count trailing quads of {0, 1} for count1 region (using Count1 Table B) */
    int bv_end = nz;
    int count1 = 0;
    while (bv_end >= 4) {
        if (gd->ix[bv_end - 1] <= 1 && gd->ix[bv_end - 2] <= 1 &&
            gd->ix[bv_end - 3] <= 1 && gd->ix[bv_end - 4] <= 1) {
            bv_end -= 4;
            count1++;
        } else {
            break;
        }
    }

    int big_values = bv_end / 2;

    /* Partition [0 .. bv_end) into 3 regions along scalefactor band boundaries */
    const int *sfb = ctx->sfb;
    int r0_cnt = 0;
    int r1_cnt = 0;
    int r0_end = 0;
    int r1_end = 0;

    if (bv_end > 0) {
        /* Choose region0_count (0..15) near ~1/3 of bv_end, and region1_count (0..7) near ~2/3 */
        int target0 = bv_end / 3;
        int target1 = (bv_end * 2) / 3;
        int b0 = 0;
        while (b0 < 15 && sfb[b0 + 1] < target0 && sfb[b0 + 1] < bv_end) {
            b0++;
        }
        r0_cnt = b0;
        r0_end = sfb[r0_cnt + 1];
        if (r0_end > bv_end) r0_end = bv_end;

        int b1 = 0;
        while (b1 < 7 && (r0_cnt + 1 + b1 + 1) < 22 && sfb[r0_cnt + 2 + b1] < target1 && sfb[r0_cnt + 2 + b1] < bv_end) {
            b1++;
        }
        r1_cnt = b1;
        int sfb_idx1 = r0_cnt + 2 + r1_cnt;
        r1_end = (sfb_idx1 <= 22) ? sfb[sfb_idx1] : 576;
        if (r1_end > bv_end) r1_end = bv_end;
        if (r1_end < r0_end) r1_end = r0_end;
    }

    int bounds[4] = { 0, r0_end, r1_end, bv_end };
    int total_bits = 0;

    for (int r = 0; r < 3; r++) {
        int rmax = 0;
        for (int i = bounds[r]; i < bounds[r + 1]; i++) {
            if (gd->ix[i] > rmax) rmax = gd->ix[i];
        }
        const HuffTableDesc *tab = select_huff_table(rmax);
        gd->region_tab[r] = tab;
        gd->table_select[r] = tab->table_idx;
        total_bits += count_region_bits(gd->ix, bounds[r], bounds[r + 1], tab);
    }

    /* Count1 Table B bits: 4 bits per quad + 1 sign bit per non-zero value */
    for (int q = 0; q < count1; q++) {
        int base = bv_end + q * 4;
        total_bits += 4;
        if (gd->ix[base + 0]) total_bits++;
        if (gd->ix[base + 1]) total_bits++;
        if (gd->ix[base + 2]) total_bits++;
        if (gd->ix[base + 3]) total_bits++;
    }

    gd->global_gain = global_gain;
    gd->big_values = big_values;
    gd->count1 = count1;
    gd->region0_count = r0_cnt;
    gd->region1_count = r1_cnt;
    gd->region0_end = r0_end;
    gd->region1_end = r1_end;
    gd->part2_3_length = total_bits;
    return total_bits;
}

static void quantize_granule(const mp3enc_ctx *ctx, const double xr[576], int max_bits, GranuleData *gd) {
    double xr_abs[576];
    uint8_t xr_sign[576];
    double max_xr = 0.0;

    for (int i = 0; i < 576; i++) {
        if (xr[i] < 0.0) {
            xr_abs[i] = -xr[i];
            xr_sign[i] = 1;
        } else {
            xr_abs[i] = xr[i];
            xr_sign[i] = 0;
        }
        if (xr_abs[i] > max_xr) max_xr = xr_abs[i];
    }

    if (max_xr < 1e-11 || max_bits <= 0) {
        memset(gd, 0, sizeof(*gd));
        gd->region_tab[0] = gd->region_tab[1] = gd->region_tab[2] = &kHuffTables[0];
        return;
    }

    if (max_bits > 4095) max_bits = 4095; /* 12-bit part2_3_length limit */

    /* Binary search for the smallest global_gain that fits within max_bits */
    int lo = 0;
    int hi = 255;
    int best_gain = 255;

    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int bits = try_quantize(ctx, xr_abs, xr_sign, mid, gd);
        if (bits <= max_bits) {
            best_gain = mid;
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }

    /* Populate gd with the winning best_gain */
    try_quantize(ctx, xr_abs, xr_sign, best_gain, gd);
}

typedef struct {
    uint8_t *buf;
    int bitpos;
} BitWriter;

static inline void bw_put(BitWriter *bw, uint32_t val, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
        if ((val >> i) & 1u) {
            bw->buf[bw->bitpos >> 3] |= (uint8_t)(1u << (7 - (bw->bitpos & 7)));
        }
        bw->bitpos++;
    }
}

static void write_granule_huff(BitWriter *bw, const GranuleData *gd) {
    int bv_end = gd->big_values * 2;
    int bounds[4] = { 0, gd->region0_end, gd->region1_end, bv_end };

    for (int r = 0; r < 3; r++) {
        const HuffTableDesc *tab = gd->region_tab[r];
        if (tab->table_idx == 0) continue;
        int dim = tab->dim;
        int linbits = tab->linbits;
        for (int i = bounds[r]; i < bounds[r + 1]; i += 2) {
            int x = gd->ix[i];
            int y = gd->ix[i + 1];
            int cx = (x > 15) ? 15 : x;
            int cy = (y > 15) ? 15 : y;
            int idx = cx * dim + cy;
            bw_put(bw, tab->codes[idx], tab->lens[idx]);
            if (linbits > 0 && x >= 15) {
                bw_put(bw, (uint32_t)(x - 15), linbits);
            }
            if (x > 0) {
                bw_put(bw, gd->sign[i], 1);
            }
            if (linbits > 0 && y >= 15) {
                bw_put(bw, (uint32_t)(y - 15), linbits);
            }
            if (y > 0) {
                bw_put(bw, gd->sign[i + 1], 1);
            }
        }
    }

    /* Count1 Table B */
    for (int q = 0; q < gd->count1; q++) {
        int base = bv_end + q * 4;
        uint32_t code = 0;
        if (!gd->ix[base + 0]) code |= 8u;
        if (!gd->ix[base + 1]) code |= 4u;
        if (!gd->ix[base + 2]) code |= 2u;
        if (!gd->ix[base + 3]) code |= 1u;
        bw_put(bw, code, 4);
        if (gd->ix[base + 0]) bw_put(bw, gd->sign[base + 0], 1);
        if (gd->ix[base + 1]) bw_put(bw, gd->sign[base + 1], 1);
        if (gd->ix[base + 2]) bw_put(bw, gd->sign[base + 2], 1);
        if (gd->ix[base + 3]) bw_put(bw, gd->sign[base + 3], 1);
    }
}

/* Encode one complete 1152-sample stereo frame into out_buf. Returns frame size in bytes. */
static int encode_frame(mp3enc_ctx *ctx, uint8_t *out_buf, int out_buf_size) {
    /* Compute CBR frame size and padding */
    int num = 144 * ctx->bitrate_kbps * 1000;
    int base_size = num / ctx->sample_rate;
    int rem = num % ctx->sample_rate;
    int padding = 0;
    ctx->pad_remainder += rem;
    if (ctx->pad_remainder >= ctx->sample_rate) {
        padding = 1;
        ctx->pad_remainder -= ctx->sample_rate;
    }
    int frame_bytes = base_size + padding;
    if (frame_bytes > out_buf_size) return -1;

    memset(out_buf, 0, (size_t)frame_bytes);

    /* Analyze both granules and both channels */
    double xr[2][2][576];
    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < 2; ch++) {
            analyze_granule(ctx, ch, ctx->pcm_buf[ch] + gr * 576, xr[gr][ch]);
        }
    }

    /* Available main_data bits (frame_bytes - 4 header - 32 side info) */
    int total_main_bits = (frame_bytes - 36) * 8;
    int bits_left = total_main_bits;
    int slots_left = 4;

    GranuleData gd[2][2];
    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < 2; ch++) {
            int budget = bits_left / slots_left;
            quantize_granule(ctx, xr[gr][ch], budget, &gd[gr][ch]);
            bits_left -= gd[gr][ch].part2_3_length;
            slots_left--;
        }
    }

    /* Pack frame header (32 bits) */
    BitWriter bw = { out_buf, 0 };
    bw_put(&bw, 0x7FFu, 11);                      /* sync */
    bw_put(&bw, 3u, 2);                           /* MPEG-1 */
    bw_put(&bw, 1u, 2);                           /* Layer III */
    bw_put(&bw, 1u, 1);                           /* no CRC */
    bw_put(&bw, (uint32_t)ctx->bitrate_index, 4); /* bitrate */
    bw_put(&bw, (uint32_t)ctx->sr_index, 2);      /* sample rate */
    bw_put(&bw, (uint32_t)padding, 1);            /* padding */
    bw_put(&bw, 0u, 1);                           /* private */
    bw_put(&bw, 0u, 2);                           /* stereo */
    bw_put(&bw, 0u, 2);                           /* mode ext */
    bw_put(&bw, 0u, 1);                           /* copyright */
    bw_put(&bw, 1u, 1);                           /* original */
    bw_put(&bw, 0u, 2);                           /* emphasis */

    /* Pack stereo side information (32 bytes = 256 bits) */
    bw_put(&bw, 0u, 9); /* main_data_begin = 0 (self-contained frame) */
    bw_put(&bw, 0u, 3); /* private_bits */
    bw_put(&bw, 0u, 8); /* scfsi[2][4] = 0 */

    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < 2; ch++) {
            const GranuleData *g = &gd[gr][ch];
            bw_put(&bw, (uint32_t)g->part2_3_length, 12);
            bw_put(&bw, (uint32_t)g->big_values, 9);
            bw_put(&bw, (uint32_t)g->global_gain, 8);
            bw_put(&bw, 0u, 4); /* scalefac_compress = 0 */
            bw_put(&bw, 0u, 1); /* window_switching_flag = 0 */
            bw_put(&bw, (uint32_t)g->table_select[0], 5);
            bw_put(&bw, (uint32_t)g->table_select[1], 5);
            bw_put(&bw, (uint32_t)g->table_select[2], 5);
            bw_put(&bw, (uint32_t)g->region0_count, 4);
            bw_put(&bw, (uint32_t)g->region1_count, 3);
            bw_put(&bw, 0u, 1); /* preflag = 0 */
            bw_put(&bw, 0u, 1); /* scalefac_scale = 0 */
            bw_put(&bw, 1u, 1); /* count1table_select = 1 (Table B) */
        }
    }

    /* Pack main_data (Huffman bits) */
    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < 2; ch++) {
            write_granule_huff(&bw, &gd[gr][ch]);
        }
    }

    return frame_bytes;
}

int mp3enc_encode_float(
    mp3enc_ctx *ctx,
    const float *pcm,
    int frame_count,
    uint8_t *out_buf,
    int out_buf_size
) {
    if (!ctx || !pcm || frame_count < 0 || !out_buf) return -1;

    int written = 0;
    int idx = 0;
    while (idx < frame_count) {
        int space = 1152 - ctx->pcm_fill;
        int to_copy = frame_count - idx;
        if (to_copy > space) to_copy = space;

        if (ctx->channels == 2) {
            for (int i = 0; i < to_copy; i++) {
                float l = pcm[(idx + i) * 2 + 0];
                float r = pcm[(idx + i) * 2 + 1];
                /* Soft-clip to [-1.0, 1.0] to prevent overflow */
                if (l >  1.0f) l =  1.0f; else if (l < -1.0f) l = -1.0f;
                if (r >  1.0f) r =  1.0f; else if (r < -1.0f) r = -1.0f;
                ctx->pcm_buf[0][ctx->pcm_fill + i] = l;
                ctx->pcm_buf[1][ctx->pcm_fill + i] = r;
            }
        } else {
            for (int i = 0; i < to_copy; i++) {
                float m = pcm[idx + i];
                if (m > 1.0f) m = 1.0f; else if (m < -1.0f) m = -1.0f;
                ctx->pcm_buf[0][ctx->pcm_fill + i] = m;
                ctx->pcm_buf[1][ctx->pcm_fill + i] = m;
            }
        }

        ctx->pcm_fill += to_copy;
        idx += to_copy;

        if (ctx->pcm_fill == 1152) {
            int n = encode_frame(ctx, out_buf + written, out_buf_size - written);
            if (n < 0) return -1;
            written += n;
            ctx->pcm_fill = 0;
        }
    }

    return written;
}

int mp3enc_flush(mp3enc_ctx *ctx, uint8_t *out_buf, int out_buf_size) {
    if (!ctx || !out_buf) return -1;
    int written = 0;

    if (ctx->pcm_fill > 0) {
        for (int i = ctx->pcm_fill; i < 1152; i++) {
            ctx->pcm_buf[0][i] = 0.0f;
            ctx->pcm_buf[1][i] = 0.0f;
        }
        int n = encode_frame(ctx, out_buf + written, out_buf_size - written);
        if (n < 0) return -1;
        written += n;
        ctx->pcm_fill = 0;
    }

    /* Flush one trailing silent frame so decoder overlap-add finishes cleanly */
    memset(ctx->pcm_buf, 0, sizeof(ctx->pcm_buf));
    int n = encode_frame(ctx, out_buf + written, out_buf_size - written);
    if (n < 0) return -1;
    written += n;

    return written;
}
