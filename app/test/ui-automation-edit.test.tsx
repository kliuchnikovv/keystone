// @vitest-environment jsdom
//
// The list of automations, and changing one that already exists. An automation a person
// made is theirs to name, to switch off for a while, and to change — none of which the
// app could do while the only thing a card offered was "delete".
import './setup-dom';
import { cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { WebSocket as NodeWebSocket } from 'ws';
import type { SocketLike } from '../src/protocol/client';
import { Home } from '../src/ui/Home';
import { MockHub } from '../tools/mock-hub/hub';

const wsFactory = (url: string) => new NodeWebSocket(url) as unknown as SocketLike;
let hub: MockHub;

beforeEach(async () => {
  hub = await MockHub.start({ helloTimeoutMs: 500, ackDelayMs: 10 });
});
afterEach(async () => {
  cleanup();
  await hub.close();
});

const click = (label: string) => fireEvent.click(screen.getByLabelText(label));
const type = (label: string, value: string) => fireEvent.change(screen.getByLabelText(label), { target: { value } });

async function openApp() {
  render(
    <Home
      settings={{ url: hub.url, token: hub.token }}
      onChangeHub={() => {}}
      clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 20, max: 60 }, requestTimeoutMs: 2000 }}
    />,
  );
  await screen.findByText('plug1');
  click('Automations');
  await screen.findByLabelText('Create automation');
}

/** One automation on the hub, as another client would have made it. */
const seed = (over: Record<string, unknown> = {}) =>
  hub.automations.push({
    id: 4,
    kind: 'rule',
    name: 'Hall light',
    enabled: true,
    when: { entity: 0x0102, attr: 0x50, op: '==', value: true },
    then: [{ entity: 0x0101, attr: 0x01, value: true }, { entity: 0x0100, attr: 0x01, value: false, after: 1800 }],
    ...over,
  } as never);

describe('The list of automations', () => {
  it('a card shows the name, a summary of the steps and a switch', async () => {
    seed();
    await openApp();
    const card = await screen.findByLabelText('automation Hall light');
    expect(card.textContent).toContain('Hall light');
    expect(card.textContent).toContain('turn lamp on');
    expect(card.textContent).toContain('30 min later');
    expect(screen.getByLabelText('Switch Hall light off')).toBeTruthy();
  });

  it('a card without a name falls back to the sentence', async () => {
    seed({ name: null });
    await openApp();
    const card = await screen.findByLabelText(/^automation /);
    expect(card.textContent).toContain('When Motion sensor 0x0102 Someone is there');
  });

  it('the switch sends automation.enable and does not delete anything', async () => {
    seed();
    await openApp();
    await screen.findByLabelText('automation Hall light');
    click('Switch Hall light off');
    await waitFor(() => expect(hub.automations[0]!.enabled).toBe(false));
    expect(hub.automations).toHaveLength(1);
    await screen.findByLabelText('Switch Hall light on');
  });

  it('tapping a card opens the editor filled in', async () => {
    seed();
    await openApp();
    click('Edit Hall light');
    expect((await screen.findByLabelText('Name')) as HTMLInputElement).toHaveProperty('value', 'Hall light');
    expect(screen.getByText('NOW')).toBeTruthy();
    expect(screen.getByText('30 MIN LATER')).toBeTruthy();
  });

  it('saving an edit sends automation.set with the same id, not a second automation', async () => {
    seed();
    await openApp();
    click('Edit Hall light');
    await screen.findByLabelText('Name');
    type('Name', 'Hallway');
    click('Save automation');
    await waitFor(() => expect(hub.automations[0]!.name).toBe('Hallway'));
    expect(hub.automations).toHaveLength(1);
    expect(hub.automations[0]!.id).toBe(4);
  });

  it('delete lives inside the editor and asks twice', async () => {
    seed();
    await openApp();
    expect(screen.queryByLabelText('Delete automation Hall light')).toBeNull();
    click('Edit Hall light');
    click('Delete this automation');
    expect(hub.automations).toHaveLength(1);   // the first tap only arms it
    fireEvent.click(screen.getByText('Confirm'));
    await waitFor(() => expect(hub.automations).toHaveLength(0));
  });
});
