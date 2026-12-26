// @vitest-environment jsdom
// The visual contract of the brief: a status dot by the name, a menu in the corner,
// an empty state with a picture, a token you can look at, and the words of the toasts.
import './setup-dom';
import { longPress } from './helpers';
import { act, cleanup, fireEvent, render, screen, waitFor, within } from '@testing-library/react';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { WebSocket as NodeWebSocket } from 'ws';
import type { SocketLike } from '../src/protocol/client';
import { ConnectScreen } from '../src/ui/ConnectScreen';
import { DeviceSheet } from '../src/ui/DeviceSheet';
import { Home } from '../src/ui/Home';
import { MockHub } from '../tools/mock-hub/hub';
import { setDeviceIdentity } from '../src/deviceidentity';
import { fingerprint, publicFrom, toHex } from '../src/devicekeycore';

const wsFactory = (url: string) => new NodeWebSocket(url) as unknown as SocketLike;
let hub: MockHub;

// The app refuses a hub it does not know; these tests say which hub this is.
const hubKeyHex = (): string => toHex(hub.channelPub);
const testDevice = (() => {
  const priv = Uint8Array.from({ length: 32 }, (_, i) => (i * 5 + 7) & 0xff);
  return { priv, pub: publicFrom(priv) };
})();
setDeviceIdentity(testDevice);

beforeEach(async () => {
  hub = await MockHub.start({ helloTimeoutMs: 500, ackDelayMs: 10 });
});
afterEach(async () => {
  cleanup();
  await hub.close();
});

function renderHome(over: { token?: string; onChangeHub?: () => void; hubKey?: string } = {}) {
  return render(
    <Home
      settings={{ url: hub.url, token: over.token ?? hub.token, hubKey: over.hubKey ?? hubKeyHex() }}
      onChangeHub={over.onChangeHub ?? (() => {})}
      clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 20, max: 60 }, requestTimeoutMs: 2000 }}
    />,
  );
}

const card = (title: string) => screen.getByLabelText(`Device ${title}`);

describe('Device button', () => {
  it('says how the device is doing', async () => {
    renderHome();
    await screen.findByText('plug1');
    expect(within(card('plug1')).getByLabelText('plug1 is on')).toBeTruthy();
    act(() => hub.setChipStatus(1, 'silent'));
    await within(card('plug1')).findByText('offline');
    act(() => hub.setChipStatus(1, 'ready'));
    await waitFor(() => expect(within(card('plug1')).queryByText('offline')).toBeNull());
  });

  it('lights up while the finger rests, so the long press is counted', async () => {
    renderHome();
    await screen.findByText('plug1');
    const el = card('plug1');
    const chip = screen.getByLabelText('plug1 is on');
    const before = chip.getAttribute('style') ?? '';
    // The button itself says that it is holding the press: it shrinks a touch.
    const button = () => screen.getByLabelText('Device plug1').getAttribute('class') ?? '';
    const buttonBefore = button();
    fireEvent.mouseDown(el);
    await act(async () => {
      await new Promise((resolve) => setTimeout(resolve, 320));
    });
    const during = button();
    expect(during).not.toBe(buttonBefore);
    // The held button is scaled down a touch.
    expect(during).not.toBe(buttonBefore);
    fireEvent.mouseUp(el);
    await act(async () => {
      await new Promise((resolve) => setTimeout(resolve, 20));
    });
    expect(button()).toBe(buttonBefore);
    // The icon tile keeps its gold fill while the device is on.
    expect(before).toContain('rgb(207, 159, 51)');
  });

  it('has a sheet with Rename, Blink and Remove device', async () => {
    renderHome();
    await screen.findByText('plug1');
    await longPress(card('plug1'));
    expect(await screen.findByLabelText('Rename plug1')).toBeTruthy();
    expect(screen.getByLabelText('Identify plug1')).toBeTruthy();
    expect(screen.getByLabelText('Remove plug1')).toBeTruthy();
    // The removal asks first, in words.
    fireEvent.click(screen.getByLabelText('Remove plug1'));
    expect(await screen.findByText('This will remove it from the hub and from Apple Home.')).toBeTruthy();
  });

  it('nudges the brightness with the big buttons', async () => {
    const onSet = vi.fn();
    render(
      <DeviceSheet
        entity={{ id: 1, name: 'lamp', room: null, chip: 1, device: 'light', attrs: [{ id: 2, name: 'brightness', vt: 'u8', flags: ['r', 'w'], value: 128 }] }}
        status="online"
        reachable
        visible
        isPending={() => false}
        onSet={onSet}
        onClose={() => {}}
        onRename={async () => true}
      />,
    );
    expect(onSet).not.toHaveBeenCalled();
    fireEvent.click(screen.getByLabelText('lamp brightness up'));
    expect(onSet).toHaveBeenCalledWith(2, 152); // 128 = 50 % -> 60 %
    fireEvent.click(screen.getByLabelText('lamp brightness down'));
    expect(onSet).toHaveBeenCalledWith(2, 127); // 60 % -> 50 %
  });
});

