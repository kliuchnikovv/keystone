// @vitest-environment jsdom
import './setup-dom';
import { act, cleanup, fireEvent, render, renderHook, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { ButtonSetupScreen } from '../src/ui/ButtonSetupScreen';
import { useEntityActivity } from '../src/hooks/useEntityActivity';
import { DeviceSheet } from '../src/ui/DeviceSheet';
import type { Button, Entity, Scene } from '../src/protocol/messages';

// Setting up a remote. The hub cannot know what keys a remote has until the remote
// presses one, so the screen is built around that: press a key, see a row appear,
// then say what the key should do.

const remoteEntity: Entity = {
  id: 0x0102, name: 'Remote', room: 'Office', chip: 1, device: 'button',
  attrs: [{ id: 0x60, name: 'event', vt: 'enum8', flags: ['r', 'rep'], value: 0 }],
};

const plug: Entity = {
  id: 0x0100, name: 'Table', room: 'Office', chip: 1, device: 'switch',
  attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: true }],
};

const lamp: Entity = {
  id: 0x0101, name: 'Lamp', room: 'Office', chip: 1, device: 'light',
  attrs: [
    { id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: false },
    { id: 0x02, name: 'brightness', vt: 'u8', flags: ['r', 'w'], value: 100 },
  ],
};

function button(over: Partial<Button> = {}): Button {
  return { entity: 0x0102, seen: [], bound_to: null, bound_group: null, bind_pending: false, gestures: [], ...over };
}

function show(over: Partial<Parameters<typeof ButtonSetupScreen>[0]> = {}) {
  const request = over.request ?? vi.fn().mockResolvedValue({ ok: true });
  const props = {
    entity: remoteEntity,
    button: button(),
    entities: [remoteEntity, plug, lamp],
    scenes: [] as Scene[],
    pressedAt: null as number | null,
    request,
    onClose: vi.fn(),
    ...over,
  };
  return { ...render(<ButtonSetupScreen {...props} />), request, props };
}

afterEach(() => {
  cleanup();
  vi.restoreAllMocks();
});

