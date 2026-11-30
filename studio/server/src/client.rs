//! Studio Client Viewer (`/client`) and the gate in front of every route (docs/kp-studio-api.md, "Client
//! viewer and LAN access"). A peer that is not loopback reaches only LAN_ROUTES, and the data ones only with
//! the session cookie of a PIN login; everything else is 403 by peer address, whatever a UI shows.
use std::collections::HashMap;
use std::io::{Read, Seek, SeekFrom};
use std::net::{IpAddr, SocketAddr};
use std::path::Path;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use axum::body::Bytes;
use axum::extract::ws::{Message, WebSocketUpgrade};
use axum::extract::{ConnectInfo, Query, Request, State};
use axum::http::{HeaderMap, Method, StatusCode, header};
use axum::middleware::Next;
use axum::response::{IntoResponse, Response};
use axum::routing::{get, post};
use axum::{Extension, Json, Router};
use serde_json::{Value, json};
use tokio::sync::broadcast::error::RecvError;

use crate::annotations;
use crate::files;
use crate::ptp::{Error, Result};
use crate::jobs::Ctl;
use crate::session::Sessions;
use crate::worker::Hub;

/// What a LAN peer may ask: (method, exact path, needs the PIN session). HEAD counts as GET.
pub const LAN_ROUTES: [(&str, &str, bool); 8] = [
    ("GET", "/client", false),
    ("GET", "/client/client.js", false),
    ("GET", "/client/client-logic.js", false),
    ("POST", "/client/api/login", false),
    ("GET", "/client/api/shots", true),
    ("GET", "/client/api/img", true),
    ("POST", "/client/api/annotate", true),
    ("GET", "/client/ws", true),
];
const COOKIE: &str = "kp_client";
const SESSION: Duration = Duration::from_secs(12 * 3600);
const MAX_SESSIONS: usize = 64;
const WINDOW: Duration = Duration::from_secs(60);
/// Wrong PINs per minute: per IP, and from everyone (so rotating addresses does not help).
const FAILS_PER_IP: usize = 5;
const FAILS_ALL: usize = 20;
pub const MIN_PIN: usize = 6;

pub struct Gate {
    pin: Option<String>,
    /// `http://<lan ip>:<port>/client` when the server listens beyond loopback.
    pub lan_url: Option<String>,
    sessions: Mutex<HashMap<String, Instant>>, // token -> expiry
    fails: Mutex<Vec<(IpAddr, Instant)>>,
}

/// The peer, put in the request by `guard` for the handlers.
#[derive(Clone, Copy)]
struct Peer(IpAddr);

pub fn is_loopback(ip: IpAddr) -> bool {
    ip.to_canonical().is_loopback() // ::ffff:127.0.0.1 on a dual-stack [::] socket too
}

/// The client URL to show and print (no PIN in it): the listen address, or for 0.0.0.0 / [::] the address of
/// the default route's interface (a UDP connect sends nothing).
pub fn lan_url(addr: SocketAddr) -> String {
    let ip = if addr.ip().is_unspecified() {
        std::net::UdpSocket::bind("0.0.0.0:0")
            .and_then(|s| {
                s.connect("192.0.2.1:9")?;
                s.local_addr()
            })
            .map_or(addr.ip(), |a| a.ip())
    } else {
        addr.ip()
    };
    format!("http://{}/client", SocketAddr::new(ip, addr.port()))
}

/// Constant time over the longer input; the length difference counts as a mismatch.
fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    let mut d = a.len() ^ b.len();
    for i in 0..a.len().max(b.len()) {
        d |= (a.get(i).copied().unwrap_or(0) ^ b.get(i).copied().unwrap_or(0)) as usize;
    }
    std::hint::black_box(d) == 0
}

fn token() -> Option<String> {
    let mut b = [0u8; 32];
    std::fs::File::open("/dev/urandom").and_then(|mut f| f.read_exact(&mut b)).ok()?;
    Some(b.iter().map(|x| format!("{x:02x}")).collect())
}

