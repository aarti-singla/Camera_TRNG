/*
 * qrng_cam.c
 * Camera frames -> raw samples -> health tests -> SHA3-256 seeds.
 *
 * Input : raw 8-bit grayscale frames, W*H bytes each, from a file or stdin.
 * Build : cc -O2 -Wall -Wextra -o qrng_cam qrng_cam.c -lm
 * Run   : ./qrng_cam -w 640 -h 480 -k 2 [-f frames.raw] [-r raw_samples.bin] [-e bits] [-s step]
 *         ./qrng_cam --selftest
 *
 * Needs a little-endian CPU (Mac, Raspberry Pi and PCs are all fine).
 *
 * Steps:
 *   1. Subtract non-overlapping frame pairs (removes the fixed pattern).
 *      Identical pairs (duplicated frames) are skipped, clipped pixels are dropped,
 *      and only every step-th pixel in x and y is used (-s, default 8).
 *   2. Keep the lowest K bits of each difference as one raw sample.
 *   3. Estimate min-entropy per sample (most common value estimator only).
 *   4. Run SP 800-90B style health tests (repetition count, adaptive proportion).
 *   5. Hash enough samples with SHA3-256 to give each 256-bit seed 2x entropy margin.
 *
 * Exit codes: 0 ok, 1 usage or input error, 2 health test failed,
 *             3 entropy too low, 4 not enough data for one seed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

/* ---------- SHA3-256 (Keccak-f[1600]) ---------- */
#define ROTL64(x, y) (((x) << (y)) | ((x) >> (64 - (y))))

static const uint64_t RC[24] = {
    0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL,
    0x000000000000808bULL, 0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL,
    0x000000000000008aULL, 0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
    0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL, 0x8000000000008003ULL,
    0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
    0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL};
static const int ROTC[24] = {1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14,
                             27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44};
static const int PILN[24] = {10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4,
                             15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1};

static void keccakf(uint64_t st[25]) {
    uint64_t bc[5], t;
    for (int r = 0; r < 24; r++) {
        for (int i = 0; i < 5; i++) bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
        for (int i = 0; i < 5; i++) {
            t = bc[(i + 4) % 5] ^ ROTL64(bc[(i + 1) % 5], 1);
            for (int j = 0; j < 25; j += 5) st[j + i] ^= t;
        }
        t = st[1];
        for (int i = 0; i < 24; i++) {
            int j = PILN[i];
            bc[0] = st[j];
            st[j] = ROTL64(t, ROTC[i]);
            t = bc[0];
        }
        for (int j = 0; j < 25; j += 5) {
            for (int i = 0; i < 5; i++) bc[i] = st[j + i];
            for (int i = 0; i < 5; i++) st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
        }
        st[0] ^= RC[r];
    }
}

typedef struct { uint64_t st[25]; int pt; } sha3_ctx;

static void sha3_init(sha3_ctx *c) { memset(c, 0, sizeof *c); }

static void sha3_update(sha3_ctx *c, const uint8_t *d, size_t n) {
    uint8_t *b = (uint8_t *)c->st;
    for (size_t i = 0; i < n; i++) {
        b[c->pt++] ^= d[i];
        if (c->pt == 136) { keccakf(c->st); c->pt = 0; }
    }
}

static void sha3_final(sha3_ctx *c, uint8_t out[32]) {
    uint8_t *b = (uint8_t *)c->st;
    b[c->pt] ^= 0x06;
    b[135] ^= 0x80;
    keccakf(c->st);
    memcpy(out, b, 32);
}

