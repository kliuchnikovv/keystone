// Bluetooth-based hub setup (task #62, docs/ble-onboarding.md).
//
// Finds a Keystone hub in setup mode (hold BOOT for 5 s -> LED pulses blue),
// connects over GATT, reads its TLS fingerprint, lets the person pick their
// home Wi-Fi network and sends credentials + a generated token. No manual Wi-Fi
// switching, no setup code typing, no token or fingerprint fields.
import { useCallback, useEffect, useRef, useState } from 'react';
import {
  ActivityIndicator,
  KeyboardAvoidingView,
  Platform,
  Pressable,
  SafeAreaView,
  ScrollView,
  StyleSheet,
  Text,
  View,
} from './kit';
import { useDiscovery } from '../hooks/useDiscovery';
import { signalText, wifiRequest } from '../model/automation';
import { generateToken } from '../model/setup';
import {
  isKeystoneSetupAdvert,
  parseBleApplyStatus,
  parseBleHubInfo,
  parseBleScanFrame,
  type BleHubInfo,
  type BleWifiNetwork,
} from '../native/bleSetup';
import { hubUrl } from '../native/discovery';
import { keystoneNet } from '../native/module';
import type { NativeBleAdvertisement, NativeBleSetupEvent } from '../native/types';
import type { Settings } from '../settings';
import { Button, ErrorText, Input } from './controls';
import { Glyph } from './Glyph';
import { ScreenHeader } from './ScreenHeader';
import { useTheme } from './theme';

const FALLBACK_URL = 'wss://keystone.local:8443/ws';

type Step = 'scan' | 'connecting' | 'network' | 'applying' | 'finish';

interface FoundHub {
  id: string;
  name: string;
  rssi: number;
}

export interface BleSetupScreenProps {
  onCancel(): void;
  onFallbackAp(): void;
  onDone(settings: Settings): void;
}

