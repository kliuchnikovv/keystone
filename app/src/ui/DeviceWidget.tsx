// A device as a card: the icon, the name, and what it is doing right now.
//
// The card *is* the switch — tapping it turns the device on or off — so there
// is no separate toggle to fumble with. A long press opens the sheet with
// everything else (brightness, colour, readings, rename, blink, remove).
//
// While the finger is down the card says so: it dims at once, and if the
// finger stays, it lights up — that is the app counting the long press.
import { useEffect, useRef, useState } from 'react';
import { Platform, Pressable, StyleSheet, Text, View, type StyleProp, type ViewStyle } from './kit';
import { attrOf, deviceTitle, entityIcon, primarySwitch } from '../model/devices';
import { cToF } from '../model/temperature';
import { stripRoomPrefix } from '../model/rooms';
import type { Entity } from '../protocol/messages';
import { Dimmer } from './Dimmer';
import { ReadingsGrid, gridReadings } from './ReadingsGrid';
import { ThermostatRing } from './ThermostatRing';
import { Glyph } from './Glyph';
import { useTheme } from './theme';
import { batteryOf, colorOf, headlineOf, subtitleOf } from './widgets';

export interface DeviceWidgetProps {
  entity: Entity;
  status: 'online' | 'offline' | 'unreachable';
  reachable: boolean;
  /** Turn the device on or off. */
  onToggle?(): void;
  /** Open the sheet with the device's details. */
  onOpen(): void;
  /** "unreachable" when the device cannot be reached. */
  onUnreachable?(): void;
  /** "updated 2 min ago" — when the value last changed. */
  updatedText?: string | null;
  /** The lamp's level changed — the caller sends it to the hub. */
  onBrightness?(percent: number): void;
  /** The temperature unit the app speaks. */
  temperatureUnit?: 'C' | 'F';
  /** The card's size in the grid — a full row, or half of one. */
  cardStyle?: StyleProp<ViewStyle>;
  /** Drop the name — the room has only one device of this kind, so it is clear
   *  which one this is from the room it sits in. */
  hideName?: boolean;
}

/** How long the finger has to rest before the card says "I am counting". */
const HELD_AFTER_MS = 250;

type PressPhase = 'idle' | 'down' | 'held';

/** The card's own state while it is being touched. */
function usePressPhase() {
  const [phase, setPhase] = useState<PressPhase>('idle');
  const timer = useRef<ReturnType<typeof setTimeout> | null>(null);
  const stop = () => {
    if (timer.current) {
      clearTimeout(timer.current);
      timer.current = null;
    }
  };
  useEffect(() => stop, []);
  return {
    phase,
    onPressIn: () => {
      stop();
      setPhase('down');
      timer.current = setTimeout(() => setPhase('held'), HELD_AFTER_MS);
    },
    onPressOut: () => {
      stop();
      setPhase('idle');
    },
  };
}