describe('the setup screen', () => {
  it('asks the person to press a key and shows nothing until one arrives', () => {
    show();
    expect(screen.getByText(/press a key/i)).toBeTruthy();
    expect(screen.queryByText(/the top button/i)).toBeNull();
  });

  it('adds a row the moment a gesture arrives', () => {
    const { rerender, props } = show();
    rerender(<ButtonSetupScreen {...props} button={button({ seen: ['on', 'off'] })} />);
    expect(screen.getByText('the top button')).toBeTruthy();
    expect(screen.getByText('the bottom button')).toBeTruthy();
  });

  it('highlights the row on every later press of the same key', () => {
    // This is what identifies a key: press it, and its row lights up.
    const { rerender, props } = show({ button: button({ seen: ['on'] }) });
    expect(screen.queryByLabelText(/just pressed/i)).toBeNull();
    rerender(
      <ButtonSetupScreen {...props} button={button({ seen: ['on'] })} pressedAt={Date.now()} lastGesture="on" />,
    );
    expect(screen.getByLabelText('the top button, just pressed')).toBeTruthy();
  });

  it('saves a chosen function with button.set', async () => {
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({ button: button({ seen: ['on'] }), request });
    fireEvent.click(screen.getByTestId('gesture-on'));
    fireEvent.click(screen.getByText('Table'));
    fireEvent.click(screen.getByText('Switches Table'));
    await waitFor(() =>
      expect(request).toHaveBeenCalledWith('button.set', {
        entity: 0x0102, gesture: 'on', op: 'toggle', target: 0x0100,
      }),
    );
  });

  // The rig showed this one: a RODRET bound to a plug switched it on every press while
  // every row on the screen read "Does nothing yet".
  it('tells the person a bound remote already switches its device', () => {
    show({ button: button({ seen: ['on', 'off'], bound_to: 0x0100 }) });
    expect(screen.queryByText('Does nothing yet')).toBeNull();
    expect(screen.getAllByText('Switches Table itself').length).toBe(2);
  });

  // Without this the screen asks the person to press twice and the hub never counts, so
  // "the button, twice" could not light up however hard they tried.
  it('tells the hub to count presses while it is open', () => {
    const request = vi.fn().mockResolvedValue({});
    show({ button: button({ seen: ['on'] }), request });
    expect(request).toHaveBeenCalledWith('button.learn', { entity: 0x0102 });
  });

  it('arms the counting once, however often the screen re-renders', () => {
    // The hub logged eight identical button.learn requests inside one millisecond: the effect
    // depended on the request function, which the parent hands down fresh on every render, so
    // every render re-armed. A flood like that is what starved the hub into a watchdog reset.
    // Every render gets its own request function, as the app's does, but all of them report
    // to one counter — otherwise the re-armed call lands on a fresh spy and goes unseen.
    const sent = vi.fn().mockResolvedValue({ ok: true });
    const fresh = () => (op: string, args?: unknown) => sent(op, args);
    const { rerender, props } = show({ button: button({ seen: ['on'] }), request: fresh() });
    for (let i = 0; i < 5; i++) {
      rerender(<ButtonSetupScreen {...props} request={fresh()} />);
    }
    const learns = sent.mock.calls.filter((c: unknown[]) => c[0] === 'button.learn');
    expect(learns.length).toBe(1);
  });

  it('offers to connect an unbound remote to a device on its own chip', () => {
    // After an unbind the person has to be able to put it back. The rig left a remote
    // unbound with no way found to re-bind it, so the affordance is pinned here.
    show({ button: button({ seen: ['on'], bound_to: null }) });
    expect(screen.getByText(/connect it straight to a device/i)).toBeTruthy();
  });

  it('explains that a direct binding rules out a double press', () => {
    show({ button: button({ seen: ['on', 'off'], bound_to: 0x0100 }) });
    expect(screen.queryByText('the button, twice')).toBeNull();
    // It must say both halves: the hub still sees the presses (the rig showed them arriving),
    // and it does not count repeats, which is what rules the double press out.
    expect(screen.getByText(/still sees every press/i)).toBeTruthy();
    expect(screen.getByText(/does not count repeats/i)).toBeTruthy();
  });

  // The rig refused this one: a bound remote's row still opened the picker, and every choice
  // came back "invalid value: it is bound; unbind it first". The hub runs nothing for a bound
  // remote, so the screen must not offer a function it cannot keep.
  it('does not offer a function while the remote is bound', () => {
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({ button: button({ seen: ['on', 'off'], bound_to: 0x0100 }), request });
    fireEvent.click(screen.getByTestId('gesture-on'));
    expect(screen.queryByText(/which device\?/i)).toBeNull();
    expect(request.mock.calls.filter((c: unknown[]) => c[0] === 'button.set').length).toBe(0);
  });

  it('says what to do instead of giving a bound key a function', () => {
    // Tapping a row does nothing while the remote is bound, so the screen has to say why
    // and where the way out is — otherwise the row is just a dead tap.
    show({ button: button({ seen: ['on', 'off'], bound_to: 0x0100 }) });
    expect(screen.getByText(/disconnect it first/i)).toBeTruthy();
  });

  it('says hold does nothing on a target that cannot dim', () => {
    show({ button: button({ seen: ['up'] }) });
    fireEvent.click(screen.getByTestId('gesture-up'));
    fireEvent.click(screen.getByText('Table'));
    expect(screen.queryByText(/while held/i)).toBeNull();
  });

  it('asks for a key press to finish a binding and closes the step on the ack', () => {
    const { rerender, props } = show({ button: button({ seen: ['on'], bound_to: 0x0100, bind_pending: true }) });
    expect(screen.getByText(/press any key/i)).toBeTruthy();
    rerender(
      <ButtonSetupScreen {...props} button={button({ seen: ['on'], bound_to: 0x0100, bind_pending: false })} />,
    );
    expect(screen.queryByText(/press any key/i)).toBeNull();
  });
});

