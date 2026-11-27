import { assertFileSourceSupportedOnPlatform } from '../fileio/platformValidation';
import type { FileSource } from '../fileio/types';
import { sdkError } from '../sdkError';
import { VideoBufferErrorCode } from './types';

/**
 * Burned-in text and captions. The description crosses the bridge as is;
 * the platform's text engine (CoreText on iOS, `StaticLayout` on Android) lays
 * it out and draws it on the GPU compositor, for the preview and for the
 * export alike. Nothing is rasterised in JS.
 *
 * Sizes are fractions: `style.size` of the frame's short side; `stroke.width`,
 * `shadow` offsets / blur and `box` padding / radius of the font size;
 * `position` and `maxWidth` of the frame. Colours are CSS hex strings
 * (`#rgb`, `#rgba`, `#rrggbb`, `#rrggbbaa`).
 */

export type VideoTextAlign = 'left' | 'center' | 'right';

export interface VideoTextStroke {
  /** Thickness outside the glyph outline, of the font size. Default 0.08. */
  width?: number;
  /** Default `#000000`. */
  color?: string;
}

export interface VideoTextShadow {
  /** Offsets and blur (the Gaussian's sigma) of the font size. Default 0 / 0.06 / 0.05. */
  dx?: number;
  dy?: number;
  blur?: number;
  /** Default `#000000d9`. */
  color?: string;
}

export interface VideoTextBox {
  /** Default `#0000009e` for a caption box, `#30d158` for a highlight box. */
  color?: string;
  /** Of the font size, on every side. Default 0.4 (caption box) / 0.12 (highlight box). */
  padding?: number;
  /** Corner radius, of the font size. Default 0.25 / 0.2. */
  radius?: number;
}

export interface VideoTextStyle {
  /** An installed family; unknown names fall back to the system font. */
  fontFamily?: string;
  /**
   * A font file (TTF / OTF). Wins over `fontFamily`. The preview takes
   * `{ kind: 'fs', path }` only; the export takes any local source.
   */
  fontFile?: FileSource;
  /** CSS weight 100..900. Default 400. */
  weight?: number;
  italic?: boolean;
  /** Of the frame's short side. Default 0.05. */
  size?: number;
  /** Default `#ffffff`. */
  color?: string;
  stroke?: VideoTextStroke;
  shadow?: VideoTextShadow;
  /** The caption box behind the text. */
  box?: VideoTextBox;
  /** Absolute line alignment inside the block, also for right-to-left text. Default `center`. */
  align?: VideoTextAlign;
}

/**
 * One word for highlighting, `[fromUs, toUs)` on the output timeline. `words`
 * has one entry per whitespace-separated word of `text`, in order; or every
 * entry carries `utf16Start` / `utf16End`, a UTF-16 code unit range of the text.
 */
export interface VideoTextWord {
  fromUs: number;
  toUs: number;
  utf16Start?: number;
  utf16End?: number;
}

export interface VideoTextHighlight {
  /** Text colour of the active word. */
  color?: string;
  /** A box behind the active word. */
  box?: VideoTextBox;
}

export interface VideoText {
  /** UTF-8 text; `\n` breaks a line. Emoji, right-to-left scripts and mixed scripts work. */
  text: string;
  /** Visible for `fromUs <= t < toUs` on the output timeline (a preview without a composition: the clip's own timeline). */
  fromUs: number;
  toUs: number;
  style?: VideoTextStyle;
  /** Where the text block's `anchor` sits, fractions of the frame. Default `{ x: 0.5, y: 0.85 }`. */
  position?: { x: number; y: number };
  /** Which point of the block sits at `position`, 0..1 of the block. Default the centre. */
  anchor?: { x: number; y: number };
  /** Widest block, of the frame width (before `scale`). Default 0.9. */
  maxWidth?: number;
  /** Multiplies the size, the padding and the width. Default 1. */
  scale?: number;
  /** Multiplies the alpha of the whole text. Default 1. */
  opacity?: number;
  words?: VideoTextWord[];
  highlight?: VideoTextHighlight;
}

function isFiniteNumber(v: unknown): v is number {
  return typeof v === 'number' && Number.isFinite(v);
}

function fail(at: string, what: string): never {
  throw sdkError(VideoBufferErrorCode.INVALID_ARGUMENT, `${at}${what}`);
}

/**
 * Shape checks with clear messages before anything crosses the bridge; the
 * native text stage validates ranges and colours too.
 */
export function normalizeVideoTexts(
  texts: VideoText[] | undefined,
  what = 'texts',
  options: { fontFileKind?: 'any' | 'fs' } = {}
): VideoText[] | undefined {
  if (texts === undefined) {
    return undefined;
  }
  if (!Array.isArray(texts)) {
    fail(what, ' must be an array');
  }
  return texts.map((t, i) => {
    const at = `${what}[${i}]`;
    if (t == null || typeof t !== 'object') {
      fail(at, ' must be an object');
    }
    if (typeof t.text !== 'string' || t.text.length === 0) {
      fail(at, '.text must be a non-empty string');
    }
    if (
      !isFiniteNumber(t.fromUs) ||
      !isFiniteNumber(t.toUs) ||
      t.fromUs < 0 ||
      t.toUs <= t.fromUs
    ) {
      fail(at, ' needs finite 0 <= fromUs < toUs');
    }
    const fontFile = t.style?.fontFile;
    if (fontFile !== undefined) {
      if (fontFile == null || typeof fontFile !== 'object') {
        fail(at, '.style.fontFile must be a FileSource');
      }
      assertFileSourceSupportedOnPlatform(fontFile);
      if (options.fontFileKind === 'fs' && fontFile.kind !== 'fs') {
        fail(
          at,
          ".style.fontFile of a preview must be { kind: 'fs', path } (copy the font to a local file first)"
        );
      }
    }
    if (t.words !== undefined) {
      if (!Array.isArray(t.words)) {
        fail(at, '.words must be an array');
      }
      t.words.forEach((w, k) => {
        if (
          w == null ||
          !isFiniteNumber(w.fromUs) ||
          !isFiniteNumber(w.toUs) ||
          w.toUs <= w.fromUs
        ) {
          fail(`${at}.words[${k}]`, ' needs finite fromUs < toUs');
        }
      });
    }
    return {
      ...t,
      fromUs: Math.trunc(t.fromUs),
      toUs: Math.trunc(t.toUs),
      words: t.words?.map((w) => ({
        ...w,
        fromUs: Math.trunc(w.fromUs),
        toUs: Math.trunc(w.toUs),
      })),
    };
  });
}

/**
 * The preview takes its texts as one JSON string (`textsJson`): the player's
 * options cross the bridge as flat values. A `fontFile` becomes its path.
 */
export function videoTextsToJson(
  texts: VideoText[] | undefined
): string | undefined {
  if (!texts || texts.length === 0) {
    return undefined;
  }
  return JSON.stringify(
    texts.map((t) => {
      const f = t.style?.fontFile;
      if (f && f.kind === 'fs') {
        return { ...t, style: { ...t.style, fontFile: f.path } };
      }
      return t;
    })
  );
}
