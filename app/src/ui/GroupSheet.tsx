// What is inside a group: every member with its own switch, so one lamp can be
// turned off without disturbing the rest, plus the group's name, what it is, its
// room, and the way to take it apart.
//
// Tapping a member's name opens that device's own sheet — a device inside a group
// is still a device, and brightness, colour, rename and remove live there. Without
// it a device vanished into the group and could only be switched.
//
// A member the hub no longer has is shown as missing rather than hidden: the
// person put it in this group, and a group quietly shrinking is worse than one
// that says a device has gone.
import { useState } from 'react';
import { Pressable, StyleSheet, Text, View } from './kit';
import type { Entity, Group } from '../protocol/messages';
import { groupIcon, groupSummary } from '../model/groups';
import { purposeLabel } from '../model/purposes';
import { stripRoomPrefix } from '../model/rooms';
import { Button, ConfirmDelete, Input } from './controls';
import { Glyph } from './Glyph';
import { PurposePicker } from './PurposePicker';
import { Sheet, SheetRow } from './Sheet';
import { useTheme } from './theme';

export function GroupSheet({
  group,
  entities,
  visible,
  onClose,
  onToggleMember,
  onRename,
  onDelete,
  onOpenMember,
  onSetPurpose,
  notify,
}: {
  group: Group;
  entities: Entity[];
  visible: boolean;
  onClose(): void;
  onToggleMember(entity: Entity, on: boolean): void;
  onRename(name: string): void;
  onDelete(): void;
  /** Open that device's own sheet — everything about one member lives there. */
  onOpenMember?(entity: Entity): void;
  /** Say what the group is; null takes the picture off. True when the hub took it. */
  onSetPurpose?(slug: string | null): Promise<boolean>;
  /** A word to the person after the hub answered. */
  notify?(text: string): void;
}) {
  const t = useTheme();
  const [name, setName] = useState(group.name);
  const [changingPurpose, setChangingPurpose] = useState(false);
  const icon = group.icon ?? null;

  if (changingPurpose && onSetPurpose !== undefined) {
    return (
      <Sheet visible={visible} title={group.name} onCancel={() => setChangingPurpose(false)}>
        <PurposePicker
          current={icon}
          typeLabel="Group"
          heading="What are these devices?"
          onCancel={() => setChangingPurpose(false)}
          onPick={async (slug) => {
            const ok = await onSetPurpose(slug);
            if (ok) {
              // "Now a string lights" does not read: a group's label is often plural.
              notify?.(slug === null ? 'Back to the group mark' : `Shown as ${purposeLabel(slug).toLowerCase()}`);
              setChangingPurpose(false);
            }
            return ok;
          }}
        />
      </Sheet>
    );
  }

  return (
    <Sheet visible={visible} title={group.name} onCancel={onClose}>
      <Text style={[styles.sub, { color: t.muted }]}>{groupSummary(group, entities)}</Text>

      <View style={styles.members}>
        {group.members.map((id) => {
          const e = entities.find((x) => x.id === id);
          if (e === undefined) {
            return (
              <Text key={id} style={[styles.gone, { color: t.muted }]}>
                A device that is gone
              </Text>
            );
          }
          const sw = e.attrs.find((a) => a.name === 'on_off');
          const on = sw?.value === true;
          const label = stripRoomPrefix(e.name) || e.name;
          return (
            <View key={id} style={[styles.row, { borderColor: t.border }]}>
              {onOpenMember === undefined ? (
                <Text style={[styles.rowName, { color: t.text }]} numberOfLines={1}>{label}</Text>
              ) : (
                <Pressable
                  accessibilityRole="button"
                  accessibilityLabel={`Open ${label}`}
                  accessibilityHint="Everything about this device"
                  onPress={() => onOpenMember(e)}
                  style={styles.rowOpen}
                >
                  <Text style={[styles.rowName, { color: t.text }]} numberOfLines={1}>{label}</Text>
                  <Glyph name="chevronRight" size={14} color={t.muted} />
                </Pressable>
              )}
              <Pressable
                accessibilityRole="button"
                accessibilityLabel={`Turn ${label} ${on ? 'off' : 'on'}`}
                accessibilityState={{ selected: on }}
                onPress={() => onToggleMember(e, !on)}
                style={[styles.pill, { backgroundColor: on ? t.accent : t.fill }]}
              >
                <Text style={{ color: on ? t.onAccent : t.muted, fontSize: 12.5, fontWeight: '600' }}>
                  {on ? 'On' : 'Off'}
                </Text>
              </Pressable>
            </View>
          );
        })}
      </View>

      {onSetPurpose !== undefined && (
        <View style={[styles.rows, { borderTopColor: t.border, borderBottomColor: t.border }]}>
          <SheetRow
            label={icon ? `What it is: ${purposeLabel(icon)}` : 'Say what this group is'}
            a11y={icon ? `Change what ${group.name} is (now ${purposeLabel(icon)})` : `Say what ${group.name} is`}
            glyph={<Glyph name={groupIcon(group)} size={18} color={t.muted} />}
            onPress={() => setChangingPurpose(true)}
            last
          />
        </View>
      )}

      <Input
        label="Group name"
        value={name}
        onChangeText={setName}
        maxLength={15}
        placeholder="Lamps"
      />
      <View style={styles.actions}>
        <Button
          label="Rename"
          size="compact"
          kind="secondary"
          a11y="Rename group"
          disabled={name.trim() === '' || name === group.name}
          onPress={() => onRename(name.trim())}
        />
        <ConfirmDelete size="compact" label="Delete group" a11y="Delete group" onConfirm={onDelete} />
      </View>
    </Sheet>
  );
}

const styles = StyleSheet.create({
  sub: { fontSize: 12.5, fontWeight: '500', marginBottom: 8 },
  members: { gap: 6, marginBottom: 12 },
  row: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', borderWidth: 1, borderRadius: 14, paddingVertical: 10, paddingHorizontal: 12 },
  rowName: { fontSize: 13.5, fontWeight: '600', flexShrink: 1, minWidth: 0 },
  rowOpen: { flexDirection: 'row', alignItems: 'center', gap: 6, flex: 1, minWidth: 0 },
  rows: { borderTopWidth: StyleSheet.hairlineWidth, borderBottomWidth: StyleSheet.hairlineWidth, marginBottom: 12 },
  pill: { paddingVertical: 6, paddingHorizontal: 12, borderRadius: 999 },
  gone: { fontSize: 12.5, fontStyle: 'italic' },
  actions: { flexDirection: 'row', alignItems: 'center', gap: 10, marginTop: 10 },
});
