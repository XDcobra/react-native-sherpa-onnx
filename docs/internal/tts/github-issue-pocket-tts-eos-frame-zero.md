# Pocket TTS (voice cloning): root-cause notes

Root cause of the unstable Pocket voice-cloning results (very short or very long chunks, poor clone quality, run-to-run differences). Model: `sherpa-onnx-pocket-tts-2026-01-26` (fp32 and int8 ship the same `encoder.onnx`); upstream sherpa-onnx v2.0.4.

**SDK-facing summary:** [KNOWN_ISSUES.md](../../KNOWN_ISSUES.md).

## History

An earlier hypothesis blamed cross-platform numerics (differing resampled reference buffers, different LM trajectories on iOS and Android) and led to a policy of treating Pocket cloning on iOS as higher risk. That hypothesis is disproved: the observed differences came from unseeded sampling (`seed` -1 draws new noise per run). The notes below replace it.

## Findings

### 1. The encoder crops every reference to about 1 s

The published `encoder.onnx` only uses the first 24 960 samples (1.04 s at 24 kHz) of any reference.

- Cause: the export switched from `dynamo=True` to TorchScript tracing. The padding helper uses Python `math.ceil` on the traced 1 s dummy input, so `Sub(const 24960, len) -> Pad` was frozen into the graph. For longer inputs the pad is negative and acts as a crop.
- The export self-test used a 1 s input, so it passed.
- Evidence: with the real v2.0.4 library, a reference of the first 1.04 s plus zeros, plus noise, cut to 10 s, or the full 21.8 s produce byte-identical output. The encoder output has the same length for 0.5 to 10 s inputs.
- A patched encoder (3 graph nodes changed) behaves identically for inputs up to 1.04 s and yields one latent frame per 1920 samples for longer ones; it matches the reference implementation's encoder to 1e-6 relative.
- Impact: cloning quality depends on the first second; references that start with silence clone poorly. Users should trim leading silence.

### 2. Upstream end-of-speech logic deviates from the reference implementations

In `GenerateSingleSentence` (`offline-tts-pocket-impl.h`):

- The EOS guard is `eos_step > 0` (reference: `is not None`). EOS at step 0 never stops the loop and runs to `max_frames` (500 frames, about 40 s).
- No "ignore EOS in the first 6 frames" rule (reference PR #319).
- Fixed `max_frames = 500` instead of a length derived from the token count.
- No padding for chunks shorter than 5 words; `frames_after_eos` default 3 instead of the reference's value (5 for up to 4 words).
- Default temperature 0.7 versus 0.3 in the reference.

The EOS rule itself (`logit > -4`) and the noise model match the references. Effect: rare runaway chunks (about 1 in 180 on the host; for one seed 297 frames, mostly noise by ear) and, for EOS at step 0, up to 40 s per chunk. Very short inputs ("Yes.") stop after 5 to 8 frames in most seeds, which sounds complete by ear.

Listening check of the reference-style options on "Yes." (several seeds): padding with 8 spaces gave leading noise or a repeated word, and ignoring EOS in the first 6 frames pushed one output into growing noise with the published encoder. The prepared upstream fix therefore keeps both off by default (opt-in extras). Temperature 0.3 did not make short inputs more consistent.

```cpp
// before
if (eos_step > 0 && (step >= eos_step + frames_after_eos)) break;
// after
if (eos_step >= 0 && (step >= eos_step + frames_after_eos)) break;
```

`eos_step` is `-1` until the first step where `p_logit[0] > -4`; only `-1` means "not yet observed".

### 3. No platform difference

- With a fixed `seed`, output is deterministic across 1, 2 and 4 threads.
- Numerical perturbations (1-ulp noise, dither, a different resampler, a 1-sample shift) change chunk length by a few frames at most (1 frame = 80 ms); the EOS logit does not hover near the threshold.
- On a physical Android phone and an iPhone with the same model files, reference and seed: 21 of 21 seeded cases are sample-identical, with the original and with the patched encoder, and also with temperature 0.3. The Android results also match the host C API.
- The seed that triggers a runaway chunk reproduces it on both phones and the host; the patched encoder removes it.
- Unseeded runs vary within one device by about the same amount as the earlier cross-platform comparison showed.

### Effect of the changes (host, 3-chunk text)

| Configuration | Longest-chunk spread | Runaways |
|---|---|---|
| v2.0.4 default | wide, one 297-frame outlier | 1 in 180 |
| temperature 0.3 | narrower | 0 in 120 |
| patched encoder | narrower still | 0 in 120 |
| patched encoder, temperature 0.3 | narrowest | 0 in 120 |

## Guidance for SDK users

- Pass `extra.seed` for reproducible output.
- Trim leading silence from the reference.
- Cap chunk length with the `max_frames` extra.

## Upstream status

- Encoder: a traceable export (or a dynamo export) with a self-test at 3 s and 10 s that asserts one latent frame per 1920 samples, then republishing both bundles. Re-export requested; fix prepared, not yet submitted.
- C++ stop logic: `eos_step >= 0`, a default `max_frames` from the token count limited to the free KV cache positions, `frames_after_eos` by word count; minimum frames before EOS and short-input padding as opt-in extras. Fix prepared, not yet submitted.
- SDK: no resampler or bridge change is needed. Possible follow-ups once the encoder is fixed: detect broken encoder bundles, and revisit the README wording on iOS cloning.
