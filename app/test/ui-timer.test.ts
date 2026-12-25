// The duration wheel: hours and minutes, the way a phone does it.
//
// The wheel snaps to the item in the middle band, so what the person sees in
// the band is what the timer will use.
import { describe, expect, it } from 'vitest';
import { BAND_HEIGHT, ITEM_HEIGHT, VISIBLE, bandTop, hoursAt, minutesAt, nearestIndex, wheelValue } from '../src/ui/DurationWheel';

describe('the duration wheel', () => {
  it('picks the value under the band', () => {
    // The band is 38 px tall; an item is 34 px tall.
    expect(wheelValue(0, 38, 34)).toBe(0);
    expect(wheelValue(17, 38, 34)).toBe(1);
    expect(wheelValue(51, 38, 34)).toBe(2);
    expect(wheelValue(85, 38, 34)).toBe(3);
  });

  it('never goes below the first item', () => {
    expect(wheelValue(-500, 38, 34)).toBe(0);
  });

  it('the hours go from 0 to 23', () => {
    expect(hoursAt(0)).toBe(0);
    expect(hoursAt(23)).toBe(23);
  });

  it('the minutes step by five', () => {
    expect(minutesAt(0)).toBe(0);
    expect(minutesAt(1)).toBe(5);
    expect(minutesAt(11)).toBe(55);
    expect(minutesAt(12)).toBe(0); // it wraps around
  });
});

// The band is drawn over the scroll view, which is padded so the chosen row
// sits in the middle. Drawn anywhere else, it highlights empty space — which is
// what it did: `top: 0` put it a whole row and a half above the first value.
describe('the band sits over the row it highlights', () => {
  it('its centre is the centre of the row at rest', () => {
    const top = bandTop(VISIBLE, ITEM_HEIGHT, BAND_HEIGHT);
    const bandCentre = top + BAND_HEIGHT / 2;
    const rowCentre = VISIBLE * ITEM_HEIGHT + ITEM_HEIGHT / 2;  // paddingTop + half a row
    expect(bandCentre).toBe(rowCentre);
  });

  it('the row under the band is the one its centre covers', () => {
    // Scrolled by one row, the band covers the next value, and so on.
    for (const i of [0, 1, 2, 7]) expect(wheelValue(i * ITEM_HEIGHT, BAND_HEIGHT, ITEM_HEIGHT)).toBe(i);
  });
});

// A wheel shows every five minutes. Asked for a value it does not have, it used
// to show the first one instead while the form still believed the old number:
// the picker said 0 and the sentence under it said something else.
describe('a value the wheel does not have', () => {
  it('lands on the nearest one it does have', () => {
    const fives = Array.from({ length: 12 }, (_, i) => i * 5);
    expect(nearestIndex(fives, 1)).toBe(0);
    expect(nearestIndex(fives, 13)).toBe(3);   // 15, not 10
    expect(nearestIndex(fives, 12)).toBe(2);   // 10
    expect(nearestIndex(fives, 55)).toBe(11);
    expect(nearestIndex(fives, 999)).toBe(11);
  });
});
