import type { ModelCategory, Quantization, SizeTier } from '../types';

export type SourceArchiveFormat = 'tar.bz2' | 'tar.gz' | 'tar.xz' | 'tar.zst';

export type SourceAssetLayout =
  | {
      kind: 'archive';
      format: SourceArchiveFormat;
      extract: boolean;
    }
  | {
      kind: 'folder';
      format: 'none';
      extract: false;
    };

export interface SourceAssetEntry {
  relativePath: string;
  url: string;
  bytes?: number;
  sha256?: string;
}

export interface SourceModel {
  id: string;
  displayName: string;
  category: ModelCategory;
  layout: SourceAssetLayout;
  assets: SourceAssetEntry[];
  bytes: number;
  modelType?: string;
  languages?: string[];
  quantization?: Quantization;
  sizeTier?: SizeTier;
  isStreaming?: boolean;
  supportsQnn?: boolean;
  isHardwareSpecificUnsupported?: boolean;
}

/**
 * A lexicon file a source publishes as a single asset, with no language parsing. The
 * catalog layer adds the language fields.
 */
export interface SourceLexicon {
  /** File name, `lexicon-<id>.txt`. */
  fileName: string;
  url: string;
  bytes?: number;
  sha256?: string;
}

export interface RequestPolicy {
  retries?: number;
  initialDelayMs?: number;
  maxDelayMs?: number;
  /** Per-request bound in ms (default 30000; 0 disables). Metadata requests only. */
  timeoutMs?: number;
}

export interface SourceFetchContext {
  sourceId: string;
  headers: Readonly<Record<string, string>>;
  baseUrl?: string;
  token?: string;
  tokenScheme?: 'Bearer' | string;
  requestPolicy: Readonly<RequestPolicy>;
  signal?: AbortSignal;
}

export interface SourceProvider {
  readonly id: string;
  readonly label: string;
  supportsCategory(category: ModelCategory): boolean;
  listModels(
    category: ModelCategory,
    ctx: SourceFetchContext
  ): Promise<SourceModel[]>;
  /**
   * Lexicon assets the source publishes (optional; a source without lexicons omits it).
   * Pure data: which model uses which lexicon is not decided here.
   */
  listLexicons?(ctx: SourceFetchContext): Promise<SourceLexicon[]>;
  getChecksums?(
    category: ModelCategory,
    ctx: SourceFetchContext
  ): Promise<Map<string, string> | undefined>;
  defaultHeaders?(): Readonly<Record<string, string>>;
}

export function isArchiveLayout(
  layout: SourceAssetLayout
): layout is Extract<SourceAssetLayout, { kind: 'archive' }> {
  return layout.kind === 'archive';
}

export function isFolderLayout(
  layout: SourceAssetLayout
): layout is Extract<SourceAssetLayout, { kind: 'folder' }> {
  return layout.kind === 'folder';
}
