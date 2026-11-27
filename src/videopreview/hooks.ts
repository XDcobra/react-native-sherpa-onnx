import {
  useCallback,
  useEffect,
  useRef,
  useState,
  useSyncExternalStore,
} from 'react';
import type { PipelineVideoBufferIdSource } from '../videobuffer/types';
import { createVideoPreviewPlayer } from './player';
import { snapshotForStatusHook } from './statusSnapshot';
import type { LiveEdgeReport } from './statusSnapshot';
import { createStatsRefresher, type StatsPatch } from './statsRefresh';
import type {
  VideoPreviewPlayer,
  VideoPreviewPlayerOptions,
  VideoPreviewStatus,
} from './types';

/**
 * Create and own a video preview player for `source`. Create failures go to
 * `options.onError`; they do not throw.
 */
export function useVideoPreviewPlayer(
  source: PipelineVideoBufferIdSource | null,
  options?: VideoPreviewPlayerOptions
): VideoPreviewPlayer | null {
  const [player, setPlayer] = useState<VideoPreviewPlayer | null>(null);
  const optionsRef = useRef(options);
  optionsRef.current = options;
  const sourceKey =
    source == null
      ? null
      : typeof source === 'string'
      ? source
      : JSON.stringify(source);

  useEffect(() => {
    let cancelled = false;
    let created: VideoPreviewPlayer | null = null;
    if (sourceKey == null) {
      setPlayer(null);
      return;
    }
    const resolved: PipelineVideoBufferIdSource = sourceKey.startsWith('{')
      ? (JSON.parse(sourceKey) as PipelineVideoBufferIdSource)
      : sourceKey;
    void createVideoPreviewPlayer(resolved, optionsRef.current)
      .then((p) => {
        if (cancelled) {
          void p.destroy();
          return;
        }
        created = p;
        setPlayer(p);
      })
      .catch((e) => {
        optionsRef.current?.onError?.(e);
        if (!cancelled) setPlayer(null);
      });
    return () => {
      cancelled = true;
      if (created) {
        void created.destroy();
      }
      setPlayer(null);
    };
  }, [sourceKey]);

  return player;
}

type FrameHandle = { cancel: () => void };

/** The next animation frame (a 16 ms timer where there is none). */
function onNextFrame(cb: () => void): FrameHandle {
  if (typeof requestAnimationFrame === 'function') {
    const id = requestAnimationFrame(cb);
    return { cancel: () => cancelAnimationFrame(id) };
  }
  const id = setTimeout(cb, 16);
  return { cancel: () => clearTimeout(id) };
}

/**
 * Live status of a preview player. Position, state and seekable range follow
 * the player events; frame counters, dropped frames, A/V offset, audio status
 * and `videoAttached` are refetched from the native snapshot on state changes,
 * seeks, first frame and on progress ticks (at most about 4 reads per second),
 * so they stay current while the preview plays and right after a view attaches.
 * Reads stop when the hook unmounts or `player` changes.
 *
 * `smoothPosition: true`: while `playing`, `positionUs` moves on every
 * animation frame from the last reported position by the time since it was
 * true (the progress event's `nativeTimestampMs`), up to the end of the clip
 * or the live edge and at most one second past the last report. The edge of a
 * recording buffer that grows moves on in real time from its last report as
 * well (at most a frame ahead of the real one), so the position glides close
 * to it instead of stopping there until the next event. Frames read nothing
 * from native; paused, seeking, buffering and ended show the reported
 * position.
 */
