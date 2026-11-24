import { useCallback, useEffect, useRef, useState } from 'react';
import {
  Image,
  Platform,
  Pressable,
  StyleSheet,
  Text,
  View,
} from 'react-native';
import { unlink } from '@dr.pogodin/react-native-fs';
import {
  createOfflineVideoBufferFromFile,
  releaseVideoBuffer,
  renderVideoThumbnails,
  type ExportVideoSegment,
  type OfflineVideoBufferRef,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  exportOfflineImageBufferFrame,
  releaseOfflineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  createVideoPreviewPlayer,
  VideoPreviewView,
  type VideoPreviewPlayer,
} from 'react-native-sherpa-onnx/videopreview';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

async function toPng(
  imageBufferId: string,
  tag: string
): Promise<string | null> {
  const ref = await exportOfflineImageBufferFrame(
    imageBufferId as never,
    0,
    {
      kind: 'app',
      base: 'cache',
      path: `SherpaOnnxComposition/parity-${tag}-${Date.now()}.png`,
    },
    { format: 'png' }
  );
  return ref.kind === 'fs' ? ref.path : null;
}

/**
 * Preview against export (G6): the clip in a compositor preview, an exact
 * seek to the slider's time, the preview's presented picture read back and
 * compared natively with the export's frame at the same time
 * (`renderVideoThumbnails` at full size, the rule of `exportVideoFrame`).
 * With the preset's segments the preview plays the composition (E5), so the
 * check is on the output timeline: a frame of a clip range or of a blank.
 * Overlays are not drawn on thumbnails, so the check leaves them out.
 */
