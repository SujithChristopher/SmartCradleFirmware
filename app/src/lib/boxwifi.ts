// Moving the box to another Wi-Fi router over Bluetooth (the box's setup service, see
// firmware/Cradle/ble_setup.cpp). The box only advertises in setup mode: hold its reset button
// for 5 s while it is idle. Every characteristic needs an encrypted, PIN-authenticated link, so
// the first read on a new tablet makes Android show its pairing dialog.
import {
  checkPermissions,
  connect,
  disconnectAll,
  getConnectedDevices,
  setAndroidMtu,
  setTimeouts,
  startScan,
  stopScan,
  type BleConnection,
  type BleDevice,
} from '@mnlphlp/plugin-blec';

const uuid = (n: string) => `5c0a${n}-7a1e-4f6b-9c2d-3e1b8a4d0c01`;
const SERVICE = uuid('1000');
const NETWORKS = uuid('1001');
const SSID = uuid('1002');
const PASSWORD = uuid('1003');
const APPLY = uuid('1004');
const RESULT = uuid('1005');

export type Network = { ssid: string; rssi: number; open: boolean };
export type NetResult = {
  state: 'idle' | 'connecting' | 'connected' | 'failed';
  ssid?: string;
  ip?: string;
  error?: string;
};

const isBox = (d: BleDevice) => !!d.name?.startsWith('SmartCradle-');
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

let conn: BleConnection | null = null;
let subscribed = false;

/** Scan `ms` for boxes in setup mode. A box this tablet is still connected to doesn't
 *  advertise, so connected boxes are listed first. Resolves when the scan is over. */
export async function findBoxes(onFound: (d: BleDevice[]) => void, ms = 8000): Promise<void> {
  if (!(await checkPermissions(true))) throw new Error('Bluetooth permission was not granted');
  const found = new Map<string, BleDevice>();
  for (const d of await getConnectedDevices()) if (isBox(d)) found.set(d.address, d);
  if (found.size) onFound([...found.values()]);
  const t0 = Date.now();
  await startScan((devs) => {
    let changed = false;
    for (const d of devs) {
      if (isBox(d)) {
        found.set(d.address, d);
        changed = true;
      }
    }
    if (changed) onFound([...found.values()]);
  }, ms);
  // startScan may return before or after the scan window: wait out whatever is left.
  const left = ms - (Date.now() - t0);
  if (left > 0) await sleep(left);
  await stopScan().catch(() => {});
}

/** Connect to a box found by findBoxes. */
export async function openBox(address: string): Promise<void> {
  await closeBox();
  // The MTU is requested while connecting; the networks list is up to ~500 bytes.
  await setAndroidMtu(247);
  // The first read waits while the user types the PIN in Android's pairing dialog.
  await setTimeouts({ read: 60_000 });
  conn = await connect(address, () => {
    conn = null;
    subscribed = false;
  });
}

/** Networks the box can see, strongest first. The first call on a new tablet triggers pairing. */
export async function listNetworks(): Promise<Network[]> {
  if (!conn) throw new Error('Not connected to a box');
  const raw = await conn.readString(NETWORKS, SERVICE);
  const list = JSON.parse(raw) as Network[];
  return Array.isArray(list) ? list : [];
}

/** Send the network and start the switch. `onResult` gets every result notification
 *  (connecting, then connected or failed). An empty password means an open network. */
export async function applyNetwork(
  ssid: string,
  password: string,
  onResult: (r: NetResult) => void,
): Promise<void> {
  if (!conn) throw new Error('Not connected to a box');
  const parse = (s: string) => {
    try {
      onResult(JSON.parse(s) as NetResult);
    } catch {
      /* ignore a malformed notification */
    }
  };
  if (!subscribed) {
    await conn.subscribeString(RESULT, SERVICE, parse);
    subscribed = true;
  }
  await conn.sendString(SSID, ssid, 'withResponse', SERVICE);
  // Always written, so a password from an earlier attempt can't stick to an open network.
  await conn.sendString(PASSWORD, password, 'withResponse', SERVICE);
  await conn.sendString(APPLY, '1', 'withResponse', SERVICE);
  // A refused apply ("box busy", "bad password") may be reported before the subscription
  // delivers anything: read the result once as well.
  parse(await conn.readString(RESULT, SERVICE));
}

/** Disconnect from the box (safe to call when not connected). */
export async function closeBox(): Promise<void> {
  const c = conn;
  conn = null;
  if (c && subscribed) await c.unsubscribe(RESULT, SERVICE).catch(() => {});
  subscribed = false;
  await disconnectAll().catch(() => {});
}
