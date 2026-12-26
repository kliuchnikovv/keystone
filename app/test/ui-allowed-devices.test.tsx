// @vitest-environment jsdom
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { WebSocket as NodeWebSocket } from 'ws';
import { Home } from '../src/ui/Home';
import { MockHub } from '../tools/mock-hub/hub';
import { setDeviceIdentity } from '../src/deviceidentity';
import { fingerprint, publicFrom, toHex } from '../src/devicekeycore';
import type { SocketLike } from '../src/protocol/client';

const wsFactory = (url: string) => new NodeWebSocket(url) as unknown as SocketLike;

let hub: MockHub;

// This app's own device, so the card can mark one row "this device".
const testDevice = (() => {
  const priv = Uint8Array.from({ length: 32 }, (_, i) => (i * 5 + 7) & 0xff);
  return { priv, pub: publicFrom(priv) };
})();
setDeviceIdentity(testDevice);
const myFingerprint = fingerprint(testDevice.pub);

const otherPub = publicFrom(Uint8Array.from({ length: 32 }, (_, i) => (i * 11 + 3) & 0xff));
const browserPub = publicFrom(Uint8Array.from({ length: 32 }, (_, i) => (i * 23 + 1) & 0xff));

beforeEach(async () => {
  hub = await MockHub.start({ helloTimeoutMs: 2000, ackDelayMs: 10 });
  hub.everEnrolled = true;
  hub.allowedDeviceKeys.add(toHex(testDevice.pub));
  hub.allowedDevices.push(
    { name: 'this phone', fingerprint: myFingerprint, kind: 'phone', last_seen: 0, key: toHex(testDevice.pub) },
    { name: "Anna's phone", fingerprint: fingerprint(otherPub), kind: 'phone', last_seen: 0, key: toHex(otherPub) },
    { name: 'kitchen laptop', fingerprint: fingerprint(browserPub), kind: 'browser', last_seen: 0, key: toHex(browserPub) },
  );
  for (const d of hub.allowedDevices) hub.allowedDeviceKeys.add(d.key);
});
afterEach(async () => {
  cleanup();
  await hub.close();
});

function renderHub() {
  render(
    <Home
      settings={{ url: hub.url, token: hub.token, hubKey: toHex(hub.channelPub) }}
      onChangeHub={() => {}}
      clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 20, max: 60 }, requestTimeoutMs: 2000 }}
    />,
  );
  return screen.findByText('plug1');
}

// Who may control this home sits next to Access, behind Settings → Network:
// both answer the same question, and a person looking for one finds the other.
const openHubTab = async () => {
  fireEvent.click(screen.getByLabelText('Settings'));
  fireEvent.click(screen.getByLabelText('Network'));
  await waitFor(() => expect(screen.getByLabelText('Back to Settings')).toBeTruthy());
};

describe('who is allowed into the home', () => {
  it('the card lists the allowed devices and marks this one', async () => {
    await renderHub();
    await openHubTab();
    await screen.findByText('Devices in this home');
    // The name a person gave it, and the fingerprint they can read off the
    // other phone's own screen to be sure which row is which.
    await screen.findByText("Anna's phone");
    expect(screen.getByText('kitchen laptop')).toBeTruthy();
    expect(screen.getAllByText(myFingerprint).length).toBeGreaterThan(0);
    // Exactly one row is this device, and it says so.
    expect(screen.getAllByText('This device').length).toBe(1);
  });

  it('a browser entry is shown as less protected', async () => {
    // Its key lives in the browser's storage, which anyone at that computer can
    // read. "Browser" alone does not tell a person that.
    await renderHub();
    await openHubTab();
    await screen.findByText('kitchen laptop');
    expect(screen.getByText(/less protected/i)).toBeTruthy();
  });

  it('revoking another device asks once and then sends device.revoke', async () => {
    await renderHub();
    await openHubTab();
    await screen.findByText("Anna's phone");
    fireEvent.click(screen.getByLabelText("Remove Anna's phone"));
    // Asked once, in words that name what goes.
    expect((await screen.findAllByText(/Remove Anna's phone\?/)).length).toBeGreaterThan(0);
    fireEvent.click(screen.getByLabelText('Confirm removing Anna\'s phone'));
    await waitFor(() => expect(hub.allowedDevices.some((d) => d.name === "Anna's phone")).toBe(false));
    await waitFor(() => expect(screen.queryByText("Anna's phone")).toBeNull());
  });

  it('revoking this device warns that it will sign itself out', async () => {
    await renderHub();
    await openHubTab();
    await screen.findByText('this phone');
    fireEvent.click(screen.getByLabelText('Remove this phone'));
    // A different warning: doing this to the phone in your hand ends the
    // session, and somebody clearing out an old phone must not find that out
    // afterwards.
    await screen.findByText(/signed out of the home right away/);
  });

  it('a pending request shows its fingerprint and lets it in', async () => {
    const knockPub = publicFrom(Uint8Array.from({ length: 32 }, (_, i) => (i * 31 + 13) & 0xff));
    hub.pending = { key: toHex(knockPub), kind: 'phone' };
    await renderHub();
    await openHubTab();
    // The fingerprint is the whole point: the person compares it with the one
    // on the screen of the phone that is asking.
    await screen.findByText(fingerprint(knockPub));
    fireEvent.click(screen.getByLabelText('Let this device in'));
    // Asked again, with the fingerprint in front of them: the queue holds one
    // request, so a newer phone can replace this one between reading the code
    // and tapping, and the tap would otherwise land on a device nobody read.
    expect((await screen.findAllByText(fingerprint(knockPub))).length).toBeGreaterThan(1);
    fireEvent.click(screen.getByLabelText('Confirm letting this device in'));
    await waitFor(() => expect(hub.allowedDeviceKeys.has(toHex(knockPub))).toBe(true));
  });

  it('approving sends the fingerprint that was reviewed, not whoever is asking now', async () => {
    // The hub keeps one request, and a newer knock replaces it. React re-renders
    // the row in place, so without capturing the reviewed value the person
    // reads one code and approves another.
    const firstPub = publicFrom(Uint8Array.from({ length: 32 }, (_, i) => (i * 31 + 13) & 0xff));
    const secondPub = publicFrom(Uint8Array.from({ length: 32 }, (_, i) => (i * 41 + 19) & 0xff));
    hub.pending = { key: toHex(firstPub), kind: 'phone' };
    await renderHub();
    await openHubTab();
    await screen.findByText(fingerprint(firstPub));
    fireEvent.click(screen.getByLabelText('Let this device in'));
    await screen.findByLabelText('Confirm letting this device in');

    // A different phone knocks while the dialog is open.
    hub.pending = { key: toHex(secondPub), kind: 'phone' };
    hub.resendSnapshot();
    await waitFor(() => expect(screen.getAllByText(fingerprint(secondPub)).length).toBeGreaterThan(0));

    fireEvent.click(screen.getByLabelText('Confirm letting this device in'));

    // The device nobody read is not let in. The one that was read is gone from
    // the queue — the hub keeps a single request — so the hub refuses that too
    // and says so, which is the right end to this: the person is told, rather
    // than quietly made to approve a device they never saw.
    await waitFor(() => expect(screen.getByText(/nothing is waiting/i)).toBeTruthy());
    expect(hub.allowedDeviceKeys.has(toHex(secondPub))).toBe(false);
    expect(hub.allowedDeviceKeys.has(toHex(firstPub))).toBe(false);
  });
});
