// A QR code to scan.
//
// The hub's Matter bridge hands out its own onboarding payload — the "MT:…"
// string a controller scans to join the hub's fabric (Google Home, Alexa and
// the Matter-certified apps all read one).  Apple Home has no camera for it, so
// there the person types the digits instead; both come from the same window.
//
// The code is drawn module by module out of react-native-svg (the app already
// uses it for its icons) from the matrix that qrcode-generator computes — one
// package with no dependencies of its own, and no native module beyond the SVG
// one that is already there.
import { useMemo } from 'react';
import Svg, { Rect } from 'react-native-svg';
import qrcode from 'qrcode-generator';
import { View } from './kit';

export interface QrCodeProps {
  /** What the code says — the "MT:…" payload. */
  value: string;
  /** The side of the square, in points. */
  size?: number;
  /** The ink of the modules. */
  color?: string;
  /** The paper behind them. */
  background?: string;
}

export function QrCode({ value, size = 180, color = '#1a1813', background = '#ffffff' }: QrCodeProps) {
  // The modules and their count. The quiet zone around the code is the four
  // modules a scanner needs to find the edge — without it the code is hard
  // to read. The viewBox is in modules, so the drawing scales to any size.
  const { cells, count } = useMemo(() => {
    if (!value) return { cells: [] as boolean[], count: 0 };
    // Type number 0 means "pick the smallest that fits"; the correction level
    // is M — enough for a phone camera reading a screen.
    const qr = qrcode(0, 'M');
    qr.addData(value);
    qr.make();
    const n = qr.getModuleCount();
    const out: boolean[] = new Array(n * n).fill(false);
    for (let row = 0; row < n; row++) {
      for (let col = 0; col < n; col++) out[row * n + col] = qr.isDark(row, col);
    }
    return { cells: out, count: n };
  }, [value]);

  if (!value || count === 0) return null;

  return (
    <View
      accessibilityLabel="QR code to scan"
      style={{ padding: 12, backgroundColor: background, borderRadius: 12 }}
    >
      <Svg width={size} height={size} viewBox={`0 0 ${count + 8} ${count + 8}`}>
        {cells.map((dark, i) =>
          dark ? (
            <Rect
              key={i}
              x={(i % count) + 4}
              y={Math.floor(i / count) + 4}
              width={1}
              height={1}
              fill={color}
            />
          ) : null,
        )}
      </Svg>
    </View>
  );
}
