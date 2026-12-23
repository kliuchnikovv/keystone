// Everything about one device, in a sheet: turn it on or off, dim it, colour it,
// what it measures, and the three things you do to a device you rarely do —
// rename it, make it blink, take it off the network.
import { useEffect, useRef, useState } from 'react';
import { ActivityIndicator, Pressable, StyleSheet, Text, View } from './kit';
import { hsvToCss, xyToHsv } from '../model/color';
import { MAX_NAME_CHARS, nameProblem } from '../model/names';
import { allRooms, roomOf, stripRoomPrefix } from '../model/rooms';
import { rolesByGroup } from '../model/roles';
import { attrLabel, formatValue } from '../model/format';
import {
  attrOf,
  colorAttr,
  entityIcon,
  entityLabel,
  deviceLabel,
  deviceTitle,
  isKnownOff,
  isPowered,
  meterAttrs,
  modeOptions,
  primarySwitch,
  readingAttrs,
  sliderFor,
  stepped,
  stepperFor,
  type DeviceStatus,
} from '../model/devices';
import type { Attr, DeviceOtaSession, Entity, Value } from '../protocol/messages';
import { Button, ErrorText, Input } from './controls';
import { ColorSheet } from './ColorSheet';
import { FirmwareUpdatePanel, OtaProgress } from './FirmwareUpdatePanel';
import { Glyph } from './Glyph';
import { Sheet, SheetRow } from './Sheet';
import { Slider } from './Slider';
import { useTheme } from './theme';

export interface DeviceSheetProps {
  entity: Entity;
  status: DeviceStatus;
  reachable: boolean;
  visible: boolean;
  isPending(attr: number): boolean;
  onSet(attr: number, value: Value): void;
  onClose(): void;
  /** Give the device a name, or remove it (null). Resolves true when the hub accepted. */
  onRename(name: string | null): Promise<boolean>;
  /** Put the device in a room, or take it out of one (null). Resolves true when the hub accepted. */
  onSetRoom?(room: string | null): Promise<boolean>;
  /** The rooms the picker offers: the ones in the home, and the ones a name can name. */
  roomOptions?: string[];
  /** Say what the device is used for ("kettle"), or forget it (null). A plug is not an
   *  appliance: this is what gives it the right icon. Resolves true when the hub accepted. */
  onSetRole?(role: string | null): Promise<boolean>;
  /** Zigbee devices only: blink the device so it can be found / take it off the network. */
  onIdentify?(): Promise<boolean>;
  /** Zigbee devices only: push a vendor firmware file to the device. Resolves true when the hub accepted it. */
  onStartUpdate?(url: string, sha256: string): Promise<boolean>;
  /** The last firmware session the hub reported for this device. */
  ota?: DeviceOtaSession;
  /** Ask to take the device off the network — the caller confirms. */
  onRemove?(): void;
  notify?(text: string): void;
  /** "updated 12 s ago" — the app's own memory of the last change. */
  updatedText?: string | null;
  /** "Last pressed: 2 min ago" (buttons only). */
  pressedText?: string | null;
}

