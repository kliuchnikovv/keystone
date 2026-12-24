// Setting up a remote control.
//
// The hub cannot know what keys a remote has. Zigbee tells it what a device *is*,
// not which keys it carries, and two remotes of the same model can be wired
// differently. So the screen is built around the press: the person presses a key,
// a row for that key appears, and every later press of the same key lights its row
// up — which is also how you tell the top key from the bottom one on a remote whose
// markings have worn off.
import { useEffect, useRef, useState } from 'react';
import { Pressable, ScrollView, StyleSheet, Text, View } from './kit';
import {
  bindGroupRequest, bindRequest, boundGroup, buttonRequest, functionText, functionsFor,
  gestureRows, gestureText, isBound, rowText,
  type ButtonFunction, type GestureName,
} from '../model/buttons';
import { deviceTitle } from '../model/devices';
import type { Button as ButtonRow, Entity, Group, Scene } from '../protocol/messages';
import { Button } from './controls';
import { HeaderButton, ScreenHeader } from './ScreenHeader';
import { NewGroupSheet } from './NewGroupSheet';
import { groupPutRequest } from '../model/groups';
import { Glyph } from './Glyph';
import { useTheme } from './theme';

/** How long a row stays lit after a press. Long enough to see, short enough that two
 *  presses in a row read as two. */
const FLASH_MS = 700;

/** How often the screen tells the hub it is still watching this remote. Comfortably inside the
 *  hub's own window, so a slow link cannot let the counting lapse while the screen is open. */
const LEARN_REFRESH_MS = 60_000;

export interface ButtonSetupScreenProps {
  entity: Entity;
  button: ButtonRow;
  /** Every device, for the target picker and for wording a function. */
  entities: Entity[];
  scenes: Scene[];
  /** The hub's groups, so a key that switches one can say which. */
  groups?: Group[];
  /** When this remote was last pressed (client clock), and which key it was. */
  pressedAt?: number | null;
  lastGesture?: GestureName | null;
  request(op: string, args: Record<string, unknown>): Promise<unknown>;
  onClose(): void;
}

