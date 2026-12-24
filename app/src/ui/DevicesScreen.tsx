import { useEffect, useState } from 'react';
import { Pressable, ScrollView, StyleSheet, Text, View } from './kit';
import { Platform } from 'react-native';
import { attrOf, canIdentifyDevice, canRemoveDevice, canUpdateFirmware, deviceStatus, isReachable, primarySwitch, sortedDevices, agoText, roomSummary, summaryText, type DeviceStatus } from '../model/devices';
import { groupByRoom, roomChoices, roomCount } from '../model/rooms';
import { gridItems } from '../model/grid';
import { groupPutRequest, groupsIn, hiddenByGroups, visibleGroups } from '../model/groups';
import { buttonsFor, gestureOfEvent } from '../model/buttons';
import { ButtonSetupScreen } from './ButtonSetupScreen';
import { useEntityActivity } from '../hooks/useEntityActivity';
import { useNow } from '../hooks/useNow';
import type { Commands } from '../hooks/useCommands';
import type { Entity } from '../protocol/messages';
import type { HomeState } from '../protocol/store';
import { DeviceSheet } from './DeviceSheet';
import { DeviceWidget } from './DeviceWidget';
import { EmptyArt } from './EmptyArt';
import { GroupSheet } from './GroupSheet';
import { GroupWidget } from './GroupWidget';
import { NewGroupSheet } from './NewGroupSheet';
import { Glyph } from './Glyph';
import { ScenesBar } from './ScenesBar';
import { radius, useTheme } from './theme';

