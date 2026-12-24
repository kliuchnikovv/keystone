// "Find devices": what is around the phone, and what the hub is opening right now.
//
// Two halves, because two different radios are involved. Bluetooth says what is near
// the phone — only a device that advertises over Bluetooth can be placed, so a Zigbee
// device without Bluetooth never shows up here. The hub's own network says what can
// join the home.
import { useEffect, useRef, useState } from 'react';
import { ActivityIndicator, Platform, Pressable, ScrollView, StyleSheet, Text, View } from './kit';
import type { Commands } from '../hooks/useCommands';
import { useBleScan } from '../hooks/useBleScan';
import { useJoinWindow } from '../hooks/useJoinWindow';
import type { BleDevice, MatterDevice } from '../model/bleDevices';
import { matterDevices } from '../model/bleDevices';
import { deviceTitle } from '../model/devices';
import { matterBusy, matterWords, type MatterIdentity } from '../model/matter';
import { proximityLabel, tooFar } from '../model/proximity';
import type { Entity, MatterEvent } from '../protocol/messages';
import type { HomeState } from '../protocol/store';
import { Button, Input, Note } from './controls';
import { Glyph } from './Glyph';
import { ScanQrScreen } from './ScanQrScreen';
import { ScreenHeader } from './ScreenHeader';
import { radius, useTheme } from './theme';

