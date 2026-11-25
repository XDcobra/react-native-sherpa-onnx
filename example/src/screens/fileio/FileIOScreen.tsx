import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Alert,
  Image,
  Modal,
  Platform,
  Pressable,
  ScrollView,
  StyleSheet,
  Switch,
  Text,
  TextInput,
  View,
} from 'react-native';
import { unlink } from '@dr.pogodin/react-native-fs';
import { SafeAreaView } from 'react-native-safe-area-context';
import { Ionicons } from '@react-native-vector-icons/ionicons';
import type { AudioOutputFormat } from 'react-native-sherpa-onnx/audio';
import type { CodecPolicy } from 'react-native-sherpa-onnx/codec';
import type { FileDestination } from 'react-native-sherpa-onnx/fileio';
import type {
  VideoExportCodec,
  VideoExportContainer,
} from 'react-native-sherpa-onnx/videobuffer';
import type { ImageExportFormat } from 'react-native-sherpa-onnx/imagebuffer';
import { CODEC_ASSET_ENTRIES, type CodecAssetFormat } from '../../audioConfig';
import {
  VIDEO_CODEC_ASSET_ENTRIES,
  type VideoCodecSampleFormat,
} from '../../videoConfig';
import {
  IMAGE_CODEC_ASSET_ENTRIES,
  type ImageCodecSampleFormat,
} from '../../imageConfig';
import { describeFileSource } from '../../utils/fileSourceFromUri';
import {
  type AudioSourceChoice,
  type FileioInputChannelId,
  type FileioDecodedStill,
  type FileioInputSource,
  type FileioOperation,
  type FileioSampleSelection,
  FILEIO_IMAGE_OUTPUT_FORMATS,
  FILEIO_OUTPUT_FORMATS,
  FILEIO_VIDEO_EXPORT_CODECS,
  FILEIO_VIDEO_OUTPUT_FORMATS,
  fileioSampleMedia,
  runFileioImageEncode,
  listFileioInputChannels,
  pickFileioInputForChannel,
  resolveFileioInputSource,
  runFileioCopy,
  runFileioDecode,
  runFileioProbe,
  runFileioVideoEncode,
} from './fileioActions';
import {
  buildFileioBatchMatrix,
  describeFileioActiveInputSummary,
  runFileioBatch,
} from './fileioBatch';
import {
  FILEIO_EXPORT_PRESETS,
  type FileioExportPresetId,
} from './fileioExportPresets';
import {
  buildCanvas,
  CANVAS_BACKGROUNDS,
  CANVAS_FITS,
  CANVAS_PRESETS,
  type CanvasBackgroundId,
  type CanvasPresetId,
} from './canvasPresets';
import type { ExportVideoFit } from 'react-native-sherpa-onnx/videobuffer';
import { TEST_LUT_FILES } from '../../videoConfig';

type LutChoiceId = 'none' | 'warm' | 'logTo709';

/** E25: the bundled LUTs of the encode step. */
const LUT_CHOICES: {
  id: LutChoiceId;
  label: string;
  path?: string;
  inputSpace?: 'rec709' | 'source';
}[] = [
  { id: 'none', label: 'No LUT' },
  {
    id: 'warm',
    label: 'LUT: warm look (Rec.709)',
    path: TEST_LUT_FILES.warm,
    inputSpace: 'rec709',
  },
  {
    id: 'logTo709',
    label: 'LUT: log → 709 (source signal)',
    path: TEST_LUT_FILES.logTo709,
    inputSpace: 'source',
  },
];

const FILE_DESTINATION_OPTIONS: {
  kind: FileDestination['kind'];
  label: string;
  hint: string;
  platform: 'ios' | 'android' | 'both';
}[] = [
  {
    kind: 'fs',
    label: 'fs',
    hint: 'Absolute filesystem path',
    platform: 'both',
  },
  {
    kind: 'app',
    label: 'app',
    hint: 'App sandbox (base + relative path)',
    platform: 'both',
  },
  {
    kind: 'contentUri',
    label: 'contentUri',
    hint: 'Single content:// document',
    platform: 'android',
  },
  {
    kind: 'contentTree',
    label: 'contentTree',
    hint: 'SAF tree URI + filename + mime (Android)',
    platform: 'android',
  },
  {
    kind: 'securityScoped',
    label: 'securityScoped',
    hint: 'Security-scoped URL (typically iOS)',
    platform: 'ios',
  },
];

const OPERATIONS: { id: FileioOperation; label: string }[] = [
  { id: 'probe', label: 'Probe' },
  { id: 'decode', label: 'Decode' },
  { id: 'encode', label: 'Encode' },
];

const MEDIA_MODES: { id: 'audio' | 'video' | 'image'; label: string }[] = [
  { id: 'audio', label: 'Audio' },
  { id: 'video', label: 'Video' },
  { id: 'image', label: 'Image' },
];

const CODEC_POLICIES: { id: CodecPolicy; label: string }[] = [
  { id: 'preferHardware', label: 'preferHW' },
  { id: 'hardware', label: 'hardware' },
  { id: 'software', label: 'software' },
];

function formatLabel(format: string): string {
  return format.toUpperCase();
}

function platformBadgeLabel(platform: 'ios' | 'android' | 'both'): string {
  if (platform === 'both') {
    return 'iOS + Android';
  }
  return platform === 'ios' ? 'iOS' : 'Android';
}

function platformBadgeStyle(platform: 'ios' | 'android' | 'both') {
  if (platform === 'ios') {
    return styles.channelBadgePlatformIos;
  }
  if (platform === 'android') {
    return styles.channelBadgePlatformAndroid;
  }
  return styles.channelBadgePlatformBoth;
}

const DEFAULT_PAD_PACK = 'demo_codec_pack';

/** Longest-side presets for exportVideo / exportVideoFrame; 0 keeps the source size. */
const MAX_SIDE_PRESETS: { value: number; label: string }[] = [
  { value: 0, label: 'Off' },
  { value: 1280, label: '1280' },
  { value: 640, label: '640' },
  { value: 360, label: '360' },
];

