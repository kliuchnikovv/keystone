// Is the hub visible on the LAN the way a phone finds it before it asks for
// the setup code?  The Matter bridge answers DNS-SD on `_matter._tcp` —
// the phone (Apple Home, Google Home) looks for exactly that service, and the
// TXT record carries the pairing code the phone will ask for.
//
//   npm run matter-discover [-- --wait 3]
//
// Prints the service instance, the host, and the TXT records — `MatterPairingCode`
// is the code the phone expects; it must be the same code the app shows.
import dgram from 'node:dgram';
import { buildQuery, parsePacket, type DnsRecord } from '../src/protocol/mdns';

const SERVICE = '_matter._tcp.local';

const i = process.argv.indexOf('--wait');
const waitMs = Math.max(1, Number(i >= 0 ? process.argv[i + 1] : 3)) * 1000;

const sock = dgram.createSocket({ type: 'udp4', reuseAddr: true });
const records: DnsRecord[] = [];
sock.on('message', (m) => {
  try { records.push(...parsePacket(m)); } catch { /* not ours / malformed: ignore */ }
});
sock.on('error', (e) => { console.error(`mDNS socket: ${e.message}`); process.exit(1); });
sock.bind(5353, () => {
  try { sock.addMembership('224.0.0.251'); } catch (e) { console.error(`cannot join the mDNS group: ${(e as Error).message}`); process.exit(1); }
  const q = buildQuery(SERVICE, 'PTR');
  sock.send(q, 5353, '224.0.0.251');
  setTimeout(() => sock.send(q, 5353, '224.0.0.251'), 800); // one retry: packets get lost
  setTimeout(() => {
    sock.close();
    const ptr = records.find((r) => r.type === 'PTR' && r.name.toLowerCase() === SERVICE);
    if (!ptr) { console.log('no _matter._tcp service on the LAN'); process.exit(1); }
    console.log('service instance:', ptr.ptr);
    for (const r of records) {
      if (r.type === 'TXT') {
        console.log('TXT', r.name);
        for (const t of r.txt ?? []) console.log('   ', t);
      } else if (r.type === 'SRV') {
        console.log('SRV', r.name, `port=${r.srv?.port}`, `target=${r.srv?.target}`);
      } else if (r.type === 'A') {
        console.log('A  ', r.name, r.a);
      }
    }
    process.exit(0);
  }, waitMs);
});
