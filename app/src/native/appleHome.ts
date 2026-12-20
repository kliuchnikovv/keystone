// Open Apple Home's own "Add Accessory" sheet from inside Keystone (iOS only).
//
// Passing the hub's setup payload to MatterSupport needs the entitlement
// `com.apple.developer.matter.allow-setup-payload`, which free Personal dev
// teams don't carry (see plugins/withMatterSupport.cjs). So we open the sheet
// WITHOUT a payload: the system shows its stock scanner / manual-code UI, and
// the hub's own `_matterc._udp` advertisement (reflected to the LAN by the
// Thread Border Router) lets Home find it as an in-network device — one tap
// instead of hunting through Home → + → Add Accessory → More Options.
import { keystoneNet } from './module';

/** True when the native hand-off is callable on this build (iOS with the module). */
export function canOpenAppleHomeAddAccessory(): boolean {
  const mod = keystoneNet();
  return !!mod && typeof mod.openAppleHomeAddAccessory === 'function';
}

/**
 * Ask Apple to open its Add Accessory sheet. Resolves after the person's flow
 * is done; rejects on cancel or failure. Returns false (synchronously) when
 * the native path is not available here — then the UI keeps the manual
 * code / QR instructions.
 */
export async function openAppleHomeAddAccessory(
  ecosystemName: string,
  homeName: string,
): Promise<true | false> {
  const mod = keystoneNet();
  if (!mod || typeof mod.openAppleHomeAddAccessory !== 'function') return false;
  await mod.openAppleHomeAddAccessory(ecosystemName, homeName);
  return true;
}
