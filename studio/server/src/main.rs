//! KP Studio server: http://127.0.0.1:8732/ for the Pentax KP over USB PTP (docs/kp-studio-api.md).
mod annotations;
mod client;
mod camctl;
mod demo;
mod exposure;
mod export;
mod files;
mod frame;
mod http;
mod jobs;
mod knob;
mod mode_names;
mod ptp;
mod ramp;
mod session;
mod xmp;
#[cfg(test)]
mod robust;
mod smartsave;
mod temp;
mod v4l2;
mod worker;

use std::net::SocketAddr;
use std::path::PathBuf;

/// The repository root (studio/web, ext/, emu/kp are found from here).
pub const ROOT: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../..");

fn usage() -> ! {
    eprintln!("usage: kp-studio [--demo | --emu SOCKET] [--port N | --listen ADDR:PORT --client-pin PIN] [--allow-shoot] [--sessions-dir DIR] [--v4l2 /dev/videoN [--v4l2-osd]]");
    eprintln!("  default 127.0.0.1:8732 only, sessions in ext/studio-session; --listen 0.0.0.0:8732 opens the /client viewer to the LAN and needs --client-pin");
    std::process::exit(2)
}

#[tokio::main]
async fn main() {
    let (mut demo, mut port, mut emu, mut allow_shoot, mut sessions, mut v4l2) = (false, 8732u16, None::<PathBuf>, false, None::<PathBuf>, None::<String>);
    let (mut listen, mut pin, mut v4l2_osd) = (None::<SocketAddr>, None::<String>, false);
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--demo" => demo = true,
            "--emu" => emu = Some(args.next().unwrap_or_else(|| usage()).into()),
            "--allow-shoot" => allow_shoot = true,
            "--sessions-dir" => sessions = Some(args.next().unwrap_or_else(|| usage()).into()),
            "--v4l2" => v4l2 = Some(args.next().unwrap_or_else(|| usage())),
            "--v4l2-osd" => v4l2_osd = true,
            "--port" => port = args.next().and_then(|p| p.parse().ok()).unwrap_or_else(|| usage()),
            "--listen" => listen = Some(args.next().and_then(|a| a.parse().ok()).unwrap_or_else(|| usage())),
            "--client-pin" => pin = Some(args.next().unwrap_or_else(|| usage())),
            _ => usage(),
        }
    }
    let addr = listen.unwrap_or(SocketAddr::from(([127, 0, 0, 1], port)));
    let lan = !client::is_loopback(addr.ip());
    if lan && pin.as_ref().is_none_or(|p| p.chars().count() < client::MIN_PIN) {
        eprintln!("kp-studio: {addr} is not loopback: --client-pin <PIN> of {}+ characters is required", client::MIN_PIN);
        std::process::exit(2)
    }
    let gate = client::Gate::new(pin, lan.then(|| client::lan_url(addr)));
    let root = PathBuf::from(ROOT).canonicalize().unwrap_or_else(|_| ROOT.into());
    let usb = if demo { "demo" } else if emu.is_some() { "emu" } else { "25fb:017f" };
    if let Some(e) = &emu {
        let _ = knob::QMP.set(e.with_file_name("qmp.sock"));
    }
    let (hub, jobs) = worker::Hub::new(demo, usb);
    let (h, r) = (hub.clone(), root.clone());
    std::thread::spawn(move || {
        let journal = r.join("ext/settings-journal.tsv");
        let mut silent = 0u32; // USB camera found but its PTP session failed to open, in a row
        worker::run(h, jobs, move || -> ptp::Result<Box<dyn worker::Cam>> {
            if demo {
                return Ok(Box::new(demo::Demo::new(&r)));
            }
            let t: Box<dyn ptp::Transport> = match &emu {
                Some(sock) => Box::new(ptp::open_unix(sock)?),
                None => Box::new(ptp::open_usb()?),
            };
            match ptp::Camera::open(t, journal.clone()) {
                Ok(cam) => {
                    silent = 0;
                    Ok(Box::new(cam))
                }
                Err(e) => {
                    // the link is up but PTP does not answer (e.g. after a camera brown-out): reset the port after 3 tries
                    silent += 1;
                    if emu.is_none() && silent >= 3 {
                        silent = 0;
                        ptp::reset_usb();
                    }
                    Err(e)
                }
            }
        })
    });
    let listener = tokio::net::TcpListener::bind(addr).await.unwrap_or_else(|e| {
        eprintln!("kp-studio: cannot listen on {addr}: {e}");
        std::process::exit(1)
    });
    let port = addr.port();
    eprintln!("kp-studio: http://127.0.0.1:{port}/{}", match usb { "demo" => "  (demo, no camera)", "emu" => "  (QEMU emulator link)", _ => "" });
    if let Some(u) = &gate.lan_url {
        eprintln!("kp-studio: client viewer on the LAN: {u}  (PIN login; LAN peers reach /client only)");
        if !addr.ip().is_unspecified() {
            eprintln!("kp-studio: the main UI answers loopback peers only; listen on 0.0.0.0:{port} to keep it on 127.0.0.1");
        }
    }
    let sessions = session::Sessions::open(sessions.unwrap_or_else(|| root.join("ext/studio-session")));
    eprintln!("kp-studio: sessions in {}", sessions.dir.display());
    let ctl = jobs::Ctl::new(hub.clone(), root, sessions);
    ctl.allow_shoot.store(allow_shoot, std::sync::atomic::Ordering::Relaxed);
    tokio::spawn(ctl.clone().tether_loop());
    let h = hub.clone();
    tokio::spawn(async move {
        // a stuck call changes nothing in the worker's State: push /ws/events when it starts and ends being stuck
        let mut was = false;
        loop {
            tokio::time::sleep(std::time::Duration::from_secs(1)).await;
            let now = h.stuck().is_some();
            if now != was {
                h.state.send_modify(|_| ());
                was = now;
            }
        }
    });
    if let Some(p) = v4l2 {
        v4l2::start(hub.clone(), p, v4l2_osd);
    }
    tokio::spawn(async move {
        let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate()).expect("SIGTERM handler");
        tokio::select! { _ = tokio::signal::ctrl_c() => {}, _ = term.recv() => {} }
        eprintln!("kp-studio: stopping; releasing held keys");
        // a job's shutter keys too; bounded, so a dead camera does not keep the server up
        let _ = tokio::time::timeout(std::time::Duration::from_secs(5), hub.release_all(&["swr", "sws"])).await;
        std::process::exit(0) // open WebSockets would keep a graceful shutdown waiting
    });
    axum::serve(listener, http::router(ctl, gate).into_make_service_with_connect_info::<SocketAddr>()).await.unwrap();
}
