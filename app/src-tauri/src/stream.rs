//! UDP receiver for the SmartCradle StreamUDP firmware (protocol v1).
//! Keep in sync with firmware/StreamUDP/protocol.h.
//!
//! The viewer sends HELLO to the board every 500 ms; the board streams JPEG frames back as
//! <=1400-byte chunks plus a JSON STATS packet each second. Until the board's address is known,
//! HELLO goes to the broadcast address of every IPv4 interface.

use std::collections::BTreeMap;
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4, UdpSocket};
use std::sync::atomic::{AtomicBool, AtomicU8, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use serde::Serialize;
use tauri::ipc::{Channel, InvokeResponseBody};

const MAGIC: u16 = 0x4353;
const VERSION: u8 = 1;
const T_HELLO: u8 = 1;
const T_CHUNK: u8 = 2;
const T_STATS: u8 = 3;
const BOARD_PORT: u16 = 5000;
const CHUNK_HDR: usize = 16;
const HELLO_EVERY: Duration = Duration::from_millis(500);
const BOARD_LOST_AFTER: Duration = Duration::from_secs(3);
/// A frame id this far behind the newest shown one is a restarted counter, not a late chunk
/// (at ~20 fps, real late chunks are a few frames old).
const RESTART_GAP: u32 = 100;

#[derive(Clone, Serialize)]
#[serde(tag = "kind", rename_all = "camelCase", rename_all_fields = "camelCase")]
pub enum StreamEvent {
    /// Board found (first packet received) or lost (no packet for 3 s).
    Board { addr: Option<String> },
    /// Firmware statistics, passed through as JSON, plus receiver-side counters.
    Stats { board: serde_json::Value, rx_fps: f32, rx_dropped: u32 },
    Error { message: String },
}

struct Running {
    stop: Arc<AtomicBool>,
    quality: Arc<AtomicU8>,
    thread: JoinHandle<()>,
}

#[derive(Default)]
pub struct StreamState(Mutex<Option<Running>>);

#[tauri::command]
pub fn start_stream(
    state: tauri::State<'_, StreamState>,
    target: String,
    quality: u8,
    frames: Channel<InvokeResponseBody>,
    events: Channel<StreamEvent>,
) -> Result<(), String> {
    let target = target.trim();
    let fixed: Option<Ipv4Addr> = if target.is_empty() || target == "auto" {
        None
    } else {
        Some(target.parse().map_err(|_| format!("'{target}' is not an IPv4 address"))?)
    };
    stop_running(&state);

    let sock = UdpSocket::bind("0.0.0.0:0").map_err(|e| format!("bind: {e}"))?;
    sock.set_broadcast(true).map_err(|e| e.to_string())?;
    sock.set_read_timeout(Some(Duration::from_millis(50))).map_err(|e| e.to_string())?;

    let stop = Arc::new(AtomicBool::new(false));
    let q = Arc::new(AtomicU8::new(quality));
    let (stop2, q2) = (stop.clone(), q.clone());
    let thread = std::thread::spawn(move || run(sock, fixed, stop2, q2, frames, events));
    *state.0.lock().unwrap() = Some(Running { stop, quality: q, thread });
    Ok(())
}

#[tauri::command]
pub fn stop_stream(state: tauri::State<'_, StreamState>) {
    stop_running(&state);
}

#[tauri::command]
pub fn set_quality(state: tauri::State<'_, StreamState>, quality: u8) {
    if let Some(r) = state.0.lock().unwrap().as_ref() {
        r.quality.store(quality, Ordering::Relaxed);
    }
}

fn stop_running(state: &StreamState) {
    if let Some(r) = state.0.lock().unwrap().take() {
        r.stop.store(true, Ordering::Relaxed);
        let _ = r.thread.join();
    }
}

/// Broadcast address of every up, non-loopback IPv4 interface, plus 255.255.255.255.
fn broadcast_targets() -> Vec<Ipv4Addr> {
    let mut v = vec![Ipv4Addr::BROADCAST];
    if let Ok(ifs) = if_addrs::get_if_addrs() {
        for i in ifs {
            if let if_addrs::IfAddr::V4(a) = i.addr {
                if a.ip.is_loopback() || a.ip.is_link_local() {
                    continue;
                }
                let b = a.broadcast.unwrap_or_else(|| {
                    Ipv4Addr::from(u32::from(a.ip) | !u32::from(a.netmask))
                });
                if !v.contains(&b) {
                    v.push(b);
                }
            }
        }
    }
    v
}

struct Partial {
    parts: Vec<Option<Vec<u8>>>,
    have: usize,
    len: usize,
}

fn run(
    sock: UdpSocket,
    fixed: Option<Ipv4Addr>,
    stop: Arc<AtomicBool>,
    quality: Arc<AtomicU8>,
    frames: Channel<InvokeResponseBody>,
    events: Channel<StreamEvent>,
) {
    let mut board: Option<SocketAddr> = None;
    let mut last_rx = Instant::now();
    let mut last_hello = Instant::now() - HELLO_EVERY;
    let mut pending: BTreeMap<u32, Partial> = BTreeMap::new();
    let mut newest_shown: Option<u32> = None;
    let (mut shown, mut dropped) = (0u32, 0u32);
    let mut win_start = Instant::now();
    let mut buf = [0u8; 2048];
    // HELLO send failures, each target reported once (a silent failure looks like "no board").
    let mut reported: Vec<Ipv4Addr> = Vec::new();

    while !stop.load(Ordering::Relaxed) {
        if board.is_some() && last_rx.elapsed() > BOARD_LOST_AFTER {
            board = None;
            pending.clear();
            // The board may come back after a reboot with frame ids from 0: forget the old ones,
            // or every new frame looks "late" and is skipped while STATS still arrive.
            newest_shown = None;
            let _ = events.send(StreamEvent::Board { addr: None });
        }
        if last_hello.elapsed() >= HELLO_EVERY {
            last_hello = Instant::now();
            let mut hello = [0u8; 8];
            hello[..2].copy_from_slice(&MAGIC.to_le_bytes());
            hello[2] = VERSION;
            hello[3] = T_HELLO;
            hello[4] = quality.load(Ordering::Relaxed);
            let dests: Vec<Ipv4Addr> = match (board, fixed) {
                (Some(SocketAddr::V4(b)), _) => vec![*b.ip()],
                (_, Some(ip)) => vec![ip],
                _ => broadcast_targets(),
            };
            for d in dests {
                if let Err(e) = sock.send_to(&hello, SocketAddrV4::new(d, BOARD_PORT)) {
                    if !reported.contains(&d) {
                        reported.push(d);
                        let _ = events.send(StreamEvent::Error { message: format!("HELLO to {d}: {e}") });
                    }
                }
            }
        }

        let (n, src) = match sock.recv_from(&mut buf) {
            Ok(x) => x,
            Err(e) if matches!(e.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut) => continue,
            // Windows reports an ICMP port-unreachable from an earlier send as an error here.
            Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => continue,
            Err(e) => {
                let _ = events.send(StreamEvent::Error { message: format!("recv: {e}") });
                std::thread::sleep(Duration::from_millis(200));
                continue;
            }
        };
        let d = &buf[..n];
        if n < 4 || u16::from_le_bytes([d[0], d[1]]) != MAGIC || d[2] != VERSION {
            continue;
        }
        if let Some(ip) = fixed {
            if src.ip() != ip {
                continue;
            }
        }
        last_rx = Instant::now();
        if board != Some(src) {
            board = Some(src);
            let _ = events.send(StreamEvent::Board { addr: Some(src.ip().to_string()) });
        }

        match d[3] {
            T_STATS => {
                let secs = win_start.elapsed().as_secs_f32().max(0.001);
                let board_stats = serde_json::from_slice(&d[4..]).unwrap_or(serde_json::Value::Null);
                let _ = events.send(StreamEvent::Stats {
                    board: board_stats,
                    rx_fps: shown as f32 / secs,
                    rx_dropped: dropped,
                });
                shown = 0;
                dropped = 0;
                win_start = Instant::now();
            }
            T_CHUNK if n >= CHUNK_HDR => {
                let fid = u32::from_le_bytes(d[4..8].try_into().unwrap());
                let idx = u16::from_le_bytes(d[8..10].try_into().unwrap()) as usize;
                let count = u16::from_le_bytes(d[10..12].try_into().unwrap()) as usize;
                let flen = u32::from_le_bytes(d[12..16].try_into().unwrap()) as usize;
                // Ids far behind the newest shown frame mean the board restarted its counter
                // (rebooted within BOARD_LOST_AFTER): start over instead of skipping forever.
                if newest_shown.is_some_and(|s| fid < s && s - fid > RESTART_GAP) {
                    newest_shown = None;
                    pending.clear();
                }
                if count == 0 || idx >= count || newest_shown.is_some_and(|s| fid <= s && s - fid < 1 << 30) {
                    continue; // late chunk of a frame already shown or skipped
                }
                let p = pending.entry(fid).or_insert_with(|| Partial {
                    parts: vec![None; count],
                    have: 0,
                    len: flen,
                });
                if p.parts.len() != count || p.parts[idx].is_some() {
                    continue;
                }
                p.parts[idx] = Some(d[CHUNK_HDR..].to_vec());
                p.have += 1;
                if p.have == count {
                    let p = pending.remove(&fid).unwrap();
                    let mut jpg = Vec::with_capacity(p.len);
                    for part in p.parts.into_iter().flatten() {
                        jpg.extend_from_slice(&part);
                    }
                    // Anything older than this frame can no longer be shown in order.
                    let older: Vec<u32> = pending.range(..fid).map(|(k, _)| *k).collect();
                    for k in older {
                        pending.remove(&k);
                        dropped += 1;
                    }
                    newest_shown = Some(fid);
                    if jpg.len() == p.len {
                        shown += 1;
                        let _ = frames.send(InvokeResponseBody::Raw(jpg));
                    } else {
                        dropped += 1;
                    }
                }
                while pending.len() > 8 {
                    pending.pop_first();
                    dropped += 1;
                }
            }
            _ => {}
        }
    }
}
