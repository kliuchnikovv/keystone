import { useCallback, useEffect, useRef, useState } from 'react';
import * as Clipboard from 'expo-clipboard';
import { Platform, Pressable, ScrollView, StyleSheet, Text, View } from './kit';
import type { Commands } from '../hooks/useCommands';
import { useGeofence, presenceRequest } from '../hooks/useGeofence';
import { canOpenAppleHomeAddAccessory, openAppleHomeAddAccessory } from '../native/appleHome';
import { describeLocation, locationRequest } from '../model/automation';
import { chipRows, chipSummary } from '../model/health';
import { locatePhone } from '../native/position';
import type { HomeState } from '../protocol/store';
import { Button, ErrorText, Input } from './controls';
import { Glyph } from './Glyph';
import { ScreenHeader } from './ScreenHeader';
import { HubActionsCard } from './HubCards';
import { PresenceCard } from './PresenceCard';
import { QrCode } from './QrCode';
import { useNow } from '../hooks/useNow';
import { radius, useTheme } from './theme';

/** The hub's position: what makes "at sunset" mean something. */
export function LocationCard({ home, commands }: { home: HomeState; commands: Commands }) {
  const t = useTheme();
  const [editing, setEditing] = useState(false);
  const [lat, setLat] = useState('');
  const [lon, setLon] = useState('');
  const [error, setError] = useState<string | null>(null);
  const [locating, setLocating] = useState(false);
  const loc = home.hub?.location ?? null;

  const open = () => {
    setLat(loc ? String(loc.lat) : '');
    setLon(loc ? String(loc.lon) : '');
    setError(null);
    setEditing(true);
  };
  const save = async () => {
    const r = locationRequest(lat, lon);
    if (!r.ok) return setError(r.error);
    setError(null);
    if ((await commands.request('location.set', r.value)) !== null) setEditing(false);
  };

  // The phone is normally in the same house as the hub: take its rough position instead of typing it.
  const usePhone = async () => {
    setError(null);
    setLocating(true);
    const p = await locatePhone();
    if (!p.ok) {
      setLocating(false);
      return setError(p.error);
    }
    await commands.request('location.set', { lat: p.lat, lon: p.lon });
    setLocating(false);
  };

  return (
    <View accessibilityLabel="Location" style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius }]}>
      <Text style={[styles.h2, { color: t.text }]}>Location</Text>
      <Text style={{ color: t.muted }}>{describeLocation(home.hub)}</Text>
      {editing ? (
        <View style={{ gap: 8, marginTop: 6 }}>
          <Input label="Latitude" value={lat} onChangeText={setLat} placeholder="50.08 (north is positive)" keyboardType="numbers-and-punctuation" />
          <Input label="Longitude" value={lon} onChangeText={setLon} placeholder="14.43 (east is positive)" keyboardType="numbers-and-punctuation" />
          <ErrorText text={error} />
          <View style={styles.row}>
            <Button kind="secondary" label="Cancel" onPress={() => setEditing(false)} />
            <Button label="Save location" onPress={save} />
          </View>
        </View>
      ) : (
        <>
          <ErrorText text={error} />
          <View style={styles.row}>
            {loc && <Button kind="danger" size="compact" label="Clear location" onPress={() => void commands.request('location.clear')} />}
            <Button kind="plain" size="compact" label={loc ? 'Change location' : 'Set location'} onPress={open} />
            <Button size="compact" label={locating ? 'Locating…' : 'Use this phone\u2019s location'} a11y="Use phone location" disabled={locating} onPress={() => void usePhone()} />
          </View>
        </>
      )}
    </View>
  );
}

const SHARE_WINDOW_S = 300; // default commissioning window duration

