// @vitest-environment jsdom
import './setup-dom';
import { longPress } from './helpers';
import { act, cleanup, fireEvent, render, screen, waitFor, within } from '@testing-library/react';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { WebSocket as NodeWebSocket } from 'ws';
import type { SocketLike } from '../src/protocol/client';
import { locatePhone } from '../src/native/position';
import { Home } from '../src/ui/Home';
import type { Entity } from '../src/protocol/messages';
import { AutomationBuilder, type AutomationBuilderProps } from '../src/ui/AutomationBuilder';
import { NewAutomation, type NewAutomationProps } from '../src/ui/NewAutomation';
import { attrOptions, emptyAutomationDraft, PRESET_AUTOMATIONS, type ActionDraft, type AutomationDraft } from '../src/model/automation';
import { AutomationTimeline } from '../src/ui/AutomationTimeline';
import { useState } from 'react';
import { MockHub, defaultEntities } from '../tools/mock-hub/hub';

const wsFactory = (url: string) => new NodeWebSocket(url) as unknown as SocketLike;
vi.mock('../src/native/position', () => ({ locatePhone: vi.fn() }));
// Stub for skipped tests that reference the old collapsible-section UI.
const openSection = (_name: string) => {};
let hub: MockHub;

beforeEach(async () => {
  hub = await MockHub.start({ helloTimeoutMs: 500, ackDelayMs: 10 });
});
afterEach(async () => {
  cleanup();
  await hub.close();
});

async function openApp() {
  render(
    <Home
      settings={{ url: hub.url, token: hub.token }}
      onChangeHub={() => {}}
      clientOptions={{ socketFactory: wsFactory, backoffMs: { min: 20, max: 60 }, requestTimeoutMs: 2000 }}
    />,
  );
  await screen.findByText('plug1');
}
const type = (label: string, value: string) => fireEvent.change(screen.getByLabelText(label), { target: { value } });
const click = (label: string) => fireEvent.click(screen.getByLabelText(label));
/** Scroll a column of the duration wheel to a position. */
const scrollWheel = (column: 'hours' | 'minutes', y: number) => {
  const el = screen.getByTestId(`wheel-${column}`);
  el.scrollTop = y;
  fireEvent.scroll(el);
};
const gotoAutomations = async () => {
  click('Automations');
  await screen.findByLabelText('Create automation');
};

describe('Renaming a device', () => {
  it('gives a device a name, which every client then sees', async () => {
    await openApp();
    expect(screen.getByLabelText('Device Motion sensor 0x0102')).toBeTruthy();
    await longPress(screen.getByLabelText('Device Motion sensor 0x0102'));
    click('Rename Motion sensor 0x0102');
    type('Name', 'hall_motion');
    click('Save name');
    await waitFor(() => expect(screen.getByLabelText('Device hall_motion')).toBeTruthy());
    expect(hub.entities.find((e) => e.id === 0x0102)!.name).toBe('hall_motion');
    expect(screen.queryByLabelText('Name')).toBeNull(); // the editor closed
  });

  it('explains a bad name without asking the hub', async () => {
    await openApp();
    await longPress(screen.getByLabelText('Device lamp'));
    click('Rename lamp');
    type('Name', 'bad/name');
    click('Save name');
    expect(await screen.findByText(/Letters, digits, spaces/)).toBeTruthy();
    expect(hub.entities.find((e) => e.id === 0x0101)!.name).toBe('lamp');
  });

  it('shows the hub\'s refusal (a name already in use) and keeps the editor open', async () => {
    await openApp();
    await longPress(screen.getByLabelText('Device lamp'));
    click('Rename lamp');
    type('Name', 'plug1');
    click('Save name');
    expect(await screen.findByText(/Invalid value: name in use/)).toBeTruthy();
    expect(screen.getByLabelText('Name')).toBeTruthy();
  });

  it('removes a name', async () => {
    await openApp();
    await longPress(screen.getByLabelText('Device lamp'));
    click('Rename lamp');
    click('Remove name');
    await waitFor(() => expect(screen.getByLabelText('Device Light 0x0101')).toBeTruthy());
    expect(hub.entities.find((e) => e.id === 0x0101)!.name).toBeNull();
  });
});

