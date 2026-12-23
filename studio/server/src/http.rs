//! HTTP + WebSocket API of docs/kp-studio-api.md, and the static files of studio/web/.
use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;

use axum::body::Bytes;
use axum::extract::ws::{Message, WebSocket, WebSocketUpgrade};
use axum::extract::{Path as UrlPath, Query, State};
use axum::http::{HeaderMap, StatusCode, Uri, header};
use axum::response::{IntoResponse, Response};
use axum::routing::{delete, get, post};
use axum::{Json, Router};
use serde::Deserialize;
use serde::de::DeserializeOwned;
use serde_json::{Value, json};
use tokio::sync::broadcast::error::RecvError;

use crate::files;
use crate::jobs::{Ctl, Spec};
use crate::ptp::{Error, Result};
use crate::worker::Hub;

struct App {
    hub: Arc<Hub>,
    root: PathBuf,
    ctl: Arc<Ctl>,
}
type S = State<Arc<App>>;

impl IntoResponse for Error {
    fn into_response(self) -> Response {
        let code = match self {
            Error::Refused(_) => StatusCode::BAD_REQUEST,
            Error::NoCamera(_) => StatusCode::SERVICE_UNAVAILABLE,
            Error::Conflict(_) => StatusCode::CONFLICT,
            Error::Unsupported(_) => StatusCode::NOT_IMPLEMENTED,
            Error::Ptp(_) | Error::Usb(_) => StatusCode::BAD_GATEWAY,
        };
        (code, Json(json!({"ok": false, "error": self.to_string()}))).into_response()
    }
}

fn not_found() -> Response {
    (StatusCode::NOT_FOUND, Json(json!({"ok": false, "error": "not found"}))).into_response()
}

/// Every route and the static files sit behind `client::guard` (loopback vs LAN, docs/kp-studio-api.md).
pub fn router(ctl: Arc<Ctl>, gate: Arc<crate::client::Gate>) -> Router {
    let (hub, root) = (ctl.hub.clone(), ctl.root.clone());
    let client = crate::client::routes(ctl.clone(), gate.clone());
    Router::new()
        .route("/api/state", get(state))
        .route("/api/cmd", post(cmd))
        .route("/api/key", post(key))
        .route("/api/dial", post(dial))
        .route("/api/focus", post(focus))
        .route("/api/af", post(af))
        .route("/api/shoot", post(shoot))
        .route("/api/trigger", post(trigger))
        .route("/api/emu/knob", post(emu_knob))
        .route("/api/ls", get(ls))
        .route("/api/file", get(file))
        .route("/api/setting", get(setting_get).post(setting_set))
        .route("/api/exposure", get(exposure))
        .route("/api/screen.png", get(screen))
        .route("/api/gallery", get(gallery))
        .route("/api/thumb", get(thumb))
        .route("/api/exif", get(exif))
        .route("/api/raw.jpg", get(raw_jpg))
        .route("/api/download", post(download))
        .route("/api/rate", post(rate))
        .route("/api/tether", post(tether))
        .route("/api/jobs", get(jobs_list).post(jobs_start))
        .route("/api/jobs/{id}", delete(jobs_cancel))
        .route("/api/export", get(export_status).delete(export_cancel))
        .route("/api/export/collect", post(export_collect))
        .route("/api/export/proofs", post(export_proofs))
        .route("/api/export/sheet", post(export_sheet))
        .route("/api/sync", post(sync))
        .route("/api/sessions", get(sessions_list).post(sessions_create))
        .route("/api/session/select", post(session_select))
        .route("/api/session", post(session_set))
        .route("/session/{*name}", get(session_file))
        .route("/body.jpg", get(body_jpg))
        .route("/ws/feed", get(feed))
        .route("/ws/events", get(events))
        .fallback(static_file)
        .with_state(Arc::new(App { hub, root, ctl: ctl.clone() }))
        .merge(client)
        .merge(crate::camctl::router(ctl))
        .layer(axum::middleware::from_fn_with_state(gate, crate::client::guard))
}

fn body<T: DeserializeOwned>(b: &[u8]) -> Result<T> {
    serde_json::from_slice(b).map_err(|e| Error::Refused(format!("bad request body: {e}")))
}

fn ok() -> Json<Value> {
    Json(json!({"ok": true}))
}

/// Agent command lines that must all answer `ok`/`rc` (`<cmd> err ...` is an error).
async fn agent(app: &App, lines: Vec<String>) -> Result<Json<Value>> {
    checked(app.hub.run(move |c| c.cmd(&lines)).await?)
}

fn checked(out: String) -> Result<Json<Value>> {
    if out.lines().any(|l| l.split(' ').nth(1) == Some("err")) {
        return Err(Error::Ptp(format!("camera: {}", out.trim())));
    }
    Ok(ok())
}

async fn state(State(app): S) -> Json<Value> {
    Json(state_json(&app, json!(*app.hub.state.borrow())))
}

