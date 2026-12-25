import { useRef, useState } from 'react';
import { ScrollView, StyleSheet, Text, View } from 'react-native';
import { Platform } from 'react-native';
import { describeAutomation, describeScene, draftFromAutomation, formatCountdown, type AutomationDraft } from '../model/automation';
import type { Commands } from '../hooks/useCommands';
import { useCountdown } from '../hooks/useCountdown';
import type { HomeState } from '../protocol/store';
import { SceneEditor, SceneForm } from './AutomationForms';
import { NewAutomation } from './NewAutomation';
import { AutomationBuilder } from './AutomationBuilder';
import { Button, Chip, ChipRow, ConfirmDelete } from './controls';
import { ScreenHeader } from './ScreenHeader';
import { useTheme } from './theme';

type Section = 'automations' | 'scenes';

/** Which form is open. The id tells the forms apart: a late answer to one form
 * must not close another one that has been opened in the meantime. */
interface OpenForm {
  section: Section;
  id: number;
}

/**
 * The automations of the home, in one list.
 *
 * The hub keeps three kinds of them (rules, schedules, timers), but a person does not
 * think in kinds: they think "when this, do that". So they all stand in one list, each
 * row saying in words when it happens and what it does. Scenes are a different thing —
 * a reusable block of settings, not something that happens — so they keep their own
 * section.
 */
