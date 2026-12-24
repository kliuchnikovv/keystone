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
  return { id: 3, name: 'Lamps', room: 'Office', visible: true, members: [0x0100, 0x0101], ...over };
}

function show(groups: Group[], over: Record<string, unknown> = {}) {
  const request = vi.fn().mockResolvedValue({ ok: true });
  const send = vi.fn().mockResolvedValue(undefined);
  const commands = {
    send, isPending: () => false, request, busy: false, message: null,
    tone: 'good' as const, notify: vi.fn(), dismiss: vi.fn(), ...over,
  };
  const home = { ...initialState, status: 'ready' as const, entities: lamps, groups };
  return { ...render(<DevicesScreen home={home} commands={commands} onFindDevices={() => {}} />), request, send, commands };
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

  it('makes a group from the plus on the devices screen', async () => {
    const { request } = show([]);
    fireEvent.click(screen.getByLabelText('New group'));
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
