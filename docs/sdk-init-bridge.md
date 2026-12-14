# SDK init: public API vs TurboModule bridge

The React Native package uses two layers for engine initialization:

| Layer | Examples | Shape |
|-------|----------|--------|
| **Public** | `createTts`, `createStt`, `createStreamingStt`, `createStreamingVad`, `createEnhancement`, `createStreamingEnhancement`, `createPunctuation`, `createStreamingPunctuation` | Typed init unions per feature |
| **Bridge** | `initializeTts`, `initializeStt`, `initializeStreamingStt`, `initializeVad`, `initializeEnhancement`, `initializeStreamingEnhancement`, `initializePunctuation`, `initializeStreamingPunctuation` | Flat `ReadableMap` / `NSDictionary` per instance — **not** the primary app API |

## Why two layers?

- **TypeScript** — public unions and JSDoc stay ergonomic for app developers.
- **TurboModule / iOS** — many positional arguments can crash React Native marshalling; a single options object is safe and extensible.
- **Mapping** — dedicated builders flatten nested public fields before calling native code.

## TurboModule init methods (breaking clean cut)

| Bridge method | Public entry | Options type | Builder |
|---------------|--------------|--------------|---------|
| `initializeTts(instanceId, options)` | `createTts` | `TtsInitBridgeOptions` | `buildTtsInitBridgeOptions` in `src/tts/ttsNativeBridge.ts` |
| `initializeStt(instanceId, options)` | `createStt` | `SttInitBridgeOptions` | `buildSttInitBridgeOptions` in `src/stt/sttNativeBridge.ts` |
| `initializeStreamingStt(instanceId, options)` | `createStreamingStt` | `StreamingSttInitBridgeOptions` | `buildStreamingSttInitBridgeOptions` in `src/stt/sttNativeBridge.ts` |
| `initializeVad(instanceId, options)` | `createStreamingVad` | `VadInitBridgeOptions` | `buildVadInitBridgeOptions` in `src/vad/vadNativeBridge.ts` |
| `initializeEnhancement(instanceId, options)` | `createEnhancement` | `EnhancementInitBridgeOptions` | `buildEnhancementInitBridgeOptions` in `src/enhancement/enhancementNativeBridge.ts` |
| `initializeStreamingEnhancement(instanceId, options)` | `createStreamingEnhancement` | `EnhancementInitBridgeOptions` | `buildEnhancementInitBridgeOptions` in `src/enhancement/enhancementNativeBridge.ts` |
| `initializePunctuation(instanceId, options)` | `createPunctuation` | `PunctuationInitBridgeOptions` | `buildPunctuationInitBridgeOptions` in `src/punctuation/punctuationNativeBridge.ts` |
| `initializeStreamingPunctuation(instanceId, options)` | `createStreamingPunctuation` | `PunctuationInitBridgeOptions` | `buildStreamingPunctuationInitBridgeOptions` in `src/punctuation/punctuationNativeBridge.ts` |

Bridge option types are defined in `src/NativeSherpaOnnx.ts` (required for React Native codegen) and re-exported from `src/nativeBridge/initBridgeTypes.ts` for builders.

There is **no** positional overload and **no** `*WithOptions` suffix on the TurboModule names.

## Mapping examples

**STT — nested model options:**

```ts
// Public
createStt({
  modelType: 'whisper',
  modelOptions: { whisper: { language: 'en', task: 'transcribe' } },
});

// Bridge map (internal) — modelOptions passed as nested map
{ modelDir, modelType: 'whisper', modelOptions: { whisper: { language: 'en', task: 'transcribe' } } }
```

**Streaming STT — endpoint rules flattened:**

```ts
// Public
createStreamingStt({
  endpointConfig: { rule1: { minTrailingSilenceMs: 2400, ... } },
});

// Bridge map (internal)
{ modelDir, modelType, rule1MinTrailingSilenceMs: 2400, ... }  // only the keys the caller set; native applies the defaults (rule1 2.4 s, rule2 1.4 s + speech, rule3 20 s)
```

**TTS — custom init:**

```ts
// Public
createTts({
  initMode: 'custom',
  modelType: 'vits',
  customConfig: {
    ttsModel: { kind: 'fs', path: '/models/en.onnx' },
    tokens: { kind: 'fs', path: '/models/tokens.txt' },
  },
});

// Bridge map (internal)
{ initMode: 'custom', modelType: 'vits', modelPaths: { ttsModel: '...', tokens: '...' } }
```

**VAD — custom init:**

```ts
// Public
createStreamingVad({
  initMode: 'custom',
  modelType: 'silero_vad',
  customConfig: {
    model: { kind: 'fs', path: '/models/silero_vad.onnx' },
  },
});

// Bridge map (internal) — buildVadInitBridgeOptions
{ initMode: 'custom', modelType: 'silero_vad', modelPaths: { model: '...' } }
```