export function BleSetupScreen({ onCancel, onFallbackAp, onDone }: BleSetupScreenProps) {
  const t = useTheme();
  const [step, setStep] = useState<Step>('scan');
  const [hubs, setHubs] = useState<FoundHub[]>([]);
  const [selectedName, setSelectedName] = useState('');
  const [info, setInfo] = useState<BleHubInfo | null>(null);
  const [networks, setNetworks] = useState<BleWifiNetwork[]>([]);
  const [scanningWifi, setScanningWifi] = useState(false);
  const [ssid, setSsid] = useState('');
  const [password, setPassword] = useState('');
  const [error, setError] = useState<string | null>(null);
  const [result, setResult] = useState<{ ssid: string; settings: Settings } | null>(null);

  const pendingSettings = useRef<{ ssid: string; settings: Settings } | null>(null);
  const scanAccum = useRef<BleWifiNetwork[]>([]);

  // Subscribe to BLE setup GATT events.
  useEffect(() => {
    const mod = keystoneNet();
    if (!mod?.bleSetupConnect) return;

    const sub = mod.addListener('onBleSetupEvent', (ev: NativeBleSetupEvent) => {
      switch (ev.kind) {
        case 'ready':
          setStep('network');
          setScanningWifi(true);
          scanAccum.current = [];
          setNetworks([]);
          mod.bleSetupScanWifi?.();
          break;
        case 'info': {
          const parsed = parseBleHubInfo(ev.data);
          if (parsed) setInfo(parsed);
          break;
        }
        case 'scanFrame': {
          const frame = parseBleScanFrame(ev.data);
          if (!frame) return;
          if (frame.frame === 0) scanAccum.current = [];
          for (const net of frame.nets) {
            const idx = scanAccum.current.findIndex((x) => x.ssid === net.ssid);
            if (idx >= 0) {
              if (net.rssi > scanAccum.current[idx]!.rssi) scanAccum.current[idx] = net;
            } else {
              scanAccum.current.push(net);
            }
          }
          if (frame.last) {
            const sorted = [...scanAccum.current].sort((a, b) => b.rssi - a.rssi);
            setNetworks(sorted);
            setScanningWifi(false);
          }
          break;
        }
        case 'applyStatus': {
          const status = parseBleApplyStatus(ev.data);
          if (!status) return;
          if (status.state === 'failed') {
            pendingSettings.current = null;
            setStep('network');
            setError(status.error);
          } else if (status.state === 'ok' && pendingSettings.current) {
            const cur = pendingSettings.current;
            const merged: Settings = {
              ...cur.settings,
              ...(status.ip ? { url: `wss://${status.ip}:8443/ws` } : {}),
              ...(status.token ? { token: status.token } : {}),
            };
            setResult({ ssid: cur.ssid, settings: merged });
            pendingSettings.current = null;
            setStep('finish');
          }
          break;
        }
        case 'disconnected':
          if (pendingSettings.current) {
            // Normal after apply: the hub joined Wi-Fi and closed BLE.
            setResult(pendingSettings.current);
            pendingSettings.current = null;
            setStep('finish');
          }
          break;
        case 'error':
          setScanningWifi(false);
          setError(ev.message);
          if (step === 'connecting') setStep('scan');
          else if (step === 'applying') setStep('network');
          break;
      }
    });

    return () => {
      sub.remove();
    };
  }, [step]);

  // Scan for Keystone hubs advertising the setup service while on step === 'scan'.
  useEffect(() => {
    if (step !== 'scan') return;
    const mod = keystoneNet();
    if (!mod) return;

    const sub = mod.addListener('onBleAdvertisement', (ad: NativeBleAdvertisement) => {
      if (!isKeystoneSetupAdvert(ad)) return;
      const name = ad.name ?? 'Keystone hub';
      setHubs((prev) => {
        const idx = prev.findIndex((h) => h.id === ad.id);
        if (idx >= 0) {
          const next = [...prev];
          next[idx] = { id: ad.id, name, rssi: ad.rssi };
          return next.sort((a, b) => b.rssi - a.rssi);
        }
        return [...prev, { id: ad.id, name, rssi: ad.rssi }].sort((a, b) => b.rssi - a.rssi);
      });
    });

    mod.startBleScan();
    return () => {
      sub.remove();
      mod.stopBleScan();
    };
  }, [step]);

  // Disconnect cleanly on unmount.
  useEffect(() => {
    return () => {
      keystoneNet()?.bleSetupDisconnect?.();
    };
  }, []);

  const connectHub = useCallback((hub: FoundHub) => {
    const mod = keystoneNet();
    if (!mod?.bleSetupConnect) {
      setError('Bluetooth setup is not available in this build.');
      return;
    }
    setError(null);
    setSelectedName(hub.name);
    setStep('connecting');
    mod.stopBleScan();
    mod.bleSetupConnect(hub.id);
  }, []);

  const rescanWifi = useCallback(() => {
    const mod = keystoneNet();
    if (!mod?.bleSetupScanWifi) return;
    setError(null);
    setScanningWifi(true);
    scanAccum.current = [];
    setNetworks([]);
    mod.bleSetupScanWifi();
  }, []);

  const reconnect = useCallback(async () => {
    const mod = keystoneNet();
    if (!mod?.bleSetupApply) {
      setError('Bluetooth setup is not available in this build.');
      return;
    }
    setError(null);
    setStep('applying');
    const token = await generateToken();
    const settings: Settings = {
      url: FALLBACK_URL,
      token,
      ...(info?.fp ? { fingerprint: info.fp } : {}),
    };
    pendingSettings.current = { ssid: info?.ssid ?? 'your Wi-Fi', settings };
    mod.bleSetupApply(JSON.stringify({ keep_wifi: true, token }));
    setTimeout(() => {
      if (pendingSettings.current) {
        setResult(pendingSettings.current);
        pendingSettings.current = null;
        setStep('finish');
      }
    }, 4000);
  }, [info]);

  const apply = useCallback(async () => {
    const r = wifiRequest(ssid, password);
    if (!r.ok) {
      setError(r.error);
      return;
    }
    const mod = keystoneNet();
    if (!mod?.bleSetupApply) {
      setError('Bluetooth setup is not available in this build.');
      return;
    }
    setError(null);
    setStep('applying');
    const token = await generateToken();
    const settings: Settings = {
      url: FALLBACK_URL,
      token,
      ...(info?.fp ? { fingerprint: info.fp } : {}),
    };
    pendingSettings.current = { ssid, settings };
    mod.bleSetupApply(JSON.stringify({ ssid, password, token }));
    // Safety net: if the hub shuts down BLE cleanly without firing an ok notify,
    // advance after 4 seconds so the person can connect via mDNS.
    setTimeout(() => {
      if (pendingSettings.current) {
        setResult(pendingSettings.current);
        pendingSettings.current = null;
        setStep('finish');
      }
    }, 4000);
  }, [ssid, password, info]);

  const cancel = useCallback(() => {
    keystoneNet()?.bleSetupAbort?.();
    keystoneNet()?.bleSetupDisconnect?.();
    onCancel();
  }, [onCancel]);

  return (
    <SafeAreaView style={[styles.screen, { backgroundColor: t.bg }]}>
      <KeyboardAvoidingView behavior={Platform.OS === 'ios' ? 'padding' : undefined} style={styles.screen}>
        <ScreenHeader
          title="Set up via Bluetooth"
          left={
            <Pressable accessibilityRole="button" accessibilityLabel="Back" onPress={cancel} style={styles.back} hitSlop={8}>
              <Glyph name="back" size={22} color={t.accent} />
            </Pressable>
          }
        />
        <ScrollView contentContainerStyle={styles.form} keyboardShouldPersistTaps="handled">
          {step === 'scan' && (
            <>
              <Text style={[styles.p, { color: t.muted }]}>
                Hold the <Text style={styles.mono}>BOOT</Text> button on the hub for 5 seconds until the LED pulses blue. Your phone will find it automatically.
              </Text>
              <View style={styles.searching}>
                <ActivityIndicator size="small" color={t.accent} />
                <Text style={{ color: t.muted }}>Looking for nearby hubs…</Text>
              </View>
              <View style={{ gap: 8, marginTop: 8 }}>
                {hubs.map((h) => (
                  <Pressable
                    key={h.id}
                    accessibilityRole="button"
                    accessibilityLabel={`Set up ${h.name}`}
                    onPress={() => connectHub(h)}
                    style={[styles.net, { borderColor: t.border, backgroundColor: t.card }]}
                  >
                    <Text style={{ color: t.text, fontWeight: '600', fontSize: 16 }}>{h.name}</Text>
                    <Text style={{ color: t.muted, fontSize: 12 }}>
                      {signalText(h.rssi)} · tap to connect
                    </Text>
                  </Pressable>
                ))}
              </View>
              <ErrorText text={error} />
              <Pressable accessibilityRole="button" accessibilityLabel="Use hub Wi-Fi instead" onPress={onFallbackAp} style={styles.fallback}>
                <Text style={{ color: t.accent, fontSize: 13, fontWeight: '600' }}>Use hub Wi-Fi instead</Text>
              </Pressable>
            </>
          )}

          {step === 'connecting' && (
            <View style={styles.busy}>
              <ActivityIndicator />
              <Text style={{ color: t.muted }}>Connecting to {selectedName}…</Text>
            </View>
          )}

          {step === 'network' && (
            <>
              <Text style={[styles.p, { color: t.muted }]}>
                Connected to <Text style={{ color: t.text, fontWeight: '600' }}>{info?.name || selectedName}</Text>.
                {info?.ssid ? ` Currently on ${info.ssid}.` : ' Choose your home Wi-Fi network.'}
              </Text>
              {info?.ssid ? (
                <View style={[styles.net, { borderColor: t.accent, backgroundColor: t.card, gap: 8, marginBottom: 12 }]}>
                  <Text style={{ color: t.text, fontWeight: '600', fontSize: 15 }}>
                    Already connected to {info.ssid}
                  </Text>
                  <Text style={{ color: t.muted, fontSize: 12.5, lineHeight: 18 }}>
                    Pair this phone without changing the hub's Wi-Fi or disconnecting other phones.
                  </Text>
                  <Button label="Reconnect this phone" onPress={() => void reconnect()} />
                </View>
              ) : null}
              <Button kind="plain" label={scanningWifi ? 'Scanning…' : 'Scan again'} onPress={rescanWifi} disabled={scanningWifi} />
              <View style={{ gap: 8, marginTop: 6 }}>
                {networks.map((n) => (
                  <Pressable
                    key={n.ssid}
                    accessibilityRole="button"
                    accessibilityLabel={`Network ${n.ssid}`}
                    onPress={() => {
                      setSsid(n.ssid);
                      if (n.sec === 'open') setPassword('');
                    }}
                    style={[styles.net, { borderColor: ssid === n.ssid ? t.accent : t.border, backgroundColor: t.card }]}
                  >
                    <Text style={{ color: t.text, fontWeight: '600' }}>{n.ssid}</Text>
                    <Text style={{ color: t.muted, fontSize: 12 }}>
                      {signalText(n.rssi)} · {n.sec === 'open' ? 'open' : n.sec.toUpperCase()}
                    </Text>
                  </Pressable>
                ))}
              </View>
              <View style={{ gap: 8, marginTop: 12 }}>
                <Input label="Network name" value={ssid} onChangeText={setSsid} placeholder="network name" />
                <Input label="Wi-Fi password" value={password} onChangeText={setPassword} placeholder="leave empty for an open network" secureTextEntry />
              </View>
              <ErrorText text={error} />
              <View style={styles.row}>
                <Button kind="plain" label="Cancel" onPress={cancel} />
                <Button label="Connect hub" onPress={() => void apply()} />
              </View>
            </>
          )}

          {step === 'applying' && (
            <View style={styles.busy}>
              <ActivityIndicator />
              <Text style={{ color: t.muted }}>Sending Wi-Fi settings to the hub…</Text>
            </View>
          )}

          {step === 'finish' && result && (
            <Finish ssid={result.ssid} settings={result.settings} onDone={onDone} onBack={cancel} />
          )}
        </ScrollView>
      </KeyboardAvoidingView>
    </SafeAreaView>
  );
}