export function PreviewParity(props: {
  clip: string;
  segments?: ExportVideoSegment[];
  timeUs: number;
}) {
  const { clip, segments, timeUs } = props;
  const [player, setPlayer] = useState<VideoPreviewPlayer | null>(null);
  const [busy, setBusy] = useState(false);
  const [lines, setLines] = useState<string[]>([
    'Press Compare to check the preview against the export.',
  ]);
  const [previewPng, setPreviewPng] = useState<string | null>(null);
  const [exportPng, setExportPng] = useState<string | null>(null);
  // The preview opens on the first Compare only: it holds a decoder and the
  // GPU, which an export (the automated matrix) running here must not share.
  const segmentsKey = JSON.stringify(segments ?? null);
  const opened = useRef<{
    key: string;
    video: OfflineVideoBufferRef;
    player: VideoPreviewPlayer;
  } | null>(null);

  useEffect(
    () => () => {
      const o = opened.current;
      opened.current = null;
      if (o) {
        void (async () => {
          await o.player.release().catch(() => {});
          await releaseVideoBuffer(o.video).catch(() => {});
        })();
      }
    },
    [clip, segmentsKey]
  );

  const open = useCallback(async () => {
    if (opened.current?.key === `${clip}|${segmentsKey}`) return opened.current;
    const v = await createOfflineVideoBufferFromFile(
      fileSourceFromBundledPath(clip)
    );
    const p = await createVideoPreviewPlayer(v, {
      renderer: 'compositor',
      composition: { segments, audio: { source: 'none' } },
    });
    opened.current = { key: `${clip}|${segmentsKey}`, video: v, player: p };
    setPlayer(p);
    // The view attaches; the first frame shows.
    for (let i = 0; i < 50; i += 1) {
      const s = await p.getSnapshot();
      if ((s.stats.renderer?.framesPresented ?? 0) > 0) break;
      await sleep(100);
    }
    return opened.current;
  }, [clip, segments, segmentsKey]);

  const onCompare = useCallback(async () => {
    setBusy(true);
    try {
      const o = await open();
      const dur = (await o.player.getSnapshot()).durationMs ?? 0;
      const atUs = Math.min(timeUs, Math.max(0, dur * 1000 - 1));
      await o.player.seekTo(atUs / 1000, { mode: 'exact' });
      for (let i = 0; i < 30; i += 1) {
        const s = await o.player.getSnapshot();
        if (
          s.state !== 'seeking' &&
          (s.stats.renderer?.framesPresented ?? 0) > 0
        )
          break;
        await sleep(100);
      }
      await sleep(200);
      const still = await renderVideoThumbnails(o.video, [atUs], {
        maxSide: 0,
        segments,
      });
      try {
        const cap = await o.player.captureFrame({ compareTo: still.image });
        try {
          const ef = still.frames[0]!;
          const d = cap.difference;
          const snap = await o.player.getSnapshot();
          const r = snap.stats.renderer;
          setLines([
            `output time ${atUs} µs`,
            `preview frame ${cap.sourceFrameIndex} (${cap.sourcePtsMs.toFixed(
              1
            )} ms) · export frame ${ef.sourceFrameIndex} (${(
              ef.sourcePtsUs / 1000
            ).toFixed(1)} ms) · ${
              cap.sourceFrameIndex === ef.sourceFrameIndex
                ? 'same frame'
                : 'DIFFERENT FRAME'
            }`,
            d
              ? `PSNR ${d.psnrDb.toFixed(2)} dB · max error ${
                  d.maxError
                } · mean ${d.meanError.toFixed(3)} (${cap.width}×${cap.height})`
              : 'no difference measured',
            `preview: ${r?.gpu ?? '—'} · ${
              r?.decoders.map((x) => `${x.provider} (${x.path})`).join(', ') ??
              '—'
            }`,
            `export frame: ${still.renderer} · ${still.decodePath}`,
          ]);
          const [pp, ep] = await Promise.all([
            toPng(String(cap.image.bufferId), 'preview'),
            toPng(String(still.image.bufferId), 'export'),
          ]);
          setPreviewPng((old) => {
            if (old) unlink(old).catch(() => {});
            return pp;
          });
          setExportPng((old) => {
            if (old) unlink(old).catch(() => {});
            return ep;
          });
        } finally {
          await releaseOfflineImageBuffer(cap.image).catch(() => {});
        }
      } finally {
        await releaseOfflineImageBuffer(still.image).catch(() => {});
      }
    } catch (e) {
      setLines([`Error: ${e instanceof Error ? e.message : String(e)}`]);
    } finally {
      setBusy(false);
    }
  }, [open, segments, timeUs]);

  return (
    <View style={styles.box}>
      <Text style={styles.label}>Preview against export</Text>
      <Text style={styles.hint}>
        The preset's segments in a compositor preview: an exact seek to the
        slider's output time, its picture read back and compared with the
        export's frame at that time.
      </Text>
      <VideoPreviewView
        player={player}
        style={styles.preview}
        resizeMode="contain"
      />
      <Pressable
        style={[styles.button, busy && styles.buttonOff]}
        disabled={busy}
        onPress={onCompare}
      >
        <Text style={styles.buttonText}>Compare</Text>
      </Pressable>
      {lines.map((l) => (
        <Text key={l} style={styles.mono} selectable>
          {l}
        </Text>
      ))}
      {previewPng && exportPng ? (
        <View style={styles.pair}>
          <View style={styles.half}>
            <Text style={styles.caption}>Preview</Text>
            <Image
              source={{ uri: `file://${previewPng}` }}
              style={styles.image}
              resizeMode="contain"
            />
          </View>
          <View style={styles.half}>
            <Text style={styles.caption}>Export</Text>
            <Image
              source={{ uri: `file://${exportPng}` }}
              style={styles.image}
              resizeMode="contain"
            />
          </View>
        </View>
      ) : null}
    </View>
  );
}

const styles = StyleSheet.create({
  box: { marginTop: 12, gap: 6 },
  label: { fontSize: 14, fontWeight: '600' },
  hint: { fontSize: 12, color: '#555555' },
  preview: { width: '100%', height: 200, backgroundColor: '#000000' },
  button: {
    alignSelf: 'flex-start',
    backgroundColor: '#222222',
    paddingHorizontal: 12,
    paddingVertical: 10,
    borderRadius: 4,
  },
  buttonOff: { opacity: 0.4 },
  buttonText: { color: '#FFFFFF', fontSize: 14 },
  mono: {
    fontFamily: Platform.OS === 'ios' ? 'Menlo' : 'monospace',
    fontSize: 11,
  },
  pair: { flexDirection: 'row', gap: 6 },
  half: { flex: 1, gap: 2 },
  caption: { fontSize: 12, fontWeight: '600' },
  image: { width: '100%', height: 160, backgroundColor: '#000000' },
});
