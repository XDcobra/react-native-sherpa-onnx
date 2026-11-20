/**
 * Writes the outputs of a segmented audio→audio run onto the input's timeline.
 *
 * Time no segment covers (before the first, between two, after the last, and
 * the range of a skipped segment) is filled with the untouched input or with
 * silence. Seams between a segment and fill are crossfaded; overlapping
 * segments are crossfaded over their overlap. The output has exactly the
 * input's length.
 */

export type AudioTimelineFill = 'input' | 'silence';

export interface AudioTimelineWriterOptions {
  /** Input length in frames; the output has exactly this length. */
  totalFrames: number;
  fill: AudioTimelineFill;
  /** Crossfade length at segment / fill seams, in frames (0 = hard cut). */
  crossfadeFrames: number;
  /** Reads `count` input frames from `start` (only called with `fill: 'input'`). */
  readInput: (start: number, count: number) => Float32Array;
  /** Appends output frames in order. */
  append: (samples: Float32Array) => void;
  /** Largest piece passed to `append` / read from the input at once. */
  chunkFrames?: number;
}

const DEFAULT_CHUNK_FRAMES = 5 * 48000;

/** Pending output of the previous segment: frames `[start, start + samples.length)`. */
type Held = { start: number; samples: Float32Array };

export class AudioTimelineWriter {
  private readonly opts: Required<AudioTimelineWriterOptions>;
  /** Frames written to the output so far. */
  private cursor = 0;
  private held: Held | null = null;
  private written = 0;

  constructor(options: AudioTimelineWriterOptions) {
    this.opts = {
      ...options,
      chunkFrames: Math.max(
        1,
        Math.trunc(options.chunkFrames ?? DEFAULT_CHUNK_FRAMES)
      ),
      crossfadeFrames: Math.max(0, Math.trunc(options.crossfadeFrames)),
      totalFrames: Math.max(0, Math.trunc(options.totalFrames)),
    };
  }

  /** Frames appended so far. */
  get framesWritten(): number {
    return this.written;
  }

  /**
   * Adds the output of the segment `[start, start + samples.length)` (input
   * frames). Segments must come in order of `start`; `holdFrames` is how much
   * of its end to keep back because the next segment overlaps it (the writer
   * always keeps at least the crossfade length).
   */
  addSegment(start: number, samples: Float32Array, holdFrames = 0): void {
    const total = this.opts.totalFrames;
    start = Math.max(0, Math.trunc(start));
    let seg = samples;
    if (start + seg.length > total) {
      seg = seg.subarray(0, Math.max(0, total - start));
    }
    if (seg.length === 0) {
      return;
    }
    const end = start + seg.length;
    const cf = this.opts.crossfadeFrames;

    let segFrom = 0; // first frame of `seg` still to write
    const held = this.held;
    this.held = null;
    if (held) {
      const heldEnd = held.start + held.samples.length;
      if (start >= heldEnd) {
        // Adjacent or gap after the previous segment.
        if (start > heldEnd) {
          this.writeFadeOut(held);
          this.writeFill(heldEnd, start);
          segFrom = this.writeFadeIn(start, seg);
        } else {
          this.emit(held.samples);
        }
      } else {
        // Overlap: crossfade the previous segment's tail into this one.
        const before = Math.max(0, start - held.start);
        if (before > 0) {
          this.emit(held.samples.subarray(0, before));
        }
        const ovStart = Math.max(start, held.start);
        const ovEnd = Math.min(heldEnd, end);
        const n = ovEnd - ovStart;
        if (n > 0) {
          const mixed = new Float32Array(n);
          const a = held.samples.subarray(
            ovStart - held.start,
            ovEnd - held.start
          );
          const b = seg.subarray(ovStart - start, ovEnd - start);
          for (let i = 0; i < n; i++) {
            const w = (i + 0.5) / n;
            mixed[i] = a[i]! * (1 - w) + b[i]! * w;
          }
          this.emit(mixed);
        }
        if (ovEnd < heldEnd) {
          // This segment lies inside the previous one: keep the rest of the previous.
          this.held = {
            start: ovEnd,
            samples: held.samples.subarray(ovEnd - held.start),
          };
          return;
        }
        segFrom = ovEnd - start;
      }
    } else if (start > this.cursor) {
      this.writeFill(this.cursor, start);
      segFrom = this.writeFadeIn(start, seg);
    } else if (start < this.cursor) {
      // Starts before what is written (overlaps output already final).
      segFrom = this.cursor - start;
    }

    const keep = Math.min(
      seg.length - segFrom,
      Math.max(cf, Math.trunc(holdFrames))
    );
    const writeTo = seg.length - keep;
    if (writeTo > segFrom) {
      this.emit(seg.subarray(segFrom, writeTo));
      segFrom = writeTo;
    }
    if (segFrom < seg.length) {
      this.held = { start: start + segFrom, samples: seg.subarray(segFrom) };
    }
  }

  /** Writes what is left: the held tail and fill up to the input's end. */
  finish(): void {
    const total = this.opts.totalFrames;
    const held = this.held;
    this.held = null;
    if (held) {
      const heldEnd = held.start + held.samples.length;
      if (heldEnd < total) {
        this.writeFadeOut(held);
      } else {
        this.emit(held.samples);
      }
    }
    if (this.cursor < total) {
      this.writeFill(this.cursor, total);
    }
  }

  private fillSlice(start: number, count: number): Float32Array {
    if (this.opts.fill === 'silence' || count <= 0) {
      return new Float32Array(Math.max(0, count));
    }
    const got = this.opts.readInput(start, count);
    if (got.length === count) {
      return got;
    }
    const padded = new Float32Array(count);
    padded.set(got.subarray(0, Math.min(got.length, count)));
    return padded;
  }

  private writeFill(from: number, to: number): void {
    const chunk = this.opts.chunkFrames;
    for (let pos = from; pos < to; pos += chunk) {
      this.emit(this.fillSlice(pos, Math.min(chunk, to - pos)));
    }
  }

  /** Writes the held segment tail fading into the fill under it. */
  private writeFadeOut(held: Held): void {
    const n = held.samples.length;
    const cf = Math.min(this.opts.crossfadeFrames, n);
    const plain = n - cf;
    if (plain > 0) {
      this.emit(held.samples.subarray(0, plain));
    }
    if (cf > 0) {
      const under = this.fillSlice(held.start + plain, cf);
      const out = new Float32Array(cf);
      for (let i = 0; i < cf; i++) {
        const w = (i + 0.5) / cf;
        out[i] = held.samples[plain + i]! * (1 - w) + under[i]! * w;
      }
      this.emit(out);
    }
  }

  /** Writes the head of a segment fading in from the fill; returns frames used. */
  private writeFadeIn(start: number, seg: Float32Array): number {
    const cf = Math.min(this.opts.crossfadeFrames, seg.length);
    if (cf === 0) {
      return 0;
    }
    const under = this.fillSlice(start, cf);
    const out = new Float32Array(cf);
    for (let i = 0; i < cf; i++) {
      const w = (i + 0.5) / cf;
      out[i] = under[i]! * (1 - w) + seg[i]! * w;
    }
    this.emit(out);
    return cf;
  }

  private emit(samples: Float32Array): void {
    if (samples.length === 0) {
      return;
    }
    this.opts.append(samples);
    this.cursor += samples.length;
    this.written += samples.length;
  }
}