describe('Rooms', () => {
  it('moves a device into a room, which the hub keeps and every client then sees', async () => {
    await openApp();
    await longPress(screen.getByLabelText('Device lamp'));
    click('Move lamp to another room');
    click('Move to Kitchen');
    await waitFor(() => expect(hub.entities.find((e) => e.id === 0x0101)!.room).toBe('Kitchen'));
    // The device is renamed nowhere: a room is not a name.
    expect(hub.entities.find((e) => e.id === 0x0101)!.name).toBe('lamp');
    await waitFor(() => expect(screen.getByLabelText('Room Kitchen')).toBeTruthy());
    expect(screen.getByLabelText('Room Unassigned')).toBeTruthy();
  });

  it('takes a device out of its room', async () => {
    await openApp();
    await longPress(screen.getByLabelText('Device plug1'));
    click('Move plug1 to another room');
    click('Move to Office');
    await waitFor(() => expect(hub.entities.find((e) => e.id === 0x0100)!.room).toBe('Office'));
    click('Move plug1 to another room'); // the picker closes after a choice
    click('Remove room');
    await waitFor(() => expect(hub.entities.find((e) => e.id === 0x0100)!.room).toBeNull());
  });

  it('marks the room the device is in when the picker opens', async () => {
    hub.entities[0]!.room = 'Hallway';
    await openApp();
    await longPress(screen.getByLabelText('Device plug1'));
    click('Move plug1 to another room');
    expect(screen.getByLabelText('Move to Hallway (current room)')).toBeTruthy();
    expect(screen.getByLabelText('Move to Kitchen')).toBeTruthy();
  });
});

// The old Schedules / Timers / Rules describe blocks tested the previous AutomationsScreen
// that had per-kind forms accessible via "Add schedule" / "Add timer" / "Add rule" buttons.
// The current AutomationsScreen has a unified list and a single "Create automation" entry
// point (NewAutomation → AutomationBuilder). Those flows are covered by "The automation
// builder" and "The examples screen" describe blocks below.

describe('Editing a scene', () => {
  const evening = () => ({ name: 'evening', actions: [
    { entity: 0x0100, attr: 1, value: true },
    { entity: 0x0101, attr: 2, value: 254 },
  ] });

  it('changes values, removes a setting, adds another, and saves under the same name', async () => {
    hub.scenes.push(evening());
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Edit scene evening');
    click('Edit scene evening');
    await screen.findByText('Edit scene evening');
    click('plug1 · Power value Off');                     // flip plug1 to off
    type('lamp · Brightness value', '40');
    click('Add setting');
    fireEvent.click(await screen.findByText('lamp · Power'));
    click('lamp · Power value On');
    click('Save changes');
    await waitFor(() => expect(hub.scenes[0]!.actions).toEqual([
      { entity: 0x0100, attr: 1, value: false },
      { entity: 0x0101, attr: 2, value: 102 },            // 40 % of 254
      { entity: 0x0101, attr: 1, value: true },
    ]));
    expect(hub.scenes).toHaveLength(1);                    // replaced, not duplicated
    await screen.findByLabelText('scene evening');         // back to the list
    expect(screen.queryByText('Edit scene evening')).toBeNull();
  });

  it('removing a setting works; a scene must keep at least one', async () => {
    hub.scenes.push(evening());
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Edit scene evening');
    click('Edit scene evening');
    click('Remove setting lamp · Brightness');
    click('Save changes');
    await waitFor(() => expect(hub.scenes[0]!.actions).toHaveLength(1));
    click('Edit scene evening');
    click('Remove setting plug1 · Power');
    click('Save changes');
    expect(await screen.findByText(/at least one/)).toBeTruthy();
    expect(hub.scenes[0]!.actions).toHaveLength(1);
  });

  it('a wrong value is named and nothing is sent; Cancel leaves the scene alone', async () => {
    hub.scenes.push(evening());
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Edit scene evening');
    click('Edit scene evening');
    type('lamp · Brightness value', '250');
    click('Save changes');
    expect(await screen.findByText(/lamp · Brightness: Out of range/)).toBeTruthy();
    click('Cancel');
    expect(hub.scenes[0]!.actions[1]!.value).toBe(254);
    await screen.findByLabelText('scene evening');
  });

  it('"use what the devices are doing now" refreshes the values, and settings of vanished devices are dropped with a note', async () => {
    hub.scenes.push({ name: 'evening', actions: [
      { entity: 0x0100, attr: 1, value: false },
      { entity: 0x0101, attr: 2, value: 254 },
      { entity: 0x7777, attr: 1, value: true },
    ] });
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Edit scene evening');
    click('Edit scene evening');
    expect(await screen.findByText(/1 setting refer to devices that are gone/)).toBeTruthy();
    click('Use current state');
    click('Save changes');
    await waitFor(() => expect(hub.scenes[0]!.actions).toEqual([
      { entity: 0x0100, attr: 1, value: true },            // plug1 is on right now
      { entity: 0x0101, attr: 2, value: 128 },             // the lamp is at 128
    ]));
  });
});

