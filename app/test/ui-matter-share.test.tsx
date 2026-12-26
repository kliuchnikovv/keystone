// @vitest-environment jsdom
import './setup-dom';
import { cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { HomeState } from '../src/protocol/store';
import { MatterBridgeCard } from '../src/ui/HubScreen';
import type { Commands } from '../src/hooks/useCommands';

// The card on the Hub tab: "Add this hub to Apple Home".
//
// The window is opened on the Matter co-processor, which reads the device's own
// setup code out of CHIP — so the code arrives a moment later, in the `matter`
// push, and not with the answer to the request.

function state(over: Partial<HomeState> = {}): HomeState {
  return {
    status: 'ready',
    error: null,
    stale: false,
    savedAt: null,
    hub: null,
    entities: [],
    chips: [{ id: 2, label: 'thread-c6', status: 'ready', boot_id: 1, reboots: 0, telemetry: {} }],
    rules: [],
    schedules: [],
    timers: [],
    scenes: [],
    buttons: [],
    allowedDevices: [],
  pendingDevices: [],
    groups: [],
    deviceOta: {},
    matter: null,
    ...over,
  };
}

function commands(request = vi.fn().mockResolvedValue({ accepted: true, expires_at: 0 })): Commands {
  return { request } as unknown as Commands;
}

afterEach(() => {
  cleanup();
});

describe('the Matter bridge card', () => {
  it('asks the hub to open the window', async () => {
    const request = vi.fn().mockResolvedValue({ accepted: true, expires_at: 0 });
    render(<MatterBridgeCard home={state()} commands={commands(request)} />);
    fireEvent.click(screen.getByText('Add to Apple / Google Home'));
    await waitFor(() => expect(request).toHaveBeenCalledWith('matter.share', { seconds: 300 }));
  });

  it('shows the code and the countdown once the hub pushes them', async () => {
    const expires_at = Math.floor(Date.now() / 1000) + 300;
    const home = state({
      matter: {
        type: 'matter',
        state: 'idle',
        code: 'ok',
        entity: 0,
        message: '',
        share: { code: '3497-0112-332', qr: 'MT:Y.K9042C00KA0648G00', expires_at },
      },
    });
    render(<MatterBridgeCard home={home} commands={commands()} />);
    // The push lands in an effect, so the code shows on the next tick.
    await waitFor(() => expect(screen.getByText('3497-0112-332')).toBeTruthy());
    expect(screen.getByText(/Window closes in \d+s/)).toBeTruthy();
  });

  it('keeps the QR off the Apple Home tab until asked, so a second phone can be shown it', async () => {
    const expires_at = Math.floor(Date.now() / 1000) + 300;
    const home = state({
      matter: {
        type: 'matter',
        state: 'idle',
        code: 'ok',
        entity: 0,
        message: '',
        share: { code: '3497-0112-332', qr: 'MT:Y.K9042C00KA0648G00', expires_at },
      },
    });
    render(<MatterBridgeCard home={home} commands={commands()} />);
    // Apple Home is the default tab on this test platform; the QR starts hidden.
    await waitFor(() => expect(screen.getByText('3497-0112-332')).toBeTruthy());
    expect(screen.queryByLabelText('QR code to scan')).toBeNull();
    fireEvent.click(screen.getByLabelText('Show QR for another phone'));
    expect(screen.getByLabelText('QR code to scan')).toBeTruthy();
  });

  it('shows the QR on the Google Home tab (the controller that scans one)', async () => {
    const expires_at = Math.floor(Date.now() / 1000) + 300;
    const home = state({
      matter: {
        type: 'matter',
        state: 'idle',
        code: 'ok',
        entity: 0,
        message: '',
        share: { code: '3497-0112-332', qr: 'MT:Y.K9042C00KA0648G00', expires_at },
      },
    });
    render(<MatterBridgeCard home={home} commands={commands()} />);
    await waitFor(() => expect(screen.getByText('3497-0112-332')).toBeTruthy());
    fireEvent.click(screen.getByLabelText('For Google Home'));
    expect(screen.getByLabelText('QR code to scan')).toBeTruthy();
  });

  it('says the window is opening while the code is on its way', () => {
    render(<MatterBridgeCard home={state()} commands={commands()} />);
    expect(screen.getByText('Add to Apple / Google Home')).toBeTruthy();
    // No code yet: the button is still there.
    expect(screen.queryByLabelText('QR code to scan')).toBeNull();
  });

  it('shows the code even when the hub does not know when the window closes', async () => {
    // The deadline is the hub's own clock.  A hub whose clock is not set has
    // none — but the code is good all the same, so it is shown and only the
    // countdown is left out.
    const home = state({
      matter: {
        type: 'matter',
        state: 'idle',
        code: 'ok',
        entity: 0,
        message: '',
        share: { code: '3497-0112-332', qr: '', expires_at: 0 },
      },
    });
    render(<MatterBridgeCard home={home} commands={commands()} />);
    await waitFor(() => expect(screen.getByText('3497-0112-332')).toBeTruthy());
    expect(screen.queryByText(/Window closes in/)).toBeNull();
  });
});
