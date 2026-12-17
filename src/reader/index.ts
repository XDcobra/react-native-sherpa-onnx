/**
 * Reader API: reading structure (EPUB, FB2, MOBI, PDF) or page images →
 * ReaderDocument with stable block IDs → native, virtualized ReaderView
 * (Fabric only). See docs/reader.md.
 */
export { ReaderView } from './ReaderView';
export {
  createReadAloudTimeline,
  splitWords,
  useReadAloudHighlights,
} from './readAloud';
export type {
  CreateReadAloudTimelineOptions,
  ReadAloudAlignedWord,
  ReadAloudHighlightOptions,
  ReadAloudPosition,
  ReadAloudTimeline,
  ReadAloudUnit,
} from './readAloud';
export {
  compareLocators,
  computeDocumentKey,
  createReaderDocument,
  createReaderTextSlice,
  formatBlockId,
  getReaderBlocks,
  getReaderSentences,
  getReaderToc,
  insertSection,
  loadReaderDocument,
  locatorAtTextOffset,
  mapTextRanges,
  parseBlockId,
  releaseReaderDocument,
  remapLocator,
  removeSection,
} from './api';
export {
  attachReaderPageText,
  loadReaderRecognition,
  recognizeReaderPages,
  saveReaderRecognition,
} from './ocr';
export type { RecognizeReaderPagesOptions } from './ocr';
export type {
  CreateReaderDocumentOptions,
  LoadReaderDocumentOptions,
} from './api';
export { READER_STRUCTURE_VERSION, READER_TEXT_HASH_VERSION } from './types';
export type {
  ReaderAppBlock,
  ReaderAppSection,
  ReaderBlock,
  ReaderTextStyleRun,
  ReaderBlockType,
  ReaderDocument,
  ReaderDocumentFormat,
  ReaderDocumentMetadata,
  ReaderFollowChange,
  ReaderFollowOptions,
  ReaderHighlight,
  ReaderHighlightStyle,
  ReaderInsert,
  ReaderInsertTarget,
  ReaderJump,
  ReaderJumpCause,
  ReaderLocator,
  ReaderMarker,
  ReaderPageDisplay,
  ReaderRange,
  ReaderSectionInfo,
  ReaderSelectionAction,
  ReaderSelectionMenuItem,
  ReaderSelectionSnap,
  ReaderSentence,
  ReaderTextSlice,
  ReaderTap,
  ReaderTocEntry,
  ReaderTheme,
  ReaderViewHandle,
  ReaderViewProps,
  ReaderVisibleRange,
} from './types';

export type { ReaderErrorCode } from './api';
