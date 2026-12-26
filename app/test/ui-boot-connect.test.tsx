// Cold-start splash (BootConnect / ConnectingScreen) and mid-session disconnect behaviour.
// @vitest-environment jsdom
import './setup-dom';
import { act, cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { WebSocket as NodeWebSocket } from 'ws';
import type { SocketLike } from '../src/protocol/client';
import { BootConnect, ConnectingScreen, formatHubTarget } from '../src/ui/ConnectingScreen';
import { DeviceWidget } from '../src/ui/DeviceWidget';
import { DevicesScreen } from '../src/ui/DevicesScreen';
import { Home } from '../src/ui/Home';
import { deviceStatus, isReachable } from '../src/model/devices';
import { initialState, reduce, withStatus } from '../src/protocol/store';
import { __resetFiles } from './stubs/expo-file-system';
import { MockHub } from '../tools/mock-hub/hub';
import { setDeviceIdentity } from '../src/deviceidentity';
import { publicFrom, toHex } from '../src/devicekeycore';

const wsFactory = (url: string) => new NodeWebSocket(url) as unknown as SocketLike;
let hub: MockHub;

// The app refuses a hub it does not know, so these tests say which hub this is
// — the same thing a phone learns at setup — and which device they are.
const hubKeyHex = (): string => toHex(hub.channelPub);
const testDevice = (() => {
  const priv = Uint8Array.from({ length: 32 }, (_, i) => (i * 5 + 7) & 0xff);
  return { priv, pub: publicFrom(priv) };
})();
setDeviceIdentity(testDevice);

beforeEach(async () => {
  __resetFiles();
  hub = await MockHub.start({ helloTimeoutMs: 500, ackDelayMs: 10 });
});

afterEach(async () => {
  cleanup();
  await hub.close();
});

describe('formatHubTarget', () => {
  it('formats local, relay and cloud hub URLs concisely', () => {
    expect(formatHubTarget('wss://keystone.local:8443/ws')).toBe('keystone.local:8443');
    expect(formatHubTarget('ws://192.168.0.202:8080/ws')).toBe('192.168.0.202:8080');
    expect(formatHubTarget('wss://relay.example.com/client/home')).toBe('home · relay');
    expect(formatHubTarget('https://relay.example.com/hub/home')).toBe('Cloud relay');
    expect(formatHubTarget('')).toBe('');
  });
});

describe('ConnectingScreen', () => {
  it('shows the hub target and reveals Change hub only when enabled', () => {
    const onChangeHub = vi.fn();
    const { rerender } = render(<ConnectingScreen url="wss://keystone.local:8443/ws" onChangeHub={onChangeHub} />);
    expect(screen.getByText('Connecting to hub')).toBeTruthy();
    expect(screen.getByText('keystone.local:8443')).toBeTruthy();
    expect(screen.queryByLabelText('Change hub')).toBeNull();

    rerender(<ConnectingScreen url="wss://keystone.local:8443/ws" showChangeHub onChangeHub={onChangeHub} />);
    fireEvent.click(screen.getByLabelText('Change hub'));
    expect(onChangeHub).toHaveBeenCalledTimes(1);
  });
});

describe('BootConnect', () => {
  it('shows the splash and hands over the live client as soon as the hub is ready', async () => {
    const onReady = vi.fn();
    const onFailed = vi.fn();
    const onChangeHub = vi.fn();

    render(
      <BootConnect
        settings={{ url: hub.url, token: hub.token, hubKey: hubKeyHex() }}
        onReady={onReady}
        onFailed={onFailed}
        onChangeHub={onChangeHub}
        timeoutMs={5_000}
        changeHubDelayMs={2_500}
        clientOptions={{ socketFactory: wsFactory }}
      />,
    );

    expect(screen.getByText('Connecting to hub')).toBeTruthy();
    await waitFor(() => expect(onReady).toHaveBeenCalledTimes(1));
    expect(onFailed).not.toHaveBeenCalled();
    const [, client] = onReady.mock.calls[0]!;
    expect(client.isHandedOver).toBe(true);
    expect(client.getSnapshot().status).toBe('ready');
    client.close();
  });

  it('fails fast when the hub does not know this phone, without waiting for the timeout', async () => {
    const onReady = vi.fn();
    const onFailed = vi.fn();

    render(
      <BootConnect
        settings={{ url: hub.url, token: hub.token, hubKey: '00'.repeat(32) }}
        onReady={onReady}
        onFailed={onFailed}
        onChangeHub={() => {}}
        timeoutMs={12_000}
        clientOptions={{ socketFactory: wsFactory }}
      />,
    );

    await waitFor(() => expect(onFailed).toHaveBeenCalledWith('unpaired'));
    expect(onReady).not.toHaveBeenCalled();
  });

  it('falls back to Connect with unreachable after timeoutMs when the hub does not answer', async () => {
    const onFailed = vi.fn();

    render(
      <BootConnect
        settings={{ url: 'ws://127.0.0.1:1/ws', token: 'some-token', hubKey: hubKeyHex() }}
        onReady={() => {}}
        onFailed={onFailed}
        onChangeHub={() => {}}
        timeoutMs={180}
        changeHubDelayMs={40}
        clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 50, max: 100 } }}
      />,
    );

    await screen.findByLabelText('Change hub');
    await waitFor(() => expect(onFailed).toHaveBeenCalledWith('unreachable'));
  });
});

