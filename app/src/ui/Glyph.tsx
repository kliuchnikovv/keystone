import Svg, { Path, Circle, Rect } from 'react-native-svg';
import type { ReactNode } from 'react';

import { APPLIANCE_GLYPHS, isApplianceGlyph, type ApplianceGlyph } from './applianceGlyphs';

// Real icons: one component per device kind, tab and marker, drawn with the same
// lucide geometry as the design mockups (24×24 grid, round caps, 2 px stroke).
//
// Beside these there are the appliance glyphs — what a socket is *for*, which the
// person picks per device (applianceGlyphs.ts, generated from app/glyphs/*.svg).
// They are drawn from a path table rather than written out here, because they come
// from Tabler and from our own pen in the same geometry and there are forty of them.
export type UiGlyphName =
  | 'light' | 'switch' | 'sensor' | 'occupancy' | 'contact' | 'cover' | 'lock' | 'climate' | 'button'
  | 'phone'
  | 'home' | 'automation' | 'hub' | 'history' | 'plus' | 'group' | 'pencil' | 'chevron' | 'back' | 'play' | 'check'
  | 'bolt' | 'chip' | 'signal' | 'eye' | 'eyeOff' | 'battery' | 'humidity' | 'plug'
  | 'settings' | 'chevronRight' | 'trash' | 'wifi' | 'timer' | 'schedule' | 'rule' | 'scene' | 'room' | 'qr';

export type { ApplianceGlyph };
export type GlyphName = UiGlyphName | ApplianceGlyph;

export interface GlyphProps {
  name: GlyphName;
  size?: number;
  color: string;
  /** Fills the main shape at low opacity: reads as "this one is on". */
  filled?: boolean;
}

type Stroke = {
  stroke: string;
  strokeWidth: number;
  strokeLinecap: 'round';
  strokeLinejoin: 'round';
  fill: string;
};
type Solid = Stroke & { fillOpacity: number };

export function Glyph({ name, size = 20, color, filled = false }: GlyphProps) {
  const stroke = Math.max(1.6, Math.round((size / 24) * 2 * 10) / 10);
  const c: Stroke = {
    stroke: color,
    strokeWidth: stroke,
    strokeLinecap: 'round',
    strokeLinejoin: 'round',
    fill: 'none',
  };
  const on: Solid = { ...c, fill: color, fillOpacity: 0.22 };

  return (
    <Svg
      width={size}
      height={size}
      viewBox="0 0 24 24"
      accessible={false}
      importantForAccessibility="no-hide-descendants"
    >
      {icon(name, c, on)}
    </Svg>
  );
}

