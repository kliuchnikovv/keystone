// Run the mock hub for manual development: `npm run mock-hub [-- --port 8080 --token secret]`.
// It also drifts power_w and flips the occupancy sensor now and then so a UI has
// live events to show.
import { MockHub } from './hub';
import { toHex } from '../../src/devicekeycore';

function arg(name: string, fallback: string): string {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 && process.argv[i + 1] ? (process.argv[i + 1] as string) : fallback;
}

const port = Number(arg('port', '8080'));
const token = arg('token', 'dev-token');
const hub = await MockHub.start({ port, token });
console.log(`mock hub listening on ${hub.url} (token: ${token})`);
// The app and hub-check need this to open a sealed channel, exactly as they need
// the real hub's key from its console.
console.log(`channel key: ${toHex(hub.channelPub)}`);
// A device has to be enrolled for a newcomer to have anybody to ask; without
// this a knock at the mock is refused, as it is on a blank hub.
hub.everEnrolled = true;

setInterval(() => {
  hub.setValue(0x0100, 0x13, Math.round(Math.random() * 40));
}, 3000);
setInterval(() => {
  const cur = hub.entities.find((e) => e.id === 0x0102)?.attrs[0]?.value;
  hub.setValue(0x0102, 0x50, !cur);
}, 11000);

// A remote, so the setup screen can be driven by hand. It presses its own keys in a loop —
// the top one, the bottom one, then the top one twice — which is what a person does while
// setting it up, and it is the only way to see the rows appear and light up without a
// remote on the desk.
const REMOTE = 0x0104;
hub.simulateJoin(REMOTE, 'remote1', 'button');
const CODES = [5, 6, 2];
let n = 0;
setInterval(() => {
  hub.press(REMOTE, CODES[n % CODES.length]!);
  n += 1;
}, 7000);

process.on('SIGINT', () => {
  void hub.close().then(() => process.exit(0));
});