describe('seeing a press', () => {
  function pressed(code: number): Entity {
    return { ...remoteEntity, attrs: [{ ...remoteEntity.attrs[0]!, value: code }] };
  }

  it('reports the key that was pressed, not the pulse going back to idle', () => {
    // A press is a pulse: the code, then 0 again. Counting the 0 as a press would toast
    // twice for one press, and twice more for a double — the one thing this screen is for.
    const { result, rerender } = renderHook(({ list }) => useEntityActivity(list), {
      initialProps: { list: [pressed(0)] },
    });
    act(() => { rerender({ list: [pressed(2)] }); });
    const first = result.current.pressedAt.get(remoteEntity.id);
    expect(first).toBeTypeOf('number');
    expect(result.current.lastEvent.get(remoteEntity.id)).toBe(2);
    act(() => { rerender({ list: [pressed(0)] }); });
    expect(result.current.pressedAt.get(remoteEntity.id)).toBe(first);
    expect(result.current.lastEvent.get(remoteEntity.id)).toBe(2);
  });

  it('shows the controlling remote in the target device sheet', () => {
    render(
      <DeviceSheet
        entity={plug}
        status="online"
        reachable
        visible
        isPending={() => false}
        onSet={vi.fn()}
        onClose={vi.fn()}
        onRename={vi.fn().mockResolvedValue(true)}
        controllers={[{ entity: remoteEntity, button: button({ bound_to: plug.id }) }]}
        onOpenButton={vi.fn()}
      />,
    );
    expect(screen.getByText(/controlled by/i)).toBeTruthy();
    expect(screen.getByText('Remote')).toBeTruthy();
  });
});

it('opens a remote\'s own setup from its own sheet', () => {
  // The rig left an unbound remote as a tile of its own with no way into its setup: the only
  // route was the "Controlled by" row in the sheet of the device it was bound to, which an
  // unbound remote does not have. So the remote's own sheet has to carry the way in.
  const onOpenButton = vi.fn();
  render(
    <DeviceSheet
      entity={remoteEntity}
      status="online"
      reachable
      visible
      isPending={() => false}
      onSet={vi.fn()}
      onClose={vi.fn()}
      onRename={vi.fn().mockResolvedValue(true)}
      onOpenButton={onOpenButton}
    />,
  );
  fireEvent.click(screen.getByText(/set up this remote/i));
  expect(onOpenButton).toHaveBeenCalledWith(remoteEntity);
});

describe('binding a remote straight to a device', () => {
  it('never binds without being told which device, and warns before, not after', () => {
    // The warning matters: a bound remote loses double and triple for good, and the hub's
    // own functions with them. Saying so after the fact is no use.
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({ button: button({ seen: ['on'] }), request });
    fireEvent.click(screen.getByText(/connect it straight to a device/i));
    // The screen also arms press counting on mount; what must not have happened is a bind.
    expect(request).not.toHaveBeenCalledWith('button.bind', expect.anything());
    expect(screen.getByText(/double and triple/i)).toBeTruthy();
    fireEvent.click(screen.getByText('Table'));
    expect(request).toHaveBeenCalledWith('button.bind', { entity: 0x0102, target: 0x0100 });
  });

  it('offers only devices on the remote\u2019s own chip', () => {
    // A Zigbee bind reaches only what the Zigbee coordinator owns; offering a Matter device
    // would hand the person a remote that is bound to nothing and does nothing.
    const matterPlug: Entity = {
      id: 0x0300, name: 'Hall', room: null, chip: 3, device: 'switch',
      attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: false }],
    };
    show({ button: button({ seen: ['on'] }), entities: [remoteEntity, plug, matterPlug] });
    fireEvent.click(screen.getByText(/connect it straight to a device/i));
    expect(screen.getByText('Table')).toBeTruthy();
    expect(screen.queryByText('Hall')).toBeNull();
  });

  it('lets a bound remote go again', () => {
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({ button: button({ seen: ['on'], bound_to: 0x0100 }), request });
    fireEvent.click(screen.getByText(/disconnect it from/i));
    // Only the remote: the hub knows what it was bound to, and a group binding has no
    // target to name at all.
    expect(request).toHaveBeenCalledWith('button.unbind', { entity: 0x0102 });
  });
});