export function DeviceSheet({
  entity,
  status,
  reachable,
  visible,
  isPending,
  onSet,
  onClose,
  onRename,
  onSetRoom,
  roomOptions,
  onSetRole,
  onIdentify,
  onStartUpdate,
  ota,
  onRemove,
  notify,
  updatedText,
  pressedText,
}: DeviceSheetProps) {
  const t = useTheme();
  const [renaming, setRenaming] = useState(false);
  const [changingRoom, setChangingRoom] = useState(false);
  const [changingRole, setChangingRole] = useState(false);
  const [updating, setUpdating] = useState(false);
  const [confirmingRemove, setConfirmingRemove] = useState(false);
  const sw = primarySwitch(entity);
  const title = stripRoomPrefix(deviceTitle(entity)) || deviceTitle(entity);
  const battery = attrOf(entity, 'battery');
  const powered = isPowered(entity);
  // A dimmer of a light that is off has nothing to say — but only if we know it is off.
  const off = isKnownOff(entity);
  // A button's `event` is a 0.4 s pulse: nothing worth showing, so say what it is for.
  const isButton = entity.device === 'button';
  const meters = meterAttrs(entity);
  const readings = readingAttrs(entity);
  const controlled = [sw, ...meters, readings.first, ...readings.rest].filter((a): a is Attr => a !== undefined);
  const colour = colorAttr(entity);
  const rows = entity.attrs.filter((a) => !controlled.includes(a) && a.name !== 'event' && a !== colour);
  const sliders = rows.filter((a) => sliderFor(a) !== null);
  const plain = rows.filter((a) => sliderFor(a) === null);

  // A command that just went out: a short outline so the eye sees that it happened.
  const pingTimer = useRef<ReturnType<typeof setTimeout> | null>(null);
  useEffect(() => () => { if (pingTimer.current) clearTimeout(pingTimer.current); }, []);
  const send = (attr: number, value: Value) => {
    onSet(attr, value);
    if (pingTimer.current) clearTimeout(pingTimer.current);
    pingTimer.current = setTimeout(() => undefined, 500);
  };

  return (
    <Sheet visible={visible} title={title} onCancel={onClose}>
      <Text style={[styles.subtitle, { color: t.muted }]}>
        {[entityLabel(entity), powered ? 'On' : sw ? 'Off' : 'reading', status === 'online' ? null : status]
          .filter((part): part is string => part !== null)
          .join(' · ')}
      </Text>

      {sw && (
        <Pressable
          accessibilityRole="button"
          accessibilityLabel={`${powered ? 'Turn off' : 'Turn on'} ${title}`}
          disabled={!reachable || isPending(sw.id)}
          onPress={() => send(sw.id, !powered)}
          style={[styles.toggle, { borderColor: t.border, backgroundColor: t.fill, opacity: reachable ? 1 : 0.5 }]}
        >
          <Glyph name={entityIcon(entity)} size={20} color={powered ? t.accent : t.muted} filled={powered} />
          <Text style={[styles.toggleText, { color: t.text }]}>{powered ? 'Turn off' : 'Turn on'}</Text>
          {isPending(sw.id) && <ActivityIndicator size="small" color={t.accent} />}
        </Pressable>
      )}

      {isButton && (
        <Text style={[styles.note, { color: t.muted }]}>This button has no settings here — it can trigger rules.</Text>
      )}
      {isButton && pressedText ? (
        <Text style={[styles.note, { color: t.muted }]}>Last pressed: {pressedText}</Text>
      ) : null}

      {meters.length > 0 && (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          {meters.map((a) => (
            <View key={a.id} style={styles.meter}>
              <Text style={{ color: t.muted, fontSize: 13 }}>{attrLabel(a.name)}</Text>
              <View style={styles.meterValue}>
                {a.name === 'power_w' && <Glyph name="bolt" size={11} color={t.accent} />}
                <Text style={{ color: t.text, fontSize: 15, fontWeight: '600' }}>{formatValue(a)}</Text>
              </View>
            </View>
          ))}
        </View>
      )}

      {(readings.first || readings.rest.length > 0) && (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          {readings.first && <Text style={[styles.bigNumber, { color: t.text }]}>{formatValue(readings.first)}</Text>}
          <View style={styles.readingRest}>
            {readings.rest.map((a) => (
              <View key={a.id} style={styles.readingPill}>
                <Text style={{ color: t.muted, fontSize: 11 }}>{attrLabel(a.name)}</Text>
                <Text style={{ color: t.text, fontSize: 13, fontWeight: '600' }}>{formatValue(a)}</Text>
              </View>
            ))}
          </View>
          {updatedText ? <Text style={[styles.updated, { color: t.muted }]}>updated {updatedText}</Text> : null}
        </View>
      )}
      {/* battery is shown in the readings above when present */}

      {colour && (
        <ColorRow attr={colour} title={title} reachable={reachable} off={off} onSet={send} />
      )}

      {sliders.length > 0 && (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          {sliders.map((a) => (
            <SliderRow key={a.id} attr={a} title={title} reachable={reachable} pending={isPending(a.id)} off={off} onSet={send} />
          ))}
        </View>
      )}

      {plain.length > 0 && (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          {plain.map((a) => (
            <AttrRow key={a.id} attr={a} title={title} reachable={reachable} pending={isPending(a.id)} onSet={send} />
          ))}
        </View>
      )}

      {renaming && <RenameBox current={entity.name} onDone={() => setRenaming(false)} onSave={onRename} />}

      {changingRoom && (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          <Text style={{ color: t.muted, fontSize: 13, marginBottom: 8 }}>Choose a room</Text>
          <View style={styles.roomPicker}>
            {(roomOptions ?? allRooms()).map((room) => {
              const here = roomOf(entity) === room;
              return (
                <Pressable
                  key={room}
                  accessibilityRole="button"
                  accessibilityState={{ selected: here }}
                  accessibilityLabel={here ? `Move to ${room} (current room)` : `Move to ${room}`}
                  onPress={async () => {
                    if (onSetRoom === undefined) return;
                    const ok = await onSetRoom(room);
                    if (ok) { setChangingRoom(false); notify?.(`Moved to ${room}`); }
                  }}
                  style={[
                    styles.roomChip,
                    { borderColor: here ? t.accent : t.border, backgroundColor: here ? t.accentSoft : t.fill },
                  ]}
                >
                  <Text style={{ color: here ? t.accent : t.text, fontSize: 13 }}>{room}</Text>
                </Pressable>
              );
            })}
            <Pressable
              accessibilityRole="button"
              accessibilityLabel="Remove room"
              onPress={async () => {
                if (onSetRoom === undefined) return;
                const ok = await onSetRoom(null);
                if (ok) { setChangingRoom(false); notify?.('Room removed'); }
              }}
              style={[styles.roomChip, { borderColor: t.border, backgroundColor: t.fill }]}
            >
              <Text style={{ color: t.muted, fontSize: 13 }}>No room</Text>
            </Pressable>
            <Pressable
              accessibilityRole="button"
              accessibilityLabel="Cancel room change"
              onPress={() => setChangingRoom(false)}
              style={[styles.roomChip, { borderColor: t.border, backgroundColor: t.fill }]}
            >
              <Text style={{ color: t.muted, fontSize: 13 }}>Cancel</Text>
            </Pressable>
          </View>
        </View>
      )}

      {changingRole && (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          <Text style={{ color: t.muted, fontSize: 13, marginBottom: 8 }}>
            What is plugged in? It changes the icon and the name, nothing else.
          </Text>
          {rolesByGroup().map((group) => (
            <View key={group.group} style={{ marginBottom: 10 }}>
              <Text style={[styles.groupLabel, { color: t.muted }]}>{group.label}</Text>
              <View style={styles.roomPicker}>
                {group.roles.map((role) => {
                  const current = entity.role === role.slug;
                  return (
                    <Pressable
                      key={role.slug}
                      accessibilityRole="button"
                      accessibilityState={{ selected: current }}
                      accessibilityLabel={current ? `${role.label} (what it is now)` : role.label}
                      onPress={async () => {
                        if (onSetRole === undefined) return;
                        const ok = await onSetRole(role.slug);
                        if (ok) { setChangingRole(false); notify?.(`Now shown as ${role.label.toLowerCase()}`); }
                      }}
                      style={[
                        styles.roleChip,
                        { borderColor: current ? t.accent : t.border, backgroundColor: current ? t.accentSoft : t.fill },
                      ]}
                    >
                      <Glyph name={role.glyph} size={16} color={current ? t.accent : t.muted} />
                      <Text style={{ color: current ? t.accent : t.text, fontSize: 13 }}>{role.label}</Text>
                    </Pressable>
                  );
                })}
              </View>
            </View>
          ))}
          <View style={styles.roomPicker}>
            <Pressable
              accessibilityRole="button"
              accessibilityLabel="Use the icon of the device type"
              onPress={async () => {
                if (onSetRole === undefined) return;
                const ok = await onSetRole(null);
                if (ok) { setChangingRole(false); notify?.('Back to the default icon'); }
              }}
              style={[styles.roomChip, { borderColor: t.border, backgroundColor: t.fill }]}
            >
              <Text style={{ color: t.muted, fontSize: 13 }}>Default icon</Text>
            </Pressable>
            <Pressable
              accessibilityRole="button"
              accessibilityLabel="Cancel the appliance change"
              onPress={() => setChangingRole(false)}
              style={[styles.roomChip, { borderColor: t.border, backgroundColor: t.fill }]}
            >
              <Text style={{ color: t.muted, fontSize: 13 }}>Cancel</Text>
            </Pressable>
          </View>
        </View>
      )}

      <View style={[styles.rows, { borderTopColor: t.border }]}>
        <SheetRow
          label="Rename"
          a11y={`Rename ${title}`}
          glyph={<Glyph name="pencil" size={18} color={t.muted} />}
          onPress={() => setRenaming(true)}
        />
        {onSetRoom !== undefined && (
          <SheetRow
            label="Move to another room"
            a11y={`Move ${title} to another room`}
            glyph={<Glyph name="room" size={18} color={t.muted} />}
            onPress={() => setChangingRoom(true)}
          />
        )}
        {onSetRole !== undefined && (
          <SheetRow
            label="What is this?"
            a11y={`Say what ${title} is used for`}
            glyph={<Glyph name={entityIcon(entity)} size={18} color={t.muted} />}
            onPress={() => setChangingRole(true)}
          />
        )}
        {onIdentify ? (
          <SheetRow
            label="Blink"
            a11y={`Identify ${title}`}
            glyph={<Glyph name="signal" size={18} color={t.muted} />}
            onPress={async () => {
              onClose();
              if (await onIdentify()) notify?.('The device should blink for about 10 seconds.');
            }}
          />
        ) : null}
        {onStartUpdate ? (
          <SheetRow
            label="Update firmware"
            last={!onRemove}
            a11y={`Update firmware ${title}`}
            glyph={<Glyph name="chip" size={18} color={t.muted} />}
            onPress={() => setUpdating(true)}
          />
        ) : null}
        {onRemove ? (
          <SheetRow
            label="Remove device"
            tone="danger"
            last
            a11y={`Remove ${title}`}
            glyph={<Glyph name="trash" size={18} color={t.bad} />}
            onPress={() => {
              // Confirm inline inside this sheet rather than closing one Modal
              // and opening a second Modal in the same tick: on iOS UIKit
              // silently drops the second presentation while the first is
              // still dismissing.
              setRenaming(false);
              setChangingRoom(false);
              setUpdating(false);
              setConfirmingRemove(true);
            }}
          />
        ) : null}
      </View>

      {confirmingRemove && onRemove ? (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          <Text style={{ color: t.text, fontSize: 15, fontWeight: '600' }}>
            Remove {deviceTitle(entity)}?
          </Text>
          <Text style={{ color: t.muted, fontSize: 13, lineHeight: 19 }}>
            This will remove it from the hub and from Apple Home.
          </Text>
          <View style={styles.renameButtons}>
            <Button kind="secondary" size="compact" label="Cancel" onPress={() => setConfirmingRemove(false)} />
            <Button
              kind="danger"
              size="compact"
              label="Remove device"
              a11y="Remove device"
              onPress={() => {
                setConfirmingRemove(false);
                onClose();
                onRemove();
              }}
            />
          </View>
        </View>
      ) : null}

      {updating && onStartUpdate ? (
        <FirmwareUpdatePanel
          title={title}
          session={ota}
          onStart={onStartUpdate}
          onClose={() => setUpdating(false)}
        />
      ) : null}

      {ota && ota.phase !== 'idle' && !updating ? (
        <View style={[styles.block, { borderTopColor: t.border }]}>
          <OtaProgress session={ota} />
        </View>
      ) : null}
    </Sheet>
  );
}

