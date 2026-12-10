//! HTTP client for the Cradle firmware's API (firmware/Cradle/http_api.cpp).
//! Requests go through Rust rather than the webview's fetch so there are no CORS or
//! cleartext-HTTP restrictions on desktop or Android.

use std::path::PathBuf;
use std::time::Duration;

use tauri::{Manager, ipc::Response};

fn client(timeout: Duration) -> Result<reqwest::Client, String> {
    reqwest::Client::builder()
        .timeout(timeout)
        .connect_timeout(Duration::from_secs(4))
        .build()
        .map_err(|e| e.to_string())
}

fn url(host: &str, path: &str) -> Result<String, String> {
    let host = host.trim();
    if host.is_empty() {
        return Err("board address unknown".into());
    }
    if !path.starts_with("/api/") {
        return Err("path must start with /api/".into());
    }
    Ok(format!("http://{host}{path}"))
}

async fn send(method: &str, url: &str, timeout: Duration) -> Result<reqwest::Response, String> {
    let c = client(timeout)?;
    let req = match method {
        "GET" => c.get(url),
        "POST" => c.post(url),
        "DELETE" => c.delete(url),
        m => return Err(format!("unsupported method {m}")),
    };
    let resp = req.send().await.map_err(|e| format!("board unreachable: {e}"))?;
    let status = resp.status();
    if !status.is_success() {
        // The firmware answers errors as {"error":"..."}.
        let body = resp.text().await.unwrap_or_default();
        let msg = serde_json::from_str::<serde_json::Value>(&body)
            .ok()
            .and_then(|v| v.get("error").and_then(|e| e.as_str()).map(str::to_owned))
            .unwrap_or(body);
        return Err(format!("{status}: {msg}"));
    }
    Ok(resp)
}

/// JSON API call, e.g. ("GET", "/api/status") or ("POST", "/api/audio/play?melody=twinkle").
#[tauri::command]
pub async fn board_api(host: String, method: String, path: String) -> Result<serde_json::Value, String> {
    let resp = send(&method, &url(&host, &path)?, Duration::from_secs(8)).await?;
    resp.json().await.map_err(|e| format!("bad JSON from board: {e}"))
}

fn file_url(host: &str, sd_path: &str) -> Result<String, String> {
    let mut q = String::new();
    for b in sd_path.bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' | b'/' => q.push(b as char),
            _ => q.push_str(&format!("%{b:02X}")),
        }
    }
    url(host, &format!("/api/file?path={q}"))
}

/// Whole file as raw bytes (for previews in the webview).
#[tauri::command]
pub async fn board_fetch(host: String, path: String) -> Result<Response, String> {
    let resp = send("GET", &file_url(&host, &path)?, Duration::from_secs(300)).await?;
    let bytes = resp.bytes().await.map_err(|e| format!("download failed: {e}"))?;
    Ok(Response::new(bytes.to_vec()))
}

/// Downloads a file into the user's Downloads folder (app data folder where there is none,
/// e.g. Android) and returns the saved path. Existing files are not overwritten.
#[tauri::command]
pub async fn board_download(app: tauri::AppHandle, host: String, path: String) -> Result<String, String> {
    let resp = send("GET", &file_url(&host, &path)?, Duration::from_secs(600)).await?;
    let bytes = resp.bytes().await.map_err(|e| format!("download failed: {e}"))?;

    let dir: PathBuf = app
        .path()
        .download_dir()
        .or_else(|_| app.path().app_local_data_dir())
        .map_err(|e| e.to_string())?
        .join("SmartCradle");
    std::fs::create_dir_all(&dir).map_err(|e| format!("{}: {e}", dir.display()))?;

    let name = path.rsplit('/').next().filter(|n| !n.is_empty()).unwrap_or("file");
    let (stem, ext) = match name.rsplit_once('.') {
        Some((s, e)) => (s.to_string(), format!(".{e}")),
        None => (name.to_string(), String::new()),
    };
    let mut dest = dir.join(name);
    let mut n = 1;
    while dest.exists() {
        dest = dir.join(format!("{stem} ({n}){ext}"));
        n += 1;
    }
    std::fs::write(&dest, &bytes).map_err(|e| format!("{}: {e}", dest.display()))?;
    Ok(dest.display().to_string())
}
