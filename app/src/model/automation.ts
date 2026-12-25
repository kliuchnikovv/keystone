// Rules, schedules and timers as people read and write them: describing the hub's
// objects in words, and building `req` arguments from what a form collected. Pure
// functions, so the awkward parts (units, ranges, wording) are covered by tests.
import type {
  Action,
  Attr,
  Automation,
  AutomationAction,
  CmpOp,
  Days,
  Entity,
  Group,
  Scene,
  SceneAction,
  Value,
  ValueType,
  Weekday,
} from '../protocol/messages';
import { attrLabel, formatValue } from './format';
import { deviceTitle, primarySwitch } from './devices';
import { nameProblem } from './names';
import { sceneNameProblem } from './names';

// ---- wording -----------------------------------------------------------------------

export const COMPARISONS: { op: CmpOp; label: string }[] = [
  { op: 'any', label: 'changes' },
  { op: '==', label: 'is' },
  { op: '!=', label: 'is not' },
  { op: '>', label: 'is above' },
  { op: '>=', label: 'is at least' },
  { op: '<', label: 'is below' },
  { op: '<=', label: 'is at most' },
];

export function opText(op: CmpOp): string {
  return COMPARISONS.find((c) => c.op === op)?.label ?? op;
}

const DAY_NAMES: Record<Weekday, string> = { sun: 'Sun', mon: 'Mon', tue: 'Tue', wed: 'Wed', thu: 'Thu', fri: 'Fri', sat: 'Sat' };
export const WEEK: Weekday[] = ['mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun'];

export function describeDays(d: Days): string {
  if (d === 'daily') return 'Every day';
  if (d === 'weekdays') return 'Weekdays';
  if (d === 'weekends') return 'Weekends';
  return WEEK.filter((w) => d.includes(w)).map((w) => DAY_NAMES[w]).join(', ');
}

const MONTHS = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];

/** A real calendar date written YYYY-MM-DD (2000..2099, as the hub accepts). */
export function validDate(s: string): boolean {
  const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(s);
  if (!m) return false;
  const [y, mo, d] = [Number(m[1]), Number(m[2]), Number(m[3])];
  if (y < 2000 || y > 2099) return false;
  const t = new Date(Date.UTC(y, mo - 1, d));
  return t.getUTCFullYear() === y && t.getUTCMonth() === mo - 1 && t.getUTCDate() === d;
}

/** The phone's local date as YYYY-MM-DD (the hub's own day may differ by a time zone; it judges for real). */
export function localDate(now: Date = new Date()): string {
  const p = (n: number) => String(n).padStart(2, '0');
  return `${now.getFullYear()}-${p(now.getMonth() + 1)}-${p(now.getDate())}`;
}

/** "2026-10-20" → "20 Oct 2026". */
export function describeDate(s: string): string {
  if (!validDate(s)) return s;
  return `${Number(s.slice(8, 10))} ${MONTHS[Number(s.slice(5, 7)) - 1]} ${s.slice(0, 4)}`;
}

export function formatCountdown(seconds: number): string {
  if (seconds <= 0) return 'now';
  if (seconds < 90) return `${seconds} s`;
  const m = Math.round(seconds / 60);
  if (m < 90) return `${m} min`;
  const h = Math.floor(m / 60);
  const rest = m % 60;
  return rest === 0 ? `${h} h` : `${h} h ${rest} min`;
}

function entityName(entities: Entity[], id: number): string {
  const e = entities.find((x) => x.id === id);
  return e ? deviceTitle(e) : `device ${id}`;
}
function attrOf(entities: Entity[], entity: number, attr: number): Attr | undefined {
  return entities.find((e) => e.id === entity)?.attrs.find((a) => a.id === attr);
}
/** An attribute's value as a person reads it, given only the ids (the entity may be gone). */
function valueFor(entities: Entity[], entity: number, attr: number, v: Value): string {
  const a = attrOf(entities, entity, attr);
  return a ? formatValue({ name: a.name, value: v }) : String(v);
}
function attrName(entities: Entity[], entity: number, attr: number): string {
  const a = attrOf(entities, entity, attr);
  return a ? attrLabel(a.name).toLowerCase() : `attribute ${attr}`;
}

export function actionText(a: Action): string {
  return a === 'on' ? 'On' : a === 'off' ? 'Off' : 'Toggle';
}

// ---- presence: how a bool about people reads ----------------------------------------------

/**
 * The attributes that say whether someone is there, and how their two values read.
 *
 * "occupied == false" does not mean "left" — a motion sensor says the same thing
 * when someone walks past. So the wording stays honest: "nobody is there", never
 * "left". A rule that really means "has been empty for 15 minutes" needs the
 * `last_seen` attribute, which does not exist yet (docs/brain-backlog.md §1.1).
 */
const PRESENCE_VALUES: Record<string, { yes: string; no: string }> = {
  occupied: { yes: 'Someone is there', no: 'Nobody is there' },
  home: { yes: 'At home', no: 'Away' },
  contact: { yes: 'Closed', no: 'Open' },
};

/** How a value of a presence attribute reads: "Someone is there", or null for other attributes. */
export function presenceValueText(attrName: string, value: Value): string | null {
  const wording = PRESENCE_VALUES[attrName];
  if (!wording || typeof value !== 'boolean') return null;
  return value ? wording.yes : wording.no;
}

/** Is this attribute one of the ones that says whether someone is there? */
export function isPresenceAttr(attrName: string): boolean {
  return attrName in PRESENCE_VALUES;
}

/** What the app knows about the hub that changes how times read: sun-relative ones need its location. */
export interface TimeContext {
  hasLocation: boolean;
}