describe('Mid-session disconnect', () => {
  it('marks devices unreachable while reconnecting', () => {
    const plug = {
      id: 0x0100,
      name: 'plug1',
      room: null,
      chip: 1,
      device: 'switch' as const,
      attrs: [{ id: 1, name: 'on_off', vt: 'bool' as const, value: true, flags: ['r' as const, 'w' as const] }],
    };
    const ready = reduce(initialState, {
      type: 'snapshot',
      entities: [plug],
      chips: [{ id: 1, label: 'zigbee', status: 'ready', boot_id: 1, reboots: 0, telemetry: {} }],
    });
    expect(isReachable(ready, plug)).toBe(true);
    expect(deviceStatus(ready, plug)).toBe('online');

    const reconnecting = withStatus({ ...ready, stale: true, savedAt: Date.now() }, 'reconnecting');
    expect(isReachable(reconnecting, plug)).toBe(false);
    expect(deviceStatus(reconnecting, plug)).toBe('unreachable');
  });

  it('shows a reconnecting banner with Go to Connect and blocks toggles until the hub returns', async () => {
    const onChangeHub = vi.fn();
    render(
      <Home
        settings={{ url: hub.url, token: hub.token, hubKey: hubKeyHex() }}
        onChangeHub={onChangeHub}
        clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 5_000, max: 5_000 } }}
      />,
    );

    await screen.findByText('plug1');
    act(() => hub.dropAll());

    await screen.findByText(/Reconnecting to hub/);
    // Tapping a device while disconnected informs the user instead of sending a command.
    fireEvent.click(screen.getByLabelText('Device plug1'));
    await screen.findByText('Hub is not connected');

    // Escape hatch back to Connect works directly from the banner.
    fireEvent.click(screen.getByLabelText('Go to Connect'));
    expect(onChangeHub).toHaveBeenCalledTimes(1);
  });

  it('keeps Remote access cached across re-entries so the screen does not jump', async () => {
    hub.relayUrl = 'wss://relay.example.com/tunnel/home';
    render(
      <Home
        settings={{ url: hub.url, token: hub.token, hubKey: hubKeyHex() }}
        onChangeHub={() => {}}
        clientOptions={{ socketFactory: wsFactory }}
      />,
    );

    await screen.findByText('plug1');
    fireEvent.click(screen.getByLabelText('Settings'));
    fireEvent.click(await screen.findByLabelText('Network'));
    await screen.findByText('wss://relay.example.com/tunnel/home');

    // Leave and re-open Network: the cached value is rendered immediately with no Loading flash.
    fireEvent.click(screen.getByLabelText('Back to Settings'));
    fireEvent.click(await screen.findByLabelText('Network'));
    expect(screen.getByText('wss://relay.example.com/tunnel/home')).toBeTruthy();
    expect(screen.queryByText('Loading…')).toBeNull();
  });

  it('does not claim "No devices yet" when radio chips are silent or still starting', () => {
    const silentState = {
      ...initialState,
      status: 'ready' as const,
      chips: [{ id: 1, label: 'zigbee', status: 'silent' as const, boot_id: 1, reboots: 0, telemetry: {} }],
    };
    const commands = {
      send: async () => {},
      isPending: () => false,
      request: async () => null,
      busy: false,
      message: null,
      tone: 'good' as const,
      notify: () => {},
      dismiss: () => {},
    };
    const { rerender } = render(<DevicesScreen home={silentState} commands={commands} onFindDevices={() => {}} />);
    expect(screen.getByText('Radio chips not responding')).toBeTruthy();
    expect(screen.queryByText('No devices yet')).toBeNull();

    const startingState = {
      ...initialState,
      status: 'ready' as const,
      chips: [{ id: 1, label: 'zigbee', status: 'seen' as const, boot_id: 1, reboots: 0, telemetry: {} }],
    };
    rerender(<DevicesScreen home={startingState} commands={commands} onFindDevices={() => {}} />);
    expect(screen.getByText('Waiting for radio chips…')).toBeTruthy();
    expect(screen.queryByText('No devices yet')).toBeNull();
  });

  it('renders an em-dash instead of 0.0 when a sensor has not reported yet (null value)', () => {
    const sensor = {
      id: 0x0300,
      name: 'Hallway sensor',
      room: null,
      chip: 3,
      device: 'sensor' as const,
      attrs: [
        { id: 1, name: 'temperature', vt: 'i16' as const, value: null, flags: ['r' as const, 'rep' as const] },
        { id: 2, name: 'humidity', vt: 'u16' as const, value: null, flags: ['r' as const, 'rep' as const] },
      ],
    };
    render(<DeviceWidget entity={sensor} status="online" reachable onOpen={() => {}} />);
    expect(screen.getByText('—')).toBeTruthy();
    expect(screen.queryByText('0.0')).toBeNull();
    expect(screen.queryByText(/Humidity 0%/)).toBeNull();
  });
});

describe('the app on a cold launch', () => {
  it('waits for its own key before connecting, instead of refusing itself', async () => {
    // The device key comes from the keychain, which takes a moment. A client
    // built before that read finishes has no key, so it refuses its own hub as
    // 'not_set_up' — and the app tells the person their hub's certificate
    // changed. The hook must wait for the key, not shrug at its absence.
    setDeviceIdentity(null);
    try {
      render(
        <Home
          settings={{ url: hub.url, token: hub.token, hubKey: hubKeyHex() }}
          onChangeHub={() => {}}
          clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 20, max: 60 } }}
        />,
      );
      // It gets in, rather than failing before the socket is even opened.
      await screen.findByText('plug1', undefined, { timeout: 5000 });
    } finally {
      setDeviceIdentity(testDevice);
    }
  });
});