export function DevicesScreen({
  home,
  commands,
  onFindDevices,
  showScenes = true,
  temperatureUnit = 'C',
  openButton = null,
  onOpenedButton,
  openNewGroup = false,
  onOpenedNewGroup,
}: {
  home: HomeState;
  commands: Commands;
  onFindDevices(): void;
  showScenes?: boolean;
  temperatureUnit?: 'C' | 'F';
  /** A remote whose setup screen should open as soon as this screen is in front. */
  openButton?: number | null;
  onOpenedButton?(): void;
  /** The «+» menu asked for a new group: open the sheet as soon as this screen is in front. */
  openNewGroup?: boolean;
  onOpenedNewGroup?(): void;
}) {
  const t = useTheme();
  // A remote being set up takes the whole screen: the person is pressing its keys and
  // watching the rows, with both hands on the remote, not on the list behind it.
  const [setupButton, setSetupButton] = useState<number | null>(null);
  // A remote that was just added elsewhere (the find-devices screen) opens here.
  useEffect(() => {
    if (openButton === null) return;
    setSetupButton(openButton);
    onOpenedButton?.();
  }, [openButton, onOpenedButton]);
  // The phone's presence is not something that belongs on the devices list —
  // it is an input, not a device the person adds or controls.  It has its own
  // card on the Hub screen (PresenceCard).
  const all = home.entities.filter((e) => e.device !== 'phone');
  // A device a group stands for is drawn inside that group's tile, not twice.
  const inGroups = hiddenByGroups(home.groups);
  // A remote that drives exactly one device lives in that device's sheet, not in the room.
  const shown = new Set(gridItems(all, home.buttons, inGroups).map((i) => i.id));
  const visible = all.filter((e) => shown.has(e.id));
  const allRooms = groupByRoom(sortedDevices(visible));
  // The rooms at the top as chips; null means all of them.
  const [activeRoom, setActiveRoom] = useState<string | null>(null);
  const rooms = activeRoom === null ? allRooms : allRooms.filter((r) => r.room === activeRoom);
  const roomNames = allRooms.map((r) => r.room).filter((r): r is string => r !== null);
  const [openId, setOpenId] = useState<number | null>(null);
  const [openGroup, setOpenGroup] = useState<number | null>(null);
  const [newGroup, setNewGroup] = useState(false);
  // Making a group starts in the «+» menu, with adding a device, a scene and an automation:
  // it is one of the things the person adds, not a footnote under the last room.
  useEffect(() => {
    if (!openNewGroup) return;
    setNewGroup(true);
    onOpenedNewGroup?.();
  }, [openNewGroup, onOpenedNewGroup]);
  const group = visibleGroups(home.groups).find((g) => g.id === openGroup) ?? null;
  // Switching a group is one request to the hub, not a command per device: the hub
  // decides which way a toggle goes and which members actually need telling.
  const applyGroup = (id: number) => {
    void commands.request('group.apply', { id, op: 'toggle' });
  };
  const now = useNow(1000);
  // The activity of every device, not only the shown ones: a remote tucked inside a
  // device's sheet still has to light up when it is pressed.
  const activity = useEntityActivity(all, home.savedAt);
  // Searched among every device, not only the ones with a tile: a member of a group has no
  // tile of its own, and its sheet is opened from inside the group.
  const open = all.find((e) => e.id === openId) ?? null;

  const setupEntity = all.find((e) => e.id === setupButton) ?? null;
  if (setupEntity !== null) {
    const row = home.buttons.find((b) => b.entity === setupEntity.id)
      ?? { entity: setupEntity.id, seen: [], bound_to: null, bound_group: null, bind_pending: false, gestures: [] };
    const code = activity.lastEvent.get(setupEntity.id);
    return (
      <ButtonSetupScreen
        entity={setupEntity}
        button={row}
        entities={all}
        scenes={home.scenes}
        groups={home.groups}
        pressedAt={activity.pressedAt.get(setupEntity.id) ?? null}
        lastGesture={code === undefined ? null : gestureOfEvent(code)}
        request={(op, args) => commands.request(op, args)}
        onClose={() => setSetupButton(null)}
      />
    );
  }

  return (
    <>
      <ScrollView contentContainerStyle={styles.list}>
        <Greeting home={home} />
        {home.status === 'ready' && showScenes ? <ScenesBar home={home} commands={commands} /> : null}

        {roomNames.length > 0 && (
          <RoomChips rooms={roomNames} active={activeRoom} onPick={setActiveRoom} />
        )}

        {rooms.map((room) => {
          const summary = roomSummary(room.devices);
          // (climate tiles removed: sensor widgets now carry the readings)
          return (
            <View key={room.room ?? ''} style={styles.room}>
              <View style={styles.sectionHead}>
                <Glyph name="home" size={14} color={t.muted} />
                <Text accessibilityLabel={`Room ${room.room ?? 'Unassigned'}`} style={[styles.sectionTitle, { color: t.muted }]} numberOfLines={1}>
                  {room.room ?? 'Unassigned'}
                </Text>
                <Text style={[styles.sectionCount, { color: t.muted }]}>{room.devices.length}</Text>
              </View>

              {summary && summary.total > 1 && (
                <View style={[styles.pill, { backgroundColor: t.card, borderColor: t.border }]}>
                  <Text style={[styles.pillText, { color: t.muted }]}>{summaryText(summary)}</Text>
                </View>
              )}

              {/* sensor widgets now carry the readings; climate tiles removed as duplicate */}

              {/* The groups and the devices share one wrapping row: a group stands where its
                  members would, so it is a tile the size of a plug, not a band of its own. */}
              <View style={styles.cards}>
                {groupsIn(room.room, home.groups).map((g) => (
                  <GroupWidget
                    key={`g${g.id}`}
                    group={g}
                    entities={all}
                    onToggle={() => applyGroup(g.id)}
                    onOpen={() => setOpenGroup(g.id)}
                    cardStyle={styles.cardHalf}
                  />
                ))}
                <DeviceList
                devices={room.devices}
                statusOf={(e) => deviceStatus(home, e)}
                reachableOf={(e) => isReachable(home, e)}
                onToggle={(e) => {
                  const sw = primarySwitch(e);
                  if (sw) commands.send(e.id, sw.id, sw.value !== true);
                }}
                onOpen={(e) => setOpenId(e.id)}
                onUnreachable={() => commands.notify(home.status === 'ready' ? 'Device unreachable' : 'Hub is not connected')}
                updatedOf={(e) => agoText(activity.updatedAt.get(e.id), now)}
                temperatureUnit={temperatureUnit}
                onBrightness={(e, percent) => {
                  const bright = e.attrs.find((a) => a.name === 'brightness');
                  if (!bright) return;
                  // 0 % would switch the lamp off in Zigbee; the lowest level is 1.
                  commands.send(e.id, bright.id, Math.max(1, Math.round((percent / 100) * 254)));
                }}
                />
              </View>
            </View>
          );
        })}

        {rooms.length === 0 && (
          <View style={styles.empty}>
            <EmptyArt />
            <Text style={[styles.emptyTitle, { color: t.text }]}>
              {emptyStateCopy(home).title}
            </Text>
            <Text style={[styles.emptyText, { color: t.muted }]}>
              {emptyStateCopy(home).text}
            </Text>
          </View>
        )}

      </ScrollView>

      {newGroup && (
        <NewGroupSheet
          entities={all}
          visible={newGroup}
          onClose={() => setNewGroup(false)}
          onSave={(name, members) => {
            void (async () => {
              const ok = (await commands.request('group.put', groupPutRequest({ name, members }))) !== null;
              if (ok) {
                setNewGroup(false);
                commands.notify(`Group ${name} saved`);
              }
            })();
          }}
        />
      )}

      {group && (
        <GroupSheet
          group={group}
          entities={all}
          visible={openGroup !== null}
          onClose={() => setOpenGroup(null)}
          onToggleMember={(e, on) => {
            const sw = primarySwitch(e);
            if (sw) commands.send(e.id, sw.id, on);
          }}
          onRename={(name) => {
            void (async () => {
              // The id goes along, so the hub changes this group instead of making another.
              const args = groupPutRequest({ id: group.id, name, room: group.room, members: group.members });
              const ok = (await commands.request('group.put', args)) !== null;
              if (ok) commands.notify('Group renamed');
            })();
          }}
          onDelete={() => {
            void (async () => {
              // A refusal is the hub's to explain (a remote may switch this group); the
              // sheet stays open and the group stays on screen when it says no.
              const ok = (await commands.request('group.del', { id: group.id })) !== null;
              if (ok) {
                setOpenGroup(null);
                commands.notify('Group deleted');
              }
            })();
          }}
          onOpenMember={(e) => {
            // One sheet at a time: the group's closes and the device's opens in its place.
            setOpenGroup(null);
            setOpenId(e.id);
          }}
          onSetPurpose={async (slug) => {
            // What the group is lives in the hub beside its name, so every phone draws the
            // same picture. The whole group goes back, the way a rename does.
            const args = groupPutRequest({
              id: group.id, name: group.name, room: group.room, members: group.members, icon: slug,
            });
            return (await commands.request('group.put', args)) !== null;
          }}
          notify={commands.notify}
        />
      )}

      {open && (
        <DeviceSheet
          entity={open}
          status={deviceStatus(home, open)}
          reachable={isReachable(home, open)}
          visible={openId !== null}
          isPending={(attr) => commands.isPending(open.id, attr)}
          onSet={(attr, value) => commands.send(open.id, attr, value)}
          onClose={() => setOpenId(null)}
          onRename={async (name) => {
            const ok =
              (await commands.request(name === null ? 'name.clear' : 'name.set', name === null ? { entity: open.id } : { entity: open.id, name })) !== null;
            if (ok) commands.notify(name === null ? 'Name removed' : 'Device renamed');
            return ok;
          }}
          onSetRoom={async (room) => {
            // The room lives in the hub, next to the name: a device can be moved
            // without being renamed, and two devices share a room freely.
            const ok =
              (await commands.request(room === null ? 'room.clear' : 'room.set', room === null ? { entity: open.id } : { entity: open.id, room })) !== null;
            return ok;
          }}
          roomOptions={roomChoices(home.entities)}
          onSetPurpose={async (slug) => {
            // What the device is *for* lives in the hub next to its name and room,
            // so every phone sees the same picture.
            const ok =
              (await commands.request(slug === null ? 'icon.clear' : 'icon.set', slug === null ? { entity: open.id } : { entity: open.id, icon: slug })) !== null;
            return ok;
          }}
          {...(canIdentifyDevice(home, open)
            ? {
                onIdentify: async () => (await commands.request('identify', { entity: open.id })) !== null,
              }
            : {})}
          {...(canRemoveDevice(home, open)
            ? {
                onRemove: () => {
                  const id = open.id;
                  void (async () => {
                    const ok = (await commands.request('unpair', { entity: id })) !== null;
                    if (ok) commands.notify('Device removed');
                  })();
                },
              }
            : {})}
          notify={commands.notify}
          controllers={buttonsFor(open.id, home.buttons)
            .map((b) => ({ entity: home.entities.find((e) => e.id === b.entity), button: b }))
            .filter((c): c is { entity: Entity; button: typeof c.button } => c.entity !== undefined)}
          onOpenButton={(e: Entity) => setSetupButton(e.id)}
          updatedText={agoText(activity.updatedAt.get(open.id), now)}
          pressedText={agoText(activity.pressedAt.get(open.id), now)}
          {...(canUpdateFirmware(open)
            ? {
                // Only a Zigbee device can be given new firmware.
                onStartUpdate: async (url: string, sha256: string) =>
                  (await commands.request('device.ota', { entity: open.id, url, sha256 })) !== null,
              }
            : {})}
          ota={home.deviceOta[open.id]}
        />
      )}
    </>
  );
}

