// @vitest-environment jsdom
// The «+» menu has three doors, and each opens its own screen.
import './setup-dom';
import { cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { WebSocket as NodeWebSocket } from 'ws';
import type { SocketLike } from '../src/protocol/client';
import { Home } from '../src/ui/Home';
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

afterEach(async () => {
  cleanup();
  await hub?.close();
});

async function openApp() {
  hub = await MockHub.start({ helloTimeoutMs: 500, ackDelayMs: 10 });
  render(
    <Home
      settings={{ url: hub.url, token: hub.token, hubKey: hubKeyHex() }}
      onChangeHub={() => {}}
      clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 20, max: 60 }, requestTimeoutMs: 2000 }}
    />,
  );
  await screen.findByText('plug1');
}

/** Open the «+» menu. */
function openAddMenu() {
  fireEvent.click(screen.getByLabelText('Add'));
}

describe('the add menu', () => {
  it('Device opens the search for devices', async () => {
    await openApp();
    openAddMenu();
    fireEvent.click(screen.getByLabelText('Device'));
    await screen.findByText('Looking for new devices…');
  });

  it('Scene opens the new-scene form', async () => {
    await openApp();
    openAddMenu();
    fireEvent.click(screen.getByLabelText('Scene'));
    // The form is up: it asks for a name and lists the devices.
    await screen.findByLabelText('Scene name');
    expect(screen.getByText('New scene')).toBeTruthy();
  });

  it('Automation opens the choice of a kind', async () => {
    await openApp();
    openAddMenu();
    fireEvent.click(screen.getByLabelText('Automation'));
    await screen.findByText('What should trigger it?');
    expect(screen.getByLabelText('Schedule')).toBeTruthy();
    expect(screen.getByLabelText('Timer')).toBeTruthy();
    expect(screen.getByLabelText('Rule')).toBeTruthy();
  });

  it('Automation leads to the rule editor', async () => {
    await openApp();
    openAddMenu();
    fireEvent.click(screen.getByLabelText('Automation'));
    await screen.findByText('What should trigger it?');
    fireEvent.click(screen.getByLabelText('Rule'));
    // The rule editor: the WHEN block.
    await waitFor(() => expect(screen.getByText('WHEN')).toBeTruthy());
  });

  it('the dock is hidden while a branch is open', async () => {
    await openApp();
    openAddMenu();
    fireEvent.click(screen.getByLabelText('Automation'));
    await screen.findByText('What should trigger it?');
    expect(screen.queryByLabelText('Settings')).toBeNull();
  });
});
