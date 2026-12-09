<script lang="ts">
  // Live camera preview: JPEG frames arrive from Rust (stream.rs) as raw bytes over a Channel.
  import { onDestroy, onMount } from 'svelte';
  import { Channel, invoke } from '@tauri-apps/api/core';
  import { board, toast } from './board.svelte';

  type StreamEvent =
    | { kind: 'board'; addr: string | null }
    | { kind: 'stats'; board: any; rxFps: number; rxDropped: number }
    | { kind: 'error'; message: string };

  /** When false (another tab is shown) frames are received but not decoded. */
  let { visible = true }: { visible?: boolean } = $props();

  let canvas: HTMLCanvasElement;
  let wrap: HTMLDivElement;
  let lastFrame = $state(0);
  let now = $state(Date.now());
  let quality = $state(60);
  let decoding = false;
  let pending: ArrayBuffer | null = null;
  let ticker: ReturnType<typeof setInterval>;

  const noSignal = $derived(now - lastFrame > 2000);

  async function draw(buf: ArrayBuffer) {
    if (!visible) return;
    // Decode one frame at a time and always skip to the newest: never builds up latency.
    if (decoding) {
      pending = buf;
      return;
    }
    decoding = true;
    try {
      const bmp = await createImageBitmap(new Blob([buf], { type: 'image/jpeg' }));
      if (canvas.width !== bmp.width || canvas.height !== bmp.height) {
        canvas.width = bmp.width;
        canvas.height = bmp.height;
      }
      canvas.getContext('2d')!.drawImage(bmp, 0, 0);
      bmp.close();
      lastFrame = Date.now();
    } catch {
      /* corrupt frame: skip */
    }
    decoding = false;
    if (pending) {
      const next = pending;
      pending = null;
      draw(next);
    }
  }

  export async function start() {
    const frames = new Channel<ArrayBuffer>();
    frames.onmessage = (buf) => draw(buf);
    const events = new Channel<StreamEvent>();
    events.onmessage = (e) => {
      if (e.kind === 'board') {
        if (e.addr) board.host = e.addr;
        else if (!board.manualHost) board.host = '';
      } else if (e.kind === 'stats') {
        board.stats = e.board;
        board.rxFps = e.rxFps;
        board.rxDropped = e.rxDropped;
      } else if (e.kind === 'error') {
        toast(e.message, true);
      }
    };
    if (board.manualHost) board.host = board.manualHost;
    await invoke('start_stream', { target: board.manualHost || 'auto', quality, frames, events });
    board.streaming = true;
  }

  export async function stop() {
    await invoke('stop_stream');
    board.streaming = false;
    board.stats = null;
  }

  function setQuality() {
    invoke('set_quality', { quality });
  }

  function fullscreen() {
    if (document.fullscreenElement) document.exitFullscreen();
    else wrap.requestFullscreen?.();
  }

  onMount(() => {
    start();
    ticker = setInterval(() => (now = Date.now()), 500);
  });
  onDestroy(() => {
    clearInterval(ticker);
    invoke('stop_stream');
  });
</script>

<div class="video" bind:this={wrap}>
  <canvas bind:this={canvas} width="640" height="480"></canvas>
  {#if noSignal}
    <div class="overlay">
      <div class="spinner"></div>
      <span>{board.host ? `Waiting for video from ${board.host}…` : 'Searching for the cradle…'}</span>
    </div>
  {/if}
  <div class="hud">
    {#if board.stats && !noSignal}
      <span class="live">● LIVE</span>
      <span>{board.rxFps.toFixed(0)} fps</span>
      <span>{(board.stats.kbps / 1000).toFixed(1)} Mbit/s</span>
    {/if}
    <button class="icon" title="Full screen" onclick={fullscreen}>⛶</button>
  </div>
</div>

<div class="controls">
  <label>
    Quality <b>{quality}</b>
    <input type="range" min="20" max="90" step="5" bind:value={quality} onchange={setQuality} />
  </label>
  {#if board.stats}
    <span class="muted">
      {board.stats.w}×{board.stats.h} · {board.stats.frame_kb.toFixed(0)} KB/frame · Wi-Fi {board.stats.rssi} dBm
      {#if board.rxDropped}· {board.rxDropped} dropped{/if}
    </span>
  {/if}
</div>

<style>
  .video {
    position: relative;
    background: #000;
    border-radius: 14px;
    overflow: hidden;
    aspect-ratio: 4 / 3;
    width: 100%;
    max-height: calc(100vh - 170px);
    display: flex;
    align-items: center;
    justify-content: center;
  }
  .video:fullscreen {
    border-radius: 0;
    max-height: none;
  }
  canvas {
    width: 100%;
    height: 100%;
    object-fit: contain;
    display: block;
  }
  .overlay {
    position: absolute;
    inset: 0;
    display: flex;
    flex-direction: column;
    gap: 14px;
    align-items: center;
    justify-content: center;
    color: #9aa7bd;
    background: rgba(5, 9, 18, 0.72);
  }
  .spinner {
    width: 34px;
    height: 34px;
    border: 3px solid #2a3550;
    border-top-color: var(--accent);
    border-radius: 50%;
    animation: spin 1s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .hud {
    position: absolute;
    top: 10px;
    left: 10px;
    right: 10px;
    display: flex;
    gap: 10px;
    align-items: center;
    font-size: 13px;
    color: #e8edf7;
    text-shadow: 0 1px 3px #000;
  }
  .hud .live {
    color: #ff5b6e;
    font-weight: 700;
  }
  .hud .icon {
    margin-left: auto;
    background: rgba(0, 0, 0, 0.45);
    border: none;
    color: #fff;
    font-size: 20px;
    width: 40px;
    height: 40px;
    border-radius: 10px;
    cursor: pointer;
  }
  .controls {
    display: flex;
    flex-wrap: wrap;
    gap: 6px 18px;
    align-items: center;
    margin-top: 10px;
    font-size: 14px;
  }
  .controls label {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  .controls input {
    width: 160px;
  }
  .muted {
    color: var(--muted);
    font-size: 13px;
  }
</style>