export function MatterBridgeCard({ home, commands }: { home: HomeState; commands: Commands }) {
  const t = useTheme();
  const tone = { good: t.good, warn: t.warn, bad: t.bad };
  // thread-c6 is chip 0x02
  const chip = home.chips.find((c) => c.id === 2);
  const s = chip ? chipSummary(chip) : null;
  const chipReady = chip?.status === 'ready';

  // The hub opens the window on the Matter co-processor, which reads the
  // device's own setup code out of CHIP — so the code arrives a moment after
  // the request, in the `matter` push.  Until it does, the person is told
  // that the window is opening.
  //
  // Two sources: the push carries the window that is open *now* (and its
  // absence means "no window"), and `matter.status` is asked once on mount,
  // because a window opened before the app was closed is still open and its
  // code is still good.  Once a push has arrived it is the truth — the push
  // is what says the window has closed.
  const [asked, setAsked] = useState<{ code: string; qr: string; expires_at: number } | null>(null);
  const [pushed, setPushed] = useState<{ code: string; qr: string; expires_at: number } | null | undefined>(
    undefined,
  );
  const [opening, setOpening] = useState(false);
  const now = useNow(1000);

  // The hub's `matter` push carries the code of the window that is open now.
  // Before the first push arrives there is nothing to say — `undefined` means
  // "no news yet", and the answer from `matter.status` still stands.
  useEffect(() => {
    if (home.matter === null) return;
    const s = home.matter.share;
    setPushed(s ? { code: s.code, qr: s.qr, expires_at: s.expires_at } : null);
  }, [home.matter]);

  const share = pushed !== undefined ? pushed : asked;
  const expiresAt = share?.expires_at ?? 0;
  const secondsLeft = expiresAt > 0 ? Math.max(0, expiresAt - Math.floor(now / 1000)) : 0;
  const code = share?.code ?? '';
  const qr = share?.qr ?? '';
  // The window is open once the code is here.  The deadline is the hub's own
  // clock, and a hub whose clock is not set has none — the code is still good
  // then, so it is shown either way and only the countdown is left out.
  const windowOpen = code.length > 0;

  // `commands` is a fresh object every render of HomeBody (useCommands returns an
  // object literal), and HomeBody re-renders on every push from the hub. Depending
  // on `[commands]` here would re-fire `matter.status` several times per second
  // and flood the hub's response queue — so capture it in a ref and run once.
  const commandsRef = useRef(commands);
  commandsRef.current = commands;
  useEffect(() => {
    let alive = true;
    void commandsRef.current.request('matter.status').then((res) => {
      if (!alive || res === null) return;
      const s = res.share as { code?: string; qr?: string; expires_at?: number } | undefined;
      if (!s || !s.code) return;
      setAsked({ code: s.code, qr: s.qr ?? '', expires_at: s.expires_at ?? 0 });
    });
    return () => { alive = false; };
  }, []);

  const openWindow = useCallback(async () => {
    setOpening(true);
    // On failure, `commands.request` already flashes the hub's own reason as a
    // toast ("The hub is busy, try again", "…did not answer in time") — one
    // banner is enough, so no inline duplicate here.
    await commands.request('matter.share', { seconds: SHARE_WINDOW_S });
    setOpening(false);
  }, [commands]);

  const copyCode = () => {
    void Clipboard.setStringAsync(code).then(() => commands.notify('Code copied'));
  };

  // "Open Apple Home" calls Apple's own Add Accessory sheet. Without the
  // restricted MatterSupport entitlement we can't hand the payload to the
  // system, so the sheet shows the stock scanner / manual-code UI — but the
  // hub's `_matterc._udp` advertisement (reflected to the LAN by the Thread
  // BR) lets Home find it as an in-network device, usually without a scan.
  const [openingAppleHome, setOpeningAppleHome] = useState(false);
  const canOpenAppleHome = canOpenAppleHomeAddAccessory();
  const openAppleHomeSheet = async () => {
    setOpeningAppleHome(true);
    try {
      const homeName = home.hub?.name ?? 'Keystone';
      await openAppleHomeAddAccessory('Keystone', homeName);
    } catch (e) {
      // System shows its own error UI on cancel/failure; log and move on.
      // eslint-disable-next-line no-console
      console.warn('Apple Home Add Accessory failed:', e instanceof Error ? e.message : e);
    } finally {
      setOpeningAppleHome(false);
    }
  };

  // Which controller the person is adding the hub to.  Apple Home is the
  // default on iOS, Google Home on Android — but either tab works for either
  // phone, because this is about the controller that will own the hub, not
  // about which phone you are looking at right now.
  const [target, setTarget] = useState<'apple' | 'google'>(Platform.OS === 'android' ? 'google' : 'apple');
  // The QR is useful for scanning from *another* device — a second phone in
  // the house, or a tablet.  The same device cannot scan its own screen, so
  // keep it out of the way until asked for.
  const [showQr, setShowQr] = useState(false);

  return (
    <View accessibilityLabel="Matter bridge" style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius }]}>
      <View style={styles.chipHead}>
        <Text style={[styles.h2, { color: t.text }]}>Matter bridge</Text>
        {s && <Text style={{ color: tone[s.tone], fontWeight: '600' }}>● {s.status}</Text>}
        {!chip && <Text style={{ color: t.muted }}>Not seen yet</Text>}
      </View>

      <Text style={{ color: t.muted, fontSize: 13 }}>
        Add this hub to Apple Home or Google Home once — all devices paired with the hub will appear inside the controller automatically.
      </Text>

      {!windowOpen ? (
        <>
          {opening && (
            <Text style={{ color: t.muted, fontSize: 12, marginTop: 6 }}>
              Opening the window on the bridge…
            </Text>
          )}
          <View style={[styles.row, { marginTop: 6 }]}>
            <Button
              label={opening ? 'Opening window…' : 'Add to Apple / Google Home'}
              disabled={opening || !chipReady}
              onPress={() => void openWindow()}
            />
          </View>
          {!chipReady && (
            <Text style={{ color: t.muted, fontSize: 12 }}>
              Wait for the bridge chip to come online before commissioning.
            </Text>
          )}
        </>
      ) : (
        <>
          <Text style={{ color: t.muted, fontSize: 12 }}>
            {expiresAt > 0 ? `Window closes in ${secondsLeft}s` : 'The window is open — the hub does not know the time yet'}
          </Text>

          <View style={[styles.row, styles.targetTabs]} accessibilityRole="tablist">
            <Pressable
              accessibilityRole="tab"
              accessibilityLabel="For Apple Home"
              accessibilityState={{ selected: target === 'apple' }}
              onPress={() => setTarget('apple')}
              style={[
                styles.targetTab,
                { borderColor: t.border },
                target === 'apple' && { backgroundColor: t.accent, borderColor: t.accent },
              ]}
            >
              <Text style={{ color: target === 'apple' ? t.accentInk : t.text, fontWeight: '600', fontSize: 13 }}>
                Apple Home
              </Text>
            </Pressable>
            <Pressable
              accessibilityRole="tab"
              accessibilityLabel="For Google Home"
              accessibilityState={{ selected: target === 'google' }}
              onPress={() => setTarget('google')}
              style={[
                styles.targetTab,
                { borderColor: t.border },
                target === 'google' && { backgroundColor: t.accent, borderColor: t.accent },
              ]}
            >
              <Text style={{ color: target === 'google' ? t.accentInk : t.text, fontWeight: '600', fontSize: 13 }}>
                Google Home
              </Text>
            </Pressable>
          </View>

          {target === 'apple' ? (
            <>
              {canOpenAppleHome && Platform.OS === 'ios' && (
                <View style={[styles.row, { marginTop: 4 }]}>
                  <Button
                    label={openingAppleHome ? 'Opening Apple Home…' : 'Open Apple Home'}
                    a11y="Open Apple Home's Add Accessory sheet"
                    disabled={openingAppleHome}
                    onPress={() => void openAppleHomeSheet()}
                  />
                </View>
              )}
              <Text style={[styles.step, { color: t.muted }]}>
                {canOpenAppleHome && Platform.OS === 'ios'
                  ? 'Or by hand: open Home → + → Add Accessory → More Options → Enter Code:'
                  : 'Open the Home app → + → Add Accessory → More Options → Enter Code:'}
              </Text>
              <Pressable
                accessibilityRole="button"
                accessibilityLabel="Copy setup code"
                onPress={copyCode}
                style={[styles.codeBox, { backgroundColor: t.bg, borderColor: t.border }]}
              >
                <Text selectable style={[styles.code, { color: t.text }]}>{code}</Text>
                <Text style={{ color: t.accent, fontSize: 13 }}>Copy</Text>
              </Pressable>
              {qr.length > 0 && (
                <Pressable
                  accessibilityRole="button"
                  accessibilityLabel={showQr ? 'Hide QR code' : 'Show QR for another phone'}
                  onPress={() => setShowQr((v) => !v)}
                  style={{ marginTop: 10, alignSelf: 'flex-start' }}
                >
                  <Text style={{ color: t.accent, fontSize: 13, fontWeight: '600' }}>
                    {showQr ? 'Hide QR' : 'Show QR for another phone ▸'}
                  </Text>
                </Pressable>
              )}
              {showQr && qr.length > 0 && (
                <View style={{ marginTop: 8, alignSelf: 'flex-start' }}>
                  <Text style={{ color: t.muted, fontSize: 12, marginBottom: 6 }}>
                    Scan with another iPhone or iPad: open its Home app → + → Add Accessory → point its camera at this screen.
                  </Text>
                  <QrCode value={qr} color={t.text} background={t.card} />
                </View>
              )}
            </>
          ) : (
            <>
              <View style={{ padding: 10, borderRadius: 10, borderWidth: 1, borderColor: t.warn, backgroundColor: t.bg, marginBottom: 8 }}>
                <Text style={{ color: t.text, fontSize: 12.5, fontWeight: '600', marginBottom: 2 }}>
                  Needs a Google hub on this Wi-Fi
                </Text>
                <Text style={{ color: t.muted, fontSize: 12 }}>
                  Google Home can only commission Matter devices through a Nest Hub, Nest Wifi Pro, Google TV Streamer, or a Google/Nest speaker. Without one, Google will refuse to add the hub — use the Apple Home tab if you have an iPhone/iPad on iOS 16.1+.
                </Text>
              </View>
              {qr.length > 0 ? (
                <>
                  <Text style={[styles.step, { color: t.muted }]}>
                    Open Google Home on {Platform.OS === 'android' ? 'another phone' : 'your Android phone'} → + → Set up device → New device → scan this QR with its camera:
                  </Text>
                  <View style={{ marginTop: 6, alignSelf: 'flex-start' }}>
                    <QrCode value={qr} color={t.text} background={t.card} />
                  </View>
                  <Text style={{ color: t.muted, fontSize: 12, marginTop: 8 }}>
                    Or enter the code manually:
                  </Text>
                </>
              ) : (
                <Text style={[styles.step, { color: t.muted }]}>
                  Open Google Home on {Platform.OS === 'android' ? 'another phone' : 'your Android phone'} → + → Set up device → New device → enter the code below.
                </Text>
              )}
              <Pressable
                accessibilityRole="button"
                accessibilityLabel="Copy setup code"
                onPress={copyCode}
                style={[styles.codeBox, { backgroundColor: t.bg, borderColor: t.border }]}
              >
                <Text selectable style={[styles.code, { color: t.text }]}>{code}</Text>
                <Text style={{ color: t.accent, fontSize: 13 }}>Copy</Text>
              </Pressable>
            </>
          )}
        </>
      )}
    </View>
  );
}

