import { useCallback, useEffect, useRef, useState } from 'react';
import {
  Platform,
  ScrollView,
  StyleSheet,
  Text,
  TouchableOpacity,
  View,
} from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import {
  clearPipelineAudioRoutePreference,
  getPipelineAudioSessionState,
  listAvailableInputDevices,
  setPipelineAudioRoutePreference,
  subscribeAudioInputDevicesChanged,
  type PipelineAudioDeviceInfo,
} from 'react-native-sherpa-onnx/audio';
import {
  createEmptyLiveAudioBuffer,
  getLiveAudioBufferSamplesSlice,
  getMicCaptureState,
  refreshLiveAudioBufferInfo,
  releasePipelineAudioBuffer,
  pauseMicToLiveAudioBuffer,
  resumeMicToLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  type LiveAudioBufferRef,
} from 'react-native-sherpa-onnx/audiobuffer';

type LevelStats = { rmsDb: number; peak: number; samples: number };

type PhaseResult = {
  phase: string;
  inputId: string | null;
  inputName: string | null;
  inputKind: string | null;
  rmsDb: number;
  peak: number;
  samplesGained: number;
  /** The capture was paused (input_lost) right after this input was picked. */
  pausedAfterSelect?: boolean;
  pauseReason?: string | null;
  /** Preferred input id the session reports after the phase (null = default). */
  preferredAfter?: string | null;
};

const sleep = (ms: number) => new Promise<void>((r) => setTimeout(r, ms));

function stats(samples: Float32Array): LevelStats {
  let sum = 0;
  let peak = 0;
  for (let i = 0; i < samples.length; i++) {
    const v = samples[i] ?? 0;
    sum += v * v;
    const a = Math.abs(v);
    if (a > peak) peak = a;
  }
  const rms = samples.length ? Math.sqrt(sum / samples.length) : 0;
  return {
    rmsDb: rms > 0 ? 20 * Math.log10(rms) : -120,
    peak,
    samples: samples.length,
  };
}