/** An automation in words: what starts it, what it does step by step, and the small print. */
export interface AutomationWords {
  when: string;
  steps: string[];
  extras: string[];
}

/** One step of an automation from the hub, in words. */
function stepText(s: AutomationAction, entities: Entity[], groups: Group[]): string {
  if (s.scene !== undefined) return `apply scene ${s.scene}`;
  if (s.group !== undefined) {
    const g = groups.find((x) => x.id === s.group);
    const act = s.action ?? 'toggle';
    return `turn ${g ? g.name : `group ${s.group}`} ${act === 'toggle' ? 'the other way' : act}`;
  }
  const entity = s.entity ?? 0;
  const attr = s.attr ?? 0;
  const target = attrOf(entities, entity, attr);
  const who = entityName(entities, entity);
  if (target?.name === 'on_off' || (target === undefined && typeof s.value === 'boolean')) {
    return `turn ${who} ${s.value ? 'on' : 'off'}`;
  }
  return `set ${who} ${attrName(entities, entity, attr)} to ${valueFor(entities, entity, attr, s.value ?? null)}`;
}

/**
 * An automation as a person reads it. One shape for all three kinds, because the
 * person does not know there are three: a rule says "When …", a schedule says the
 * time, a timer says how long it still has to wait.
 */
export function describeAutomation(
  a: Automation,
  entities: Entity[],
  ctx?: TimeContext,
  groups: Group[] = [],
): AutomationWords {
  const extras: string[] = [];
  let when: string;

  if (a.kind === 'rule' && a.when) {
    const w = a.when;
    const who = entityName(entities, w.entity);
    const what = attrName(entities, w.entity, w.attr);
    // A presence attribute carries its own wording: "the hall sensor sees someone"
    // reads better than "the hall sensor presence is occupied".
    const attr = attrOf(entities, w.entity, w.attr);
    const presence = attr !== undefined && isPresenceAttr(attr.name);
    when =
      w.op === 'any'
        ? `When ${who} ${what} changes`
        : presence
          ? `When ${who} ${presenceValueText(attr!.name, w.value ?? null) ?? String(w.value)}`
          : `When ${who} ${what} ${opText(w.op)} ${valueFor(entities, w.entity, w.attr, w.value ?? null)}`;
    if (a.between) extras.push(`between ${describeTimePoint(a.between.from)} and ${describeTimePoint(a.between.to)}`);
    if (a.and) {
      extras.push(
        `only while ${entityName(entities, a.and.entity)} ${attrName(entities, a.and.entity, a.and.attr)} ${opText(a.and.op)} ${valueFor(entities, a.and.entity, a.and.attr, a.and.value)}`,
      );
    }
    if (a.cooldown_s) extras.push(`at most once per ${formatCountdown(a.cooldown_s)}`);
  } else if (a.kind === 'schedule') {
    when = describeTimePoint(a.time ?? '');
    extras.push(a.days === 'once' ? `Once, ${a.date ? describeDate(a.date) : 'one day'}` : describeDays(a.days ?? 'daily'));
    // A sun-relative time cannot fire until the hub knows where it is; a clock time never waits.
    if (isSunPoint(a.time ?? '') && ctx !== undefined && !ctx.hasLocation) {
      extras.push("waiting for the hub's location");
    }
  } else {
    when = `In ${formatCountdown(a.left_s ?? 0)}`;
  }

  // A timer's own wait is already in "In 10 min": its first step does not repeat it.
  const skipFirstWait = a.kind === 'timer';
  const steps = a.then.map((s, i) => {
    const tail = stepText(s, entities, groups);
    const after = s.after ?? 0;
    return after > 0 && !(skipFirstWait && i === 0) ? `${formatCountdown(after)} later, ${tail}` : tail;
  });

  return { when, steps, extras };
}

/** "plug1 off · lamp brightness 50 %": what applying the scene does. */
export function describeScene(sc: Scene, entities: Entity[]): { title: string; detail: string } {
  const parts = sc.actions.map((a) => {
    const target = attrOf(entities, a.entity, a.attr);
    const who = entityName(entities, a.entity);
    return target?.name === 'on_off' ? `${who} ${a.value ? 'on' : 'off'}` : `${who} ${attrName(entities, a.entity, a.attr)} ${valueFor(entities, a.entity, a.attr, a.value)}`;
  });
  return { title: sc.name, detail: parts.join(' · ') };
}


// ---- one draft for every kind of automation ------------------------------------------------
//
// A person wants one thing: "when this happens, do these things". The hub keeps that in
// three tables (a rule, a schedule, a timer) under one number, and takes one call for all
// three. So the draft carries the "when" as a kind, the "what" as a LIST of steps, and the
// request builder sends `automation.add` or `automation.set` — nothing here picks a table.

/** What a rule looks at: a device, one of its attributes, and a comparison. */
export interface ConditionDraft {
  option: AttrOption | null;
  op: CmpOp;
  /** The value as it is typed (in the person's units), not yet parsed. */
  value: string;
}

/** One step: set an attribute, apply a scene, or switch a group — after its own wait. */
export interface ActionDraft {
  option: AttrOption | null;
  /** The value as it is typed, not yet parsed. For a group: on, off or toggle. */
  value: string;
  /** Set to apply a scene instead of setting an attribute. */
  scene?: string | null;
  /** Set to switch a whole group instead of one device. */
  group?: number | null;
  /** How long after the automation starts this step happens, in seconds. 0 = at once. */
  after: number;
}

export const EMPTY_CONDITION: ConditionDraft = { option: null, op: '==', value: '' };

/**
 * How many extra conditions the hub can store. One today (`and` in `automation.add`).
 * The editor may hold more in the draft, but it must not promise more than the hub
 * can keep.
 */
export const MAX_EXTRA_CONDITIONS = 1;