/** The hub's own card: who it is, where it is, what it is running. */
export function HubSummaryCard({ home, url }: { home: HomeState; url: string }) {
  const t = useTheme();
  const hub = home.hub;
  const tone = { good: t.good, warn: t.warn, bad: t.bad };
  // One dot for the whole hub: healthy, degraded (a chip is quiet) or offline.
  const hubTone = home.status !== 'ready' ? 'bad' : home.chips.some((c) => c.status !== 'ready') ? 'warn' : 'good';
  const hubStatus = hubTone === 'bad' ? 'offline' : hubTone === 'warn' ? 'degraded' : 'healthy';
  return (
    <View style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius }]}>
      <View style={styles.hubHead}>
        <View style={[styles.dot, { backgroundColor: tone[hubTone] }]} accessibilityLabel={`Hub is ${hubStatus}`} />
        <Text style={[styles.h, { color: t.text }]}>{hub?.name ?? 'Hub'}</Text>
        <Text style={{ color: tone[hubTone], fontWeight: '600', fontSize: 12 }}>{hubStatus}</Text>
      </View>
      <View style={styles.kv}>
        <Text style={{ color: t.muted }}>{url}</Text>
      </View>
      {hub && (
        <>
          <View style={styles.kv}>
            <Text style={{ color: t.muted }}>Firmware</Text>
            <Text style={{ color: t.text, fontWeight: '600' }}>{hub.fw}</Text>
          </View>
          <View style={styles.kv}>
            <Text style={{ color: t.muted }}>Clock</Text>
            <Text style={{ color: t.text, fontWeight: '600' }} numberOfLines={1}>
              {hub.synced ? `${new Date(hub.time * 1000).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' })} · ${hub.tz}` : 'not synced'}
            </Text>
          </View>
        </>
      )}
    </View>
  );
}