export function AutomationsScreen({ home, commands }: { home: HomeState; commands: Commands }) {
  const t = useTheme();
  const [section, setSection] = useState<Section>('automations');
  const [adding, setAdding] = useState<OpenForm | null>(null);
  const [editing, setEditing] = useState<string | null>(null); // the name of the scene being edited
  // The automation being changed, as a draft. Taken once, when the editor opens: the
  // snapshot keeps arriving, and a half-typed name must not be overwritten by it.
  const [changing, setChanging] = useState<AutomationDraft | null>(null);
  const lastId = useRef(0);
  const left = useCountdown(home.automations);

  const switchTo = (s: Section) => {
    setSection(s);
    setAdding(null);
    setEditing(null);
    setChanging(null);
  };
  const open = (s: Section) => {
    lastId.current += 1;
    setAdding({ section: s, id: lastId.current });
  };
  /** Close only the form that asked — another one may be open by now. */
  const close = (mine: OpenForm | null) =>
    setAdding((cur) => (cur && mine && cur.id === mine.id ? null : cur));

  // The model already decided which of the hub's three calls the new automation is,
  // so the screen only sends what it was given.
  const addAutomation = async (op: string, args: Record<string, unknown>) => {
    const mine = adding;
    const ok = (await commands.request(op, args)) !== null;
    if (ok) {
      close(mine);
      commands.notify('Automation saved');
    }
    return ok;
  };
  const addScene = async (args: Record<string, unknown>) => {
    const mine = adding;
    const ok = (await commands.request('scene.put', args)) !== null;
    if (ok) {
      close(mine);
      commands.notify('Scene saved');
    }
    return ok;
  };
  /** Save the automation being changed; the model says whether that is an add or a set. */
  const saveChange = async (op: string, args: Record<string, unknown>) => {
    const ok = (await commands.request(op, args)) !== null;
    if (ok) {
      setChanging(null);
      commands.notify('Automation saved');
    }
    return ok;
  };

  const empty = (text: string) => <Text style={{ color: t.muted, paddingVertical: 24, textAlign: 'center' }}>{text}</Text>;
  const card = (
    key: string,
    title: string,
    detail: string,
    onDelete: () => void,
    label: string,
    onEdit?: () => void,
    onApply?: () => void,
  ) => (
    <View key={key} accessibilityLabel={label} style={[styles.item, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius }]}>
      <View style={{ flex: 1 }}>
        <Text style={[styles.itemTitle, { color: t.text }]}>{title}</Text>
        <Text style={[styles.itemDetail, { color: t.muted }]}>{detail}</Text>
      </View>
      {onApply && <Button kind="plain" size="mini" label="Apply" a11y={`Apply ${label}`} onPress={onApply} />}
      {onEdit && <Button kind="plain" size="mini" label="Edit" a11y={`Edit ${label}`} onPress={onEdit} />}
      <ConfirmDelete size="mini" a11y={`Delete ${label}`} onConfirm={onDelete} />
    </View>
  );

  // One row per automation, whatever kind it is inside the hub. What it says is what
  // the hub knows: the name the person gave it, or — when they gave none — the sentence.
  const rows = home.automations.map((a) => {
    const d = describeAutomation(a, home.entities, { hasLocation: !!home.hub?.location }, home.groups);
    const live = a.kind === 'timer' ? `In ${formatCountdown(left(a))}` : d.when;
    return {
      key: `a${a.id}`,
      automation: a,
      title: a.name && a.name !== '' ? a.name : live,
      when: live,
      steps: d.steps,
      detail: d.extras.join(' · '),
      label: `automation ${a.name && a.name !== '' ? a.name : `#${a.id}`}`,
    };
  });

  return (
    <ScrollView contentContainerStyle={styles.page}>
      <ScreenHeader title="Automations" />
      <ChipRow>
        <Chip label={`Automations (${rows.length})`} a11y="All automations" selected={section === 'automations'} onPress={() => switchTo('automations')} />
        <Chip label={`Scenes (${home.scenes.length})`} a11y="Scenes" selected={section === 'scenes'} onPress={() => switchTo('scenes')} />
      </ChipRow>

      <View style={{ marginTop: 14 }}>
        {section === 'automations' && (
          <>
            {adding?.section === 'automations' ? (
              <NewAutomation
                home={home}
                entities={home.entities}
                groups={home.groups}
                scenes={home.scenes}
                hasLocation={!!home.hub?.location}
                busy={commands.busy}
                onSubmit={addAutomation}
                onCancel={() => setAdding(null)}
              />
            ) : (
              <Button label="Create automation" onPress={() => open('automations')} />
            )}
            <View style={{ marginTop: 12 }}>
              {rows.length === 0 && !adding && empty('No automations yet. One of them says when something happens and what happens then.')}
              {rows.map((r) => {
                if (changing && changing.id === r.automation.id) {
                  return (
                    <View key={`edit${r.key}`} style={{ marginBottom: 12 }}>
                      <AutomationBuilder
                        entities={home.entities}
                        scenes={home.scenes}
                        groups={home.groups}
                        hasLocation={!!home.hub?.location}
                        initial={changing}
                        busy={commands.busy}
                        onSubmit={saveChange}
                        onCancel={() => setChanging(null)}
                        onDelete={() => {
                          setChanging(null);
                          void commands.request('automation.del', { id: r.automation.id });
                        }}
                      />
                    </View>
                  );
                }
                const on = r.automation.enabled !== false;
                const switchable = r.automation.kind !== 'timer';
                return (
                  <View
                    key={r.key}
                    accessibilityLabel={r.label}
                    style={[styles.item, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius, opacity: on ? 1 : 0.55 }]}
                  >
                    <View style={{ flex: 1 }}>
                      <Text style={[styles.itemTitle, { color: t.text }]}>{r.title}</Text>
                      <Text style={[styles.itemWhen, { color: t.accentInk }]}>{r.when}</Text>
                      {r.steps.map((step, i) => (
                        <Text key={i} style={[styles.itemDetail, { color: t.muted }]}>{step}</Text>
                      ))}
                      {r.detail !== '' && <Text style={[styles.itemDetail, { color: t.muted }]}>{r.detail}</Text>}
                    </View>
                    {switchable && (
                      <Chip
                        label={on ? 'On' : 'Off'}
                        a11y={`Switch ${r.title} ${on ? 'off' : 'on'}`}
                        selected={on}
                        onPress={() => void commands.request('automation.enable', { id: r.automation.id, on: !on })}
                      />
                    )}
                    <Button
                      kind="plain"
                      size="mini"
                      label="Edit"
                      a11y={`Edit ${r.title}`}
                      onPress={() => { setAdding(null); setChanging(draftFromAutomation(r.automation, home.entities)); }}
                    />
                  </View>
                );
              })}
            </View>
          </>
        )}

        {section === 'scenes' && (
          <>
            {adding?.section === 'scenes' ? (
              <SceneForm entities={home.entities} busy={commands.busy} onSubmit={addScene} onCancel={() => setAdding(null)} />
            ) : (
              <Button label="Add scene" onPress={() => open('scenes')} />
            )}
            <View style={{ marginTop: 12 }}>
              {home.scenes.length === 0 && !adding && empty('No scenes. A scene sets several devices at once: "evening" = lamp on, plug off.')}
              {home.scenes.map((sc) => {
                if (editing === sc.name) {
                  return (
                    <SceneEditor
                      key={`edit${sc.name}`}
                      scene={sc}
                      entities={home.entities}
                      busy={commands.busy}
                      onSubmit={async (args) => {
                        const ok = (await commands.request('scene.put', args)) !== null;
                        if (ok) {
                          setEditing(null);
                          commands.notify('Scene saved');
                        }
                        return ok;
                      }}
                      onCancel={() => setEditing(null)}
                    />
                  );
                }
                const d = describeScene(sc, home.entities);
                return card(
                  `sc${sc.name}`,
                  d.title,
                  d.detail,
                  () => void commands.request('scene.del', { name: sc.name }),
                  `scene ${sc.name}`,
                  () => { setAdding(null); setEditing(sc.name); },
                  async () => {
                    const res = await commands.request('scene.apply', { name: sc.name });
                    if (res === null) return;
                    const sent = Number(res.sent ?? 0);
                    const skipped = Number(res.skipped ?? 0);
                    commands.notify(skipped > 0 ? `Scene '${sc.name}' applied: ${sent} sent, ${skipped} skipped` : `Scene '${sc.name}' applied`);
                  },
                );
              })}
            </View>
          </>
        )}
      </View>
    </ScrollView>
  );
}

const styles = StyleSheet.create({
  page: { padding: 16, paddingBottom: Platform.OS === 'ios' ? 110 : 98 },
  item: { flexDirection: 'row', alignItems: 'center', borderWidth: 1,
          paddingVertical: 12, paddingHorizontal: 13, marginBottom: 8, gap: 10 },
  itemTitle: { fontSize: 14, fontWeight: '600' },
  itemWhen: { fontSize: 11.5, fontWeight: '700', marginTop: 2 },
  itemDetail: { fontSize: 11.5, marginTop: 1 },
});
