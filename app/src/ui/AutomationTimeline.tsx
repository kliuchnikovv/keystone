// What an automation does, as a timeline.
//
// The hub keeps a list of steps, each with its own wait. A person reading that list
// thinks in moments, not in rows of a table: "now, turn these off — half an hour later,
// turn the heater off". So the steps are grouped by their wait, each group is headed by
// the moment it happens at, and inside a group one row can hold several devices at once
// — switching three plugs is one thing a person decided, not three.
//
// "Scene" and "group" are words from the hub's world. They appear here only when the
// person already made one; the way to several devices is "add a device", never "make a
// group first".

import { useState } from 'react';
import { StyleSheet, Text, View } from 'react-native';
import {
  MAX_ACTIONS,
  actionTail,
  attrOptions,
  formatCountdown,
  inputUnit,
  presenceValueText,
  type ActionDraft,
  type AttrOption,
} from '../model/automation';
import type { Entity, Group, Scene } from '../protocol/messages';
import { Button, Chip, ChipRow, Choice, Input } from './controls';
import { DurationWheel } from './DurationWheel';
import { Sheet } from './Sheet';
import { useTheme } from './theme';

/** One line of the timeline: the devices that do the same thing at the same moment. */
export interface TimelineRow {
  key: string;
  after: number;
  /** What makes these steps one row (see rowKey); two rows never share it. */
  match: string;
  /** The positions in the action list this row stands for. */
  at: number[];
}

/**
 * What makes two steps one row: the same moment, the same kind of thing to change, and
 * the same value. Two plugs going off together are one row; a plug going off and a lamp
 * going to 50 % are two.
 */
function rowKey(a: ActionDraft): string {
  if (a.scene != null) return `scene:${a.scene}`;
  if (a.group != null) return `group:${a.group}`;
  return `attr:${a.option?.name ?? '?'}|${a.value}`;
}

/** The steps as the timeline shows them: grouped by moment, then by row. */
export function timelineRows(actions: ActionDraft[]): TimelineRow[] {
  const rows: TimelineRow[] = [];
  actions.forEach((a, i) => {
    const key = rowKey(a);
    const row = rows.find((r) => r.after === a.after && r.match === key && a.option !== null);
    if (row) row.at.push(i);
    else rows.push({ key: `${a.after}:${key}:${i}`, match: key, after: a.after, at: [i] });
  });
  return rows.sort((x, y) => x.after - y.after);
}

/** The moments, in order, each with the rows that happen then. */
function moments(rows: TimelineRow[]): { after: number; rows: TimelineRow[] }[] {
  const out: { after: number; rows: TimelineRow[] }[] = [];
  for (const r of rows) {
    const m = out.find((x) => x.after === r.after);
    if (m) m.rows.push(r);
    else out.push({ after: r.after, rows: [r] });
  }
  return out;
}

/** "NOW", "30 MIN LATER" — the heading of one moment. */
export function momentLabel(after: number, first: boolean): string {
  if (after === 0) return 'NOW';
  return `${formatCountdown(after).toUpperCase()} ${first ? 'AFTER IT STARTS' : 'LATER'}`;
}

export interface AutomationTimelineProps {
  actions: ActionDraft[];
  onChange(actions: ActionDraft[]): void;
  entities: Entity[];
  scenes: Scene[];
  groups: Group[];
  /** True for an automation that is nothing but a wait: its first moment is a wait too. */
  waitFirst?: boolean;
}