static void to_hex(const uint8_t *d, size_t n, char *out) {
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static int selftest(void) {
    const char *msgs[2] = {"", "abc"};
    const char *want[2] = {
        "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a",
        "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532"};
    int bad = 0;
    for (int i = 0; i < 2; i++) {
        sha3_ctx c; uint8_t d[32]; char hex[65];
        sha3_init(&c);
        sha3_update(&c, (const uint8_t *)msgs[i], strlen(msgs[i]));
        sha3_final(&c, d);
        to_hex(d, 32, hex);
        int ok = !strcmp(hex, want[i]);
        printf("SHA3-256(\"%s\") %s\n", msgs[i], ok ? "OK" : "WRONG");
        bad += !ok;
    }
    return bad ? 1 : 0;
}

/* ---------- health tests (SP 800-90B 4.4, alpha = 2^-20) ---------- */
static double binom_crit(int n, double p, double q) {
    double cum = 0;
    for (int k = 0; k <= n; k++) {
        double lp = lgamma(n + 1.0) - lgamma(k + 1.0) - lgamma(n - k + 1.0)
                    + k * log(p) + (n - k) * log1p(-p);
        cum += exp(lp);
        if (cum >= q) return k;
    }
    return n;
}

/* returns 0 pass, 1 repetition count fail, 2 adaptive proportion fail */
static int run_health(const uint8_t *s, size_t n, double h, int k) {
    int rct_cut = 1 + (int)ceil(20.0 / h);
    int W = (k == 1) ? 1024 : 512;
    int apt_cut = 1 + (int)binom_crit(W, pow(2.0, -h), 1.0 - pow(2.0, -20.0));
    fprintf(stderr, "health tests: RCT cutoff %d, APT window %d cutoff %d (credited %.3f bits/sample)\n",
            rct_cut, W, apt_cut, h);
    int run = 1;
    for (size_t i = 1; i < n; i++) {
        if (s[i] == s[i - 1]) { if (++run >= rct_cut) return 1; }
        else run = 1;
    }
    for (size_t i = 0; i + (size_t)W <= n; i += (size_t)W) {
        uint8_t a = s[i];
        int c = 0;
        for (int j = 0; j < W; j++) if (s[i + j] == a) c++;
        if (c >= apt_cut) return 2;
    }
    return 0;
}

/* pixels outside this range are treated as clipped (black or saturated) */
#define CLIP_LO 2
#define CLIP_HI 253
/* one full window for the adaptive proportion test, so it can never be skipped */
#define MIN_SAMPLES 1024

int main(int argc, char **argv) {
    int W = 640, HT = 480, K = 2, step = 8, do_selftest = 0;
    const char *fin = NULL, *fraw = NULL;
    double h_override = -1.0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-w") && i + 1 < argc) W = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-h") && i + 1 < argc) HT = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-k") && i + 1 < argc) K = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) fin = argv[++i];
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) fraw = argv[++i];
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) h_override = atof(argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) step = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--selftest")) do_selftest = 1;
        else {
            fprintf(stderr, "usage: %s -w W -h H -k bits [-f file] [-r raw_out] [-e entropy_bits] [-s step] | --selftest\n", argv[0]);
            return 1;
        }
    }
    if (do_selftest) return selftest();
    if (W < 2 || HT < 1 || K < 1 || K > 8 || step < 1 || step >= W) { fprintf(stderr, "bad -w/-h/-k/-s\n"); return 1; }

    /* read all input */
    FILE *in = fin ? fopen(fin, "rb") : stdin;
    if (!in) { perror("open input"); return 1; }
    uint8_t *buf = NULL, tmp[65536];
    size_t len = 0, cap = 0, r;
    while ((r = fread(tmp, 1, sizeof tmp, in)) > 0) {
        if (len + r > cap) {
            cap = (len + r) * 2;
            uint8_t *nb = realloc(buf, cap);
            if (!nb) { fprintf(stderr, "out of memory\n"); free(buf); return 1; }
            buf = nb;
        }
        memcpy(buf + len, tmp, r);
        len += r;
    }
    if (fin) fclose(in);

    size_t npx = (size_t)W * (size_t)HT;
    size_t frames = len / npx, pairs = frames / 2;
    if (pairs < 1) { fprintf(stderr, "need at least 2 frames, got %zu\n", frames); free(buf); return 1; }

    uint8_t mask = (uint8_t)((1u << K) - 1u);
    size_t nsamp = 0, used = 0, dup = 0, clipped = 0;
    uint8_t *samp = malloc(pairs * npx);
    if (!samp) { fprintf(stderr, "out of memory\n"); free(buf); return 1; }

    /* 1 and 2: differences, low bits, plus diagnostics */
    double mean_acc = 0, var_acc = 0;
    double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
    size_t nxy = 0;
    for (size_t p = 0; p < pairs; p++) {
        const uint8_t *a = buf + (2 * p) * npx, *b = a + npx;
        if (!memcmp(a, b, npx)) { dup++; continue; }
        used++;
        double sa = 0, sd = 0, sdd = 0;
        for (size_t i = 0; i < npx; i++) {
            int d = (int)b[i] - (int)a[i];
            sa += a[i]; sd += d; sdd += (double)d * d;
        }
        double md = sd / npx;
        mean_acc += sa / npx;
        var_acc += (sdd / npx - md * md) / 2.0;

        for (size_t y = 0; y < (size_t)HT; y += (size_t)step) {
            int have_prev = 0, prev = 0; /* previous grid pixel in this row, if it was kept */
            for (size_t x = 0; x < (size_t)W; x += (size_t)step) {
                size_t i = y * (size_t)W + x;
                if (a[i] < CLIP_LO || a[i] > CLIP_HI || b[i] < CLIP_LO || b[i] > CLIP_HI) {
                    clipped++; have_prev = 0; continue;
                }
                int d = (int)b[i] - (int)a[i];
                samp[nsamp++] = (uint8_t)d & mask;
                if (have_prev) {
                    sx += prev; sy += d; sxx += (double)prev * prev; syy += (double)d * d; sxy += (double)prev * d;
                    nxy++;
                }
                prev = d; have_prev = 1;
            }
        }
    }
    fprintf(stderr, "frames %zu, pairs %zu (%zu identical pairs skipped), step %d, clipped pixels dropped %zu, samples %zu\n",
            frames, pairs, dup, step, clipped, nsamp);
    if (used == 0) { fprintf(stderr, "every frame pair is identical, nothing to use\n"); free(buf); free(samp); return 4; }
    fprintf(stderr, "mean pixel %.2f, noise variance (diff/2) %.3f\n", mean_acc / used, var_acc / used);
    if (nsamp < MIN_SAMPLES) {
        fprintf(stderr, "only %zu usable samples, need at least %d: fix the exposure or capture more frames\n", nsamp, MIN_SAMPLES);
        free(buf); free(samp);
        return 4;
    }
    double den = ((double)nxy * sxx - sx * sx) * ((double)nxy * syy - sy * sy);
    double corr = den > 0 ? ((double)nxy * sxy - sx * sy) / sqrt(den) : 0.0;
    fprintf(stderr, "correlation of differences between neighbouring samples (%d px apart) %.4f%s\n", step, corr,
            fabs(corr) > 0.1 ? "  WARNING: pixels are correlated, treat entropy estimate as too high" : "");

    if (fraw) {
        FILE *fo = fopen(fraw, "wb");
        if (fo) { fwrite(samp, 1, nsamp, fo); fclose(fo); fprintf(stderr, "raw samples written to %s (%d bits per symbol)\n", fraw, K); }
    }

    /* 3: most common value estimate */
    size_t counts[256] = {0}, cmax = 0;
    for (size_t i = 0; i < nsamp; i++) counts[samp[i]]++;
    for (int i = 0; i < 256; i++) if (counts[i] > cmax) cmax = counts[i];
    double phat = (double)cmax / (double)nsamp;
    double pu = phat + 2.576 * sqrt(phat * (1.0 - phat) / ((double)nsamp - 1.0));
    if (pu > 1.0) pu = 1.0;
    double h_mcv = -log2(pu);
    double h_cred = (h_override > 0) ? h_override : 0.5 * h_mcv;
    fprintf(stderr, "MCV min-entropy estimate %.3f bits/sample, credited %.3f (%s)\n", h_mcv, h_cred,
            h_override > 0 ? "from -e" : "half of MCV, run NIST ea_non_iid and pass -e");
    if (h_cred < 0.01) { fprintf(stderr, "entropy too low, refusing to output\n"); free(buf); free(samp); return 3; }
    if (h_cred > K) h_cred = K;

    /* 4: health tests, fail closed */
    int hf = run_health(samp, nsamp, h_cred, K);
    if (hf) {
        fprintf(stderr, "HEALTH TEST FAILED (%s), no output\n", hf == 1 ? "repetition count" : "adaptive proportion");
        free(buf); free(samp);
        return 2;
    }
    fprintf(stderr, "health tests passed\n");

    /* 5: condition with SHA3-256, 2x entropy margin per 256-bit seed */
    size_t need = (size_t)ceil(512.0 / h_cred);
    size_t nseeds = nsamp / need;
    if (nseeds == 0) {
        fprintf(stderr, "need %zu samples per seed, have %zu, capture more frames\n", need, nsamp);
        free(buf); free(samp);
        return 4;
    }
    for (size_t s = 0; s < nseeds; s++) {
        sha3_ctx c; uint8_t d[32]; char hex[65];
        sha3_init(&c);
        sha3_update(&c, samp + s * need, need);
        sha3_final(&c, d);
        to_hex(d, 32, hex);
        printf("%s\n", hex);
    }
    fprintf(stderr, "%zu seeds written (%zu samples per seed)\n", nseeds, need);
    free(buf); free(samp);
    return 0;
}