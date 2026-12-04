import {
  View,
  Text,
  SectionList,
  TouchableOpacity,
  StyleSheet,
} from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import { Ionicons } from '@react-native-vector-icons/ionicons';
import type { ComponentProps } from 'react';
import { StatusBar } from 'react-native';
import type { NativeStackNavigationProp } from '@react-navigation/native-stack';
import type { RootStackParamList, Feature } from '../../types/navigation';
import { ScreenIntroModal } from '../../components/ScreenIntroModal';

type HomeFeature = Feature & { sectionTitle: string };

const SECTION_ORDER = [
  'Download & Models',
  'Speech Recognition',
  'Speech Synthesis',
  'Vision',
  'Documents (EPUB, MOBI, PDF, …)',
  'Pipelines & Demos',
  'Alignment & Subtitles',
  'Speech Enhancement',
  'Voice Activity',
  'Punctuation',
  'Speakers',
  'Source Separation',
  'Debug',
] as const;

const FEATURES: HomeFeature[] = [
  {
    id: 'download_showcase',
    sectionTitle: 'Download & Models',
    title: 'Download Manager',
    description:
      'Try the download manager and download models for each feature screen: pause, resume, and clear partial installs',
    icon: 'cloud-download-outline',
    screen: 'DownloadShowcase',
    implemented: true,
  },
  {
    id: 'lexicons',
    sectionTitle: 'Download & Models',
    title: 'Lexicons',
    description:
      'List the lexicon catalog, download a lexicon and use it when a TTS model starts',
    icon: 'language-outline',
    screen: 'Lexicons',
    implemented: true,
  },
  {
    id: 'stt',
    sectionTitle: 'Speech Recognition',
    title: 'Speech-to-Text',
    description: 'Convert speech to text using offline models',
    icon: 'mic',
    screen: 'STT',
    implemented: true,
  },
  {
    id: 'tts',
    sectionTitle: 'Speech Synthesis',
    title: 'Text-to-Speech (Offline)',
    description: 'Batch synthesis from text (one-shot or segmented)',
    icon: 'volume-high',
    screen: 'TTS',
    implemented: true,
  },
  {
    id: 'stt_streaming',
    sectionTitle: 'Speech Recognition',
    title: 'Speech-to-Text (Streaming)',
    description:
      'Stream long audio files through LiveAudioBuffer and LiveTextBuffer to avoid offline decode OOM',
    icon: 'chatbubbles',
    screen: 'STTStreaming',
    implemented: true,
  },
  {
    id: 'tts_streaming',
    sectionTitle: 'Speech Synthesis',
    title: 'Text-to-Speech (Streaming)',
    description:
      'Use incremental TTS to start synthesis before the full prompt is built offline',
    icon: 'volume-medium',
    screen: 'TTSStreaming',
    implemented: true,
  },
  {
    id: 'ocr',
    sectionTitle: 'Vision',
    title: 'OCR',
    description:
      'Image or PDF → extract / recognize → text + spatial boxes (ocr + textLayer) on the page',
    icon: 'scan-outline',
    screen: 'OCR',
    implemented: true,
  },
  {
    id: 'video_preview',
    sectionTitle: 'Vision',
    title: 'Video Preview',
    description:
      'Play a bundled H.264 + AAC clip through OfflineVideoBuffer and VideoPreviewView',
    icon: 'play-circle-outline',
    screen: 'VideoPreview',
    implemented: true,
  },
  {
    id: 'composition',
    sectionTitle: 'Vision',
    title: 'Composition',
    description:
      'Export test harness: segments, blanks, overlay, rotated clip; composited still, report readouts, export matrix',
    icon: 'layers-outline',
    screen: 'Composition',
    implemented: true,
  },
  {
    id: 'audio_mix',
    sectionTitle: 'Pipelines & Demos',
    title: 'Audio mix',
    description:
      'Native mixer: duck, crossfade, mute, mono + stereo presets, live plan changes, render to file',
    icon: 'options-outline',
    screen: 'AudioMix',
    implemented: true,
  },
  {
    id: 'documents',
    sectionTitle: 'Documents (EPUB, MOBI, PDF, …)',
    title: 'Read aloud',
    description:
      'Extract EPUB/FB2/MOBI/PDF text, or OCR mixed EPUB/CBZ pages, then speak with offline TTS',
    icon: 'book-outline',
    screen: 'Documents',
    implemented: true,
  },
  {
    id: 'reader',
    sectionTitle: 'Documents (EPUB, MOBI, PDF, …)',
    title: 'Reader',
    description:
      'Read EPUB, FB2, MOBI, PDF, scans and comics in the native ReaderView: themes, pages, contents, search, notes as React Native views, OCR text for page images and read-aloud with highlights',
    icon: 'reader-outline',
    screen: 'Reader',
    implemented: true,
  },
  {
    id: 'offline_pipeline_showcase',
    sectionTitle: 'Pipelines & Demos',
    title: 'Offline Pipeline',
    description:
      'Batch audio → STT → TTS pipeline with optional segmentation for memory-safe processing of long audio',
    icon: 'layers-outline',
    screen: 'OfflinePipelineShowcase',
    implemented: true,
  },
  {
    id: 'live_pipeline_showcase',
    sectionTitle: 'Pipelines & Demos',
    title: 'Live Pipeline',
    description:
      'Real-time Mic/File → Streaming STT → Streaming TTS → Playback with event-driven segment forwarding',
    icon: 'git-compare',
    screen: 'LivePipelineShowcase',
    implemented: true,
  },
  {
    id: 'video_ocr_pipeline',
    sectionTitle: 'Pipelines & Demos',
    title: 'Video → OCR',
    description:
      'Preview a subtitled clip, sample frames into an ImageBuffer, then run OCR on every frame',
    icon: 'film-outline',
    screen: 'VideoOcrPipeline',
    implemented: true,
  },
  {
    id: 'fileio',
    sectionTitle: 'Pipelines & Demos',
    title: 'File I/O',
    description:
      'Audio, video, or image FileDestination sandbox: probe, decode, encode, codec policy',
    icon: 'folder-open-outline',
    screen: 'FileIO',
    implemented: true,
  },
  {
    id: 'audio_visualization',
    sectionTitle: 'Pipelines & Demos',
    title: 'Audio Visualization',
    description:
      'SDK supplies spectrum data (`levels` / `frames`); example UI renders Static, Animated, Heatmap, and pseudo-3D views',
    icon: 'bar-chart-outline',
    screen: 'AudioVisualization',
    implemented: true,
  },
  {
    id: 'generate_timestamp',
    sectionTitle: 'Alignment & Subtitles',
    title: 'Alignment (Subtitles/Timestamps)',
    description:
      'Use the alignment API to generate subtitle/timestamp segments from audio + transcript',
    icon: 'time',
    screen: 'GenerateTimestamp',
    implemented: true,
  },
  {
    id: 'enhancement',
    sectionTitle: 'Speech Enhancement',
    title: 'Speech Enhancement',
    description: 'Remove noise and improve audio quality (offline)',
    icon: 'options',
    screen: 'Enhancement',
    implemented: true,
  },
  {
    id: 'enhancement_streaming',
    sectionTitle: 'Speech Enhancement',
    title: 'Speech Enhancement (Streaming)',
    description:
      'Stream files through live buffers to avoid offline OOM on very long audio',
    icon: 'swap-horizontal',
    screen: 'EnhancementStreaming',
    implemented: true,
  },
  {
    id: 'mic_input_routing',
    sectionTitle: 'Voice Activity',
    title: 'Microphone Input Routing',
    description:
      'List and pick the mic input (built-in, Bluetooth, wired), switch while recording, watch input and interruption events',
    icon: 'mic-outline',
    screen: 'MicInputRouting',
    implemented: true,
  },
  {
    id: 'vad',
    sectionTitle: 'Voice Activity',
    title: 'Voice Activity Detection',
    description: 'Detect voice activity in audio streams',
    icon: 'stats-chart',
    screen: 'VAD',
    implemented: true,
  },
  {
    id: 'keyword_spotting',
    sectionTitle: 'Voice Activity',
    title: 'Keyword Spotting (KWS)',
    description:
      'Developer lab for streaming wake-word: keywords.txt / textarea, mic + file ingest, hit HUD',
    icon: 'radio-outline',
    screen: 'KeywordSpotting',
    implemented: true,
  },
  {
    id: 'audio_tagging',
    sectionTitle: 'Voice Activity',
    title: 'Audio Tagging',
    description:
      'Sound-event tagging: oneshot / segmented / live overload with top-K HUD',
    icon: 'musical-notes-outline',
    screen: 'AudioTagging',
    implemented: true,
  },
  {
    id: 'segmentation_showcase',
    sectionTitle: 'Pipelines & Demos',
    title: 'Segmentation Showcase',
    description:
      'Experiment with text and audio segmentation policies. Control segment boundaries with configurable parameters.',
    icon: 'cut',
    screen: 'SegmentationShowcase',
    implemented: true,
  },
  {
    id: 'punctuation',
    sectionTitle: 'Punctuation',
    title: 'Punctuation',
    description:
      'Offline CT-Transformer: plain text in, punctuated text out (buffers)',
    icon: 'text-outline',
    screen: 'Punctuation',
    implemented: true,
  },
  {
    id: 'punctuation_streaming',
    sectionTitle: 'Punctuation',
    title: 'Punctuation Streaming',
    description: 'Online CNN-BiLSTM over LiveTextBuffer in/out',
    icon: 'chatbubbles-outline',
    screen: 'PunctuationStreaming',
    implemented: true,
  },
  {
    id: 'diarization',
    sectionTitle: 'Speakers',
    title: 'Speaker Diarization',
    description: 'Identify who spoke when in audio',
    icon: 'people',
    screen: 'Diarization',
    implemented: true,
  },
  {
    id: 'diarization_streaming',
    sectionTitle: 'Speakers',
    title: 'Speaker Diarization (Streaming)',
    description:
      'Identify who spoke when in real-time audio streams (NeMo Sortformer)',
    icon: 'people-circle-outline',
    screen: 'DiarizationStreaming',
    implemented: true,
  },
  {
    id: 'speaker_identification',
    sectionTitle: 'Speakers',
    title: 'Speaker Identification',
    description: 'Enroll / identify / label — offline batch + live overload',
    icon: 'person',
    screen: 'SpeakerIdentification',
    implemented: true,
  },
  {
    id: 'language_identification',
    sectionTitle: 'Speakers',
    title: 'Language identification (SLID)',
    description:
      'Whisper multilingual — oneshot, segmented code-switching, live overload',
    icon: 'language',
    screen: 'LanguageIdentification',
    implemented: true,
  },
  {
    id: 'separation',
    sectionTitle: 'Source Separation',
    title: 'Source Separation',
    description: 'Offline batch + live overload (vocals / accompaniment)',
    icon: 'musical-notes',
    screen: 'Separation',
    implemented: true,
  },
];