export function AutomationTimeline({ actions, onChange, entities, scenes, groups, waitFirst }: AutomationTimelineProps) {
  const t = useTheme();
  const [asking, setAsking] = useState(false);
  const [hours, setHours] = useState(0);
  const [minutes, setMinutes] = useState(waitFirst ? 10 : 30);

  const writable = attrOptions(entities, { writable: true });
  const rows = timelineRows(actions);
  const groupsOf = moments(rows);

  const patch = (at: number[], change: (a: ActionDraft) => ActionDraft) =>
    onChange(actions.map((a, i) => (at.includes(i) ? change(a) : a)));
  const drop = (at: number[]) => onChange(actions.filter((_, i) => !at.includes(i)));

  const addDevice = (after: number, like: ActionDraft | null) =>
    onChange([...actions, { option: null, value: like?.value ?? '', scene: null, after }]);

  const addLater = () => {
    const after = hours * 3600 + minutes * 60;
    setAsking(false);
    onChange([...actions, { option: null, value: '', scene: null, after: Math.max(60, after) }]);
  };

  /** One value, shared by every device of a row. */
  const ValueEditor = ({ row, first, n }: { row: TimelineRow; first: ActionDraft; n: number }) => {
    if (!first.option) return null;
    if (first.option.vt === 'bool') {
      const wording = (v: string) => presenceValueText(first.option!.name, v === 'on') ?? (v === 'on' ? 'On' : 'Off');
      return (
        <ChipRow>
          {['on', 'off'].map((v) => (
            <Chip
              key={v}
              label={wording(v)}
              a11y={`Step ${n}: ${wording(v)}`}
              selected={first.value === v}
              onPress={() => patch(row.at, (a) => ({ ...a, value: v }))}
            />
          ))}
        </ChipRow>
      );
    }
    const unit = inputUnit(first.option.name);
    return (
      <Input
        label={`Step ${n} value`}
        value={first.value}
        onChangeText={(v) => patch(row.at, (a) => ({ ...a, value: v }))}
        placeholder={unit ? `number, in ${unit}` : 'number'}
        keyboardType="numbers-and-punctuation"
      />
    );
  };

  let stepNo = 0;

  return (
    <View>
      {groupsOf.map((m, mi) => (
        <View key={m.after} style={styles.moment}>
          <Text style={[styles.momentTitle, { color: t.accentInk }]}>{momentLabel(m.after, mi === 0 && !!waitFirst)}</Text>
          {m.rows.map((row) => {
            stepNo += 1;
            const n = stepNo;
            const first = actions[row.at[0]!]!;
            return (
              <View key={row.key} style={[styles.row, { backgroundColor: t.card, borderColor: t.border }]}>
                {first.scene != null ? (
                  <Text style={{ color: t.text, fontSize: 13.5 }}>{actionTail(first, groups)}</Text>
                ) : first.group != null ? (
                  <Text style={{ color: t.text, fontSize: 13.5 }}>{actionTail(first, groups)}</Text>
                ) : (
                  <View>
                    <ChipRow>
                      {row.at.map((i) => {
                        const a = actions[i]!;
                        return a.option ? (
                          <Chip
                            key={i}
                            label={`${a.option.label.split(' · ')[0]} ✕`}
                            a11y={`Remove ${a.option.label} from step ${n}`}
                            selected={false}
                            onPress={() => drop([i])}
                          />
                        ) : null;
                      })}
                      <Choice
                        label={first.option ? `Add a device to step ${n}` : `Step ${n}: what to change`}
                        placeholder={first.option ? '+ device' : 'Pick a device'}
                        options={writable.filter(
                          (o) => !first.option || (o.vt === first.option.vt && o.name === first.option.name),
                        )}
                        selected={null}
                        onSelect={(o) => {
                          const slot = row.at.find((i) => actions[i]!.option === null);
                          if (slot !== undefined) {
                            patch([slot], (a) => ({ ...a, option: o, value: a.value || (o.vt === 'bool' ? 'off' : '') }));
                          } else {
                            onChange([
                              ...actions,
                              { option: o, value: first.value, scene: null, after: row.after },
                            ]);
                          }
                        }}
                        keyOf={(o) => `${o.entity}:${o.attr}`}
                        textOf={(o: AttrOption) => o.label}
                      />
                    </ChipRow>
                    <View style={{ marginTop: 8 }}>
                      <ValueEditor row={row} first={first} n={n} />
                    </View>
                  </View>
                )}
                <View style={styles.rowEnd}>
                  <Button kind="plain" size="mini" label="Remove" a11y={`Remove step ${n}`} onPress={() => drop(row.at)} />
                </View>
              </View>
            );
          })}
          <View style={styles.rowEnd}>
            <Button
              kind="plain"
              size="mini"
              label="+ Another thing"
              a11y={`Add another thing at ${momentLabel(m.after, mi === 0 && !!waitFirst).toLowerCase()}`}
              onPress={() => addDevice(m.after, null)}
            />
          </View>
        </View>
      ))}

      {actions.length === 0 && (
        <View style={[styles.row, { backgroundColor: t.card, borderColor: t.border }]}>
          <ChipRow>
            <Choice
              label="Step 1: what to change"
              placeholder="Pick a device"
              options={writable}
              selected={null}
              onSelect={(o) => onChange([{ option: o, value: o.vt === 'bool' ? 'off' : '', scene: null, after: waitFirst ? 600 : 0 }])}
              keyOf={(o) => `${o.entity}:${o.attr}`}
              textOf={(o: AttrOption) => o.label}
            />
          </ChipRow>
        </View>
      )}

      {scenes.length > 0 && (
        <View style={styles.rowEnd}>
          <Button
            kind="plain"
            size="mini"
            label="+ A scene"
            a11y="Add a scene step"
            onPress={() => onChange([...actions, { option: null, value: '', scene: scenes[0]!.name, after: 0 }])}
          />
        </View>
      )}

      {actions.length < MAX_ACTIONS && (
        <View style={{ marginTop: 6 }}>
          <Button kind="secondary" size="compact" label="+ Add a step later" a11y="Add a step later" onPress={() => setAsking(true)} />
        </View>
      )}

      <Sheet visible={asking} title="How long after it starts?" onCancel={() => setAsking(false)}>
        <DurationWheel hours={hours} minutes={minutes} onChange={(h, m) => { setHours(h); setMinutes(m); }} />
        <Text style={{ color: t.muted, fontSize: 12, marginTop: 8 }}>
          {formatCountdown(Math.max(60, hours * 3600 + minutes * 60))} after it starts
        </Text>
        <View style={{ marginTop: 12 }}>
          <Button label="Add the step" a11y="Add the step" onPress={addLater} />
        </View>
      </Sheet>
    </View>
  );
}

const styles = StyleSheet.create({
  moment: { marginBottom: 10 },
  momentTitle: { fontSize: 10.5, fontWeight: '700', letterSpacing: 0.8, marginBottom: 6 },
  row: { borderWidth: 1, borderRadius: 12, padding: 10, marginBottom: 6 },
  rowEnd: { flexDirection: 'row', justifyContent: 'flex-end', marginTop: 2 },
});