**Enhancement — custom init (offline and streaming share one builder):**

```ts
// Public
createEnhancement({
  initMode: 'custom',
  modelType: 'gtcrn',
  customConfig: {
    model: { kind: 'fs', path: '/models/gtcrn.onnx' },
  },
});

// Bridge map (internal) — buildEnhancementInitBridgeOptions
{ initMode: 'custom', modelType: 'gtcrn', modelPaths: { model: '...' } }
```

`createStreamingEnhancement` uses the same public union and `initializeStreamingEnhancement` with the same bridge shape.

Bridge fields for TTS init:

| Public | Bridge key | Notes |
|--------|------------|--------|
| `initMode: 'custom'` | `initMode`, `modelPaths`, `modelType` | No `modelDir` |
| `initMode: 'auto'` (default) | `initMode`, `modelDir`, `modelType` | No `modelPaths` |
| `lexiconLanguageId` | `lexiconLanguageId` | Auto mode only |
| `lexicon` | `lexicon` | Auto mode only; paths joined with `,` |

Bridge fields for VAD init:

| Public | Bridge key | Notes |
|--------|------------|--------|
| `initMode: 'custom'` | `initMode`, `modelPaths`, `modelType` | No `modelDir`; single key `model` |
| `initMode: 'auto'` (default) | `initMode`, `modelDir`, `modelType` | No `modelPaths` |
| `runtimeOptions.*` | `scoreThreshold`, `minSpeechDurationMs`, `minSilenceDurationMs`, `maxSpeechDurationMs`, `windowSize` | Flattened scalars, same names and units as the public options |
| `quantization`, `sampleRate`, `numThreads`, `provider`, `debug` | same names | Only the keys the caller set cross; native applies the defaults and range rules once for both platforms (see `docs/vad-streaming.md`) |

Bridge fields for Enhancement init:

| Public | Bridge key | Notes |
|--------|------------|--------|
| `initMode: 'custom'` | `initMode`, `modelPaths`, `modelType` | No `modelDir`; single key `model` |
| `initMode: 'auto'` (default) | `initMode`, `modelDir`, `modelType` | No `modelPaths` |
| `numThreads`, `provider`, `debug` | same names | Scalars on both modes |

**Options only:** `initializeEnhancement` and `initializeStreamingEnhancement` take `(instanceId, options: EnhancementInitBridgeOptions)`. App code should use `createEnhancement` / `createStreamingEnhancement`; direct TurboModule callers must pass an options map.

**Punctuation — custom init (offline and streaming use separate public unions, shared bridge shape):**

```ts
// Public — offline
createPunctuation({
  initMode: 'custom',
  modelType: 'ct_transformer',
  customConfig: {
    ct_transformer: { kind: 'fs', path: '/models/ct.onnx' },
  },
});

// Bridge map (internal) — buildPunctuationInitBridgeOptions
{ initMode: 'custom', modelType: 'ct_transformer', modelPaths: { ct_transformer: '...' } }

// Public — streaming
createStreamingPunctuation({
  initMode: 'custom',
  modelType: 'cnn_bilstm',
  customConfig: {
    cnn_bilstm: { kind: 'fs', path: '/models/cnn.onnx' },
    bpe_vocab: { kind: 'fs', path: '/models/bpe.vocab' },
  },
});

// Bridge map (internal) — buildStreamingPunctuationInitBridgeOptions
{ initMode: 'custom', modelType: 'cnn_bilstm', modelPaths: { cnn_bilstm: '...', bpe_vocab: '...' } }
```

Bridge fields for Punctuation init:

| Public | Bridge key | Notes |
|--------|------------|--------|
| `initMode: 'custom'` | `initMode`, `modelPaths`, `modelType` | No `modelDir`; offline: `ct_transformer`; streaming: `cnn_bilstm` + `bpe_vocab` |
| `initMode: 'auto'` (default) | `initMode`, `modelDir`, `modelType` | No `modelPaths` |
| `numThreads`, `provider`, `debug` | same names | Scalars on both modes |

**Options only:** `initializePunctuation` and `initializeStreamingPunctuation` take `(instanceId, options: PunctuationInitBridgeOptions)`.

## TTS language fields (bridge)

| Public | Bridge key | Notes |
|--------|------------|--------|
| `lexiconLanguageId` | `lexiconLanguageId` | Same name |
| `lexicon` | `lexicon` | Same name; resolved paths joined with `,` |
| `synthesize({ lang })` | `lang` on synthesis map | Runtime; effective for kokoro + supertonic |

## Codegen

After changing `src/NativeSherpaOnnx.ts`, run React Native codegen so Android `NativeSherpaOnnxSpec` and iOS `SherpaOnnxSpec` stubs stay in sync:

```bash
yarn react-native codegen
```