/// `State` plus what the server itself tracks: focus position, tether, the running job, held keys.
fn state_json(app: &App, mut v: Value) -> Value {
    v["held"] = json!(*app.hub.held.lock().unwrap());
    v["focus_pos"] = app.hub.focus_pos.load(Relaxed).into();
    v["tether"] = json!({"on": app.ctl.tether.load(Relaxed), "auto_download": app.ctl.auto_download.load(Relaxed)});
    v["job"] = json!(app.ctl.list().into_iter().find(|j| j.state == "running"));
    v["session"] = app.ctl.sessions.info();
    // the worker's own State waits for the stuck call (up to CALL_TIMEOUT): say now that the camera is not answering
    if let Some(d) = app.hub.stuck() {
        v["connected"] = false.into();
        v["error"] = format!("camera not answering ({} s in one call)", d.as_secs()).into();
    }
    v
}

/// The agent's `keys[]` table (mods/assets/kphb/agent.c): any other name is a 400 here, not a camera error.
const KEYS: [&str; 34] = [
    "ok", "left", "right", "up", "down", "info", "live", "afareasel", "afmode", "erase", "raw", "afmdsel", "lock", "movie",
    "md", "flpop", "iso", "xvavset", "preview", "usb", "green", "afstart", "swr", "self", "sws", "menu", "main", "fd", "rd",
    "sfd", "disp", "light", "gps", "door",
];

async fn cmd(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        lines: Vec<String>,
    }
    let B { lines } = body(&b)?;
    let out = app.hub.run(move |c| c.cmd(&lines)).await?;
    Ok(Json(json!({"ok": true, "out": out})))
}

async fn key(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        key: String,
        ms: Option<u32>,
        action: Option<String>,
    }
    let B { key, ms, action } = body(&b)?;
    let ms = ms.unwrap_or(120);
    if !KEYS.contains(&key.as_str()) {
        return Err(Error::Refused(format!("key: {key:?} is not one of {}", KEYS.join(", "))));
    }
    if ms > 10_000 {
        return Err(Error::Refused(format!("key: ms {ms} is over 10000")));
    }
    if key == "swr" {
        app.ctl.shoot_allowed()?; // a full press is a shot
    }
    let down = match action.as_deref() {
        None | Some("press") => return agent(&app, vec![format!("press {key} {ms}")]).await,
        Some("down") => true,
        Some("up") => false,
        Some(a) => return Err(Error::Refused(format!("key: action down, up or press, not {a:?}"))),
    };
    checked(app.hub.key(&key, down).await?)
}

async fn dial(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        dial: String,
        val: i32,
    }
    let B { dial, val } = body(&b)?;
    if !["fd", "rd", "md", "sfd"].contains(&dial.as_str()) {
        return Err(Error::Refused("dial: fd, rd, md or sfd".into()));
    }
    // fd/rd are clicks (a whole aperture or shutter range is < 40), md/sfd a position or 255 (give it back)
    let ok = if dial == "fd" || dial == "rd" { val.abs() <= 50 } else { (0..=255).contains(&val) };
    if !ok {
        return Err(Error::Refused(format!("dial: {dial} {val} is out of range (fd/rd -50..50 clicks, md/sfd 0..255)")));
    }
    agent(&app, vec![format!("dial {dial} {val}")]).await
}

async fn focus(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        steps: i32,
    }
    let B { steps } = body(&b)?;
    if steps.unsigned_abs() > 100_000 {
        return Err(Error::Refused("focus: |steps| <= 100000".into()));
    }
    let d = app.ctl.focus(steps).await?;
    let moved = d == crate::jobs::Drive::Moved;
    let mut v = json!({"ok": true, "pos": app.hub.focus_pos.load(Relaxed), "moved": moved});
    if !moved {
        v["note"] = if d == crate::jobs::Drive::TooSmall { crate::jobs::TOO_SMALL } else { "the camera drives focus only in live view" }.into();
    }
    Ok(Json(v))
}

async fn af(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        on: bool,
    }
    let B { on } = body(&b)?;
    checked(app.hub.key("sws", on).await?)
}

async fn emu_knob(b: Bytes) -> Result<Response> {
    if crate::knob::QMP.get().is_none() {
        return Ok(not_found());
    }
    #[derive(Deserialize)]
    struct B {
        name: String,
        value: Value,
    }
    let B { name, value } = body(&b)?;
    crate::knob::set(&name, &value).await?;
    Ok(Json(json!({"ok": true})).into_response())
}

/// A shot runs as its own task: a client that goes away mid-shot (page reload, a bridge timeout) drops this handler,
/// and a dropped shot would leave the half press held and `shooting` set (the keys go out in several steps).
async fn shoot(State(app): S) -> Result<Json<Value>> {
    let ctl = app.ctl.clone();
    let file = tokio::spawn(async move { ctl.shoot(None).await }).await.map_err(|e| Error::Ptp(format!("shot task: {e}")))??;
    Ok(Json(json!({"ok": true, "file": file})))
}