export function HubScreen({ home, url, onChangeHub, commands, onBack }: { home: HomeState; url: string; onChangeHub(): void; commands: Commands; onBack?(): void }) {
  const t = useTheme();
  const hub = home.hub;
  const tone = { good: t.good, warn: t.warn, bad: t.bad };
  // One dot for the whole hub: healthy, degraded (a chip is quiet) or offline.
  const hubTone = home.status !== 'ready' ? 'bad' : home.chips.some((c) => c.status !== 'ready') ? 'warn' : 'good';
  const hubStatus = hubTone === 'bad' ? 'offline' : hubTone === 'warn' ? 'degraded' : 'healthy';

  // Watch the home zone (the hub's own position) and tell the hub when the
  // phone comes or goes. The watching itself is native code, so it keeps
  // working when the app is closed.
  useGeofence(
    hub?.location ?? null,
    (atHome) => {
      void commands.request('presence.report', presenceRequest(atHome));
    },
  );
  return (
    <ScrollView contentContainerStyle={styles.page}>
      <ScreenHeader
        title="Hub"
        {...(onBack
          ? {
              left: (
                <Pressable accessibilityRole="button" accessibilityLabel="Back to Settings" onPress={onBack} style={styles.back}>
                  <Glyph name="back" size={20} color={t.muted} />
                </Pressable>
              ),
            }
          : {})}
      />
      <HubSummaryCard home={home} url={url} />

      <PresenceCard home={home} commands={commands} />
      <MatterBridgeCard home={home} commands={commands} />

      <Text style={[styles.section, { color: t.muted }]}>CHIPS</Text>
      {home.chips.length === 0 && <Text style={{ color: t.muted }}>No chips reported yet.</Text>}
      {home.chips.map((c) => {
        const s = chipSummary(c);
        return (
          <View key={c.id} accessibilityLabel={`Chip ${s.title}`} style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius }]}>
            <View style={styles.chipHead}>
              <Text style={[styles.h2, { color: t.text }]}>{s.title}</Text>
              <Text style={{ color: tone[s.tone], fontWeight: '600' }}>● {s.status}</Text>
            </View>
            {chipRows(c).map((r) => (
              <View key={r.label} style={styles.kv}>
                <Text style={{ color: t.muted }}>{r.label}</Text>
                <Text style={{ color: t.text, fontWeight: '600' }}>{r.value}</Text>
              </View>
            ))}
          </View>
        );
      })}

      <HubActionsCard commands={commands} onChangeHub={onChangeHub} />

      <Pressable accessibilityRole="button" accessibilityLabel="Change hub" onPress={onChangeHub} style={[styles.change, { borderColor: t.border }]}>
        <Text style={{ color: t.accent, fontWeight: '600' }}>Change hub or token</Text>
      </Pressable>
    </ScrollView>
  );
}

