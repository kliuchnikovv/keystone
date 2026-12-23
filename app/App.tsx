import { StatusBar } from 'expo-status-bar';
import { useFonts } from 'expo-font';
import { useCallback, useEffect, useMemo, useState } from 'react';
import { ActivityIndicator, View } from 'react-native';
import { useDiscovery, type Discovery } from './src/hooks/useDiscovery';
import { useHome, useHubClient, type HubConnection } from './src/hooks/useHub';
import { createThemeStore } from './src/palette';
import { createSettingsStore, isRelayUrl, isSecure, type Settings } from './src/settings';
import { defaultStore } from './src/storage';
import { keystoneNet } from './src/native/module';
import { BleSetupScreen } from './src/ui/BleSetupScreen';
import { BootConnect } from './src/ui/ConnectingScreen';
import { ConnectScreen, type ConnectFailure } from './src/ui/ConnectScreen';
import { GEIST_FONTS } from './src/ui/fonts';
import { HomeBody } from './src/ui/Home';
import { SetupScreen } from './src/ui/SetupScreen';
import { ThemeProvider, type ThemeMode } from './src/ui/theme';

/** A connection that is being tried right now: the form stays up, the button spins. */
function Trying({
  settings,
  discovery,
  onReady,
  onTry,
  onSetup,
}: {
  settings: Settings;
  discovery: Discovery;
  onReady(settings: Settings, client: HubConnection): void;
  onTry(settings: Settings): void;
  onSetup(): void;
}) {
  const client = useHubClient(settings);
  const home = useHome(client);
  const [failure, setFailure] = useState<ConnectFailure | null>(null);

  // New values: the old verdict is about the old values.
  useEffect(() => setFailure(null), [settings.url, settings.token]);

  useEffect(() => {
    if (home.status === 'ready') {
      // The connection is ours no more: the app takes it, and it must not be closed
      // when this screen goes away.
      client.handOver();
      onReady(settings, client);
      return;
    }
    if (home.status === 'unauthorized') setFailure('token');
    else if (home.status === 'untrusted') setFailure(home.error === 'pin_unsupported' ? 'pin' : 'certificate');
    else if (home.status === 'incompatible') setFailure('version');
    else if (home.status === 'reconnecting') {
      const unpinnedLocalWss = isSecure(settings.url) && !isRelayUrl(settings.url) && !settings.fingerprint;
      setFailure(unpinnedLocalWss ? 'unpaired' : 'unreachable');
    }
  }, [home.status, home.error, settings, client, onReady]);

  return (
    <ConnectScreen
      initial={settings}
      discovery={discovery}
      connecting={failure === null}
      failure={failure}
      onRetry={() => {
        client.close();
        client.connect();
      }}
      onSave={onTry}
      onSetup={onSetup}
    />
  );
}

/** The Connect screen, and the attempt to reach the hub that follows it.
 * mDNS browsing runs only while this screen is up. */
function ConnectFlow({
  initial,
  pending,
  initialFailure,
  onRetry,
  onSetup,
  onConnected,
  onTry,
  onCancel,
}: {
  initial?: Settings | null;
  pending: Settings | null;
  initialFailure?: ConnectFailure | null;
  onRetry?(): void;
  onSetup(): void;
  onConnected(settings: Settings, client: HubConnection): void;
  onTry(settings: Settings): void;
  onCancel?(): void;
}) {
  const discovery = useDiscovery();
  if (pending) {
    return <Trying settings={pending} discovery={discovery} onReady={onConnected} onTry={onTry} onSetup={onSetup} />;
  }
  return (
    <ConnectScreen
      {...(initial ? { initial } : {})}
      discovery={discovery}
      failure={initialFailure ?? null}
      onRetry={onRetry}
      onSetup={onSetup}
      onSave={onTry}
      onCancel={onCancel}
    />
  );
}

