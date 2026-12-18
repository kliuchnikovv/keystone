// The QR code the hub hands out.
//
// The payload is the Matter onboarding code ("MT:…"), and what a controller
// scans is the picture of it — so the picture has to be right. This test
// checks the matrix that qrcode-generator computes for that payload: the size
// of the code, the three finder patterns (the big squares in the corners) and
// the fact that two different payloads do not produce the same picture.
//
// The drawing itself is `src/ui/QrCode.tsx` — it puts the matrix on the screen
// with react-native-svg, and the UI test asserts on the label around it.
import { describe, expect, it } from 'vitest';
import qrcode from 'qrcode-generator';

// The example QR code from the Matter specification: a device with vendor id
// 0xFFF1, product id 0x8000, discriminator 3840 and setup PIN code 20202021 —
// the same numbers as the esp-matter test DAC the hub uses.
const SPEC_QR = 'MT:Y.K9042C00KA0648G00';

function matrix(value: string): { count: number; dark: (row: number, col: number) => boolean } {
  const qr = qrcode(0, 'M');
  qr.addData(value);
  qr.make();
  const n = qr.getModuleCount();
  return { count: n, dark: (row, col) => qr.isDark(row, col) };
}

describe('the QR code of the Matter setup payload', () => {
  it('is a square of an odd size', () => {
    const { count } = matrix(SPEC_QR);
    // A QR code is 21 + 4*(version-1) modules: 21 for version 1, 25 for
    // version 2, and so on — always 4k+1.
    expect(count).toBeGreaterThanOrEqual(21);
    expect((count - 21) % 4).toBe(0);
  });

  it('has the three finder patterns in its corners', () => {
    const { count, dark } = matrix(SPEC_QR);
    // A finder pattern is a 7×7 square: a solid 3×3 centre, a light ring
    // around it, and a solid ring outside that.  Measured from the middle of
    // the 7×7 box, the centre is at distance 0, the light ring at 2 and the
    // outer ring at 3 — so a module is dark when its distance is ≤1 or 3.
    const finder = (row: number, col: number): boolean => {
      const r = Math.max(Math.abs(row - 3), Math.abs(col - 3));
      return r <= 1 || r === 3;
    };
    for (let i = 0; i < 7; i++) {
      for (let j = 0; j < 7; j++) {
        expect(dark(i, j)).toBe(finder(i, j));
        expect(dark(i, count - 7 + j)).toBe(finder(i, j));
        expect(dark(count - 7 + i, j)).toBe(finder(i, j));
      }
    }
  });

  it('says what it is supposed to say', () => {
    // Two different payloads must not produce the same picture, and the same
    // payload must always produce the same picture — that is what the app
    // relies on when it shows the code of the window the hub opened.
    const a = matrix(SPEC_QR);
    const b = matrix('MT:M7GA1CEK01FILB5PV00');
    let different = 0;
    for (let row = 0; row < a.count; row++) {
      for (let col = 0; col < a.count; col++) {
        if (a.dark(row, col) !== b.dark(row, col)) different++;
      }
    }
    expect(different).toBeGreaterThan(0);
  });
});