export default function FileIOScreen() {
  const [destinationKind, setDestinationKind] =
    useState<FileDestination['kind']>('fs');
  const [destMenuOpen, setDestMenuOpen] = useState(false);
  const [formatMenuOpen, setFormatMenuOpen] = useState(false);
  const [videoFormatMenuOpen, setVideoFormatMenuOpen] = useState(false);
  const [videoCodecMenuOpen, setVideoCodecMenuOpen] = useState(false);
  const [imageFormatMenuOpen, setImageFormatMenuOpen] = useState(false);

  const [operation, setOperation] = useState<FileioOperation>('probe');
  const [mediaMode, setMediaMode] = useState<'audio' | 'video' | 'image'>(
    'audio'
  );
  const [codecPolicy, setCodecPolicy] = useState<CodecPolicy>('preferHardware');
  const [sample, setSample] = useState<FileioSampleSelection>({
    kind: 'codec',
    format: 'wav',
  });
  const [inputChannel, setInputChannel] = useState<FileioInputChannelId>(
    Platform.OS === 'android' ? 'app_apkAsset' : 'app_appBundle'
  );
  const [manualPick, setManualPick] = useState<FileioInputSource | null>(null);
  const [padPackName, setPadPackName] = useState(DEFAULT_PAD_PACK);
  const [inputSource, setInputSource] = useState<FileioInputSource | null>(
    null
  );
  const [inputResolveError, setInputResolveError] = useState<string | null>(
    null
  );
  const [resolvingInput, setResolvingInput] = useState(false);

  const [audioSource, setAudioSource] =
    useState<AudioSourceChoice>('liveAudioBuffer');
  const [outputFormat, setOutputFormat] = useState<AudioOutputFormat>('wav');
  const [videoOutputFormat, setVideoOutputFormat] =
    useState<VideoExportContainer>('mp4');
  const [videoExportCodec, setVideoExportCodec] =
    useState<VideoExportCodec>('h264');
  const [imageOutputFormat, setImageOutputFormat] =
    useState<ImageExportFormat>('jpeg');
  const [maxSide, setMaxSide] = useState(0);
  const [canvasPreset, setCanvasPreset] = useState<CanvasPresetId>('off');
  const [canvasFit, setCanvasFit] = useState<ExportVideoFit>('fill');
  const [canvasBackground, setCanvasBackground] =
    useState<CanvasBackgroundId>('blur');
  const [exportPreset, setExportPreset] =
    useState<FileioExportPresetId>('plain');
  const [keepHdr, setKeepHdr] = useState(false);
  const [lutChoice, setLutChoice] = useState<LutChoiceId>('none');
  const [keepChannels, setKeepChannels] = useState(false);
  const [videoStill, setVideoStill] = useState<FileioDecodedStill | null>(null);
  const videoStillRef = useRef<FileioDecodedStill | null>(null);

  const [batchAllAudioSamples, setBatchAllAudioSamples] = useState(false);
  const [batchAllVideoSamples, setBatchAllVideoSamples] = useState(false);
  const [batchAllImageSamples, setBatchAllImageSamples] = useState(false);
  const [batchAllChannels, setBatchAllChannels] = useState(false);

  const [busy, setBusy] = useState(false);
  const [resultText, setResultText] = useState(
    'Choose Audio, Video, or Image, a sample and FileSource channel, then run Probe, Decode, or Encode.'
  );

  const replaceVideoStill = useCallback((next: FileioDecodedStill | null) => {
    const prev = videoStillRef.current;
    videoStillRef.current = next;
    setVideoStill(next);
    if (prev && prev.path !== next?.path) {
      unlink(prev.path).catch(() => {});
    }
  }, []);

  useEffect(
    () => () => {
      const prev = videoStillRef.current;
      videoStillRef.current = null;
      if (prev) {
        unlink(prev.path).catch(() => {});
      }
    },
    []
  );

  const showResult = useCallback((text: string) => {
    console.log('[FileIO]', text);
    setResultText(text);
  }, []);

  const inputChannels = useMemo(() => listFileioInputChannels(), []);
  const activeChannelMeta = inputChannels.find((c) => c.id === inputChannel)!;

  useEffect(() => {
    let cancelled = false;

    const resolve = async () => {
      if (!activeChannelMeta.supported) {
        setInputSource(null);
        setInputResolveError(
          activeChannelMeta.unsupportedReason ?? 'Unsupported on this platform'
        );
        setResolvingInput(false);
        return;
      }

      if (!activeChannelMeta.automatic && !manualPick) {
        setInputSource(null);
        setInputResolveError(null);
        setResolvingInput(false);
        return;
      }

      setResolvingInput(true);
      setInputResolveError(null);
      try {
        const resolved = await resolveFileioInputSource({
          selection: sample,
          channelId: inputChannel,
          manualPick: manualPick ?? undefined,
          padPackName,
        });
        if (!cancelled) {
          setInputSource(resolved);
        }
      } catch (e: unknown) {
        if (!cancelled) {
          setInputSource(null);
          setInputResolveError(e instanceof Error ? e.message : String(e));
        }
      } finally {
        if (!cancelled) {
          setResolvingInput(false);
        }
      }
    };

    resolve();
    return () => {
      cancelled = true;
    };
  }, [
    sample,
    inputChannel,
    manualPick,
    padPackName,
    activeChannelMeta.supported,
    activeChannelMeta.automatic,
    activeChannelMeta.unsupportedReason,
  ]);

  const selectedDest = FILE_DESTINATION_OPTIONS.find(
    (o) => o.kind === destinationKind
  )!;

  const selectCodecSample = useCallback((format: CodecAssetFormat) => {
    setSample({ kind: 'codec', format });
  }, []);

  const selectLegacySample = useCallback(() => {
    setSample({ kind: 'legacy' });
  }, []);

  const selectVideoSample = useCallback((format: VideoCodecSampleFormat) => {
    setSample({ kind: 'video', format });
  }, []);

  const selectImageSample = useCallback((format: ImageCodecSampleFormat) => {
    setSample({ kind: 'image', format });
  }, []);

  const selectMediaMode = useCallback(
    (mode: 'audio' | 'video' | 'image') => {
      if (mode === mediaMode) {
        return;
      }
      setMediaMode(mode);
      if (mode === 'audio') {
        setBatchAllVideoSamples(false);
        setBatchAllImageSamples(false);
        if (fileioSampleMedia(sample) !== 'audio') {
          setSample({ kind: 'codec', format: 'wav' });
        }
      } else if (mode === 'video') {
        setBatchAllAudioSamples(false);
        setBatchAllImageSamples(false);
        if (fileioSampleMedia(sample) !== 'video') {
          setSample({ kind: 'video', format: 'mp4' });
        }
      } else {
        setBatchAllAudioSamples(false);
        setBatchAllVideoSamples(false);
        if (fileioSampleMedia(sample) !== 'image') {
          setSample({ kind: 'image', format: 'jpeg' });
        }
      }
    },
    [mediaMode, sample]
  );

  const selectInputChannel = useCallback(
    (id: FileioInputChannelId) => {
      setInputChannel(id);
      const meta = inputChannels.find((c) => c.id === id);
      if (meta?.automatic) {
        setManualPick(null);
      }
    },
    [inputChannels]
  );

  const pickInputForChannel = useCallback(async () => {
    if (inputChannel !== 'contentUri' && inputChannel !== 'securityScoped') {
      return;
    }
    try {
      const picked = await pickFileioInputForChannel(inputChannel);
      if (!picked) {
        return;
      }
      setManualPick(picked);
    } catch (e: unknown) {
      Alert.alert('Pick failed', e instanceof Error ? e.message : String(e));
    }
  }, [inputChannel]);

  const runPrimary = useCallback(async () => {
    const batchAllSamples =
      batchAllAudioSamples || batchAllVideoSamples || batchAllImageSamples;
    const isBatch = batchAllSamples || batchAllChannels;

    if (batchAllSamples && !batchAllChannels && !activeChannelMeta.automatic) {
      Alert.alert(
        'Batch all samples',
        'Requires an automatic FileSource channel (not Pick). Turn on “Run all channels” or select an automatic channel.'
      );
      return;
    }

    if (!isBatch && (!inputSource || resolvingInput)) {
      Alert.alert(
        'Input not ready',
        inputResolveError ??
          (activeChannelMeta.automatic
            ? 'Still preparing input…'
            : 'Choose a file for this FileSource channel.')
      );
      return;
    }

    setBusy(true);
    try {
      if (isBatch) {
        const { samples, channelIds } = buildFileioBatchMatrix({
          batchAllAudioSamples:
            mediaMode === 'audio' ? batchAllAudioSamples : false,
          batchAllVideoSamples:
            mediaMode === 'video' ? batchAllVideoSamples : false,
          batchAllImageSamples:
            mediaMode === 'image' ? batchAllImageSamples : false,
          batchAllChannels,
          currentSample: sample,
          currentChannelId: inputChannel,
        });
        const { text } = await runFileioBatch({
          operation,
          samples,
          channelIds,
          padPackName,
          destinationKind,
          audioSource,
          outputFormat,
          videoOutputFormat,
          imageOutputFormat,
          codecPolicy,
        });
        showResult(text);
        return;
      }

      if (operation === 'probe') {
        const result = await runFileioProbe(inputSource!, mediaMode);
        if (result.status === 'success') {
          showResult(result.detail);
        } else {
          showResult(`Error\n\n${result.message}`);
        }
        return;
      }

      if (operation === 'decode') {
        const result = await runFileioDecode(
          inputSource!,
          {
            decodePolicy: codecPolicy,
            encodePolicy: codecPolicy,
            maxSide,
            canvas: buildCanvas(canvasPreset, canvasBackground),
            fit: canvasPreset === 'off' ? undefined : canvasFit,
            keepStill: mediaMode === 'video',
            preset: mediaMode === 'video' ? exportPreset : undefined,
            container: videoOutputFormat,
            keepChannels,
          },
          mediaMode
        );
        if (result.status === 'success') {
          if (mediaMode === 'video') {
            replaceVideoStill(result.still ?? null);
          }
          showResult(result.detail);
        } else {
          showResult(`Error\n\n${result.message}`);
        }
        return;
      }

      const copyResult =
        mediaMode === 'video'
          ? await runFileioVideoEncode({
              destinationKind,
              inputSource: inputSource!.fileSource,
              inputLabel: inputSource!.label,
              outputFormat: videoOutputFormat,
              codec: videoExportCodec,
              maxSide,
              canvas: buildCanvas(canvasPreset, canvasBackground),
              fit: canvasPreset === 'off' ? undefined : canvasFit,
              decodePolicy: codecPolicy,
              encodePolicy: codecPolicy,
              preset: exportPreset,
              keepHdr,
              lutPath: LUT_CHOICES.find((l) => l.id === lutChoice)?.path,
              lutInputSpace: LUT_CHOICES.find((l) => l.id === lutChoice)
                ?.inputSpace,
            })
          : mediaMode === 'image'
          ? await runFileioImageEncode({
              destinationKind,
              inputSource: inputSource!.fileSource,
              inputLabel: inputSource!.label,
              outputFormat: imageOutputFormat,
              decodePolicy: codecPolicy,
              encodePolicy: codecPolicy,
            })
          : await runFileioCopy({
              destinationKind,
              audioSource,
              inputSource: inputSource!.fileSource,
              inputLabel: inputSource!.label,
              outputFormat,
            });

      if (copyResult.status === 'canceled') {
        showResult('Encode canceled.');
        return;
      }
      if (copyResult.status === 'success') {
        showResult(copyResult.detail);
        return;
      }
      showResult(`Error\n\n${copyResult.message}`);
    } catch (e: unknown) {
      const message = e instanceof Error ? e.message : String(e);
      showResult(`Error\n\n${message}`);
      Alert.alert('Failed', message);
    } finally {
      setBusy(false);
    }
  }, [
    showResult,
    operation,
    inputSource,
    resolvingInput,
    inputResolveError,
    activeChannelMeta.automatic,
    batchAllAudioSamples,
    batchAllVideoSamples,
    batchAllChannels,
    sample,
    inputChannel,
    padPackName,
    destinationKind,
    audioSource,
    outputFormat,
    videoOutputFormat,
    videoExportCodec,
    imageOutputFormat,
    mediaMode,
    codecPolicy,
    batchAllImageSamples,
    maxSide,
    canvasPreset,
    keepHdr,
    lutChoice,
    canvasFit,
    canvasBackground,
    exportPreset,
    keepChannels,
    replaceVideoStill,
  ]);

  const batchAllSamples =
    batchAllAudioSamples || batchAllVideoSamples || batchAllImageSamples;
  const isBatch = batchAllSamples || batchAllChannels;
  const encodingAudio = operation === 'encode' && mediaMode === 'audio';
  const encodingVideo = operation === 'encode' && mediaMode === 'video';
  const encodingImage = operation === 'encode' && mediaMode === 'image';
  const batchAllSamplesForMode =
    mediaMode === 'audio'
      ? batchAllAudioSamples
      : mediaMode === 'video'
      ? batchAllVideoSamples
      : batchAllImageSamples;

  const activeInputBatchSummary = useMemo(() => {
    if (!isBatch) {
      return null;
    }
    return describeFileioActiveInputSummary({
      batchAllAudioSamples:
        mediaMode === 'audio' ? batchAllAudioSamples : false,
      batchAllVideoSamples:
        mediaMode === 'video' ? batchAllVideoSamples : false,
      batchAllImageSamples:
        mediaMode === 'image' ? batchAllImageSamples : false,
      batchAllChannels,
      currentSample: sample,
      currentChannelId: inputChannel,
      operation,
    });
  }, [
    isBatch,
    batchAllAudioSamples,
    batchAllVideoSamples,
    batchAllImageSamples,
    batchAllChannels,
    sample,
    inputChannel,
    operation,
    mediaMode,
  ]);

  const primaryDisabled =
    busy || (!isBatch && (resolvingInput || !inputSource));

  const primaryLabel =
    operation === 'probe'
      ? busy
        ? isBatch
          ? 'Batch probing…'
          : 'Probing…'
        : isBatch
        ? 'Run batch probe'
        : 'Run probe'
      : operation === 'decode'
      ? busy
        ? isBatch
          ? 'Batch decoding…'
          : 'Decoding…'
        : isBatch
        ? 'Run batch decode'
        : 'Run decode'
      : busy
      ? isBatch
        ? 'Batch encoding…'
        : 'Encoding…'
      : isBatch
      ? 'Run batch encode'
      : 'Run encode';

  return (
    <SafeAreaView style={styles.root} edges={['bottom', 'left', 'right']}>
      <ScrollView
        style={styles.scroll}
        contentContainerStyle={styles.scrollContent}
        keyboardShouldPersistTaps="handled"
      >
        <View style={styles.section}>
          <Text style={styles.sectionLabel}>Media</Text>
          <Text style={styles.sectionHint}>
            Audio, video, and image stay on separate paths. FileSource, Probe /
            Decode / Encode, and batch-all stay the same for the selected media.
          </Text>
          <View style={styles.segmented}>
            {MEDIA_MODES.map((mode) => {
              const active = mediaMode === mode.id;
              return (
                <Pressable
                  key={mode.id}
                  style={[styles.segment, active && styles.segmentActive]}
                  onPress={() => selectMediaMode(mode.id)}
                  accessibilityRole="button"
                  accessibilityState={{ selected: active }}
                >
                  <Text
                    style={[
                      styles.segmentText,
                      active && styles.segmentTextActive,
                    ]}
                  >
                    {mode.label}
                  </Text>
                </Pressable>
              );
            })}
          </View>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionLabel}>Sample file</Text>
          <Text style={styles.sectionHint}>
            {mediaMode === 'audio'
              ? 'Bundled test_codec files (+ Legacy WAV).'
              : mediaMode === 'video'
              ? 'test_videos/ clips: 1 s 144p samples (H.264, WebM VP9) plus rotation and 720p B-frame fixtures.'
              : 'Tiny stills under test_images/ (JPEG, PNG, WebP, HEIC).'}
          </Text>
          <View style={styles.batchToggleRow}>
            <View style={styles.batchToggleTextCol}>
              <Text style={styles.batchToggleLabel}>
                {mediaMode === 'audio'
                  ? 'Run all audio samples'
                  : mediaMode === 'video'
                  ? 'Run all video samples'
                  : 'Run all image samples'}
              </Text>
              <Text style={styles.batchToggleHint}>
                {mediaMode === 'audio'
                  ? 'On Run: every audio format chip (+ Legacy)'
                  : mediaMode === 'video'
                  ? 'On Run: every video sample chip (clips and fixtures)'
                  : 'On Run: JPEG, PNG, WebP, HEIC'}
              </Text>
            </View>
            <Switch
              value={batchAllSamplesForMode}
              onValueChange={
                mediaMode === 'audio'
                  ? setBatchAllAudioSamples
                  : mediaMode === 'video'
                  ? setBatchAllVideoSamples
                  : setBatchAllImageSamples
              }
              accessibilityLabel={
                mediaMode === 'audio'
                  ? 'Run all audio samples on Run'
                  : mediaMode === 'video'
                  ? 'Run all video samples on Run'
                  : 'Run all image samples on Run'
              }
            />
          </View>
          {mediaMode === 'audio' ? (
            <View
              style={[
                styles.chipRow,
                batchAllAudioSamples && styles.selectionGroupDisabled,
              ]}
              pointerEvents={batchAllAudioSamples ? 'none' : 'auto'}
            >
              {CODEC_ASSET_ENTRIES.map((entry) => {
                const active =
                  sample.kind === 'codec' && sample.format === entry.format;
                return (
                  <Pressable
                    key={entry.format}
                    style={[
                      styles.chip,
                      active && styles.chipActive,
                      batchAllAudioSamples && styles.chipDisabled,
                    ]}
                    onPress={() => selectCodecSample(entry.format)}
                    disabled={batchAllAudioSamples}
                    accessibilityRole="button"
                    accessibilityState={{
                      selected: active,
                      disabled: batchAllAudioSamples,
                    }}
                  >
                    <Text
                      style={[
                        styles.chipText,
                        active && styles.chipTextActive,
                        batchAllAudioSamples && styles.chipTextDisabled,
                      ]}
                    >
                      {entry.label}
                    </Text>
                  </Pressable>
                );
              })}
              <Pressable
                style={[
                  styles.chip,
                  sample.kind === 'legacy' && styles.chipActive,
                  batchAllAudioSamples && styles.chipDisabled,
                ]}
                onPress={selectLegacySample}
                disabled={batchAllAudioSamples}
                accessibilityRole="button"
                accessibilityState={{ disabled: batchAllAudioSamples }}
              >
                <Text
                  style={[
                    styles.chipText,
                    sample.kind === 'legacy' && styles.chipTextActive,
                    batchAllAudioSamples && styles.chipTextDisabled,
                  ]}
                >
                  Legacy
                </Text>
              </Pressable>
            </View>
          ) : mediaMode === 'video' ? (
            <View
              style={[
                styles.chipRow,
                batchAllVideoSamples && styles.selectionGroupDisabled,
              ]}
              pointerEvents={batchAllVideoSamples ? 'none' : 'auto'}
            >
              {VIDEO_CODEC_ASSET_ENTRIES.map((entry) => {
                const active =
                  sample.kind === 'video' && sample.format === entry.format;
                return (
                  <Pressable
                    key={entry.format}
                    style={[
                      styles.chip,
                      active && styles.chipActive,
                      batchAllVideoSamples && styles.chipDisabled,
                    ]}
                    onPress={() => selectVideoSample(entry.format)}
                    disabled={batchAllVideoSamples}
                    accessibilityRole="button"
                    accessibilityState={{
                      selected: active,
                      disabled: batchAllVideoSamples,
                    }}
                  >
                    <Text
                      style={[
                        styles.chipText,
                        active && styles.chipTextActive,
                        batchAllVideoSamples && styles.chipTextDisabled,
                      ]}
                    >
                      {entry.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
          ) : (
            <View
              style={[
                styles.chipRow,
                batchAllImageSamples && styles.selectionGroupDisabled,
              ]}
              pointerEvents={batchAllImageSamples ? 'none' : 'auto'}
            >
              {IMAGE_CODEC_ASSET_ENTRIES.map((entry) => {
                const active =
                  sample.kind === 'image' && sample.format === entry.format;
                return (
                  <Pressable
                    key={entry.format}
                    style={[
                      styles.chip,
                      active && styles.chipActive,
                      batchAllImageSamples && styles.chipDisabled,
                    ]}
                    onPress={() => selectImageSample(entry.format)}
                    disabled={batchAllImageSamples}
                    accessibilityRole="button"
                    accessibilityState={{
                      selected: active,
                      disabled: batchAllImageSamples,
                    }}
                  >
                    <Text
                      style={[
                        styles.chipText,
                        active && styles.chipTextActive,
                        batchAllImageSamples && styles.chipTextDisabled,
                      ]}
                    >
                      {entry.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
          )}
          {(mediaMode === 'video' || mediaMode === 'image') && (
            <View style={styles.nestedControl}>
              <Text style={styles.nestedLabel}>Codec policy</Text>
              <Text style={styles.nestedHint}>
                {mediaMode === 'video'
                  ? 'Video decode, still export, and clip encode. Default preferHardware.'
                  : 'Image decode and export. Default preferHardware.'}
              </Text>
              <View style={styles.segmented}>
                {CODEC_POLICIES.map((pol) => {
                  const active = codecPolicy === pol.id;
                  return (
                    <Pressable
                      key={pol.id}
                      style={[styles.segment, active && styles.segmentActive]}
                      onPress={() => setCodecPolicy(pol.id)}
                      accessibilityRole="button"
                      accessibilityState={{ selected: active }}
                    >
                      <Text
                        style={[
                          styles.segmentText,
                          active && styles.segmentTextActive,
                        ]}
                      >
                        {pol.label}
                      </Text>
                    </Pressable>
                  );
                })}
              </View>
            </View>
          )}
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionLabel}>FileSource channel</Text>
          <Text style={styles.sectionHint}>
            How the sample is exposed as a FileSource. Copied channels stage the
            chip file first; pick channels need a file from the system.
          </Text>
          <View style={styles.batchToggleRow}>
            <View style={styles.batchToggleTextCol}>
              <Text style={styles.batchToggleLabel}>Run all channels</Text>
              <Text style={styles.batchToggleHint}>
                On Run: every automatic channel (excludes Pick), current sample
              </Text>
            </View>
            <Switch
              value={batchAllChannels}
              onValueChange={setBatchAllChannels}
              accessibilityLabel="Run all automatic FileSource channels on Run"
            />
          </View>
          <View
            pointerEvents={batchAllChannels ? 'none' : 'auto'}
            style={batchAllChannels ? styles.selectionGroupDisabled : undefined}
          >
            {inputChannels.map((ch) => {
              const active = ch.id === inputChannel;
              const disabled = !ch.supported || batchAllChannels;
              return (
                <Pressable
                  key={ch.id}
                  style={[
                    styles.channelRow,
                    active && styles.channelRowActive,
                    disabled && styles.channelRowDisabled,
                  ]}
                  onPress={() => {
                    if (!disabled) {
                      selectInputChannel(ch.id);
                    }
                  }}
                  disabled={disabled}
                  accessibilityRole="radio"
                  accessibilityState={{ selected: active, disabled }}
                >
                  <View style={styles.channelRowMain}>
                    <Text
                      style={[
                        styles.channelTitle,
                        active && styles.channelTitleActive,
                        disabled && styles.channelTitleDisabled,
                      ]}
                    >
                      {ch.title}
                    </Text>
                    <Text style={styles.channelHint} numberOfLines={2}>
                      {disabled ? ch.unsupportedReason : ch.hint}
                    </Text>
                  </View>
                  <View style={styles.channelBadges}>
                    <Text
                      style={[
                        styles.channelBadge,
                        platformBadgeStyle(ch.platform),
                      ]}
                    >
                      {platformBadgeLabel(ch.platform)}
                    </Text>
                    <Text
                      style={[
                        styles.channelBadge,
                        ch.automatic
                          ? styles.channelBadgeAuto
                          : styles.channelBadgePick,
                      ]}
                    >
                      {ch.automatic ? 'Auto' : 'Pick'}
                    </Text>
                    {active && (
                      <Ionicons
                        name="checkmark-circle"
                        size={22}
                        color="#007AFF"
                      />
                    )}
                  </View>
                </Pressable>
              );
            })}
          </View>

          {inputChannel === 'pad' && activeChannelMeta.supported && (
            <View style={styles.padField}>
              <Text style={styles.padLabel}>PAD pack name</Text>
              <TextInput
                style={[
                  styles.padInput,
                  batchAllChannels && styles.padInputDisabled,
                ]}
                value={padPackName}
                onChangeText={setPadPackName}
                placeholder={DEFAULT_PAD_PACK}
                autoCapitalize="none"
                autoCorrect={false}
                editable={!batchAllChannels}
              />
            </View>
          )}

          {!activeChannelMeta.automatic && activeChannelMeta.supported && (
            <Pressable
              style={({ pressed }) => [
                styles.pickFileButton,
                pressed && !batchAllChannels && styles.pickFileButtonPressed,
                batchAllChannels && styles.pickFileButtonDisabled,
              ]}
              onPress={pickInputForChannel}
              disabled={batchAllChannels}
              accessibilityRole="button"
              accessibilityLabel="Choose file"
            >
              <Ionicons name="folder-open" size={22} color="#FFFFFF" />
              <Text style={styles.pickFileButtonText}>Choose file</Text>
            </Pressable>
          )}

          <View style={styles.inputCard}>
            <View style={styles.inputCardHeader}>
              <Text style={styles.inputCardTitle}>
                {isBatch ? 'Batch input' : 'Active FileSource'}
              </Text>
              {!isBatch && resolvingInput && (
                <ActivityIndicator size="small" color="#007AFF" />
              )}
            </View>
            {activeInputBatchSummary ? (
              <>
                <Text style={styles.inputCardLabel}>
                  {activeInputBatchSummary.label}
                </Text>
                <Text style={styles.inputCardPath} selectable>
                  {activeInputBatchSummary.detail}
                </Text>
              </>
            ) : inputSource ? (
              <>
                <Text style={styles.inputCardLabel}>{inputSource.label}</Text>
                <Text style={styles.inputCardPath} selectable>
                  {describeFileSource(inputSource.fileSource)}
                </Text>
              </>
            ) : (
              <Text style={styles.inputCardPlaceholder}>
                {inputResolveError ??
                  (activeChannelMeta.automatic
                    ? 'Preparing input…'
                    : 'Tap “Choose file” to set this channel.')}
              </Text>
            )}
          </View>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionLabel}>Operation</Text>
          <View style={styles.segmented}>
            {OPERATIONS.map((op) => {
              const active = operation === op.id;
              return (
                <Pressable
                  key={op.id}
                  style={[styles.segment, active && styles.segmentActive]}
                  onPress={() => setOperation(op.id)}
                  accessibilityRole="button"
                  accessibilityState={{ selected: active }}
                >
                  <Text
                    style={[
                      styles.segmentText,
                      active && styles.segmentTextActive,
                    ]}
                  >
                    {op.label}
                  </Text>
                </Pressable>
              );
            })}
          </View>
        </View>

        {operation === 'encode' && (
          <>
            <View style={styles.section}>
              <Text style={styles.sectionLabel}>FileDestination</Text>
              <Pressable
                style={styles.dropdownTrigger}
                onPress={() => setDestMenuOpen(true)}
                accessibilityRole="button"
                accessibilityLabel="Choose FileDestination kind"
              >
                <View style={styles.dropdownTriggerText}>
                  <Text style={styles.dropdownKind}>{selectedDest.label}</Text>
                  <Text style={styles.dropdownHint} numberOfLines={1}>
                    {selectedDest.hint}
                  </Text>
                </View>
                <Ionicons name="chevron-down" size={20} color="#007AFF" />
              </Pressable>
            </View>

            {encodingAudio && (
              <>
                <View style={styles.section}>
                  <Text style={styles.sectionLabel}>Audio source (encode)</Text>
                  <View style={styles.sourceCardsRow}>
                    <Pressable
                      style={[
                        styles.sourceCard,
                        audioSource === 'liveAudioBuffer' &&
                          styles.sourceCardActive,
                      ]}
                      onPress={() => setAudioSource('liveAudioBuffer')}
                      accessibilityRole="button"
                      accessibilityState={{
                        selected: audioSource === 'liveAudioBuffer',
                      }}
                    >
                      <Ionicons
                        name="pulse-outline"
                        size={22}
                        color={
                          audioSource === 'liveAudioBuffer'
                            ? '#007AFF'
                            : '#8E8E93'
                        }
                      />
                      <Text
                        style={[
                          styles.sourceCardTitle,
                          audioSource === 'liveAudioBuffer' &&
                            styles.sourceCardTitleActive,
                        ]}
                      >
                        Live
                      </Text>
                    </Pressable>
                    <Pressable
                      style={[
                        styles.sourceCard,
                        audioSource === 'offlineAudioBuffer' &&
                          styles.sourceCardActive,
                      ]}
                      onPress={() => setAudioSource('offlineAudioBuffer')}
                      accessibilityRole="button"
                      accessibilityState={{
                        selected: audioSource === 'offlineAudioBuffer',
                      }}
                    >
                      <Ionicons
                        name="layers-outline"
                        size={22}
                        color={
                          audioSource === 'offlineAudioBuffer'
                            ? '#007AFF'
                            : '#8E8E93'
                        }
                      />
                      <Text
                        style={[
                          styles.sourceCardTitle,
                          audioSource === 'offlineAudioBuffer' &&
                            styles.sourceCardTitleActive,
                        ]}
                      >
                        Offline
                      </Text>
                    </Pressable>
                    <Pressable
                      style={[
                        styles.sourceCard,
                        audioSource === 'assetAudioFile' &&
                          styles.sourceCardActive,
                      ]}
                      onPress={() => setAudioSource('assetAudioFile')}
                      accessibilityRole="button"
                      accessibilityState={{
                        selected: audioSource === 'assetAudioFile',
                      }}
                    >
                      <Ionicons
                        name="cube-outline"
                        size={22}
                        color={
                          audioSource === 'assetAudioFile'
                            ? '#007AFF'
                            : '#8E8E93'
                        }
                      />
                      <Text
                        style={[
                          styles.sourceCardTitle,
                          audioSource === 'assetAudioFile' &&
                            styles.sourceCardTitleActive,
                        ]}
                      >
                        File
                      </Text>
                    </Pressable>
                  </View>
                </View>

                <View style={styles.section}>
                  <Text style={styles.sectionLabel}>Audio output format</Text>
                  <Pressable
                    style={styles.dropdownTrigger}
                    onPress={() => setFormatMenuOpen(true)}
                    accessibilityRole="button"
                    accessibilityLabel="Choose audio output format"
                  >
                    <View style={styles.dropdownTriggerText}>
                      <Text style={styles.dropdownKind}>
                        {formatLabel(outputFormat)}
                      </Text>
                      <Text style={styles.dropdownHint}>
                        FFmpeg encode via saveAudioAsFile
                      </Text>
                    </View>
                    <Ionicons name="chevron-down" size={20} color="#007AFF" />
                  </Pressable>
                </View>
              </>
            )}
            {encodingVideo && (
              <View style={styles.section}>
                <Text style={styles.sectionLabel}>Video output format</Text>
                <Pressable
                  style={styles.dropdownTrigger}
                  onPress={() => setVideoFormatMenuOpen(true)}
                  accessibilityRole="button"
                  accessibilityLabel="Choose video output format"
                >
                  <View style={styles.dropdownTriggerText}>
                    <Text style={styles.dropdownKind}>
                      {formatLabel(videoOutputFormat)}
                    </Text>
                    <Text style={styles.dropdownHint}>
                      exportVideo ({videoExportCodec}), policy {codecPolicy}
                    </Text>
                  </View>
                  <Ionicons name="chevron-down" size={20} color="#007AFF" />
                </Pressable>
                <Pressable
                  style={[styles.dropdownTrigger, styles.dropdownTriggerSpaced]}
                  onPress={() => setVideoCodecMenuOpen(true)}
                  accessibilityRole="button"
                  accessibilityLabel="Choose video export codec"
                >
                  <View style={styles.dropdownTriggerText}>
                    <Text style={styles.dropdownKind}>{videoExportCodec}</Text>
                    <Text style={styles.dropdownHint}>
                      h264, hevc or vp9 (vp9 needs WebM or MKV)
                    </Text>
                  </View>
                  <Ionicons name="chevron-down" size={20} color="#007AFF" />
                </Pressable>
              </View>
            )}
            {encodingImage && (
              <View style={styles.section}>
                <Text style={styles.sectionLabel}>Image output format</Text>
                <Pressable
                  style={styles.dropdownTrigger}
                  onPress={() => setImageFormatMenuOpen(true)}
                  accessibilityRole="button"
                  accessibilityLabel="Choose image output format"
                >
                  <View style={styles.dropdownTriggerText}>
                    <Text style={styles.dropdownKind}>
                      {formatLabel(imageOutputFormat)}
                    </Text>
                    <Text style={styles.dropdownHint}>
                      exportOfflineImageBufferFrame, policy {codecPolicy}
                    </Text>
                  </View>
                  <Ionicons name="chevron-down" size={20} color="#007AFF" />
                </Pressable>
              </View>
            )}
          </>
        )}

        {mediaMode === 'audio' && operation === 'decode' && (
          <View style={styles.batchToggleRow}>
            <View style={styles.batchToggleTextCol}>
              <Text style={styles.batchToggleLabel}>Keep channels</Text>
              <Text style={styles.batchToggleHint}>
                forceMono off: stereo sources keep their channel count
                (interleaved)
              </Text>
            </View>
            <Switch
              value={keepChannels}
              onValueChange={setKeepChannels}
              accessibilityLabel="Keep source channels on audio decode"
            />
          </View>
        )}

        {mediaMode === 'video' && operation !== 'probe' && (
          <View style={styles.section}>
            <Text style={styles.sectionLabel}>maxSide</Text>
            <Text style={styles.sectionHint}>
              Longest output side for exportVideo (Encode) and exportVideoFrame
              (Decode). Off keeps the source size.
            </Text>
            <View style={styles.chipRow}>
              {MAX_SIDE_PRESETS.map((preset) => {
                const active = maxSide === preset.value;
                return (
                  <Pressable
                    key={preset.value}
                    style={[styles.chip, active && styles.chipActive]}
                    onPress={() => setMaxSide(preset.value)}
                    accessibilityRole="button"
                    accessibilityLabel={`maxSide ${preset.label}`}
                    accessibilityState={{ selected: active }}
                  >
                    <Text
                      style={[styles.chipText, active && styles.chipTextActive]}
                    >
                      {preset.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
          </View>
        )}

        {mediaMode === 'video' && operation !== 'probe' && !isBatch && (
          <View style={styles.section}>
            <Text style={styles.sectionLabel}>Canvas</Text>
            <Text style={styles.sectionHint}>
              The picture's frame (E23) for exportVideo (Encode) and
              exportVideoFrame (Decode): the output has the canvas size (maxSide
              applies). Fill covers it, Fit letterboxes the whole picture onto
              the background.
            </Text>
            <View style={styles.chipRow}>
              {CANVAS_PRESETS.map((preset) => {
                const active = canvasPreset === preset.id;
                return (
                  <Pressable
                    key={preset.id}
                    style={[styles.chip, active && styles.chipActive]}
                    onPress={() => setCanvasPreset(preset.id)}
                    accessibilityRole="button"
                    accessibilityLabel={`Canvas ${preset.label}`}
                    accessibilityState={{ selected: active }}
                  >
                    <Text
                      style={[styles.chipText, active && styles.chipTextActive]}
                    >
                      {preset.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
            {canvasPreset !== 'off' && (
              <>
                <View style={styles.chipRow}>
                  {CANVAS_FITS.map((f) => {
                    const active = canvasFit === f.id;
                    return (
                      <Pressable
                        key={f.id}
                        style={[styles.chip, active && styles.chipActive]}
                        onPress={() => setCanvasFit(f.id)}
                        accessibilityRole="button"
                        accessibilityLabel={`Canvas fit ${f.label}`}
                        accessibilityState={{ selected: active }}
                      >
                        <Text
                          style={[
                            styles.chipText,
                            active && styles.chipTextActive,
                          ]}
                        >
                          {f.label}
                        </Text>
                      </Pressable>
                    );
                  })}
                </View>
                <View style={styles.chipRow}>
                  {CANVAS_BACKGROUNDS.map((b) => {
                    const active = canvasBackground === b.id;
                    return (
                      <Pressable
                        key={b.id}
                        style={[styles.chip, active && styles.chipActive]}
                        onPress={() => setCanvasBackground(b.id)}
                        accessibilityRole="button"
                        accessibilityLabel={`Canvas background ${b.label}`}
                        accessibilityState={{ selected: active }}
                      >
                        <Text
                          style={[
                            styles.chipText,
                            active && styles.chipTextActive,
                          ]}
                        >
                          {b.label}
                        </Text>
                      </Pressable>
                    );
                  })}
                </View>
              </>
            )}
          </View>
        )}

        {encodingVideo && !isBatch && (
          <View style={styles.section}>
            <Text style={styles.sectionLabel}>Export preset</Text>
            <Text style={styles.sectionHint}>
              {FILEIO_EXPORT_PRESETS.find((p) => p.id === exportPreset)?.hint}
            </Text>
            <View style={styles.chipRow}>
              {FILEIO_EXPORT_PRESETS.map((preset) => {
                const active = exportPreset === preset.id;
                return (
                  <Pressable
                    key={preset.id}
                    style={[styles.chip, active && styles.chipActive]}
                    onPress={() => setExportPreset(preset.id)}
                    accessibilityRole="button"
                    accessibilityLabel={`Export preset ${preset.label}`}
                    accessibilityState={{ selected: active }}
                  >
                    <Text
                      style={[styles.chipText, active && styles.chipTextActive]}
                    >
                      {preset.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
          </View>
        )}

        {encodingVideo && !isBatch && (
          <View style={styles.section}>
            <Text style={styles.sectionLabel}>Colour (E25)</Text>
            <Text style={styles.sectionHint}>
              HDR and Log clips are tone mapped to SDR by default. Keep HDR
              writes 10-bit HEVC (HLG / PQ) where getHdrExportSupport() says so
              (the readout shows its answer). A LUT is a bundled synthetic
              `.cube` (the SDK bundles no looks).
            </Text>
            <View style={styles.chipRow}>
              {(
                [
                  { id: false, label: 'SDR' },
                  { id: true, label: 'Keep HDR' },
                ] as const
              ).map((o) => {
                const active = keepHdr === o.id;
                return (
                  <Pressable
                    key={o.label}
                    style={[styles.chip, active && styles.chipActive]}
                    onPress={() => setKeepHdr(o.id)}
                    accessibilityRole="button"
                    accessibilityLabel={`Dynamic range ${o.label}`}
                    accessibilityState={{ selected: active }}
                  >
                    <Text
                      style={[styles.chipText, active && styles.chipTextActive]}
                    >
                      {o.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
            <View style={styles.chipRow}>
              {LUT_CHOICES.map((o) => {
                const active = lutChoice === o.id;
                return (
                  <Pressable
                    key={o.id}
                    style={[styles.chip, active && styles.chipActive]}
                    onPress={() => setLutChoice(o.id)}
                    accessibilityRole="button"
                    accessibilityLabel={`LUT ${o.label}`}
                    accessibilityState={{ selected: active }}
                  >
                    <Text
                      style={[styles.chipText, active && styles.chipTextActive]}
                    >
                      {o.label}
                    </Text>
                  </Pressable>
                );
              })}
            </View>
          </View>
        )}

        <View style={styles.section}>
          <Text style={styles.sectionLabel}>Result</Text>
          <View style={styles.resultBox}>
            <Text style={styles.resultText} selectable>
              {resultText}
            </Text>
          </View>
        </View>

        {mediaMode === 'video' && operation === 'decode' && videoStill && (
          <View style={styles.section}>
            <Text style={styles.sectionLabel}>Decoded still</Text>
            <Text style={styles.sectionHint}>
              {videoStill.width}×{videoStill.height} {videoStill.format} at{' '}
              {videoStill.ptsUs} µs. Deleted when a new still is made or this
              screen closes.
            </Text>
            <View style={styles.stillBox}>
              <Image
                source={{ uri: `file://${videoStill.path}` }}
                style={styles.stillImage}
                resizeMode="contain"
                accessibilityLabel="Decoded video still"
              />
            </View>
          </View>
        )}
      </ScrollView>

      <Modal
        visible={destMenuOpen}
        transparent
        animationType="fade"
        onRequestClose={() => setDestMenuOpen(false)}
      >
        <Pressable
          style={styles.modalBackdrop}
          onPress={() => setDestMenuOpen(false)}
        >
          <Pressable
            style={styles.modalSheet}
            onPress={(e) => e.stopPropagation()}
          >
            <Text style={styles.modalTitle}>FileDestination kind</Text>
            <ScrollView
              style={styles.modalList}
              keyboardShouldPersistTaps="handled"
            >
              {FILE_DESTINATION_OPTIONS.map((opt) => {
                const active = opt.kind === destinationKind;
                return (
                  <Pressable
                    key={opt.kind}
                    style={[styles.optionRow, active && styles.optionRowActive]}
                    onPress={() => {
                      setDestinationKind(opt.kind);
                      setDestMenuOpen(false);
                    }}
                  >
                    <View style={styles.optionTextCol}>
                      <View style={styles.optionKindRow}>
                        <Text
                          style={[
                            styles.optionKind,
                            active && styles.optionKindActive,
                          ]}
                        >
                          {opt.label}
                        </Text>
                        <Text
                          style={[
                            styles.channelBadge,
                            styles.optionPlatformBadge,
                            platformBadgeStyle(opt.platform),
                          ]}
                        >
                          {platformBadgeLabel(opt.platform)}
                        </Text>
                      </View>
                      <Text style={styles.optionHint}>{opt.hint}</Text>
                    </View>
                    {active && (
                      <Ionicons name="checkmark" size={22} color="#007AFF" />
                    )}
                  </Pressable>
                );
              })}
            </ScrollView>
          </Pressable>
        </Pressable>
      </Modal>

      <Modal
        visible={formatMenuOpen}
        transparent
        animationType="fade"
        onRequestClose={() => setFormatMenuOpen(false)}
      >
        <Pressable
          style={styles.modalBackdrop}
          onPress={() => setFormatMenuOpen(false)}
        >
          <Pressable
            style={styles.modalSheet}
            onPress={(e) => e.stopPropagation()}
          >
            <Text style={styles.modalTitle}>Output format</Text>
            <ScrollView
              style={styles.modalList}
              keyboardShouldPersistTaps="handled"
            >
              {FILEIO_OUTPUT_FORMATS.map((fmt) => {
                const active = fmt === outputFormat;
                return (
                  <Pressable
                    key={fmt}
                    style={[styles.optionRow, active && styles.optionRowActive]}
                    onPress={() => {
                      setOutputFormat(fmt);
                      setFormatMenuOpen(false);
                    }}
                  >
                    <Text
                      style={[
                        styles.optionKind,
                        active && styles.optionKindActive,
                      ]}
                    >
                      {formatLabel(fmt)}
                    </Text>
                    {active && (
                      <Ionicons name="checkmark" size={22} color="#007AFF" />
                    )}
                  </Pressable>
                );
              })}
            </ScrollView>
          </Pressable>
        </Pressable>
      </Modal>

      <Modal
        visible={videoFormatMenuOpen}
        transparent
        animationType="fade"
        onRequestClose={() => setVideoFormatMenuOpen(false)}
      >
        <Pressable
          style={styles.modalBackdrop}
          onPress={() => setVideoFormatMenuOpen(false)}
        >
          <Pressable
            style={styles.modalSheet}
            onPress={(e) => e.stopPropagation()}
          >
            <Text style={styles.modalTitle}>Video output format</Text>
            <ScrollView
              style={styles.modalList}
              keyboardShouldPersistTaps="handled"
            >
              {FILEIO_VIDEO_OUTPUT_FORMATS.map((fmt) => {
                const active = fmt === videoOutputFormat;
                return (
                  <Pressable
                    key={fmt}
                    style={[styles.optionRow, active && styles.optionRowActive]}
                    onPress={() => {
                      setVideoOutputFormat(fmt);
                      if (
                        videoExportCodec === 'vp9' &&
                        fmt !== 'webm' &&
                        fmt !== 'mkv'
                      ) {
                        setVideoExportCodec('h264');
                      }
                      setVideoFormatMenuOpen(false);
                    }}
                  >
                    <Text
                      style={[
                        styles.optionKind,
                        active && styles.optionKindActive,
                      ]}
                    >
                      {formatLabel(fmt)}
                    </Text>
                    {active && (
                      <Ionicons name="checkmark" size={22} color="#007AFF" />
                    )}
                  </Pressable>
                );
              })}
            </ScrollView>
          </Pressable>
        </Pressable>
      </Modal>

      <Modal
        visible={videoCodecMenuOpen}
        transparent
        animationType="fade"
        onRequestClose={() => setVideoCodecMenuOpen(false)}
      >
        <Pressable
          style={styles.modalBackdrop}
          onPress={() => setVideoCodecMenuOpen(false)}
        >
          <Pressable
            style={styles.modalSheet}
            onPress={(e) => e.stopPropagation()}
          >
            <Text style={styles.modalTitle}>Video export codec</Text>
            <ScrollView
              style={styles.modalList}
              keyboardShouldPersistTaps="handled"
            >
              {FILEIO_VIDEO_EXPORT_CODECS.map((codec) => {
                const active = codec === videoExportCodec;
                return (
                  <Pressable
                    key={codec}
                    style={[styles.optionRow, active && styles.optionRowActive]}
                    onPress={() => {
                      setVideoExportCodec(codec);
                      if (
                        codec === 'vp9' &&
                        videoOutputFormat !== 'webm' &&
                        videoOutputFormat !== 'mkv'
                      ) {
                        setVideoOutputFormat('webm');
                      }
                      setVideoCodecMenuOpen(false);
                    }}
                  >
                    <Text
                      style={[
                        styles.optionKind,
                        active && styles.optionKindActive,
                      ]}
                    >
                      {codec}
                    </Text>
                    {active && (
                      <Ionicons name="checkmark" size={22} color="#007AFF" />
                    )}
                  </Pressable>
                );
              })}
            </ScrollView>
          </Pressable>
        </Pressable>
      </Modal>

      <Modal
        visible={imageFormatMenuOpen}
        transparent
        animationType="fade"
        onRequestClose={() => setImageFormatMenuOpen(false)}
      >
        <Pressable
          style={styles.modalBackdrop}
          onPress={() => setImageFormatMenuOpen(false)}
        >
          <Pressable
            style={styles.modalSheet}
            onPress={(e) => e.stopPropagation()}
          >
            <Text style={styles.modalTitle}>Image output format</Text>
            <ScrollView
              style={styles.modalList}
              keyboardShouldPersistTaps="handled"
            >
              {FILEIO_IMAGE_OUTPUT_FORMATS.map((fmt) => {
                const active = fmt === imageOutputFormat;
                return (
                  <Pressable
                    key={fmt}
                    style={[styles.optionRow, active && styles.optionRowActive]}
                    onPress={() => {
                      setImageOutputFormat(fmt);
                      setImageFormatMenuOpen(false);
                    }}
                  >
                    <Text
                      style={[
                        styles.optionKind,
                        active && styles.optionKindActive,
                      ]}
                    >
                      {formatLabel(fmt)}
                    </Text>
                    {active && (
                      <Ionicons name="checkmark" size={22} color="#007AFF" />
                    )}
                  </Pressable>
                );
              })}
            </ScrollView>
          </Pressable>
        </Pressable>
      </Modal>

      <View style={styles.footer}>
        <Pressable
          style={({ pressed }) => [
            styles.primaryButton,
            (pressed || primaryDisabled) && styles.primaryButtonPressed,
            primaryDisabled && styles.primaryButtonDisabled,
          ]}
          disabled={primaryDisabled}
          onPress={runPrimary}
          accessibilityRole="button"
          accessibilityLabel={primaryLabel}
        >
          {busy ? (
            <ActivityIndicator color="#FFFFFF" size="small" />
          ) : (
            <Ionicons
              name={
                operation === 'encode'
                  ? 'copy-outline'
                  : operation === 'decode'
                  ? 'download-outline'
                  : 'time-outline'
              }
              size={20}
              color="#FFFFFF"
            />
          )}
          <Text style={styles.primaryButtonText}>{primaryLabel}</Text>
        </Pressable>
      </View>
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  root: {
    flex: 1,
    backgroundColor: '#F2F2F7',
  },
  scroll: {
    flex: 1,
  },
  scrollContent: {
    paddingBottom: 16,
  },
  section: {
    paddingHorizontal: 16,
    paddingTop: 12,
    paddingBottom: 14,
    backgroundColor: '#FFFFFF',
    borderBottomWidth: StyleSheet.hairlineWidth,
    borderBottomColor: '#C6C6C8',
  },
  sectionLabel: {
    fontSize: 13,
    fontWeight: '600',
    color: '#8E8E93',
    marginBottom: 6,
    textTransform: 'uppercase',
    letterSpacing: 0.3,
  },
  sectionHint: {
    fontSize: 13,
    color: '#8E8E93',
    marginBottom: 10,
    lineHeight: 18,
  },
  batchToggleRow: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    paddingVertical: 10,
    paddingHorizontal: 12,
    marginBottom: 12,
    borderWidth: 1,
    borderColor: '#E5E5EA',
  },
  batchToggleTextCol: {
    flex: 1,
    marginRight: 12,
  },
  batchToggleLabel: {
    fontSize: 15,
    fontWeight: '600',
    color: '#000000',
  },
  batchToggleHint: {
    fontSize: 12,
    color: '#8E8E93',
    marginTop: 2,
    lineHeight: 16,
  },
  selectionGroupDisabled: {
    opacity: 0.45,
  },
  stillBox: {
    borderWidth: StyleSheet.hairlineWidth,
    borderColor: '#C7C7CC',
    backgroundColor: '#F2F2F7',
    borderRadius: 8,
    padding: 8,
    alignItems: 'center',
  },
  stillImage: {
    width: '100%',
    height: 240,
  },
  chipRow: {
    flexDirection: 'row',
    flexWrap: 'wrap',
    gap: 8,
    paddingBottom: 10,
  },
  chip: {
    paddingHorizontal: 12,
    paddingVertical: 8,
    borderRadius: 8,
    backgroundColor: '#F2F2F7',
    borderWidth: 1,
    borderColor: '#E5E5EA',
  },
  chipActive: {
    borderColor: '#007AFF',
    backgroundColor: 'rgba(0, 122, 255, 0.08)',
  },
  chipDisabled: {
    opacity: 0.55,
  },
  chipText: {
    fontSize: 14,
    fontWeight: '600',
    color: '#3A3A3C',
  },
  chipTextActive: {
    color: '#007AFF',
  },
  chipTextDisabled: {
    color: '#8E8E93',
  },
  nestedControl: {
    marginTop: 4,
    paddingTop: 12,
    borderTopWidth: StyleSheet.hairlineWidth,
    borderTopColor: '#E5E5EA',
  },
  nestedLabel: {
    fontSize: 13,
    fontWeight: '600',
    color: '#8E8E93',
    marginBottom: 4,
    textTransform: 'uppercase',
    letterSpacing: 0.3,
  },
  nestedHint: {
    fontSize: 13,
    color: '#8E8E93',
    marginBottom: 10,
    lineHeight: 18,
  },
  channelRow: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    paddingVertical: 12,
    paddingHorizontal: 12,
    marginBottom: 8,
    borderWidth: 2,
    borderColor: 'transparent',
  },
  channelRowActive: {
    borderColor: '#007AFF',
    backgroundColor: 'rgba(0, 122, 255, 0.06)',
  },
  channelRowDisabled: {
    opacity: 0.45,
  },
  channelRowMain: {
    flex: 1,
    marginRight: 8,
  },
  channelTitle: {
    fontSize: 15,
    fontWeight: '600',
    color: '#000000',
  },
  channelTitleActive: {
    color: '#007AFF',
  },
  channelTitleDisabled: {
    color: '#8E8E93',
  },
  channelHint: {
    fontSize: 12,
    color: '#8E8E93',
    marginTop: 2,
    lineHeight: 16,
  },
  channelBadges: {
    alignItems: 'flex-end',
    gap: 4,
  },
  channelBadge: {
    fontSize: 11,
    fontWeight: '700',
    paddingHorizontal: 8,
    paddingVertical: 3,
    borderRadius: 6,
    overflow: 'hidden',
  },
  channelBadgeAuto: {
    color: '#1C7C3A',
    backgroundColor: 'rgba(28, 124, 58, 0.12)',
  },
  channelBadgePick: {
    color: '#C45C00',
    backgroundColor: 'rgba(196, 92, 0, 0.12)',
  },
  channelBadgePlatformIos: {
    color: '#7A38B5',
    backgroundColor: 'rgba(122, 56, 181, 0.12)',
  },
  channelBadgePlatformAndroid: {
    color: '#1F7A3F',
    backgroundColor: 'rgba(31, 122, 63, 0.12)',
  },
  channelBadgePlatformBoth: {
    color: '#2858A8',
    backgroundColor: 'rgba(40, 88, 168, 0.12)',
  },
  padField: {
    marginBottom: 10,
  },
  padLabel: {
    fontSize: 13,
    fontWeight: '600',
    color: '#3A3A3C',
    marginBottom: 6,
  },
  padInput: {
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    borderWidth: 1,
    borderColor: '#E5E5EA',
    paddingHorizontal: 12,
    paddingVertical: 10,
    fontSize: 15,
    color: '#000000',
  },
  padInputDisabled: {
    opacity: 0.45,
  },
  pickFileButton: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'center',
    gap: 10,
    backgroundColor: '#007AFF',
    borderRadius: 12,
    paddingVertical: 14,
    marginBottom: 12,
  },
  pickFileButtonPressed: {
    opacity: 0.88,
  },
  pickFileButtonDisabled: {
    opacity: 0.45,
  },
  pickFileButtonText: {
    fontSize: 17,
    fontWeight: '600',
    color: '#FFFFFF',
  },
  inputCard: {
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    padding: 12,
    borderWidth: 1,
    borderColor: '#E5E5EA',
  },
  inputCardHeader: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    marginBottom: 8,
  },
  inputCardTitle: {
    fontSize: 13,
    fontWeight: '600',
    color: '#8E8E93',
    textTransform: 'uppercase',
    letterSpacing: 0.3,
  },
  inputCardLabel: {
    fontSize: 15,
    fontWeight: '600',
    color: '#000000',
    marginBottom: 6,
  },
  inputCardPath: {
    fontSize: 12,
    color: '#3A3A3C',
    fontFamily: Platform.select({ ios: 'Menlo', android: 'monospace' }),
    lineHeight: 18,
  },
  inputCardPlaceholder: {
    fontSize: 13,
    color: '#8E8E93',
    lineHeight: 18,
  },
  segmented: {
    flexDirection: 'row',
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    padding: 3,
  },
  segment: {
    flex: 1,
    paddingVertical: 8,
    alignItems: 'center',
    borderRadius: 8,
  },
  segmentActive: {
    backgroundColor: '#FFFFFF',
    shadowColor: '#000',
    shadowOffset: { width: 0, height: 1 },
    shadowOpacity: 0.08,
    shadowRadius: 2,
    elevation: 1,
  },
  segmentText: {
    fontSize: 14,
    fontWeight: '600',
    color: '#8E8E93',
  },
  segmentTextActive: {
    color: '#007AFF',
  },
  dropdownTrigger: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    paddingVertical: 12,
    paddingHorizontal: 14,
    borderWidth: 1,
    borderColor: '#E5E5EA',
  },
  dropdownTriggerSpaced: {
    marginTop: 10,
  },
  dropdownTriggerText: {
    flex: 1,
    marginRight: 8,
  },
  dropdownKind: {
    fontSize: 17,
    fontWeight: '600',
    color: '#000000',
  },
  dropdownHint: {
    fontSize: 13,
    color: '#8E8E93',
    marginTop: 2,
  },
  sourceCardsRow: {
    flexDirection: 'row',
    gap: 10,
  },
  sourceCard: {
    flex: 1,
    minHeight: 72,
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    paddingVertical: 12,
    paddingHorizontal: 8,
    borderWidth: 2,
    borderColor: 'transparent',
    alignItems: 'center',
    justifyContent: 'center',
  },
  sourceCardActive: {
    borderColor: '#007AFF',
    backgroundColor: 'rgba(0, 122, 255, 0.06)',
  },
  sourceCardTitle: {
    marginTop: 6,
    fontSize: 12,
    fontWeight: '600',
    color: '#3A3A3C',
    textAlign: 'center',
  },
  sourceCardTitleActive: {
    color: '#007AFF',
  },
  resultBox: {
    backgroundColor: '#F2F2F7',
    borderRadius: 10,
    padding: 12,
    minHeight: 120,
    borderWidth: 1,
    borderColor: '#E5E5EA',
  },
  resultText: {
    fontSize: 13,
    color: '#3A3A3C',
    fontFamily: Platform.select({ ios: 'Menlo', android: 'monospace' }),
    lineHeight: 18,
  },
  modalBackdrop: {
    flex: 1,
    backgroundColor: 'rgba(0,0,0,0.35)',
    justifyContent: 'center',
    paddingHorizontal: 24,
  },
  modalSheet: {
    backgroundColor: '#FFFFFF',
    borderRadius: 14,
    maxHeight: '70%',
    paddingTop: 16,
    paddingBottom: 8,
  },
  modalTitle: {
    fontSize: 17,
    fontWeight: '600',
    color: '#000000',
    paddingHorizontal: 16,
    marginBottom: 8,
  },
  modalList: {
    maxHeight: 360,
  },
  optionRow: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    paddingVertical: 12,
    paddingHorizontal: 16,
    borderTopWidth: StyleSheet.hairlineWidth,
    borderTopColor: '#E5E5EA',
  },
  optionRowActive: {
    backgroundColor: 'rgba(0, 122, 255, 0.08)',
  },
  optionTextCol: {
    flex: 1,
    marginRight: 8,
  },
  optionKindRow: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 8,
  },
  optionKind: {
    fontSize: 16,
    fontWeight: '500',
    color: '#000000',
  },
  optionKindActive: {
    color: '#007AFF',
  },
  optionHint: {
    fontSize: 13,
    color: '#8E8E93',
    marginTop: 2,
  },
  optionPlatformBadge: {
    fontSize: 10,
    paddingHorizontal: 7,
    paddingVertical: 2,
    borderRadius: 5,
  },
  footer: {
    paddingHorizontal: 16,
    paddingTop: 12,
    paddingBottom: 8,
    backgroundColor: '#FFFFFF',
    borderTopWidth: StyleSheet.hairlineWidth,
    borderTopColor: '#C6C6C8',
  },
  primaryButton: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'center',
    gap: 8,
    backgroundColor: '#007AFF',
    borderRadius: 12,
    paddingVertical: 14,
  },
  primaryButtonPressed: {
    opacity: 0.85,
  },
  primaryButtonDisabled: {
    opacity: 0.55,
  },
  primaryButtonText: {
    fontSize: 17,
    fontWeight: '600',
    color: '#FFFFFF',
  },
});