export default function MicInputRoutingScreen() {
  const [devices, setDevices] = useState<PipelineAudioDeviceInfo[]>([]);
  const [preferredId, setPreferredId] = useState<string | null>(null);
  const [recording, setRecording] = useState(false);
  const [paused, setPaused] = useState(false);
  const [level, setLevel] = useState<LevelStats | null>(null);
  const [totalSamples, setTotalSamples] = useState(0);
  const [log, setLog] = useState<string[]>([]);
  const [autoResult, setAutoResult] = useState<string | null>(null);

  const refRef = useRef<LiveAudioBufferRef | null>(null);
  const pollRef = useRef<ReturnType<typeof setInterval> | null>(null);
  const errorCountRef = useRef(0);
  const eventCountRef = useRef({ inputChanged: 0, interrupted: 0 });
  const lastInputRef = useRef<{
    id: string;
    name: string;
    kind: string;
  } | null>(null);

  const addLog = useCallback((line: string) => {
    const text = `${new Date().toISOString().slice(11, 23)} ${line}`;
    console.log(`[MicRouting] ${line}`);
    setLog((prev) => [text, ...prev].slice(0, 60));
  }, []);

  const refreshDevices = useCallback(async () => {
    try {
      const list = await listAvailableInputDevices();
      setDevices(list);
      addLog(
        `inputs: ${list
          .map((d) => `${d.name}[${d.kind}]${d.selected ? '*' : ''}`)
          .join(', ')}`
      );
      return list;
    } catch (e) {
      addLog(`list failed: ${(e as Error).message}`);
      return [];
    }
  }, [addLog]);

  useEffect(() => {
    refreshDevices();
    const unsubscribe = subscribeAudioInputDevicesChanged((list) => {
      setDevices(list);
      addLog(
        `inputsChanged: ${list.map((d) => `${d.name}[${d.kind}]`).join(', ')}`
      );
    });
    return () => {
      unsubscribe();
    };
  }, [addLog, refreshDevices]);

  const stopPolling = useCallback(() => {
    if (pollRef.current) clearInterval(pollRef.current);
    pollRef.current = null;
  }, []);

  const readLevel = useCallback(async (): Promise<LevelStats | null> => {
    const ref = refRef.current;
    if (!ref) return null;
    try {
      const info = await refreshLiveAudioBufferInfo(ref.bufferId);
      setTotalSamples(info.totalSamplesWritten ?? 0);
      const window = Math.min(8000, info.numSamples);
      if (window <= 0) return null;
      const s = stats(
        getLiveAudioBufferSamplesSlice(
          ref.bufferId,
          info.numSamples - window,
          window
        )
      );
      setLevel(s);
      return s;
    } catch {
      return null;
    }
  }, []);

  const start = useCallback(async () => {
    errorCountRef.current = 0;
    eventCountRef.current = { inputChanged: 0, interrupted: 0 };
    const ref = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      onMicInputChanged: (e) => {
        eventCountRef.current.inputChanged++;
        lastInputRef.current = e.input;
        addLog(
          `micInputChanged ${e.reason}: ${
            e.input ? `${e.input.name} [${e.input.kind}] ${e.input.id}` : 'none'
          }`
        );
      },
      onMicPaused: (e) => {
        eventCountRef.current.interrupted++;
        setPaused(true);
        addLog(`micPaused: ${e.reason}`);
      },
      onMicResumed: () => {
        setPaused(false);
        addLog('micResumed');
      },
      onMicInterruptionEnded: (e) =>
        addLog(`micInterruptionEnded shouldResume=${e.shouldResume}`),
      onError: (e) => {
        errorCountRef.current++;
        addLog(`ERROR ${e.code ?? '-'}: ${e.message}`);
      },
    });
    refRef.current = ref;
    try {
      await startMicToLiveAudioBuffer(ref);
    } catch (e) {
      addLog(`start failed: ${(e as Error).message}`);
      await releasePipelineAudioBuffer(ref);
      refRef.current = null;
      throw e;
    }
    setRecording(true);
    setPaused(false);
    addLog('recording started');
    stopPolling();
    pollRef.current = setInterval(() => {
      readLevel();
    }, 500);
  }, [addLog, readLevel, stopPolling]);

  const stop = useCallback(async () => {
    stopPolling();
    try {
      await stopMicToLiveAudioBuffer();
    } catch (e) {
      addLog(`stop failed: ${(e as Error).message}`);
    }
    const ref = refRef.current;
    if (ref) {
      const info = await refreshLiveAudioBufferInfo(ref.bufferId).catch(
        () => null
      );
      addLog(`stopped, ${info?.totalSamplesWritten ?? '?'} samples recorded`);
      await releasePipelineAudioBuffer(ref).catch(() => undefined);
      refRef.current = null;
    }
    setRecording(false);
    setPaused(false);
  }, [addLog, stopPolling]);

  const pause = useCallback(async () => {
    try {
      await pauseMicToLiveAudioBuffer();
    } catch (e) {
      addLog(`pause failed: ${(e as Error).message}`);
    }
  }, [addLog]);

  const resume = useCallback(async () => {
    try {
      await resumeMicToLiveAudioBuffer();
      setPaused(false);
    } catch (e) {
      addLog(`resume failed: ${(e as Error).message}`);
    }
  }, [addLog]);

  const select = useCallback(
    async (id: string | null) => {
      try {
        if (id === null) {
          await clearPipelineAudioRoutePreference();
        } else {
          await setPipelineAudioRoutePreference({ inputDeviceId: id });
        }
        setPreferredId(id);
        addLog(`selected input: ${id ?? 'system default'}`);
      } catch (e) {
        addLog(`select failed: ${(e as Error).message}`);
      }
    },
    [addLog]
  );

  // Records on every selectable input in turn and back to the first, without stopping, and
  // prints the numbers (the screen and one `MIC_ROUTING_RESULT` log line).
  const runSwitchTest = useCallback(async () => {
    setAutoResult('running...');
    const list = await refreshDevices();
    const selectable = list.filter((d) => d.canSelect);
    const phases: PhaseResult[] = [];
    let order: PipelineAudioDeviceInfo[] = [];
    const startedAt = Date.now();
    try {
      await start();
      await sleep(3000);
      // The input in use once the capture runs (the route can differ from the list before it).
      const state = await getPipelineAudioSessionState();
      const first =
        selectable.find((d) => d.id === state.currentInputDeviceId) ??
        selectable.find((d) => d.selected) ??
        selectable[0];
      order = first
        ? [first, ...selectable.filter((d) => d.id !== first.id), first]
        : [];
      lastInputRef.current = first
        ? { id: first.id, name: first.name, kind: first.kind }
        : null;
      let before = (await readLevel())?.samples ?? 0;
      let prevTotal = 0;
      const record = async (
        label: string,
        d: PipelineAudioDeviceInfo | null,
        pausedAfterSelect?: boolean,
        pauseReason?: string | null
      ) => {
        await sleep(4000);
        const ref = refRef.current;
        const info = ref
          ? await refreshLiveAudioBufferInfo(ref.bufferId)
          : null;
        const s = await readLevel();
        const total = info?.totalSamplesWritten ?? 0;
        phases.push({
          phase: label,
          inputId: lastInputRef.current?.id ?? d?.id ?? null,
          inputName: lastInputRef.current?.name ?? d?.name ?? null,
          inputKind: lastInputRef.current?.kind ?? d?.kind ?? null,
          rmsDb: Math.round((s?.rmsDb ?? -120) * 10) / 10,
          peak: Math.round((s?.peak ?? 0) * 10000) / 10000,
          samplesGained: total - prevTotal,
          ...(pausedAfterSelect != null
            ? {
                pausedAfterSelect,
                pauseReason: pauseReason ?? null,
                preferredAfter:
                  (await getPipelineAudioSessionState().catch(() => null))
                    ?.preferredInputDeviceId ?? null,
              }
            : {}),
        });
        prevTotal = total;
        before = s?.samples ?? before;
      };
      const base = await refreshLiveAudioBufferInfo(refRef.current!.bufferId);
      prevTotal = base.totalSamplesWritten ?? 0;
      await record('initial', first ?? null);
      for (let i = 1; i < order.length; i++) {
        const d = order[i]!;
        await select(d.id);
        await sleep(2000);
        // A dead input pauses the capture (input_lost); resume to see whether the
        // recording still gets audio on what is selected afterwards.
        const cap = await getMicCaptureState().catch(() => null);
        const wasPaused = cap?.state === 'paused';
        if (wasPaused) {
          lastInputRef.current = { id: d.id, name: d.name, kind: d.kind };
          await resumeMicToLiveAudioBuffer().catch(() => undefined);
          setPaused(false);
        }
        await record(
          `switch ${i}: ${d.name}`,
          d,
          wasPaused,
          cap?.pauseReason ?? null
        );
      }
    } catch (e) {
      addLog(`switch test failed: ${(e as Error).message}`);
    }
    const state = await getPipelineAudioSessionState().catch(() => null);
    const summary = {
      durationMs: Date.now() - startedAt,
      devices: list.map((d) => `${d.name}[${d.kind}]`),
      phases,
      inputChangedEvents: eventCountRef.current.inputChanged,
      errors: errorCountRef.current,
      interrupted: eventCountRef.current.interrupted,
      stillRecording: refRef.current != null,
      sessionProfile: state?.profile ?? null,
    };
    await stop();
    await select(null);
    const text = JSON.stringify(summary);
    console.log(`MIC_ROUTING_RESULT ${text}`);
    setAutoResult(JSON.stringify(summary, null, 1));
  }, [addLog, readLevel, refreshDevices, select, start, stop]);

  useEffect(
    () => () => {
      stopPolling();
      if (refRef.current) {
        stopMicToLiveAudioBuffer().catch(() => undefined);
        releasePipelineAudioBuffer(refRef.current).catch(() => undefined);
      }
    },
    [stopPolling]
  );

  return (
    <SafeAreaView style={styles.root} edges={['bottom']}>
      <ScrollView contentContainerStyle={styles.content}>
        <Text style={styles.h}>Microphone input routing ({Platform.OS})</Text>
        <Text style={styles.p}>
          Pick an input before or during a recording. The recording goes on in
          the same buffer; changes show up in the event log.
        </Text>

        <View style={styles.row}>
          {!recording ? (
            <TouchableOpacity
              style={styles.btn}
              accessibilityLabel="Start recording"
              onPress={() => start().catch(() => undefined)}
            >
              <Text style={styles.btnText}>Start recording</Text>
            </TouchableOpacity>
          ) : (
            <TouchableOpacity
              style={styles.btn}
              accessibilityLabel="Stop recording"
              onPress={stop}
            >
              <Text style={styles.btnText}>Stop recording</Text>
            </TouchableOpacity>
          )}
          <TouchableOpacity
            style={[styles.btn, !recording && styles.btnOff]}
            accessibilityLabel={paused ? 'Resume recording' : 'Pause recording'}
            disabled={!recording}
            onPress={paused ? resume : pause}
          >
            <Text style={styles.btnText}>{paused ? 'Resume' : 'Pause'}</Text>
          </TouchableOpacity>
        </View>
        <View style={styles.row}>
          <TouchableOpacity
            style={styles.btn}
            accessibilityLabel="Run switch test"
            disabled={recording}
            onPress={runSwitchTest}
          >
            <Text style={styles.btnText}>Run switch test</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={styles.btn}
            accessibilityLabel="Refresh inputs"
            onPress={refreshDevices}
          >
            <Text style={styles.btnText}>Refresh inputs</Text>
          </TouchableOpacity>
        </View>

        <Text style={styles.h2}>
          {recording ? (paused ? 'Paused' : 'Recording') : 'Idle'}
          {level
            ? `  ${level.rmsDb.toFixed(1)} dBFS  peak ${level.peak.toFixed(4)}`
            : ''}
          {recording ? `  ${totalSamples} samples` : ''}
        </Text>

        <Text style={styles.h2}>Inputs</Text>
        <TouchableOpacity
          style={[styles.dev, preferredId === null && styles.devOn]}
          onPress={() => select(null)}
        >
          <Text style={styles.devText}>System default</Text>
        </TouchableOpacity>
        {devices.map((d) => (
          <TouchableOpacity
            key={d.id}
            style={[
              styles.dev,
              (preferredId === d.id || (preferredId === null && d.selected)) &&
                styles.devOn,
            ]}
            accessibilityLabel={`Input ${d.name}`}
            disabled={!d.canSelect}
            onPress={() => select(d.id)}
          >
            <Text style={styles.devText}>
              {d.name} [{d.kind}]{d.selected ? ' (active)' : ''}
            </Text>
          </TouchableOpacity>
        ))}

        {autoResult ? (
          <>
            <Text style={styles.h2}>Switch test</Text>
            <Text style={styles.mono}>{autoResult}</Text>
          </>
        ) : null}

        <Text style={styles.h2}>Events</Text>
        {log.map((l, i) => (
          <Text key={`${i}-${l}`} style={styles.mono}>
            {l}
          </Text>
        ))}
      </ScrollView>
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  root: { flex: 1, backgroundColor: '#fff' },
  content: { padding: 16, gap: 8 },
  h: { fontSize: 18, fontWeight: '600' },
  h2: { fontSize: 15, fontWeight: '600', marginTop: 8 },
  p: { fontSize: 13, color: '#444' },
  row: { flexDirection: 'row', gap: 8 },
  btn: {
    flex: 1,
    backgroundColor: '#2563eb',
    paddingVertical: 10,
    borderRadius: 8,
    alignItems: 'center',
  },
  btnOff: { opacity: 0.4 },
  btnText: { color: '#fff', fontWeight: '600' },
  dev: {
    borderWidth: 1,
    borderColor: '#cbd5e1',
    borderRadius: 8,
    padding: 10,
  },
  devOn: { borderColor: '#2563eb', backgroundColor: '#eff6ff' },
  devText: { fontSize: 14 },
  mono: {
    fontFamily: Platform.OS === 'ios' ? 'Menlo' : 'monospace',
    fontSize: 11,
  },
});