function icon(name: GlyphName, c: Stroke, on: Solid): ReactNode {
  // What a device is for: a path table, stroke only. These say "this socket is the
  // kettle", and the tile behind them already says whether it is on, so they are not
  // filled the way the device-type glyphs are.
  if (isApplianceGlyph(name)) {
    return APPLIANCE_GLYPHS[name].map((d, i) => <Path key={i} d={d} {...c} />);
  }
  switch (name) {
    /* ---- devices ---- */
    case 'light':
      return (
        <>
          <Path d="M12 2C8 2 5 5 5 9c0 3 2 5 4 6v5h6v-5c2-1 4-3 4-6 0-4-3-7-7-7z" {...on} />
          <Path d="M9 22h6" {...c} />
        </>
      );
    case 'switch':
      return (
        <>
          <Path d="M9 2v6L4 18a2 2 0 0 0 1.7 3h12.6A2 2 0 0 0 20 18L15 8V2" {...on} />
          <Path d="M9 2h6" {...c} />
        </>
      );
    case 'sensor':
      return (
        <>
          <Path d="M14 4v10.54a4 4 0 1 1-4 0V4a2 2 0 0 1 4 0z" {...on} />
          <Path d="M12 8v6" {...c} />
        </>
      );
    case 'occupancy':
      return (
        <>
          <Path d="M3 7V5a2 2 0 0 1 2-2h2" {...c} />
          <Path d="M17 3h2a2 2 0 0 1 2 2v2" {...c} />
          <Path d="M21 17v2a2 2 0 0 1-2 2h-2" {...c} />
          <Path d="M7 21H5a2 2 0 0 1-2-2v-2" {...c} />
          <Circle cx="12" cy="12" r="2.5" {...on} />
        </>
      );
    case 'contact':
      return (
        <>
          <Path d="M13 4h3a2 2 0 0 1 2 2v14" {...on} />
          <Path d="M2 20h3" {...c} />
          <Path d="M13 20h9" {...c} />
          <Path d="M6 8v12a2 2 0 0 0 2 2h2" {...c} />
        </>
      );
    case 'cover':
      return (
        <>
          <Rect x="3" y="3" width="18" height="18" rx="2" {...on} />
          <Path d="M3 8h18M3 16h18" {...c} />
        </>
      );
    case 'lock':
      return (
        <>
          <Rect x="3" y="11" width="18" height="11" rx="2" {...on} />
          <Path d="M7 11V7a5 5 0 0 1 10 0v4" {...c} />
        </>
      );
    case 'climate':
      return (
        <>
          <Circle cx="12" cy="12" r="4" {...on} />
          <Path d="M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M4.93 19.07l1.41-1.41M17.66 6.34l1.41-1.41" {...c} />
        </>
      );
    case 'button':
      return (
        <>
          <Circle cx="12" cy="12" r="10" {...c} />
          <Circle cx="12" cy="12" r="3" {...on} />
        </>
      );
    case 'phone':
      // A phone that reports where its owner is.
      return (
        <>
          <Rect x="6" y="2" width="12" height="20" rx="2.5" {...c} />
          <Path d="M10.5 18.5h3" {...c} />
        </>
      );

    /* ---- tab bar ---- */
    case 'group':
      // Several things stacked: a group is more than one device, acting as one.
      return (
        <>
          <Path d="M12 2l9 5-9 5-9-5z" {...on} />
          <Path d="M3 12l9 5 9-5" {...c} />
          <Path d="M3 17l9 5 9-5" {...c} />
        </>
      );
    case 'home':
      return (
        <>
          <Path d="M3 9l9-7 9 7v11a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z" {...on} />
          <Path d="M9 22V12h6v10" {...c} />
        </>
      );
    case 'automation':
      return (
        <>
          <Path d="M21 4h-7M10 4H3M21 12h-9M8 12H3M21 20h-5M12 20H3" {...c} />
          <Circle cx="14" cy="4" r="2" {...on} />
          <Circle cx="12" cy="12" r="2" {...on} />
          <Circle cx="16" cy="20" r="2" {...on} />
        </>
      );
    case 'hub':
      return (
        <>
          <Path d="M21 8v8a2 2 0 0 1-1 1.73l-7 4a2 2 0 0 1-2 0l-7-4A2 2 0 0 1 3 16V8a2 2 0 0 1 1-1.73l7-4a2 2 0 0 1 2 0l7 4A2 2 0 0 1 21 8z" {...on} />
          <Path d="m3.3 7 8.7 5 8.7-5" {...c} />
          <Path d="M12 22V12" {...c} />
        </>
      );
    case 'history':
      return (
        <>
          <Circle cx="12" cy="12" r="10" {...on} />
          <Path d="M12 6v6l4 2" {...c} />
        </>
      );

    /* ---- actions & markers ---- */
    case 'plus':
      return <Path d="M5 12h14M12 5v14" {...c} />;
    case 'pencil':
      return (
        <>
          <Path d="M17 3a2.85 2.83 0 1 1 4 4L7.5 20.5 2 22l1.5-5.5Z" {...on} />
          <Path d="M15 5l4 4" {...c} />
        </>
      );
    case 'chevron':
      return <Path d="m9 18 6-6-6-6" {...c} />;
    case 'back':
      return <Path d="m15 18-6-6 6-6" {...c} />;
    case 'play':
      return <Path d="m6 3 14 9-14 9z" {...on} />;
    case 'check':
      return <Path d="M20 6 9 17l-5-5" {...on} />;
    case 'bolt':
      return (
        <Path
          d="M4 14a1 1 0 0 1-.78-1.63l9.9-10.2a.5.5 0 0 1 .86.46l-1.92 6.02A1 1 0 0 0 13 10h7a1 1 0 0 1 .78 1.63l-9.9 10.2a.5.5 0 0 1-.86-.46l1.92-6.02A1 1 0 0 0 11 14z"
          {...on}
        />
      );
    case 'chip':
      return (
        <>
          <Rect x="4" y="4" width="16" height="16" rx="2" {...on} />
          <Rect x="9" y="9" width="6" height="6" {...c} />
          <Path d="M9 2v2M15 2v2M9 20v2M15 20v2M2 9h2M2 15h2M20 9h2M20 15h2" {...c} />
        </>
      );
    case 'signal':
      return (
        <>
          <Path d="M2 8.8a15 15 0 0 1 20 0" {...c} />
          <Path d="M5 12.6a11 11 0 0 1 14 0" {...c} />
          <Path d="M8.5 16.1a6 6 0 0 1 7 0" {...on} />
          <Path d="M12 20h.01" {...c} />
        </>
      );
    case 'eye':
      return (
        <>
          <Path d="M2 12s3.5-7 10-7 10 7 10 7-3.5 7-10 7-10-7-10-7Z" {...c} />
          <Circle cx="12" cy="12" r="3" {...on} />
        </>
      );
    case 'eyeOff':
      return (
        <>
          <Path d="M9.9 9.9a3 3 0 1 0 4.2 4.2" {...c} />
          <Path d="M10.7 5.1A10.4 10.4 0 0 1 12 5c6.5 0 10 7 10 7a13 13 0 0 1-1.7 2.7" {...c} />
          <Path d="M6.6 6.6A13.5 13.5 0 0 0 2 12s3.5 7 10 7a9.7 9.7 0 0 0 5.4-1.6" {...c} />
          <Path d="M2 2l20 20" {...c} />
        </>
      );
    case 'battery':
      return (
        <>
          <Rect x="2" y="7" width="18" height="10" rx="2" {...c} />
          <Rect x="4" y="9" width="11" height="6" rx="1" {...on} />
          <Path d="M22 10v4" {...c} />
        </>
      );
    case 'humidity':
      return (
        <>
          <Path d="M12 2.5c-3 4-6 7.5-6 11a6 6 0 0 0 12 0c0-3.5-3-7-6-11z" {...on} />
        </>
      );
    case 'plug':
      return (
        <>
          <Circle cx="12" cy="12" r="9" {...c} />
          {/* ground pin: vertical bars at 0° and 180° (top and bottom), a bit shorter */}
          <Rect x="11" y="4" width="2" height="4" rx="1" {...c} />
          <Rect x="11" y="16" width="2" height="4" rx="1" {...c} />
          {/* socket holes at 90° and 270° (left and right), a bit wider */}
          <Circle cx="8" cy="12" r="1.8" {...c} />
          <Circle cx="16" cy="12" r="1.8" {...c} />
        </>
      );

    /* ---- the shell: settings, rows, and what the «+» menu offers ---- */
    case 'settings':
      return (
        <>
          {/* the sun of the mockup: a ring with rays */}
          <Circle cx="12" cy="12" r="3.5" {...on} />
          <Path d="M12 2v3M12 19v3M4.9 4.9l2.1 2.1M17 17l2.1 2.1M2 12h3M19 12h3M4.9 19.1 7 17M17 7l2.1-2.1" {...c} />
        </>
      );
    case 'chevronRight':
      return <Path d="m9 18 6-6-6-6" {...c} />;
    case 'trash':
      return (
        <>
          <Path d="M3 6h18M8 6V4h8v2M6 6l1 14h10l1-14" {...c} />
          <Path d="M10 11v6M14 11v6" {...c} />
        </>
      );
    case 'wifi':
      return (
        <>
          <Path d="M2 8.8a15 15 0 0 1 20 0" {...c} />
          <Path d="M5 12.6a11 11 0 0 1 14 0" {...c} />
          <Path d="M8.5 16.1a6 6 0 0 1 7 0" {...on} />
          <Path d="M12 20h.01" {...c} />
        </>
      );
    case 'timer':
      return (
        <>
          <Path d="M10 2h4M12 8v6l4 2" {...c} />
          <Circle cx="12" cy="14" r="8" {...on} />
        </>
      );
    case 'schedule':
      return (
        <>
          <Circle cx="12" cy="12" r="9" {...on} />
          <Path d="M12 7v5l3 2" {...c} />
        </>
      );
    case 'rule':
      return (
        <>
          <Path d="M4 7h10M4 12h7M4 17h12" {...c} />
          <Path d="m18 15 2 2-6 6-3 1 1-3Z" {...on} />
        </>
      );
    case 'scene':
      return (
        <Path d="m12 3 2.5 5 5.5.8-4 3.9 1 5.5L12 15.8 6.9 18.2l1-5.5-4-3.9 5.5-.8L12 3Z" {...on} />
      );
    case 'room':
      return (
        <>
          <Path d="M3 10.5 12 3l9 7.5" {...c} />
          <Path d="M5 9.5V20h14V9.5" {...on} />
        </>
      );
    case 'qr':
      return (
        <>
          <Rect x="3" y="3" width="7" height="7" rx="1" {...c} />
          <Rect x="14" y="3" width="7" height="7" rx="1" {...c} />
          <Rect x="3" y="14" width="7" height="7" rx="1" {...c} />
          <Path d="M14 14h3v3h-3zM19 19h2v2h-2z" {...on} />
        </>
      );
  }
}