describe('a key that switches several devices', () => {
  it('makes an invisible group first, then points the key at it', async () => {
    // The group belongs to the key: nobody can see it, so it carries no name.
    // The screen also keeps `button.learn` going while it is open, so the calls that
    // matter are picked out by their op, not by their order.
    // The hub answers a create with `result: {index}` — the same shape as rule.add and
    // schedule.add, and what docs/app-protocol.md promises.
    const request = vi.fn().mockImplementation((op: string) =>
      Promise.resolve(op === 'group.put' ? { index: 7 } : { ok: true }));
    show({ button: button({ seen: ['on'] }), request });
    fireEvent.click(screen.getByLabelText('the top button'));
    fireEvent.click(await screen.findByText(/several devices/i));
    fireEvent.click(await screen.findByLabelText('Add Table to the group'));
    fireEvent.click(screen.getByLabelText('Add Lamp to the group'));
    fireEvent.click(screen.getByLabelText('Save group'));
    await waitFor(() =>
      expect(request).toHaveBeenCalledWith('group.put', { visible: false, members: [0x0100, 0x0101] }));
    await waitFor(() =>
      expect(request).toHaveBeenCalledWith('button.set',
        expect.objectContaining({ gesture: 'on', op: 'toggle', group: 7 })));
  });

  it('says so when the hub has no room for another group', async () => {
    const request = vi.fn().mockImplementation((op: string) =>
      Promise.resolve(op === 'group.put' ? null : { ok: true }));
    show({ button: button({ seen: ['on'] }), request });
    fireEvent.click(screen.getByLabelText('the top button'));
    fireEvent.click(await screen.findByText(/several devices/i));
    fireEvent.click(await screen.findByLabelText('Add Table to the group'));
    fireEvent.click(screen.getByLabelText('Add Lamp to the group'));
    fireEvent.click(screen.getByLabelText('Save group'));
    // The key must not be left pointing at a group that was never made.
    await waitFor(() => expect(screen.getByText(/could not make that group/i)).toBeTruthy());
    expect(request.mock.calls.some(([op]) => op === 'button.set')).toBe(false);
  });

  it('says which group a key switches', () => {
    // The hub stores a key's group as an id; only the group list turns it into a name. Without
    // it the one screen the feature exists for says the group is gone.
    show({
      button: button({ seen: ['on'], gestures: [{ gesture: 'on', op: 'toggle', group: 7 }] }),
      groups: [{ id: 7, name: '', room: null, visible: false, members: [0x0100, 0x0101] }],
    });
    expect(screen.getByText(/switches 2 devices/i)).toBeTruthy();
  });

  it('offers a device on another chip for a group', () => {
    // A group is run by the hub, not by the radio: it sends every command itself, so a Zigbee
    // remote can perfectly well switch a Matter lamp through one. Only a direct binding, which
    // the radio carries, is confined to the remote's own chip.
    const matterPlug: Entity = {
      id: 0x0300, name: 'Hall', room: null, chip: 3, device: 'switch',
      attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: false }],
    };
    show({ button: button({ seen: ['on'] }), entities: [remoteEntity, plug, matterPlug] });
    fireEvent.click(screen.getByLabelText('the top button'));
    fireEvent.click(screen.getByText(/several devices/i));
    expect(screen.getByLabelText('Add Hall to the group')).toBeTruthy();
  });

  it('gives a key a group the person already made', async () => {
    // Making a second, hidden group of the same lamps would leave two groups to keep in step;
    // the key takes the id of the one on screen, so changing that group changes what the key does.
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({
      request,
      button: button({ seen: ['on'] }),
      groups: [{ id: 4, name: 'Lamps', room: 'Office', icon: 'lamp', visible: true, members: [0x0100, 0x0101] }],
    });
    fireEvent.click(screen.getByLabelText('the top button'));
    fireEvent.click(await screen.findByLabelText('The group Lamps'));
    await waitFor(() =>
      expect(request).toHaveBeenCalledWith('button.set',
        expect.objectContaining({ gesture: 'on', op: 'toggle', group: 4 })));
    // No second group was made for it.
    expect(request.mock.calls.some((c: unknown[]) => c[0] === 'group.put')).toBe(false);
  });

  it("does not offer a bound remote a group, nor the key's own hidden one", () => {
    show({
      button: button({ seen: ['on'], bound_to: 0x0100 }),
      groups: [
        { id: 4, name: 'Lamps', room: null, icon: null, visible: true, members: [0x0100, 0x0101] },
        { id: 7, name: '', room: null, icon: null, visible: false, members: [0x0100, 0x0101] },
      ],
    });
    fireEvent.click(screen.getByLabelText('the top button'));
    expect(screen.queryByLabelText('The group Lamps')).toBeNull();
  });

  it("leaves a key's own hidden group out of the list", () => {
    // It has no name to show, and it exists only because some key already points at it.
    show({
      button: button({ seen: ['on'] }),
      groups: [{ id: 7, name: '', room: null, icon: null, visible: false, members: [0x0100, 0x0101] }],
    });
    fireEvent.click(screen.getByLabelText('the top button'));
    expect(screen.queryByText(/\(group\)/)).toBeNull();
  });

  it('does not offer several devices to a bound remote', () => {
    show({ button: button({ seen: ['on'], bound_to: 0x0100 }) });
    fireEvent.click(screen.getByLabelText('the top button'));
    expect(screen.queryByText(/several devices/i)).toBeNull();
  });
});

