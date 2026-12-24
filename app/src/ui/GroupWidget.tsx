// A group as a tile in the room: the icon, the group's name, and how much of it
// is on. It behaves like a device's card — a tap switches the whole group, a long
// press opens it so a single member can be switched on its own.
import { Pressable, StyleSheet, Text, View, type StyleProp, type ViewStyle } from './kit';
import type { Entity, Group } from '../protocol/messages';
import { groupIcon, groupSummary, groupState } from '../model/groups';
import { Glyph } from './Glyph';
import { useTheme } from './theme';

export function GroupWidget({
  group,
  entities,
  onToggle,
  onOpen,
  cardStyle,
}: {
  group: Group;
  entities: Entity[];
  onToggle(): void;
  onOpen(): void;
  cardStyle?: StyleProp<ViewStyle>;
}) {
  const t = useTheme();
  const { on, total } = groupState(group, entities);
  // Lit when anything in the group is on — the same reading the tap acts on, so the
  // tile and what the tap does never disagree.
  const lit = on > 0;
  return (
    <View
      style={[
        styles.card,
        { backgroundColor: lit ? t.glowFill : t.card, borderColor: lit ? t.glowBorder : t.border, borderRadius: t.cardRadius },
        cardStyle,
      ]}
    >
      <Pressable
        accessibilityRole="button"
        accessibilityLabel={`Group ${group.name}`}
        accessibilityHint="Long press to see what is in it"
        accessibilityState={{ selected: lit }}
        onPress={onToggle}
        onLongPress={onOpen}
        style={styles.inner}
      >
        <View style={styles.head}>
          <View style={[styles.tile, { backgroundColor: lit ? t.accent : t.fill }]}>
            <Glyph name={groupIcon(group)} size={21} color={lit ? t.onAccent : t.muted} filled={lit} />
          </View>
          <Text style={[styles.count, { color: t.muted }]}>{total}</Text>
        </View>
        <Text style={[styles.name, { color: t.text }]} numberOfLines={1}>{group.name}</Text>
        <Text style={[styles.sub, { color: lit ? t.accentInk : t.muted }]} numberOfLines={1}>
          {groupSummary(group, entities)}
        </Text>
      </Pressable>
    </View>
  );
}

const styles = StyleSheet.create({
  card: { borderWidth: 1, padding: 12, overflow: 'hidden' },
  inner: { width: '100%', alignItems: 'flex-start', gap: 6 },
  head: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', alignSelf: 'stretch' },
  tile: { width: 44, height: 44, borderRadius: 14, alignItems: 'center', justifyContent: 'center' },
  count: { fontSize: 13, fontWeight: '600' },
  name: { fontSize: 14.5, fontWeight: '600' },
  sub: { fontSize: 12.5, fontWeight: '500' },
});
