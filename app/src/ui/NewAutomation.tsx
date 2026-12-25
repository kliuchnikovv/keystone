// The way into a new automation: recipes first, then the editor.
//
// An empty form is frightening and a list of greyed-out wishes is worse, so the screen
// opens with the scenarios THIS home can run, each saying what it is built from. Tapping
// one fills in everything that does not depend on a choice and opens the editor; where
// the choice is real (three lights, and only the person knows which one is by the door)
// the editor opens with the choice already in front of them, the likeliest first.

import { useState } from 'react';
import { Pressable, StyleSheet, Text, View } from 'react-native';
import { emptyAutomationDraft, type ActionDraft, type AttrOption, type AutomationDraft } from '../model/automation';
import { recipesFor, type Recipe } from '../model/recipes';
import type { Entity, Group, Scene } from '../protocol/messages';
import type { HomeState } from '../protocol/store';
import { AutomationBuilder, TRIGGER_KINDS } from './AutomationBuilder';
import { Glyph, type GlyphName } from './Glyph';
import { Button, Choice, ChipRow } from './controls';
import { Sheet, SheetRow } from './Sheet';
import { useTheme } from './theme';

export interface NewAutomationProps {
  entities: Entity[];
  scenes: Scene[];
  groups?: Group[];
  hasLocation: boolean;
  busy: boolean;
  onSubmit(op: string, args: Record<string, unknown>): Promise<boolean>;
  onCancel(): void;
  /** The whole home, when the screen has it: the recipes read it to know what is here. */
  home?: HomeState;
}

/** One recipe in the list: what it does, and what it is built from in this home. */
function RecipeRow({ icon, title, detail, onPress }: { icon: GlyphName; title: string; detail: string; onPress(): void }) {
  const t = useTheme();
  return (
    <Pressable
      accessibilityRole="button"
      accessibilityLabel={title}
      onPress={onPress}
      style={[styles.row, { backgroundColor: t.card, borderColor: t.border }]}
    >
      <Glyph name={icon} size={22} color={t.accentInk} />
      <View style={{ flex: 1 }}>
        <Text style={{ color: t.text, fontSize: 14, fontWeight: '600' }}>{title}</Text>
        <Text style={{ color: t.muted, fontSize: 11.5, marginTop: 2 }}>{detail}</Text>
      </View>
      <Text style={{ color: t.muted, fontSize: 16 }}>›</Text>
    </Pressable>
  );
}

export function NewAutomation({ entities, scenes, groups = [], hasLocation, busy, onSubmit, onCancel, home }: NewAutomationProps) {
  const t = useTheme();
  // null = the recipes; a draft = the editor, with that draft in it.
  const [draft, setDraft] = useState<AutomationDraft | null>(null);
  const [askingKind, setAskingKind] = useState(false);
  // The one choice a recipe could not make alone, shown over the filled-in editor.
  const [ask, setAsk] = useState<{ slot: number; candidates: AttrOption[] } | null>(null);
  // The editor keeps its own copy of the draft, so answering the recipe's question has
  // to hand it a fresh one: the answer comes before anything is typed, so nothing is lost.
  const [generation, setGeneration] = useState(0);

  const state: HomeState | null = home ?? null;
  const recipes: Recipe[] = state ? recipesFor(state) : [];

  const pick = (r: Recipe) => {
    if (!state) return;
    const built = r.build(state);
    if (!built) return;
    setDraft(built.draft);
    setAsk(built.ask);
    setGeneration((n) => n + 1);
  };

  /** The person answered the recipe's question: put that device in its step. */
  const answer = (o: AttrOption) => {
    const slot = ask?.slot ?? 0;
    setDraft((d) =>
      d
        ? {
            ...d,
            actions: d.actions.map((a: ActionDraft, i: number) => (i === slot ? { ...a, option: o } : a)),
          }
        : d,
    );
    setAsk(null);
    setGeneration((n) => n + 1);
  };

  if (draft) {
    return (
      <View>
        <AutomationBuilder
          key={generation}
          entities={entities}
          scenes={scenes}
          groups={groups}
          hasLocation={hasLocation}
          initial={draft}
          busy={busy}
          onSubmit={onSubmit}
          onCancel={onCancel}
        />
        <Sheet visible={ask !== null} title="Which one?" onCancel={() => setAsk(null)}>
          {(ask?.candidates ?? []).map((o, i) => (
            <SheetRow
              key={`${o.entity}:${o.attr}`}
              label={o.label.split(' · ')[0] ?? o.label}
              a11y={`Use ${o.label}`}
              last={i === (ask?.candidates.length ?? 0) - 1}
              onPress={() => answer(o)}
            />
          ))}
        </Sheet>
      </View>
    );
  }

  if (askingKind) {
    return (
      <View>
        <Text style={[styles.title, { color: t.text }]}>What starts it?</Text>
        <Text style={{ color: t.muted, fontSize: 12.5, marginTop: 4, marginBottom: 12 }}>
          A device that does something, a time of day, a date, or simply a wait.
        </Text>
        <ChipRow>
          <Choice
            label="When: what starts it"
            placeholder="Choose what starts it"
            options={TRIGGER_KINDS}
            selected={null}
            onSelect={(k) => setDraft(emptyAutomationDraft(k.kind))}
            keyOf={(k) => k.kind}
            textOf={(k) => `${k.icon} ${k.label}`}
            optionLabel={(k) => `Choose ${k.label}`}
          />
        </ChipRow>
        <View style={styles.buttons}>
          <Button kind="secondary" label="Cancel" onPress={onCancel} />
        </View>
      </View>
    );
  }

  return (
    <View>
      <Text style={[styles.title, { color: t.text }]}>What should happen?</Text>
      <Text style={{ color: t.muted, fontSize: 12.5, marginTop: 4, marginBottom: 12 }}>
        {recipes.length > 0
          ? 'These are what your devices can already do. Pick one and change what it says.'
          : 'Say when something happens and what happens then.'}
      </Text>
      {recipes.map((r) => (
        <RecipeRow key={r.id} icon={r.icon} title={r.title} detail={r.detail} onPress={() => pick(r)} />
      ))}
      <RecipeRow icon="pencil" title="Build it yourself" detail="Start from nothing." onPress={() => setAskingKind(true)} />
      <View style={styles.buttons}>
        <Button kind="secondary" label="Cancel" onPress={onCancel} />
      </View>
    </View>
  );
}

const styles = StyleSheet.create({
  title: { fontSize: 17, fontWeight: '700' },
  row: { flexDirection: 'row', alignItems: 'center', gap: 12, borderWidth: 1, borderRadius: 14, paddingHorizontal: 13, paddingVertical: 12, marginBottom: 8 },
  buttons: { flexDirection: 'row', justifyContent: 'flex-end', gap: 8, marginTop: 16 },
});