describe('Wi-Fi', () => {
  it('scans, picks a network, asks for the password and sends it; the app reconnects by itself', async () => {
    await openApp();
    click('Settings');
    click('Network');
    await screen.findByText(/home · -58 dBm · 192.168.0.202/);
    click('Change network');
    click('Scan for networks');
    await screen.findByLabelText('Network cafe');
    expect(screen.getByLabelText('Network cafe').textContent).toContain('open');
    click('Network neighbour');
    expect((screen.getByLabelText('Network name') as HTMLInputElement).value).toBe('neighbour');
    type('Wi-Fi password', 'goodpass1');
    click('Connect');
    await screen.findByText(/Switching to neighbour/);
    expect(hub.wifiRequests).toEqual([{ ssid: 'neighbour', password: 'goodpass1', kept: true }]);
    // The hub dropped the connection while it switched; the app came back and shows the new network.
    await screen.findByText(/neighbour · -77 dBm · 192.168.0.77/, {}, { timeout: 4000 });
  });

  it('an open network needs no password, and a too-short password is explained without bothering the hub', async () => {
    await openApp();
    click('Settings');
    click('Network');
    click('Change network');
    type('Network name', 'home');
    type('Wi-Fi password', 'short');
    click('Connect');
    expect(await screen.findByText(/The password is 8 to 63 characters/)).toBeTruthy();
    expect(hub.wifiRequests).toHaveLength(0);
    type('Wi-Fi password', '');
    type('Network name', 'cafe');
    click('Connect');
    await screen.findByText(/Switching to cafe/);
    expect(hub.wifiRequests[0]).toMatchObject({ ssid: 'cafe', password: '' });
  });
});

describe('The sun', () => {
  it('the Hub tab sets and clears the location; the sun times show up', async () => {
    await openApp();
    click('Settings');
    click('Location');
    // The hub's own facts arrive as a separate event: give it room on a loaded machine.
    await screen.findByText(/Not set/, undefined, { timeout: 5000 });
    click('Set location');
    type('Latitude', '50.08');
    type('Longitude', '14.43');
    click('Save location');
    await screen.findByText(/50\.0800, 14\.4300 · sunrise 06:00, sunset 18:00/);
    expect(hub.location).toEqual({ lat: 50.08, lon: 14.43 });
    click('Clear location');
    await screen.findByText(/Not set/);
    expect(hub.location).toBeNull();
  });

  it('the phone can give the location in one tap', async () => {
    vi.mocked(locatePhone).mockResolvedValue({ ok: true, lat: 50.09, lon: 14.42 });
    await openApp();
    click('Settings');
    click('Location');
    click('Use phone location');
    await screen.findByText(/50\.0900, 14\.4200/);
    expect(hub.location).toEqual({ lat: 50.09, lon: 14.42 });
  });

  it('a refused phone location says so and leaves the hub alone', async () => {
    vi.mocked(locatePhone).mockResolvedValue({ ok: false, error: 'Location access was not allowed. Type the coordinates instead.' });
    await openApp();
    click('Settings');
    click('Location');
    click('Use phone location');
    expect(await screen.findByText(/not allowed/)).toBeTruthy();
    expect(hub.location).toBeNull();
  });

  it('a bad location is explained without asking the hub', async () => {
    await openApp();
    click('Settings');
    click('Location');
    click('Set location');
    type('Latitude', '95');
    type('Longitude', '14');
    click('Save location');
    expect(await screen.findByText(/Latitude is between -90 and 90/)).toBeTruthy();
    expect(hub.location).toBeNull();
  });

});

