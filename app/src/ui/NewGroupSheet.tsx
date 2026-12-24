// Making a group: pick the devices that should act as one, give it a name.
//
// Only devices that switch on and off are offered — the hub refuses anything else,
// and offering a thermostat here would be offering a choice that cannot be taken.
import { useState } from 'react';
import { Pressable, StyleSheet, Text, View } from './kit';
import type { Entity } from '../protocol/messages';
import { primarySwitch } from '../model/devices';
import { stripRoomPrefix } from '../model/rooms';
import { Button, Input } from './controls';
import { Sheet } from './Sheet';
import { useTheme } from './theme';

/** How many devices one group holds — the hub's own limit (core::GroupTable). */
export const MAX_GROUP_MEMBERS = 8;

export function NewGroupSheet({
  entities,
  visible,
  nameless = false,
  onClose,
  onSave,
}: {
  entities: Entity[];
  visible: boolean;
  /** A group that belongs to a remote's key: nobody can see it, so it needs no name. */
  nameless?: boolean;
  onClose(): void;
  onSave(name: string, members: number[]): void;
}) {
  const t = useTheme();
  const [picked, setPicked] = useState<number[]>([]);
  const [name, setName] = useState('');
  const choices = entities.filter((e) => primarySwitch(e) !== undefined);
  const full = picked.length >= MAX_GROUP_MEMBERS;
  return (
    <Sheet visible={visible} title={nameless ? 'Which devices?' : 'New group'} onCancel={onClose}>
      <Text style={[styles.sub, { color: t.muted }]}>
        Pick the devices that should switch together.
      </Text>
      <View style={styles.list}>
        {choices.map((e) => {
          const on = picked.includes(e.id);
          const label = stripRoomPrefix(e.name) || e.name;
          return (
            <Pressable
              key={e.id}
              accessibilityRole="button"
              accessibilityLabel={`${on ? 'Remove' : 'Add'} ${label} ${on ? 'from' : 'to'} the group`}
              accessibilityState={{ selected: on, disabled: !on && full }}
              disabled={!on && full}
              onPress={() => setPicked((p) => (on ? p.filter((x) => x !== e.id) : [...p, e.id]))}
              style={[
                styles.row,
                { borderColor: on ? t.accent : t.border, backgroundColor: on ? t.glowFill : 'transparent', opacity: !on && full ? 0.4 : 1 },
              ]}
            >
              <Text style={[styles.rowName, { color: t.text }]} numberOfLines={1}>{label}</Text>
              {on && <Text style={{ color: t.accentInk, fontSize: 12.5, fontWeight: '700' }}>✓</Text>}
            </Pressable>
          );
        })}
      </View>
      {full && (
        <Text style={[styles.note, { color: t.muted }]}>
          A group holds up to {MAX_GROUP_MEMBERS} devices.
        </Text>
      )}
      {!nameless && (
        <Input label="Group name" value={name} onChangeText={setName} maxLength={15} placeholder="Lamps" />
      )}
      <View style={styles.actions}>
        <Button
          label="Save"
          a11y="Save group"
          size="compact"
          disabled={picked.length < 2 || (!nameless && name.trim() === '')}
          onPress={() => onSave(name.trim(), picked)}
        />
        <Button label="Cancel" kind="plain" size="compact" a11y="Cancel new group" onPress={onClose} />
      </View>
    </Sheet>
  );
}

const styles = StyleSheet.create({
  sub: { fontSize: 12.5, fontWeight: '500', marginBottom: 8 },
  list: { gap: 6, marginBottom: 10 },
  row: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', borderWidth: 1, borderRadius: 14, paddingVertical: 10, paddingHorizontal: 12 },
  rowName: { fontSize: 13.5, fontWeight: '600', flex: 1, minWidth: 0 },
  note: { fontSize: 11.5, marginBottom: 8 },
  actions: { flexDirection: 'row', alignItems: 'center', gap: 10, marginTop: 10 },
});