/** How many steps one automation can hold (core::kMaxActions). */
export const MAX_ACTIONS = 8;

/** The longest a step can wait: a week (core::kMaxActionDelayS). */
export const MAX_AFTER_S = 604800;

export type TriggerKind = 'device' | 'timeOfDay' | 'date' | 'delay';

export interface AutomationDraft {
  /** The hub's number, when this is an automation being edited; null for a new one. */
  id: number | null;
  /** What the person calls it. Empty means "name it for me". */
  name: string;
  enabled: boolean;

  kind: TriggerKind;

  /** WHEN — what starts it (kind 'device'). */
  trigger: ConditionDraft | null;
  /** AND — extra conditions that must hold too (kind 'device' only). */
  conditions: ConditionDraft[];
  /** Only between these times (kind 'device' only). */
  window: { from: string; to: string } | null;
  /** At most once per this many seconds (kind 'device' only). */
  cooldown_s: number | null;

  /** When it happens: "22:00" or "sunset+30" (kinds 'timeOfDay' and 'date'). */
  time: string;
  /** Which days it happens on (kind 'timeOfDay'). */
  days: Days;
  /** The one day it happens on, YYYY-MM-DD (kind 'date'). */
  date: string | null;

  /** WHAT — the steps, in order. Each carries its own wait. */
  actions: ActionDraft[];
}

/** An empty draft of one kind: the fields every kind has, and nothing filled in. */
export function emptyAutomationDraft(kind: TriggerKind): AutomationDraft {
  return {
    id: null,
    name: '',
    enabled: true,
    kind,
    trigger: null,
    conditions: [],
    window: null,
    cooldown_s: null,
    time: '',
    days: 'daily',
    date: null,
    actions: [],
  };
}

/** An empty step, waiting this long. */
export function emptyAction(after = 0): ActionDraft {
  return { option: null, value: '', scene: null, after };
}

export function opsFor(option: AttrOption | null): CmpOp[] {
  if (!option) return COMPARISONS.map((c) => c.op);
  // A boolean has nothing to order: only "is" / "is not" (and "changed" for the trigger).
  if (option.vt === 'bool') return ['any', '==', '!='];
  // "changed" only reads for the trigger, not for an extra condition.
  return COMPARISONS.map((c) => c.op).filter((op) => op !== 'any');
}

/** The value of a condition, as it reads in a sentence: "Someone is there" for presence. */
function conditionValueText(option: AttrOption | null, value: string): string {
  if (!option) return value;
  if (option.vt === 'bool') {
    const t = value.trim().toLowerCase();
    if (t === 'on' || t === 'true') return presenceValueText(option.name, true) ?? 'On';
    if (t === 'off' || t === 'false') return presenceValueText(option.name, false) ?? 'Off';
    return value;
  }
  return value;
}

/** What one step does, in words: "turn plug1 off", "set lamp Brightness to 80". */
export function actionTail(action: ActionDraft | null, groups: Group[] = []): string {
  if (!action) return 'then …';
  if (action.scene) return `apply scene ${action.scene}`;
  if (action.group != null) {
    const g = groups.find((x) => x.id === action.group);
    const what = action.value.trim().toLowerCase();
    return `turn ${g ? g.name : `group ${action.group}`} ${what === 'toggle' ? 'the other way' : what || '…'}`;
  }
  if (!action.option) return 'then …';
  const who = action.option.label.split(' · ')[0];
  const what = action.option.label.split(' · ')[1] ?? '';
  if (action.option.vt === 'bool') {
    const v = action.value.trim().toLowerCase();
    // An unset value is not "off" — say that it is still missing.
    if (v !== 'on' && v !== 'off') return `set ${who} ${what} to …`;
    return `turn ${who} ${v}`;
  }
  const val = action.value.trim();
  return `set ${who} ${what} to ${val || '…'}`.replace(/\s+/g, ' ').trim();
}

export type AutomationOp = 'automation.add' | 'automation.set';
export type AutomationRequest = Parsed<{ op: AutomationOp; args: Record<string, unknown> }>;

/** One condition as the hub wants it: {entity, attr, op, value}. */
function draftCondition(c: ConditionDraft, label: string, allowAny: boolean): Built {
  if (!c.option) return { ok: false, error: `${label}: pick what to look at` };
  if (c.op === 'any') {
    if (!allowAny) return { ok: false, error: `${label}: pick a comparison` };
    return { ok: true, value: { entity: c.option.entity, attr: c.option.attr, op: 'any' } };
  }
  const v = parseInput(c.option.name, c.option.vt, c.value);
  if (!v.ok) return { ok: false, error: `${label}: ${v.error}` };
  return { ok: true, value: { entity: c.option.entity, attr: c.option.attr, op: c.op, value: v.value } };
}

/** One step as the hub wants it: a device, a scene or a group, plus its wait. */
function stepArgs(a: ActionDraft, n: number, needsWait: boolean): Built {
  const where = n === 0 ? 'Then' : `Step ${n + 1}`;
  if (needsWait && a.after <= 0) {
    return { ok: false, error: `${where}: say how long to wait before it happens` };
  }
  if (!Number.isInteger(a.after) || a.after < 0 || a.after > MAX_AFTER_S) {
    return { ok: false, error: `${where}: the wait is between nothing and a week` };
  }
  const after = a.after > 0 ? { after: a.after } : {};

  if (a.scene !== undefined && a.scene !== null) {
    // An empty name means a scene is wanted, but none is chosen yet.
    if (a.scene === '') return { ok: false, error: `${where}: pick a scene` };
    return { ok: true, value: { scene: a.scene, ...after } };
  }
  if (a.group != null) {
    const act = a.value.trim().toLowerCase();
    if (act !== 'on' && act !== 'off' && act !== 'toggle') {
      return { ok: false, error: `${where}: a group goes on, off or the other way` };
    }
    return { ok: true, value: { group: a.group, action: act, ...after } };
  }
  if (!a.option) return { ok: false, error: `${where}: Pick a device` };
  const v = parseInput(a.option.name, a.option.vt, a.value);
  if (!v.ok) return { ok: false, error: `${where}: ${v.error}` };
  return { ok: true, value: { entity: a.option.entity, attr: a.option.attr, value: v.value, ...after } };
}

