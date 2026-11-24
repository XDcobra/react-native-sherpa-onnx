import { memo, useMemo } from 'react';
import { StyleSheet, View } from 'react-native';
import { Canvas, Path, Skia } from '@shopify/react-native-skia';

type Props = {
  /** `[min, max]` per bucket (one channel), as `AudioPeaks.copyInto` writes them. */
  peaks: Float32Array;
  /** Buckets in `peaks` (a longer array is allowed: only this many are drawn). */
  count: number;
  /** Floats per bucket in `peaks` (channels * 2) and the channel to draw. */
  stride?: number;
  channel?: number;
  width: number;
  height: number;
  color?: string;
};

/**
 * Peaks as one vertical line per bucket, drawn as a single Skia path. The
 * path is built from the typed array (the values never become a JS array).
 */
function WaveformCanvasImpl(props: Props) {
  const {
    peaks,
    count,
    stride = 2,
    channel = 0,
    width,
    height,
    color = '#2563EB',
  } = props;
  const path = useMemo(() => {
    const p = Skia.PathBuilder.Make();
    if (count <= 0 || width <= 0) return p.build();
    const mid = height / 2;
    const step = width / count;
    for (let i = 0; i < count; i += 1) {
      const lo = peaks[i * stride + channel * 2] ?? 0;
      const hi = peaks[i * stride + channel * 2 + 1] ?? 0;
      const x = (i + 0.5) * step;
      // At least a hairline so silence stays visible as a flat line.
      const y1 = mid - Math.max(hi, 0) * mid;
      const y2 = mid - Math.min(lo, 0) * mid;
      p.moveTo(x, y1);
      p.lineTo(x, Math.max(y2, y1 + 0.5));
    }
    return p.build();
  }, [peaks, count, stride, channel, width, height]);
  return (
    <View style={[styles.box, { width, height }]}>
      <Canvas style={{ width, height }}>
        <Path
          path={path}
          color={color}
          style="stroke"
          strokeWidth={Math.max(1, (width / Math.max(count, 1)) * 0.8)}
        />
      </Canvas>
    </View>
  );
}

export const WaveformCanvas = memo(WaveformCanvasImpl);

const styles = StyleSheet.create({
  box: { backgroundColor: '#F3F4F6', borderRadius: 4, overflow: 'hidden' },
});