const styles = StyleSheet.create({
  page: { padding: 16, paddingBottom: Platform.OS === 'ios' ? 110 : 98, gap: 10 },
  back: { width: 44, height: 44, alignItems: 'center', justifyContent: 'center' },
  card: { borderWidth: 1, padding: 14, gap: 4 },
  h: { fontSize: 22, fontWeight: '700' },
  hubHead: { flexDirection: 'row', alignItems: 'center', gap: 8 },
  dot: { width: 10, height: 10, borderRadius: 5 },
  h2: { fontSize: 17, fontWeight: '600' },
  kv: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', gap: 10, fontSize: 12.5 },
  section: { fontSize: 12, fontWeight: '700', letterSpacing: 1, marginTop: 10 },
  row: { flexDirection: 'row', flexWrap: 'wrap', justifyContent: 'flex-end', gap: 8, marginTop: 4 },
  chipHead: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'center' },
  change: { marginTop: 14, borderWidth: 1, borderRadius: 12, paddingVertical: 11, paddingHorizontal: 14, alignItems: 'center' },
  step: { fontSize: 13, marginTop: 4 },
  codeBox: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'center',
             borderWidth: 1, borderRadius: radius.field, paddingHorizontal: 14, paddingVertical: 10, marginTop: 4 },
  code: { fontSize: 22, fontWeight: '700', letterSpacing: 2, fontVariant: ['tabular-nums'] },
  targetTabs: { justifyContent: 'flex-start', marginTop: 10 },
  targetTab: { borderWidth: 1, borderRadius: 999, paddingHorizontal: 14, paddingVertical: 8 },
  modeRow: { flexDirection: 'row', gap: 10, marginTop: 10 },
  mode: { flex: 1, borderWidth: 1, borderRadius: radius.card, paddingHorizontal: 12, paddingVertical: 10, gap: 2 },
  swatches: { flexDirection: 'row', gap: 4, marginBottom: 6 },
  swatch: { width: 14, height: 14, borderRadius: 7, borderWidth: 1 },
});
