<script lang="ts">
  import { api, board, setManualHost, toasts, type Status } from '$lib/board.svelte';
  import LiveVideo from '$lib/LiveVideo.svelte';
  import TempCard from '$lib/TempCard.svelte';
  import WeightCard from '$lib/WeightCard.svelte';
  import StateBanner from '$lib/StateBanner.svelte';
  import SpeakerCard from '$lib/SpeakerCard.svelte';
  import FilesView from '$lib/FilesView.svelte';
  import BleProbe from '$lib/BleProbe.svelte';

  let tab = $state<'live' | 'files'>('live');
  let video: LiveVideo;
  let showSettings = $state(false);
  let hostInput = $state(board.manualHost);
  let poll: ReturnType<typeof setInterval>;

  async function refreshStatus() {
    if (!board.host) return;
    try {
      board.status = await api<Status>('GET', '/api/status');
      board.statusError = '';
    } catch (e) {
      board.statusError = String(e);
    }
  }

  async function applyHost() {
    setManualHost(hostInput);
    showSettings = false;
    board.status = null;
    board.host = board.manualHost;
    await video.stop();
    await video.start();
    refreshStatus();
  }

  // Poll faster while the Live tab is shown (weight and state change by the second there).
  $effect(() => {
    const ms = tab === 'live' ? 1000 : 2000;
    poll = setInterval(refreshStatus, ms);
    return () => clearInterval(poll);
  });

  $effect(() => {
    if (board.host) refreshStatus();
  });

  const online = $derived(!!board.status && !board.statusError);
</script>

<div class="app">
  <header>
    <h1>SmartCradle</h1>
    <nav class="tabs">
      <button class:on={tab === 'live'} onclick={() => (tab = 'live')}>Live</button>
      <button class:on={tab === 'files'} onclick={() => (tab = 'files')}>Files</button>
    </nav>
    <div class="right">
      {#if board.status?.temp_c != null}
        <span class="pill">🌡 {board.status.temp_c.toFixed(1)} °C</span>
      {/if}
      <button class="pill conn" class:ok={online} onclick={() => (showSettings = !showSettings)}>
        <span class="dot"></span>
        {online ? board.host : board.host ? `${board.host} (no reply)` : 'Searching…'}
      </button>
    </div>
  </header>

  {#if showSettings}
    <div class="settings card">
      <label>
        Cradle address
        <input
          placeholder="Automatic (find on network)"
          bind:value={hostInput}
          onkeydown={(e) => e.key === 'Enter' && applyHost()}
        />
      </label>
      <button onclick={applyHost}>Connect</button>
      <span class="hint">Leave empty to find the cradle automatically on the same Wi-Fi.</span>
      {#if board.status}
        <span class="hint">
          Up {Math.floor(board.status.uptime_s / 60)} min · Wi-Fi {board.status.rssi} dBm · free RAM {Math.round(
            board.status.free_heap / 1024,
          )} KB
        </span>
      {/if}
    </div>
  {/if}

  <StateBanner />

  <main>
    <div class="live" class:hidden={tab !== 'live'}>
      <div class="videocol">
        <LiveVideo bind:this={video} visible={tab === 'live'} />
      </div>
      <aside>
        <TempCard />
        <WeightCard />
        <SpeakerCard />
        <BleProbe />
      </aside>
    </div>
    {#if tab === 'files'}
      <div class="files"><FilesView /></div>
    {/if}
  </main>

  <div class="toasts">
    {#each toasts as t (t.id)}
      <div class="toast" class:error={t.error}>{t.text}</div>
    {/each}
  </div>
</div>

<style>
  :global(:root) {
    --bg: #0b1020;
    --card: #141b2d;
    --line: #26304a;
    --text: #e6ebf5;
    --muted: #8793ab;
    --accent: #5cc8d8;
    color-scheme: dark;
    font-family: system-ui, -apple-system, 'Segoe UI', Roboto, sans-serif;
    font-size: 15px;
    color: var(--text);
    background: var(--bg);
    -webkit-tap-highlight-color: transparent;
  }
  :global(body) {
    margin: 0;
    user-select: none;
  }
  :global(button) {
    font: inherit;
    color: var(--text);
    background: #1b2439;
    border: 1px solid var(--line);
    border-radius: 10px;
    padding: 0 14px;
    min-height: 44px;
    cursor: pointer;
  }
  :global(button:hover:not(:disabled)) {
    border-color: #3a4766;
  }
  :global(button:disabled) {
    opacity: 0.45;
    cursor: default;
  }
  :global(input[type='range']) {
    accent-color: var(--accent);
    height: 28px;
  }
  :global(.card) {
    background: var(--card);
    border-radius: 14px;
    padding: 16px;
  }
  :global(.card h2) {
    margin: 0 0 12px;
    font-size: 13px;
    font-weight: 600;
    text-transform: uppercase;
    letter-spacing: 0.06em;
    color: var(--muted);
  }

  .app {
    min-height: 100vh;
    display: flex;
    flex-direction: column;
  }
  header {
    display: flex;
    align-items: center;
    gap: 16px;
    padding: 10px 16px;
    border-bottom: 1px solid var(--line);
    flex-wrap: wrap;
  }
  h1 {
    font-size: 18px;
    margin: 0;
    letter-spacing: 0.02em;
  }
  .tabs {
    display: flex;
    gap: 4px;
    background: #10172a;
    padding: 4px;
    border-radius: 12px;
  }
  .tabs button {
    border: none;
    background: none;
    min-width: 90px;
    min-height: 38px;
  }
  .tabs button.on {
    background: #24304b;
  }
  .right {
    margin-left: auto;
    display: flex;
    gap: 8px;
    align-items: center;
  }
  .pill {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    background: #141b2d;
    border: 1px solid var(--line);
    border-radius: 999px;
    padding: 0 14px;
    min-height: 36px;
    font-size: 14px;
  }
  .dot {
    width: 9px;
    height: 9px;
    border-radius: 50%;
    background: #e0a14a;
  }
  .conn.ok .dot {
    background: #57d49a;
  }
  .settings {
    margin: 12px 16px 0;
    display: flex;
    flex-wrap: wrap;
    gap: 10px 14px;
    align-items: center;
  }
  .settings label {
    display: flex;
    gap: 10px;
    align-items: center;
  }
  .settings input {
    font: inherit;
    color: var(--text);
    background: #0f1526;
    border: 1px solid var(--line);
    border-radius: 10px;
    min-height: 42px;
    padding: 0 12px;
    width: 240px;
  }
  .hint {
    color: var(--muted);
    font-size: 13px;
    flex-basis: 100%;
  }
  main {
    flex: 1;
    padding: 16px;
  }
  .live {
    display: grid;
    grid-template-columns: minmax(0, 1fr) 320px;
    gap: 16px;
    align-items: start;
  }
  .live.hidden {
    display: none;
  }
  aside {
    display: flex;
    flex-direction: column;
    gap: 16px;
  }
  @media (max-width: 860px) {
    .live {
      grid-template-columns: 1fr;
    }
  }
  .toasts {
    position: fixed;
    left: 50%;
    bottom: 20px;
    transform: translateX(-50%);
    display: flex;
    flex-direction: column;
    gap: 8px;
    z-index: 50;
    max-width: calc(100vw - 32px);
  }
  .toast {
    background: #22304d;
    border: 1px solid #34456b;
    padding: 10px 16px;
    border-radius: 10px;
    font-size: 14px;
    box-shadow: 0 6px 20px rgba(0, 0, 0, 0.4);
    word-break: break-all;
  }
  .toast.error {
    background: #3a1d26;
    border-color: #6b2c3b;
  }
</style>
