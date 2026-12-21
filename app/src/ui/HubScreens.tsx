// The hub's own screens: each one thing, opened from Settings.
import { useCallback, useEffect, useState } from 'react';
import { Pressable, ScrollView, Share, StyleSheet, Text, View } from './kit';
import type { Commands } from '../hooks/useCommands';
import type { HubConnection } from '../hooks/useHub';
import { chipRows, chipSummary } from '../model/health';
import { encodeHubInvite } from '../model/hubInvite';
import type { HomeState } from '../protocol/store';
import { AccessCard, FirmwareCard, HubActionsCard } from './HubCards';
import { HubSummaryCard, LocationCard, MatterBridgeCard } from './HubScreen';
import { HubSubScreen, SectionLabel } from './HubSubScreen';
import { PresenceCard } from './PresenceCard';
import { QrCode } from './QrCode';
import { WifiCard } from './WifiCard';
import { useTheme } from './theme';

/** Hub & health: who the hub is, what it is running, and what it can do. */
export function HubHealthScreen({
  home,
  url,
  commands,
  onBack,
}: {
  home: HomeState;
  url: string;
  commands: Commands;
  onBack(): void;
}) {
  const t = useTheme();
  return (
    <HubSubScreen title="Hub & health" onBack={onBack}>
      <HubSummaryCard home={home} url={url} />
      <SectionLabel>CHIPS</SectionLabel>
      {home.chips.length === 0 && <Text style={{ color: t.muted }}>No chips reported yet.</Text>}
      {home.chips.map((c) => {
        const s = chipSummary(c);
        return (
          <View
            key={c.id}
            accessibilityLabel={`Chip ${s.title}`}
            style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius }]}
          >
            <Text style={[styles.h2, { color: t.text }]}>{s.title}</Text>
            {chipRows(c).map((r) => (
              <View key={r.label} style={styles.kv}>
                <Text style={{ color: t.muted }}>{r.label}</Text>
                <Text style={{ color: t.text, fontWeight: '600' }}>{r.value}</Text>
              </View>
            ))}
          </View>
        );
      })}
      <PresenceCard home={home} commands={commands} />
      <MatterBridgeCard home={home} commands={commands} />
    </HubSubScreen>
  );
}

/** Wi-Fi: the network the hub is on, and how to change it. */
export function WifiScreen({ home, commands, onBack }: { home: HomeState; commands: Commands; onBack(): void }) {
  return (
    <HubSubScreen title="Wi-Fi" onBack={onBack}>
      <WifiCard home={home} commands={commands} />
    </HubSubScreen>
  );
}

/** Remote access: the token, the certificate, the relay. */
export function RemoteAccessScreen({
  client,
  commands,
  hubUrl,
  onTokenChange,
  onUseRelay,
  onBack,
}: {
  client: HubConnection;
  commands: Commands;
  hubUrl?: string;
  onTokenChange?(token: string): Promise<void>;
  onUseRelay?(url: string): void;
  onBack(): void;
}) {
  return (
    <HubSubScreen title="Remote access" onBack={onBack}>
      <AccessCard client={client} commands={commands} {...(hubUrl ? { hubUrl } : {})} {...(onTokenChange ? { onTokenChange } : {})} {...(onUseRelay ? { onUseRelay } : {})} />
    </HubSubScreen>
  );
}

/** Firmware: the hub's own firmware and the chips'. */
export function FirmwareScreen({
  home,
  client,
  commands,
  onBack,
}: {
  home: HomeState;
  client: HubConnection;
  commands: Commands;
  onBack(): void;
}) {
  return (
    <HubSubScreen title="Firmware" onBack={onBack}>
      <FirmwareCard home={home} client={client} commands={commands} />
    </HubSubScreen>
  );
}

/** Location: where the hub is, so that sunrise and sunset mean something. */
export function LocationScreen({ home, commands, onBack }: { home: HomeState; commands: Commands; onBack(): void }) {
  return (
    <HubSubScreen title="Location" onBack={onBack}>
      <LocationCard home={home} commands={commands} />
    </HubSubScreen>
  );
}

/** The hub's actions: reboot, reset, forget the network. */
export function HubActionsScreen({
  commands,
  onChangeHub,
  onBack,
}: {
  commands: Commands;
  onChangeHub(): void;
  onBack(): void;
}) {
  return (
    <HubSubScreen title="Hub actions" onBack={onBack}>
      <HubActionsCard commands={commands} onChangeHub={onChangeHub} />
    </HubSubScreen>
  );
}