/** A slider for brightness or colour temperature: the thumb follows the finger, the
 * command goes out when the finger lifts. */
function SliderRow(props: { attr: Attr; title: string; reachable: boolean; pending: boolean; off: boolean; onSet(attr: number, v: Value): void }) {
  const t = useTheme();
  const { attr: a, title, reachable, pending, off, onSet } = props;
  const spec = sliderFor(a);
  const [local, setLocal] = useState<number | null>(null);
  const timer = useRef<ReturnType<typeof setTimeout> | null>(null);
  const hub = spec && typeof a.value === 'number' ? spec.show(a.value) : 0;
  const shown = local ?? hub;

  // The hub caught up with what we asked for: let its value show again.
  useEffect(() => {
    if (local !== null && Math.abs(local - hub) < 0.001) setLocal(null);
  }, [hub, local]);
  useEffect(() => () => { if (timer.current) clearTimeout(timer.current); }, []);

  if (!spec) return null;
  const commit = (v: number) => {
    onSet(a.id, spec.wire(v));
    if (timer.current) clearTimeout(timer.current);
    timer.current = setTimeout(() => setLocal(null), 3000);
  };
  // Big − and + buttons: a step is worth a tenth of the range (10 % of brightness).
  const stepBy = (dir: 1 | -1) => {
    const next = Math.min(spec.max, Math.max(spec.min, shown + dir * spec.step));
    setLocal(next);
    commit(next);
  };

  return (
    <View>
      <Slider
        label={attrLabel(a.name)}
        a11yLabel={`${title} ${spec.noun}`}
        value={shown}
        min={spec.min}
        max={spec.max}
        step={spec.step}
        disabled={!reachable || pending || off}
        onChange={(v) => setLocal(v)}
        onCommit={commit}
        format={spec.text}
        stepper={{
          onDown: () => stepBy(-1),
          onUp: () => stepBy(1),
          downLabel: `${title} ${spec.noun} down`,
          upLabel: `${title} ${spec.noun} up`,
        }}
      />
      {pending && <Text style={{ color: t.muted, fontSize: 11, marginTop: 4 }}>Sending…</Text>}
    </View>
  );
}

