export type RootStackParamList = {
  Home: undefined;
  STT: undefined;
  TTS: undefined;
  STTStreaming: undefined;
  TTSStreaming: undefined;
  Punctuation: undefined;
  PunctuationStreaming: undefined;
  OfflinePipelineShowcase: undefined;
  LivePipelineShowcase: undefined;
  GenerateTimestamp: undefined;
  DownloadShowcase: undefined;
  Lexicons: undefined;
  VAD: undefined;
  KeywordSpotting: undefined;
  AudioTagging: undefined;
  SegmentationShowcase: undefined;
  Diarization: undefined;
  DiarizationStreaming: undefined;
  SpeakerIdentification: undefined;
  LanguageIdentification: undefined;
  Enhancement: undefined;
  EnhancementStreaming: undefined;
  Separation: undefined;
  Settings: undefined;
  FileIO: undefined;
  AudioVisualization: undefined;
  OCR: undefined;
  VideoPreview: { autoBench?: boolean } | undefined;
  Composition:
    | { autoMatrix?: boolean; autoTimeline?: boolean; autoSync?: boolean }
    | undefined;
  AudioMix: undefined;
  VideoOcrPipeline: undefined;
  Documents: undefined;
  Reader: undefined;
  MicInputRouting: undefined;
};

export type FeatureId =
  | 'stt'
  | 'tts'
  | 'stt_streaming'
  | 'tts_streaming'
  | 'punctuation'
  | 'punctuation_streaming'
  | 'offline_pipeline_showcase'
  | 'live_pipeline_showcase'
  | 'generate_timestamp'
  | 'download_showcase'
  | 'lexicons'
  | 'vad'
  | 'keyword_spotting'
  | 'audio_tagging'
  | 'segmentation_showcase'
  | 'diarization'
  | 'diarization_streaming'
  | 'speaker_identification'
  | 'language_identification'
  | 'enhancement'
  | 'enhancement_streaming'
  | 'separation'
  | 'fileio'
  | 'audio_visualization'
  | 'ocr'
  | 'video_preview'
  | 'composition'
  | 'audio_mix'
  | 'video_ocr_pipeline'
  | 'documents'
  | 'reader'
  | 'mic_input_routing';

export interface Feature {
  id: FeatureId;
  title: string;
  description: string;
  icon: string;
  screen: keyof RootStackParamList;
  implemented: boolean;
}