/**
 * The draft as the hub wants it. The kind decides which fields travel: a rule's
 * condition or window can never ride along with a schedule, where the hub has no
 * place for it. A draft that already has a number is an edit, not a new automation.
 */
export function automationRequest(d: AutomationDraft): AutomationRequest {
  const args: Record<string, unknown> = {};
  if (d.id !== null) args.id = d.id;
  if (d.name.trim() !== '') {
    // The hub's own rule (core::app::valid_entity_name, mirrored by nameProblem). The
    // field caps the length, but a name can also come from a recipe or a paste, and a
    // refusal from the hub says `bad_args` and names nothing.
    const why = nameProblem(d.name.trim());
    if (why) return { ok: false, error: `Name: ${why.charAt(0).toLowerCase()}${why.slice(1)}` };
    args.name = d.name.trim();
  }
  if (!d.enabled) args.enabled = false;

  if (d.kind === 'device') {
    if (!d.trigger) return { ok: false, error: 'When: pick what starts the automation' };
    const when = draftCondition(d.trigger, 'When', true);
    if (!when.ok) return { ok: false, error: when.error };
    args.when = when.value;

    if (d.conditions.length > MAX_EXTRA_CONDITIONS) {
      return { ok: false, error: `The hub keeps ${MAX_EXTRA_CONDITIONS} extra condition. Remove one.` };
    }
    for (const c of d.conditions) {
      const and = draftCondition(c, 'Only while', false);
      if (!and.ok) return { ok: false, error: and.error };
      args.and = and.value;
    }
    if (d.window) {
      if (!validTimePoint(d.window.from) || !validTimePoint(d.window.to)) {
        return { ok: false, error: 'Between: times must look like 18:00, sunset or sunset+30' };
      }
      if (d.window.from === d.window.to) return { ok: false, error: 'Between: start and end must differ' };
      args.between = { from: d.window.from, to: d.window.to };
    }
    if (d.cooldown_s !== null) {
      const s = d.cooldown_s;
      if (!Number.isInteger(s) || s < 1 || s > 65535) {
        return { ok: false, error: 'At most once per: 1 second to 18 hours' };
      }
      args.cooldown_s = s;
    }
  } else if (d.kind === 'timeOfDay' || d.kind === 'date') {
    if (!validTimePoint(d.time)) {
      return { ok: false, error: 'Pick a time, like 22:00, sunset or sunset+30' };
    }
    args.time = d.time;
    if (d.kind === 'date') {
      if (!d.date || !validDate(d.date)) return { ok: false, error: 'Pick a date' };
      if (d.date < localDate()) return { ok: false, error: 'That date has passed' };
      args.date = d.date;
    } else {
      if (Array.isArray(d.days) && d.days.length === 0) return { ok: false, error: 'Pick at least one day' };
      args.days = d.days;
    }
  }

  // A timer has nothing to start it but its own wait, so every step must have one.
  const needsWait = d.kind === 'delay';
  if (d.actions.length === 0) return { ok: false, error: 'Add what should happen' };
  if (d.actions.length > MAX_ACTIONS) {
    return { ok: false, error: `An automation holds up to eight steps. Remove one.` };
  }
  const then: Record<string, unknown>[] = [];
  for (let i = 0; i < d.actions.length; i++) {
    const s = stepArgs(d.actions[i]!, i, needsWait);
    if (!s.ok) return { ok: false, error: s.error };
    then.push(s.value as Record<string, unknown>);
  }
  args.then = then;

  return { ok: true, value: { op: d.id === null ? 'automation.add' : 'automation.set', args } };
}

/** What starts the automation, in words: "When …", "22:00", "In 10 min". */
function whenText(d: AutomationDraft): string {
  if (d.kind === 'device') {
    const trig = d.trigger;
    const o = trig?.option ?? null;
    if (!trig || !o) return 'When …';
    const who = o.label.split(' · ')[0];
    const what = o.label.split(' · ')[1] ?? '';
    // A presence attribute says it all in its value: "the hall sensor sees someone"
    // reads better than "the hall sensor presence is someone is there".
    const presence = isPresenceAttr(o.name);
    const cmp = trig.op === 'any' ? 'changes' : opText(trig.op);
    const val = trig.op === 'any' ? '' : ` ${conditionValueText(o, trig.value)}`;
    const subject = presence ? who : `${who} ${what}`;
    const middle = presence && trig.op !== 'any' ? '' : ` ${cmp}`;
    return `When ${subject}${middle}${val}`.replace(/\s+/g, ' ').trim();
  }
  if (d.kind === 'delay') {
    const first = d.actions[0]?.after ?? 0;
    return first > 0 ? `In ${formatCountdown(first)}` : 'In … min';
  }
  if (d.kind === 'date') {
    return d.date && validDate(d.date) ? `Once, ${describeDate(d.date)} at ${d.time || '…'}` : 'Once, … at …';
  }
  const days = Array.isArray(d.days) && d.days.length === 0 ? 'On … days' : describeDays(d.days);
  const time = d.time ? (isSunPoint(d.time) ? describeTimePoint(d.time) : d.time) : '…';
  return isSunPoint(d.time) ? `${days} ${time}` : `${days} at ${time}`;
}

