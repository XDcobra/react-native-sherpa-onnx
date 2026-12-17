import { readFileSync, readdirSync } from 'fs';
import { join } from 'path';

function sources(dir: string, ext: string) {
  const root = join(__dirname, '../../android/src/main', dir);
  return readdirSync(root, { recursive: true })
    .map(String)
    .filter((file) => file.endsWith(ext))
    .map((file) => ({
      file,
      text: readFileSync(join(root, file), 'utf8').replace(
        /\/\/[^\n]*|\/\*[\s\S]*?\*\//g,
        ''
      ),
    }));
}

// Discover JNI users, including the small C++ adapters that wrap JniResult.
// The segmentation engine JNI has promise results as well as live events.
function resultCalls() {
  const names = new Set([
    'soValueMap',
    'soValueMapArray',
    'settle',
    'transcribeFromBuffer',
    'runOfflineFromBuffer',
    'pcmSliceDescriptor',
    'nativeBeginDiarization',
    'nativeCancelDiarization',
    'nativePrepareQnnRuntime',
    'nativeProbeQnnRuntime',
    'computeEmbeddingFromBuffer',
    'computeLang',
    'computeLangs',
    'runAcceptFlushPopSegmentation',
    'getCustomModelPathRequirementsNative',
  ]);
  for (const { file, text } of sources('cpp/jni', '.cpp')) {
    if (
      /^(segmentbuffer|textbuffer)\//.test(file) &&
      file !== 'segmentbuffer/sherpa-onnx-segengine-jni.cpp'
    )
      continue;
    for (const [, name, body] of text.matchAll(
      /Java_com_sherpaonnx_\w+_(native\w+)\(([\s\S]*?)\n}/g
    )) {
      if (
        /\b(JniResult|JniInitSuccess|SoValueToJObject|JniInitializeEngine|JniInitFailure|RecognitionResult|TagResult|InitializeEngine|BuildCustomPathRequirementsMap|StemsToJava|AudioResultToJava|RunResultMap)\b/.test(
          body!
        )
      ) {
        names.add(name!);
      }
    }
  }
  expect(names.has('nativeOnlineFlush')).toBe(true);
  expect(names.has('nativeAddPunctuationOnline')).toBe(true);
  expect(names.has('nativeGetResult')).toBe(true);
  expect(names.has('nativeProcessSeparationFromBuffer')).toBe(true);
  return new RegExp('\\b(' + [...names].join('|') + ')\\s*\\(', 'g');
}

// A catch for a neighbouring try (or an outer try behind an inner catch-all)
// cannot protect this call. Follow only the enclosing catch chains, inside out.
function blockEnd(text: string, start: number) {
  let depth = 1;
  for (let i = start; i < text.length; ++i) {
    if (text[i] === '{') depth++;
    if (text[i] === '}' && --depth === 0) return i + 1;
  }
  return -1;
}

