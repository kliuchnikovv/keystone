// "What is plugged in here?" — the grid the person picks a device's purpose from.
//
// A smart socket looks the same whatever hangs off it, so the app lets the person
// say: this one is the kettle, that one is the Christmas lights. The choice is a
// slug the hub stores (core/entity_icons.hpp); here it is a picture and a word.
import { useState } from 'react';
import { Pressable, ScrollView, StyleSheet, Text, View } from './kit';
import {
  PURPOSE_CATEGORIES,
  purposesIn,
  searchPurposes,
  type Purpose,
  type PurposeCategory,
} from '../model/purposes';
import { Input } from './controls';
import { Glyph } from './Glyph';
import { useTheme } from './theme';

export interface PurposePickerProps {
  /** The slug the device has now, or null when it goes by its type. */
  current: string | null;
  /** Save the choice; null means "back to the icon of its type". True when the hub took it. */
  onPick(slug: string | null): Promise<boolean>;
  onCancel(): void;
  /** What the device would look like with no purpose of its own ("Plug", "Light"). */
  typeLabel: string;
  /** The line above the search box. A group is not plugged in anywhere, so it asks its own way. */
  heading?: string;
}

export function PurposePicker({
  current,
  onPick,
  onCancel,
  typeLabel,
  heading = 'What is plugged in here?',
}: PurposePickerProps) {
  const t = useTheme();
  const [query, setQuery] = useState('');
  const [busy, setBusy] = useState(false);

  const searching = query.trim() !== '';
  const found = searchPurposes(query);
  const groups: { title: PurposeCategory | null; items: Purpose[] }[] = searching
    ? [{ title: null, items: found }]
    : PURPOSE_CATEGORIES.map((c) => ({ title: c, items: purposesIn(c) }));

  const choose = async (slug: string | null) => {
    if (busy) return;
    setBusy(true);
    const ok = await onPick(slug);
    setBusy(false);
    if (ok) onCancel();
  };

  return (
    <View style={[styles.block, { borderTopColor: t.border }]}>
      <Text style={{ color: t.muted, fontSize: 13, marginBottom: 8 }}>{heading}</Text>
      <Input
        value={query}
        onChangeText={setQuery}
        placeholder="Search — kettle, lights, fan…"
        label="Search what this device is"
      />

      <ScrollView style={styles.scroll} keyboardShouldPersistTaps="handled" nestedScrollEnabled>
        {/* No purpose: the device goes back to the picture of its type. */}
        <View style={styles.grid}>
          <Tile
            label={`Default (${typeLabel})`}
            selected={current === null}
            busy={busy}
            onPress={() => choose(null)}
            icon={<Glyph name="chip" size={22} color={current === null ? t.accent : t.muted} />}
          />
        </View>

        {groups.map((g) => (
          <View key={g.title ?? 'found'}>
            {g.title !== null && g.items.length > 0 ? (
              <Text style={[styles.heading, { color: t.muted }]}>{g.title.toUpperCase()}</Text>
            ) : null}
            <View style={styles.grid}>
              {g.items.map((p) => (
                <Tile
                  key={p.slug}
                  label={p.label}
                  selected={current === p.slug}
                  busy={busy}
                  onPress={() => choose(p.slug)}
                  icon={<Glyph name={p.slug} size={22} color={current === p.slug ? t.accent : t.text} />}
                />
              ))}
            </View>
          </View>
        ))}

        {searching && found.length === 0 ? (
          <Text style={[styles.empty, { color: t.muted }]}>Nothing matches “{query.trim()}”.</Text>
        ) : null}
      </ScrollView>

      <Pressable
        accessibilityRole="button"
        accessibilityLabel="Cancel choosing what this is"
        onPress={onCancel}
        style={[styles.cancel, { borderColor: t.border, backgroundColor: t.fill }]}
      >
        <Text style={{ color: t.muted, fontSize: 13 }}>Cancel</Text>
      </Pressable>
    </View>
  );
}

function Tile({
  label,
  icon,
  selected,
  busy,
  onPress,
}: {
  label: string;
  icon: React.ReactNode;
  selected: boolean;
  busy: boolean;
  onPress(): void;
}) {
  const t = useTheme();
  return (
    <Pressable
      accessibilityRole="button"
      accessibilityState={{ selected, disabled: busy }}
      accessibilityLabel={selected ? `${label} (what it is now)` : label}
      disabled={busy}
      onPress={onPress}
      style={[
        styles.tile,
        {
          borderColor: selected ? t.accent : t.border,
          backgroundColor: selected ? t.accentSoft : t.fill,
          opacity: busy ? 0.6 : 1,
        },
      ]}
    >
      {icon}
      <Text numberOfLines={2} style={[styles.tileLabel, { color: selected ? t.accent : t.text }]}>
        {label}
      </Text>
    </Pressable>
  );
}

const styles = StyleSheet.create({
  block: { borderTopWidth: StyleSheet.hairlineWidth, paddingTop: 14, marginTop: 14 },
  scroll: { maxHeight: 280, marginTop: 10 },
  heading: { fontSize: 10.5, letterSpacing: 0.8, fontWeight: '600', marginTop: 12, marginBottom: 6 },
  grid: { flexDirection: 'row', flexWrap: 'wrap', gap: 8 },
  tile: {
    width: 82,
    paddingVertical: 10,
    paddingHorizontal: 4,
    borderWidth: 1,
    borderRadius: 14,
    alignItems: 'center',
    gap: 6,
  },
  tileLabel: { fontSize: 11, textAlign: 'center' },
  cancel: {
    alignSelf: 'flex-start',
    marginTop: 12,
    paddingVertical: 6,
    paddingHorizontal: 11,
    borderWidth: 1,
    borderRadius: 999,
  },
  empty: { fontSize: 12.5, marginTop: 12 },
});
