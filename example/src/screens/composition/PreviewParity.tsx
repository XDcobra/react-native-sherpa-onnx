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
  exportVideoFrame,
  releasePipelineVideoBuffer,
  renderVideoThumbnails,
  type ExportVideoCanvas,
  type ExportVideoFit,
  type ExportVideoOverlay,
  type ExportVideoSegment,
  type OfflineVideoBufferRef,
  type VideoText,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createOfflineImageBufferFromFiles,
  exportOfflineImageBufferFrame,
  releasePipelineImageBuffer,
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
 * With a `composition` (segments, overlays) the preview plays that
 * composition and the time is an output time (inside a segment, inside a blank,
 * on an overlay, right after a seam); the reference is `exportVideoFrame` of
 * the same description.
 */
export function PreviewParity(props: {
  clip: string;
  timeUs: number;
  /** E23: the preset's canvas and fit, on the preview and on the export frame. */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  /** E26: the texts the preview draws and the reference still burns in (clip time = output time here). */
  texts?: VideoText[];
  /** E5: the composition the preview plays and the reference still renders. */
  composition?: {
    segments?: ExportVideoSegment[];
    overlays?: ExportVideoOverlay[];
  };
}) {
  const { clip, timeUs, canvas, fit, texts, composition } = props;
  const canvasKey = canvas ? JSON.stringify([canvas, fit]) : '';
  const textsKey = JSON.stringify([texts ?? null, composition ?? null]);
  const [player, setPlayer] = useState<VideoPreviewPlayer | null>(null);
  const [busy, setBusy] = useState(false);
  const [lines, setLines] = useState<string[]>([
    'Press Compare to check the preview against the export.',
  ]);
  const [previewPng, setPreviewPng] = useState<string | null>(null);
  const [exportPng, setExportPng] = useState<string | null>(null);
  // The preview opens on the first Compare only: it holds a decoder and the
  // GPU, which an export (the automated matrix) running here must not share.
  const opened = useRef<{
    clip: string;
    canvasKey: string;
    textsKey: string;
    video: OfflineVideoBufferRef;
    player: VideoPreviewPlayer;
  } | null>(null);

  useEffect(
    () => () => {
      const o = opened.current;
      opened.current = null;
      if (o) {
        void (async () => {
          await o.player.destroy().catch(() => {});
          await releasePipelineVideoBuffer(o.video).catch(() => {});
        })();
      }
    },
    [clip, canvasKey, textsKey]
  );

  const open = useCallback(async () => {
    if (
      opened.current?.clip === clip &&
      opened.current.canvasKey === canvasKey &&
      opened.current.textsKey === textsKey
    ) {
      return opened.current;
    }
    const v = await createOfflineVideoBufferFromFile(
      fileSourceFromBundledPath(clip)
    );
    const p = await createVideoPreviewPlayer(v, {
      renderer: 'compositor',
      audio: { source: 'none' },
      canvas,
      fit,
      texts,
      composition: composition
        ? { ...composition, audio: { source: 'none' } }
        : undefined,
    });
    opened.current = { clip, canvasKey, textsKey, video: v, player: p };
    setPlayer(p);
    // The view attaches; the first frame shows.
    for (let i = 0; i < 50; i += 1) {
      const s = await p.getStatus();
      if ((s.stats.renderer?.framesPresented ?? 0) > 0) break;
      await sleep(100);
    }
    return opened.current;
    // canvas / fit / texts are read through their keys.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [clip, canvasKey, textsKey]);

  const onCompare = useCallback(async () => {
    setBusy(true);
    try {
      const o = await open();
      const start = o.video.info.seekableStartUs ?? 0;
      const end = o.video.info.seekableEndUs ?? start;
      const total = composition
        ? (await o.player.getStatus()).durationUs ?? 0
        : end - start;
      const atUs = composition
        ? Math.min(timeUs, Math.max(0, total - 1))
        : Math.min(start + timeUs, Math.max(start, end - 1));
      await o.player.seekTo(atUs, { mode: 'exact' });
      for (let i = 0; i < 30; i += 1) {
        const s = await o.player.getStatus();
        if (
          s.state !== 'seeking' &&
          (s.stats.renderer?.framesPresented ?? 0) > 0
        )
          break;
        await sleep(100);
      }
      await sleep(200);
      // Without texts the reference is the export's frame (thumbnail path);
      // with texts it is exportVideoFrame's composited still (the thumbnails
      // draw no texts), read back as an image buffer.
      let refPng: string | null = null;
      let still: Awaited<ReturnType<typeof renderVideoThumbnails>>;
      if ((texts && texts.length > 0) || composition) {
        refPng = `${Date.now()}`;
        const dest = {
          kind: 'app' as const,
          base: 'cache' as const,
          path: `SherpaOnnxComposition/parity-ref-${refPng}.png`,
        };
        const ref = await exportVideoFrame(o.video, atUs, dest, {
          format: 'png',
          maxSide: 0,
          canvas,
          fit,
          texts,
          segments: composition?.segments,
          overlays: composition?.overlays,
        });
        const image = await createOfflineImageBufferFromFiles(ref);
        still = {
          image,
          frames: [
            {
              timeUs: atUs,
              outPtsUs: atUs,
              sourceFrameIndex: -1,
              sourcePtsUs: atUs,
            },
          ],
          renderer: 'exportVideoFrame',
          decodePath: 'composited still',
        } as unknown as typeof still;
        refPng = ref.kind === 'fs' ? ref.path : null;
      } else {
        still = await renderVideoThumbnails(o.video, [atUs], {
          maxSide: 0,
          canvas,
          fit,
        });
      }
      try {
        const cap = await o.player.captureFrame({ compareTo: still.image });
        try {
          const ef = still.frames[0]!;
          const d = cap.difference;
          const snap = await o.player.getStatus();
          const r = snap.stats.renderer;
          setLines([
            `clip time ${atUs} µs${texts ? ` · ${texts.length} text(s)` : ''}`,
            `preview frame ${cap.sourceFrameIndex} (${(cap.sourcePtsUs < 0
              ? -1
              : cap.sourcePtsUs / 1000
            ).toFixed(1)} ms) · export frame ${
              ef.sourceFrameIndex
            } (${(ef.sourcePtsUs < 0 ? -1 : ef.sourcePtsUs / 1000).toFixed(
              1
            )} ms) · ${
              ef.sourceFrameIndex < 0
                ? 'frame index not compared (texts)'
                : cap.sourceFrameIndex === ef.sourceFrameIndex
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
          await releasePipelineImageBuffer(cap.image).catch(() => {});
        }
      } finally {
        await releasePipelineImageBuffer(still.image).catch(() => {});
        if (refPng && texts) unlink(refPng).catch(() => {});
      }
    } catch (e) {
      setLines([`Error: ${e instanceof Error ? e.message : String(e)}`]);
    } finally {
      setBusy(false);
    }
    // canvas / fit / texts are read through their keys.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [open, timeUs, canvasKey, textsKey, composition]);

  return (
    <View style={styles.box}>
      <Text style={styles.label}>Preview against export</Text>
      <Text style={styles.hint}>
        The preset's composition in a compositor preview: an exact seek to the
        slider's output time, its picture read back and compared with
        exportVideoFrame of the same description at that time.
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