describe('Automations that apply a scene', () => {
  const night = { name: 'night', actions: [{ entity: 0x0101, attr: 1, value: true }] };



  it('a scene that something uses cannot be deleted, and the hub says why', async () => {
    hub.scenes.push(night);
    hub.schedules.push({ index: 0, time: '22:00', days: 'daily', scene: 'night' });
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('scene night');
    click('Delete scene night');
    click('Delete scene night');
    expect(await screen.findByText(/scene is used by a schedule, timer or rule/)).toBeTruthy();
    expect(hub.scenes).toHaveLength(1);
  });
});

describe('Scenes', () => {
  it('saves the chosen devices as they are now, shows the scene, and deletes it after a second tap', async () => {
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Add scene');
    click('Add scene');
    type('Scene name', 'evening');
    click('Include plug1');
    click('Include lamp');
    // plug1 is on, the lamp is off at 50 % in the mock home.
    expect(screen.getByLabelText('Scene contents').textContent).toBe('Will save: plug1 on · lamp off · lamp brightness 50 %');
    click('Save scene');
    await screen.findByLabelText('scene evening');
    expect(hub.scenes).toEqual([
      { name: 'evening', actions: [
        { entity: 0x0100, attr: 1, value: true },
        { entity: 0x0101, attr: 1, value: false },
        { entity: 0x0101, attr: 2, value: 128 },
      ] },
    ]);

    click('Delete scene evening');
    expect(hub.scenes).toHaveLength(1); // the first tap only arms it
    click('Delete scene evening');
    await waitFor(() => expect(screen.queryByLabelText('scene evening')).toBeNull());
    expect(hub.scenes).toHaveLength(0);
  });

  it('refuses a bad name or no devices without asking the hub', async () => {
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Add scene');
    click('Add scene');
    type('Scene name', 'Evening');
    click('Include plug1');
    click('Save scene');
    expect(await screen.findByText(/Use a-z, 0-9 and _/)).toBeTruthy();
    type('Scene name', 'evening');
    click('Include plug1'); // un-pick
    click('Save scene');
    expect(await screen.findByText(/Choose at least one device/)).toBeTruthy();
    expect(hub.scenes).toHaveLength(0);
  });

  it('a read-only device is not offered (the motion sensor has nothing to set)', async () => {
    await openApp();
    click('Automations');
    click('Scenes');
    await screen.findByLabelText('Add scene');
    click('Add scene');
    expect(screen.queryByLabelText('Include Motion sensor 0x0102')).toBeNull();
    expect(screen.getByLabelText('Include plug1')).toBeTruthy();
  });

  it('applies a scene from the Devices tab: the devices follow and the count is shown', async () => {
    hub.scenes.push({ name: 'night', actions: [
      { entity: 0x0100, attr: 1, value: false },
      { entity: 0x0101, attr: 1, value: true },
    ] });
    await openApp();
    await screen.findByLabelText('Apply scene night');
    click('Apply scene night');
    await screen.findByText("Applied 'night': 2 settings sent");
    expect(hub.scenesApplied).toEqual(['night']);
    await waitFor(() => expect(screen.getByLabelText('lamp is on')).toBeTruthy());
    expect(screen.getByLabelText('plug1 is off')).toBeTruthy();
  });

  it('says so when part of a scene could not be applied (the chip is silent)', async () => {
    hub.scenes.push({ name: 'night', actions: [{ entity: 0x0100, attr: 1, value: false }] });
    await openApp();
    act(() => hub.setChipStatus(1, 'silent'));
    await screen.findByLabelText('Apply scene night');
    click('Apply scene night');
    await screen.findByText(/Applied 'night': 0 sent, 1 skipped/);
  });
});

