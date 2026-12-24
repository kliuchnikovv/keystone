// @vitest-environment jsdom
// The «+» menu: the ways to add something.
import './setup-dom';
import { cleanup, fireEvent, render, screen } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { AddMenu } from '../src/ui/AddMenu';

afterEach(cleanup);

describe('the add menu', () => {
  it('offers a device, a scene, an automation and a group', () => {
    render(<AddMenu visible onClose={() => {}} onDevice={() => {}} onScene={() => {}} onAutomation={() => {}} onGroup={() => {}} />);
    expect(screen.getByLabelText('Device')).toBeTruthy();
    expect(screen.getByLabelText('Scene')).toBeTruthy();
    expect(screen.getByLabelText('Automation')).toBeTruthy();
    expect(screen.getByLabelText('Group')).toBeTruthy();
    // The transport is the hub's business, not the user's.
    expect(screen.queryByText(/Zigbee/)).toBeNull();
    expect(screen.queryByText(/Bluetooth/)).toBeNull();
    expect(screen.queryByText(/Matter/)).toBeNull();
  });

  it('each row calls back', () => {
    const onDevice = vi.fn();
    const onScene = vi.fn();
    const onAutomation = vi.fn();
    const onGroup = vi.fn();
    render(
      <AddMenu
        visible onClose={() => {}}
        onDevice={onDevice} onScene={onScene} onAutomation={onAutomation} onGroup={onGroup}
      />,
    );
    fireEvent.click(screen.getByLabelText('Device'));
    expect(onDevice).toHaveBeenCalled();
    fireEvent.click(screen.getByLabelText('Scene'));
    expect(onScene).toHaveBeenCalled();
    fireEvent.click(screen.getByLabelText('Automation'));
    expect(onAutomation).toHaveBeenCalled();
    fireEvent.click(screen.getByLabelText('Group'));
    expect(onGroup).toHaveBeenCalled();
  });

  it('leaves the group out when there is nothing to group', () => {
    render(
      <AddMenu
        visible canGroup={false} onClose={() => {}}
        onDevice={() => {}} onScene={() => {}} onAutomation={() => {}} onGroup={() => {}}
      />,
    );
    expect(screen.queryByLabelText('Group')).toBeNull();
    expect(screen.getByLabelText('Device')).toBeTruthy();
  });

  it('shows nothing when it is closed', () => {
    render(
      <AddMenu
        visible={false} onClose={() => {}}
        onDevice={() => {}} onScene={() => {}} onAutomation={() => {}} onGroup={() => {}}
      />,
    );
    expect(screen.queryByLabelText('Device')).toBeNull();
  });
});
