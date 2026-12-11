/**
 * The text and segment buffer APIs report the native coded error on both platforms: the shared
 * C++ creates, writes and finalizes, Android's JNI throws the code (NativeCodedException) instead
 * of a boolean or null, and iOS calls the same shared functions instead of its own copies.
 */
import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '../..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');
const CPP = 'android/src/main/cpp';
const J = 'android/src/main/java/com/sherpaonnx';

describe('text and segment buffer api errors', () => {
  it('android jni throws the coded error, never an uncoded exception', () => {
    for (const file of [
      `${CPP}/jni/textbuffer/sherpa-onnx-textbuffer-jni.cpp`,
      `${CPP}/jni/segmentbuffer/sherpa-onnx-segmentbuffer-jni.cpp`,
    ]) {
      const src = read(file);
      expect(src).toContain('so_throw_coded(');
      expect(src).not.toContain('IllegalStateException');
    }
  });

  it('kotlin write, append, finalize and populate calls are not booleans any more', () => {
    const text = read(`${J}/text/pipeline/TextBufferNative.kt`);
    for (const fn of [
      'nativeWritePartial',
      'nativeAppendText',
      'nativeFinalizeLive',
    ]) {
      expect(text).toMatch(new RegExp(`fun ${fn}\\([^)]*\\)\\s*\\n`));
    }
    const seg = read(`${J}/segment/pipeline/SegmentBufferNative.kt`);
    expect(seg).toMatch(/fun nativeFinalizeLive\(liveId: String\)\s*\n/);
    expect(seg).toMatch(/fun nativePopulateOfflineFromLive\([^)]*\)\s*\n/);
    // No Kotlin pre-check answers instead of the native code.
    expect(read(`${J}/text/pipeline/LiveTextEntry.kt`)).not.toContain(
      'check(state != State.FINISHED)'
    );
  });

  it('ios creates its buffers through the shared c++', () => {
    const text = read('ios/textbuffer/bridge/SherpaOnnx+TextBuffer.mm');
    for (const fn of [
      'txt_create_live(',
      'txt_create_offline_from_live(',
      'txt_create_offline_from_text(',
      'txt_create_empty_offline(',
      'txt_finalize_live(',
      'txt_write_partial(',
      'txt_append_text(',
      'txt_commit_segment(',
      'txt_release_buffer(',
    ]) {
      expect(text).toContain(fn);
    }
    expect(text).not.toMatch(/make_shared<Txt(Live|Offline)Entry>/);
    const seg = read('ios/segmentbuffer/bridge/SherpaOnnx+SegmentBuffer.mm');
    for (const fn of [
      'seg_create_live(',
      'seg_create_empty_offline(',
      'seg_finalize_live(',
      'seg_release_buffer(',
    ]) {
      expect(seg).toContain(fn);
    }
    expect(seg).not.toMatch(/make_shared<Seg(Live|Offline)Entry>/);
  });

  it('one spooling mode parser refuses an unknown mode for both buffer kinds', () => {
    expect(read(`${CPP}/textbuffer/TextRegistry.cpp`)).toContain(
      'so_parse_spool_mode('
    );
    expect(read(`${CPP}/segmentbuffer/SegmentRegistry.cpp`)).toContain(
      'so_parse_spool_mode('
    );
  });

  it('a live audio entry is flagged when its id leaves the registry', () => {
    expect(read(`${CPP}/audiobuffer/AudioRegistry.cpp`)).toContain(
      'live->unregistered_ = true;'
    );
    expect(read(`${CPP}/audiobuffer/PaResample.cpp`)).toContain(
      'live->unregistered_ = true;'
    );
    expect(read(`${CPP}/audiobuffer/PaLiveEntry.h`)).toContain(
      'if (state != RECORDING || unregistered_) return AppendResult::BUFFER_FINALIZED;'
    );
  });
});
