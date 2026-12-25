// The way into a new automation or a new scene, from the «+» menu.
//
// There is one editor now: a person says when something happens and what happens then,
// and the model decides which of the hub's three tables that is. A scene is a different
// thing — a block of settings to reuse, not something that happens — so it keeps its
// own form.
import type { Commands } from '../hooks/useCommands';
import type { HomeState } from '../protocol/store';
import { SceneForm } from './AutomationForms';
import { NewAutomation } from './NewAutomation';

export type AutomationKind = 'automation' | 'scene';

export interface AutomationEditorProps {
  home: HomeState;
  commands: Commands;
  /** 'scene' opens the scene form; anything else opens the automation editor. */
  initial?: AutomationKind | null;
  onClose(): void;
}

export function AutomationEditor({ home, commands, initial = null, onClose }: AutomationEditorProps) {
  const submit =
    (op: string, done: string) =>
    async (args: Record<string, unknown>): Promise<boolean> => {
      const ok = (await commands.request(op, args)) !== null;
      if (ok) {
        commands.notify(done);
        onClose();
      }
      return ok;
    };

  if (initial === 'scene') {
    return (
      <SceneForm
        entities={home.entities}
        busy={commands.busy}
        onSubmit={submit('scene.put', 'Scene saved')}
        onCancel={onClose}
      />
    );
  }

  return (
    <NewAutomation
      home={home}
      entities={home.entities}
      scenes={home.scenes}
      groups={home.groups}
      hasLocation={!!home.hub?.location}
      busy={commands.busy}
      onSubmit={async (op, args) => {
        const ok = (await commands.request(op, args)) !== null;
        if (ok) {
          commands.notify('Automation saved');
          onClose();
        }
        return ok;
      }}
      onCancel={onClose}
    />
  );
}
