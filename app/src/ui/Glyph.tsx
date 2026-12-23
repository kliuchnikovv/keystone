import Svg, { Path, Circle, Rect } from 'react-native-svg';
import type { ReactNode } from 'react';

// Real icons: one component per device kind, tab and marker, drawn with the same
// lucide geometry as the design mockups (24×24 grid, round caps, 2 px stroke).
export type GlyphName =
  | 'light' | 'switch' | 'sensor' | 'occupancy' | 'contact' | 'cover' | 'lock' | 'climate' | 'button'
  | 'phone'
  | 'home' | 'automation' | 'hub' | 'history' | 'plus' | 'pencil' | 'chevron' | 'back' | 'play' | 'check'
  | 'bolt' | 'chip' | 'signal' | 'eye' | 'eyeOff' | 'battery' | 'humidity' | 'plug'
  | 'settings' | 'chevronRight' | 'trash' | 'wifi' | 'timer' | 'schedule' | 'rule' | 'scene' | 'room' | 'qr'
  // What a socket is used for (src/model/roles.ts): the appliance, not the plug.
  | 'lamp' | 'stringLights' | 'fan' | 'heater' | 'airConditioner' | 'humidifier' | 'airPurifier'
  | 'kettle' | 'coffee' | 'fridge' | 'microwave' | 'dishwasher' | 'oven'
  | 'washer' | 'dryer' | 'iron' | 'vacuum'
  | 'tv' | 'speaker' | 'console' | 'computer' | 'printer' | 'router'
  | 'aquarium' | 'pump' | 'boiler' | 'plants' | 'tools';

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

    /* ---- what a socket is used for (src/model/roles.ts) ---- */
    case 'lamp':
      return (
        <>
          {/* a trapeze shade over a stem and a foot: a floor or table lamp */}
          <Path d="M5.5 11 9 3.5h6L18.5 11Z" {...on} />
          <Path d="M12 11v8" {...c} />
          <Path d="M8 19.5h8" {...c} />
        </>
      );
    case 'stringLights':
      return (
        <>
          {/* a wire with three bulbs hanging off it on short leads */}
          <Path d="M2.5 6.5h19" {...c} />
          <Path d="M6 6.5v2.6M12 6.5v2.6M18 6.5v2.6" {...c} />
          <Path d="M4.2 9.1h3.6c0 3.4-1.1 5.1-1.8 5.1s-1.8-1.7-1.8-5.1Z" {...on} />
          <Path d="M10.2 9.1h3.6c0 3.4-1.1 5.1-1.8 5.1s-1.8-1.7-1.8-5.1Z" {...on} />
          <Path d="M16.2 9.1h3.6c0 3.4-1.1 5.1-1.8 5.1s-1.8-1.7-1.8-5.1Z" {...on} />
        </>
      );
    case 'fan':
      return (
        <>
          <Path d="M10.8 16.4a6.1 6.1 0 0 1-8.6-7l5.4 1.45a6.1 6.1 0 0 1 7-8.62l-1.45 5.41a6.1 6.1 0 0 1 8.62 7l-5.41-1.45a6.1 6.1 0 0 1-7 8.62Z" {...on} />
          <Circle cx="12" cy="12" r="2" {...c} />
        </>
      );
    case 'heater':
      return (
        <>
          <Rect x="3" y="7" width="18" height="12" rx="2" {...on} />
          <Path d="M8 7v12M12 7v12M16 7v12" {...c} />
          <Path d="M6 3.5c0 1 1 1.2 1 2.5M11 3.5c0 1 1 1.2 1 2.5M16 3.5c0 1 1 1.2 1 2.5" {...c} />
        </>
      );
    case 'airConditioner':
      return (
        <>
          <Rect x="2" y="4" width="20" height="8" rx="2" {...on} />
          <Path d="M6 9h12" {...c} />
          <Path d="M7 15c0 2 2 2 2 4M12 15c0 2 2 2 2 4M17 15c0 2 2 2 2 4" {...c} />
        </>
      );
    case 'humidifier':
      return (
        <>
          <Path d="M7 11h10v8a2 2 0 0 1-2 2H9a2 2 0 0 1-2-2v-8Z" {...on} />
          <Path d="M9.5 8.5c0-2 2.5-2.5 2.5-5.5M15 8.5c0-1.6-1.5-2-1.5-3.5" {...c} />
        </>
      );
    case 'airPurifier':
      return (
        <>
          <Rect x="5" y="3" width="14" height="18" rx="3" {...on} />
          <Circle cx="12" cy="10" r="3" {...c} />
          <Path d="M9 17h6" {...c} />
        </>
      );
    case 'kettle':
      return (
        <>
          {/* a rounded body, a lid with a knob, and a spout */}
          <Path d="M7.5 21a9 9 0 0 1 0-9h9a9 9 0 0 1 0 9Z" {...on} />
          <Path d="M10 12V9.5h4V12" {...c} />
          <Path d="M12 9.5V7.6" {...c} />
          <Path d="m16.9 13.6 3.6-1.6.4 2.6-3.6 1.3" {...c} />
        </>
      );
    case 'coffee':
      return (
        <>
          <Path d="M4 9h12v6a4 4 0 0 1-4 4H8a4 4 0 0 1-4-4V9Z" {...on} />
          <Path d="M16 11h2a2 2 0 0 1 0 4h-2" {...c} />
          <Path d="M8 2.5v3M12 2.5v3" {...c} />
        </>
      );
    case 'fridge':
      return (
        <>
          <Rect x="6" y="2" width="12" height="20" rx="2" {...on} />
          <Path d="M6 10h12" {...c} />
          <Path d="M9 5.5v2.5M9 12.5v3" {...c} />
        </>
      );
    case 'microwave':
      return (
        <>
          <Rect x="2" y="5" width="20" height="14" rx="2" {...on} />
          <Rect x="5" y="8" width="10" height="8" rx="1" {...c} />
          <Path d="M18.5 9v6" {...c} />
        </>
      );
    case 'dishwasher':
      return (
        <>
          <Rect x="4" y="2" width="16" height="20" rx="2" {...on} />
          <Path d="M4 7h16" {...c} />
          <Circle cx="12" cy="14" r="4" {...c} />
        </>
      );
    case 'oven':
      return (
        <>
          <Rect x="3" y="3" width="18" height="18" rx="2" {...on} />
          <Path d="M3 9h18" {...c} />
          <Circle cx="7" cy="6" r="1" {...c} />
          <Circle cx="11" cy="6" r="1" {...c} />
          <Path d="M8 15h8" {...c} />
        </>
      );
    case 'washer':
      return (
        <>
          <Rect x="4" y="2" width="16" height="20" rx="2" {...on} />
          <Circle cx="12" cy="14" r="4.5" {...c} />
          <Circle cx="8" cy="6" r="1" {...c} />
          <Circle cx="16" cy="6" r="1" {...c} />
        </>
      );
    case 'dryer':
      return (
        <>
          <Rect x="4" y="2" width="16" height="20" rx="2" {...on} />
          <Circle cx="12" cy="14" r="4.5" {...c} />
          <Path d="M10 12.5c1.5 1 2.5 2.5 4 3.5" {...c} />
          <Circle cx="8" cy="6" r="1" {...c} />
        </>
      );
    case 'iron':
      return (
        <>
          <Path d="M3 16h13a5 5 0 0 0 5-5H8a5 5 0 0 0-5 5Z" {...on} />
          <Path d="M3 19h18" {...c} />
          <Path d="M11 11V8h7" {...c} />
        </>
      );
    case 'vacuum':
      return (
        <>
          <Circle cx="12" cy="13" r="8" {...on} />
          <Circle cx="12" cy="13" r="2.5" {...c} />
          <Path d="M8 5.8 9.5 8.5" {...c} />
        </>
      );
    case 'tv':
      return (
        <>
          <Rect x="2" y="4" width="20" height="13" rx="2" {...on} />
          <Path d="M8 21h8M12 17v4" {...c} />
        </>
      );
    case 'speaker':
      return (
        <>
          <Rect x="6" y="2" width="12" height="20" rx="2" {...on} />
          <Circle cx="12" cy="15" r="3.2" {...c} />
          <Circle cx="12" cy="7" r="1.2" {...c} />
        </>
      );
    case 'console':
      return (
        <>
          <Path d="M7 8h10a5 5 0 0 1 4.6 7l-1 2.3a2 2 0 0 1-3.3.6L15 16H9l-2.3 1.9a2 2 0 0 1-3.3-.6l-1-2.3A5 5 0 0 1 7 8Z" {...on} />
          <Path d="M7.5 11.5v2M6.5 12.5h2" {...c} />
          <Circle cx="16.5" cy="12.5" r="1" {...c} />
        </>
      );
    case 'computer':
      return (
        <>
          <Rect x="3" y="4" width="18" height="12" rx="2" {...on} />
          <Path d="M2 19h20" {...c} />
        </>
      );
    case 'printer':
      return (
        <>
          <Path d="M7 8V3h10v5" {...c} />
          <Rect x="3" y="8" width="18" height="8" rx="2" {...on} />
          <Path d="M7 13h10v8H7z" {...c} />
        </>
      );
    case 'router':
      return (
        <>
          <Rect x="3" y="13" width="18" height="7" rx="2" {...on} />
          <Path d="M7 16.5h.01M11 16.5h.01" {...c} />
          <Path d="M8 9.5 12 5.5l4 4" {...c} />
        </>
      );
    case 'aquarium':
      return (
        <>
          <Rect x="2" y="5" width="20" height="14" rx="2" {...on} />
          <Path d="M6 14c2-2 5-2 7 0" {...c} />
          <Path d="M14 10.5c1.5-1.5 3-1.5 4 0-1 1.5-2.5 1.5-4 0Z" {...c} />
        </>
      );
    case 'pump':
      return (
        <>
          <Circle cx="10" cy="14" r="6" {...on} />
          <Path d="M10 8V4h6v4" {...c} />
          <Path d="M16 14h5" {...c} />
        </>
      );
    case 'boiler':
      return (
        <>
          <Rect x="6" y="3" width="12" height="14" rx="3" {...on} />
          <Path d="M9 17v4M15 17v4" {...c} />
          <Path d="M9 8h6" {...c} />
        </>
      );
    case 'plants':
      return (
        <>
          <Path d="M12 20v-7" {...c} />
          <Path d="M12 13c-4 0-6-2-6-6 4 0 6 2 6 6Z" {...on} />
          <Path d="M12 13c0-3 2-5 5-5 0 3-2 5-5 5Z" {...on} />
          <Path d="M8 20.5h8" {...c} />
        </>
      );
    case 'tools':
      return (
        <>
          <Path d="M14.5 3a4.5 4.5 0 0 0-4 6.6L3 17v4h4l7.4-7.5A4.5 4.5 0 1 0 14.5 3Z" {...on} />
          <Circle cx="16" cy="7.5" r="1.3" {...c} />
        </>
      );
  }
}
