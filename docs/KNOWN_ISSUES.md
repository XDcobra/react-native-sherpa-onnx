# Known issues (react-native-sherpa-onnx)

Short, SDK-facing notes so we do not lose track and others can find them quickly. For deep dives, follow the linked docs.

---

## Zipvoice: lexicon optional at init (2.0.1 no longer aborts)

**Was:** older sherpa-onnx Zipvoice built a **`MatchaTtsLexicon`** and called **`SHERPA_ONNX_EXIT(-1)`** when the lexicon path was empty — init aborted the process.

**Now (sherpa-onnx 2.0.1):** lexicon is loaded only when the path is non-empty. Init succeeds without it. Raw text without a lexicon (and without `synthesize({ tokens })`) yields empty audio → `TTS_GENERATE_FAILED`. `espeak-ng-data` in Zipvoice packs is ignored.

The **full** GitHub tarball **`sherpa-onnx-zipvoice-zh-en-emilia.tar.bz2`** (`tts-models`) often **does not** ship `lexicon.txt` (only ONNX, `tokens.txt`, `pinyin.raw`, leftover `espeak-ng-data`, etc.).

**Where to get a zh-en Zipvoice lexicon**

1. **Generate it (canonical upstream method)** — In [k2-fsa/sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx), from the repo root:
   - `pip install pypinyin`
   - `python3 scripts/zipvoice/zh-en/generate_lexicon.py`  
   Copy the written **`lexicon.txt`** next to `tokens.txt`, or pass it as `customConfig.lexicon`.

2. **Copy from a distill bundle** — **`sherpa-onnx-zipvoice-distill-int8-zh-en-emilia.tar.bz2`** / **`…-fp32-…`** on the **`tts-models`** release include `lexicon.txt`. Prefer this only if `tokens.txt` matches.

3. **Not the same thing:** `https://github.com/k2-fsa/sherpa-onnx/releases/download/hr-files/lexicon.txt` is for nodejs HR-TTS examples, not documented as the Emilia Zipvoice lexicon.

**SDK:** Zipvoice `lexicon` is optional at detect/validate/init. Put `lexicon.txt` / `lexicon-*.txt` in the model folder, pass the init option `lexicon`, or set `customConfig.lexicon`. For pre-tokenized ZipVoice input, use `synthesize({ tokens })`.

---

## KWS: invalid `keywordsPath` / OOV tokens at spotter construction (upstream `_Exit`)

**Symptom:** App dies with `EXIT_SELF` / Zygote `exited cleanly (255)` and **empty** `adb logcat -b crash`. Logcat often shows `Encode keywords failed.` / `Cannot find ID for token …` immediately before death. No Java/Kotlin exception.

**Cause:** Upstream `KeywordSpotter` `InitKeywords` (from `keywordsFile`) calls **`SHERPA_ONNX_EXIT(-1)`** → `_Exit(-1)` when any keyword token is missing from pack `tokens.txt`. Common trigger: re-init with a **different language pack** while still pointing init at English ARPAbet (or other OOV) keywords from a previous session.

**SDK mitigation:** `createKws` always constructs the spotter with the **pack** `keywords.txt`. Optional `keywordsPath` (and `spot({ keywords })`) are applied via **`createStream`**, which returns null on encode failure — surfaced as a Promise rejection instead of killing the process.

**App guidance:** Prefer `spot({ keywords })` for open-vocab overrides. Keep keyword tokens in the pack’s inventory (use `text2token` against that pack’s `tokens.txt`). See [Streaming KWS](kws-streaming.md).

---

## Pocket TTS (voice cloning): encoder crop and unstable end of speech

**Not a platform difference.** With the same `seed` extra, Android and iOS produce sample-identical output. Differences between runs come from the default random seed (`seed` -1 draws new noise every run). Pass `extra: { seed: 42 }` (any fixed integer) for reproducible results.

**Cause 1: the reference is cropped to about 1 s.** The `encoder.onnx` in the published Pocket bundles (`sherpa-onnx-pocket-tts-2026-01-26` and its int8 variant) only uses the first ~1.04 s of the reference audio (a bug in the traced model export). Anything after that does not influence the cloned voice, so cloning quality depends on the first second, and the voice can change between the sentences of one text.

- References that start with silence clone poorly. **Workaround:** trim leading silence so speech starts immediately.
- A fixed encoder is pending upstream (re-export requested). It needs no SDK change.

**Cause 2: gaps in the upstream stop logic.** sherpa-onnx misses an end of speech detected at the first step and always allows 500 frames (40 s) per sentence. A sentence whose end is never detected therefore produces up to 40 s of audio, mostly noise. This is rare and more likely with the cropped encoder. Short inputs such as "Yes." usually end after about half a second and sound complete. Upstream fix pending.

**Workaround:** set the `max_frames` extra to cap the length of a chunk (12.5 frames per second of speech).

**Upstream change:** sherpa-onnx v2.0.4 (k2-fsa/sherpa-onnx#4292) capitalizes each Pocket chunk and ends it with a period, which fixes garbled or repeated last words.

**Scope:** Both causes are in the sherpa-onnx model bundles and C++ inference, not in the React Native bridge or the platform.

**Full analysis:** [Pocket TTS - root-cause notes](internal/tts/github-issue-pocket-tts-eos-frame-zero.md)

**Upstream:** [k2-fsa/sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx)

---

## QNN packs: limits of the speech recognizers' QNN path

- **Only a Snapdragon of the pack's SoC runs a pack.** The pre-check refuses everything else before anything is created; see [Running a QNN pack](execution-providers.md#running-a-qnn-pack). A device without a Qualcomm SoC of the SDK's table loads no QNN library at all (`model_mismatch`). On an eligible device the pre-check loads `libQnnSystem.so` to read the binaries' SoC, and loads `libQnnHtp.so` only when that SoC is the device's; a missing library there is `runtime_missing`.
- **A binary that does not state its SoC is refused.** Binary info versions 1 and 2 carry no SoC id, so the SDK cannot verify the pack and answers `model_mismatch` ("cannot verify the SoC").
- **A QNN version mismatch is mostly seen at create.** When `libQnnSystem.so` cannot read a binary at all (`info_failed`, `unreadable_file`) the pre-check refuses it with `model_mismatch`; a pack it reads but your runtime cannot load passes the pre-check and ends `failed` / `create_failed` (the process stays alive).
- **Whisper and Moonshine packs are told apart by their files.** Both are `encoder.bin` + `decoder.bin` with the same graph names; the upstream export workflows write an `info.txt` with `num_seconds` for Moonshine and none for Whisper, and auto-detection follows that. A two-graph pack with any other `info.txt` is not assigned a family: pass `modelType` or use a custom init with the `qnn*` keys.
- **Not every sherpa-onnx error is caught.** The SDK's sherpa-onnx build throws instead of exiting on its fatal errors (`SHERPA_ONNX_EXIT`) and keeps QNN backend or device creation failures and failed frees as results; `SHERPA_ONNX_CHECK` / `LOG(FATAL)` sites inside the QNN runtime still abort.
- **No QNN keyword spotting, no QNN in the other engines.** sherpa-onnx has no QNN keyword spotter; `qnn` there is `not_compiled`.
- **Paraformer packs need all three binaries.** sherpa-onnx v2.0.4 takes a QNN paraformer only as `encoder.bin`, `predictor.bin` and `decoder.bin`; a single `model.bin` paraformer is refused by the validation.

**Upstream:** the SDK builds sherpa-onnx with local patches for the QNN configuration of the C/C++ API and for these failure paths ([patches](../third_party/sherpa-onnx-prebuilt/patches/README.md)).

---