/// External trigger (footswitch, MIDI or OSC bridge): `/api/shoot`, but a shot already in flight is refused at once
/// instead of queueing another one behind it. Same `--allow-shoot` guard; the server listens on 127.0.0.1 only.
async fn trigger(State(app): S) -> Result<Json<Value>> {
    let ctl = app.ctl.clone();
    let file = tokio::spawn(async move { ctl.try_shoot().await }).await.map_err(|e| Error::Ptp(format!("shot task: {e}")))??;
    Ok(Json(json!({"ok": true, "file": file})))
}

/// 503 with the reason the camera is gone (as /api/state's `error` says), for calls that need it up front.
fn connected(app: &App) -> Result<()> {
    let st = app.hub.state.borrow();
    if st.connected {
        return Ok(());
    }
    Err(Error::NoCamera(format!("no camera: {}", st.error.as_deref().unwrap_or("not connected"))))
}

/// Shutter, aperture, ISO, EV, mode, battery as cached by the status tick (`null` where unknown).
async fn exposure(State(app): S) -> Result<Json<Value>> {
    connected(&app)?;
    let mut v = serde_json::to_value(&*app.hub.exposure.lock().unwrap()).unwrap();
    v["ok"] = true.into();
    Ok(Json(v))
}

/// The composed LCD (LV + active OSD) as PNG, from a frame polled for this request (up to 3 s);
/// joins as a feed client so it works with no Studio tab open.
async fn screen(State(app): S) -> Result<Response> {
    let hub = &app.hub;
    let mut rx = hub.frames.subscribe();
    let client = hub.feed_join();
    hub.feed_set(client.id, Some((hub.flags.load(Relaxed) | 7, false)));
    // the first new frame may still be one polled with the old flags: take the second when it comes
    let deadline = tokio::time::Instant::now() + std::time::Duration::from_secs(3);
    for _ in 0..2 {
        if tokio::time::timeout_at(deadline, rx.changed()).await.map_or(true, |r| r.is_err()) {
            break;
        }
    }
    drop(client);
    let f = rx.borrow().clone().ok_or_else(|| Error::NoCamera("no frame from the camera".into()))?;
    let png = crate::frame::screen_png(&f).map_err(Error::Ptp)?;
    Ok(([(header::CONTENT_TYPE, "image/png"), (header::CACHE_CONTROL, "no-store")], png).into_response())
}

async fn gallery(State(app): S, Query(q): Query<HashMap<String, String>>) -> Result<Json<Value>> {
    Ok(Json(files::gallery(&app.hub, &app.ctl.sessions, q.get("folder").cloned()).await?))
}

async fn thumb(State(app): S, Query(q): Query<HashMap<String, String>>) -> Result<Response> {
    let size = q.get("size").and_then(|s| s.parse().ok());
    let bytes = q.get("bytes").and_then(|s| s.parse().ok());
    let img = files::thumb(&app.hub, &app.root, &param(&q, "path")?, size, bytes).await?;
    let mime = if img.starts_with(b"\x89PNG") { "image/png" } else { "image/jpeg" };
    Ok(([(header::CONTENT_TYPE, mime), (header::CACHE_CONTROL, "max-age=3600")], img).into_response())
}

async fn raw_jpg(State(app): S, Query(q): Query<HashMap<String, String>>) -> Result<Response> {
    let img = files::raw_jpg(&app.hub, &app.root, &app.ctl.sessions, &param(&q, "path")?, q.get("wb").map(String::as_str)).await?;
    Ok(([(header::CONTENT_TYPE, "image/jpeg"), (header::CACHE_CONTROL, "max-age=3600")], img).into_response())
}

async fn exif(State(app): S, Query(q): Query<HashMap<String, String>>) -> Result<Json<Value>> {
    Ok(Json(files::exif(&app.hub, &param(&q, "path")?).await?))
}

async fn download(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        path: String,
    }
    let B { path } = body(&b)?;
    let local = files::download(&app.hub, &app.ctl.sessions, &path).await?;
    Ok(Json(json!({"ok": true, "local": local})))
}

#[derive(Deserialize)]
struct Named {
    name: String,
}

async fn sessions_list(State(app): S) -> Json<Value> {
    let s = &app.ctl.sessions;
    Json(json!({"ok": true, "current": s.info()["name"], "sessions": s.list()}))
}

async fn sessions_create(State(app): S, b: Bytes) -> Result<Json<Value>> {
    let Named { name } = body(&b)?;
    Ok(Json(json!({"ok": true, "session": app.ctl.sessions.create(&name)?})))
}

async fn session_select(State(app): S, b: Bytes) -> Result<Json<Value>> {
    let Named { name } = body(&b)?;
    Ok(Json(json!({"ok": true, "session": app.ctl.sessions.select(&name)?})))
}

async fn session_set(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        template: Option<String>,
        sub: Option<String>,
        backup: Option<String>,
    }
    let B { template, sub, backup } = body(&b)?;
    let s = &app.ctl.sessions;
    if template.is_some() || sub.is_some() || backup.is_none() {
        s.set(template.as_deref(), sub.as_deref())?;
    }
    if let Some(t) = backup {
        s.set_backup(&t)?;
    }
    Ok(Json(json!({"ok": true, "session": s.info()})))
}

