import { Platform, Pressable, StyleSheet, Text, View } from './kit';
import { agoText } from '../model/devices';
import type { HomeState } from '../protocol/store';
import { isRelayUrl } from '../settings';
import { useTheme } from './theme';
import { useDeviceFingerprint } from '../hooks/useDeviceFingerprint';

/** What the banner offers: retry the connection, or go back to the Connect screen. */
export interface BannerAction {
  label: string;
  onPress(): void;
}

/** A strip explaining why the data on screen may be missing or old. null when all is well. */
export function connectionNotice(s: HomeState): { text: string; tone: 'warn' | 'bad' } | null {
  switch (s.status) {
    case 'ready':
    case 'idle':
    case 'connecting':
    case 'authenticating':
      // On the initial load we show the last known state instead of a banner.
      return null;
    case 'reconnecting':
      return { text: `Reconnecting to hub${staleNote(s)}`, tone: 'warn' };
    case 'unauthorized':
      return { text: 'Authentication failed', tone: 'bad' };
    case 'incompatible':
      return { text: 'This app and the hub speak different protocol versions', tone: 'bad' };
    case 'untrusted':
      return { text: untrustedText(s.error), tone: 'bad' };
    case 'pending':
      // Not an error: the hub knows this phone and is waiting for somebody
      // inside the home to say yes. Telling the person what to do next is the
      // whole point — otherwise a sealed channel with nothing on it looks
      // exactly like a hub that is broken.
      return { text: 'Waiting to be let in — approve this phone on one already in the home', tone: 'warn' };
    case 'closed':
      return { text: `Not connected${staleNote(s)}`, tone: 'bad' };
  }
}

/**
 * Why a connection was refused outright. Each of these means something
 * different to the person, and the wrong one sends them looking in the wrong
 * place: "someone may be intercepting" about a hub that was simply never set
 * up on this phone is both alarming and useless.
 */
function untrustedText(error: string | null): string {
  switch (error) {
    case 'pin_unsupported':
      return Platform.OS === 'web'
        ? "This browser can't pin a certificate. Use the mobile app."
        : "This build can't verify the hub's certificate fingerprint. Clear the fingerprint, or use a build with certificate pinning.";
    case 'not_set_up':
      return 'This hub has not been set up on this phone. Set it up to connect.';
    case 'handshake_failed':
      // The hub did not answer the handshake the way this phone's key expects.
      // Either it was reset and has a new identity, or it is not that hub.
      return 'This hub did not recognise this phone. It may have been reset — set it up again.';
    case 'unsealed_frame':
      return 'The connection stopped being encrypted. It was dropped.';
    default:
      return "This hub's certificate changed. Someone may be intercepting the connection.";
  }
}

/**
 * What the screen is showing when the hub is not answering: the last state we know,
 * and how old it is. Without this the numbers would look live, and they are not.
 */
function staleNote(s: HomeState): string {
  if (!s.stale) return '';
  const age = s.savedAt !== null ? agoText(s.savedAt, Date.now()) : null;
  return age ? ` — the last known state (${age})` : ' — the last known state';
}

/**
 * For a wss:// address: what to try when it will not connect.
 *
 * Three shapes, three answers:
 *  - a hub (`…/ws`): its certificate is self-signed, and a browser accepts it once;
 *  - a relay (`…/client/<hub-id>`): its certificate is signed by a public CA, so there
 *    is nothing to accept - and the address has to be the client side of the tunnel;
 *  - anything else: usually the relay's own home page, which is what a person copies
 *    off the status page, and it is not an address the app can talk to.
 */
export function secureHint(url: string, s: HomeState): string | null {
  if (!/^wss:\/\//i.test(url)) return null;
  if (s.status !== 'connecting' && s.status !== 'reconnecting' && s.status !== 'authenticating') return null;
  const rest = url.replace(/^wss:\/\//i, '');
  const host = rest.replace(/\/.*$/, '');
  if (isRelayUrl(url)) {
    return "A relay's certificate is signed by a public CA - there is nothing to accept in a browser. The app talks to the client side of the tunnel: …/client/<hub-id>.";
  }
  if (/\/ws\s*$/i.test(rest)) {
    return `Not connecting? In a browser, open https://${host}/ once and accept the hub's certificate, then come back.`;
  }
  return `This address is neither a hub (…/ws) nor a relay (…/client/<hub-id>). If it is a relay, use the client side of the tunnel - the relay's status page says which address that is.`;
}

export function Banner({ state, url, action }: { state: HomeState; url?: string; action?: BannerAction | null }) {
  const t = useTheme();
  // This device's own fingerprint, shown while it waits to be let in. The card
  // on the other phone says "check this matches what that device shows", and
  // that instruction can only be followed if this device shows it. Without it
  // the out-of-band check is theatre: whoever is approving has nothing to
  // compare against and taps yes regardless.
  const myFingerprint = useDeviceFingerprint();
  const n = connectionNotice(state);
  if (!n) return null;
  const hint = url ? secureHint(url, state) : null;
  return (
    <View
      accessibilityRole="alert"
      style={[
        styles.banner,
        { backgroundColor: n.tone === 'bad' ? t.bad : t.warn },
        Platform.OS === 'ios'
          ? { shadowColor: '#000', shadowOpacity: 0.16, shadowRadius: 12, shadowOffset: { width: 0, height: 4 } }
          : { elevation: 4 },
      ]}
    >
      <View style={styles.row}>
        <Text style={styles.text}>{n.text}</Text>
        {action ? (
          <Pressable
            accessibilityRole="button"
            accessibilityLabel={action.label}
            onPress={action.onPress}
            style={styles.action}
          >
            <Text style={styles.actionText}>{action.label}</Text>
          </Pressable>
        ) : null}
      </View>
      {state.status === 'pending' && myFingerprint !== null ? (
        <>
          <Text style={styles.hint}>This device's code — check it matches the one shown there:</Text>
          <Text selectable style={styles.code}>{myFingerprint}</Text>
        </>
      ) : null}
      {hint ? <Text style={styles.hint}>{hint}</Text> : null}
    </View>
  );
}

const styles = StyleSheet.create({
  banner: { borderRadius: 16, paddingVertical: 10, paddingHorizontal: 14 },
  row: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between', gap: 10 },
  text: { color: '#fff', fontWeight: '600', fontSize: 13, flex: 1 },
  hint: { color: '#fff', fontSize: 12, marginTop: 4, opacity: 0.92 },
  // Read character by character against another screen, so 0 and O must not
  // look alike.
  code: { color: '#fff', fontFamily: 'monospace', fontSize: 15, letterSpacing: 1, marginTop: 2 },
  action: { paddingHorizontal: 12, paddingVertical: 5, borderRadius: 999, borderWidth: 1, borderColor: 'rgba(255,255,255,0.75)' },
  actionText: { color: '#fff', fontWeight: '600', fontSize: 12 },
});