describe('The automation builder', () => {
  const entities = defaultEntities();
  const scenes = [{ name: 'night', actions: [{ entity: 0x0101, attr: 1, value: true }] }];

  const renderBuilder = (initial: AutomationDraft, over: Partial<AutomationBuilderProps> = {}) => {
    const onSubmit = vi.fn(async () => true);
    const onCancel = vi.fn();
    render(
      <AutomationBuilder
        entities={entities}
        scenes={[]}
        hasLocation={false}
        initial={initial}
        busy={false}
        onSubmit={onSubmit}
        onCancel={onCancel}
        {...over}
      />,
    );
    return { onSubmit, onCancel };
  };

  it('says what it is while the draft is half-built, and grows as it is filled', async () => {
    renderBuilder(emptyAutomationDraft('device'));
    expect(screen.getByText('When … → then …')).toBeTruthy();
    click('When: what to look at');
    click('Choose Motion sensor 0x0102 · Presence');
    expect(screen.getByText(/When Motion sensor 0x0102/)).toBeTruthy();
  });

  it('a time of day has a time slot and no condition slot', () => {
    renderBuilder(emptyAutomationDraft('timeOfDay'));
    expect(screen.getByLabelText('Time')).toBeTruthy();
    expect(screen.queryByLabelText('More options')).toBeNull();
    expect(screen.queryByText(/Only while/)).toBeNull();
  });

  it('a device has the extra options: a condition, a window and a cool-down', () => {
    renderBuilder(emptyAutomationDraft('device'));
    click('More options');
    expect(screen.getByLabelText('Add a condition')).toBeTruthy();
    expect(screen.getByLabelText('Between times')).toBeTruthy();
    expect(screen.getByLabelText('Cooldown (seconds)')).toBeTruthy();
  });

  it('saves a time of day as a schedule', async () => {
    const { onSubmit } = renderBuilder(emptyAutomationDraft('timeOfDay'));
    type('Time', '22:00');
    click('Step 1: what to change');
    click('Choose lamp · Power');
    click('Step 1: Off');
    click('Save automation');
    await waitFor(() => expect(onSubmit).toHaveBeenCalledWith('automation.add', { time: '22:00', days: 'daily', then: [{ entity: 257, attr: 1, value: false }] }));
  });

  it('saves a delay as a timer, and a date as a one-off schedule', async () => {
    const { onSubmit } = renderBuilder(emptyAutomationDraft('delay'));
    click('Step 1: what to change');
    click('Choose lamp · Power');
    click('Step 1: On');
    click('Preset 15 minutes');
    click('Save automation');
    await waitFor(() => expect(onSubmit).toHaveBeenCalledWith('automation.add', { then: [{ entity: 257, attr: 1, value: true, after: 900 }] }));

    cleanup();
    const second = renderBuilder(emptyAutomationDraft('date'));
    type('Date', '2099-12-31');
    type('Time', '19:00');
    click('Step 1: what to change');
    click('Choose lamp · Power');
    click('Step 1: Off');
    click('Save automation');
    await waitFor(() => expect(second.onSubmit).toHaveBeenCalledWith('automation.add', { time: '19:00', date: '2099-12-31', then: [{ entity: 257, attr: 1, value: false }] }));
  });

  it('a scene is offered as a step only when there are scenes', () => {
    renderBuilder(emptyAutomationDraft('device'));
    expect(screen.queryByLabelText('Add a scene step')).toBeNull();
    cleanup();
    renderBuilder(emptyAutomationDraft('device'), { scenes });
    expect(screen.getByLabelText('Add a scene step')).toBeTruthy();
  });

  it('several devices and a later step are one automation', async () => {
    const { onSubmit } = renderBuilder({
      ...emptyAutomationDraft('device'),
      trigger: { option: null, op: '==', value: 'on' },
    });
    click('When: what to look at');
    click('Choose Motion sensor 0x0102 · Presence');
    click('When: Someone is there');
    click('Step 1: what to change');
    click('Choose lamp · Power');
    click('Step 1: On');
    click('Add a device to step 1');
    click('Choose plug1 · Power');
    click('Add a step later');
    scrollWheel('minutes', 6 * 34);  // 30 minutes
    click('Add the step');
    click('Step 2: what to change');
    click('Choose lamp · Power');
    click('Step 2: Off');
    click('Save automation');
    await waitFor(() =>
      expect(onSubmit).toHaveBeenCalledWith('automation.add', {
        when: { entity: 258, attr: 0x50, op: '==', value: true },
        then: [
          { entity: 257, attr: 1, value: true },
          { entity: 256, attr: 1, value: true },
          { entity: 257, attr: 1, value: false, after: 1800 },
        ],
      }),
    );
  });

  it('an example that still needs a device says so instead of sending anything', async () => {
    const preset = PRESET_AUTOMATIONS.find((p) => p.id === 'off-after-delay')!.make();
    const { onSubmit } = renderBuilder({ ...preset, minutes: '5' });
    click('Save automation');
    expect(await screen.findByText('Pick a device')).toBeTruthy();
    expect(onSubmit).not.toHaveBeenCalled();
  });

  it('the kind can be changed, and the old kind leaves nothing behind', async () => {
    const { onSubmit } = renderBuilder(emptyAutomationDraft('device'));
    click('When: what to look at');
    click('Choose Motion sensor 0x0102 · Presence');
    // switch to "a time of day": the rule's trigger must not travel with the schedule
    click('When: what starts it');
    click('Choose A time of day');
    type('Time', '07:30');
    click('Step 1: what to change');
    click('Choose lamp · Power');
    click('Step 1: On');
    click('Save automation');
    await waitFor(() => expect(onSubmit).toHaveBeenCalledWith('automation.add', { time: '07:30', days: 'daily', then: [{ entity: 257, attr: 1, value: true }] }));
  });
});

