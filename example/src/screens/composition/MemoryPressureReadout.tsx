import { useCallback, useEffect, useRef, useState } from 'react';
import {
  NativeModules,
  Platform,
  Pressable,
  StyleSheet,
  Text,
  View,
} from 'react-native';
import {
  createOfflineImageBufferFromVideo,
  createOfflineVideoBufferFromFile,
  releasePipelineVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import { releasePipelineImageBuffer } from 'react-native-sherpa-onnx/imagebuffer';
import {
  onMemoryPressure,
  type MemoryPressureEvent,
} from 'react-native-sherpa-onnx/memory';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { TEST_VIDEO_CODEC_FILES } from '../../videoConfig';

type Opened = Awaited<ReturnType<typeof createOfflineVideoBufferFromFile>>;

function describe(event: MemoryPressureEvent, count: number): string[] {
  const n = event.native;
  return [
    `events: ${count}`,
    `last: ${event.platformLevelName} (${event.platform} ${
      event.source
    } ${String(event.platformLevel)}) -> ${event.level}`,
    `at: ${new Date(event.timestampMs).toISOString()}`,
    n
      ? `frame cache: ${n.frameCacheBytesBefore} -> ${n.frameCacheBytesAfter} B (freed ${n.frameCacheBytesFreed})`
      : 'frame cache: video core not started',
    n
      ? `video buffers: ${n.videoBuffers}, sessions dropped: ${n.decodeSessionsDropped}, idle decoders closed: ${n.idleDecodersClosed}`
      : 'video buffers: none',
    n ? `video budget: ${n.budgetUsedBytes} / ${n.budgetLimitBytes} B` : '',
    `SDK dropped: ${
      event.dropped.length ? event.dropped.join(', ') : 'nothing'
    }`,
  ].filter((l) => l.length > 0);
}

/**
 * E14 readout: the SDK's memory-pressure event and what it dropped. "Warm the
 * frame cache" decodes frames so there is something to drop; the OS signal
 * comes from `adb shell am send-trim-memory` (Android) or the Simulator's
 * "Simulate Memory Warning" / the test trigger (iOS).
 */
export default function MemoryPressureReadout() {
  const [lines, setLines] = useState<string[]>([
    'No memory-pressure event yet.',
  ]);
  const count = useRef(0);
  const opened = useRef<Opened | null>(null);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    const sub = onMemoryPressure((event) => {
      count.current += 1;
      const text = describe(event, count.current);
      setLines(text);
      console.log(`[MEMORY-PRESSURE] ${JSON.stringify(event)}`);
    });
    return () => {
      sub.remove();
      const video = opened.current;
      opened.current = null;
      if (video) releasePipelineVideoBuffer(video).catch(() => {});
    };
  }, []);

  const warm = useCallback(async () => {
    setBusy(true);
    try {
      if (!opened.current) {
        opened.current = await createOfflineVideoBufferFromFile(
          fileSourceFromBundledPath(TEST_VIDEO_CODEC_FILES.h264_720p_5s_b)
        );
      }
      const images = await createOfflineImageBufferFromVideo(opened.current, {
        sampling: 'uniform',
        uniformCount: 8,
        maxSide: 360,
      });
      await releasePipelineImageBuffer(images).catch(() => {});
      setLines((prev) => [
        `warmed: ${images.info.frameCount} frames decoded`,
        ...prev,
      ]);
    } catch (e) {
      setLines([`warm failed: ${e instanceof Error ? e.message : String(e)}`]);
    } finally {
      setBusy(false);
    }
  }, []);

  const post = useCallback(() => {
    const probe = NativeModules.MemoryProbe as
      | { postMemoryWarning(): void }
      | undefined;
    probe?.postMemoryWarning();
  }, []);

  return (
    <View style={styles.box}>
      <Text style={styles.title}>Memory pressure</Text>
      <View style={styles.buttons}>
        <Pressable
          style={[styles.button, busy && styles.off]}
          disabled={busy}
          onPress={warm}
          accessibilityLabel="Warm the frame cache"
        >
          <Text style={styles.buttonText}>Warm the frame cache</Text>
        </Pressable>
        {Platform.OS === 'ios' && (
          <Pressable
            style={styles.button}
            onPress={post}
            accessibilityLabel="Post a memory warning"
          >
            <Text style={styles.buttonText}>Post memory warning</Text>
          </Pressable>
        )}
      </View>
      <Text style={styles.readout} selectable>
        {lines.join('\n')}
      </Text>
    </View>
  );
}

const styles = StyleSheet.create({
  box: {
    borderWidth: 1,
    borderColor: '#999999',
    borderRadius: 4,
    padding: 8,
    marginTop: 12,
    gap: 6,
  },
  title: { fontSize: 14, fontWeight: '600' },
  buttons: { flexDirection: 'row', flexWrap: 'wrap', gap: 8 },
  button: {
    backgroundColor: '#222222',
    paddingHorizontal: 12,
    paddingVertical: 8,
    borderRadius: 4,
  },
  off: { opacity: 0.4 },
  buttonText: { color: '#FFFFFF', fontSize: 13 },
  readout: {
    fontFamily: Platform.OS === 'ios' ? 'Menlo' : 'monospace',
    fontSize: 11,
  },
});
