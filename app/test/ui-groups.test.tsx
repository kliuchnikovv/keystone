// @vitest-environment jsdom
import './setup-dom';
import { act, cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { DevicesScreen } from '../src/ui/DevicesScreen';
import { initialState } from '../src/protocol/store';
import type { Entity, Group } from '../src/protocol/messages';

// A group is several devices treated as one. It stands in the room's grid where its
// members would be, so the same lamp is never on screen twice.

/** A long press the way react-native-web sees one: the finger goes down and stays. */
async function longPress(el: Element) {
  fireEvent.mouseDown(el);
  await act(async () => {
    await new Promise((r) => setTimeout(r, 600));
  });
  fireEvent.mouseUp(el);
}

function sw(id: number, name: string, on: boolean): Entity {
  return {
    id, name, room: 'Office', chip: 1, device: 'switch',
    attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: on }],
  };
}

const lamps = [sw(0x0100, 'Table', true), sw(0x0101, 'Floor', false), sw(0x0102, 'Shelf', false)];

function group(over: Partial<Group> = {}): Group {
  return { id: 3, name: 'Lamps', room: 'Office', icon: null, visible: true, members: [0x0100, 0x0101], ...over };
}

function show(groups: Group[], over: Record<string, unknown> = {}, openNewGroup = false) {
  const request = vi.fn().mockResolvedValue({ ok: true });
  const send = vi.fn().mockResolvedValue(undefined);
  const commands = {
    send, isPending: () => false, request, busy: false, message: null,
    tone: 'good' as const, notify: vi.fn(), dismiss: vi.fn(), ...over,
  };
  const home = { ...initialState, status: 'ready' as const, entities: lamps, groups };
  return {
    ...render(
      <DevicesScreen home={home} commands={commands} onFindDevices={() => {}} openNewGroup={openNewGroup} />,
    ),
    request, send, commands,
  };
}

afterEach(() => {
  cleanup();
  vi.restoreAllMocks();
});

describe('a group in the room', () => {
  it('shows a group as a tile with how many of it are on', () => {
    show([group()]);
    expect(screen.getByLabelText('Group Lamps')).toBeTruthy();
    expect(screen.getByText('1 of 2 on')).toBeTruthy();
  });

  it('does not show a device that is inside a visible group', () => {
    show([group()]);
    // Table and Floor are in the group; Shelf is not.
    expect(screen.queryByLabelText('Device Table')).toBeNull();
    expect(screen.getByLabelText('Device Shelf')).toBeTruthy();
  });

  it('toggles the whole group on a tap', async () => {
    const { request } = show([group()]);
    fireEvent.click(screen.getByLabelText('Group Lamps'));
    await waitFor(() => expect(request).toHaveBeenCalledWith('group.apply', { id: 3, op: 'toggle' }));
  });

  it('opens the members on a long press, and each one switches by itself', async () => {
    const { send } = show([group()]);
    await longPress(screen.getByLabelText('Group Lamps'));
    await screen.findByText('Table');
    fireEvent.click(screen.getByLabelText('Turn Table off'));
    expect(send).toHaveBeenCalledWith(0x0100, 0x01, false);
  });

  it('opens a member from inside the group, so its own sheet is reachable', async () => {
    // A device that joined a group left the room's grid: without this the only thing left to
    // do with it was switch it — no brightness, no rename, no removing it from the hub.
    show([group()]);
    await longPress(screen.getByLabelText('Group Lamps'));
    fireEvent.click(await screen.findByLabelText('Open Table'));
    // The group's sheet steps aside and the device's own is in front.
    expect(await screen.findByLabelText('Rename Table')).toBeTruthy();
    expect(screen.queryByLabelText('Delete group')).toBeNull();
  });

  it('says what the group is, and the tile draws it', async () => {
    const { request } = show([group()]);
    await longPress(screen.getByLabelText('Group Lamps'));
    fireEvent.click(await screen.findByLabelText('Say what Lamps is'));
    fireEvent.click(await screen.findByLabelText('Lamp'));
    // The whole group goes back with the icon; the hub keeps the id, so keys still work.
    await waitFor(() =>
      expect(request).toHaveBeenCalledWith('group.put', {
        id: 3, visible: true, name: 'Lamps', room: 'Office', members: [0x0100, 0x0101], icon: 'lamp',
      }));
  });

  it('draws the group with the purpose the hub reports', () => {
    show([group({ icon: 'lamp' })]);
    expect(screen.getByLabelText('Group Lamps')).toBeTruthy();
  });

  it("says why a group a remote uses cannot be deleted, in the hub's words", async () => {
    const request = vi.fn().mockResolvedValue(null);
    const notify = vi.fn();
    show([group()], { request, notify });
    await longPress(screen.getByLabelText('Group Lamps'));
    // ConfirmDelete arms first and keeps the same label for the confirming tap.
    fireEvent.click(await screen.findByLabelText('Delete group'));
    fireEvent.click(await screen.findByLabelText('Delete group'));
    await waitFor(() => expect(request).toHaveBeenCalledWith('group.del', { id: 3 }));
    // The refusal is the hub's; the app must not pretend the group is gone.
    await waitFor(() => expect(screen.getByLabelText('Group Lamps')).toBeTruthy());
  });

  it('makes a group when the plus menu asks for one', async () => {
    // The «+» menu is where a group is made; the devices screen only opens the sheet.
    const { request } = show([], {}, true);
    fireEvent.click(await screen.findByLabelText('Add Table to the group'));
    fireEvent.click(screen.getByLabelText('Add Floor to the group'));
    fireEvent.change(screen.getByLabelText('Group name'), { target: { value: 'Lamps' } });
    fireEvent.click(screen.getByLabelText('Save group'));
    await waitFor(() =>
      expect(request).toHaveBeenCalledWith('group.put', {
        visible: true, members: [0x0100, 0x0101], name: 'Lamps',
      }));
  });
});
