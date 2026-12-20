// Add the Matter Bonjour services to the app's Info.plist.
//
// Apple's MatterSupport hand-off (`MatterAddDeviceRequest(topology:setupPayload:)`
// with the payload set) needs the entitlement
// `com.apple.developer.matter.allow-setup-payload`, which free Personal dev teams
// cannot carry — Xcode refuses the archive with "Personal development teams do
// not support the Matter Allow Setup Payload capability". The entitlement is
// gated to Matter ecosystem partners (Apple, Google, Samsung, …) and to paid
// Apple Developer Program accounts with an explicit approval. Keystone's status
// as an open hobby project does not clear that bar, so Stage B is **blocked by
// signing, not by code**. See docs/matter-backlog.md § "Hand-off to Apple Home".
//
// What we keep: the Matter Bonjour service names in the Info.plist. iOS Home
// app on the SAME network can then discover the hub as a commissionable device
// (`_matterc._udp`) and offer "Add Accessory → there is a new device" when the
// person opens Home — one tap less than typing the code. This works without
// any entitlement.
const { withInfoPlist } = require('@expo/config-plugins');

const MATTER_BONJOUR = ['_matter._tcp', '_matterc._udp', '_matterd._udp'];

/** @type {import('@expo/config-plugins').ConfigPlugin} */
function withMatterSupport(config) {
  return withInfoPlist(config, (cfg) => {
    const existing = Array.isArray(cfg.modResults.NSBonjourServices) ? cfg.modResults.NSBonjourServices : [];
    const set = new Set(existing);
    for (const s of MATTER_BONJOUR) set.add(s);
    cfg.modResults.NSBonjourServices = [...set];
    return cfg;
  });
}

module.exports = withMatterSupport;
