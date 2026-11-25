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

/**
 * Live status of a preview player. Position, state and seekable range follow
 * the player events; frame counters, dropped frames, A/V offset, audio status
 * and `videoAttached` are refetched from the native snapshot on state changes,
 * seeks, first frame and on progress ticks (at most about 4 reads per second),
 * so they stay current while the preview plays and right after a view attaches.
 * Reads stop when the hook unmounts or `player` changes.
 */
export function useVideoPreviewStatus(
  player: VideoPreviewPlayer | null,
  options?: { smoothPosition?: boolean }
): VideoPreviewStatus | null {
  const smoothPosition = options?.smoothPosition === true;
  const snapRef = useRef<VideoPreviewStatus | null>(
    player?.initialStatus ?? null
  );
  const nativeTsRef = useRef(Date.now());
  const nowRef = useRef(nativeTsRef.current);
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
      const notify = () => {
        nowRef.current = Date.now();
        onStoreChange();
      };
      const patchSnap = (patch: Partial<VideoPreviewStatus>) => {
        if (!snapRef.current) return;
        snapRef.current = { ...snapRef.current, ...patch };
        nativeTsRef.current = Date.now();
        notify();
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
          patchSnap({
            positionUs: e.positionUs,
            seekableRange: e.seekableRange,
            liveEdgeUs: e.liveEdgeUs,
          });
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
      return () => {
        refresher.dispose();
        for (const off of offs) off();
      };
    },
    [player]
  );

  return useSyncExternalStore(
    subscribe,
    () =>
      snapshotForStatusHook(
        snapRef.current,
        nativeTsRef.current,
        nowRef.current,
        smoothPosition,
        cacheRef.current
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
