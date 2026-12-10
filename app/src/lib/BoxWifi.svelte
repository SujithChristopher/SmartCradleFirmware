<script lang="ts">
  // Settings card: move the box to another Wi-Fi router over Bluetooth (see boxwifi.ts).
  import { onDestroy } from 'svelte';
  import type { BleDevice } from '@mnlphlp/plugin-blec';
  import { board, setManualHost } from './board.svelte';
  import {
    applyNetwork,
    closeBox,
    findBoxes,
    listNetworks,
    openBox,
    type NetResult,
    type Network,
  } from './boxwifi';

  /** Called after the box changed network, so the page restarts discovery. */
  let { onRediscover }: { onRediscover: () => void } = $props();

  type Step = 'start' | 'searching' | 'pick' | 'opening' | 'form' | 'switching' | 'done';
  let step = $state<Step>('start');
  let boxes = $state<BleDevice[]>([]);
  let box = $state<BleDevice | null>(null);
  let networks = $state<Network[]>([]);
  let ssid = $state('');
  let password = $state('');
  let showPassword = $state(false);
  let error = $state('');
  let done = $state<NetResult | null>(null);
  let guard: ReturnType<typeof setTimeout> | undefined;

  const ERRORS: Record<string, string> = {
    'box busy': 'The box is in the middle of a drop-off. Try again when it is idle.',
    'wrong password': 'Wrong Wi-Fi password. The box stayed on its old network.',
    'not found': 'The box cannot see that network. It stayed on its old network.',
    timeout:
      'The box could not join that network in 20 s (wrong password or weak signal). It stayed on its old network.',
    'bad ssid': 'Enter a network name (at most 32 characters).',
    'bad password': 'A Wi-Fi password has 8 to 63 characters (leave it empty for an open network).',
    'already switching': 'The box is already switching networks. Wait a moment.',
  };

  async function search() {
    error = '';
    boxes = [];
    step = 'searching';
    try {
      await findBoxes((d) => (boxes = d));
    } catch (e) {
      error = String(e);
    }
    if (step === 'searching') step = 'pick';
  }

  async function choose(d: BleDevice) {
    box = d;
    error = '';
    step = 'opening';
    try {
      await openBox(d.address);
    } catch (e) {
      error = `Could not connect to ${d.name}: ${e}`;
      step = 'pick';
      return;
    }
    await refreshNetworks(true);
  }

  async function refreshNetworks(first = false) {
    try {
      networks = await listNetworks();
      step = 'form';
    } catch (e) {
      // The first protected read is where Android pairs: a failure on an unpaired box is the PIN.
      error =
        first && box && !box.isBonded
          ? 'Wrong PIN or pairing cancelled. Search again and enter the PIN from the label on the box.'
          : `Could not read the networks: ${e}`;
      await closeBox();
      step = 'start';
    }
  }

  async function apply() {
    error = '';
    step = 'switching';
    const name = ssid;
    // The box reports within ~20 s (connect timeout) plus the switch back; stop waiting after 45 s.
    guard = setTimeout(() => {
      if (step === 'switching') {
        error = 'No answer from the box. Check the box, then search again.';
        closeBox();
        step = 'start';
      }
    }, 45_000);
    try {
      await applyNetwork(name, password, (r) => {
        if (step !== 'switching') return;
        if (r.state === 'connected') {
          clearTimeout(guard);
          done = r;
          step = 'done';
          password = '';
          // The box may now have a new address: find it again.
          setManualHost('');
          board.status = null;
          board.host = '';
          onRediscover();
          closeBox();
        } else if (r.state === 'failed') {
          clearTimeout(guard);
          error = ERRORS[r.error ?? ''] ?? `The switch failed: ${r.error ?? 'unknown error'}`;
          step = 'form';
        }
      });
    } catch (e) {
      clearTimeout(guard);
      error = `Could not send the network to the box: ${e}`;
      step = 'form';
    }
  }

  function restart() {
    closeBox();
    error = '';
    done = null;
    box = null;
    step = 'start';
  }

  onDestroy(() => {
    clearTimeout(guard);
    closeBox();
  });
</script>