export function DeviceWidget({
  entity,
  status,
  reachable,
  onToggle,
  onOpen,
  onUnreachable,
  updatedText,
  onBrightness,
  temperatureUnit = 'C',
  cardStyle,
  hideName = false,
}: DeviceWidgetProps) {
  const t = useTheme();
  const title = deviceTitle(entity);
  const displayName = stripRoomPrefix(entity.name) || title;
  const sw = primarySwitch(entity);
  const powered = sw?.value === true;
  const on = sw !== undefined && powered;
  // What a screen reader hears: the device's own state, and how it is doing.
  const state = sw !== undefined ? (on ? 'on' : 'off') : status;
  const spoken = status === 'online' ? state : `${state}, ${status}`;
  const press = usePressPhase();
  // A held card is counting the long press: it lights up to say so.
  const held = press.phase === 'held';
  const down = press.phase === 'down';

  const toggle = () => {
    if (!reachable) {
      onUnreachable?.();
      return;
    }
    if (sw && onToggle) onToggle();
    else onOpen();
  };

  // A device the hub cannot reach right now is grey: the card never lights up (its last known
  // "on" is not something the hub can vouch for any more), and every line of it is in the muted
  // ink — the name included, which is all that is left of the device while it is away. The card
  // stays readable rather than nearly invisible: the point is to recognise which device it is.
  const away = !reachable;
  // The card: gold when it is on, quiet when it is not, grey when it is away.
  const lit = !away && (on || held);
  const ink = away ? t.muted : t.text;
  const card = [
    styles.card,
    {
      backgroundColor: lit ? t.glowFill : t.card,
      borderColor: lit ? t.glowBorder : t.border,
      borderRadius: t.cardRadius,
      opacity: away ? 0.55 : down ? 0.88 : 1,
    },
    cardStyle,
  ];

  const note = status === 'offline' ? 'offline' : status === 'unreachable' ? 'unreachable' : null;
  // While it is away the name is shown whatever the grid said: a grey tile with a reading and no
  // name is an anonymous box, and the name is the one thing still worth showing.
  const showName = !hideName || away;

  // The icon tile: filled gold when the device is on.
  const tile = (
    <View
      accessible
      accessibilityLabel={`${title} is ${spoken}`}
      style={[styles.tile, { backgroundColor: lit ? t.accent : t.fill }]}
    >
      <Glyph name={entityIcon(entity)} size={21} color={lit ? t.onAccent : t.muted} filled={on} />
    </View>
  );

  // A sensor has no switch: it shows its reading big, and the rest small, the
  // way the mockup does — the icon and the battery on top, the name, the
  // reading in big figures, then humidity and "updated …" on a quiet line.
  if (sw === undefined) {
    const battery = batteryOf(entity);
    const temp = attrOf(entity, 'temperature');
    const humid = attrOf(entity, 'humidity');
    const updated = updatedText ? `updated ${updatedText}` : null;
    // The header: the icon, and the battery off to the right.
    const head = (
      <View style={styles.sensorHead}>
        {tile}
        {battery !== null && (
          <View style={styles.battery}>
            <Glyph name="battery" size={13} color={t.muted} />
            <Text style={[styles.batteryText, { color: t.muted }]}>{battery} %</Text>
          </View>
        )}
      </View>
    );
    const hasTemp = !away && temp !== undefined && typeof temp.value === 'number';
    const hasHumid = humid !== undefined && typeof humid.value === 'number';
    // A temperature sensor: the degrees big, the unit small beside them, and
    // humidity + freshness on the quiet line underneath.
    const footer = away
      ? ''
      : temp !== undefined
        ? [hasHumid ? `Humidity ${Math.round(Number(humid.value) / 10)}%` : null, updated]
            .filter((p): p is string => p !== null)
            .join(' · ')
        : (updated ?? '');
    // Away: no reading is claimed, only the placeholder dash under the name.
    const headline = temp === undefined ? (away ? '—' : headlineOf(entity)) : null;
    const degrees = hasTemp ? Number(temp.value) / 10 : null;
    const bigNumber =
      degrees !== null ? (temperatureUnit === 'F' ? cToF(degrees) : degrees).toFixed(1) : temp !== undefined ? '—' : null;
    const unit = temperatureUnit === 'F' ? '°F' : '°C';
    return (
      <View style={card}>
        <Pressable
          accessibilityRole="button"
          accessibilityLabel={`Device ${title}`}
          accessibilityHint="Long press for details"
          accessibilityState={{ selected: on, disabled: !reachable }}
          onPress={toggle}
          onLongPress={onOpen}
          onPressIn={press.onPressIn}
          onPressOut={press.onPressOut}
          style={[styles.inner, styles.sensor, down && styles.pressed, held && styles.pressedHeld]}
        >
          {head}
          {showName && (
            <Text style={[styles.name, { color: ink }]} numberOfLines={1}>
              {displayName}
            </Text>
          )}
          {bigNumber !== null ? (
            <View style={styles.bigRow}>
              <Text style={[styles.bigReading, { color: ink }]} numberOfLines={1}>
                {bigNumber}
              </Text>
              {degrees !== null && <Text style={[styles.bigUnit, { color: t.muted }]}>{unit}</Text>}
            </View>
          ) : headline !== null ? (
            <Text style={[styles.bigReading, { color: ink }]} numberOfLines={1}>
              {headline}
            </Text>
          ) : null}
          {!away && temp === undefined && gridReadings(entity).length > 1 ? <ReadingsGrid entity={entity} /> : null}
          {footer !== '' && (
            <Text style={[styles.footer, { color: t.muted }]} numberOfLines={1}>
              {footer}
            </Text>
          )}
          {note !== null && <Text style={[styles.note, { color: status === 'unreachable' ? t.bad : t.muted }]}>{note}</Text>}
        </Pressable>
      </View>
    );
  }

  // A lamp with a dimmer: the card is its own dimmer — the fill is the level,
  // a tap toggles, a swipe changes the level, a long press opens the sheet.
  const brightnessAttr = attrOf(entity, 'brightness');
  if (brightnessAttr !== undefined && onToggle) {
    const level = Math.round((Number(brightnessAttr.value) / 254) * 100);
    return (
      <Dimmer
        value={level}
        on={on}
        title={displayName}
        color={colorOf(entity)}
        spoken={`${title} is ${spoken}`}
        note={note}
        away={away}
        cardStyle={[cardStyle, away && { opacity: 0.55 }]}
        onChange={(v) => {
          if (!reachable) {
            onUnreachable?.();
            return;
          }
          onBrightness?.(v);
        }}
        onToggle={toggle}
        onOpen={onOpen}
      />
    );
  }

  // A thermostat: the ring shows the target, and the steps move it.
  if (entity.device === 'climate') {
    const setpoint = attrOf(entity, 'setpoint');
    const temp = attrOf(entity, 'temperature');
    const current = temp !== undefined && typeof temp.value === 'number' ? Number(temp.value) / 10 : 0;
    const target = setpoint !== undefined && typeof setpoint.value === 'number' ? Number(setpoint.value) / 10 : current;
    return (
      <View style={card}>
        <Pressable
          accessibilityRole="button"
          accessibilityLabel={`Device ${title}`}
          accessibilityHint="Long press for details"
          accessibilityState={{ selected: on, disabled: !reachable }}
          onPress={toggle}
          onLongPress={onOpen}
          onPressIn={press.onPressIn}
          onPressOut={press.onPressOut}
          style={[styles.inner, down && styles.pressed, held && styles.pressedHeld]}
        >
          <View style={styles.thermoHead}>
            {tile}
            <View style={styles.text}>
              <Text style={[styles.name, { color: ink }]} numberOfLines={1}>
                {displayName}
              </Text>
              <Text style={[styles.sub, { color: t.muted }]} numberOfLines={1}>
                {away ? (note ?? 'offline') : `now ${current.toFixed(1)}° · target ${target.toFixed(1)}°`}
              </Text>
            </View>
          </View>
          <ThermostatRing current={current} target={target} />
        </Pressable>
      </View>
    );
  }

  // A switchable device: the icon, the name, and what it is doing. While it is away it says
  // nothing about what it is doing — the note below says why.
  const subtitle = away ? null : subtitleOf(entity);
  const colour = away ? null : colorOf(entity);
  const battery = away ? null : batteryOf(entity);
  const percent = attrOf(entity, 'brightness');
  const brightness =
    percent !== undefined && typeof percent.value === 'number' ? Math.round((percent.value / 254) * 100) : null;

  // A switchable device — a plug, a lock, a plain lamp — as a tile: the icon
  // on top (with the colour or the level off to the right), the name, and what
  // it is doing right now, the way the room mockup lays its buttons out.
  return (
    <View style={card}>
      <Pressable
        accessibilityRole="button"
        accessibilityLabel={`Device ${title}`}
        accessibilityHint="Long press for details"
        accessibilityState={{ selected: on, disabled: !reachable }}
        onPress={toggle}
        onLongPress={onOpen}
        onPressIn={press.onPressIn}
        onPressOut={press.onPressOut}
        style={[styles.inner, styles.sensor, down && styles.pressed, held && styles.pressedHeld]}
      >
        <View style={styles.sensorHead}>
          {tile}
          {colour !== null ? (
            <View style={[styles.colorDot, { backgroundColor: colour, borderColor: t.card }]} />
          ) : brightness !== null && on ? (
            <Text style={[styles.grip, { color: t.accentInk }]}>{brightness}%</Text>
          ) : null}
        </View>
        <Text style={[styles.name, { color: ink }]} numberOfLines={1}>
          {displayName}
        </Text>
        {subtitle !== null && (
          <Text style={[styles.sub, { color: on ? t.accentInk : t.muted }]} numberOfLines={1}>
            {subtitle}
          </Text>
        )}
        {battery !== null && (
          <View style={styles.battery}>
            <Glyph name="battery" size={12} color={t.muted} />
            <Text style={[styles.batteryText, { color: t.muted }]}>{battery} %</Text>
          </View>
        )}
        {note !== null && <Text style={[styles.note, { color: status === 'unreachable' ? t.bad : t.muted }]}>{note}</Text>}
      </Pressable>
    </View>
  );
}