function handles(text: string, at: number, code: string) {
  const missing = new Set(['NativeOutOfMemoryException', 'OutOfMemoryError']);
  for (const start of [...text.matchAll(/\btry\s*\{/g)].reverse()) {
    if (start.index! >= at) continue;
    let pos = blockEnd(text, start.index! + start[0].length);
    if (pos <= at) continue;
    const clause = /\s*catch\s*\(\w+:\s*(?:\w+\.)*(\w+)\)\s*\{/y;
    clause.lastIndex = pos;
    for (let m = clause.exec(text); m; m = clause.exec(text)) {
      const type = m[1]!;
      if (/^(Exception|Throwable|Error|RuntimeException)$/.test(type))
        return false;
      pos = blockEnd(text, clause.lastIndex);
      if (pos < 0) return false;
      if (text.slice(clause.lastIndex, pos).includes(code))
        missing.delete(type);
      if (!missing.size) return true;
      clause.lastIndex = pos;
    }
  }
  return false;
}

const codes: Record<string, string> = {
  alignment: 'AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY',
  audiotagging: 'AudioTaggingErrorCodes.OUT_OF_MEMORY',
  diarization: 'DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY',
  // These modules have no public OOM code. Preserve their documented failures.
  document: 'ERR_OPEN',
  pdf: 'ERR_INTERNAL',
  enhancement: 'EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY',
  kws: 'KwsErrorCodes.OUT_OF_MEMORY',
  ocr: 'OcrErrorCodes.OUT_OF_MEMORY',
  punctuation: 'PunctuationErrorCodes.OUT_OF_MEMORY',
  separation: 'SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY',
  slid: 'LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY',
  speakerembedding: 'SpeakerEmbeddingErrorCodes.OUT_OF_MEMORY',
  speakeridentification: 'SpeakerIdentificationErrorCodes.OUT_OF_MEMORY',
  stt: 'SttErrorCodes.STT_OUT_OF_MEMORY',
  tts: 'TtsErrorCodes.OUT_OF_MEMORY',
  vad: 'VadErrorCodes.OUT_OF_MEMORY',
};

const mediaResultCodes: Record<string, string> = {
  appendLiveImageFrameOnWorker: '"IMAGE_INTERNAL_ERROR"',
  attachSegmentationEngine: '"SEGMENT_INTERNAL_ERROR"',
  createEmptyLiveImageBuffer: '"IMAGE_INTERNAL_ERROR"',
  createEmptyLiveVideoBuffer: '"VIDEO_INTERNAL_ERROR"',
  createEmptyOfflineImageBuffer: '"IMAGE_INTERNAL_ERROR"',
  createOfflineAudioBufferFromVideo: '"VIDEO_INTERNAL_ERROR"',
  createOfflineImageBufferFromBase64: '"IMAGE_DECODE_FAILED"',
  createOfflineImageBufferFromFilesOnWorker: '"IMAGE_DECODE_FAILED"',
  createOfflineImageBufferFromVideo: '"VIDEO_INTERNAL_ERROR"',
  createOfflineVideoBufferFromFileOnWorker: '"VIDEO_INTERNAL_ERROR"',
  ensureOfflineImageBufferFrame: '"IMAGE_INTERNAL_ERROR"',
  exportOfflineImageBufferFrame: '"IMAGE_ENCODE_FAILED"',
  exportVideo: '"VIDEO_INTERNAL_ERROR"',
  finalizeLiveImageBufferOnWorker: '"IMAGE_INVALID_STATE"',
  finalizeLiveVideoBuffer: '"VIDEO_INTERNAL_ERROR"',
  getExportOutputSize: '"VIDEO_INTERNAL_ERROR"',
  getOfflineImageBufferFrameInfo: '"IMAGE_INTERNAL_ERROR"',
  getOfflineImageBufferInfo: '"IMAGE_INTERNAL_ERROR"',
  getSegmentationEngineInfo: '"SEGMENT_INTERNAL_ERROR"',
  getVideoBufferInfo: '"VIDEO_INTERNAL_ERROR"',
  ingestFileToLiveImageBufferOnWorker: '"IMAGE_INTERNAL_ERROR"',
  ingestFileToLiveVideoBufferOnWorker: '"VIDEO_INTERNAL_ERROR"',
  probeImageFileContainer: '"IMAGE_DECODE_FAILED"',
  probeVideoFileNative: '"VIDEO_INTERNAL_ERROR"',
  renderVideoFrame: '"VIDEO_INTERNAL_ERROR"',
  renderVideoThumbnails: '"VIDEO_INTERNAL_ERROR"',
  segmentOfflineBuffer: '"SEGMENT_INTERNAL_ERROR"',
  startLiveVideoAudioTap: '"VIDEO_INTERNAL_ERROR"',
};

// Non-promise adapters. Their callers own the rejection, either in a facade,
// a streaming runLoop or the shared processDrained. System TTS has no RN promise.
const adapters = new Set([
  'SherpaOnnxSttHelper.transcribeFromBuffer',
  'SherpaOnnxSttHelper.transcribeSamplesInternal',
  'SherpaOnnxSpeakerEmbeddingHelper.computeEmbeddingFromBuffer',
  'SherpaOnnxSpeakerEmbeddingHelper.computeEmbeddingFromSamples',
  'SherpaOnnxLanguageIdHelper.computeLang',
  'SherpaOnnxLanguageIdHelper.computeLangs',
  'SherpaOnnxLanguageIdHelper.computeForLive',
  'SherpaOnnxAudioTaggingHelper.computeForLive',
  'SherpaOnnxVadHelper.runAcceptFlushPopSegmentation',
  'SherpaOnnxVadHelper.popSegments',
  'SherpaOnnxEnhancementHelper.runOffline',
  'SherpaOnnxEnhancementHelper.runOfflineFromBuffer',
  'SherpaOnnxEnhancementHelper.runOnline',
  'SherpaOnnxEnhancementHelper.flushOnline',
  'SherpaOnnxPunctuationHelper.addPunctuationOfflineOrThrow',
  'SherpaOnnxOnlinePunctuationHelper.addPunctuationOnlineOrThrow',
  'SherpaOnnxModule.getCustomModelPathRequirementsNative',
  'TtsNative.sampleRateOf',
  'SystemTtsSynthesisController.synthesize',
  'SystemTtsSynthesisController.ensureEngine',
  'SttPipelineWorker.readResult',
  'KwsStreamingPipelineWorker.readResult',
  'TtsOfflineLivePipelineWorker.onSegmentCommitted',
  'ImageBufferService.createEmpty',
  'ImageBufferService.getInfo',
  'ImageBufferService.appendLive',
  'ImageBufferService.getFrameInfo',
  'ImageBufferService.ensureFrame',
  'ImageBufferService.exportFrameToPath',
  'VideoBufferService.getInfo',
  'VideoBufferService.startLiveAudioTap',
  'VideoBufferService.createImageFromVideo',
  'VideoBufferService.extractAudioFromVideo',
  'VideoBufferService.exportVideo',
  'VideoBufferService.probeVideoFile',
  'PyannoteSegmentationRuntime.process',
  'PyannoteSegmentationRuntime.create',
  'SegmentationEngineRegistry.attachEngine',
  'SegmentationEngineRegistry.getEngineInfo',
  'SegmentationEngineRegistry.segmentOfflineBuffer',
  'VideoPreviewService.create',
  'VideoPreviewService.setComposition',
  'VideoPreviewService.snapshotFromRaw',
]);

// These JNI calls are synchronous. Each private helper closes the source in
// finally and lets exceptions reach its single guarded executor callback.
const forwarded: Record<string, string> = {
  'SherpaOnnxDocumentHelper.doExtractText': 'nativeExtractTextInto',
  'SherpaOnnxDocumentHelper.doExtractImages': 'nativeExtractImages',
  'SherpaOnnxPdfHelper.doExtract': 'nativeExtractTextLayer',
  'SherpaOnnxPdfHelper.doRasterize': 'nativeRasterizePages',
};

it('guards flush and reset in every worker that accepts flush commands', () => {
  const workers = sources('java/com/sherpaonnx', '.kt').filter(
    ({ file, text }) =>
      file.endsWith('PipelineWorker.kt') && /\bFlush\b/.test(text)
  );
  expect(workers.length).toBeGreaterThanOrEqual(7);
  for (const { file, text } of workers) {
    const module = file.split('/')[0]!;
    const code = module === 'livePipeline' ? 'outOfMemoryCode' : codes[module];
    expect(code).toBeDefined();
    const compact = text.replace(/\s+/g, '');
    for (const command of ['Flush', 'Reset']) {
      expect(compact).toContain(
        `${command}->PipelineFailures.complete${command}(cmd.completion,${code},`
      );
    }
    // Late calls to flush/reset and the finally drain all use the same module code.
    const finishes = [
      ...compact.matchAll(
        /PipelineFailures\.finishFlush\([^,]+,([^,]+),errorCode,error(?:,stopped=true)?\)/g
      ),
    ];
    expect(finishes.length).toBeGreaterThanOrEqual(3);
    for (const finish of finishes) expect(finish[1]).toBe(code);
    const at = text.indexOf('processCommands()');
    expect(at).toBeGreaterThan(0);
    const target = module === 'stt' ? 'failOutOfMemory(' : code!;
    // The shared offline worker guards runLoop at its thread entry.
    expect(
      handles(
        text,
        module === 'livePipeline' ? text.indexOf('runLoop()') : at,
        target
      )
    ).toBe(true);
    if (module === 'stt') expect(text).toContain('errorCode = ' + code);
  }
});

it('maps both allocation failures before generic catches at native result boundaries', () => {
  const calls = resultCalls();
  const failures: string[] = [];
  for (const { file, text } of sources('java/com/sherpaonnx', '.kt')) {
    const module = file.split('/')[0]!;
    if (/^(events|bridge)\//.test(file)) continue;
    const expected = codes[module];
    if (
      module === 'speakerembedding' &&
      file.endsWith('SherpaOnnxSpeakerEmbeddingHelper.kt')
    ) {
      expect(text).toContain('OFFLINE_OOM = ' + expected);
    }
    if (file.endsWith('OfflineLivePipelineWorker.kt') && expected) {
      expect(text).toContain('override val outOfMemoryCode = ' + expected);
    }
    if (
      file === 'SherpaOnnxModule.kt' ||
      file.endsWith('SherpaOnnxVadHelper.kt')
    ) {
      expect(text).toMatch(/is PipelineFailureException -> \w+\.code/);
    }
    // Ignore class-level callback wiring. Check invocation in the injected service.
    // Inline progress callbacks and number readers belong to the surrounding
    // promise method. Keep its try block in view when checking the native call.
    const methods =
      file === 'SherpaOnnxModule.kt'
        ? /\bfun\s+(?!(?:num|onum|onProgress)\()(?=\w+\()/
        : /\bfun\s+(?=\w+\()/;
    for (const part of text.split(methods).slice(1)) {
      const body = part.split(/\n {2}private val /, 1)[0]!;
      const method = body.split('(', 1)[0]!;
      const key = file.split('/').pop()!.replace('.kt', '') + '.' + method;
      if (adapters.has(key)) continue;
      let code = expected;
      if (key === 'VideoPreviewService.onSeekSettled')
        code = '"VIDEO_PREVIEW_INVALID_STATE"';
      if (file === 'SherpaOnnxModule.kt') {
        // Blocking TTS returns null. Unified detection and QNN runtime
        // operations use their existing fallback codes.
        const feature = /^detect(\w+)Model$/.exec(method)?.[1]?.toLowerCase();
        if (mediaResultCodes[method]) code = mediaResultCodes[method];
        else if (method === 'prepareQnnRuntime' || method === 'probeQnnRuntime')
          code = '"PROVIDER_QNN_RUNTIME_FAILED"';
        else if (method === 'detectTtsModelBlocking') code = 'null';
        else if (method === 'getCustomModelPathRequirements')
          code = '"DETECT_VALIDATE_FAILED"';
        else if (method === 'detectModel' || method === 'detectModelsBatch')
          code = '"DETECT_FAILED"';
        else if (feature)
          code = codes[feature === 'languageid' ? 'slid' : feature];
      }
      if (key === 'TtsBatchGenerationService.synthesizeTtsNow') {
        const marker = 'withSynthesisErrors(promise) {';
        const start = body.indexOf(marker);
        expect(start).toBeGreaterThan(0);
        const end = blockEnd(body, start + marker.length);
        for (const site of body.matchAll(calls)) {
          expect(site.index).toBeGreaterThan(start);
          expect(site.index).toBeLessThan(end);
        }
        continue;
      }
      if (key === 'TtsBatchGenerationService.withSynthesisErrors') {
        expect(handles(body, body.indexOf('run()'), codes.tts!)).toBe(true);
      }
      if (key === 'TtsInitializationService.settle') {
        expect(body).not.toMatch(/catch\s*\(/);
        continue;
      }
      if (key === 'OfflineLivePipelineWorker.processDrained') {
        expect(
          handles(
            body,
            body.indexOf('onSegmentCommitted('),
            'PipelineFailures.outOfMemory(outOfMemoryCode'
          )
        ).toBe(true);
      }
      const expanded = body.replace(
        /\bOFFLINE_OOM\b/g,
        codes.speakerembedding!
      );
      if (module === 'alignment' || module === 'diarization') {
        for (const check of expanded.matchAll(/\bnativeCheckInstance\(/g)) {
          if (check.index && !handles(expanded, check.index, code!))
            failures.push(key + ' preflight');
        }
      }
      const forwardedCall = forwarded[key];
      if (forwardedCall) {
        expect(text).toContain('private fun ' + method + '(');
        expect(body).not.toMatch(/\bcatch\s*\(|\.execute\s*\{|runCatching/);
        const uses = [
          ...text.matchAll(new RegExp('\\b' + method + '\\b', 'g')),
        ].filter((m) => !text.slice(0, m.index).endsWith('fun '));
        expect(uses).toHaveLength(1);
        expect(handles(text, uses[0]!.index!, code!)).toBe(true);
        expect(body).toContain(forwardedCall + '(');
      }
      for (const site of expanded.matchAll(calls)) {
        if (site.index === 0) continue; // declaration
        if (site[1] === 'settle' && module !== 'tts') continue;
        if (site[1] === 'nativeCompute' && key === 'AudioPeaksService.compute')
          continue; // audio peaks
        if (
          site[1] === 'nativeInstanceInfo' &&
          module !== 'stt' &&
          module !== 'tts'
        )
          continue;
        const forwardedResult =
          forwardedCall &&
          (site[1] === forwardedCall || site[1] === 'soValueMap');
        if (
          !code ||
          (!forwardedResult && !handles(expanded, site.index!, code))
        )
          failures.push(key + ' ' + site[1]);
      }
    }
  }
  expect(failures).toEqual([]);
});