export function ButtonSetupScreen(props: ButtonSetupScreenProps) {
  const { entity, button, entities, scenes, pressedAt, lastGesture, request, onClose } = props;
  const groups = props.groups ?? [];
  const t = useTheme();
  const [open, setOpen] = useState<GestureName | null>(null);
  const [target, setTarget] = useState<number | null>(null);
  // Picking several devices for one key: the group is made first and the key is pointed
  // at it second, so there are two ways this can go wrong and the person sees either.
  const [picking, setPicking] = useState<GestureName | null>(null);
  const [groupError, setGroupError] = useState<string | null>(null);
  const [binding, setBinding] = useState(false);
  const [lit, setLit] = useState(false);

  // The flash is time-based, not state-based: the hub sends the same code again for a
  // second press, so without a timer the row would stay lit from the first one and the
  // person would learn nothing from the second.
  useEffect(() => {
    if (pressedAt == null) return;
    setLit(true);
    const id = setTimeout(() => setLit(false), FLASH_MS);
    return () => clearTimeout(id);
  }, [pressedAt]);

  // The hub does not count presses until a key needs counting, so without this the person
  // could never see that pressing twice reads as two — the very thing this screen asks them
  // to try. Telling the hub we are watching costs a press 400 ms, which is why it is tied to
  // the screen being open and is re-armed rather than left on.
  //
  // The arming must not depend on `request` itself: the parent hands down a fresh function on
  // every render, so an effect that watched it re-armed on every render. On the hub that came
  // out as eight identical requests inside one millisecond, enough of a flood to starve it
  // into a watchdog reset. The screen keeps the latest function in a ref and arms on the
  // remote alone.
  const entityId = entity.id;
  const send = useRef(request);
  send.current = request;
  useEffect(() => {
    let alive = true;
    const arm = () => { if (alive) void send.current('button.learn', { entity: entityId }).catch(() => {}); };
    arm();
    const id = setInterval(arm, LEARN_REFRESH_MS);
    return () => { alive = false; clearInterval(id); };
  }, [entityId]);

  const rows = gestureRows(button);
  const devices = entities.filter(
    (e) => e.id !== entity.id && e.device !== 'chip' && e.attrs.some((a) => a.flags.includes('w')),
  );
  // A radio binding reaches only what that radio owns, so only the remote's own chip is
  // offered: a Zigbee remote bound to a Matter device would be bound to nothing at all.
  const switchable = devices.filter(
    (e) => e.attrs.some((a) => a.name === 'on_off' && a.flags.includes('w')),
  );
  const bindable = switchable.filter((e) => e.chip === entity.chip);
  const boundTo = entities.find((e) => e.id === button.bound_to) ?? null;
  // A key can be handed a whole group as well as one device. Only a group the radio can
  // reach is offered: every member on the remote's own chip, and every member switchable.
  const boundGrp = boundGroup(button, groups);
  const bindableGroups = groups.filter(
    (g) =>
      g.visible &&
      g.members.length > 0 &&
      g.members.every((m) => bindable.some((e) => e.id === m)),
  );
  const bound = isBound(button);
  const boundName = boundGrp !== null ? boundGrp.name : boundTo !== null ? deviceTitle(boundTo) : null;
  const targetEntity = entities.find((e) => e.id === target) ?? null;

  // Several devices under one key: make a group nobody can see, then give the key that
  // group. If the hub refuses the group, the key is left alone — pointing it at a group
  // that was never made would be a key that says it does something and does nothing.
  async function chooseGroup(g: GestureName, members: number[]) {
    setGroupError(null);
    const made = await request('group.put', groupPutRequest({ visible: false, members }));
    // The hub answers a create with `result: {index}` — see docs/app-protocol.md §5.
    const id =
      made !== null && typeof made === 'object' ? (made as { index?: unknown }).index : undefined;
    if (made === null || typeof id !== 'number') {
      setGroupError('The hub could not make that group. It may have no room for another one.');
      return;
    }
    setPicking(null);
    setOpen(null);
    setTarget(null);
    // The hub collects a key's group that no key ended up using, so a refusal of the
    // second request leaves nothing behind.
    await request('button.set', buttonRequest(button, g, { op: 'toggle', group: id }));
  }

  async function choose(g: GestureName, f: ButtonFunction) {
    setOpen(null);
    setTarget(null);
    await request(f.op === 'none' ? 'button.clear' : 'button.set', buttonRequest(button, g, f));
  }

  function functionOf(g: GestureName): string {
    return rowText(button, g, entities, scenes, groups);
  }

  return (
    <View style={[styles.screen, { backgroundColor: t.bg }]}>
      <ScreenHeader
        title={deviceTitle(entity)}
        left={<HeaderButton label="Back" glyph={<Glyph name="back" size={20} color={t.accent} />} onPress={onClose} />}
      />
      <ScrollView contentContainerStyle={styles.body}>
        <Text style={[styles.hint, { color: t.muted }]}>
          {rows.length === 0
            ? 'Press a key on the remote. It will show up here, and you can say what it should do.'
            : bound
              ? 'Press a key to see which row it is. To give a key its own function, disconnect it first.'
              : 'Press a key to see which row it is. Tap a row to change what it does.'}
        </Text>

        {button.bind_pending ? (
          <View style={[styles.note, { backgroundColor: t.fill, borderRadius: t.cardRadius }]}>
            <Text style={[styles.noteText, { color: t.text }]}>
              Press any key on the remote to finish connecting it. A remote on a battery only
              listens for a moment after it sends something.
            </Text>
          </View>
        ) : null}

        {rows.map((g) => {
          const pressed = lit && lastGesture === g;
          return (
            <Pressable
              key={g}
              testID={`gesture-${g}`}
              accessibilityRole="button"
              // The flash is the only thing that identifies a key, so a screen reader has to
              // be told too — in the name itself, which every platform reads out.
              accessibilityLabel={pressed ? `${gestureText(g)}, just pressed` : gestureText(g)}
              // A bound remote acts on its device by itself and the hub runs nothing for it, so
              // there is no function to give a key: the hub refuses button.set outright. The row
              // stays — pressing a key still lights it up, which is how a key is identified —
              // but it does not open a picker whose every choice would be turned down.
              onPress={() => {
                if (button.bound_to !== null) return;
                setOpen(open === g ? null : g);
              }}
              style={[
                styles.row,
                {
                  backgroundColor: pressed ? t.accentSoft : t.card,
                  borderColor: pressed ? t.accent : t.border,
                  borderRadius: t.cardRadius,
                },
              ]}
            >
              <Text style={[styles.rowTitle, { color: t.text }]}>{gestureText(g)}</Text>
              <Text style={[styles.rowWhat, { color: t.muted }]}>{functionOf(g)}</Text>
            </Pressable>
          );
        })}

        {open !== null ? (
          <View style={[styles.picker, { backgroundColor: t.card, borderRadius: t.cardRadius, borderColor: t.border }]}>
            {target === null ? (
              <>
                <Text style={[styles.pickerTitle, { color: t.muted }]}>Which device?</Text>
                {devices.map((e) => (
                  <Pressable key={e.id} accessibilityRole="button" onPress={() => setTarget(e.id)} style={styles.option}>
                    <Text style={[styles.optionText, { color: t.text }]}>{deviceTitle(e)}</Text>
                  </Pressable>
                ))}
                {/* A group the person already made. The key stores its id, so switching the
                    group later — adding a lamp to it — changes what the key does too. */}
                {button.bound_to === null &&
                  groups.filter((g) => g.visible).map((g) => (
                    <Pressable
                      key={`grp${g.id}`}
                      accessibilityRole="button"
                      accessibilityLabel={`The group ${g.name}`}
                      onPress={() => void choose(open, { op: 'toggle', group: g.id })}
                      style={styles.option}
                    >
                      <Text style={[styles.optionText, { color: t.text }]}>{g.name} (group)</Text>
                    </Pressable>
                  ))}
                {switchable.length > 1 && button.bound_to === null && (
                  <Pressable
                    accessibilityRole="button"
                    accessibilityLabel="Several devices"
                    onPress={() => setPicking(open)}
                    style={styles.option}
                  >
                    <Text style={[styles.optionText, { color: t.text }]}>Several devices</Text>
                  </Pressable>
                )}
                {functionsFor(null, open, scenes).map((f, i) => (
                  <Pressable key={`s${i}`} accessibilityRole="button" onPress={() => void choose(open, f)} style={styles.option}>
                    <Text style={[styles.optionText, { color: t.text }]}>{functionText(f, entities, scenes)}</Text>
                  </Pressable>
                ))}
              </>
            ) : (
              <>
                <Text style={[styles.pickerTitle, { color: t.muted }]}>What should it do?</Text>
                {functionsFor(targetEntity, open, []).map((f, i) => (
                  <Pressable key={i} accessibilityRole="button" onPress={() => void choose(open, f)} style={styles.option}>
                    <Text style={[styles.optionText, { color: t.text }]}>{functionText(f, entities, scenes)}</Text>
                  </Pressable>
                ))}
              </>
            )}
          </View>
        ) : null}

        {groupError !== null && (
          <Text style={[styles.foot, { color: t.bad }]}>{groupError}</Text>
        )}

        {!bound ? (
          <Text style={[styles.foot, { color: t.muted }]}>
            The hub counts the presses, so one key can do one thing on a single press and
            another on two.
          </Text>
        ) : (
          <Text style={[styles.foot, { color: t.muted }]}>
            This remote talks to {boundName ?? deviceTitle(entity)} directly, so it keeps working
            while the hub is down.{boundGrp !== null
              ? ' Each member has its own connection to the remote, so a key switches them all at'
                + ' once — but the keys that dim do nothing, because every lamp would walk its own'
                + ' brightness.'
              : ''} The hub still sees every press — that is how the keys light up here — but it
            does not count repeats, so a key cannot do one thing on one press and another on two.
          </Text>
        )}

        {bound ? (
          <Button
            label={`Disconnect it from ${boundName ?? 'that device'}`}
            kind="secondary"
            onPress={() => void request('button.unbind', { entity: button.entity })}
          />
        ) : binding ? (
          <View style={[styles.picker, { backgroundColor: t.card, borderRadius: t.cardRadius, borderColor: t.border }]}>
            <Text style={[styles.pickerTitle, { color: t.muted }]}>
              {bindableGroups.length > 0 ? 'What should it talk to?' : 'Which device should it talk to?'}
            </Text>
            <Text style={[styles.foot, { color: t.muted, paddingHorizontal: 8 }]}>
              It will switch that device by itself, so it keeps working while the hub is down.
              The hub goes on seeing the presses, but it stops acting on them: double and triple
              presses — and everything else set here — go away for this remote.
            </Text>
            {bindable.map((e) => (
              <Pressable
                key={e.id}
                accessibilityRole="button"
                onPress={() => {
                  setBinding(false);
                  void request('button.bind', bindRequest(button.entity, e.id));
                }}
                style={styles.option}
              >
                <Text style={[styles.optionText, { color: t.text }]}>{deviceTitle(e)}</Text>
              </Pressable>
            ))}
            {bindableGroups.map((g) => (
              <Pressable
                key={`g${g.id}`}
                accessibilityRole="button"
                accessibilityLabel={`The group ${g.name}`}
                onPress={() => {
                  setBinding(false);
                  void request('button.bind', bindGroupRequest(button.entity, g.id));
                }}
                style={styles.option}
              >
                <Text style={[styles.optionText, { color: t.text }]}>{g.name} (group)</Text>
              </Pressable>
            ))}
            <Pressable accessibilityRole="button" onPress={() => setBinding(false)} style={styles.option}>
              <Text style={[styles.optionText, { color: t.muted }]}>Cancel</Text>
            </Pressable>
          </View>
        ) : bindable.length > 0 ? (
          <Button
            label={bindableGroups.length > 0
              ? 'Connect it straight to a device or a group'
              : 'Connect it straight to a device'}
            kind="secondary"
            onPress={() => setBinding(true)}
          />
        ) : null}
      </ScrollView>

      {picking !== null && (
        <NewGroupSheet
          entities={switchable}
          visible={picking !== null}
          nameless
          onClose={() => setPicking(null)}
          onSave={(_name, members) => {
            const g = picking;
            if (g !== null) void chooseGroup(g, members);
          }}
        />
      )}
    </View>
  );
}

const styles = StyleSheet.create({
  screen: { flex: 1 },
  body: { paddingHorizontal: 16, paddingBottom: 110, gap: 10 },
  hint: { fontSize: 13, lineHeight: 18, marginBottom: 4 },
  note: { padding: 12 },
  noteText: { fontSize: 12.5, lineHeight: 17 },
  row: { padding: 12, borderWidth: 1, gap: 3 },
  rowTitle: { fontSize: 14, fontWeight: '600' },
  rowWhat: { fontSize: 11.5 },
  picker: { padding: 8, borderWidth: 1, gap: 2 },
  pickerTitle: { fontSize: 10.5, letterSpacing: 0.6, textTransform: 'uppercase', paddingHorizontal: 4, paddingVertical: 6 },
  option: { paddingVertical: 10, paddingHorizontal: 8 },
  optionText: { fontSize: 13.5 },
  foot: { fontSize: 11.5, lineHeight: 16, marginTop: 4 },
});
