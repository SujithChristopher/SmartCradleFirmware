// Shared board connection state and API helpers.
import { invoke } from '@tauri-apps/api/core';

export interface Status {
  uptime_s: number;
  ip: string;
  rssi: number;
  free_heap: number;
  temp_c: number | null;
  temp_age_ms?: number;
  sd: { mounted: boolean; total_mb?: number; used_mb?: number };
  audio: { playing: string; volume: number; melodies: string[] };
  cradle?: CradleStatus;
}

/** Drop-off state machine, the `cradle` object of /api/status. */
export interface CradleStatus {
  state: string;
  cycle: number;
  cycle_dir: string;
  weight_g: number;
  scale_ok: boolean;
  alarm_link: boolean;
  bench_mode: boolean;
  setup_mode: boolean;
  faults: { code: number; name: string; critical: boolean }[];
}

/** Drop-off thresholds, GET /api/settings. */
export interface ControllerSettings {
  baby_g: number;
  object_g: number;
  unlock_window_ms: number;
  settle_ms: number;
  hold_open_limit_ms: number;
  weight_persist_ms: number;
  over_temp_c: number;
  cal_factor: number;
  alarm_required: boolean;
}

export interface StreamStats {
  fps: number;
  kbps: number;
  frame_kb: number;
  w: number;
  h: number;
  quality: number;
  rssi: number;
  send_fail: number;
  uptime_s: number;
}

export interface FileEntry {
  name: string;
  dir: boolean;
  size: number;
}

const HOST_KEY = 'smartcradle.host';

export const board = $state({
  /** Address the stream discovered, or the one the user typed. */
  host: '',
  /** User-entered address ('' = discover by broadcast). */
  manualHost: localStorage.getItem(HOST_KEY) ?? '',
  streaming: false,
  status: null as Status | null,
  statusError: '',
  stats: null as StreamStats | null,
  rxFps: 0,
  rxDropped: 0,
});

export function setManualHost(h: string) {
  board.manualHost = h.trim();
  localStorage.setItem(HOST_KEY, board.manualHost);
}

export function api<T = any>(method: 'GET' | 'POST' | 'DELETE', path: string): Promise<T> {
  return invoke<T>('board_api', { host: board.host, method, path });
}

export function fetchFile(path: string): Promise<ArrayBuffer> {
  return invoke<ArrayBuffer>('board_fetch', { host: board.host, path });
}

export function downloadFile(path: string): Promise<string> {
  return invoke<string>('board_download', { host: board.host, path });
}

export function fmtSize(n: number): string {
  if (n < 1024) return `${n} B`;
  if (n < 1048576) return `${(n / 1024).toFixed(0)} KB`;
  if (n < 1073741824) return `${(n / 1048576).toFixed(1)} MB`;
  return `${(n / 1073741824).toFixed(2)} GB`;
}

export function fileKind(name: string): 'image' | 'video' | 'audio' | 'text' | 'other' {
  const ext = name.toLowerCase().split('.').pop() ?? '';
  if (['jpg', 'jpeg', 'png'].includes(ext)) return 'image';
  if (ext === 'mp4') return 'video';
  if (ext === 'wav') return 'audio';
  if (['txt', 'log', 'csv', 'json'].includes(ext)) return 'text';
  return 'other';
}

export function mimeOf(name: string): string {
  const ext = name.toLowerCase().split('.').pop() ?? '';
  return (
    ({ jpg: 'image/jpeg', jpeg: 'image/jpeg', png: 'image/png', mp4: 'video/mp4', wav: 'audio/wav' } as Record<
      string,
      string
    >)[ext] ?? 'text/plain'
  );
}

/** Toast messages shown at the bottom of the screen. */
export const toasts = $state<{ id: number; text: string; error: boolean }[]>([]);
let toastId = 0;
export function toast(text: string, error = false) {
  const id = ++toastId;
  toasts.push({ id, text, error });
  setTimeout(() => {
    const i = toasts.findIndex((t) => t.id === id);
    if (i >= 0) toasts.splice(i, 1);
  }, error ? 6000 : 3500);
}