async fn rate(State(app): S, b: Bytes) -> Result<Json<Value>> {
    let v: Value = body(&b)?;
    let local = v["local"].as_str().ok_or_else(|| Error::Refused("rate: local is required".into()))?;
    // only the keys present: a missing colour or note stays as it was, null clears
    let patch: serde_json::Map<String, Value> = ["rating", "pick", "color", "note"].iter().filter_map(|k| v.get(*k).map(|x| (k.to_string(), x.clone()))).collect();
    crate::client::annotate(&app.hub, &app.ctl.sessions, local, &patch.into(), "studio")?;
    Ok(ok())
}

async fn session_file(State(app): S, UrlPath(name): UrlPath<String>) -> Response {
    match app.ctl.sessions.path(&format!("session/{name}")) {
        Ok(p) => send_file(p).await,
        Err(_) => not_found(),
    }
}

async fn tether(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        on: bool,
        #[serde(default)]
        auto_download: bool,
    }
    let B { on, auto_download } = body(&b)?;
    app.ctl.auto_download.store(auto_download, Relaxed);
    app.ctl.tether.store(on, Relaxed);
    Ok(Json(json!({"ok": true, "on": on, "auto_download": auto_download})))
}

async fn jobs_list(State(app): S) -> Json<Value> {
    Json(json!({"ok": true, "jobs": app.ctl.list()}))
}

async fn jobs_start(State(app): S, b: Bytes) -> Result<Json<Value>> {
    let spec: Spec = body(&b)?;
    connected(&app)?; // else the job starts and fails a moment later with the same news
    let id = app.ctl.start(spec)?;
    Ok(Json(json!({"ok": true, "id": id})))
}

async fn jobs_cancel(State(app): S, UrlPath(id): UrlPath<u32>) -> Result<Json<Value>> {
    app.ctl.cancel(id)?;
    Ok(ok())
}

async fn export_status() -> Json<Value> {
    Json(json!({"ok": true, "task": crate::export::status()}))
}

async fn export_cancel() -> Json<Value> {
    crate::export::cancel();
    ok()
}

async fn export_collect(State(app): S, b: Bytes) -> Result<Json<Value>> {
    Ok(Json(json!({"ok": true, "id": crate::export::start(&app.ctl, "collect", &b)?})))
}

async fn export_proofs(State(app): S, b: Bytes) -> Result<Json<Value>> {
    Ok(Json(json!({"ok": true, "id": crate::export::start(&app.ctl, "proofs", &b)?})))
}

async fn export_sheet(State(app): S, b: Bytes) -> Result<Json<Value>> {
    Ok(Json(json!({"ok": true, "id": crate::export::start(&app.ctl, "sheet", &b)?})))
}

async fn sync(State(app): S) -> Result<Json<Value>> {
    let (updated, same) = files::sync(&app.hub, &app.root).await?;
    Ok(Json(json!({"ok": true, "updated": updated, "same": same})))
}

fn param(q: &HashMap<String, String>, k: &str) -> Result<String> {
    q.get(k).cloned().ok_or_else(|| Error::Refused(format!("missing ?{k}=")))
}

async fn ls(State(app): S, Query(q): Query<HashMap<String, String>>) -> Result<Json<Value>> {
    let path = param(&q, "path")?;
    let entries = app.hub.run(move |c| c.ls(&path)).await?;
    Ok(Json(json!({"ok": true, "entries": entries})))
}

/// Inclusive (first, last) of a `Range: bytes=a-b` / `a-` / `-n` header in a file of `total` bytes, capped to RANGE_MAX.
pub(crate) fn byte_range(h: &str, total: u64) -> Option<(u64, u64)> {
    let (a, b) = h.strip_prefix("bytes=")?.split_once('-')?;
    let last = total.checked_sub(1)?;
    let (s, e) = if a.is_empty() { (total.saturating_sub(b.parse().ok()?), last) } else { (a.parse().ok()?, b.parse().map_or(last, |e: u64| e.min(last))) };
    (s <= e).then_some((s, e.min(s.saturating_add(RANGE_MAX - 1))))
}
const RANGE_MAX: u64 = 8 << 20;