/**
 * The whole automation as one sentence: "When the hall sensor sees someone → turn the
 * lamp on → 30 min later, turn it off". This is what the person reads while editing,
 * so it has to be right even when the automation is half-built.
 */
export function automationToSentence(d: AutomationDraft, groups: Group[] = []): string {
  const parts: string[] = [whenText(d)];
  for (const c of d.conditions) {
    if (!c.option) continue;
    const who = c.option.label.split(' · ')[0];
    const what = c.option.label.split(' · ')[1] ?? '';
    const presence = isPresenceAttr(c.option.name);
    const subject = presence ? who : `${who} ${what}`;
    const middle = presence ? '' : ` ${opText(c.op)}`;
    parts.push(`only while ${subject}${middle} ${conditionValueText(c.option, c.value)}`.replace(/\s+/g, ' ').trim());
  }
  if (d.actions.length === 0) parts.push('then …');
  // A timer's own wait is already in "In 10 min", so its first step does not repeat it.
  const skipFirstWait = d.kind === 'delay';
  d.actions.forEach((a, i) => {
    const tail = actionTail(a, groups);
    const wait = a.after > 0 && !(skipFirstWait && i === 0) ? `${formatCountdown(a.after)} later, ` : '';
    parts.push(`${wait}${tail}`);
  });
  if (d.window) parts.push(`between ${describeTimePoint(d.window.from)} and ${describeTimePoint(d.window.to)}`);
  if (d.cooldown_s) parts.push(`at most once per ${formatCountdown(d.cooldown_s)}`);
  return parts.join(' → ');
}

/**
 * A name for an automation the person did not name. Short, and about what it does —
 * the hub keeps 15 characters, so it names the first device and the time, not the
 * whole sentence. Empty when the draft says too little to name.
 */
export function suggestName(d: AutomationDraft, groups: Group[] = []): string {
  const first = d.actions[0];
  let who = '';
  if (first?.scene) who = first.scene;
  else if (first?.group != null) who = groups.find((g) => g.id === first.group)?.name ?? '';
  else if (first?.option) who = first.option.label.split(' · ')[0] ?? '';
  if (!who) return '';
  let tail = '';
  if ((d.kind === 'timeOfDay' || d.kind === 'date') && d.time) tail = ` at ${d.time}`;
  else if (d.kind === 'delay' && (first?.after ?? 0) > 0) tail = ` in ${formatCountdown(first!.after)}`;
  return clip(`${who}${tail}`, 15);
}

/** Cut a name to what the hub keeps, on a word boundary when one is near the end. */
function clip(s: string, n: number): string {
  const t = s.trim();
  if ([...t].length <= n) return t;
  const cut = [...t].slice(0, n).join('');
  const space = cut.lastIndexOf(' ');
  return (space > n - 6 ? cut.slice(0, space) : cut).trim();
}

/** Which kind of trigger an automation from the hub has. */
function kindOf(a: Automation): TriggerKind {
  if (a.kind === 'rule') return 'device';
  if (a.kind === 'timer') return 'delay';
  return a.days === 'once' ? 'date' : 'timeOfDay';
}

/** One step from the hub, as the editor holds it. */
function actionDraftOf(s: AutomationAction, entities: Entity[]): ActionDraft {
  const after = s.after ?? 0;
  if (s.scene !== undefined) return { option: null, value: '', scene: s.scene, after };
  if (s.group !== undefined) return { option: null, value: s.action ?? 'toggle', scene: null, group: s.group, after };
  const option = attrOptions(entities).find((o) => o.entity === s.entity && o.attr === s.attr) ?? null;
  const value = option ? inputText(option.name, option.vt, s.value ?? null) : '';
  return { option, value, scene: null, after };
}

/** One condition from the hub, as the editor holds it. */
function conditionDraftOf(
  c: { entity: number; attr: number; op: CmpOp; value?: Value } | undefined,
  entities: Entity[],
): ConditionDraft | null {
  if (!c) return null;
  const option = attrOptions(entities).find((o) => o.entity === c.entity && o.attr === c.attr) ?? null;
  const value = option && c.value !== undefined ? inputText(option.name, option.vt, c.value) : '';
  return { option, op: c.op, value };
}

/**
 * An automation from the hub, back as a draft the editor can change. Everything the
 * hub knows about it travels: its number, its name, its switch, and every step with
 * its own wait — so saving an automation nobody edited sends it back unchanged.
 */
export function draftFromAutomation(a: Automation, entities: Entity[]): AutomationDraft {
  const kind = kindOf(a);
  const d = emptyAutomationDraft(kind);
  d.id = a.id;
  d.name = a.name ?? '';
  d.enabled = a.enabled ?? true;
  d.actions = a.then.map((s) => actionDraftOf(s, entities));
  if (kind === 'device') {
    d.trigger = conditionDraftOf(a.when, entities);
    const and = conditionDraftOf(a.and, entities);
    d.conditions = and ? [and] : [];
    d.window = a.between ? { from: a.between.from, to: a.between.to } : null;
    d.cooldown_s = a.cooldown_s ?? null;
  } else if (kind === 'timeOfDay' || kind === 'date') {
    d.time = a.time ?? '';
    if (kind === 'date') d.date = a.date ?? null;
    else d.days = (a.days === 'once' ? 'daily' : a.days) ?? 'daily';
  }
  return d;
}

// ---- what can be picked ------------------------------------------------------------

export interface AttrOption {
  entity: number;
  attr: number;
  /** "Lamp · Brightness" */
  label: string;
  name: string;
  vt: ValueType;
  writable: boolean;
}

