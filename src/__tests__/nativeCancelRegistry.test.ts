import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');
const walk = (dir: string, ext: RegExp, out: string[] = []) => {
  for (const entry of fs.readdirSync(path.join(root, dir), {
    withFileTypes: true,
  })) {
    const rel = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (!/node_modules|\.cxx|build|Pods/.test(entry.name))
        walk(rel, ext, out);
    } else if (ext.test(entry.name)) {
      out.push(rel);
    }
  }
  return out;
};

/**
 * Every operation that a JS operationId can stop shares one native cancel registry
 * (android/src/main/cpp/common/SoCancel.h): `cancelX(operationId)` ends in one native `Cancel`,
 * the long native loops read the registry's atomic flag, and no Kotlin or Objective-C++ map or poll
 * thread mirrors a flag.
 */
describe('one native cancel registry', () => {
  const sources = [
    ...walk('android/src', /\.(kt|java|cpp|h)$/),
    ...walk('ios', /\.(mm|m|h|cpp)$/),
  ];

  it('has no poll bridge and no flag the Kotlin side allocates', () => {
    const banned =
      /startNativeCancelBridge|stopNativeCancelBridge|nativeAllocateCancelFlag|nativeSetCancelFlag|nativeFreeCancelFlag/;
    const found = sources.filter((file) => banned.test(read(file)));
    expect(found).toEqual([]);
  });

  it('keeps no private cancel map next to the registry', () => {
    const banned: Array<[RegExp, string]> = [
      [/decodeCancelFlags|saveCancelFlags/, 'Kotlin decode / save flag maps'],
      [/g_pa_(decode|save)Cancel(Flags|Mutex)/, 'iOS pipeline audio flag maps'],
      [
        /pa_(register|unregister|get)_decode_cancel/,
        'AudioRegistry decode cancel',
      ],
      [/OcrCancelRegistry/, 'OCR registry'],
      [
        /speaker_embedding::(CancelRegistry|ScopedOperation)/,
        'speaker-embedding registry',
      ],
      [/TtsSynthesisCancellation/, 'TTS registry'],
      [
        /static NSMutableDictionary<NSString \*, NSNumber \*> \*s_cancelledOps/,
        'iOS file copy map',
      ],
      [/gCancelFlags/, 'iOS image map'],
      [/operations_;|cancel_mutex_/, 'archive operation map'],
      [/\bg_early\b|\bg_running\b/, 'peaks maps'],
    ];
    const found: string[] = [];
    for (const file of sources) {
      const text = read(file);
      for (const [re, name] of banned) {
        if (re.test(text)) found.push(`${file}: ${name}`);
      }
    }
    expect(found).toEqual([]);
  });

  it('ends every Android cancel method in the shared native cancel', () => {
    const kotlin: Array<[string, string]> = [
      ['SherpaOnnxModule.kt', 'override fun cancelDecode('],
      ['SherpaOnnxModule.kt', 'override fun cancelAudioSave('],
      ['SherpaOnnxModule.kt', 'override fun cancelOfflineImageBufferCreate('],
      ['fileio/FileIOHelper.kt', 'fun cancelFileIO('],
      ['tts/service/TtsBatchGenerationService.kt', 'fun cancelTtsSynthesis('],
      ['ocr/facade/SherpaOnnxOcrHelper.kt', 'fun cancelOcrRecognize('],
      [
        'speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt',
        'fun cancelSpeakerEmbedding(',
      ],
      ['audiopeaks/AudioPeaksService.kt', 'fun cancel('],
    ];
    for (const [file, signature] of kotlin) {
      const src = read(`android/src/main/java/com/sherpaonnx/${file}`);
      const at = src.indexOf(signature);
      expect({ file, signature, found: at >= 0 }).toEqual({
        file,
        signature,
        found: true,
      });
      expect({
        file,
        signature,
        shared: src.slice(at, at + 400).includes('NativeCancel.cancel('),
      }).toEqual({ file, signature, shared: true });
    }
  });

  it('ends every iOS cancel method in the shared native cancel', () => {
    const objc: Array<[string, string]> = [
      ['audio/bridge/SherpaOnnx+PipelineAudio.mm', '- (void)cancelDecode:'],
      ['audio/bridge/SherpaOnnx+PipelineAudio.mm', '- (void)cancelAudioSave:'],
      [
        'imagebuffer/SherpaOnnx+ImageBuffer.mm',
        '- (void)cancelOfflineImageBufferCreate:',
      ],
      ['fileio/SherpaOnnx+FileIO.mm', 'cancelFileIO:'],
      ['tts/bridge/SherpaOnnx+TTSBatch.mm', '- (void)cancelTtsSynthesis:'],
      ['ocr/bridge/SherpaOnnx+OCR.mm', '- (void)cancelOcrRecognize:'],
      [
        'speaker-embedding/bridge/SherpaOnnx+SpeakerEmbeddingInference.mm',
        '- (void)cancelSpeakerEmbedding:',
      ],
      ['audiopeaks/SherpaOnnx+AudioPeaks.mm', '- (void)cancelAudioPeaks:'],
    ];
    for (const [file, signature] of objc) {
      const src = read(`ios/${file}`);
      const at = src.indexOf(signature);
      expect({ file, signature, found: at >= 0 }).toEqual({
        file,
        signature,
        found: true,
      });
      expect({
        file,
        signature,
        shared: src.slice(at, at + 600).includes('sherpaonnx::cancel::Cancel('),
      }).toEqual({ file, signature, shared: true });
    }
  });

  it('keeps the archive cancel on the registry too', () => {
    const extractor = read(
      'android/src/main/cpp/archive/sherpa-onnx-archive-extractor.cpp'
    );
    expect(extractor).toContain('sherpaonnx::cancel::Cancel(operation_id)');
    expect(extractor).toContain('sherpaonnx::cancel::Register(operation_id');
    expect(extractor).toContain('sherpaonnx::cancel::Unregister(operation_id)');
  });

  it('registers on the calling thread where the work is queued (early cancel is dropped there)', () => {
    // A registration before the work is queued: a cancel that came before belongs to an older
    // run of the id and is ignored; a worker-thread registration honours it.
    const header = read('android/src/main/cpp/common/SoCancel.h');
    expect(header).toContain('enum class Early { kHonour, kIgnore }');
    expect(header).toContain('kMaxEarlyPending = 64');
    expect(header).toContain('kEarlyTtl{60}');
  });
});
