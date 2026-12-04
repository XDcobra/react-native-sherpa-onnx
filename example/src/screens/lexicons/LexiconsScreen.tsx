import { useCallback, useState } from 'react';
import {
  ActivityIndicator,
  ScrollView,
  StyleSheet,
  Text,
  TextInput,
  TouchableOpacity,
  View,
} from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import {
  ModelCategory,
  deleteLexicon,
  downloadLexicon,
  ensureModel,
  getLexiconPath,
  getModelPath,
  listDownloadedLexicons,
  refreshLexicons,
} from 'react-native-sherpa-onnx/download';
import { createTts, type TtsEngine } from 'react-native-sherpa-onnx/tts';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  createEmptyOfflineAudioBuffer,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const TAG = '[LexiconTest]';

/** Prints the numbers only; the audio is never played. */
async function generateSamples(
  engine: TtsEngine,
  text: string
): Promise<string> {
  const sampleRate = await engine.getSampleRate();
  const textBuf = await createOfflineTextBufferFromText(text);
  const audioBuf = await createEmptyOfflineAudioBuffer(sampleRate);
  try {
    await engine.synthesize(textBuf, audioBuf);
    const info = await getPipelineAudioBufferInfo(audioBuf.bufferId);
    return `samples=${info.numSamples ?? 0} sampleRate=${info.sampleRate}`;
  } catch (e) {
    const code = (e as { code?: string }).code ?? 'ERROR';
    return `rejected code=${code}`;
  } finally {
    await releasePipelineTextBuffer(textBuf.bufferId).catch(() => {});
    await releasePipelineAudioBuffer(audioBuf.bufferId).catch(() => {});
  }
}