/** Attributes of devices a rule can look at or set. xy colour has no form input, so it is left out. */
export function attrOptions(entities: Entity[], opts: { writable?: boolean } = {}): AttrOption[] {
  const out: AttrOption[] = [];
  for (const e of entities) {
    for (const a of e.attrs) {
      const writable = a.flags.includes('w');
      if (a.vt === 'xy' || (opts.writable && !writable)) continue;
      out.push({ entity: e.id, attr: a.id, label: `${deviceTitle(e)} · ${attrLabel(a.name)}`, name: a.name, vt: a.vt, writable });
    }
  }
  return out.sort((a, b) => a.label.localeCompare(b.label));
}

/** Devices with a writable on/off: what schedules and timers can drive. */
export function switchTargets(entities: Entity[]): Entity[] {
  return entities.filter((e) => primarySwitch(e) !== undefined);
}

// ---- values typed into forms ---------------------------------------------------------

/** What the user types vs what goes on the wire: brightness in percent, temperature in °C. */
const SCALES: Record<string, { unit: string; toWire: (n: number) => number; fromWire: (n: number) => number }> = {
  brightness: { unit: '%', toWire: (n) => Math.round((n / 100) * 254), fromWire: (n) => Math.round((n / 254) * 100) },
  temperature: { unit: '°C', toWire: (n) => Math.round(n * 10), fromWire: (n) => n / 10 },
  setpoint: { unit: '°C', toWire: (n) => Math.round(n * 10), fromWire: (n) => n / 10 },
  humidity: { unit: '%', toWire: (n) => Math.round(n * 10), fromWire: (n) => n / 10 },
  illuminance: { unit: 'lx', toWire: (n) => n, fromWire: (n) => n },
  battery: { unit: '%', toWire: (n) => n, fromWire: (n) => n },
  color_temp: { unit: 'mireds', toWire: (n) => n, fromWire: (n) => n },
  power_w: { unit: 'W', toWire: (n) => n, fromWire: (n) => n },
  energy_wh: { unit: 'Wh', toWire: (n) => n, fromWire: (n) => n },
};

export function inputUnit(name: string): string {
  return SCALES[name]?.unit ?? '';
}

const RANGES: Partial<Record<ValueType, [number, number]>> = {
  u8: [0, 255],
  enum8: [0, 255],
  i16: [-32768, 32767],
  u16: [0, 65535],
  u32: [0, 0xffffffff],
};

export type Parsed<T> = { ok: true; value: T } | { ok: false; error: string };

/** Text typed for an attribute (or "on"/"off" for a bool) to its wire value, with range checks. */
export function parseInput(name: string, vt: ValueType, text: string): Parsed<Value> {
  const t = text.trim().toLowerCase();
  if (vt === 'bool') {
    if (t === 'on' || t === 'true') return { ok: true, value: true };
    if (t === 'off' || t === 'false') return { ok: true, value: false };
    return { ok: false, error: 'Choose on or off' };
  }
  if (t === '' || !/^-?\d+(\.\d+)?$/.test(t)) return { ok: false, error: 'Enter a number' };
  const n = Number(t);
  const scale = SCALES[name];
  const wire = scale ? scale.toWire(n) : n;
  if (vt === 'f32') return { ok: true, value: wire };
  if (!Number.isInteger(wire)) return { ok: false, error: 'Enter a whole number' };
  const range = RANGES[vt];
  if (range && (wire < range[0] || wire > range[1])) {
    return { ok: false, error: scale ? `Out of range for this device (${scale.fromWire(range[0])}…${scale.fromWire(range[1])} ${scale.unit})` : `Out of range (${range[0]}…${range[1]})` };
  }
  return { ok: true, value: wire };
}

// ---- forms -> request arguments -------------------------------------------------------

export function validTime(t: string): boolean {
  return /^([01]\d|2[0-3]):[0-5]\d$/.test(t);
}

// ---- sun-relative times ("sunset+30") -----------------------------------------------------------

export const MAX_SUN_OFFSET_MIN = 180;
const SUN_RE = /^(sunrise|sunset)(?:([+-])(\d{1,3}))?$/;

/** A time the hub accepts: "HH:MM", or sunrise / sunset with an optional signed offset in minutes. */
export function validTimePoint(t: string): boolean {
  if (validTime(t)) return true;
  const m = SUN_RE.exec(t);
  return m !== null && (m[3] === undefined || Number(m[3]) <= MAX_SUN_OFFSET_MIN);
}

export function isSunPoint(t: string): boolean {
  return validTimePoint(t) && !validTime(t);
}

/** "sunset+30" → "30 min after sunset"; "22:00" stays "22:00". */
export function describeTimePoint(t: string): string {
  const m = SUN_RE.exec(t);
  if (!m) return t;
  const [, sun, sign, n] = m;
  if (n === undefined || Number(n) === 0) return `at ${sun}`;
  return `${Number(n)} min ${sign === '-' ? 'before' : 'after'} ${sun}`;
}

export type Built = Parsed<Record<string, unknown>>;

export interface ScheduleForm {
  time: string;
  days: Days;
  entity: number | null;
  action: Action;
  /** Set to apply a scene instead of switching `entity`. */
  scene?: string | null;
  /** YYYY-MM-DD: run once on that day instead of on `days`. */
  date?: string | null;
  /** The phone's local date (YYYY-MM-DD) to refuse a past `date` against; defaults to now. */
  today?: string;
}
export function scheduleRequest(f: ScheduleForm): Built {
  if (!validTimePoint(f.time)) return { ok: false, error: 'Time must look like 07:30, sunset or sunset+30' };
  let when: Record<string, unknown>;
  if (f.date !== undefined && f.date !== null) {
    if (!validDate(f.date)) return { ok: false, error: 'Date must look like 2026-10-20' };
    if (f.date < (f.today ?? localDate())) return { ok: false, error: 'That date has already passed' };
    when = { time: f.time, date: f.date };
  } else {
    if (Array.isArray(f.days) && f.days.length === 0) return { ok: false, error: 'Pick at least one day' };
    when = { time: f.time, days: f.days };
  }
  if (f.scene) return { ok: true, value: { ...when, scene: f.scene } };
  if (f.entity === null) return { ok: false, error: 'Pick a device' };
  return { ok: true, value: { ...when, entity: f.entity, action: f.action } };
}