/** The rooms at the top, as chips: *All* and every room that has a device. */
export function RoomChips({
  rooms,
  active,
  onPick,
}: {
  rooms: string[];
  active: string | null;
  onPick(room: string | null): void;
}) {
  const t = useTheme();
  const chip = (label: string, room: string | null, key: string) => {
    const on = active === room;
    return (
      <Pressable
        key={key}
        accessibilityRole="button"
        accessibilityLabel={room === null ? 'All rooms' : room}
        accessibilityState={{ selected: on }}
        onPress={() => onPick(room)}
        style={[
          styles.roomChip,
          { backgroundColor: on ? t.primary : t.card, borderColor: on ? t.primary : t.border },
        ]}
      >
        <Text style={{ color: on ? t.onPrimary : t.muted, fontSize: 12.5, fontWeight: '600' }}>{label}</Text>
      </Pressable>
    );
  };
  return (
    <View style={styles.roomChips} accessibilityLabel="Rooms">
      <ScrollView horizontal showsHorizontalScrollIndicator={false} contentContainerStyle={styles.roomChipsInner}>
        {chip('All', null, '__all')}
        {rooms.map((r) => chip(r, r, r))}
      </ScrollView>
    </View>
  );
}

/** The room's devices, one card each. */
/** The room's device tiles. It returns the tiles themselves, not a row to hold them: the
 *  caller wraps them together with the room's groups, so a group shares a row with a plug. */