/** Access & family: share this hub with another phone via QR code, or rotate the token. */
export function AccessSettingsScreen({
  client,
  commands,
  hubUrl,
  onTokenChange,
  onBack,
}: {
  client: HubConnection;
  commands: Commands;
  hubUrl: string;
  onTokenChange?(token: string): Promise<void>;
  onBack(): void;
}) {
  const t = useTheme();
  const [info, setInfo] = useState<{ token: string; fingerprint: string } | null>(null);
  const [showToken, setShowToken] = useState(false);

  const load = useCallback(async () => {
    try {
      const r = await client.req('access.get');
      setInfo({
        token: String(r.token ?? ''),
        fingerprint: String(r.fingerprint ?? ''),
      });
    } catch {
      setInfo(null);
    }
  }, [client]);

  useEffect(() => {
    void load();
  }, [load]);

  const qr =
    info && info.token && hubUrl
      ? encodeHubInvite({
          url: hubUrl,
          token: info.token,
          ...(info.fingerprint ? { fingerprint: info.fingerprint } : {}),
        })
      : '';

  const share = () => {
    if (info?.token) void Share.share({ message: info.token, title: 'Hub token' });
  };

  const rotateToken = async () => {
    const next = Math.random().toString(36).slice(2, 10) + Math.random().toString(36).slice(2, 10);
    const r = await commands.request('access.token.set', { token: next });
    if (r === null) return;
    if (onTokenChange) await onTokenChange(next);
  };

  return (
    <HubSubScreen title="Access & family" onBack={onBack}>
      <View
        accessibilityLabel="Family access QR"
        style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius, alignItems: 'center', gap: 10 }]}
      >
        <Text style={[styles.h2, { color: t.text, alignSelf: 'flex-start' }]}>Add another phone</Text>
        <Text style={{ color: t.muted, fontSize: 13, alignSelf: 'flex-start', lineHeight: 19 }}>
          Open Keystone on the other phone, tap Connect → Scan hub QR, and point the camera here.
        </Text>
        {qr !== '' ? (
          <View style={{ paddingVertical: 8 }}>
            <QrCode value={qr} color={t.text} background={t.card} />
          </View>
        ) : (
          <Text style={{ color: t.muted, paddingVertical: 16 }}>Loading access QR…</Text>
        )}
      </View>

      <View
        accessibilityLabel="Access credentials"
        style={[styles.card, { backgroundColor: t.card, borderColor: t.border, borderRadius: t.cardRadius, gap: 10 }]}
      >
        <Text style={[styles.h2, { color: t.text }]}>Credentials</Text>
        <View style={styles.kv}>
          <Text style={{ color: t.muted }}>Token</Text>
          <View style={{ flexDirection: 'row', alignItems: 'center', gap: 12 }}>
            <Text style={{ color: t.text, fontWeight: '600' }}>
              {info ? (showToken ? info.token : '••••••••••••') : '—'}
            </Text>
            <Pressable accessibilityRole="button" accessibilityLabel={showToken ? 'Hide the token' : 'Show the token'} onPress={() => setShowToken((s) => !s)} hitSlop={8}>
              <Text style={{ color: t.accent, fontSize: 12.5, fontWeight: '600' }}>{showToken ? 'Hide' : 'Show'}</Text>
            </Pressable>
            <Pressable accessibilityRole="button" accessibilityLabel="Share the token" onPress={share} hitSlop={8}>
              <Text style={{ color: t.accent, fontSize: 12.5, fontWeight: '600' }}>Share</Text>
            </Pressable>
          </View>
        </View>
        <View style={styles.kv}>
          <Text style={{ color: t.muted }}>Certificate</Text>
          <Text style={{ color: t.text, fontWeight: '600', flex: 1, textAlign: 'right' }} numberOfLines={1}>
            {info?.fingerprint ? `${info.fingerprint.slice(0, 17)}…` : 'no TLS'}
          </Text>
        </View>
        <Pressable
          accessibilityRole="button"
          accessibilityLabel="Reset access token"
          onPress={() => void rotateToken()}
          style={{ marginTop: 4, alignSelf: 'flex-start', paddingVertical: 6 }}
        >
          <Text style={{ color: t.bad, fontSize: 13, fontWeight: '600' }}>Reset access for all phones</Text>
        </Pressable>
      </View>
    </HubSubScreen>
  );
}

const styles = StyleSheet.create({
  card: { borderWidth: 1, padding: 14, gap: 4 },
  h2: { fontSize: 17, fontWeight: '600' },
  kv: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', gap: 10, fontSize: 12.5 },
});
