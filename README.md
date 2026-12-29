# camera-trng

An experimental true random number generator that uses the noise of a MacBook's built-in camera, written in C.

> **Do not use this for real cryptographic keys.** It is a learning project. The noise source is not fully characterised, and a quantum origin was **not** established. Use your operating system's random generator instead.

## How it works

1. Capture greyscale frames with ffmpeg, with white paper taped over the lens.
2. Subtract non-overlapping pairs of frames, which removes the fixed image.
3. Use every 8th pixel in each direction, and skip identical frame pairs and clipped pixels.
4. Keep the lowest 2 bits of each difference as one raw sample.
5. Estimate min-entropy, and credit only half of the estimate.
6. Run repetition count and adaptive proportion health tests, modelled on SP 800-90B. If either fails, no seeds are written.
7. Hash the samples with SHA3-256, using about 512 bits of credited entropy per 256-bit seed.

## Quick start

Needs macOS, a C compiler and ffmpeg (`brew install ffmpeg`). Allow camera access for your terminal.

```sh
cc -O2 -Wall -Wextra -o qrng_cam qrng_cam.c -lm
./qrng_cam --selftest

./capture_mac.sh 60 640 480 > frames.raw
./qrng_cam -w 640 -h 480 -k 2 -f frames.raw -r samples.bin > seeds.txt
```

Tape plain white paper flat over the lens, use steady light and keep the laptop still. The reported correlation should be between -0.1 and 0.1. **A health test pass is not enough on its own:** a capture with moving paper passed with a correlation of 0.96.

| Option | Meaning | Default |
|---|---|---|
| `-w`, `-h` | frame width and height | 640, 480 |
| `-k` | low bits kept per sample (1 to 8) | 2 |
| `-s` | spacing between used pixels | 8 |
| `-f` | input file | stdin |
| `-r` | write raw samples to a file | off |
| `-e` | credited entropy per sample, in bits | half of the estimate |

## Results

Three captures on one MacBook, with the paper in place:

| | Capture 1 | Capture 2 | Big capture |
|---|---|---|---|
| Raw samples | 144,000 | 144,000 | 1,200,000 |
| Correlation, samples 8 px apart | 0.0092 | 0.0101 | 0.0082 |
| NIST non-IID min-entropy, bits per 2-bit sample | 1.199 | 1.211 | **1.233** |
| Credited by this program | 0.790 | 0.786 | 0.786 |
| Health tests | passed | passed | passed |
| 256-bit seeds | 221 | 220 | 1,840 |

The min-entropy figures come from the raw samples, before hashing, using NIST's [SP800-90B_EntropyAssessment](https://github.com/usnistgov/SP800-90B_EntropyAssessment) tool. Captures 1 and 2 are below the 1,000,000 samples NIST asks for. Logs are in [nist_results](nist_results/); the `both` logs join captures 1 and 2, and `s4` and `s8` are the pixel spacing.

## Limits

- **Not shown to be quantum.** Light (shot) noise should rise in a straight line with light level. `noise_vs_light` tests this, and the result was inconclusive: R² was 0.84, 0.13 and 0.90 for the three captures.
- **No raw sensor data.** macOS reported no RAW formats for this camera, so all frames have already been processed.
- **Frames are not independent.** Noise variance grows with the gap between frames (1.70 at a gap of 1, 5.55 at a gap of 10, in the big capture). The NIST IID tests passed, but they mostly compare samples much closer together than this.
- **Not a full SP 800-90B validation.** The restart tests were not run.

A stronger test would use raw sensor data with fixed exposure and gain, taken in darkness and at several light levels.

## Shot noise check

```sh
cc -O2 -Wall -Wextra -o noise_vs_light noise_vs_light.c -lm
./noise_vs_light frames.raw
```

## License

[MIT](LICENSE)
