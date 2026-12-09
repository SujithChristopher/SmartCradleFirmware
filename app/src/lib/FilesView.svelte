<script lang="ts">
  // SD-card browser: list, preview (images / video / audio / text), download, delete.
  import { onDestroy } from 'svelte';
  import {
    api,
    board,
    downloadFile,
    fetchFile,
    fileKind,
    fmtSize,
    mimeOf,
    toast,
    type FileEntry,
  } from './board.svelte';

  type Filter = 'all' | 'image' | 'video';

  let path = $state('/');
  let entries = $state<FileEntry[]>([]);
  let loading = $state(false);
  let error = $state('');
  let filter = $state<Filter>('all');

  // preview
  let current = $state<FileEntry | null>(null);
  let previewUrl = $state('');
  let previewText = $state('');
  let previewLoading = $state(false);
  let busy = $state(false);
  const cache = new Map<string, string>(); // sd path -> blob URL

  const full = (name: string) => (path === '/' ? '' : path) + '/' + name;

  const shown = $derived(
    entries
      .filter((e) => e.name !== 'System Volume Information')
      .filter((e) => e.dir || filter === 'all' || fileKind(e.name) === filter)
      .sort((a, b) => (a.dir !== b.dir ? (a.dir ? -1 : 1) : b.name.localeCompare(a.name))),
  );
  const files = $derived(shown.filter((e) => !e.dir));
  const crumbs = $derived(path.split('/').filter(Boolean));

  async function load(p = path) {
    if (!board.host) return;
    loading = true;
    error = '';
    try {
      const r = await api<{ path: string; entries: FileEntry[] }>('GET', `/api/files?path=${encodeURIComponent(p)}`);
      path = r.path;
      entries = r.entries;
    } catch (e) {
      error = String(e);
    }
    loading = false;
  }

  // Load as soon as the board is known (and reload if it changes).
  let loadedFor = '';
  $effect(() => {
    if (board.host && board.host !== loadedFor) {
      loadedFor = board.host;
      load('/');
    }
  });

  function cd(i: number) {
    load('/' + crumbs.slice(0, i).join('/'));
  }

  async function open(e: FileEntry) {
    if (e.dir) return load(full(e.name));
    current = e;
    previewUrl = '';
    previewText = '';
    const p = full(e.name);
    const kind = fileKind(e.name);
    if (kind === 'other') return;
    if (cache.has(p)) {
      previewUrl = cache.get(p)!;
      if (kind === 'text') previewText = await (await fetch(previewUrl)).text();
      return;
    }
    previewLoading = true;
    try {
      const buf = await fetchFile(p);
      if (current?.name !== e.name) return; // user moved on
      const url = URL.createObjectURL(new Blob([buf], { type: mimeOf(e.name) }));
      cache.set(p, url);
      previewUrl = url;
      if (kind === 'text') previewText = new TextDecoder().decode(buf);
    } catch (err) {
      toast(String(err), true);
    } finally {
      previewLoading = false;
    }
  }

  function step(d: number) {
    if (!current) return;
    const i = files.findIndex((f) => f.name === current!.name);
    const next = files[i + d];
    if (next) open(next);
  }

  function close() {
    current = null;
    previewUrl = '';
  }

  async function download(e: FileEntry) {
    busy = true;
    try {
      const saved = await downloadFile(full(e.name));
      toast(`Saved to ${saved}`);
    } catch (err) {
      toast(String(err), true);
    }
    busy = false;
  }

  async function remove(e: FileEntry) {
    if (!confirm(`Delete ${e.name} from the SD card?`)) return;
    busy = true;
    try {
      await api('DELETE', `/api/file?path=${encodeURIComponent(full(e.name))}`);
      entries = entries.filter((x) => x.name !== e.name);
      const url = cache.get(full(e.name));
      if (url) URL.revokeObjectURL(url);
      cache.delete(full(e.name));
      if (current?.name === e.name) close();
      toast(`Deleted ${e.name}`);
    } catch (err) {
      toast(String(err), true);
    }
    busy = false;
  }

  function onKey(ev: KeyboardEvent) {
    if (!current) return;
    if (ev.key === 'Escape') close();
    if (ev.key === 'ArrowRight') step(1);
    if (ev.key === 'ArrowLeft') step(-1);
  }

  onDestroy(() => cache.forEach((u) => URL.revokeObjectURL(u)));

  const icon = (e: FileEntry) =>
    e.dir ? '📁' : { image: '🖼️', video: '🎞️', audio: '🔊', text: '📄', other: '📦' }[fileKind(e.name)];