// ---- the way in: examples first, then the builder -----------------------------------------

describe('The examples screen', () => {
  const entities = defaultEntities();

  const renderExamples = (over: Partial<NewAutomationProps> = {}) => {
    const onSubmit = vi.fn(async () => true);
    const onCancel = vi.fn();
    render(
      <NewAutomation
        entities={entities}
        scenes={[]}
        hasLocation={false}
        busy={false}
        onSubmit={onSubmit}
        onCancel={onCancel}
        {...over}
      />,
    );
    return { onSubmit, onCancel };
  };

  it('lists every example, plus a way to start from scratch', () => {
    // with a scene in the hub, the scene example belongs to the list
    renderExamples({ scenes: [{ name: 'night', actions: [{ entity: 0x0101, attr: 1, value: true }] }] });
    for (const p of PRESET_AUTOMATIONS) expect(screen.getByLabelText(p.label)).toBeTruthy();
    expect(screen.getByLabelText('From scratch')).toBeTruthy();
  });

  it('an example opens the builder with its fields filled in', () => {
    renderExamples();
    click('Turn something off at night');
    expect((screen.getByLabelText('Time') as HTMLInputElement).value).toBe('23:00');
    expect(screen.getByLabelText('Save automation')).toBeTruthy();
  });

  it('"from scratch" asks what starts it, then opens an empty builder', () => {
    renderExamples();
    click('From scratch');
    click('When: what starts it');
    click('Choose A time of day');
    expect((screen.getByLabelText('Time') as HTMLInputElement).value).toBe('');
  });

  it('the builder saves what the person built', async () => {
    const { onSubmit } = renderExamples();
    click('Turn something off at night');
    click('Then: what to set');
    click('Choose lamp · Power');
    click('Save automation');
    await waitFor(() => expect(onSubmit).toHaveBeenCalledWith('schedule.add', { time: '23:00', days: 'daily', entity: 257, action: 'off' }));
  });

  it('cancelling goes back out', () => {
    const { onCancel } = renderExamples();
    click('Cancel');
    expect(onCancel).toHaveBeenCalled();
  });
});

// ---- one list for every automation ---------------------------------------------------------

