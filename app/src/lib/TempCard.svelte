<script lang="ts">
  // Temperature from the DS18B20 probe (polled via /api/status by the page) with a
  // 15-minute history line.
  import { untrack } from 'svelte';
  import { board } from './board.svelte';

  let history = $state<{ t: number; c: number }[]>([]);
  const WINDOW_MS = 15 * 60 * 1000;

  $effect(() => {
    const c = board.status?.temp_c;
    if (c == null) return;
    const t = Date.now();
    untrack(() => (history = [...history.filter((p) => t - p.t < WINDOW_MS), { t, c }]));
  });

  const temp = $derived(board.status?.temp_c ?? null);
  const level = $derived(
    temp == null ? 'none' : temp < 18 ? 'cold' : temp > 26 ? 'warm' : 'ok',
  );
  const label = $derived(
    { none: 'No reading', cold: 'Cool', warm: 'Warm', ok: 'Comfortable' }[level],
  );

  const W = 260, H = 56;
  const path = $derived.by(() => {
    if (history.length < 2) return '';
    const cs = history.map((p) => p.c);
    let lo = Math.min(...cs), hi = Math.max(...cs);
    if (hi - lo < 1) {
      const m = (hi + lo) / 2;
      lo = m - 0.5;
      hi = m + 0.5;
    }
    const t1 = history[history.length - 1].t, t0 = t1 - WINDOW_MS;
    return history
      .map((p, i) => {
        const x = ((p.t - t0) / WINDOW_MS) * W;
        const y = H - 4 - ((p.c - lo) / (hi - lo)) * (H - 8);
        return `${i ? 'L' : 'M'}${x.toFixed(1)},${y.toFixed(1)}`;
      })
      .join(' ');
  });
  const range = $derived.by(() => {
    if (history.length < 2) return '';
    const cs = history.map((p) => p.c);
    return `${Math.min(...cs).toFixed(1)}–${Math.max(...cs).toFixed(1)} °C`;
  });
</script>

<section class="card">
  <h2>Temperature</h2>
  <div class="row">
    <div class="value {level}">
      {temp == null ? '--' : temp.toFixed(1)}<small>°C</small>
    </div>
    <div class="label {level}">{label}</div>
  </div>
  {#if path}
    <svg viewBox="0 0 {W} {H}" preserveAspectRatio="none" aria-label="Temperature, last 15 minutes">
      <path d={path} fill="none" stroke="currentColor" stroke-width="2" vector-effect="non-scaling-stroke" />
    </svg>
    <div class="foot">Last 15 min · {range}</div>
  {:else}
    <div class="foot">{board.status ? 'Collecting history…' : 'Waiting for the cradle…'}</div>
  {/if}
</section>

<style>
  .row {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
  }
  .value {
    font-size: 44px;
    font-weight: 600;
    font-variant-numeric: tabular-nums;
    line-height: 1.1;
  }
  .value small {
    font-size: 18px;
    font-weight: 400;
    margin-left: 3px;
    color: var(--muted);
  }
  .label {
    font-size: 14px;
    padding: 4px 10px;
    border-radius: 999px;
    background: #1c2438;
  }
  .ok { color: #7fd6b0; }
  .cold { color: #7fb6ff; }
  .warm { color: #ffb27a; }
  .none { color: var(--muted); }
  svg {
    width: 100%;
    height: 56px;
    margin-top: 10px;
    color: var(--accent);
  }
  .foot {
    font-size: 12px;
    color: var(--muted);
    margin-top: 4px;
  }
</style>