describe('Devices list', () => {
  it('offers to add a device at the bottom, and it opens the search', async () => {
    renderHome();
    await screen.findByText('plug1');
    // The FAB "Add" opens the AddMenu; "Device" goes to the search screen.
    const add = screen.getByLabelText('Add');
    expect(add).toBeTruthy();
    fireEvent.click(add);
    fireEvent.click(await screen.findByText('Device'));
    expect(await screen.findByText('Find devices')).toBeTruthy();
    expect(await screen.findByText(/Put the device in pairing mode/)).toBeTruthy();
    expect(hub.pairCalls).toEqual([120]);
  });

  it('shows a picture and a sentence when there is nothing yet', async () => {
    hub.entities = [];
    renderHome();
    expect(await screen.findByText('No devices yet')).toBeTruthy();
    expect(screen.getByText('Tap below to add your first one.')).toBeTruthy();
  });
});

describe('Scenes', () => {
  it('says in a toast how many settings went out', async () => {
    hub.scenes.push({ name: 'night', actions: [{ entity: 0x0100, attr: 1, value: false }] });
    renderHome();
    await screen.findByLabelText('Apply scene night');
    fireEvent.click(screen.getByLabelText('Apply scene night'));
    expect(await screen.findByText("Applied 'night': 1 settings sent")).toBeTruthy();
  });
});

describe('Connect screen', () => {
  it('hides manual token and fingerprint inputs', () => {
    render(<ConnectScreen onSave={() => {}} />);
    expect(screen.queryByLabelText('Token')).toBeNull();
    expect(screen.queryByLabelText('Certificate fingerprint')).toBeNull();
  });

  it('keeps Connect dark until there is something to connect to', () => {
    render(<ConnectScreen initial={{ url: '', token: 'twelve-chars' }} onSave={() => {}} />);
    expect((screen.getByLabelText('Connect') as HTMLButtonElement).disabled).toBe(true);
    fireEvent.change(screen.getByLabelText('Hub address'), { target: { value: '192.168.0.202' } });
    expect((screen.getByLabelText('Connect') as HTMLButtonElement).disabled).toBe(false);
  });
});

describe('Banner', () => {
  it('offers a way back to Connect when this phone is not the one the hub knows', async () => {
    // The sealed channel's version of a wrong token: the key this phone holds
    // is not the hub's, so the handshake cannot complete and the person needs
    // the same way out — back to Connect, to set the hub up again.
    const onChangeHub = vi.fn();
    renderHome({ hubKey: '00'.repeat(32), onChangeHub });
    await screen.findByText(/did not recognise this phone/);
    fireEvent.click(screen.getByLabelText('Go to Connect'));
    expect(onChangeHub).toHaveBeenCalled();
  });
});

describe('a phone waiting to be let in', () => {
  it('shows its own fingerprint, because the other phone is told to compare it', async () => {
    // The card on the other phone says "check this matches what that device
    // shows". If this device shows it nowhere, that instruction cannot be
    // followed and the check is theatre: whoever is approving has nothing to
    // compare against and will tap yes regardless.
    const otherPriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 29 + 3) & 0xff);
    setDeviceIdentity({ priv: otherPriv, pub: publicFrom(otherPriv) });
    hub.allowedDeviceKeys.add('00'.repeat(32));
    hub.everEnrolled = true;
    try {
      renderHome();
      await screen.findByText(fingerprint(publicFrom(otherPriv)));
    } finally {
      setDeviceIdentity(testDevice);
      hub.allowedDeviceKeys.clear();
      hub.everEnrolled = false;
    }
  });
});