describe('One list for every automation', () => {
  const hubRequest = async (op: string, args: Record<string, unknown>) => {
    const ws = new NodeWebSocket(hub.url);
    await new Promise<void>((r) => ws.on('open', () => r()));
    ws.send(JSON.stringify({ type: 'hello', v: 1, token: hub.token }));
    await new Promise((r) => setTimeout(r, 100));
    ws.send(JSON.stringify({ type: 'req', id: 1, op, args }));
    await new Promise((r) => setTimeout(r, 100));
    ws.close();
  };

  const seed = async () => {
    hub.rules.push({ index: 0, when: { entity: 258, attr: 0x50, op: '==', value: true }, then: { entity: 257, attr: 1, value: true } });
    hub.schedules.push({ index: 0, time: '22:00', days: 'daily', entity: 256, attr: 1, action: 'off' });
    await hubRequest('timer.add', { entity: 257, action: 'on', delay_s: 600 });
  };

  it('rules, schedules and timers stand in one list, not in three tabs', async () => {
    await seed();
    await openApp();
    await gotoAutomations();
    expect(screen.getByLabelText('All automations').textContent).toContain('(3)');
    expect(screen.getByLabelText('rule 1')).toBeTruthy();
    expect(screen.getByLabelText('schedule 22:00 · Off plug1')).toBeTruthy();
    expect(screen.getByLabelText('timer On lamp')).toBeTruthy();
    // the old tabs are gone
    expect(screen.queryByLabelText('Schedules')).toBeNull();
    expect(screen.queryByLabelText('Timers')).toBeNull();
    expect(screen.queryByLabelText('Rules')).toBeNull();
  });

  it('each row is deleted with the call of its own kind', async () => {
    await seed();
    await openApp();
    await gotoAutomations();
    click('Delete schedule 22:00 · Off plug1');
    fireEvent.click(screen.getByText('Confirm'));
    await waitFor(() => expect(hub.schedules).toHaveLength(0));
    click('Delete timer On lamp');
    fireEvent.click(screen.getByText('Confirm'));
    await waitFor(() => expect(hub.timersCount()).toBe(0));
    click('Delete rule 1');
    fireEvent.click(screen.getByText('Confirm'));
    await waitFor(() => expect(hub.rules).toHaveLength(0));
  });

  it('scenes stay in their own section', async () => {
    hub.scenes.push({ name: 'evening', actions: [{ entity: 0x0101, attr: 1, value: true }] });
    await openApp();
    await gotoAutomations();
    // the list of automations is what the screen opens on
    expect(screen.queryByLabelText('scene evening')).toBeNull();
    click('Scenes');
    await screen.findByLabelText('scene evening');
    expect(screen.getByLabelText('Add scene')).toBeTruthy();
  });

  it('"create automation" opens the examples', async () => {
    hub.scenes.push({ name: 'night', actions: [{ entity: 0x0101, attr: 1, value: true }] });
    await openApp();
    await gotoAutomations();
    click('Create automation');
    expect(await screen.findByText('What should happen?')).toBeTruthy();
    for (const p of PRESET_AUTOMATIONS) expect(screen.getByLabelText(p.label)).toBeTruthy();
  });
});

// ---- the corners the review found -----------------------------------------------------------

describe('The corners', () => {
  const scenePreset = () => PRESET_AUTOMATIONS.find((p) => p.id === 'scene-on-time')!.make();

  it('the scene example is not offered when the hub has no scenes', () => {
    render(<NewAutomation entities={defaultEntities()} scenes={[]} hasLocation={false} busy={false}
      onSubmit={async () => true} onCancel={() => {}} />);
    expect(screen.queryByLabelText('Apply a scene at a time')).toBeNull();
  });

  it('a scene example in a home without scenes is not a dead end', async () => {
    const onSubmit = vi.fn(async () => true);
    render(<AutomationBuilder entities={defaultEntities()} scenes={[]} hasLocation={false} initial={scenePreset()}
      busy={false} onSubmit={onSubmit} onCancel={() => {}} />);
    // the person can still say what happens
    expect(screen.getByLabelText('Then: what to set')).toBeTruthy();
    type('Time', '22:00');
    click('Then: what to set');
    click('Choose lamp · Power');
    click('Save automation');
    await waitFor(() => expect(onSubmit).toHaveBeenCalledWith('schedule.add', { time: '22:00', days: 'daily', entity: 257, action: 'off' }));
  });

  it('a value typed for one attribute does not follow another', async () => {
    const onSubmit = vi.fn(async () => true);
    render(<AutomationBuilder entities={defaultEntities()} scenes={[]} hasLocation={false} initial={emptyAutomationDraft('device')}
      busy={false} onSubmit={onSubmit} onCancel={() => {}} />);
    click('Step 1: what to change');
    click('Choose lamp · Brightness');
    type('Step 1 value', '50');
    // a brightness is not an on/off: the old number must not follow the new device
    click('Remove lamp · Brightness from step 1');
    click('When: what starts it');
    click('Choose A time of day');
    type('Time', '22:00');
    click('Step 1: what to change');
    click('Choose plug1 · Power');
    click('Save automation');
    await waitFor(() => expect(onSubmit).toHaveBeenCalledWith('automation.add', { time: '22:00', days: 'daily', then: [{ entity: 256, attr: 1, value: false }] }));
  });

  it('a schedule offers only the on/off switch, not another kind of yes/no', () => {
    const entities: Entity[] = [
      ...defaultEntities(),
      { id: 0x200, name: 'box', room: null, chip: 1, device: 'switch',
        attrs: [{ id: 0x02, name: 'door_open', vt: 'bool', flags: ['r', 'w'], value: false }] },
    ];
    render(<AutomationBuilder entities={entities} scenes={[]} hasLocation={false} initial={emptyAutomationDraft('timeOfDay')}
      busy={false} onSubmit={async () => true} onCancel={() => {}} />);
    click('Then: what to set');
    expect(screen.getByLabelText('Choose plug1 · Power')).toBeTruthy();
    expect(screen.queryByLabelText('Choose box · Door open')).toBeNull();
  });
});

