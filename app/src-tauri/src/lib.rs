mod board;
mod stream;

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_blec::init())
        .manage(stream::StreamState::default())
        .invoke_handler(tauri::generate_handler![
            stream::start_stream,
            stream::stop_stream,
            stream::set_quality,
            board::board_api,
            board::board_fetch,
            board::board_download,
        ])
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}
