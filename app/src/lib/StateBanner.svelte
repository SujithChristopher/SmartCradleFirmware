<script lang="ts">
  // One-line summary of the drop-off box: state, cycle, faults, alarm link, bench/setup mode.
  // Calm with no faults, amber with any fault, red with a critical fault or when the box is
  // not reachable.
  import { board } from './board.svelte';

  const c = $derived(board.status?.cradle ?? null);
  const unreachable = $derived(!board.status || !!board.statusError);
  const level = $derived(
    unreachable || !c
      ? 'critical'
      : c.faults.some((f) => f.critical)
        ? 'critical'
        : c.faults.length
          ? 'fault'
          : 'calm',
  );
  const parts = $derived.by(() => {
    if (unreachable) return [board.host ? 'Box not reachable' : 'Box not reachable (searching…)'];
    if (!c) return ['Box firmware has no drop-off status'];
    const p = [c.state.replaceAll('_', ' ')];
    if (c.state !== 'IDLE') p.push(`cycle ${c.cycle}`);
    p.push(c.faults.length ? c.faults.map((f) => f.name).join(', ') : 'no faults');
    p.push(c.alarm_link ? 'alarm link OK' : 'alarm link lost');
    if (c.bench_mode) p.push('bench mode');
    if (c.setup_mode) p.push('setup mode');
    return p;
  });
</script>

<div class="banner {level}" role="status">
  {#each parts as p, i}
    {#if i}<span class="sep">·</span>{/if}
    <span class:state={i === 0}>{p}</span>
  {/each}
</div>

<style>
  .banner {
    margin: 12px 16px 0;
    padding: 10px 16px;
    border-radius: 12px;
    font-size: 15px;
    line-height: 1.5;
    display: flex;
    flex-wrap: wrap;
    gap: 0 8px;
  }
  .calm {
    background: var(--card, #151c2c);
  }
  .fault {
    background: #5a4410;
  }
  .critical {
    background: #5a1820;
  }
  .state {
    font-weight: 600;
    letter-spacing: 0.02em;
  }
  .sep {
    opacity: 0.5;
  }
</style>