const styles = StyleSheet.create({
  card: { borderWidth: 1, padding: 12, overflow: 'hidden' },
  inner: { width: '100%' },
  pressed: { transform: [{ scale: 0.97 }] },
  pressedHeld: { transform: [{ scale: 0.95 }] },
  row: { flexDirection: 'row', alignItems: 'center', gap: 11 },
  sensor: { alignItems: 'flex-start', gap: 6, justifyContent: 'flex-start' },
  sensorHead: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', alignSelf: 'stretch' },
  thermoHead: { flexDirection: 'row', alignItems: 'center', gap: 11 },
  tile: { width: 44, height: 44, borderRadius: 14, alignItems: 'center', justifyContent: 'center' },
  text: { flex: 1, minWidth: 0, gap: 2 },
  name: { fontSize: 14.5, fontWeight: '600' },
  sub: { fontSize: 12.5, fontWeight: '500' },
  bigRow: { flexDirection: 'row', alignItems: 'baseline', gap: 4 },
  bigReading: { fontSize: 26, fontWeight: '700', letterSpacing: -0.5 },
  bigUnit: { fontSize: 13, fontWeight: '600' },
  footer: { fontSize: 11.5, fontWeight: '500', marginTop: 2 },
  battery: { flexDirection: 'row', alignItems: 'center', gap: 3 },
  batteryText: { fontSize: 11, fontWeight: '500' },
  grip: { fontSize: 15, fontWeight: '700' },
  colorDot: { width: 26, height: 26, borderRadius: 13, borderWidth: 2 },
  note: { fontSize: 10.5, fontWeight: '500' },
});