/** The colour well: tap it and pick a colour in a sheet. */
function ColorRow(props: { attr: Attr; title: string; reachable: boolean; off: boolean; onSet(attr: number, v: Value): void }) {
  const t = useTheme();
  const { attr: a, title, reachable, off, onSet } = props;
  const [open, setOpen] = useState(false);
  const xy = Array.isArray(a.value) ? ([a.value[0], a.value[1]] as [number, number]) : null;

  return (
    <View style={[styles.block, { borderTopColor: t.border }]}>
      <View style={styles.row}>
        <Text style={[styles.rowLabel, { color: t.muted }]}>Color</Text>
        <Pressable
          accessibilityRole="button"
          accessibilityLabel={`${title} colour`}
          disabled={!reachable || off}
          onPress={() => setOpen(true)}
          style={[styles.well, { backgroundColor: xy ? hsvToCss(xyToHsv(xy[0], xy[1])) : t.border, opacity: reachable ? 1 : 0.5 }]}
        />
      </View>
      <ColorSheet
        visible={open}
        title={`${title} colour`}
        value={xy}
        onCancel={() => setOpen(false)}
        onApply={(pair) => onSet(a.id, pair)}
      />
    </View>
  );
}

function AttrRow(props: { attr: Attr; title: string; reachable: boolean; pending: boolean; onSet(attr: number, v: Value): void }) {
  const t = useTheme();
  const { attr: a, title, reachable, pending, onSet } = props;
  const stepper = stepperFor(a);
  const modes = modeOptions(a);
  const canStep = stepper !== null && reachable && !pending;
  const down = stepped(a, -1);
  const up = stepped(a, 1);
  return (
    <View style={styles.row}>
      <Text style={[styles.rowLabel, { color: t.muted }]}>{attrLabel(a.name)}</Text>
      {stepper !== null ? (
        <View style={styles.stepper}>
          <StepButton label="−" a11y={`${title} ${stepper.down}`} disabled={!canStep || down === null} onPress={() => down !== null && onSet(a.id, down)} />
          <Text style={[styles.stepValue, { color: t.text }]} accessibilityLabel={`${title} ${stepper.noun}`}>
            {formatValue(a)}
          </Text>
          <StepButton label="+" a11y={`${title} ${stepper.up}`} disabled={!canStep || up === null} onPress={() => up !== null && onSet(a.id, up)} />
        </View>
      ) : modes !== null ? (
        <View style={styles.modes}>
          {modes.map((m) => {
            const on = a.value === m.value;
            return (
              <Pressable
                key={m.value}
                accessibilityRole="button"
                accessibilityLabel={`${title} mode ${m.label.toLowerCase()}`}
                accessibilityState={{ selected: on, disabled: !reachable || pending }}
                disabled={!reachable || pending}
                onPress={() => onSet(a.id, m.value)}
                style={[styles.chipPill, { backgroundColor: on ? t.accent : 'transparent', borderColor: on ? t.accent : t.border }]}
              >
                <Text style={{ color: on ? t.onAccent : t.text, fontSize: 12, fontWeight: '500' }}>{m.label}</Text>
              </Pressable>
            );
          })}
        </View>
      ) : (
        <Text style={[styles.rowValue, { color: t.text }]}>{formatValue(a)}</Text>
      )}
    </View>
  );
}