export interface TimerForm {
  entity: number | null;
  action: Action;
  minutes: string;
  scene?: string | null;
}
export function timerRequest(f: TimerForm): Built {
  if (!f.scene && f.entity === null) return { ok: false, error: 'Pick a device' };
  const m = Number(f.minutes);
  if (!/^\d+(\.\d+)?$/.test(f.minutes.trim()) || m <= 0) return { ok: false, error: 'Enter how many minutes' };
  const seconds = Math.round(m * 60);
  if (seconds > 7 * 24 * 3600) return { ok: false, error: 'At most 7 days' };
  if (f.scene) return { ok: true, value: { scene: f.scene, delay_s: seconds } };
  return { ok: true, value: { entity: f.entity, action: f.action, delay_s: seconds } };
}

export interface ConditionForm {
  option: AttrOption | null;
  op: CmpOp;
  value: string;
}
export interface RuleForm {
  when: ConditionForm;
  then: { option: AttrOption | null; value: string; scene?: string | null };
  between: { from: string; to: string } | null;
  and: ConditionForm | null;
  cooldown: string;
}

function condition(label: string, c: ConditionForm, allowAny: boolean): Parsed<Record<string, unknown>> {
  if (!c.option) return { ok: false, error: `${label}: pick what to look at` };
  if (c.op === 'any') {
    return allowAny ? { ok: true, value: { entity: c.option.entity, attr: c.option.attr, op: 'any' } } : { ok: false, error: `${label}: pick a comparison` };
  }
  const v = parseInput(c.option.name, c.option.vt, c.value);
  if (!v.ok) return { ok: false, error: `${label}: ${v.error}` };
  return { ok: true, value: { entity: c.option.entity, attr: c.option.attr, op: c.op, value: v.value } };
}

export function ruleRequest(f: RuleForm): Built {
  const when = condition('When', f.when, true);
  if (!when.ok) return when;
  let thenArgs: Record<string, unknown>;
  if (f.then.scene) {
    thenArgs = { scene: f.then.scene };
  } else {
    if (!f.then.option) return { ok: false, error: 'Then: pick what to set' };
    const then = parseInput(f.then.option.name, f.then.option.vt, f.then.value);
    if (!then.ok) return { ok: false, error: `Then: ${then.error}` };
    thenArgs = { entity: f.then.option.entity, attr: f.then.option.attr, value: then.value };
  }
  const args: Record<string, unknown> = { when: when.value, then: thenArgs };
  if (f.between) {
    if (!validTimePoint(f.between.from) || !validTimePoint(f.between.to)) {
      return { ok: false, error: 'Between: times must look like 18:00, sunset or sunset+30' };
    }
    if (f.between.from === f.between.to) return { ok: false, error: 'Between: start and end must differ' };
    args.between = { from: f.between.from, to: f.between.to };
  }
  if (f.and) {
    const and = condition('Only while', f.and, false);
    if (!and.ok) return and;
    args.and = and.value;
  }
  const cd = f.cooldown.trim();
  if (cd !== '') {
    // The protocol counts in seconds; the hub accepts 1..65535.
    const s = Number(cd);
    if (!/^\d+$/.test(cd) || !Number.isInteger(s) || s < 1 || s > 65535) {
      return { ok: false, error: 'At most once per: 1 second to 18 hours' };
    }
    args.cooldown_s = s;
  }
  return { ok: true, value: args };
}

// ---- scenes ----------------------------------------------------------------------------

export const MAX_SCENE_ACTIONS = 8;

/** The writable settings of these devices as they are right now: what "save this as a scene" stores. */
export function captureScene(entities: Entity[], ids: number[]): SceneAction[] {
  const out: SceneAction[] = [];
  for (const id of ids) {
    const e = entities.find((x) => x.id === id);
    if (!e) continue;
    for (const a of e.attrs) {
      if (!a.flags.includes('w') || a.vt === 'xy' || a.value === null || a.value === undefined) continue;
      out.push({ entity: e.id, attr: a.id, value: a.value });
    }
  }
  return out;
}

export function sceneRequest(name: string, actions: SceneAction[]): Built {
  const problem = sceneNameProblem(name);
  if (problem) return { ok: false, error: problem };
  if (actions.length === 0) return { ok: false, error: 'Choose at least one device that has something to save' };
  if (actions.length > MAX_SCENE_ACTIONS) {
    return { ok: false, error: `A scene holds at most ${MAX_SCENE_ACTIONS} settings; choose fewer devices` };
  }
  return { ok: true, value: { name, actions } };
}

// ---- the hub's location ------------------------------------------------------------------------

export function locationRequest(lat: string, lon: string): Built {
  const la = Number(lat.trim().replace(',', '.'));
  const lo = Number(lon.trim().replace(',', '.'));
  if (lat.trim() === '' || lon.trim() === '' || !Number.isFinite(la) || !Number.isFinite(lo)) {
    return { ok: false, error: 'Enter latitude and longitude as numbers, e.g. 50.08 and 14.43' };
  }
  if (la < -90 || la > 90) return { ok: false, error: 'Latitude is between -90 and 90 (north is positive)' };
  if (lo < -180 || lo > 180) return { ok: false, error: 'Longitude is between -180 and 180 (east is positive)' };
  return { ok: true, value: { lat: la, lon: lo } };
}

