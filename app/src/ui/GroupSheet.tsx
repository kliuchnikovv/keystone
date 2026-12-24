// What is inside a group: every member with its own switch, so one lamp can be
// turned off without disturbing the rest, plus the group's name, its room, and
// the way to take it apart.
//
// A member the hub no longer has is shown as missing rather than hidden: the
// person put it in this group, and a group quietly shrinking is worse than one
// that says a device has gone.
import { useState } from 'react';
import { Pressable, StyleSheet, Text, View } from './kit';
import type { Entity, Group } from '../protocol/messages';
import { groupSummary } from '../model/groups';
import { stripRoomPrefix } from '../model/rooms';
import { Button, ConfirmDelete, Input } from './controls';
import { Sheet } from './Sheet';
import { useTheme } from './theme';

export function GroupSheet({
  group,
  entities,
  visible,
  onClose,
  onToggleMember,
  onRename,
  onDelete,
}: {
  group: Group;
  entities: Entity[];
  visible: boolean;
  onClose(): void;
  onToggleMember(entity: Entity, on: boolean): void;
  onRename(name: string): void;
  onDelete(): void;
}) {
  const t = useTheme();
  const [name, setName] = useState(group.name);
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
              <Text style={[styles.rowName, { color: t.text }]} numberOfLines={1}>{label}</Text>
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
  rowName: { fontSize: 13.5, fontWeight: '600', flex: 1, minWidth: 0 },
  pill: { paddingVertical: 6, paddingHorizontal: 12, borderRadius: 999 },
  gone: { fontSize: 12.5, fontStyle: 'italic' },
  actions: { flexDirection: 'row', alignItems: 'center', gap: 10, marginTop: 10 },
});