function StepButton(props: { label: string; a11y: string; disabled: boolean; onPress(): void }) {
  const t = useTheme();
  return (
    <Pressable
      accessibilityRole="button"
      accessibilityLabel={props.a11y}
      accessibilityState={{ disabled: props.disabled }}
      disabled={props.disabled}
      onPress={props.onPress}
      style={[styles.step, { borderColor: t.border, backgroundColor: t.accentSoft, opacity: props.disabled ? 0.4 : 1 }]}
    >
      <Text style={{ color: t.text, fontSize: 18 }}>{props.label}</Text>
    </Pressable>
  );
}

function RenameBox({ current, onSave, onDone }: { current: string | null; onSave(name: string | null): Promise<boolean>; onDone(): void }) {
  const t = useTheme();
  const [text, setText] = useState(current ?? '');
  const [error, setError] = useState<string | null>(null);
  const save = async () => {
    const problem = nameProblem(text);
    if (problem) return setError(problem);
    setError(null);
    if (await onSave(text)) onDone();
  };
  return (
    <View style={[styles.block, { borderTopColor: t.border }]}>
      <Input
        label="Name"
        value={text}
        onChangeText={setText}
        placeholder="e.g. Living room lamp"
        maxLength={MAX_NAME_CHARS}
        autoFocus
        onSubmitEditing={save}
      />
      <Text style={{ color: t.muted, fontSize: 12, marginTop: 4 }}>
        Up to {MAX_NAME_CHARS} characters, spaces allowed — what the device is called, not where it is.
        Use "Move to another room" for the room.
      </Text>
      <ErrorText text={error} />
      <View style={styles.renameButtons}>
        {current !== null && <Button kind="danger" size="compact" label="Remove name" onPress={async () => { if (await onSave(null)) onDone(); }} />}
        <Button kind="secondary" size="compact" label="Cancel" onPress={onDone} />
        <Button size="compact" label="Save name" a11y="Save name" onPress={save} />
      </View>
    </View>
  );
}

