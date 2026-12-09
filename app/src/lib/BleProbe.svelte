<script lang="ts">
  // TEMPORARY (Task 1 of the tablet plan, removed in Task 6): proves the BLE plugin on the tablet
  // against the box's real setup service. Open setup mode first (USB "setup" or 5 s reset hold).
  import {
    checkPermissions,
    connect,
    disconnectAll,
    getConnectedDevices,
    setAndroidMtu,
    startScan,
    stopScan,
    type BleDevice,
  } from '@mnlphlp/plugin-blec';

  const uuid = (n: string) => `5c0a${n}-7a1e-4f6b-9c2d-3e1b8a4d0c01`;
  const SVC = uuid('1000'), NETWORKS = uuid('1001'), SSID = uuid('1002'), RESULT = uuid('1005');

  let lines = $state<string[]>([]);
  let busy = $state(false);
  const log = (s: string) => (lines = [...lines, s]);

  async function run() {
    busy = true;
    lines = [];
    try {
      log(`permissions: ${await checkPermissions(true)}`);
      const found = new Map<string, BleDevice>();
      // A box we're still connected to doesn't advertise: reuse that connection.
      for (const d of await getConnectedDevices()) if (d.name?.startsWith('SmartCradle')) found.set(d.address, d);
      if (!found.size) await startScan((devs) => {
        for (const d of devs) if (d.name?.startsWith('SmartCradle')) found.set(d.address, d);
      }, 5000);
      if (!found.size) await new Promise((r) => setTimeout(r, 5200));
      await stopScan().catch(() => {});
      const box = [...found.values()][0];
      if (!box) return log('scan: no SmartCradle found (is setup mode open?)');
      log(`scan: ${box.name} ${box.address} rssi ${box.rssi} bonded ${box.isBonded}`);

      const c = await connect(box.address, () => log('disconnected'));
      log('connected');
      await setAndroidMtu(247).catch((e) => log(`mtu: ${e}`));
      log(`mtu ${await c.getMtu()}`);
      // First authenticated read: Android should show its PIN dialog here.
      log(`networks: ${(await c.readString(NETWORKS, SVC)).slice(0, 160)}`);
      await c.sendString(SSID, 'probe-ssid', 'withResponse', SVC);
      log('wrote ssid "probe-ssid"');
      let notes = 0;
      await c.subscribeString(RESULT, SVC, (s) => log(`notify #${++notes}: ${s}`));
      log(`result: ${await c.readString(RESULT, SVC)}`);
      await new Promise((r) => setTimeout(r, 3000));
      await c.unsubscribe(RESULT, SVC).catch(() => {});
      await c.disconnect();
      log('done');
    } catch (e) {
      log(`error: ${e}`);
    } finally {
      await disconnectAll().catch(() => {});
      busy = false;
    }
  }
</script>

<section class="card">
  <h3>BLE probe (temporary)</h3>
  <button onclick={run} disabled={busy}>{busy ? 'Running…' : 'Run BLE probe'}</button>
  <pre>{lines.join('\n')}</pre>
</section>

<style>
  pre {
    white-space: pre-wrap;
    word-break: break-all;
    font-size: 12px;
    margin: 10px 0 0;
    max-height: 320px;
    overflow: auto;
  }
</style>