/** One line for the Hub screen. */
export function describeLocation(hub: { location?: { lat: number; lon: number } | null; sun?: { rise: string; set: string } | null; synced?: boolean } | null): string {
  if (!hub?.location) return 'Not set. Sunrise and sunset times wait until it is.';
  const where = `${hub.location.lat.toFixed(4)}, ${hub.location.lon.toFixed(4)}`;
  if (hub.sun) return `${where} · sunrise ${hub.sun.rise}, sunset ${hub.sun.set}`;
  return hub.synced === false ? `${where} · waiting for the clock` : `${where} · the sun does not rise and set today`;
}

// ---- Wi-Fi ----------------------------------------------------------------------------------------

const utf8Bytes = (s: string) => new TextEncoder().encode(s).length;
const hasControl = (s: string) => /[\u0000-\u001f\u007f]/.test(s);

/** The same rules the hub applies (core::wifi_credentials_valid), so a typo is caught before the hub drops off the network. */
export function wifiRequest(ssid: string, password: string): Built {
  const n = utf8Bytes(ssid);
  if (n < 1 || n > 32) return { ok: false, error: 'The network name is 1 to 32 characters' };
  if (hasControl(ssid)) return { ok: false, error: 'The network name has a character that is not allowed' };
  if (password !== '') {
    const hex64 = password.length === 64 && /^[0-9a-fA-F]+$/.test(password);
    if (!hex64 && (password.length < 8 || password.length > 63)) {
      return { ok: false, error: 'The password is 8 to 63 characters (leave it empty for an open network)' };
    }
    if (password.length === 64 && !hex64) return { ok: false, error: 'A 64-character password must be hex digits' };
    if (hasControl(password)) return { ok: false, error: 'The password has a character that is not allowed' };
  }
  return { ok: true, value: { ssid, password } };
}

/** "gigacube · −61 dBm · 192.168.0.202" */
export function describeWifi(hub: { wifi?: { ssid: string; rssi: number; ip: string } | null } | null): string {
  if (!hub?.wifi) return 'Not connected';
  return `${hub.wifi.ssid} · ${hub.wifi.rssi} dBm · ${hub.wifi.ip}`;
}

/** Signal strength in words, for the network list. */
export function signalText(rssi: number): string {
  return rssi >= -55 ? 'strong' : rssi >= -70 ? 'good' : rssi >= -82 ? 'weak' : 'very weak';
}

// ---- editing a scene -----------------------------------------------------------------------------

/** One setting of a scene being edited: the attribute and the value as it is typed (on/off, or a number in the user's units). */
export interface SceneDraft {
  option: AttrOption;
  value: string;
  /**
   * The exact value this setting had when it was loaded, and the text it was shown as. Brightness is typed in percent
   * (254 steps → 100), which cannot hold every step, so a setting the person did not touch keeps its exact value.
   */
  keep?: { text: string; wire: Value };
}

/** The inverse of parseInput: a wire value as the text a person would type. */
export function inputText(name: string, vt: ValueType, v: Value): string {
  if (vt === 'bool') return v === true ? 'on' : 'off';
  if (typeof v !== 'number') return '';
  const scale = SCALES[name];
  return String(scale ? scale.fromWire(v) : v);
}

/**
 * The settings of a scene as editable drafts. Settings whose device or attribute no longer exists (or can no longer
 * be written) come back in `gone`: the hub would refuse them, so saving the edit drops them.
 */
export function sceneDrafts(scene: Scene, entities: Entity[]): { drafts: SceneDraft[]; gone: SceneAction[] } {
  const writable = attrOptions(entities, { writable: true });
  const drafts: SceneDraft[] = [];
  const gone: SceneAction[] = [];
  for (const a of scene.actions) {
    const option = writable.find((o) => o.entity === a.entity && o.attr === a.attr);
    if (option) {
      const text = inputText(option.name, option.vt, a.value);
      drafts.push({ option, value: text, keep: { text, wire: a.value } });
    }
    else gone.push(a);
  }
  return { drafts, gone };
}

/** The writable settings that could still be added to a scene. */
export function addableSettings(entities: Entity[], drafts: SceneDraft[]): AttrOption[] {
  return attrOptions(entities, { writable: true }).filter((o) => !drafts.some((d) => d.option.entity === o.entity && d.option.attr === o.attr));
}

/** Every setting set to what its device is doing right now (a device that is gone, or whose value is unknown, is left as it was). */
export function draftsFromCurrentState(drafts: SceneDraft[], entities: Entity[]): SceneDraft[] {
  return drafts.map((d) => {
    const a = entities.find((e) => e.id === d.option.entity)?.attrs.find((x) => x.id === d.option.attr);
    if (!a || a.value === null || a.value === undefined) return d;
    const text = inputText(d.option.name, d.option.vt, a.value);
    return { option: d.option, value: text, keep: { text, wire: a.value } };
  });
}

/** `scene.put` arguments for the edited scene: every value parsed and range-checked, an attribute at most once. */
export function draftsRequest(name: string, drafts: SceneDraft[]): Built {
  const actions: SceneAction[] = [];
  for (const d of drafts) {
    if (d.keep && d.value === d.keep.text) {
      actions.push({ entity: d.option.entity, attr: d.option.attr, value: d.keep.wire });
      continue;
    }
    const v = parseInput(d.option.name, d.option.vt, d.value);
    if (!v.ok) return { ok: false, error: `${d.option.label}: ${v.error}` };
    actions.push({ entity: d.option.entity, attr: d.option.attr, value: v.value });
  }
  return sceneRequest(name, actions);
}
