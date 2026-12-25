import { useEffect, useRef, useState } from 'react';
import { ActivityIndicator, Pressable, SafeAreaView, StyleSheet, Text, View } from './kit';
import { useHome, useHubClient, type HubConnection } from '../hooks/useHub';
import type { HubClientOptions } from '../protocol/client';
import { isCloudUrl, isRelayUrl, isSecure, type Settings } from '../settings';
import type { ConnectFailure } from './ConnectScreen';
import { Glyph } from './Glyph';
import { useTheme } from './theme';

/** How long to wait for the hub on a cold start before falling back to Connect. */
export const BOOT_CONNECT_TIMEOUT_MS = 12_000;
/** Show the "Change hub" escape hatch only if connecting takes more than a moment. */
export const BOOT_CHANGE_HUB_DELAY_MS = 2_500;

/** Short human-readable label for the hub address shown under the spinner. */
export function formatHubTarget(url: string): string {
  const trimmed = url.trim();
  if (!trimmed) return '';
  if (isCloudUrl(trimmed)) return 'Cloud relay';
  if (isRelayUrl(trimmed)) {
    const id = trimmed.match(/\/client\/([^/\s?]+)/i)?.[1];
    return id ? `${id} · relay` : 'Relay';
  }
  return trimmed.replace(/^wss?:\/\//i, '').replace(/\/.*$/, '');
}

/** Cold-start splash: keeps the user off stale controls until the hub answers. */
export function ConnectingScreen({
  url,
  showChangeHub = false,
  onChangeHub,
}: {
  url: string;
  showChangeHub?: boolean;
  onChangeHub?(): void;
}) {
  const t = useTheme();
  const target = formatHubTarget(url);
  return (
    <SafeAreaView style={[styles.screen, { backgroundColor: t.bg }]}>
      <View style={styles.center}>
        <View style={[styles.emblem, { backgroundColor: t.accentSoft, borderColor: t.border }]}>
          <Glyph name="hub" size={28} color={t.accent} />
        </View>
        <Text style={[styles.title, { color: t.text }]}>Connecting to hub</Text>
        {target !== '' && (
          <Text style={[styles.target, { color: t.muted }]} numberOfLines={1}>
            {target}
          </Text>
        )}
        <ActivityIndicator color={t.accent} style={styles.spinner} />
      </View>
      <View style={styles.footer}>
        {showChangeHub && onChangeHub ? (
          <Pressable
            accessibilityRole="button"
            accessibilityLabel="Change hub"
            onPress={onChangeHub}
            style={[styles.changeButton, { backgroundColor: t.secondaryBg, borderColor: t.secondaryBorder }]}
          >
            <Text style={[styles.changeText, { color: t.text }]}>Change hub</Text>
          </Pressable>
        ) : null}
      </View>
    </SafeAreaView>
  );
}

/**
 * Cold-start connection gate: opens the socket, waits for the first snapshot, and hands
 * the live client over to Home. Falls back to Connect immediately on fatal auth/cert
 * errors, or after `timeoutMs` if the hub stays unreachable.
 */
export function BootConnect({
  settings,
  onReady,
  onFailed,
  onChangeHub,
  timeoutMs = BOOT_CONNECT_TIMEOUT_MS,
  changeHubDelayMs = BOOT_CHANGE_HUB_DELAY_MS,
  clientOptions,
}: {
  settings: Settings;
  onReady(settings: Settings, client: HubConnection): void;
  onFailed(failure: ConnectFailure): void;
  onChangeHub(): void;
  timeoutMs?: number;
  changeHubDelayMs?: number;
  clientOptions?: Partial<HubClientOptions>;
}) {
  const client = useHubClient(settings, clientOptions);
  const home = useHome(client);
  const settled = useRef(false);
  const [showChangeHub, setShowChangeHub] = useState(changeHubDelayMs <= 0);

  useEffect(() => {
    settled.current = false;
  }, [client]);

  useEffect(() => {
    if (changeHubDelayMs <= 0) {
      setShowChangeHub(true);
      return;
    }
    setShowChangeHub(false);
    const timer = setTimeout(() => setShowChangeHub(true), changeHubDelayMs);
    return () => clearTimeout(timer);
  }, [changeHubDelayMs, client]);

  useEffect(() => {
    const timer = setTimeout(() => {
      if (settled.current) return;
      settled.current = true;
      onFailed('unreachable');
    }, timeoutMs);
    return () => clearTimeout(timer);
  }, [timeoutMs, client, onFailed]);

  useEffect(() => {
    if (settled.current) return;
    if (home.status === 'ready') {
      settled.current = true;
      client.handOver();
      onReady(settings, client);
      return;
    }
    if (home.status === 'unauthorized') {
      settled.current = true;
      onFailed('token');
    } else if (home.status === 'untrusted') {
      settled.current = true;
      // Each of these sends the person somewhere different, so they must not
      // be flattened into one: a hub that does not know this phone is a hub to
      // set up again, which is nothing like a certificate someone replaced.
      onFailed(
        home.error === 'pin_unsupported'
          ? 'pin'
          : home.error === 'not_set_up' || home.error === 'handshake_failed'
            ? 'unpaired'
            : 'certificate',
      );
    } else if (home.status === 'incompatible') {
      settled.current = true;
      onFailed('version');
    } else if (home.status === 'reconnecting') {
      const unpinnedLocalWss = isSecure(settings.url) && !isRelayUrl(settings.url) && !settings.fingerprint;
      if (unpinnedLocalWss) {
        settled.current = true;
        onFailed('unpaired');
      }
    }
  }, [home.status, home.error, settings, client, onReady, onFailed]);

  return <ConnectingScreen url={settings.url} showChangeHub={showChangeHub} onChangeHub={onChangeHub} />;
}

const styles = StyleSheet.create({
  screen: { flex: 1 },
  center: { flex: 1, alignItems: 'center', justifyContent: 'center', paddingHorizontal: 32 },
  emblem: {
    width: 64,
    height: 64,
    borderRadius: 20,
    borderWidth: 1,
    alignItems: 'center',
    justifyContent: 'center',
    marginBottom: 18,
  },
  title: { fontSize: 20, fontWeight: '700', letterSpacing: -0.3 },
  target: { fontSize: 13, marginTop: 6 },
  spinner: { marginTop: 22 },
  footer: { minHeight: 72, alignItems: 'center', justifyContent: 'center', paddingHorizontal: 24, paddingBottom: 16 },
  changeButton: {
    paddingHorizontal: 18,
    paddingVertical: 10,
    borderRadius: 999,
    borderWidth: 1,
  },
  changeText: { fontSize: 14, fontWeight: '600' },
});