export function useVideoPreviewStatus(
  player: VideoPreviewPlayer | null,
  options?: { smoothPosition?: boolean }
): VideoPreviewStatus | null {
  const smoothPosition = options?.smoothPosition === true;
  const snapRef = useRef<VideoPreviewStatus | null>(
    player?.initialStatus ?? null
  );
  // When snapRef.current.positionUs was the position (wall clock).
  const nativeTsRef = useRef(Date.now());
  const nowRef = useRef(nativeTsRef.current);
  // The live edge of the last progress event (smoothPosition).
  const edgeRef = useRef<LiveEdgeReport | null>(null);
  const cacheRef = useRef<{
    base: VideoPreviewStatus | null;
    out: VideoPreviewStatus | null;
  }>({ base: null, out: null });

  if (player == null) {
    if (snapRef.current != null) {
      snapRef.current = null;
      cacheRef.current = { base: null, out: null };
    }
  } else if (snapRef.current?.playerId !== player.playerId) {
    snapRef.current = player.initialStatus;
    nativeTsRef.current = Date.now();
    nowRef.current = nativeTsRef.current;
    edgeRef.current = null;
    cacheRef.current = { base: null, out: null };
  }

  const subscribe = useCallback(
    (onStoreChange: () => void) => {
      if (!player) {
        snapRef.current = null;
        cacheRef.current = { base: null, out: null };
        return () => undefined;
      }
      if (!snapRef.current || snapRef.current.playerId !== player.playerId) {
        snapRef.current = player.initialStatus;
      }
      let frame: FrameHandle | null = null;
      let active = true;
      const notify = () => {
        nowRef.current = Date.now();
        onStoreChange();
      };
      // One tick per animation frame while playing: the store moves `now` on,
      // the position follows (snapshotForStatusHook). Stops by itself.
      const tick = () => {
        frame = null;
        if (!active || snapRef.current?.state !== 'playing') return;
        notify();
        frame = onNextFrame(tick);
      };
      const ensureTicking = () => {
        if (
          smoothPosition &&
          active &&
          frame == null &&
          snapRef.current?.state === 'playing'
        ) {
          frame = onNextFrame(tick);
        }
      };
      // `positionAtMs`: when the patched positionUs was the position.
      const patchSnap = (
        patch: Partial<VideoPreviewStatus>,
        positionAtMs?: number
      ) => {
        if (!snapRef.current) return;
        snapRef.current = { ...snapRef.current, ...patch };
        if (patch.positionUs != null) {
          nativeTsRef.current =
            positionAtMs != null && Number.isFinite(positionAtMs)
              ? positionAtMs
              : Date.now();
        }
        notify();
        ensureTicking();
      };
      // Frame counters, A/V offset, renderer readouts and the attach state
      // are not in the events: refetch them from the native snapshot.
      const refresher = createStatsRefresher(player, (patch: StatsPatch) => {
        const cur = snapRef.current;
        if (
          cur &&
          cur.videoAttached === patch.videoAttached &&
          cur.atLiveEdge === patch.atLiveEdge &&
          JSON.stringify(cur.stats) === JSON.stringify(patch.stats) &&
          JSON.stringify(cur.audio) === JSON.stringify(patch.audio)
        ) {
          return;
        }
        patchSnap(patch);
      });
      const offs = [
        player.addListener('stateChanged', (e) => {
          patchSnap({
            state: e.state,
            positionUs: e.positionUs,
          });
          refresher.request(true);
        }),
        player.addListener('progress', (e) => {
          const prevEdgeUs = snapRef.current?.liveEdgeUs ?? null;
          edgeRef.current =
            e.liveEdgeUs != null
              ? {
                  atMs: Number.isFinite(e.nativeTimestampMs)
                    ? e.nativeTimestampMs
                    : Date.now(),
                  growing: prevEdgeUs != null && e.liveEdgeUs > prevEdgeUs,
                }
              : null;
          patchSnap(
            {
              positionUs: e.positionUs,
              seekableRange: e.seekableRange,
              liveEdgeUs: e.liveEdgeUs,
            },
            e.nativeTimestampMs
          );
          refresher.request();
        }),
        player.addListener('firstFrameRendered', (e) => {
          patchSnap({ positionUs: e.positionUs });
          refresher.request(true);
        }),
        player.addListener('seekCompleted', (e) => {
          if (e.result?.actualUs != null) {
            patchSnap({ positionUs: e.result.actualUs });
          }
          refresher.request(true);
        }),
        player.addListener('ended', () => {
          patchSnap({ state: 'ended' });
          refresher.request(true);
        }),
      ];
      // The view may have attached after the initial snapshot was taken.
      refresher.request(true);
      ensureTicking();
      return () => {
        active = false;
        frame?.cancel();
        frame = null;
        refresher.dispose();
        for (const off of offs) off();
      };
    },
    [player, smoothPosition]
  );

  return useSyncExternalStore(
    subscribe,
    () =>
      snapshotForStatusHook(
        snapRef.current,
        nativeTsRef.current,
        nowRef.current,
        smoothPosition,
        cacheRef.current,
        edgeRef.current
      ),
    () => snapRef.current
  );
}

export function useVideoPreviewProgress(player: VideoPreviewPlayer | null): {
  positionUs: number;
  durationUs: number | null;
} {
  const snap = useVideoPreviewStatus(player);
  return {
    positionUs: snap?.positionUs ?? 0,
    durationUs: snap?.durationUs ?? null,
  };
}
