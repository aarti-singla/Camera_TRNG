/*
 * noise_vs_light.c
 * Does the camera noise grow with light, as photon shot noise does?
 *
 * Input : raw 8-bit grayscale frames of a still, evenly lit scene.
 * Build : cc -O2 -Wall -Wextra -o noise_vs_light noise_vs_light.c -lm
 * Run   : ./noise_vs_light frames.raw [width height]
 *
 * Pixels are grouped by their average brightness over all frames. All groups share
 * the same exposure and gain, so auto-exposure does not distort the comparison.
 * Camera output is gamma encoded, which hides the shot noise trend, so values are
 * also converted to approximate linear light with the sRGB curve. The Mac's real
 * tone curve is unknown: treat the linear results as indicative only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>

#define BIN 4          /* brightness levels per group */
#define MIN_PIX 2000   /* ignore groups with fewer pixels */

static double to_linear(double v) {
    v /= 255.0;
    return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}
static double slope(double v) { return (to_linear(v + 0.5) - to_linear(v - 0.5)); }

int main(int argc, char **argv) {
    if (argc != 2 && argc != 4) { fprintf(stderr, "usage: %s frames.raw [width height]\n", argv[0]); return 1; }
    int W = argc == 4 ? atoi(argv[2]) : 640, H = argc == 4 ? atoi(argv[3]) : 480;
    if (W < 1 || H < 1) { fprintf(stderr, "bad size\n"); return 1; }
    size_t n = (size_t)W * (size_t)H;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    size_t T = size > 0 ? (size_t)size / n : 0;
    if (T < 12) { fprintf(stderr, "need at least 12 frames\n"); fclose(f); return 1; }
    uint8_t *d = malloc(T * n);
    double *mean = calloc(n, sizeof *mean), *fm = calloc(T, sizeof *fm);
    if (!d || !mean || !fm || fread(d, 1, T * n, f) != T * n) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(f);

    for (size_t t = 0; t < T; t++) {
        for (size_t i = 0; i < n; i++) { mean[i] += d[t * n + i]; fm[t] += d[t * n + i]; }
        fm[t] /= (double)n;
    }
    for (size_t i = 0; i < n; i++) mean[i] /= (double)T;

    /* frame-to-frame patterns: independent noise gives the same variance at every gap */
    printf("noise variance by gap between frames (should be equal if frames are independent)\n");
    int gaps[] = {1, 2, 3, 5, 10};
    for (int g = 0; g < 5; g++) {
        size_t k = (size_t)gaps[g], c = 0;
        double s = 0;
        for (size_t t = 0; t + k < T; t++) {
            double m = fm[t + k] - fm[t];
            for (size_t i = 0; i < n; i++) { double x = d[(t + k) * n + i] - (double)d[t * n + i] - m; s += x * x; }
            c += n;
        }
        printf("  gap %2d: %.3f\n", gaps[g], s / (double)c / 2.0);
    }

    /* noise against brightness, from adjacent frame differences */
    double var[256 / BIN + 1] = {0}, br[256 / BIN + 1] = {0};
    size_t cnt[256 / BIN + 1] = {0};
    for (size_t i = 0; i < n; i++) {
        double s = 0;
        for (size_t t = 0; t + 1 < T; t += 2) {
            double x = d[(t + 1) * n + i] - (double)d[t * n + i] - (fm[t + 1] - fm[t]);
            s += x * x;
        }
        int b = (int)(mean[i] / BIN);
        var[b] += s / (double)(T / 2) / 2.0;
        br[b] += mean[i];
        cnt[b]++;
    }
    printf("\nbrightness   pixels  variance  linear light  linear variance (x1e6)\n");
    double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
    int used = 0;
    for (int b = 0; b <= 255 / BIN; b++) {
        if (cnt[b] < MIN_PIX) continue;
        double m = br[b] / (double)cnt[b], v = var[b] / (double)cnt[b];
        double q = v - 1.0 / 12.0; /* remove rounding noise */
        double x = to_linear(m), y = q * slope(m) * slope(m) * 1e6, w = (double)cnt[b];
        printf("  %7.1f  %7zu  %8.3f  %12.4f  %12.3f\n", m, cnt[b], v, x, y);
        sw += w; sx += w * x; sy += w * y; sxx += w * x * x; sxy += w * x * y; syy += w * y * y;
        used++;
    }
    if (used < 3) { printf("too few brightness groups for a fit\n"); return 0; }
    double cxx = sxx - sx * sx / sw, cxy = sxy - sx * sy / sw, cyy = syy - sy * sy / sw;
    double a = cxy / cxx, c = (sy - a * sx) / sw;
    printf("\nstraight-line fit: linear variance = %.3f * light %+.3f, R^2 = %.3f\n", a, c, cyy > 0 ? cxy * cxy / (cxx * cyy) : 0.0);
    free(d); free(mean); free(fm);
    return 0;
}