/// `GET /api/file`: a card file (read-only, any path as before); a `Range` header gets 206, so a `<video>` can seek.
async fn file(State(app): S, headers: HeaderMap, Query(q): Query<HashMap<String, String>>) -> Result<Response> {
    let path = param(&q, "path")?;
    let mime = match path.rsplit('.').next().map(str::to_ascii_lowercase).as_deref() {
        Some("avi") => "video/x-msvideo",
        Some("mov") => "video/quicktime",
        Some("mp4") => "video/mp4",
        _ => "application/octet-stream",
    };
    let Some(h) = headers.get(header::RANGE).and_then(|v| v.to_str().ok()) else {
        let data = files::read_all(&app.hub, &path).await?;
        return Ok(([(header::CONTENT_TYPE, mime), (header::ACCEPT_RANGES, "bytes")], data).into_response());
    };
    let (_, total) = files::read(&app.hub, &path, 0, 1).await?;
    let Some((s, e)) = byte_range(h, total) else {
        return Ok((StatusCode::RANGE_NOT_SATISFIABLE, [(header::CONTENT_RANGE, format!("bytes */{total}"))]).into_response());
    };
    let (data, _) = files::read(&app.hub, &path, s, e - s + 1).await?;
    if data.is_empty() {  // the file shrank since the size probe
        return Ok((StatusCode::RANGE_NOT_SATISFIABLE, [(header::CONTENT_RANGE, format!("bytes */{total}"))]).into_response());
    }
    let cr = format!("bytes {s}-{}/{total}", s + data.len() as u64 - 1);
    Ok((StatusCode::PARTIAL_CONTENT, [(header::CONTENT_TYPE, mime.to_string()), (header::ACCEPT_RANGES, "bytes".into()), (header::CONTENT_RANGE, cr)], data).into_response())
}

fn parse_id(s: &str) -> Result<u32> {
    let s = s.trim();
    let v = match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        Some(h) => u32::from_str_radix(h, 16),
        None => s.parse(),
    };
    v.map_err(|_| Error::Refused(format!("bad setting id {s:?}")))
}

async fn setting_get(State(app): S, Query(q): Query<HashMap<String, String>>) -> Result<Json<Value>> {
    let id = parse_id(&param(&q, "id")?)?;
    let val = app.hub.run(move |c| c.setting_get(id)).await?;
    Ok(Json(json!({"ok": true, "id": id, "val": val})))
}

async fn setting_set(State(app): S, b: Bytes) -> Result<Json<Value>> {
    #[derive(Deserialize)]
    struct B {
        id: u32,
        val: u32,
    }
    let B { id, val } = body(&b)?;
    let old = app.hub.run(move |c| c.setting_set(id, val)).await?;
    Ok(Json(json!({"ok": true, "old": old})))
}

async fn send_file(path: PathBuf) -> Response {
    let mime = match path.extension().and_then(|e| e.to_str()).unwrap_or("") {
        "html" => "text/html; charset=utf-8",
        "css" => "text/css",
        "js" | "mjs" => "text/javascript",
        "json" => "application/json",
        "svg" => "image/svg+xml",
        "png" => "image/png",
        "jpg" | "jpeg" => "image/jpeg",
        "woff2" => "font/woff2",
        _ => "application/octet-stream",
    };
    match tokio::fs::read(&path).await {
        Ok(b) => ([(header::CONTENT_TYPE, mime)], b).into_response(),
        Err(_) => not_found(),
    }
}

async fn body_jpg(State(app): S) -> Response {
    send_file(app.root.join("emu/kp/kp_body.jpg")).await
}

async fn static_file(State(app): S, uri: Uri) -> Response {
    let p = uri.path().trim_start_matches('/');
    let p = if p.is_empty() { "index.html" } else { p };
    if p.split('/').any(|c| c.is_empty() || c.starts_with('.')) {
        return not_found();
    }
    send_file(app.root.join("studio/web").join(p)).await
}

async fn feed(State(app): S, ws: WebSocketUpgrade) -> Response {
    ws.on_upgrade(move |sock| async move {
        let _c = Client::new(&app);
        feed_loop(sock, app.clone()).await
    })
}

/// A connected /ws client; when the last one goes, the keys the server holds are released.
struct Client(Arc<App>);

impl Client {
    fn new(app: &Arc<App>) -> Client {
        app.hub.clients.fetch_add(1, Relaxed);
        Client(app.clone())
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        if self.0.hub.clients.fetch_sub(1, Relaxed) == 1 && !self.0.hub.held.lock().unwrap().is_empty() {
            let hub = self.0.hub.clone();
            tokio::spawn(async move {
                if let Err(e) = hub.release_all(&[]).await {
                    eprintln!("kp-studio: releasing held keys: {e}");
                }
            });
        }
    }
}

/// Latest frame only (the watch channel drops stale ones while a send is in flight).
async fn feed_loop(mut sock: WebSocket, app: Arc<App>) {
    let hub = &app.hub;
    let mut rx = hub.frames.subscribe();
    rx.mark_changed();
    let client = hub.feed_join();
    let mut want = (hub.flags.load(Relaxed), false);
    let mut sent = [None, None];
    loop {
        tokio::select! {
            r = rx.changed() => {
                if r.is_err() {
                    break;
                }
                let f = rx.borrow_and_update().clone();
                if let Some(f) = f {
                    if sock.send(Message::Binary(f.message(&mut sent).into())).await.is_err() {
                        break;
                    }
                }
            }
            m = sock.recv() => match m {
                Some(Ok(Message::Text(t))) => {
                    let v: Value = serde_json::from_str(&t).unwrap_or_default();
                    if let Some(f) = v["flags"].as_u64() {
                        want.0 = f as u32 & 0x6F; // LV 1, OSD0 2, OSD1 4, RLE 8, LV half 0x20, LV HW JPEG 0x40
                        sent = [None, None];
                    }
                    if let Some(p) = v["pause"].as_bool() {
                        want.1 = p;
                    }
                    hub.feed_set(client.id, Some(want));
                }
                Some(Ok(Message::Close(_))) | Some(Err(_)) | None => break,
                _ => {}
            }
        }
    }
}

