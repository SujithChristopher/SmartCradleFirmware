<script lang="ts">
  // Speaker on the cradle: melodies, a test tone, volume.
  import { api, board, toast } from './board.svelte';

  const NAMES: Record<string, string> = {
    twinkle: 'Twinkle Twinkle',
    brahms: "Brahms' Lullaby",
    chime: 'Chime',
    beep: 'Beep',
  };

  let repeat = $state(false);
  let volume = $state(80);
  let volumeTouched = false;

  $effect(() => {
    const v = board.status?.audio.volume;
    if (v != null && !volumeTouched) volume = v;
  });

  const playing = $derived(board.status?.audio.playing ?? '');
  const melodies = $derived(board.status?.audio.melodies ?? []);

  async function call(path: string) {
    try {
      await api('POST', path);
    } catch (e) {
      toast(String(e), true);
    }
  }
  function play(m: string) {
    call(`/api/audio/play?melody=${encodeURIComponent(m)}&repeat=${repeat ? 1 : 0}`);
    if (board.status) board.status.audio.playing = m;
  }
  function stop() {
    call('/api/audio/stop');
    if (board.status) board.status.audio.playing = '';
  }
  function setVolume() {
    volumeTouched = true;
    call(`/api/audio/volume?value=${volume}`);
  }
</script>

<section class="card">
  <h2>
    Speaker
    {#if playing}<span class="now">♪ {NAMES[playing] ?? playing}</span>{/if}
  </h2>
  <div class="grid">
    {#each melodies as m}
      <button class:active={playing === m} disabled={!board.status} onclick={() => play(m)}>
        {NAMES[m] ?? m}
      </button>
    {/each}
  </div>
  <div class="row">
    <label class="toggle">
      <input type="checkbox" bind:checked={repeat} />
      Repeat
    </label>
    <button class="stop" disabled={!playing} onclick={stop}>■ Stop</button>
  </div>
  <label class="vol">
    <span>Volume</span>
    <input type="range" min="0" max="100" step="5" bind:value={volume} onchange={setVolume} disabled={!board.status} />
    <b>{volume}%</b>
  </label>
</section>

<style>
  .now {
    font-size: 13px;
    font-weight: 400;
    color: var(--accent);
    margin-left: 8px;
  }
  .grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 8px;
  }
  .grid button.active {
    border-color: var(--accent);
    color: var(--accent);
  }
  .row {
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-top: 12px;
  }
  .toggle {
    display: flex;
    gap: 8px;
    align-items: center;
    font-size: 14px;
  }
  .toggle input {
    width: 20px;
    height: 20px;
  }
  .stop {
    min-width: 96px;
  }
  .vol {
    display: flex;
    align-items: center;
    gap: 10px;
    margin-top: 12px;
    font-size: 14px;
  }
  .vol input {
    flex: 1;
  }
  .vol b {
    width: 44px;
    text-align: right;
    font-variant-numeric: tabular-nums;
  }
</style>