function DeviceList({
  devices,
  statusOf,
  reachableOf,
  onToggle,
  onOpen,
  onUnreachable,
  updatedOf,
  temperatureUnit,
  onBrightness,
}: {
  devices: Entity[];
  statusOf(e: Entity): DeviceStatus;
  reachableOf(e: Entity): boolean;
  onToggle(e: Entity): void;
  onOpen(e: Entity): void;
  onUnreachable(): void;
  updatedOf(e: Entity): string | null;
  temperatureUnit: 'C' | 'F';
  onBrightness?(e: Entity, percent: number): void;
}) {
  // How many of each kind the room holds — a lone sensor of its kind needs no
  // name, the room already says which one it is.
  const typeCount = new Map<Entity['device'], number>();
  for (const e of devices) typeCount.set(e.device, (typeCount.get(e.device) ?? 0) + 1);
  return (
    <>
      {devices.map((entity) => {
        const wide = isWideCard(entity);
        const lone = primarySwitch(entity) === undefined && (typeCount.get(entity.device) ?? 0) === 1;
        return (
          <DeviceWidget
            key={entity.id}
            entity={entity}
            status={statusOf(entity)}
            reachable={reachableOf(entity)}
            onToggle={() => onToggle(entity)}
            onOpen={() => onOpen(entity)}
            onUnreachable={onUnreachable}
            updatedText={updatedOf(entity)}
            temperatureUnit={temperatureUnit}
            cardStyle={wide ? styles.cardFull : styles.cardHalf}
            hideName={lone}
            {...(onBrightness ? { onBrightness: (v: number) => onBrightness(entity, v) } : {})}
          />
        );
      })}
    </>
  );
}

/** A card that needs the whole row: a lamp with a dimmer across it, a
 *  thermostat with its ring. Everything else — a plug, a sensor, a lock — is
 *  happy at half the width, two to a row. */
function isWideCard(e: Entity): boolean {
  if (e.device === 'climate') return true;
  const bright = attrOf(e, 'brightness');
  return bright !== undefined && primarySwitch(e) !== undefined;
}

/** Who and where: the hub's name, the time of day, and how much home there is. */
function Greeting({ home }: { home: HomeState }) {
  const t = useTheme();
  const name = home.hub?.name ?? 'Home';
  // Keep the counts honest: the phone presence is not a device.
  const visible = home.entities.filter((e) => e.device !== 'phone');
  const rooms = roomCount(visible);
  const count = visible.length;
  // "1 room · 1 device" says nothing the screen does not already show.
  const worthCounting = rooms > 1 || count > 1;
  return (
    <View style={styles.greeting}>
      <Text style={[styles.greetLabel, { color: t.muted }]}>{greeting(home)}</Text>
      <Text style={[styles.greetTitle, { color: t.text }]}>{name}</Text>
      <View style={styles.pills}>
        {home.hub?.sun?.set && (
          <View style={[styles.pill, { backgroundColor: t.card }]}>
            <Glyph name="light" size={12} color={t.accent} />
            <Text style={[styles.pillText, { color: t.muted }]}>sunset {home.hub.sun.set}</Text>
          </View>
        )}
        {worthCounting && (
          <View style={[styles.pill, { backgroundColor: t.card }]}>
            <Glyph name="home" size={12} color={t.muted} />
            <Text style={[styles.pillText, { color: t.muted }]}>
              {rooms > 0 && `${rooms} ${rooms === 1 ? 'room' : 'rooms'} · `}
              {count} {count === 1 ? 'device' : 'devices'}
            </Text>
          </View>
        )}
      </View>
    </View>
  );
}