const clock = (s: number) => `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;

/** "5 s ago", "2 min ago" — how long ago a device joined. */
function ago(ms: number, now: number): string {
  const s = Math.max(0, Math.round((now - ms) / 1000));
  if (s < 60) return `${s} s ago`;
  return `${Math.floor(s / 60)} min ago`;
}

export function FindDevicesScreen({
  home,
  commands,
  onClose,
  onSetUpButton,
}: {
  home: HomeState;
  commands: Commands;
  onClose(): void;
  /** A remote that just joined: take the person straight to its setup screen. */
  onSetUpButton?(entity: number): void;
}) {
  const t = useTheme();
  const scan = useBleScan(true);
  const join = useJoinWindow(true, home, commands);
  const attempt = home.matter;
  // One Matter device at a time: the hub commissions them one by one.
  const busy = attempt !== null && matterBusy(attempt);
  // The hub told us it cannot do it (its Matter chip has no commissioner) — do not offer it.
  const [refused, setRefused] = useState(false);
  // After a device joins or a Matter commission completes: show naming/room settings.
  const [postJoin, setPostJoin] = useState<{ entityId: number } | null>(null);
  const commandsRef = useRef(commands);
  commandsRef.current = commands;
  // The attempt state is read inside a cleanup that does not re-run — capture
  // the latest value in a ref so "is it still running when we leave?" is
  // answered against now, not against mount time.
  const attemptRef = useRef(attempt);
  attemptRef.current = attempt;
  useEffect(() => {
    // The last attempt is worth asking about: after a restart of the app the hub still
    // knows that its Matter chip cannot commission anything.
    let alive = true;
    void commandsRef.current.request('matter.status').then((res) => {
      if (alive && res !== null && res.code === 'unsupported') setRefused(true);
    });
    return () => {
      alive = false;
      // Leaving "Find devices" with an attempt still in flight means the
      // user changed their mind: tell the hub, so the Matter co-processor
      // can stop whatever it is doing and swap back to the server image —
      // Apple Home then regains the bridge within ~8 s instead of after
      // the 3-minute commissioning window the hub would otherwise wait.
      const a = attemptRef.current;
      if (a !== null && matterBusy(a)) {
        void commandsRef.current.request('matter.commission.cancel');
      }
    };
  }, []);

  // Enter post-join settings when Matter commissioning completes.
  const prevAttemptState = useRef<string | undefined>(undefined);
  useEffect(() => {
    if (attempt?.state === 'done' && prevAttemptState.current !== 'done' && attempt.entity != null) {
      setPostJoin({ entityId: attempt.entity });
    }
    prevAttemptState.current = attempt?.state;
  }, [attempt?.state, attempt?.entity]);

  const hubCannot = refused || (attempt !== null && attempt.code === 'unsupported');
  // The code printed on the device, and the camera that reads it.
  const [scanning, setScanning] = useState(false);
  const [scanned, setScanned] = useState<MatterIdentity | null>(null);
  const [lastMatter, setLastMatter] = useState<MatterIdentity | null>(null);

  const addMatter = async (matter: MatterIdentity) => {
    setLastMatter(matter);
    const ok = await commands.request('matter.commission', {
      kind: matter.kind,
      payload: matter.payloadHex,
    });
    if (ok) commands.notify('The hub is adding the device');
  };

  if (scanning) {
    return (
      <ScanQrScreen
        onScanned={(matter) => {
          setScanned(matter);
          setScanning(false);
        }}
        onClose={() => setScanning(false)}
      />
    );
  }

  if (postJoin) {
    return (
      <PostJoinSettings
        entityId={postJoin.entityId}
        home={home}
        commands={commands}
        onClose={onClose}
        {...(onSetUpButton ? { onSetUpButton } : {})}
      />
    );
  }

  return (
    <View style={[styles.screen, { backgroundColor: t.bg }]}>
      <ScreenHeader
        title="Find devices"
        left={
          <Pressable accessibilityRole="button" accessibilityLabel="Back" onPress={onClose} style={styles.back} hitSlop={8}>
            <Glyph name="back" size={22} color={t.accent} />
          </Pressable>
        }
        right={
          <Pressable accessibilityRole="button" accessibilityLabel="Look again" onPress={scan.rescan} style={styles.back} hitSlop={8}>
            <Glyph name="signal" size={20} color={t.accent} />
          </Pressable>
        }
      />

      <ScrollView contentContainerStyle={styles.page} showsVerticalScrollIndicator={false}>
        {attempt ? <AttemptNote attempt={attempt} /> : null}
        {attempt?.state === 'failed' && lastMatter ? (
          <Button kind="secondary" size="compact" label="Try again" onPress={() => void addMatter(lastMatter)} disabled={busy} />
        ) : null}

        <FinderPanel join={join} />

        <Text style={[styles.section, { color: t.muted }]}>FOUND</Text>
        <NearbySection
          scan={scan}
          onAdd={addMatter}
          busy={busy}
          hubCannot={hubCannot}
          scanned={scanned}
        />

        <JoinedSection join={join} commands={commands} onPostJoin={(id) => setPostJoin({ entityId: id })} />

        <Button kind="secondary" label="Scan a QR code" onPress={() => setScanning(true)} />
      </ScrollView>
    </View>
  );
}

/** The dark panel at the top: the app is looking, and for how long. */
function FinderPanel({ join }: { join: ReturnType<typeof useJoinWindow> }) {
  const t = useTheme();
  const looking = join.open && !join.expired;
  return (
    <View style={styles.finder} accessibilityLabel="Looking for new devices">
      <View style={styles.finderHead}>
        <Glyph name={looking ? 'signal' : 'chip'} size={20} color={t.accent} />
        <Text style={styles.finderTitle}>Looking for new devices…</Text>
      </View>
      <Text style={styles.finderText}>
        {looking
          ? `Put the device in pairing mode and keep it close. ${clock(join.left)} left`
          : 'Put the device in pairing mode and keep it close.'}
      </Text>
    </View>
  );
}

/** The devices that joined while the hub was looking. */
function JoinedSection({ join, commands, onPostJoin }: { join: ReturnType<typeof useJoinWindow>; commands: Commands; onPostJoin(id: number): void }) {
  if (join.joined.length === 0) return null;
  return (
    <View style={styles.gap}>
      {join.joined.map((entity) => (
        <JoinedRow
          key={entity.id}
          entity={entity}
          joinedAt={join.joinedAt.get(entity.id) ?? join.now}
          now={join.now}
          commands={commands}
          onPostJoin={onPostJoin}
        />
      ))}
    </View>
  );
}

/** What the hub says about the attempt to add a Matter device. */
function AttemptNote({ attempt }: { attempt: MatterEvent }) {
  const t = useTheme();
  const text = matterWords(attempt);
  if (!text) return null;
  const failed = attempt.state === 'failed';
  const working = matterBusy(attempt);
  return (
    <View style={[styles.attempt, { borderColor: failed ? t.warn : t.border, backgroundColor: t.card }]}>
      {working ? (
        <ActivityIndicator size="small" color={t.accent} />
      ) : (
        <Glyph name={failed ? 'signal' : 'check'} size={15} color={failed ? t.warn : t.good} />
      )}
      <Text style={{ color: failed ? t.warn : t.text, fontSize: 12.5, lineHeight: 18, flex: 1 }}>{text}</Text>
      {attempt.code === 'unsupported' ? (
        <Text style={{ color: t.muted, fontSize: 12, flexBasis: '100%', marginTop: 4 }}>
          To put the device in Apple Home, open Home → Add Accessory and scan the QR code on the device.
        </Text>
      ) : null}
    </View>
  );
}

/** What the phone hears around it — and the code printed on the device. */
function NearbySection({
  scan,
  onAdd,
  busy,
  hubCannot,
  scanned,
}: {
  scan: ReturnType<typeof useBleScan>;
  onAdd(matter: MatterIdentity): Promise<void>;
  busy: boolean;
  hubCannot: boolean;
  scanned: MatterIdentity | null;
}) {
  return (
    <View style={styles.gap}>
      {scanned ? (
        <ScannedRow matter={scanned} busy={busy} hubCannot={hubCannot} onAdd={() => void onAdd(scanned)} />
      ) : null}
      <NearbyList scan={scan} onAdd={onAdd} busy={busy} hubCannot={hubCannot} />
    </View>
  );
}

/**
 * A device the person read off its own QR code. It is right in front of them, so
 * there is no signal to judge — the code says what the device is.
 */
function ScannedRow({
  matter,
  busy,
  hubCannot,
  onAdd,
}: {
  matter: MatterIdentity;
  busy: boolean;
  hubCannot: boolean;
  onAdd(): void;
}) {
  const t = useTheme();
  return (
    <View style={[styles.row, { borderColor: t.border, backgroundColor: t.card }]}>
      <View style={styles.rowHead}>
        <Glyph name="chip" size={16} color={t.accent} />
        <View style={styles.rowText}>
          <Text style={{ color: t.text, fontSize: 15, fontWeight: '600' }} numberOfLines={1}>
            Device
          </Text>
          <Text style={{ color: t.muted, fontSize: 12 }} numberOfLines={1}>
            From the QR code{matter.discriminator !== null ? ` · disc ${matter.discriminator}` : ''}
          </Text>
        </View>
      </View>
      {hubCannot ? (
        <Text style={{ color: t.warn, fontSize: 12.5, marginTop: 6 }}>
          This hub&apos;s Matter chip cannot add devices yet. To put the device in Apple Home, open Home → Add
          Accessory and scan the QR code on the device.
        </Text>
      ) : (
        <View style={styles.actions}>
          <Button size="mini" label={busy ? 'Adding…' : 'Add to the hub'} disabled={busy} onPress={onAdd} />
          <Text style={{ color: t.muted, fontSize: 12, flexBasis: '100%' }}>
            The hub adds the device — it has to reach it over the network.
          </Text>
        </View>
      )}
    </View>
  );
}

/** The devices the radio hears, as far as the hub could do something with them. */
function NearbyList({
  scan,
  onAdd,
  busy,
  hubCannot,
}: {
  scan: ReturnType<typeof useBleScan>;
  onAdd(matter: MatterIdentity): Promise<void>;
  busy: boolean;
  hubCannot: boolean;
}) {
  const t = useTheme();
  if (!scan.available) {
    return (
      <Note
        tone="quiet"
        title="No radio here."
        text="Finding nearby devices needs the app on a phone. In the browser, and in Expo Go, there is nothing to listen with."
      />
    );
  }
  if (scan.status.state === 'unauthorized') {
    return (
      <Note
        tone="quiet"
        title="The radio is not allowed."
        text="Keystone needs permission to see what is around you. Turn it on in the settings of the phone."
      />
    );
  }
  if (scan.status.state === 'poweredOff') {
    return <Note tone="quiet" title="The radio is off." text="Turn it on to see the devices around you." />;
  }
  if (scan.status.state === 'unsupported') {
    return <Note tone="quiet" title="No radio here." text="This device cannot look for nearby devices." />;
  }
  if (scan.status.state !== 'ready') {
    return <Note tone="quiet" text="Getting the radio ready…" />;
  }
  // Only the devices that speak Matter: the hub cannot add the others, so there is
  // nothing the person could do with them.
  const devices = matterDevices(scan.devices);
  if (devices.length === 0) {
    return (
      <Note
        tone="quiet"
        title="Nothing nearby yet."
        text="Wake the device up (press its button) and it will show up here."
      />
    );
  }
  return (
    <View style={styles.gap}>
      <Text style={{ color: t.muted, fontSize: 12.5, lineHeight: 18 }}>
        The hub adds the device — it has to reach it over the network.
      </Text>
      {devices.map((device) => (
        <NearbyRow
          key={device.id}
          device={device}
          busy={busy}
          hubCannot={hubCannot}
          onAdd={() => void onAdd(device.matter)}
        />
      ))}
    </View>
  );
}

/** One device around the phone: what it is, how close, and what can be done with it. */
function NearbyRow({
  device,
  busy,
  hubCannot,
  onAdd,
}: {
  device: MatterDevice;
  busy: boolean;
  hubCannot: boolean;
  onAdd(): void;
}) {
  const t = useTheme();
  const matter = device.matter;
  const far = tooFar(device.proximity);
  const title = device.name ?? 'Device';
  const subtitle = `Device${matter.discriminator !== null ? ` · disc ${matter.discriminator}` : ''}`;

  return (
    <View style={[styles.row, { borderColor: t.border, backgroundColor: t.card }]}>
      <View style={styles.rowHead}>
        <Glyph name="chip" size={16} color={t.accent} />
        <View style={styles.rowText}>
          <Text style={{ color: t.text, fontSize: 15, fontWeight: '600' }} numberOfLines={1}>
            {title}
          </Text>
          <Text style={{ color: t.muted, fontSize: 12 }} numberOfLines={1}>
            {subtitle}
          </Text>
        </View>
        <Text style={[styles.band, { color: bandColor(t, device.proximity) }]}>{proximityLabel(device.proximity)}</Text>
      </View>
      {far ? (
        <Text style={{ color: t.warn, fontSize: 12.5, marginTop: 6 }}>
          Too far from the device — move closer and try again.
        </Text>
      ) : hubCannot ? (
        <Text style={{ color: t.warn, fontSize: 12.5, marginTop: 6 }}>
          This hub&apos;s Matter chip cannot add devices yet. To put the device in Apple Home, open Home → Add
          Accessory and scan the QR code on the device.
        </Text>
      ) : (
        <View style={styles.actions}>
          <Button size="mini" label={busy ? 'Adding…' : 'Add to the hub'} disabled={busy} onPress={onAdd} />
          {matter.source === 'service' ? (
            <Text style={{ color: t.muted, fontSize: 12, flexBasis: '100%' }}>
              Only the discriminator was read from the air — if the hub cannot add it, use the QR code on the device.
            </Text>
          ) : null}
          <Text style={{ color: t.muted, fontSize: 12, flexBasis: '100%' }}>
            To put the device in Apple Home, open Home → Add Accessory and scan the QR code on the device.
          </Text>
        </View>
      )}
    </View>
  );
}

function bandColor(t: ReturnType<typeof useTheme>, proximity: BleDevice['proximity']): string {
  switch (proximity) {
    case 'veryClose':
    case 'close':
      return t.good;
    case 'near':
      return t.muted;
    case 'far':
      return t.warn;
    case 'unknown':
      return t.muted;
  }
}

/** What the hub is opening: the Zigbee network, and the devices that join it. */
function HubSection({
  join,
  commands,
  onPostJoin,
}: {
  join: ReturnType<typeof useJoinWindow>;
  commands: Commands;
  onPostJoin(id: number): void;
}) {
  const t = useTheme();
  if (join.failed) {
    return (
      <View style={styles.gap}>
        <Note
          tone="quiet"
          title="The hub did not open the network."
          text="Check that the hub is awake and connected, then try again."
        />
        <Button kind="secondary" size="compact" label="Try again" onPress={join.reopen} />
      </View>
    );
  }
  if (join.opening) {
    return <Text style={{ color: t.muted, fontSize: 13.5 }}>Looking for devices for 2 minutes…</Text>;
  }
  if (!join.open) {
    return (
      <View style={styles.gap}>
        <Text style={{ color: t.muted, fontSize: 13.5, lineHeight: 19 }}>
          The hub is not looking for devices yet. Open it when you want to add one.
        </Text>
        <Button kind="secondary" size="compact" label="Start looking" onPress={join.reopen} />
      </View>
    );
  }
  if (join.expired) {
    return (
      <View style={styles.gap}>
        <Note
          tone={join.joined.length > 0 ? 'good' : 'quiet'}
          text={
            join.joined.length > 0
              ? `${join.joined.length} ${join.joined.length === 1 ? 'device' : 'devices'} added.`
              : 'The window is over. No devices joined.'
          }
        />
        <Button kind="secondary" size="compact" label="Look again" onPress={join.reopen} />
      </View>
    );
  }
  return (
    <View style={styles.gap}>
      <View style={styles.clockRow}>
        <Glyph name="plus" size={14} color={t.accent} />
        <Text style={{ color: t.text, fontSize: 15, fontWeight: '600' }}>{clock(join.left)}</Text>
        <Text style={{ color: t.muted, fontSize: 13, flex: 1 }}>
          Put the device in pairing mode and keep it close.
        </Text>
      </View>
      {join.joined.map((entity) => (
        <JoinedRow
          key={entity.id}
          entity={entity}
          joinedAt={join.joinedAt.get(entity.id) ?? join.now}
          now={join.now}
          commands={commands}
          onPostJoin={onPostJoin}
        />
      ))}
    </View>
  );
}

/** A device that just joined: does it blink? And what is it called? */
function JoinedRow({
  entity,
  joinedAt,
  now,
  commands,
  onPostJoin,
}: {
  entity: Entity;
  joinedAt: number;
  now: number;
  commands: Commands;
  onPostJoin(id: number): void;
}) {
  const t = useTheme();
  const [name, setName] = useState('');
  const [saving, setSaving] = useState(false);
  const title = deviceTitle(entity);
  // Zigbee (chip 1) and Matter bridge (chip 3) both support Identify.
  const blinkable = entity.chip === 1 || entity.chip === 3;

  const save = async () => {
    setSaving(true);
    const ok = await commands.request('name.set', { entity: entity.id, name: name.trim() });
    setSaving(false);
    if (ok) {
      commands.notify('Named');
      onPostJoin(entity.id);
    }
  };

  return (
    <View style={[styles.row, { borderColor: t.border, backgroundColor: t.card }]}>
      <View style={styles.rowHead}>
        <Glyph name="check" size={16} color={t.good} />
        <View style={styles.rowText}>
          <Text style={{ color: t.text, fontSize: 15, fontWeight: '600' }} numberOfLines={1}>
            {title}
          </Text>
          <Text style={{ color: t.muted, fontSize: 12 }}>joined {ago(joinedAt, now)}</Text>
        </View>
      </View>
      <Text style={{ color: t.muted, fontSize: 12.5, marginTop: 6 }}>
        {blinkable ? 'Does it blink? Then it is the one you found.' : 'A new device on the hub.'}
      </Text>
      <View style={styles.actions}>
        {blinkable ? (
          <Button
            kind="secondary"
            size="mini"
            label="Blink"
            onPress={() => void commands.request('identify', { entity: entity.id })}
          />
        ) : null}
        <Input
          label={`Name for ${title}`}
          value={name}
          onChangeText={setName}
          placeholder="Name it"
          style={styles.nameInput}
        />
        <Button size="mini" label="Save" disabled={saving || name.trim() === ''} onPress={() => void save()} />
      </View>
    </View>
  );
}

/** After a device joins: set a name and room before closing. */
function PostJoinSettings({
  entityId,
  home,
  commands,
  onClose,
  onSetUpButton,
}: {
  entityId: number;
  home: HomeState;
  commands: Commands;
  onClose(): void;
  /** A remote that just joined: take the person straight to its setup screen. */
  onSetUpButton?(entity: number): void;
}) {
  const t = useTheme();
  const entity = home.entities.find((e) => e.id === entityId);
  const title = entity ? deviceTitle(entity) : 'New device';
  // Rooms derived from entities that have a room set.
  const rooms = Array.from(new Set(home.entities.map((e) => e.room).filter((r): r is string => !!r)));
  const [name, setName] = useState(entity?.name ?? '');
  const [room, setRoom] = useState(entity?.room ?? '');
  const [saving, setSaving] = useState(false);

  const done = async () => {
    setSaving(true);
    const trimmed = name.trim();
    if (trimmed && trimmed !== entity?.name) {
      await commands.request('name.set', { entity: entityId, name: trimmed });
    }
    if (room && room !== entity?.room) {
      await commands.request('room.set', { entity: entityId, room });
    }
    setSaving(false);
    onClose();
  };

  return (
    <View style={[styles.screen, { backgroundColor: t.bg }]}>
      <ScreenHeader
        title="Device added"
        left={
          <Pressable accessibilityRole="button" accessibilityLabel="Skip" onPress={onClose} style={styles.back} hitSlop={8}>
            <Glyph name="back" size={22} color={t.accent} />
          </Pressable>
        }
      />
      <ScrollView contentContainerStyle={styles.page} showsVerticalScrollIndicator={false}>
        <View style={[styles.attempt, { borderColor: t.good, backgroundColor: t.card }]}>
          <Glyph name="check" size={15} color={t.good} />
          <Text style={{ color: t.text, fontSize: 13, flex: 1 }}>{title} is in the hub.</Text>
        </View>

        <Text style={[styles.section, { color: t.muted }]}>NAME</Text>
        <View style={[styles.row, { borderColor: t.border, backgroundColor: t.card }]}>
          <Input
            label="Name"
            value={name}
            onChangeText={setName}
            placeholder="Give it a name"
            style={{ fontSize: 14, paddingVertical: 6 }}
          />
        </View>

        {rooms.length > 0 ? (
          <>
            <Text style={[styles.section, { color: t.muted }]}>ROOM</Text>
            <View style={[styles.row, { borderColor: t.border, backgroundColor: t.card, flexDirection: 'row', flexWrap: 'wrap', gap: 8 }]}>
              {rooms.map((r) => (
                <Pressable
                  key={r}
                  onPress={() => setRoom(r === room ? '' : r)}
                  style={{
                    paddingHorizontal: 12,
                    paddingVertical: 6,
                    borderRadius: 999,
                    borderWidth: 1,
                    borderColor: r === room ? t.accent : t.border,
                    backgroundColor: r === room ? t.accent + '22' : 'transparent',
                  }}
                >
                  <Text style={{ color: r === room ? t.accent : t.text, fontSize: 13, fontWeight: r === room ? '600' : '400' }}>{r}</Text>
                </Pressable>
              ))}
            </View>
          </>
        ) : null}

        {entity?.device === 'button' ? (
          <>
            <Text style={[styles.section, { color: t.muted }]}>WHAT ITS KEYS DO</Text>
            <View style={[styles.row, { borderColor: t.border, backgroundColor: t.card }]}>
              <Text style={{ color: t.muted, fontSize: 12, lineHeight: 17 }}>
                A remote arrives doing nothing. Open it, press each key, and say what that key
                should do.
              </Text>
              <View style={{ marginTop: 8 }}>
                <Button
                  kind="secondary"
                  label="Set this button up"
                  onPress={() => void (async () => {
                    await done();
                    onSetUpButton?.(entityId);
                  })()}
                />
              </View>
            </View>
          </>
        ) : null}

        <View style={{ flexDirection: 'row', gap: 10, marginTop: 8 }}>
          <View style={{ flex: 1 }}><Button kind="secondary" label="Skip" onPress={onClose} /></View>
          <View style={{ flex: 1 }}><Button label={saving ? 'Saving…' : 'Done'} disabled={saving} onPress={() => void done()} /></View>
        </View>
      </ScrollView>
    </View>
  );
}

const styles = StyleSheet.create({
  finder: { backgroundColor: '#201a12', borderRadius: 18, padding: 18, gap: 8, marginBottom: 4 },
  finderHead: { flexDirection: 'row', alignItems: 'center', gap: 9 },
  finderTitle: { color: '#f4efe4', fontSize: 14, fontWeight: '600' },
  finderText: { color: '#bdb49f', fontSize: 11.5, lineHeight: 16 },
  screen: { flex: 1 },
  page: { padding: 16, paddingBottom: Platform.OS === 'ios' ? 40 : 32, gap: 8 },
  section: { fontSize: 12, fontWeight: '700', letterSpacing: 1, marginTop: 14, marginBottom: 2 },
  gap: { gap: 10 },
  row: { borderWidth: 1, borderRadius: radius.card, padding: 13, gap: 2 },
  rowHead: { flexDirection: 'row', alignItems: 'center', gap: 9 },
  rowText: { flex: 1 },
  band: { fontSize: 12, fontWeight: '600' },
  actions: { flexDirection: 'row', alignItems: 'center', gap: 8, marginTop: 9, flexWrap: 'wrap' },
  attempt: { flexDirection: 'row', alignItems: 'center', gap: 8, borderWidth: 1, borderRadius: radius.card, padding: 12 },
  nameInput: { flex: 1, minWidth: 120, paddingVertical: 8, fontSize: 14 },
  clockRow: { flexDirection: 'row', alignItems: 'center', gap: 7 },
  back: { width: 44, height: 44, alignItems: 'center', justifyContent: 'center' },
});