const styles = StyleSheet.create({
  subtitle: { fontSize: 13, marginTop: 2, marginBottom: 10 },
  toggle: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 12,
    borderWidth: 1,
    borderRadius: 14,
    paddingHorizontal: 16,
    paddingVertical: 15,
  },
  toggleText: { fontSize: 16, fontWeight: '600', flex: 1 },
  note: { fontSize: 13, marginTop: 8, lineHeight: 19 },
  block: { marginTop: 12, paddingTop: 12, borderTopWidth: StyleSheet.hairlineWidth, gap: 8 },
  meter: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between' },
  meterValue: { flexDirection: 'row', alignItems: 'center', gap: 5 },
  bigNumber: { fontSize: 34, fontWeight: '700', letterSpacing: -0.02 },
  readingRest: { flexDirection: 'row', flexWrap: 'wrap', gap: 8, marginTop: 8 },
  readingPill: { paddingHorizontal: 10, paddingVertical: 6, borderRadius: 11 },
  updated: { fontSize: 12, marginTop: 8 },
  row: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between' },
  rowLabel: { fontSize: 14 },
  rowValue: { fontSize: 15, fontWeight: '500', textAlign: 'right' },
  stepValue: { fontSize: 15, fontWeight: '600', minWidth: 72, textAlign: 'center' },
  rows: { marginTop: 12, paddingTop: 4, borderTopWidth: StyleSheet.hairlineWidth },
  renameButtons: { flexDirection: 'row', justifyContent: 'flex-end', gap: 8, marginTop: 10, flexWrap: 'wrap' },
  roomPicker: { flexDirection: 'row', flexWrap: 'wrap', gap: 8 },
  roomChip: { borderWidth: 1, borderRadius: 999, paddingHorizontal: 10, paddingVertical: 6 },
  roleChip: {
    flexDirection: 'row', alignItems: 'center', gap: 6,
    borderWidth: 1, borderRadius: 999, paddingHorizontal: 10, paddingVertical: 6,
  },
  groupLabel: { fontSize: 10.5, letterSpacing: 0.6, textTransform: 'uppercase', marginBottom: 6 },
  stepper: { flexDirection: 'row', alignItems: 'center', gap: 8 },
  modes: { flexDirection: 'row', gap: 6, flexWrap: 'wrap', justifyContent: 'flex-end', flex: 1 },
  chipPill: { borderWidth: 1, borderRadius: 999, paddingHorizontal: 9, paddingVertical: 4 },
  step: { width: 34, height: 34, borderRadius: 17, borderWidth: 1, alignItems: 'center', justifyContent: 'center' },
  well: { width: 34, height: 34, borderRadius: 17 },
});
