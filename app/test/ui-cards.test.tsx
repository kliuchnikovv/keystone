// @vitest-environment jsdom
// The device card: what is on glows gold, what is off is quiet.
// The rooms sit at the top as chips.
import './setup-dom';
import { cleanup, fireEvent, render, screen, within } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { Attr, Entity } from '../src/protocol/messages';
import { DeviceWidget } from '../src/ui/DeviceWidget';
import { RoomChips } from '../src/ui/DevicesScreen';
import { ThemeProvider } from '../src/ui/theme';

afterEach(cleanup);

const attr = (id: number, name: string, vt: Attr['vt'], value: Attr['value'], flags: Attr['flags'] = ['r', 'rep']): Attr => ({
  id,
  name,
  vt,
  value,
  flags,
});

const lamp = (on: boolean): Entity => ({
  id: 0x100,
  name: 'Floor lamp',
  room: 'Living room',
  chip: 1,
  device: 'light',
  attrs: [attr(1, 'on_off', 'bool', on, ['r', 'w', 'rep'])],
});

function renderWidget(e: Entity) {
  render(
    <ThemeProvider mode="light">
      <DeviceWidget entity={e} status="online" reachable onOpen={() => {}} />
    </ThemeProvider>,
  );
  return screen.getByLabelText(`Device ${e.name}`);
}

describe('the device card', () => {
  it('a lit device glows gold', () => {
    const el = renderWidget(lamp(true));
    // The card itself is the gold-bordered one — the label is on the inner pressable.
    const card = el.parentElement?.getAttribute('style') ?? '';
    expect(card).toContain('rgba(207, 159, 51, 0.55)'); // the gold hairline
    expect(card).toContain('rgb(255, 248, 232)'); // the warm gold wash
  });

  it('a dark device is quiet', () => {
    const el = renderWidget(lamp(false));
    const card = el.parentElement?.getAttribute('style') ?? '';
    expect(card).not.toContain('rgba(207, 159, 51, 0.55)');
    expect(card).toContain('rgb(232, 225, 208)'); // the plain hairline
  });
});

describe('the climate sensor card', () => {
  it('shows the temperature big, the humidity on the quiet line below', () => {
    const sensor: Entity = {
      id: 0x300,
      name: 'Climate',
      room: 'Bedroom',
      chip: 1,
      device: 'sensor',
      attrs: [
        attr(0x10, 'temperature', 'i16', 234),
        attr(0x11, 'humidity', 'u16', 580),
        attr(0x1f, 'battery', 'u8', 72),
      ],
    };
    render(
      <ThemeProvider mode="light">
        <DeviceWidget
          entity={sensor}
          status="online"
          reachable
          onOpen={() => {}}
          updatedText="12 s ago"
        />
      </ThemeProvider>,
    );
    const card = screen.getByLabelText('Device Climate');
    // The degrees read big, the unit small beside them.
    expect(within(card).getByText('23.4')).toBeTruthy();
    expect(within(card).getByText('°C')).toBeTruthy();
    // Humidity and freshness sit on the quiet line underneath.
    expect(within(card).getByText('Humidity 58% · updated 12 s ago')).toBeTruthy();
    // The battery is up in the header.
    expect(within(card).getByText('72 %')).toBeTruthy();
  });
});

describe('a lone sensor in a room', () => {
  it('drops its name but keeps its reading', () => {
    const sensor: Entity = {
      id: 0x300,
      name: 'Climate',
      room: 'Bedroom',
      chip: 1,
      device: 'sensor',
      attrs: [attr(0x10, 'temperature', 'i16', 234), attr(0x11, 'humidity', 'u16', 580)],
    };
    render(
      <ThemeProvider mode="light">
        <DeviceWidget entity={sensor} status="online" reachable onOpen={() => {}} hideName />
      </ThemeProvider>,
    );
    // The card is still reachable by its a11y label, but the name is not drawn.
    const card = screen.getByLabelText('Device Climate');
    expect(within(card).queryByText('Climate')).toBeNull();
    expect(within(card).getByText('23.4')).toBeTruthy();
  });
});

describe('a Matter temperature sensor', () => {
  it('shows its reading like any other sensor', () => {
    // The hub's own Matter device: chip 3, entity 0x0300, a temperature sensor
    // with a battery (the verified hardware log, 17.11.2026).
    const sensor = {
      id: 0x0300,
      name: 'Climate',
      room: null,
      chip: 3,
      device: 'sensor',
      attrs: [
        attr(0x10, 'temperature', 'i16', 215),
        attr(0x1f, 'battery', 'u8', 11),
      ],
    };
    render(
      <ThemeProvider mode="light">
        <DeviceWidget entity={sensor} status="online" reachable onOpen={() => {}} />
      </ThemeProvider>,
    );
    expect(screen.getByLabelText('Device Climate')).toBeTruthy();
    expect(screen.getByText('21.5')).toBeTruthy();
    expect(screen.getByText('°C')).toBeTruthy();
    expect(screen.getByText('11 %')).toBeTruthy();
  });
});