function Finish({
  ssid,
  settings,
  onDone,
  onBack,
}: {
  ssid: string;
  settings: Settings;
  onDone(s: Settings): void;
  onBack(): void;
}) {
  const t = useTheme();
  const discovery = useDiscovery();
  const found = discovery.hubs.find((h) => h.tls) ?? null;
  const go = () => onDone({ ...settings, url: found ? hubUrl(found) : settings.url });
  return (
    <>
      <Text style={[styles.p, { color: t.text, fontWeight: '600' }]}>The hub is joining {ssid}.</Text>
      <Text style={[styles.p, { color: t.muted }]}>
        This takes about 15–30 seconds.
        {discovery.available ? (found ? ' The hub has been found on your network.' : ' Looking for it…') : ''}
      </Text>
      <Button label={found ? 'Connect to the hub' : 'Connect'} onPress={go} />
      <View style={styles.row}>
        <Button kind="plain" label="Back" onPress={onBack} />
      </View>
    </>
  );
}

const styles = StyleSheet.create({
  screen: { flex: 1 },
  form: { padding: 20, maxWidth: 480, width: '100%', alignSelf: 'center', gap: 8 },
  p: { fontSize: 14.5, lineHeight: 21, marginBottom: 8 },
  mono: { fontFamily: Platform.select({ ios: 'Menlo', android: 'monospace', default: 'monospace' }) },
  searching: { flexDirection: 'row', alignItems: 'center', gap: 8, marginVertical: 4 },
  busy: { alignItems: 'center', gap: 12, marginTop: 32 },
  row: { flexDirection: 'row', justifyContent: 'flex-end', gap: 8, marginTop: 18 },
  net: { borderWidth: 1, borderRadius: 12, paddingHorizontal: 14, paddingVertical: 11 },
  fallback: { marginTop: 18, alignSelf: 'center', paddingVertical: 8 },
  back: { width: 44, height: 44, alignItems: 'center', justifyContent: 'center' },
});