async fn events(State(app): S, ws: WebSocketUpgrade) -> Response {
    ws.on_upgrade(move |sock| async move {
        let _c = Client::new(&app);
        events_loop(sock, app.clone()).await
    })
}

async fn events_loop(mut sock: WebSocket, app: Arc<App>) {
    let mut st = app.hub.state.subscribe();
    st.mark_changed();
    let mut logs = app.hub.logs.subscribe();
    let mut evs = app.hub.events.subscribe();
    loop {
        let msg = tokio::select! {
            e = evs.recv() => match e {
                Ok(v) => v,
                Err(RecvError::Lagged(_)) => continue,
                Err(RecvError::Closed) => break,
            },
            r = st.changed() => {
                if r.is_err() {
                    break;
                }
                let s = json!(*st.borrow_and_update());
                let mut v = state_json(&app, s);
                v["type"] = "state".into();
                v
            }
            l = logs.recv() => match l {
                Ok((seq, text)) => json!({"type": "log", "seq": seq, "text": text}),
                Err(RecvError::Lagged(_)) => continue,
                Err(RecvError::Closed) => break,
            },
            m = sock.recv() => match m {
                Some(Ok(Message::Close(_))) | Some(Err(_)) | None => break,
                _ => continue,
            }
        };
        if sock.send(Message::Text(msg.to_string().into())).await.is_err() {
            break;
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn byte_ranges() {
        assert_eq!(byte_range("bytes=0-9", 100), Some((0, 9)));
        assert_eq!(byte_range("bytes=90-", 100), Some((90, 99)));
        assert_eq!(byte_range("bytes=-10", 100), Some((90, 99)));
        assert_eq!(byte_range("bytes=50-500", 100), Some((50, 99)));
        assert_eq!(byte_range("bytes=0-", 100 << 20), Some((0, RANGE_MAX - 1)));
        assert_eq!(byte_range("bytes=100-", 100), None);
        assert_eq!(byte_range("bytes=0-", 0), None);
        assert_eq!(byte_range("items=0-1", 100), None);
    }

    use super::*;
    use tokio::io::{AsyncReadExt, AsyncWriteExt};

    async fn req(addr: std::net::SocketAddr, method: &str, path: &str, body: &str) -> (u16, String) {
        let mut s = tokio::net::TcpStream::connect(addr).await.unwrap();
        let r = format!(
            "{method} {path} HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n{body}",
            body.len()
        );
        s.write_all(r.as_bytes()).await.unwrap();
        let mut out = Vec::new();
        s.read_to_end(&mut out).await.unwrap();
        let out = String::from_utf8_lossy(&out).into_owned();
        let code = out[9..12].parse().unwrap();
        (code, out.split_once("\r\n\r\n").map(|x| x.1).unwrap_or("").into())
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn demo_smoke() {
        let root = PathBuf::from(crate::ROOT);
        let (hub, jobs) = Hub::new(true, "demo");
        let sess_dir = std::env::temp_dir().join(format!("kp-sess-http-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&sess_dir);
        let ctl = Ctl::new(hub.clone(), root.clone(), crate::session::Sessions::open(sess_dir.clone()));
        let (h, r) = (hub.clone(), root.clone());
        std::thread::spawn(move || {
            crate::worker::run(h, jobs, move || Ok(Box::new(crate::demo::Demo::new(&r)) as Box<dyn crate::worker::Cam>))
        });
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = l.local_addr().unwrap();
        let app = router(ctl, crate::client::Gate::new(None, None)).into_make_service_with_connect_info::<std::net::SocketAddr>();
        tokio::spawn(async move { axum::serve(l, app).await.unwrap() });
        tokio::time::sleep(std::time::Duration::from_millis(1200)).await;

        let (c, b) = req(addr, "GET", "/api/state", "").await;
        assert_eq!(c, 200);
        let st: Value = serde_json::from_str(&b).unwrap();
        assert_eq!((st["connected"].as_bool(), st["demo"].as_bool()), (Some(true), Some(true)));
        assert!(st["battery"].is_null() && st["gui_mode"] == 3);

        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"menu","ms":10}"#).await.0, 200);
        assert_eq!(req(addr, "POST", "/api/dial", r#"{"dial":"fd","val":-1}"#).await.0, 200);
        assert_eq!(req(addr, "POST", "/api/dial", r#"{"dial":"td","val":1}"#).await.0, 400);
        for b in [r#"{"dial":"fd","val":51}"#, r#"{"dial":"rd","val":-51}"#, r#"{"dial":"md","val":256}"#, r#"{"dial":"sfd","val":-1}"#] {
            assert_eq!(req(addr, "POST", "/api/dial", b).await.0, 400, "{b}");
        }
        assert_eq!(req(addr, "POST", "/api/focus", r#"{"steps":200}"#).await.0, 200);
        assert_eq!(req(addr, "POST", "/api/af", r#"{"on":true}"#).await.0, 200);
        let (c, b) = req(addr, "POST", "/api/cmd", r#"{"lines":["press live 0"]}"#).await;
        assert_eq!((c, b.contains("press ok live")), (200, true));
        let (c, b) = req(addr, "POST", "/api/cmd", r#"{"lines":["shell MED_NFformat"]}"#).await;
        assert_eq!((c, b.contains(r#""ok":false"#)), (400, true));
        assert_eq!(req(addr, "POST", "/api/cmd", r#"{"lines":["setting set 0x2c3 1"]}"#).await.0, 400);
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"menu\r\nshell MED_RM"}"#).await.0, 400);

        assert_eq!(req(addr, "POST", "/api/setting", r#"{"id":760,"val":1}"#).await.0, 400); // 0x2F8
        assert_eq!(req(addr, "POST", "/api/setting", r#"{"id":707,"val":256}"#).await.0, 400);
        let (c, b) = req(addr, "POST", "/api/setting", r#"{"id":707,"val":1}"#).await;
        assert_eq!((c, b.as_str()), (200, r#"{"ok":true,"old":0}"#));
        let (c, b) = req(addr, "GET", "/api/setting?id=0x2c3", "").await;
        assert_eq!((c, serde_json::from_str::<Value>(&b).unwrap()), (200, json!({"ok": true, "id": 707, "val": 1})));

        let (c, b) = req(addr, "GET", "/api/ls?path=C:%5CDCIM", "").await;
        assert_eq!((c, b.contains("100PENTX")), (200, true));
        assert_eq!(req(addr, "GET", "/api/file?path=C:%5Cnope", "").await.0, 502);
        assert_eq!(req(addr, "GET", "/", "").await.0, 200);

        // v2: a shot with the AF half press held releases it, and State.held says so
        assert_eq!(req(addr, "POST", "/api/af", r#"{"on":true}"#).await.0, 200);
        assert!(hub.held.lock().unwrap().contains("sws"));
        let (c, b) = req(addr, "POST", "/api/shoot", "{}").await;
        assert_eq!((c, b.contains(r#""ok":true"#), b.contains(r#""file":"#)), (200, true, true), "{b}");
        assert!(hub.held.lock().unwrap().is_empty(), "{:?}", hub.held.lock().unwrap());
        let (c, b) = req(addr, "POST", "/api/trigger", "{}").await; // idle: same as /api/shoot
        assert_eq!((c, b.contains(r#""ok":true"#)), (200, true), "{b}");
        // a bounced footswitch: two triggers at once give one shot and one 409
        let (t1, t2) = tokio::join!(req(addr, "POST", "/api/trigger", "{}"), req(addr, "POST", "/api/trigger", "{}"));
        let mut codes = [t1.0, t2.0];
        codes.sort();
        assert_eq!(codes, [200, 409], "{t1:?} {t2:?}");
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"sws","action":"down"}"#).await.0, 200);
        assert!(hub.held.lock().unwrap().contains("sws"));
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"sws","action":"up"}"#).await.0, 200);
        assert!(hub.held.lock().unwrap().is_empty());
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"sws","action":"wiggle"}"#).await.0, 400);
        // the lever: `live` is held (State.held) until released
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"live","action":"down"}"#).await.0, 200);
        let st: Value = serde_json::from_str(&req(addr, "GET", "/api/state", "").await.1).unwrap();
        assert_eq!(st["held"], json!(["live"]), "{st}");
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"live","action":"up"}"#).await.0, 200);
        let st: Value = serde_json::from_str(&req(addr, "GET", "/api/state", "").await.1).unwrap();
        assert_eq!(st["held"], json!([]), "{st}");
        let (c, b) = req(addr, "GET", "/api/exposure", "").await;
        assert_eq!((c, b.contains(r#""shutter":null"#)), (200, true));
        let (c, b) = req(addr, "GET", "/api/gallery", "").await;
        assert_eq!((c, b.contains(r#""folders":["100PENTX"]"#)), (200, true), "{b}");
        let (c, b) = req(addr, "POST", "/api/jobs", r#"{"type":"interval","every_s":5,"frames":3}"#).await;
        assert_eq!(c, 200, "{b}");
        let id = serde_json::from_str::<Value>(&b).unwrap()["id"].as_u64().unwrap();
        assert_eq!(req(addr, "POST", "/api/jobs", r#"{"type":"stack","frames":2,"step":10}"#).await.0, 409);
        assert_eq!(req(addr, "DELETE", &format!("/api/jobs/{id}"), "").await.0, 200);
        for _ in 0..50 {
            tokio::time::sleep(std::time::Duration::from_millis(100)).await;
            if req(addr, "GET", "/api/jobs", "").await.1.contains("cancelled") {
                break;
            }
        }
        assert!(req(addr, "GET", "/api/jobs", "").await.1.contains(r#""state":"cancelled""#));
        assert_eq!(req(addr, "POST", "/api/jobs", r#"{"type":"hdr"}"#).await.0, 400);
        assert_eq!(req(addr, "POST", "/api/jobs", r#"{"type":"hdr","ev":[0,6]}"#).await.0, 400);
        // one +1 EV frame: the demo's rear dial moves 0x2d while the EV button is held; 0 EV comes back
        // (the demo writes no file, so the shot waits its 8 s for one)
        assert_eq!(req(addr, "POST", "/api/jobs", r#"{"type":"hdr","ev":[1]}"#).await.0, 200);
        let mut jobs = String::new();
        for _ in 0..150 {
            tokio::time::sleep(std::time::Duration::from_millis(100)).await;
            jobs = req(addr, "GET", "/api/jobs", "").await.1;
            if !jobs.contains("running") {
                break;
            }
        }
        assert!(jobs.contains(r#""done":1,"id":2,"msg":"","state":"done","total":1,"type":"hdr""#), "{jobs}");
        assert!(req(addr, "GET", "/api/setting?id=0x2d", "").await.1.contains(r#""val":64"#));
        let (c, b) = req(addr, "POST", "/api/sync", "{}").await;
        assert_eq!((c, b.contains("AGENT.KPH\"") || !root.join("mods/assets/kphb/agent.kphb").exists()), (200, true), "{b}");
        assert!(req(addr, "POST", "/api/sync", "{}").await.1.contains(r#""updated":[]"#)); // the second time all is the same
        assert_eq!(req(addr, "POST", "/api/key", r#"{"key":"lv"}"#).await.0, 400); // not in the agent's table
        let st: Value = serde_json::from_str(&req(addr, "GET", "/api/state", "").await.1).unwrap();
        assert!(st["focus_pos"].is_i64() && st["tether"]["on"] == true && st["job"].is_null(), "{st}");
        let (c, b) = req(addr, "GET", "/api/thumb?path=C:%5CDCIM%5C100PENTX%5CKP_LIVE_STATUS.PNG", "").await;
        assert!(c == 200 || !root.join("ext/kp_live_status.png").exists(), "{c} {b}");
        assert_eq!(req(addr, "POST", "/api/rate", r#"{"local":"session/../x","rating":3}"#).await.0, 400);
        assert_eq!(req(addr, "GET", "/session/..%2Fx", "").await.0, 404);
        assert_eq!(req(addr, "GET", "/session/a/..%2F..%2Fx", "").await.0, 404);
        assert_eq!(req(addr, "POST", "/api/tether", r#"{"on":false}"#).await.0, 200);
        assert_eq!(req(addr, "GET", "/../Cargo.toml", "").await.0, 404);

        // sessions and naming
        assert_eq!(req(addr, "POST", "/api/sessions", r#"{"name":"../x"}"#).await.0, 400);
        assert_eq!(req(addr, "POST", "/api/sessions", r#"{"name":"Shoot1"}"#).await.0, 200);
        assert_eq!(req(addr, "POST", "/api/sessions", r#"{"name":"Shoot1"}"#).await.0, 409);
        assert_eq!(req(addr, "POST", "/api/session/select", r#"{"name":"Nope"}"#).await.0, 400);
        assert_eq!(req(addr, "POST", "/api/session", r#"{"template":"{bad}"}"#).await.0, 400);
        let (c, b) = req(addr, "POST", "/api/session", r#"{"sub":"Look1","template":"{session}_{sub}_{seq:03}"}"#).await;
        assert_eq!((c, b.contains(r#""sub":"Look1""#)), (200, true), "{b}");
        let st: Value = serde_json::from_str(&req(addr, "GET", "/api/state", "").await.1).unwrap();
        assert_eq!(st["session"]["name"], "Shoot1", "{st}");
        assert!(req(addr, "GET", "/api/sessions", "").await.1.contains(r#""sessions":["Shoot1"]"#));
        if root.join("ext/kp_live_status.png").exists() {
            let (c, b) = req(addr, "POST", "/api/download", r#"{"path":"C:\\DCIM\\100PENTX\\KP_LIVE_STATUS.PNG"}"#).await;
            assert_eq!((c, b.as_str()), (200, r#"{"local":"session/Shoot1/Captures/Look1/Shoot1_Look1_001.PNG","ok":true}"#));
            assert_eq!(req(addr, "GET", "/session/Shoot1/Captures/Look1/Shoot1_Look1_001.PNG", "").await.0, 200);
            assert!(sess_dir.join("Shoot1/Captures/Look1/Shoot1_Look1_001.PNG").is_file());
            let (_, b) = req(addr, "GET", "/api/gallery", "").await;
            assert!(b.contains(r#""local":"session/Shoot1/Captures/Look1/Shoot1_Look1_001.PNG""#), "{b}");
            assert_eq!(req(addr, "POST", "/api/rate", r#"{"local":"session/Shoot1/Captures/Look1/Shoot1_Look1_001.PNG","rating":3}"#).await.0, 200);
        }
        let _ = std::fs::remove_dir_all(&sess_dir);
    }
}