describe('binding a remote straight to a group', () => {
  const lamps = { id: 4, name: 'Lamps', room: 'Office', icon: 'lamp', visible: true, members: [0x0100, 0x0101] };

  it('offers the group beside the devices and binds the remote to it', () => {
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({ button: button({ seen: ['on'] }), groups: [lamps], request });
    fireEvent.click(screen.getByText(/connect it straight to a device or a group/i));
    fireEvent.click(screen.getByText('Lamps (group)'));
    expect(request).toHaveBeenCalledWith('button.bind', { entity: 0x0102, group: 4 });
  });

  it('says what a remote bound to a group does, and lets it go again', () => {
    // The hub reports a group binding as bound_to null plus the group's id: a client that
    // does not know about them shows "not bound" instead of a device 65533.
    const request = vi.fn().mockResolvedValue({ ok: true });
    show({ button: button({ seen: ['on'], bound_group: 4 }), groups: [lamps], request });
    expect(screen.getByText('Switches Lamps itself')).toBeTruthy();
    expect(screen.getByText(/talks to Lamps directly/i)).toBeTruthy();
    fireEvent.click(screen.getByText(/disconnect it from Lamps/i));
    expect(request).toHaveBeenCalledWith('button.unbind', { entity: 0x0102 });
  });

  it('does not offer a group the radio could not reach', () => {
    // A group whose members are not all switchable devices of this remote's own chip: the
    // Zigbee coordinator cannot bind a remote to a Matter lamp, and a binding the radio
    // cannot make leaves the remote doing nothing at all.
    const elsewhere = { ...lamps, id: 5, name: 'Mixed', members: [0x0100, 0x0300] };
    const hidden = { ...lamps, id: 6, name: '', visible: false };
    show({ button: button({ seen: ['on'] }), groups: [elsewhere, hidden] });
    fireEvent.click(screen.getByText(/connect it straight to a device/i));
    expect(screen.queryByText(/Mixed/)).toBeNull();
    expect(screen.queryByText(/\(group\)/)).toBeNull();
  });
});
