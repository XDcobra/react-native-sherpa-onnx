# Hotwords (Contextual Biasing)

## Introduction

Boost recognition of specific words and phrases during transducer-based speech recognition.

**Import path:** `react-native-sherpa-onnx/stt`

---

## Table of contents

- [Overview](#overview)
- [Quick Start](#quick-start)
- [API Reference](#api-reference)
  - [sttSupportsHotwords()](#sttsupportshotwordsmodeltype)
  - [Init Options](#init-options)
  - [Runtime Update](#runtime-update)
  - [Validation](#validation)
- [Hotwords File Format](#hotwords-file-format)
- [Modeling Unit & BPE Vocab](#modeling-unit--bpe-vocab)
- [Detailed Examples](#detailed-examples)
- [Troubleshooting & Tuning](#troubleshooting--tuning)
- [See Also](#see-also)

---

## Overview

| Feature | Status | Notes |
| --- | --- | --- |
| Supported models | ✅ | `transducer` and `nemo_transducer` only |
| Type check | ✅ | `sttSupportsHotwords(modelType)` |
| Init-time config | ✅ | `hotwordsFile`, `hotwordsScore`, `modelingUnit`, `bpeVocab` |
| Runtime update | ✅ | `stt.setConfig({ hotwordsFile, hotwordsScore })` |
| File validation | ✅ | Native: null-byte check, readability, existence |
| Auto beam switch | ✅ | Decoding auto-switches to `modified_beam_search` when hotwords are set |

Hotwords boost the probability of specified phrases during decoding. This is useful for domain-specific terms, proper nouns, product names, or any words the model would otherwise miss.

**Only transducer and nemo_transducer models support hotwords.** Other model types (whisper, paraformer, sense_voice, etc.) ignore hotwords silently or return an error.

---

## Quick start

```typescript
import { createStt, sttSupportsHotwords } from 'react-native-sherpa-onnx/stt';

const stt = await createStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/sherpa-onnx-streaming-zipformer-en' },
  modelType: 'transducer',
  hotwordsFile: { kind: 'fs', path: '/path/to/hotwords.txt' },
  hotwordsScore: 2.0,
});

// Update hotwords at runtime
await stt.setConfig({
  hotwordsFile: { kind: 'fs', path: '/path/to/updated-hotwords.txt' },
  hotwordsScore: 1.5,
});
```

**hotwords.txt:**
```
sherpa onnx :3.0
react native :2.5
zipformer
```

---

## API reference

### `sttSupportsHotwords(modelType)`

```ts
function sttSupportsHotwords(modelType: SttModelType | string): boolean;
```

Returns `true` only for `'transducer'` and `'nemo_transducer'`. Use to show/hide hotword options in the UI.

```typescript
import { sttSupportsHotwords, STT_HOTWORDS_MODEL_TYPES } from 'react-native-sherpa-onnx/stt';

if (sttSupportsHotwords('transducer')) {
  // show hotword settings
}

// Or use the constant array:
// STT_HOTWORDS_MODEL_TYPES = ['transducer', 'nemo_transducer']
```

---

### Init Options

Pass these in `createStt()` (or `createStreamingStt()`):

| Option | Type | Default | Description |
| --- | --- | --- | --- |
| `hotwordsFile` | `FileSource` (`createStt`, `createStreamingStt`, `setConfig`) | — | Hotwords text file |
| `hotwordsScore` | `number` | `1.5` | Global boost score (higher = stronger bias) |
| `modelingUnit` | `'cjkchar' \| 'bpe' \| 'cjkchar+bpe'` | from the model when hotwords are set (see below) | How hotword phrases are split into model tokens; see [Modeling Unit & BPE Vocab](#modeling-unit--bpe-vocab) |
| `bpeVocab` | `FileSource` | — | BPE vocab file; needed when `modelingUnit` includes `'bpe'` unless the model directory has a `bpe.vocab` |

For streaming STT, hotwords only take effect with `decodingMethod: 'modified_beam_search'`.

---

### Runtime Update

Update hotwords without recreating the engine:

```typescript
await stt.setConfig({
  hotwordsFile: { kind: 'fs', path: '/new/path/hotwords.txt' },
  hotwordsScore: 2.0,
});
```

Both `hotwordsFile` and `hotwordsScore` can be set independently via `setConfig()`. `hotwordsFile`, `ruleFsts` and `ruleFars` take a `FileSource` there too; a plain string path rejects with `STT_INVALID_ARGUMENT` naming the option.

---

### Validation

The native layer validates the hotwords file on init and `setConfig()`. The two `STT_HOTWORDS_*` names are **message prefixes**, not error codes: they start the message of the rejection, which carries the module's existing code (`STT_INVALID_ARGUMENT` when the engine is created, before anything is released or loaded, so a running engine of the instance stays as it was; `STT_CONFIG_FAILED` for `setConfig()`).

| Message prefix | Meaning |
| --- | --- |
| `STT_HOTWORDS_UNSUPPORTED` | Model type doesn't support hotwords |
| `STT_HOTWORDS_FILE_INVALID` | The file failed one of the checks below |

Checks (native side, in this order; the first failure is reported):
1. The model type supports hotwords (`transducer` or `nemo_transducer`), else `STT_HOTWORDS_UNSUPPORTED`
2. File exists
3. File is a regular file (not a directory)
4. File is readable
5. File contains no null bytes (must be valid text)
6. A line with `<TAB><number>` (token, score) is a sentencepiece `.vocab` file, not a hotwords file
7. A trailing ` :score` must be a number
8. The hotword part of a line is not empty
9. The hotword part contains at least one letter: an ASCII letter or any non-ASCII character (so `深度学习` or `Müller` is valid, `12345` is not)
10. The file has at least one valid line

## Types and constants

```ts
import {
  sttSupportsHotwords, // support check by STT model type
  STT_HOTWORDS_MODEL_TYPES, // model types that support hotwords
} from 'react-native-sherpa-onnx/stt';

import type {
  SttModelType, // supported STT model type union
  SttInitializeOptions, // STT init options containing hotwords fields
  SttRuntimeConfig, // runtime setConfig shape containing hotwords fields
} from 'react-native-sherpa-onnx/stt';
```

## Error codes

Import `SttErrorCode` as a type from `react-native-sherpa-onnx/stt` for STT error codes.

The native STT layer validates hotword configuration during initialization and runtime updates. The two `STT_HOTWORDS_*` names are message prefixes inside `STT_INVALID_ARGUMENT` (create) or `STT_CONFIG_FAILED` (`setConfig()`), not codes of their own; the two below are likewise prefixes of an `STT_INVALID_ARGUMENT` message.

| Message prefix | Meaning |
| --- | --- |
| `STT_HOTWORDS_UNSUPPORTED` | Model type does not support hotwords (`transducer`/`nemo_transducer` only) |
| `STT_HOTWORDS_FILE_INVALID` | Hotwords file failed a check (see [Validation](#validation)): missing, unreadable, not a regular file, null bytes, malformed line, no letter, or no valid line |
| `STT_BPE_VOCAB_REQUIRED` | `modelingUnit` is `'bpe'` / `'cjkchar+bpe'` but no BPE vocab was given or found |
| `STT_MODELING_UNIT_INVALID` | `modelingUnit` is not `'cjkchar'`, `'bpe'` or `'cjkchar+bpe'` |

---

## Hotwords File Format

Plain text, one phrase per line. Optional score suffix after `:`.

```
# Lines starting with # are NOT comments — include only phrases!

sherpa onnx :3.0
react native :2.5
zipformer
custom term :4.0
```

| Syntax | Description |
| --- | --- |
| `phrase` | Boosted with the global `hotwordsScore` |
| `phrase :score` | Boosted with the per-phrase `score` (overrides global) |

- Lines are trimmed; empty lines are ignored
- Multi-word phrases are supported (space-separated)
- Scores are float values; higher = stronger bias
- There is no comment syntax — every non-empty line is treated as a hotword entry

---

## Modeling Unit & BPE Vocab

For some transducer models, you may need to specify how hotwords are tokenized:

| `modelingUnit` | Use Case | `bpeVocab` Required? |
| --- | --- | --- |
| `'cjkchar'` | Chinese/CJK models | No |
| `'bpe'` | BPE-tokenized models (most English models) | Yes — `bpe.vocab` |
| `'cjkchar+bpe'` | Mixed CJK + BPE models | Yes — `bpe.vocab` |
| (omitted) | sherpa-onnx default (`'cjkchar'`) | No |

When hotwords are set and `modelingUnit` is omitted, the unit follows the model: `'bpe'` when it has a BPE vocab (given or a `bpe.vocab` in the model directory), `'cjkchar+bpe'` when its tokens also contain Chinese characters, and sherpa-onnx's default `'cjkchar'` without a BPE vocab. Set `modelingUnit` only to override that.

The BPE vocabulary is usually shipped with the model as `bpe.vocab`. It is taken from, in this order:

1. the `bpeVocab` option,
2. `customConfig.bpeVocab` (custom init; transducer / nemo_transducer),
3. a `bpe.vocab` file in the model directory (auto init).

When `modelingUnit` is `'bpe'` or `'cjkchar+bpe'` and none of these is available, init rejects with `STT_INVALID_ARGUMENT` (message prefix `STT_BPE_VOCAB_REQUIRED`). An unknown `modelingUnit` rejects the same way (prefix `STT_MODELING_UNIT_INVALID`). Both options work the same for `createStt` and `createStreamingStt`.

```typescript
const stt = await createStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/zipformer-bilingual' },
  modelType: 'transducer',
  hotwordsFile: { kind: 'fs', path: '/path/to/hotwords.txt' },
  modelingUnit: 'cjkchar+bpe',
  bpeVocab: { kind: 'fs', path: '/path/to/bpe.vocab' }, // optional when the model dir has bpe.vocab
});

const streaming = await createStreamingStt({
  modelSource: { kind: 'fs', path: '/path/to/streaming-zipformer-en' },
  modelType: 'transducer',
  decodingMethod: 'modified_beam_search',
  hotwordsFile: { kind: 'fs', path: '/path/to/hotwords.txt' },
  modelingUnit: 'bpe', // bpe.vocab is picked up from the model directory
});
```

---

## Detailed Examples

### Check support before showing UI

```typescript
import { detectSttModel } from 'react-native-sherpa-onnx/stt';
import { sttSupportsHotwords } from 'react-native-sherpa-onnx/stt';

const detection = await detectSttModel({ kind: 'fs', path: '/absolute/path/to/model' });
if (detection.success && detection.modelType) {
  const showHotwords = sttSupportsHotwords(detection.modelType);
  // showHotwords: true for transducer/nemo_transducer, false for others
}
```

### Streaming STT with hotwords

```typescript
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const recognizer = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/streaming-zipformer-en' },
  modelType: 'transducer',
  hotwordsFile: { kind: 'fs', path: '/path/to/hotwords.txt' },
  hotwordsScore: 2.0,
});

const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[segment]', seg?.text);
  },
});

const pipeline = await recognizer.transcribe(audioIn, textOut, { chunkSize: 3200 });

await startMicToLiveAudioBuffer(audioIn);
// ... recording session ...
await stopMicToLiveAudioBuffer();

await pipeline.flush();

const count = await getLiveTextBufferSegmentCount(textOut);
const segments =
  count > 0
    ? await getLiveTextBufferSegments(textOut, 0, count, { includeTokens: true })
    : [];

console.log(segments.map((s) => s.text).join(' '));

await pipeline.stop();
await recognizer.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

### Dynamic hotwords (per-session)

```typescript
import RNFS from 'react-native-fs';

// Write hotwords for this session
const hotwordsPath = `${RNFS.CachesDirectoryPath}/session-hotwords.txt`;
await RNFS.writeFile(hotwordsPath, 'customer name :3.0\nproduct code :2.5\n');

await stt.setConfig({ hotwordsFile: { kind: 'fs', path: hotwordsPath }, hotwordsScore: 2.0 });

// After session, update for next context
await RNFS.writeFile(hotwordsPath, 'different context :3.0\n');
await stt.setConfig({ hotwordsFile: { kind: 'fs', path: hotwordsPath } });
```

---

## Troubleshooting & Tuning

| Issue | Solution |
| --- | --- |
| `STT_HOTWORDS_UNSUPPORTED` | Model type is not transducer/nemo_transducer — hotwords only work with these |
| `STT_HOTWORDS_FILE_INVALID` | Check file path, readability, and the line format (see [Validation](#validation)); the message after the prefix names the failed check |
| Hotwords not boosting | Increase `hotwordsScore`; verify file format (one phrase per line) |
| Over-boosting (hallucinations) | Lower `hotwordsScore`; a value of 1.0–2.0 is usually sufficient |
| CJK hotwords not working | Set `modelingUnit: 'cjkchar'` or `'cjkchar+bpe'` |
| BPE hotwords fail | Ensure `bpeVocab` path points to a valid `bpe.vocab` file |

**Auto beam search switch:** When `hotwordsFile` is set, the decoder automatically switches to `modified_beam_search` if it wasn't already. This is required for hotwords to take effect.

**Tuning tips:**

- Start with `hotwordsScore: 1.5` and adjust based on results
- Per-phrase scores (`:3.0` suffix) let you prioritize critical terms
- Too many hotwords (thousands) may slow decoding — keep the list focused
- Test with representative audio to find the right balance between boosting and false positives

---

## See also

- [STT](stt-offline.md) — Offline speech recognition API
- [Streaming STT](stt-streaming.md) — Real-time recognition with hotwords
- [Model Setup](model-setup.md) — Model discovery and paths

## Use case examples

<details>
<summary>Enable hotwords only when detected model supports them</summary>

```ts
const detection = await detectSttModel({ kind: 'fs', path: modelDir });

const supportsHotwords =
  detection.success && detection.modelType != null
    ? sttSupportsHotwords(detection.modelType)
    : false;

const stt = await createStt({
  modelSource: { kind: 'fs', path: modelDir },
  modelType: 'auto',
  ...(supportsHotwords
    ? { hotwordsFile: { kind: 'fs', path: '/path/to/hotwords.txt' }, hotwordsScore: 1.8 }
    : {}),
});
```

</details>

<details>
<summary>Rotate session hotwords without recreating the STT engine</summary>

```ts
await stt.setConfig({
  hotwordsFile: { kind: 'fs', path: '/tmp/session-hotwords.txt' },
  hotwordsScore: 2.0,
});

await stt.setConfig({
  hotwordsFile: { kind: 'fs', path: '/tmp/session-hotwords-updated.txt' },
});
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.