export default function App() {
  const store = useMemo(() => createSettingsStore(defaultStore), []);
  const themes = useMemo(() => createThemeStore(defaultStore), []);
  // undefined = still reading the saved settings, null = none (ask for them).
  const [settings, setSettings] = useState<Settings | null | undefined>(undefined);
  const [session, setSession] = useState<{ settings: Settings; client: HubConnection } | null>(null);
  const [pending, setPending] = useState<Settings | null>(null);
  const [bootFailure, setBootFailure] = useState<ConnectFailure | null>(null);
  const [editing, setEditing] = useState(false);
  const [settingUp, setSettingUp] = useState(false);
  const [useApSetup, setUseApSetup] = useState(false);
  // The theme mode is the app's own look — a setting of the phone.
  const [mode, setModeState] = useState<ThemeMode>('system');
  // Geist: while it loads the app waits; if it fails, the app renders anyway
  // (with the system font) — a missing font must never leave a blank screen.
  const [fontsLoaded, fontsError] = useFonts(GEIST_FONTS);

  useEffect(() => {
    void store.load().then(setSettings);
    void themes.load().then(setModeState);
  }, [store, themes]);

  const setMode = useCallback(
    (m: ThemeMode) => {
      setModeState(m);
      void themes.save(m);
    },
    [themes],
  );

  const onConnected = useCallback(
    (s: Settings, client: HubConnection) => {
      setPending(null);
      setEditing(false);
      setBootFailure(null);
      setSettings(s);
      setSession({ settings: s, client });
      void store.save(s);
    },
    [store],
  );

  const onChangeHub = useCallback(() => {
    // Back to the Connect screen, with the values we had.
    setSession(null);
    setPending(null);
    setBootFailure(null);
    setEditing(true);
  }, []);

  const onBootFailed = useCallback((failure: ConnectFailure) => {
    setSession(null);
    setPending(null);
    setBootFailure(failure);
    setEditing(true);
  }, []);

  const onUseRelay = useCallback(
    (url: string) => {
      // The hub has a relay now: the app talks to the hub through it from now on.
      const base = session?.settings ?? (settings as Settings);
      const next = { ...base, url };
      setSession(null);
      setBootFailure(null);
      setSettings(next);
      void store.save(next);
    },
    [session, settings, store],
  );

  const onTokenChange = useCallback(
    async (token: string) => {
      // The hub restarted its server with the new token: store it and reconnect.
      const base = session?.settings ?? (settings as Settings);
      const next = { ...base, token };
      await store.save(next);
      setSession(null);
      setBootFailure(null);
      setSettings(next);
    },
    [session, settings, store],
  );

  const content =
    settings === undefined ? (
      <View style={{ flex: 1, alignItems: 'center', justifyContent: 'center' }}>
        <ActivityIndicator />
      </View>
    ) : settingUp ? (
      !useApSetup && keystoneNet()?.bleSetupConnect ? (
        <BleSetupScreen
          onCancel={() => {
            setSettingUp(false);
            setUseApSetup(false);
          }}
          onFallbackAp={() => setUseApSetup(true)}
          onDone={(s) => {
            setSettingUp(false);
            setUseApSetup(false);
            setEditing(false);
            setBootFailure(null);
            setSession(null);
            setPending(null);
            void store.save(s).then(() => setSettings(s));
          }}
        />
      ) : (
        <SetupScreen
          onCancel={() => {
            setSettingUp(false);
            setUseApSetup(false);
          }}
          onDone={(s) => {
            setSettingUp(false);
            setUseApSetup(false);
            setEditing(false);
            setBootFailure(null);
            setSession(null);
            setPending(null);
            void store.save(s).then(() => setSettings(s));
          }}
        />
      )
    ) : settings === null || editing || pending !== null ? (
      <ConnectFlow
        initial={settings}
        pending={pending}
        initialFailure={bootFailure}
        onRetry={
          bootFailure && settings
            ? () => {
                setBootFailure(null);
                setPending(settings);
              }
            : undefined
        }
        onSetup={() => setSettingUp(true)}
        onConnected={onConnected}
        onTry={(s) => {
          setBootFailure(null);
          setPending(s);
        }}
        onCancel={editing && !bootFailure ? () => setEditing(false) : undefined}
      />
    ) : session ? (
      <HomeBody settings={session.settings} client={session.client} onChangeHub={onChangeHub} onTokenChange={onTokenChange} onUseRelay={onUseRelay} mode={mode} onMode={setMode} />
    ) : (
      <BootConnect
        key={`${settings.url}|${settings.token}|${settings.fingerprint ?? ''}`}
        settings={settings}
        onReady={onConnected}
        onFailed={onBootFailed}
        onChangeHub={onChangeHub}
      />
    );

  return (
    <ThemeProvider mode={mode}>
      {/* Geist is the app's type: wait for it, but never forever — if it fails,
          the app renders with the system font. */}
      {fontsLoaded || fontsError ? content : null}
      <StatusBar style="auto" />
    </ThemeProvider>
  );
}
