import { useCallback, useEffect, useState } from 'react';
import {
  ActivityIndicator,
  Platform,
  ScrollView,
  Settings,
  StyleSheet,
  Text,
  TextInput,
  TouchableOpacity,
  View,
} from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import { DocumentDirectoryPath } from '@dr.pogodin/react-native-fs';
import {
  ModelCategory,
  configureSource,
  deleteLexicon,
  downloadLexicon,
  ensureModel,
  getLexiconPath,
  listDownloadedLexicons,
  refreshLexicons,
  refreshModels,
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

/**
 * iOS launch argument `-lexiconAutoRun en` opens this screen with the English preset and
 * runs every step once, for automated checks without UI input.
 */
export const LEXICON_AUTO_RUN: boolean =
  Platform.OS === 'ios' && Settings.get('lexiconAutoRun') === 'en';

const EN_MODEL = `${DocumentDirectoryPath}/lexicon-test/vits-piper-en_US-lessac-low`;
const EN_TEXT = 'Hello world, this is a test of the lexicon.';

/** Release API of a machine reached over `adb reverse`, for a device without network. */
const MIRROR_BASE_URL = 'http://127.0.0.1:8765/repos/k2-fsa/sherpa-onnx';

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
    LEXICON_AUTO_RUN ? EN_MODEL : 'vits-piper-vi_VN-25hours_single-low-int8'
  );
  const [lexiconFile, setLexiconFile] = useState(
    LEXICON_AUTO_RUN ? 'lexicon-en-us.txt' : 'lexicon-vi.txt'
  );
  const [text, setText] = useState(
    LEXICON_AUTO_RUN ? EN_TEXT : 'Xin chào các bạn, hôm nay trời đẹp quá.'
  );
  const [running, setRunning] = useState(false);
  const [lines, setLines] = useState<string[]>([]);

  const log = useCallback((line: string) => {
    console.log(`${TAG} ${line}`);
    setLines((prev) => [...prev, line]);
  }, []);

  const stepCatalog = useCallback(async () => {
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
    }
  }, [log]);

  const stepDownload = useCallback(async () => {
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

  const stepTts = useCallback(async () => {
    let engine: TtsEngine | null = null;
    try {
      let modelDir = model;
      if (!model.startsWith('/')) {
        await refreshModels(ModelCategory.Tts);
        const ensured = await ensureModel(ModelCategory.Tts, model);
        modelDir = ensured.localPath;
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
      log(
        `WITH_LEXICON init ok acceptsText=${
          engine.acceptsText
        } ${await generateSamples(engine, text)}`
      );
      await engine.destroy();
      engine = null;

      engine = await createTts({ modelSource: source, numThreads: 2 });
      log(
        `WITHOUT_LEXICON init ok acceptsText=${
          engine.acceptsText
        } ${await generateSamples(engine, text)}`
      );
    } catch (e) {
      log(`tts error ${(e as { code?: string }).code ?? ''} ${String(e)}`);
    } finally {
      await engine?.destroy().catch(() => {});
    }
  }, [lexiconFile, log, model, text]);

  const wrap = useCallback(
    (steps: Array<() => Promise<void>>) => async () => {
      setRunning(true);
      try {
        for (const step of steps) await step();
      } finally {
        setRunning(false);
      }
    },
    []
  );

  useEffect(() => {
    if (LEXICON_AUTO_RUN) {
      wrap([stepCatalog, stepDownload, stepTts])().catch(() => {});
    }
    // Once, with the initial (preset) state.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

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
          <Button
            title="Preset vi"
            onPress={() => {
              setModel('vits-piper-vi_VN-25hours_single-low-int8');
              setLexiconFile('lexicon-vi.txt');
              setText('Xin chào các bạn, hôm nay trời đẹp quá.');
            }}
            disabled={running}
          />
          <Button
            title="Use mirror"
            onPress={() => {
              configureSource('github_k2_fsa', {
                baseUrl: MIRROR_BASE_URL,
              });
              log(`source base url ${MIRROR_BASE_URL}`);
            }}
            disabled={running}
          />
          <Button
            title="Preset en"
            onPress={() => {
              setModel(EN_MODEL);
              setLexiconFile('lexicon-en-us.txt');
              setText(EN_TEXT);
            }}
            disabled={running}
          />
        </View>
        <View style={styles.row}>
          <Button
            title="Catalog"
            onPress={wrap([stepCatalog])}
            disabled={running}
          />
          <Button
            title="Download"
            onPress={wrap([stepDownload])}
            disabled={running}
          />
          <Button title="Delete" onPress={runDelete} disabled={running} />
          <Button
            title="Run TTS"
            onPress={wrap([stepTts])}
            disabled={running}
          />
          <Button
            title="Run all"
            onPress={wrap([stepCatalog, stepDownload, stepTts])}
            disabled={running}
          />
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