<section class="card">
  <h2>Box Wi-Fi</h2>

  {#if step === 'start' || step === 'searching' || step === 'pick'}
    <ol>
      <li>Make sure no drop-off is in progress.</li>
      <li>Hold the reset button inside the box for 5 seconds, until it beeps.</li>
      <li>Search, then tap the box.</li>
    </ol>
    <button onclick={search} disabled={step === 'searching'}>
      {step === 'searching' ? 'Searching…' : 'Search for the box'}
    </button>
    {#if boxes.length}
      <div class="list">
        {#each boxes as d (d.address)}
          <button class="item" onclick={() => choose(d)} disabled={step === 'searching'}>
            <span>{d.name}</span>
            <span class="muted">{d.isBonded ? 'paired' : 'new'} · {d.rssi} dBm</span>
          </button>
        {/each}
      </div>
    {:else if step === 'pick'}
      <p class="muted">No box found. Setup mode closes 5 minutes after the beep: hold reset again.</p>
    {/if}
  {:else if step === 'opening'}
    <p>Connecting to {box?.name}…</p>
    <p class="muted">
      If Android asks for a pairing code, enter the 6-digit PIN printed on the label inside the box.
    </p>
  {:else if step === 'form' || step === 'switching'}
    <p class="muted">Connected to {box?.name}. Pick the network the box should use.</p>
    <div class="list">
      {#each networks as n (n.ssid)}
        <button class="item" class:sel={n.ssid === ssid} onclick={() => (ssid = n.ssid)} disabled={step === 'switching'}>
          <span>{n.ssid}</span>
          <span class="muted">{n.open ? 'open' : '🔒'} · {n.rssi} dBm</span>
        </button>
      {:else}
        <p class="muted">The box sees no networks. You can still type a name.</p>
      {/each}
    </div>
    <button class="link" onclick={() => refreshNetworks()} disabled={step === 'switching'}>Refresh list</button>
    <label>
      Network name
      <input bind:value={ssid} maxlength="32" autocapitalize="off" autocomplete="off" spellcheck="false" />
    </label>
    <label>
      Password
      <span class="pw">
        <input
          type={showPassword ? 'text' : 'password'}
          bind:value={password}
          maxlength="63"
          autocapitalize="off"
          autocomplete="off"
          spellcheck="false"
          placeholder="empty for an open network"
        />
        <button onclick={() => (showPassword = !showPassword)}>{showPassword ? 'Hide' : 'Show'}</button>
      </span>
    </label>
    <div class="actions">
      <button class="primary" onclick={apply} disabled={!ssid || step === 'switching'}>
        {step === 'switching' ? `Connecting the box to ${ssid}…` : 'Apply'}
      </button>
      <button onclick={restart} disabled={step === 'switching'}>Cancel</button>
    </div>
  {:else if step === 'done' && done}
    <p class="ok">Box is now on {done.ssid} at {done.ip}.</p>
    <p class="muted">If this tablet is not on {done.ssid}, switch the tablet's Wi-Fi to it.</p>
    <button onclick={restart}>Done</button>
  {/if}

  {#if error}
    <p class="error">{error}</p>
  {/if}
</section>

<style>
  ol {
    margin: 0 0 12px;
    padding-left: 20px;
    line-height: 1.6;
  }
  p {
    margin: 0 0 10px;
  }
  .muted {
    color: var(--muted);
    font-size: 13px;
  }
  .list {
    display: flex;
    flex-direction: column;
    gap: 6px;
    margin: 12px 0 8px;
    max-height: 300px;
    overflow: auto;
  }
  .item {
    display: flex;
    justify-content: space-between;
    align-items: center;
    gap: 12px;
    text-align: left;
  }
  .item.sel {
    border-color: var(--accent);
    color: var(--accent);
  }
  .link {
    background: none;
    border: none;
    color: var(--accent);
    padding: 0;
    min-height: 32px;
  }
  label {
    display: flex;
    flex-direction: column;
    gap: 6px;
    margin-top: 12px;
    font-size: 13px;
    color: var(--muted);
  }
  input {
    font: inherit;
    color: var(--text);
    background: #0f1526;
    border: 1px solid var(--line);
    border-radius: 10px;
    min-height: 44px;
    padding: 0 12px;
    user-select: text;
  }
  .pw {
    display: flex;
    gap: 8px;
  }
  .pw input {
    flex: 1;
    min-width: 0;
  }
  .actions {
    display: flex;
    gap: 10px;
    margin-top: 16px;
  }
  .primary {
    background: #1d4f5a;
    border-color: var(--accent);
  }
  .ok {
    color: #7fd6b0;
    font-size: 17px;
  }
  .error {
    color: #ff8a8a;
    margin: 12px 0 0;
  }
</style>