const FEATURE_SECTIONS = SECTION_ORDER.map((title) => ({
  title,
  data: FEATURES.filter((f) => f.sectionTitle === title),
})).filter((s) => s.data.length > 0);

type Props = {
  navigation: NativeStackNavigationProp<RootStackParamList, 'Home'>;
};

export default function HomeScreen({ navigation }: Props) {
  const renderFeatureCard = ({ item }: { item: HomeFeature }) => (
    <TouchableOpacity
      style={[styles.card, !item.implemented && styles.cardDisabled]}
      onPress={() => navigation.navigate(item.screen as never)}
      activeOpacity={0.7}
    >
      <View style={styles.cardContent}>
        <Ionicons
          name={item.icon as ComponentProps<typeof Ionicons>['name']}
          size={36}
          style={styles.icon}
        />
        <View style={styles.textContainer}>
          <View style={styles.titleRow}>
            <Text
              style={[styles.title, !item.implemented && styles.textDisabled]}
            >
              {item.title}
            </Text>
            {!item.implemented && (
              <View style={styles.badge}>
                <Text style={styles.badgeText}>Coming Soon</Text>
              </View>
            )}
          </View>
          <Text
            style={[
              styles.description,
              !item.implemented && styles.textDisabled,
            ]}
          >
            {item.description}
          </Text>
        </View>
        <Text style={styles.chevron}>›</Text>
      </View>
    </TouchableOpacity>
  );

  return (
    <SafeAreaView style={styles.container} edges={['top', 'left', 'right']}>
      <StatusBar backgroundColor="#FFFFFF" barStyle="dark-content" />
      <View style={styles.header}>
        <View style={styles.headerRow}>
          <Text style={styles.headerTitle}>Sherpa ONNX Example</Text>
          <View style={styles.headerActions}>
            <TouchableOpacity
              style={styles.settingsButton}
              onPress={() => navigation.navigate('Settings')}
              activeOpacity={0.7}
            >
              <Ionicons name="settings-outline" size={22} color="#007AFF" />
            </TouchableOpacity>
          </View>
        </View>
        <Text style={styles.headerSubtitle}>
          Offline speech processing on device
        </Text>
      </View>
      <View style={styles.body}>
        <SectionList
          sections={FEATURE_SECTIONS}
          renderItem={renderFeatureCard}
          renderSectionHeader={({ section: { title } }) => (
            <Text style={styles.sectionHeading}>{title}</Text>
          )}
          keyExtractor={(item) => item.id}
          contentContainerStyle={styles.listContent}
          showsVerticalScrollIndicator={false}
          stickySectionHeadersEnabled={false}
        />
      </View>
      <ScreenIntroModal screenId="Home" />
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  container: {
    flex: 1,
    backgroundColor: '#F2F2F7',
  },
  body: {
    flex: 1,
  },
  header: {
    paddingHorizontal: 20,
    paddingTop: 20,
    paddingBottom: 16,
    backgroundColor: '#FFFFFF',
    borderBottomWidth: 1,
    borderBottomColor: '#E5E5EA',
  },
  headerRow: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
  },
  headerActions: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 8,
  },
  headerTitle: {
    fontSize: 28,
    fontWeight: 'bold',
    color: '#000000',
    marginBottom: 4,
  },
  settingsButton: {
    width: 36,
    height: 36,
    borderRadius: 18,
    alignItems: 'center',
    justifyContent: 'center',
  },
  headerSubtitle: {
    fontSize: 14,
    color: '#8E8E93',
  },
  listContent: {
    paddingTop: 8,
    paddingHorizontal: 16,
    paddingBottom: 32,
  },
  sectionHeading: {
    fontSize: 13,
    fontWeight: '600',
    color: '#6D6D70',
    textTransform: 'uppercase',
    letterSpacing: 0.6,
    marginTop: 16,
    marginBottom: 8,
    paddingHorizontal: 4,
  },
  card: {
    backgroundColor: '#FFFFFF',
    borderRadius: 12,
    marginBottom: 12,
    shadowColor: '#000',
    shadowOffset: { width: 0, height: 2 },
    shadowOpacity: 0.08,
    shadowRadius: 4,
    elevation: 3,
  },
  cardDisabled: {
    opacity: 0.65,
  },
  cardContent: {
    flexDirection: 'row',
    alignItems: 'center',
    padding: 16,
  },
  icon: {
    marginRight: 16,
  },
  textContainer: {
    flex: 1,
  },
  titleRow: {
    flexDirection: 'row',
    alignItems: 'center',
    marginBottom: 4,
  },
  title: {
    fontSize: 17,
    fontWeight: '600',
    color: '#000000',
    marginRight: 8,
  },
  textDisabled: {
    color: '#C7C7CC',
  },
  description: {
    fontSize: 14,
    color: '#8E8E93',
    lineHeight: 18,
  },
  badge: {
    backgroundColor: '#FF9500',
    paddingHorizontal: 8,
    paddingVertical: 3,
    borderRadius: 8,
  },
  badgeText: {
    fontSize: 11,
    fontWeight: '600',
    color: '#FFFFFF',
  },
  chevron: {
    fontSize: 28,
    color: '#C7C7CC',
    marginLeft: 8,
  },
});