export default function LexiconsScreen() {
  const [model, setModel] = useState(
    'vits-piper-vi_VN-25hours_single-low-int8'
  );
  const [lexiconFile, setLexiconFile] = useState('lexicon-vi.txt');
  const [text, setText] = useState('Xin chào các bạn, hôm nay trời đẹp quá.');
  const [running, setRunning] = useState(false);
  const [lines, setLines] = useState<string[]>([]);

  const log = useCallback((line: string) => {
    console.log(`${TAG} ${line}`);
    setLines((prev) => [...prev, line]);
  }, []);

  const runCatalog = useCallback(async () => {
    setRunning(true);
    try {
      const list = await refreshLexicons({ forceRefresh: true });
      log(`catalog count=${list.length}`);
      for (const l of list) {
        log(
          `catalog ${l.fileName} id=${l.languageId} lang=${
            l.language ?? '-'
          } region=${l.region ?? '-'} bytes=${l.bytes ?? '?'} sha256=${(
            l.sha256 ?? ''
          ).slice(0, 12)}`
        );
      }
      const have = await listDownloadedLexicons();
      log(`downloaded ${have.map((d) => d.fileName).join(',') || '(none)'}`);
    } catch (e) {
      log(`catalog error ${(e as { code?: string }).code ?? ''} ${String(e)}`);
    } finally {
      setRunning(false);
    }
  }, [log]);

  const runDownload = useCallback(async () => {
    setRunning(true);
    try {
      let last = -1;
      const r = await downloadLexicon(lexiconFile, {
        onProgress: (p) => {
          const pct = Math.floor(p.percent / 25) * 25;
          if (pct !== last) {
            last = pct;
            log(`download ${lexiconFile} ${Math.round(p.percent)}%`);
          }
        },
      });
      log(`download ok downloaded=${r.downloaded} path=${r.path}`);
      try {
        await downloadLexicon('lexicon-does-not-exist.txt');
      } catch (e) {
        log(`download missing asset -> ${(e as { code?: string }).code}`);
      }
    } catch (e) {
      log(`download error ${(e as { code?: string }).code ?? ''} ${String(e)}`);
    } finally {
      setRunning(false);
    }
  }, [lexiconFile, log]);

  const runDelete = useCallback(async () => {
    setRunning(true);
    try {
      log(`delete ${lexiconFile} -> ${await deleteLexicon(lexiconFile)}`);
    } finally {
      setRunning(false);
    }
  }, [lexiconFile, log]);

  const runTts = useCallback(async () => {
    setRunning(true);
    let engine: TtsEngine | null = null;
    try {
      let modelDir = model;
      if (!model.startsWith('/')) {
        await ensureModel(ModelCategory.Tts, model);
        const p = await getModelPath(ModelCategory.Tts, model);
        if (!p) throw new Error('model path missing');
        modelDir = p;
      }
      log(`model dir ${modelDir}`);
      const source: FileSource = { kind: 'fs', path: modelDir };
      const lexPath = lexiconFile.startsWith('/')
        ? lexiconFile
        : await getLexiconPath(lexiconFile);
      if (!lexPath) throw new Error(`lexicon ${lexiconFile} is not downloaded`);

      engine = await createTts({
        modelSource: source,
        lexicon: { kind: 'fs', path: lexPath },
        numThreads: 2,
      });
      log(`WITH_LEXICON init ok ${await generateSamples(engine, text)}`);
      await engine.destroy();
      engine = null;

      engine = await createTts({ modelSource: source, numThreads: 2 });
      log(`WITHOUT_LEXICON init ok ${await generateSamples(engine, text)}`);
    } catch (e) {
      log(`tts error ${(e as { code?: string }).code ?? ''} ${String(e)}`);
    } finally {
      await engine?.destroy().catch(() => {});
      setRunning(false);
    }
  }, [lexiconFile, log, model, text]);

  return (
    <SafeAreaView style={styles.safe}>
      <ScrollView contentContainerStyle={styles.content}>
        <Text style={styles.label}>Model (catalog id or folder path)</Text>
        <TextInput
          style={styles.input}
          value={model}
          onChangeText={setModel}
          autoCapitalize="none"
          autoCorrect={false}
        />
        <Text style={styles.label}>Lexicon (catalog file name or path)</Text>
        <TextInput
          style={styles.input}
          value={lexiconFile}
          onChangeText={setLexiconFile}
          autoCapitalize="none"
          autoCorrect={false}
        />
        <Text style={styles.label}>Text</Text>
        <TextInput style={styles.input} value={text} onChangeText={setText} />
        <View style={styles.row}>
          <Button title="Catalog" onPress={runCatalog} disabled={running} />
          <Button title="Download" onPress={runDownload} disabled={running} />
          <Button title="Delete" onPress={runDelete} disabled={running} />
          <Button title="Run TTS" onPress={runTts} disabled={running} />
        </View>
        {running ? <ActivityIndicator /> : null}
        {lines.map((line, i) => (
          <Text key={i} style={styles.line}>
            {line}
          </Text>
        ))}
      </ScrollView>
    </SafeAreaView>
  );
}

function Button(props: {
  title: string;
  onPress: () => void;
  disabled: boolean;
}) {
  return (
    <TouchableOpacity
      accessibilityLabel={props.title}
      style={[styles.button, props.disabled && styles.buttonDisabled]}
      onPress={props.onPress}
      disabled={props.disabled}
    >
      <Text style={styles.buttonText}>{props.title}</Text>
    </TouchableOpacity>
  );
}

const styles = StyleSheet.create({
  safe: { flex: 1, backgroundColor: '#F2F2F7' },
  content: { padding: 16, paddingBottom: 32 },
  label: { fontSize: 12, color: '#8E8E93', marginTop: 8 },
  input: {
    borderWidth: 1,
    borderColor: '#E5E5EA',
    borderRadius: 10,
    padding: 10,
    backgroundColor: '#FFFFFF',
    color: '#000000',
  },
  row: { flexDirection: 'row', flexWrap: 'wrap', marginTop: 12, gap: 8 },
  button: {
    backgroundColor: '#007AFF',
    borderRadius: 10,
    paddingHorizontal: 14,
    paddingVertical: 10,
  },
  buttonDisabled: { opacity: 0.5 },
  buttonText: { color: '#FFFFFF', fontWeight: '600' },
  line: { fontSize: 12, color: '#000000', marginTop: 4 },
});