// ---- the timeline of steps -------------------------------------------------------------

describe('The timeline of steps', () => {
  const entities = defaultEntities();

  const renderTimeline = (actions: ActionDraft[] = []) => {
    const onChange = vi.fn();
    const Harness = () => {
      const [a, setA] = useState<ActionDraft[]>(actions);
      return (
        <AutomationTimeline
          actions={a}
          onChange={(next) => { setA(next); onChange(next); }}
          entities={entities}
          scenes={[]}
          groups={[]}
        />
      );
    };
    render(<Harness />);
    return { onChange };
  };

  const dev = (label: string, value: string, after = 0): ActionDraft => ({
    option: attrOptions(entities, { writable: true }).find((o) => o.label === label)!,
    value,
    scene: null,
    after,
  });

  it('groups actions by their delay and heads each group with the delay', () => {
    renderTimeline([dev('lamp · Power', 'on'), dev('plug1 · Power', 'off', 1800)]);
    expect(screen.getByText('NOW')).toBeTruthy();
    expect(screen.getByText('30 MIN LATER')).toBeTruthy();
  });

  it('turning off three plugs is one row with three devices, and sends three actions', () => {
    const { onChange } = renderTimeline([dev('lamp · Power', 'off')]);
    click('Add a device to step 1');
    click('Choose plug1 · Power');
    expect(onChange).toHaveBeenCalled();
    const sent = onChange.mock.calls.at(-1)![0] as ActionDraft[];
    expect(sent).toHaveLength(2);
    expect(sent.every((a) => a.value === 'off' && a.after === 0)).toBe(true);
    // Both devices are in the same row, under one value.
    expect(screen.getAllByLabelText(/^Remove .* from step 1$/)).toHaveLength(2);
  });

  it('adding a later step asks for the delay and puts the action in its own group', () => {
    const { onChange } = renderTimeline([dev('lamp · Power', 'on')]);
    click('Add a step later');
    scrollWheel('minutes', 6 * 34); // 30 minutes
    click('Add the step');
    const sent = onChange.mock.calls.at(-1)![0] as ActionDraft[];
    expect(sent).toHaveLength(2);
    expect(sent[1]!.after).toBe(1800);
    expect(screen.getByText('30 MIN LATER')).toBeTruthy();
  });

  it('never says "scene" or "group" on the way to several devices', () => {
    renderTimeline([dev('lamp · Power', 'off')]);
    expect(screen.queryByText(/scene/i)).toBeNull();
    expect(screen.getByLabelText('Add a device to step 1')).toBeTruthy();
  });

  it('a step that is still empty says so instead of looking finished', () => {
    renderTimeline([{ option: null, value: '', scene: null, after: 0 }]);
    expect(screen.getByText('Pick a device')).toBeTruthy();
  });
});
