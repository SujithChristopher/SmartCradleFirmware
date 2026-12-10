<script lang="ts">
  // Settings tab: cradle address (this tablet), the box's Wi-Fi (over Bluetooth) and the
  // drop-off thresholds (read-only; they are changed over USB or /api/settings on purpose).
  import { api, board, setManualHost, type ControllerSettings } from './board.svelte';
  import BoxWifi from './BoxWifi.svelte';

  /** Restart the video stream / discovery after the address changed. */
  let { onHostChange }: { onHostChange: () => void } = $props();

  let hostInput = $state(board.manualHost);
  let settings = $state<ControllerSettings | null>(null);
  let settingsError = $state('');

  function applyHost() {
    setManualHost(hostInput);
    board.status = null;
    board.host = board.manualHost;
    onHostChange();
  }

  async function loadSettings() {
    if (!board.host) return;
    try {
      settings = await api<ControllerSettings>('GET', '/api/settings');
      settingsError = '';
    } catch (e) {
      settingsError = String(e);
    }
  }

  // Load when the tab opens, and again whenever the box is (re)found.
  $effect(() => {
    if (board.host) loadSettings();
  });

  const s = (ms: number) => `${(ms / 1000).toLocaleString()} s`;
  const rows = $derived(
    settings
      ? [
          ['Baby: weight at least', `${settings.baby_g} g`],
          ['Object: weight at least', `${settings.object_g} g`],
          ['Door unlocked for', s(settings.unlock_window_ms)],
          ['Weight settles for', s(settings.settle_ms)],
          ['Front door open at most', s(settings.hold_open_limit_ms)],
          ['Weight change must last', s(settings.weight_persist_ms)],
          ['Over-temperature alarm at', `${settings.over_temp_c} °C`],
          ['Scale calibration factor', String(settings.cal_factor)],
          ['Alarm unit required', settings.alarm_required ? 'yes' : 'no (bench mode)'],
        ]
      : [],
  );
</script>

<div class="settings">
  <section class="card">
    <h2>Cradle address</h2>
    <div class="row">
      <input
        placeholder="Automatic (find on network)"
        bind:value={hostInput}
        onkeydown={(e) => e.key === 'Enter' && applyHost()}
      />
      <button onclick={applyHost}>Connect</button>
    </div>
    <p class="hint">Leave empty to find the cradle automatically on the same Wi-Fi.</p>
    {#if board.status}
      <p class="hint">
        {board.host} · up {Math.floor(board.status.uptime_s / 60)} min · Wi-Fi {board.status.rssi} dBm · free RAM
        {Math.round(board.status.free_heap / 1024)} KB
      </p>
    {/if}
  </section>

  <BoxWifi onRediscover={onHostChange} />

  <section class="card">
    <h2>Thresholds</h2>
    {#if rows.length}
      <table>
        <tbody>
          {#each rows as [k, v]}
            <tr><td>{k}</td><td>{v}</td></tr>
          {/each}
        </tbody>
      </table>
      <p class="hint">Read-only here. Changed over USB on the box.</p>
    {:else}
      <p class="hint">{settingsError || (board.host ? 'Loading…' : 'Waiting for the cradle…')}</p>
    {/if}
  </section>
</div>

<style>
  .settings {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(340px, 1fr));
    gap: 16px;
    align-items: start;
  }
  .row {
    display: flex;
    gap: 10px;
  }
  input {
    flex: 1;
    min-width: 0;
    font: inherit;
    color: var(--text);
    background: #0f1526;
    border: 1px solid var(--line);
    border-radius: 10px;
    min-height: 44px;
    padding: 0 12px;
    user-select: text;
  }
  .hint {
    color: var(--muted);
    font-size: 13px;
    margin: 10px 0 0;
  }
  table {
    width: 100%;
    border-collapse: collapse;
  }
  td {
    padding: 8px 0;
    border-bottom: 1px solid var(--line);
  }
  td:last-child {
    text-align: right;
    font-variant-numeric: tabular-nums;
  }
</style>