describe('the room chips', () => {
  it('offers All and the rooms', () => {
    render(
      <ThemeProvider mode="light">
        <RoomChips rooms={['Living room', 'Kitchen']} active={null} onPick={() => {}} />
      </ThemeProvider>,
    );
    expect(screen.getByLabelText('All rooms')).toBeTruthy();
    expect(screen.getByLabelText('Living room')).toBeTruthy();
    expect(screen.getByLabelText('Kitchen')).toBeTruthy();
  });

  it('picking a room says which one', () => {
    const onPick = vi.fn();
    render(
      <ThemeProvider mode="light">
        <RoomChips rooms={['Living room']} active={null} onPick={onPick} />
      </ThemeProvider>,
    );
    fireEvent.click(screen.getByLabelText('Living room'));
    expect(onPick).toHaveBeenCalledWith('Living room');
  });
});

describe('a device the hub cannot reach', () => {
  // Grey, and its name is what is left: the card claims no reading and no state it cannot vouch
  // for, so the name stands in as the placeholder.
  const sensor = (name: string): Entity => ({
    id: 0x300,
    name,
    room: 'Bedroom',
    chip: 1,
    device: 'sensor',
    attrs: [attr(0x10, 'temperature', 'i16', 234), attr(0x11, 'humidity', 'u16', 580)],
  });

  function away(e: Entity, extra: Record<string, unknown> = {}) {
    render(
      <ThemeProvider mode="light">
        <DeviceWidget entity={e} status="offline" reachable={false} onOpen={() => {}} {...extra} />
      </ThemeProvider>,
    );
    return screen.getByLabelText(`Device ${e.name}`);
  }

  it('goes grey and stops claiming a reading', () => {
    const card = away(sensor('Climate'), { updatedText: '12 s ago' });
    const name = within(card).getByText('Climate');
    expect(name.getAttribute('style')).toContain('rgb(116, 109, 93)'); // the muted ink
    expect(within(card).getByText('—')).toBeTruthy();
    expect(within(card).queryByText('23.4')).toBeNull();
    expect(within(card).queryByText(/updated/)).toBeNull();
    expect(within(card).getByText('offline')).toBeTruthy();
  });

  it('keeps its name even where the grid would have hidden it', () => {
    // A lone sensor of its kind normally shows no name — but a grey tile with neither a name nor
    // a reading is an anonymous box, so while it is away the name comes back.
    const card = away(sensor('Climate'), { hideName: true });
    expect(within(card).getByText('Climate')).toBeTruthy();
  });

  it('a lamp that was on does not stay gold while it is away', () => {
    const el = away(lamp(true));
    const card = el.parentElement?.getAttribute('style') ?? '';
    expect(card).not.toContain('rgba(207, 159, 51, 0.55)'); // no gold hairline
    expect(card).toContain('rgb(232, 225, 208)'); // the plain one
    expect(within(el).queryByText('On')).toBeNull();
  });
  it('a dimmable lamp that is away shows no level and no glow', () => {
    const dim: Entity = {
      id: 0x101,
      name: 'Shelf lamp',
      room: 'Living room',
      chip: 1,
      device: 'light',
      attrs: [
        attr(1, 'on_off', 'bool', true, ['r', 'w', 'rep']),
        attr(2, 'brightness', 'u8', 200, ['r', 'w', 'rep']),
      ],
    };
    render(
      <ThemeProvider mode="light">
        <DeviceWidget
          entity={dim}
          status="offline"
          reachable={false}
          onOpen={() => {}}
          onToggle={() => {}}
          onBrightness={() => {}}
        />
      </ThemeProvider>,
    );
    const card = screen.getByLabelText('Device Shelf lamp');
    expect(card.getAttribute('style') ?? '').not.toContain('rgba(207, 159, 51, 0.55)'); // no gold
    expect(card.getAttribute('style') ?? '').toContain('rgb(232, 225, 208)'); // the plain hairline
    expect(within(card).getByText('Shelf lamp')).toBeTruthy();
    expect(within(card).getByText('—')).toBeTruthy();
    expect(within(card).queryByText('79%')).toBeNull();
  });
});