type Refusal = (StatusCode, &'static str);

impl Gate {
    pub fn new(pin: Option<String>, lan_url: Option<String>) -> Arc<Gate> {
        Arc::new(Gate { pin, lan_url, sessions: Mutex::default(), fails: Mutex::default() })
    }

    /// A session token for the right PIN; failures are rate limited before the PIN is even compared.
    fn login(&self, ip: IpAddr, pin: &str) -> std::result::Result<String, Refusal> {
        let Some(want) = &self.pin else { return Err((StatusCode::FORBIDDEN, "no client PIN is set (--client-pin)")) };
        let now = Instant::now();
        let mut fails = self.fails.lock().unwrap();
        fails.retain(|f| now.duration_since(f.1) < WINDOW);
        if fails.len() >= FAILS_ALL || fails.iter().filter(|f| f.0 == ip).count() >= FAILS_PER_IP {
            return Err((StatusCode::TOO_MANY_REQUESTS, "too many wrong PINs, wait a minute"));
        }
        if !ct_eq(pin.as_bytes(), want.as_bytes()) {
            fails.push((ip, now));
            return Err((StatusCode::FORBIDDEN, "wrong PIN"));
        }
        drop(fails);
        let tok = token().ok_or((StatusCode::INTERNAL_SERVER_ERROR, "no random source"))?;
        let mut s = self.sessions.lock().unwrap();
        s.retain(|_, exp| *exp > now);
        if s.len() >= MAX_SESSIONS {
            let oldest = s.iter().min_by_key(|x| *x.1).map(|x| x.0.clone());
            oldest.map(|k| s.remove(&k));
        }
        s.insert(tok.clone(), now + SESSION);
        Ok(tok)
    }

    fn valid(&self, h: &HeaderMap) -> bool {
        let now = Instant::now();
        let s = self.sessions.lock().unwrap();
        h.get_all(header::COOKIE)
            .iter()
            .filter_map(|v| v.to_str().ok())
            .flat_map(|v| v.split(';'))
            .filter_map(|c| c.trim().strip_prefix(COOKIE)?.strip_prefix('='))
            .any(|t| s.get(t).is_some_and(|exp| *exp > now))
    }

    /// Why a request stops before its handler; None = it goes on.
    fn check(&self, peer: Option<IpAddr>, method: &Method, path: &str, h: &HeaderMap) -> Option<Refusal> {
        // a browser on this machine must not be steered here by another site: DNS rebinding (Host) and CSRF (Origin)
        let host = h.get(header::HOST).map(|v| v.to_str().unwrap_or(""));
        if host.is_some_and(|x| !host_ok(x)) {
            return Some((StatusCode::FORBIDDEN, "Host must be an IP address or localhost"));
        }
        let fetch = |k: &str| h.get(k).and_then(|v| v.to_str().ok());
        if fetch("sec-fetch-site").is_some_and(|s| !matches!(s, "same-origin" | "same-site" | "none")) && fetch("sec-fetch-mode") != Some("navigate") {
            return Some((StatusCode::FORBIDDEN, "cross-site request"));
        }
        if let Some(o) = h.get(header::ORIGIN) {
            let same = o.to_str().ok().and_then(|o| o.split_once("://")).zip(host).is_some_and(|((_, a), x)| a.eq_ignore_ascii_case(x));
            if !same {
                return Some((StatusCode::FORBIDDEN, "cross-site request"));
            }
        }
        match peer {
            None => return Some((StatusCode::FORBIDDEN, "no peer address")),
            Some(ip) if is_loopback(ip) => return None,
            Some(_) => {}
        }
        let m = if method == Method::HEAD { "GET" } else { method.as_str() };
        match LAN_ROUTES.iter().find(|r| r.0 == m && r.1 == path) {
            None => Some((StatusCode::FORBIDDEN, "LAN clients reach only the /client viewer")),
            Some(r) if r.2 && !self.valid(h) => Some((StatusCode::UNAUTHORIZED, "PIN needed")),
            _ => None,
        }
    }
}

fn host_ok(h: &str) -> bool {
    let port_ok = |p: &str| p.parse::<u16>().is_ok();
    let (name, ok) = match h.strip_prefix('[') {
        // `[v6]` or `[v6]:port`, nothing else after the bracket
        Some(r) => r.split_once(']').map_or(("", false), |(n, rest)| (n, rest.is_empty() || rest.strip_prefix(':').is_some_and(port_ok))),
        None => h.rsplit_once(':').map_or((h, true), |(n, p)| (n, port_ok(p))),
    };
    ok && (name.eq_ignore_ascii_case("localhost") || name.parse::<IpAddr>().is_ok())
}

fn refuse((code, msg): Refusal) -> Response {
    (code, Json(json!({"ok": false, "error": msg}))).into_response()
}

/// The middleware on the whole router (routes and the static fallback).
pub async fn guard(State(g): State<Arc<Gate>>, mut req: Request, next: Next) -> Response {
    let peer = req.extensions().get::<ConnectInfo<SocketAddr>>().map(|c| c.0.ip());
    if let Some(r) = g.check(peer, req.method(), req.uri().path(), req.headers()) {
        return refuse(r);
    }
    req.extensions_mut().insert(Peer(peer.unwrap()));
    next.run(req).await
}

struct Ctx {
    ctl: Arc<Ctl>,
    gate: Arc<Gate>,
}
type C = State<Arc<Ctx>>;

pub fn routes(ctl: Arc<Ctl>, gate: Arc<Gate>) -> Router {
    Router::new()
        .route("/client", get(|c: C| asset(c, "client.html")))
        .route("/client/client.js", get(|c: C| asset(c, "client.js")))
        .route("/client/client-logic.js", get(|c: C| asset(c, "client-logic.js")))
        .route("/client/api/login", post(login))
        .route("/client/api/shots", get(shots))
        .route("/client/api/img", get(img))
        .route("/client/api/annotate", post(annotate_api))
        .route("/client/ws", get(ws))
        .route("/api/client", get(info))
        .with_state(Arc::new(Ctx { ctl, gate }))
}

/// Sets annotations and tells every main UI and client (`{"type": "annotation", "local", "ann"}` on the events).
pub fn annotate(hub: &Hub, sess: &Sessions, local: &str, patch: &Value, from: &str) -> Result<Value> {
    let ann = annotations::set(sess, local, patch, from)?;
    let _ = hub.events.send(json!({"type": "annotation", "local": local, "ann": ann}));
    Ok(ann)
}

async fn asset(State(c): C, name: &str) -> Response {
    let mime = if name.ends_with(".html") { "text/html; charset=utf-8" } else { "text/javascript" };
    match tokio::fs::read(c.ctl.root.join("studio/web").join(name)).await {
        Ok(b) => ([(header::CONTENT_TYPE, mime)], b).into_response(),
        Err(_) => refuse((StatusCode::NOT_FOUND, "not found")),
    }
}

/// Loopback only (not in LAN_ROUTES): what the main UI's Share popover shows.
async fn info(State(c): C) -> Json<Value> {
    Json(json!({"ok": true, "lan_url": c.gate.lan_url, "pin": c.gate.pin.is_some()}))
}

async fn login(State(c): C, Extension(Peer(ip)): Extension<Peer>, b: Bytes) -> Response {
    let Some(pin) = serde_json::from_slice::<Value>(&b).ok().and_then(|v| v["pin"].as_str().map(String::from)) else {
        return refuse((StatusCode::BAD_REQUEST, "body: {\"pin\": \"...\"}"));
    };
    match c.gate.login(ip, &pin) {
        Ok(tok) => {
            let cookie = format!("{COOKIE}={tok}; Path=/client; HttpOnly; SameSite=Strict; Max-Age={}", SESSION.as_secs());
            ([(header::SET_COOKIE, cookie)], Json(json!({"ok": true}))).into_response()
        }
        Err(r) => refuse(r),
    }
}

const PICTURES: [&str; 5] = [".JPG", ".JPEG", ".DNG", ".PEF", ".PNG"];

/// The downloaded pictures of the current session (its index, `Sessions::current_files`), newest first,
/// with their annotations. A LAN client sees only these: it never makes the server read the camera.
async fn shots(State(c): C) -> Json<Value> {
    let ctl = c.ctl.clone();
    let list = tokio::task::spawn_blocking(move || {
        let mut v: Vec<(std::time::SystemTime, String, String, u64)> = ctl
            .sessions
            .current_files()
            .into_iter()
            .filter_map(|(local, f)| {
                let name = f.file_name()?.to_str()?.to_string();
                let up = name.to_uppercase();
                let m = f.metadata().ok()?;
                PICTURES.iter().any(|x| up.ends_with(x)).then_some(())?;
                Some((m.modified().ok()?, local, name, m.len()))
            })
            .collect();
        v.sort_by(|a, b| b.0.cmp(&a.0).then(b.1.cmp(&a.1)));
        v.truncate(1000);
        v.into_iter()
            .map(|(_, local, name, size)| {
                let ann = annotations::get(&ctl.sessions, &local).unwrap_or_default();
                json!({"local": local, "name": name, "size": size, "ann": ann})
            })
            .collect::<Vec<_>>()
    })
    .await
    .unwrap_or_default();
    Json(json!({"ok": true, "shots": list}))
}

/// `?local=session/<session>/Captures/...&size=N` (a file of the current session): an embedded preview of
/// at least N px (JPEG MakerNote/Exif, DNG/PEF TIFF previews) or, without `size` or when none is that big,
/// the largest one / the whole JPEG or PNG.
async fn img(State(c): C, Query(q): Query<HashMap<String, String>>) -> Result<Response> {
    let local = q.get("local").ok_or_else(|| Error::Refused("local is required".into()))?;
    let path = c.ctl.sessions.current_file(local)?;
    let size = q.get("size").and_then(|s| s.parse().ok());
    let b = tokio::task::spawn_blocking(move || preview(&path, size)).await.map_err(|e| Error::Refused(e.to_string()))??;
    let mime = if b.starts_with(b"\x89PNG") { "image/png" } else { "image/jpeg" };
    Ok(([(header::CONTENT_TYPE, mime), (header::CACHE_CONTROL, "private, max-age=3600")], b).into_response())
}

fn preview(path: &Path, size: Option<u64>) -> Result<Vec<u8>> {
    // the server path stays in the server log: LAN clients get no file system layout
    let io = |e: std::io::Error| {
        eprintln!("kp-studio: client preview {}: {e}", path.display());
        Error::Refused("cannot read the picture".into())
    };
    let head = |n: u64| -> Result<Vec<u8>> {
        let mut b = Vec::new();
        std::fs::File::open(path).and_then(|f| f.take(n).read_to_end(&mut b)).map_err(io)?;
        Ok(b)
    };
    let slice = |off: u64, len: u64| -> Result<Vec<u8>> {
        if len > 32 << 20 {
            return Err(Error::Refused("preview too big".into()));
        }
        let mut b = vec![0; len as usize];
        let mut f = std::fs::File::open(path).map_err(io)?;
        f.seek(SeekFrom::Start(off)).and_then(|_| f.read_exact(&mut b)).map_err(io)?;
        Ok(b)
    };
    let up = path.to_string_lossy().to_uppercase();
    if up.ends_with(".JPG") || up.ends_with(".JPEG") || up.ends_with(".PNG") {
        if let Some(sz) = size.filter(|_| !up.ends_with(".PNG"))
            && let Some((off, len, _)) = files::jpeg_thumb(&head(64 << 10)?, sz)
        {
            return slice(off, len);
        }
        return std::fs::read(path).map_err(io);
    }
    if !(up.ends_with(".DNG") || up.ends_with(".PEF")) {
        return Err(Error::Refused("not a picture".into()));
    }
    let h = head(256 << 10)?;
    let (off, len) = size.map_or_else(|| files::tiff_preview(&h), |s| files::tiff_preview_min(&h, s)).ok_or_else(|| Error::Refused("no embedded preview".into()))?;
    let b = slice(off, len)?;
    b.starts_with(&[0xFF, 0xD8]).then_some(b).ok_or_else(|| Error::Refused("the preview is not a JPEG".into()))
}

async fn annotate_api(State(c): C, b: Bytes) -> Result<Json<Value>> {
    let mut v: Value = serde_json::from_slice(&b).map_err(|e| Error::Refused(format!("bad request body: {e}")))?;
    let local = v["local"].as_str().ok_or_else(|| Error::Refused("local is required".into()))?.to_string();
    v.as_object_mut().unwrap().remove("local");
    c.ctl.sessions.current_file(&local)?; // a client annotates only what it can list
    Ok(Json(json!({"ok": true, "ann": annotate(&c.ctl.hub, &c.ctl.sessions, &local, &v, "client")?})))
}

/// What a client hears: downloaded shots and annotation changes; no camera state, logs or jobs.
fn client_event(v: &Value) -> Option<Value> {
    match v["type"].as_str()? {
        "file" => v["local"].as_str().map(|l| json!({"type": "shot", "local": l})),
        "annotation" => Some(v.clone()),
        _ => None,
    }
}

async fn ws(State(c): C, h: HeaderMap, ws: WebSocketUpgrade) -> Response {
    ws.on_upgrade(move |mut sock| async move {
        let mut evs = c.ctl.hub.events.subscribe();
        // the PIN session was checked at the upgrade only: an expired or evicted one closes the socket here
        // (only a socket opened with one: loopback peers and PIN-less setups have no cookie to check)
        let pinned = c.gate.valid(&h);
        let mut check = tokio::time::interval(std::time::Duration::from_secs(30));
        loop {
            let msg = tokio::select! {
                _ = check.tick() => if !pinned || c.gate.valid(&h) { continue } else { break },
                e = evs.recv() => match e {
                    // `/api/rate` takes files of any session: a client sees only the current one's
                    Ok(v) if v["type"] == "annotation" && v["local"].as_str().is_none_or(|l| c.ctl.sessions.current_file(l).is_err()) => continue,
                    Ok(v) => match client_event(&v) { Some(m) => m, None => continue },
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
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;
    use axum::body::Body;
    use tower::ServiceExt;

    const LAN: &str = "192.168.1.50:40000";
    const LAN2: &str = "192.168.1.51:40000";

    /// A root with the real studio/web and an empty sessions dir of its own (`<root>/sessions`).
    fn test_root() -> PathBuf {
        let r = std::env::temp_dir().join(format!("kp-client-test-{}-{:?}", std::process::id(), std::thread::current().id()));
        let _ = std::fs::remove_dir_all(&r);
        std::fs::create_dir_all(r.join("sessions")).unwrap();
        std::os::unix::fs::symlink(PathBuf::from(crate::ROOT).join("studio").canonicalize().unwrap(), r.join("studio")).unwrap();
        r
    }

    fn app(root: &Path, pin: Option<&str>) -> (Router, Arc<Ctl>) {
        let (hub, _jobs) = Hub::new(true, "demo"); // no worker: a LAN request must never get this far
        let ctl = Ctl::new(hub, root.to_path_buf(), Sessions::open(root.join("sessions")));
        (crate::http::router(ctl.clone(), Gate::new(pin.map(String::from), Some("http://x/client".into()))), ctl)
    }

    /// A downloaded file of the current session, as `files::download` leaves it: (local, path).
    fn shot(ctl: &Ctl, cam: &str, data: &[u8]) -> (String, PathBuf) {
        let (local, f) = ctl.sessions.target(cam, None).unwrap();
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::fs::write(&f, data).unwrap();
        (local, f)
    }

    async fn call(app: &Router, peer: &str, method: &str, path: &str, hdr: &[(&str, &str)], body: &str) -> (u16, HeaderMap, String) {
        let mut r = Request::builder().method(method).uri(path).header("host", "192.168.1.2:8732");
        for (k, v) in hdr {
            r = r.header(*k, *v);
        }
        let mut req = r.body(Body::from(body.to_string())).unwrap();
        req.extensions_mut().insert(ConnectInfo(peer.parse::<SocketAddr>().unwrap()));
        let res = app.clone().oneshot(req).await.unwrap();
        let (code, h) = (res.status().as_u16(), res.headers().clone());
        let b = axum::body::to_bytes(res.into_body(), 1 << 26).await.unwrap();
        (code, h, String::from_utf8_lossy(&b).into())
    }

    /// Every `.route(...)` of http.rs and of this file, so a route added later is in the table by itself.
    fn all_routes() -> Vec<(String, String)> {
        let mut out = Vec::new();
        for src in [include_str!("http.rs"), include_str!("client.rs"), include_str!("camctl.rs")] {
            for line in src.lines().map(str::trim).filter(|l| l.starts_with(".route(\"")) {
                let path = line[8..].split('"').next().unwrap().replace("{id}", "1").replace("{name}", "x.jpg").replace("{*name}", "S/Captures/x.jpg");
                for (m, tag) in [("GET", "get("), ("POST", "post("), ("DELETE", "delete(")] {
                    if line.contains(tag) {
                        out.push((m.to_string(), path.clone()));
                    }
                }
            }
        }
        assert!(out.len() > 35, "{out:?}");
        for p in ["/api/trigger", "/api/session", "/api/sessions", "/session/S/Captures/x.jpg", "/api/emu/knob", "/api/raw.jpg"] {
            assert!(out.iter().any(|r| r.1 == p), "{p} not parsed from http.rs");
        }
        out
    }

    #[tokio::test]
    async fn lan_gating_every_route() {
        let root = test_root();
        let (a, ctl) = app(&root, Some("246810"));
        let (local, _) = shot(&ctl, "C:\\DCIM\\100_0101\\IMGP0001.JPG", b"\xFF\xD8\xFF\xD9"); // a real file behind /session/...
        let sess = ctl.sessions.info()["name"].as_str().unwrap().to_string();
        let (c, h, _) = call(&a, LAN, "POST", "/client/api/login", &[], r#"{"pin":"246810"}"#).await;
        assert_eq!(c, 200);
        let cookie = h[header::SET_COOKIE].to_str().unwrap().split(';').next().unwrap().to_string();
        let mut extra: Vec<(String, String)> = ["/", "/index.html", "/app.js", "/qr.js", "/client/", "/client/x.js", "/client/../api/state",
            "/client/api/shots/../../api/state", "/client/api%2Fshots", "/CLIENT", "/client/api/shots/"]
            .iter()
            .map(|p| ("GET".to_string(), p.to_string()))
            .chain([format!("/{local}"), format!("/session/{sess}/session.json")].map(|p| ("GET".into(), p)))
            .collect();
        extra.extend([("POST", "/client"), ("PUT", "/client/api/annotate"), ("DELETE", "/client/api/shots"), ("POST", "/api/client")].map(|(m, p)| (m.into(), p.into())));
        for (m, p) in all_routes().into_iter().chain(extra) {
            let lan_ok = LAN_ROUTES.iter().any(|r| r.0 == m && r.1 == p);
            for auth in [false, true] {
                let hdr: &[(&str, &str)] = if auth { &[("cookie", &cookie)] } else { &[] };
                let (c, _, b) = call(&a, LAN, &m, &p, hdr, "{}").await;
                match lan_ok {
                    false => assert_eq!(c, 403, "{m} {p} auth={auth}: {b}"),
                    true => assert_ne!(c, 403, "{m} {p} auth={auth}: {b}"),
                }
            }
        }
        // the data routes need the cookie
        for (m, p, needs) in LAN_ROUTES {
            let (c, _, _) = call(&a, LAN, m, p, &[], "{}").await;
            assert_eq!(c == 401, needs, "{m} {p}");
        }
        // loopback: everything goes through to the handler, no PIN
        for p in ["/api/state", "/client", "/client/api/shots", "/api/client", "/", "/qr.js"] {
            let (c, _, b) = call(&a, "127.0.0.1:5000", "GET", p, &[], "").await;
            assert_eq!(c, 200, "{p}: {b}");
        }
        assert_eq!(call(&a, "[::ffff:127.0.0.1]:5000", "GET", "/api/state", &[], "").await.0, 200);
        assert_eq!(call(&a, "[::1]:5000", "GET", "/api/state", &[], "").await.0, 200);
        assert_eq!(call(&a, "[::ffff:192.168.1.50]:5000", "GET", "/api/state", &[], "").await.0, 403);
        // another site in the owner's browser: CSRF by Origin, DNS rebinding by Host
        assert_eq!(call(&a, "127.0.0.1:5000", "POST", "/api/shoot", &[("origin", "http://evil.example")], "{}").await.0, 403);
        assert_eq!(call(&a, "127.0.0.1:5000", "GET", "/ws/events", &[("origin", "null")], "").await.0, 403);
        let (c, _, b) = call(&a, "127.0.0.1:5000", "GET", "/api/state", &[("origin", "http://192.168.1.2:8732")], "").await;
        assert_eq!(c, 200, "{b}");
        let mut req = Request::builder().uri("/api/state").header("host", "evil.example:8732").body(Body::empty()).unwrap();
        req.extensions_mut().insert(ConnectInfo("127.0.0.1:5000".parse::<SocketAddr>().unwrap()));
        assert_eq!(a.clone().oneshot(req).await.unwrap().status(), 403);
        // no peer address (served without connect info): closed
        let req = Request::builder().uri("/api/state").body(Body::empty()).unwrap();
        assert_eq!(a.clone().oneshot(req).await.unwrap().status(), 403);
        let _ = std::fs::remove_dir_all(&root);
    }

    #[tokio::test]
    async fn pin_cookie_and_rate_limit() {
        let root = test_root();
        let (a, ctl) = app(&root, Some("246810"));
        let (c, _, b) = call(&a, LAN, "GET", "/client/api/shots", &[], "").await;
        assert_eq!((c, b.contains("PIN needed")), (401, true));
        for _ in 0..FAILS_PER_IP {
            assert_eq!(call(&a, LAN, "POST", "/client/api/login", &[], r#"{"pin":"000000"}"#).await.0, 403);
        }
        // locked for the minute, even with the right PIN; another address still logs in
        assert_eq!(call(&a, LAN, "POST", "/client/api/login", &[], r#"{"pin":"246810"}"#).await.0, 429);
        assert_eq!(call(&a, LAN2, "POST", "/client/api/login", &[], r#"{"pin":"2468100"}"#).await.0, 403);
        assert_eq!(call(&a, LAN2, "POST", "/client/api/login", &[], r#"{"pin":"24681"}"#).await.0, 403);
        let (c, h, _) = call(&a, LAN2, "POST", "/client/api/login", &[], r#"{"pin":"246810"}"#).await;
        assert_eq!(c, 200);
        let set = h[header::SET_COOKIE].to_str().unwrap();
        assert!(set.contains("HttpOnly") && set.contains("SameSite=Strict") && set.contains("Path=/client") && !set.contains("246810"), "{set}");
        let cookie = set.split(';').next().unwrap();
        assert_eq!(cookie.len(), COOKIE.len() + 1 + 64);
        let (c, _, b) = call(&a, LAN2, "GET", "/client/api/shots", &[("cookie", cookie)], "").await;
        assert_eq!((c, b.as_str()), (200, r#"{"ok":true,"shots":[]}"#));
        assert_eq!(call(&a, LAN2, "GET", "/client/api/shots", &[("cookie", "kp_client=00ff")], "").await.0, 401);
        assert_eq!(call(&a, LAN2, "GET", "/api/state", &[("cookie", cookie)], "").await.0, 403);

        // annotations through the client API reach the store and the events
        let mut ev = ctl.hub.events.subscribe();
        let (local, f) = shot(&ctl, "C:\\DCIM\\100_0101\\IMGP0001.JPG", b"\xFF\xD8\xFF\xD9");
        let local = local.as_str();
        let ann = annotate(&ctl.hub, &ctl.sessions, local, &json!({"rating": 4, "color": "red", "comment": "nice"}), "client").unwrap();
        assert_eq!((ann["rating"].as_u64(), ann["color"].as_str()), (Some(4), Some("red")));
        assert_eq!(annotations::get(&ctl.sessions, local).unwrap(), ann);
        assert!(f.with_file_name(format!("{}.json", f.file_name().unwrap().to_string_lossy())).is_file()); // the sidecar next to the session file
        assert_eq!(ev.try_recv().unwrap(), json!({"type": "annotation", "local": local, "ann": ann}));
        let body = json!({"local": local, "pick": false}).to_string();
        let (c, _, b) = call(&a, LAN2, "POST", "/client/api/annotate", &[("cookie", cookie)], &body).await;
        assert_eq!(c, 200, "{b}");
        assert_eq!(annotations::get(&ctl.sessions, local).unwrap()["pick"], false);
        // the main UI's /api/rate writes the same sidecar (rating, pick) and keeps the colour and comments
        assert_eq!(call(&a, "127.0.0.1:5000", "POST", "/api/rate", &[], &json!({"local": local, "rating": 2, "pick": true}).to_string()).await.0, 200);
        let got = annotations::get(&ctl.sessions, local).unwrap();
        assert_eq!((got["rating"].as_u64(), got["pick"].as_bool(), got["color"].as_str(), got["comments"].as_array().unwrap().len()), (Some(2), Some(true), Some("red"), 1));

        // a client reaches only the current session's indexed files: not another session, not a file outside the index
        let cur = ctl.sessions.info()["name"].as_str().unwrap().to_string();
        let other = root.join("sessions/Other/Captures");
        std::fs::create_dir_all(&other).unwrap();
        std::fs::write(other.join("X.JPG"), b"\xFF\xD8\xFF\xD9").unwrap();
        std::fs::write(root.join(format!("sessions/{cur}/Captures/LOOSE.JPG")), b"\xFF\xD8\xFF\xD9").unwrap();
        let sidecar = format!("{local}.json");
        let bads = ["session/../x".to_string(), "session/Other/Captures/X.JPG".into(), format!("session/{cur}/Captures/LOOSE.JPG"),
            format!("session/{cur}/session.json"), format!("session/{cur}/../Other/Captures/X.JPG"), sidecar.clone(), "session/x".into(), "../../etc/passwd".into()];
        for bad in &bads {
            let body = json!({"local": bad, "pick": false}).to_string();
            assert_eq!(call(&a, LAN2, "POST", "/client/api/annotate", &[("cookie", cookie)], &body).await.0, 400, "{bad}");
            let q = bad.replace('/', "%2F");
            assert_eq!(call(&a, LAN2, "GET", &format!("/client/api/img?local={q}"), &[("cookie", cookie)], "").await.0, 400, "{bad}");
        }
        assert!(!root.join("sessions/Other/Captures/X.JPG.json").exists());
        let body = json!({"local": local, "x": 1}).to_string();
        assert_eq!(call(&a, LAN2, "POST", "/client/api/annotate", &[("cookie", cookie)], &body).await.0, 400);
        let (c, _, b) = call(&a, LAN2, "GET", "/client/api/shots", &[("cookie", cookie)], "").await;
        assert!(c == 200 && b.contains(&format!(r#""local":"{local}""#)) && b.contains(r#""rating":2"#) && !b.contains("LOOSE") && !b.contains("Other"), "{b}");
        let (c, h, _) = call(&a, LAN2, "GET", &format!("/client/api/img?local={local}"), &[("cookie", cookie)], "").await;
        assert_eq!((c, h[header::CONTENT_TYPE].to_str().unwrap()), (200, "image/jpeg"));

        // the global cap: rotating addresses does not get more guesses
        let g = Gate::new(Some("246810".into()), None);
        for i in 0..FAILS_ALL {
            assert_eq!(g.login(format!("10.0.0.{i}").parse().unwrap(), "x").unwrap_err().0, StatusCode::FORBIDDEN);
        }
        assert_eq!(g.login("10.0.1.1".parse().unwrap(), "246810").unwrap_err().0, StatusCode::TOO_MANY_REQUESTS);
        // no PIN configured: no LAN login at all
        assert_eq!(Gate::new(None, None).login("10.0.0.1".parse().unwrap(), "").unwrap_err().0, StatusCode::FORBIDDEN);
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn helpers() {
        assert!(ct_eq(b"123456", b"123456") && !ct_eq(b"123456", b"123457") && !ct_eq(b"12345", b"123456") && !ct_eq(b"", b"1"));
        for (h, ok) in [("127.0.0.1:8732", true), ("localhost:8732", true), ("[::1]:8732", true), ("192.168.1.2", true), ("evil.example", false), ("evil.example:8732", false), ("127.0.0.1.nip.io:8732", false), ("[::1]", true), ("[::1]evil", false), ("[::1]:x", false), ("[::1", false), ("127.0.0.1:80x", false)] {
            assert_eq!(host_ok(h), ok, "{h}");
        }
        assert!(is_loopback("::ffff:127.0.0.1".parse().unwrap()) && !is_loopback("::ffff:10.0.0.1".parse().unwrap()));
        assert_eq!(client_event(&json!({"type": "file", "path": "C:\\x", "local": null})), None);
        assert_eq!(client_event(&json!({"type": "file", "path": "C:\\x", "local": "session/X.JPG"})), Some(json!({"type": "shot", "local": "session/X.JPG"})));
        assert_eq!(client_event(&json!({"type": "log", "text": "secret"})), None);
        assert_eq!(client_event(&json!({"type": "state"})), None);
        assert_eq!(lan_url("10.1.2.3:8732".parse().unwrap()), "http://10.1.2.3:8732/client");
    }
}