</script>

<svelte:window onkeydown={onKey} />

<div class="bar">
  <nav class="crumbs">
    <button class="link" onclick={() => load('/')}>SD card</button>
    {#each crumbs as c, i}
      <span>/</span><button class="link" onclick={() => cd(i + 1)}>{c}</button>
    {/each}
  </nav>
  <div class="filters">
    {#each [['all', 'All'], ['image', 'Photos'], ['video', 'Videos']] as [f, l]}
      <button class="chip" class:on={filter === f} onclick={() => (filter = f as Filter)}>{l}</button>
    {/each}
    <button onclick={() => load()} disabled={loading || !board.host}>{loading ? '…' : '↻'} Refresh</button>
  </div>
</div>

{#if board.status?.sd.mounted}
  <div class="usage">
    {fmtSize((board.status.sd.used_mb ?? 0) * 1048576)} used of {fmtSize((board.status.sd.total_mb ?? 0) * 1048576)}
    · {files.length} file{files.length === 1 ? '' : 's'}
  </div>
{/if}

{#if !board.host}
  <p class="empty">Waiting for the cradle to be found on the network…</p>
{:else if error}
  <p class="empty err">{error}</p>
{:else if !loading && shown.length === 0}
  <p class="empty">No files here.</p>
{:else}
  <ul class="list">
    {#each shown as e (e.name)}
      <li>
        <button class="row" class:sel={current?.name === e.name} onclick={() => open(e)}>
          <span class="ic">{icon(e)}</span>
          <span class="name">{e.name}</span>
          <span class="size">{e.dir ? '' : fmtSize(e.size)}</span>
        </button>
        {#if !e.dir}
          <button class="act" title="Download" disabled={busy} onclick={() => download(e)}>⤓</button>
          <button class="act danger" title="Delete" disabled={busy} onclick={() => remove(e)}>🗑</button>
        {/if}
      </li>
    {/each}
  </ul>
{/if}

{#if current}
  <!-- svelte-ignore a11y_click_events_have_key_events, a11y_no_static_element_interactions -->
  <div class="modal" onclick={close}>
    <!-- svelte-ignore a11y_click_events_have_key_events, a11y_no_static_element_interactions -->
    <div class="sheet" onclick={(ev) => ev.stopPropagation()}>
      <header>
        <b>{current.name}</b>
        <span class="muted">{fmtSize(current.size)}</span>
        <button class="x" onclick={close}>✕</button>
      </header>
      <div class="stage">
        {#if previewLoading}
          <div class="loading">Loading {fmtSize(current.size)} from the cradle…</div>
        {:else if fileKind(current.name) === 'other'}
          <div class="loading">No preview for this file type.</div>
        {:else if previewUrl}
          {#if fileKind(current.name) === 'image'}
            <img src={previewUrl} alt={current.name} />
          {:else if fileKind(current.name) === 'video'}
            <!-- svelte-ignore a11y_media_has_caption -->
            <video src={previewUrl} controls autoplay></video>
          {:else if fileKind(current.name) === 'audio'}
            <audio src={previewUrl} controls autoplay></audio>
          {:else}
            <pre>{previewText}</pre>
          {/if}
        {/if}
        <button class="nav prev" onclick={() => step(-1)} aria-label="Previous">‹</button>
        <button class="nav next" onclick={() => step(1)} aria-label="Next">›</button>
      </div>
      <footer>
        <button disabled={busy} onclick={() => download(current!)}>⤓ Download</button>
        <button class="danger" disabled={busy} onclick={() => remove(current!)}>🗑 Delete</button>
      </footer>
    </div>
  </div>
{/if}

<style>
  .bar {
    display: flex;
    flex-wrap: wrap;
    justify-content: space-between;
    gap: 10px;
    align-items: center;
  }
  .crumbs {
    display: flex;
    align-items: center;
    gap: 4px;
    font-size: 16px;
  }
  .crumbs span {
    color: var(--muted);
  }
  .link {
    background: none;
    border: none;
    color: var(--accent);
    padding: 6px 4px;
    min-height: 0;
    font-size: 16px;
  }
  .filters {
    display: flex;
    gap: 8px;
  }
  .chip.on {
    background: var(--accent);
    color: #06121c;
    border-color: var(--accent);
  }
  .usage {
    color: var(--muted);
    font-size: 13px;
    margin: 8px 2px 4px;
  }
  .empty {
    color: var(--muted);
    text-align: center;
    margin-top: 60px;
  }
  .err {
    color: #ff8a8a;
  }
  .list {
    list-style: none;
    margin: 8px 0 0;
    padding: 0;
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(340px, 1fr));
    gap: 6px 14px;
  }
  .list li {
    display: flex;
    gap: 6px;
  }
  .row {
    flex: 1;
    display: flex;
    align-items: center;
    gap: 12px;
    text-align: left;
    min-width: 0;
  }
  .row.sel {
    border-color: var(--accent);
  }
  .ic {
    font-size: 20px;
  }
  .name {
    flex: 1;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .size {
    color: var(--muted);
    font-size: 13px;
    font-variant-numeric: tabular-nums;
  }
  .act {
    width: 48px;
    padding: 0;
    font-size: 18px;
  }
  .danger:hover:not(:disabled) {
    border-color: #ff6b6b;
    color: #ff8a8a;
  }
  .modal {
    position: fixed;
    inset: 0;
    background: rgba(3, 6, 12, 0.8);
    display: flex;
    align-items: center;
    justify-content: center;
    z-index: 20;
    padding: 16px;
  }
  .sheet {
    background: var(--card);
    border-radius: 16px;
    width: min(1000px, 100%);
    max-height: 100%;
    display: flex;
    flex-direction: column;
    overflow: hidden;
  }
  .sheet header,
  .sheet footer {
    display: flex;
    gap: 12px;
    align-items: center;
    padding: 12px 16px;
  }
  .sheet footer {
    justify-content: flex-end;
  }
  .x {
    margin-left: auto;
    width: 44px;
    padding: 0;
  }
  .muted {
    color: var(--muted);
    font-size: 13px;
  }
  .stage {
    position: relative;
    background: #000;
    min-height: 300px;
    flex: 1;
    display: flex;
    align-items: center;
    justify-content: center;
    overflow: hidden;
  }
  .stage img,
  .stage video {
    max-width: 100%;
    max-height: calc(100vh - 180px);
    display: block;
  }
  .stage pre {
    color: #dfe6f3;
    width: 100%;
    max-height: calc(100vh - 180px);
    overflow: auto;
    margin: 0;
    padding: 16px;
    font-size: 13px;
  }
  .loading {
    color: var(--muted);
  }
  .nav {
    position: absolute;
    top: 50%;
    transform: translateY(-50%);
    width: 48px;
    height: 72px;
    font-size: 34px;
    padding: 0;
    background: rgba(0, 0, 0, 0.4);
    border: none;
    color: #fff;
  }
  .prev {
    left: 8px;
  }
  .next {
    right: 8px;
  }
</style>
