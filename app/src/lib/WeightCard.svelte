<script lang="ts">
  // Load-cell weight (cradle.weight_g from /api/status, polled by the page) with a 60 s line.
  import { untrack } from 'svelte';
  import { board } from './board.svelte';

  let history = $state<{ t: number; g: number }[]>([]);
  const WINDOW_MS = 60_000;

  $effect(() => {
    const g = board.status?.cradle?.weight_g;
    if (g == null) return;
    const t = Date.now();
    untrack(() => (history = [...history.filter((p) => t - p.t < WINDOW_MS), { t, g }]));
  });

  const cradle = $derived(board.status?.cradle ?? null);
  const grams = $derived(cradle ? Math.round(cradle.weight_g) : null);
  // E02 = saturated, uncalibrated or tare failed: the number is raw counts, not grams.
  const uncalibrated = $derived(!!cradle?.faults.some((f) => f.code === 2));

  const W = 260, H = 56;
  const path = $derived.by(() => {
    if (history.length < 2) return '';
    const gs = history.map((p) => p.g);
    let lo = Math.min(...gs), hi = Math.max(...gs);
    if (hi - lo < 10) {
      const m = (hi + lo) / 2;
      lo = m - 5;
      hi = m + 5;
    }
    const t1 = history[history.length - 1].t, t0 = t1 - WINDOW_MS;
    return history
      .map((p, i) => {
        const x = ((p.t - t0) / WINDOW_MS) * W;
        const y = H - 4 - ((p.g - lo) / (hi - lo)) * (H - 8);
        return `${i ? 'L' : 'M'}${x.toFixed(1)},${y.toFixed(1)}`;
      })
      .join(' ');
  });
  const range = $derived.by(() => {
    if (history.length < 2) return '';
    const gs = history.map((p) => p.g);
    return `${Math.round(Math.min(...gs))}–${Math.round(Math.max(...gs))} g`;
  });
</script>

<section class="card">
  <h2>Weight</h2>
  <div class="row">
    <div class="value" class:none={grams == null || uncalibrated}>
      {grams == null ? '--' : grams.toLocaleString()}<small>g</small>
    </div>
    {#if cradle && !cradle.scale_ok}
      <div class="label bad">Scale fault</div>
    {:else if uncalibrated}
      <div class="label warn">Not calibrated</div>
    {/if}
  </div>
  {#if path}
    <svg viewBox="0 0 {W} {H}" preserveAspectRatio="none" aria-label="Weight, last 60 seconds">
      <path d={path} fill="none" stroke="currentColor" stroke-width="2" vector-effect="non-scaling-stroke" />
    </svg>
    <div class="foot">Last 60 s · {range}</div>
  {:else}
    <div class="foot">{cradle ? 'Collecting history…' : 'Waiting for the cradle…'}</div>
  {/if}
</section>

<style>
  .row {
    display: flex;
    flex-wrap: wrap;
    gap: 6px 12px;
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
  .none {
    color: var(--muted);
  }
  .label {
    font-size: 14px;
    padding: 4px 10px;
    border-radius: 999px;
    background: #1c2438;
    white-space: nowrap;
  }
  .bad {
    color: #ff8a8a;
  }
  .warn {
    color: #ffb27a;
  }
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