function emptyStateCopy(home: HomeState): { title: string; text: string } {
  if (home.status !== 'ready') {
    return { title: 'Waiting for the hub…', text: 'The devices show up as soon as the hub answers.' };
  }
  if (home.chips.some((c) => c.status === 'silent')) {
    return {
      title: 'Radio chips not responding',
      text: 'The hub lost contact with its radio chips. Check Hub & health in Settings.',
    };
  }
  if (home.chips.length === 0 || home.chips.some((c) => c.status !== 'ready')) {
    return {
      title: 'Waiting for radio chips…',
      text: 'The devices show up as soon as the radio chips finish starting.',
    };
  }
  return { title: 'No devices yet', text: 'Tap below to add your first one.' };
}

function greeting(home: HomeState): string {
  if (home.status !== 'ready') return 'Reconnecting…';
  const now = home.hub?.synced === true ? home.hub.time : null;
  if (now === null || typeof now !== 'number' || now <= 0) return 'Connected';
  const h = new Date(now * 1000).getHours();
  if (h < 5) return 'Good night';
  if (h < 12) return 'Good morning';
  if (h < 18) return 'Good afternoon';
  return 'Good evening';
}

const styles = StyleSheet.create({
  cards: { flexDirection: 'row', flexWrap: 'wrap', gap: 10, marginTop: 10 },
  cardFull: { flexBasis: '100%' },
  cardHalf: { flexBasis: '48%', flexGrow: 1 },
  roomChips: { marginBottom: 4 },
  roomChipsInner: { gap: 8, paddingRight: 8 },
  roomChip: { paddingHorizontal: 13, paddingVertical: 8, borderRadius: 999, borderWidth: 1 },
  list: { padding: 16, paddingBottom: Platform.OS === 'ios' ? 110 : 98, flexGrow: 1 },
  greeting: { marginBottom: 18 },
  greetLabel: { fontSize: 13, fontWeight: '500' },
  greetTitle: { fontSize: 30, fontWeight: '700', letterSpacing: -0.02, marginTop: 2 },
  pills: { flexDirection: 'row', gap: 8, marginTop: 10 },
  pill: { flexDirection: 'row', alignItems: 'center', gap: 6, paddingHorizontal: 10, paddingVertical: 6, borderRadius: radius.pill, borderWidth: StyleSheet.hairlineWidth, alignSelf: 'flex-start' },
  pillText: { fontSize: 12, fontWeight: '500' },
  room: { marginBottom: 22 },
  sectionHead: { flexDirection: 'row', alignItems: 'center', gap: 6, marginBottom: 8, paddingHorizontal: 2 },
  sectionTitle: { fontSize: 12, fontWeight: '700', letterSpacing: 0.8, textTransform: 'uppercase', flexShrink: 1 },
  sectionCount: { fontSize: 12, fontWeight: '500' },
  climate: { borderWidth: 1, padding: 16, marginTop: 10 },
  climateHead: { flexDirection: 'row', alignItems: 'center', gap: 8, marginBottom: 14 },
  climateTitle: { fontSize: 11, fontWeight: '700', letterSpacing: 1, textTransform: 'uppercase' },
  tiles: { flexDirection: 'row', gap: 8 },
  tile: { flex: 1, borderRadius: 14, borderWidth: StyleSheet.hairlineWidth, paddingHorizontal: 10, paddingVertical: 11 },
  tileValue: { fontSize: 20, fontWeight: '700', letterSpacing: -0.5 },
  tileLabel: { fontSize: 10, fontWeight: '500', marginTop: 4 },

  empty: { flex: 1, alignItems: 'center', justifyContent: 'center', paddingTop: 40, gap: 6 },
  emptyTitle: { fontSize: 18, fontWeight: '600', marginTop: 10 },
  emptyText: { fontSize: 14, textAlign: 'center' },
});
