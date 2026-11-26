//! KP Studio server: http://127.0.0.1:8732/ for the Pentax KP over USB PTP (docs/kp-studio-api.md).
mod demo;
mod frame;
mod http;
mod ptp;
mod worker;

use std::path::PathBuf;

/// The repository root (studio/web, ext/, emu/soc are found from here).
pub const ROOT: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../..");

fn usage() -> ! {
    eprintln!("usage: kp-studio [--demo] [--port N]   (default port 8732, listens on 127.0.0.1 only)");
    std::process::exit(2)
}

#[tokio::main]
async fn main() {
    let (mut demo, mut port) = (false, 8732u16);
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--demo" => demo = true,
            "--port" => port = args.next().and_then(|p| p.parse().ok()).unwrap_or_else(|| usage()),
            _ => usage(),
        }
    }
    let root = PathBuf::from(ROOT).canonicalize().unwrap_or_else(|_| ROOT.into());
    let (hub, jobs) = worker::Hub::new(demo);
    let (h, r) = (hub.clone(), root.clone());
    std::thread::spawn(move || {
        let journal = r.join("ext/settings-journal.tsv");
        worker::run(h, jobs, move || -> ptp::Result<Box<dyn worker::Cam>> {
            if demo {
                return Ok(Box::new(demo::Demo::new(&r)));
            }
            Ok(Box::new(ptp::Camera::open(Box::new(ptp::open_usb()?), journal.clone())?))
        })
    });
    let listener = tokio::net::TcpListener::bind(("127.0.0.1", port)).await.unwrap_or_else(|e| {
        eprintln!("kp-studio: cannot listen on 127.0.0.1:{port}: {e}");
        std::process::exit(1)
    });
    eprintln!("kp-studio: http://127.0.0.1:{port}/{}", if demo { "  (demo, no camera)" } else { "" });
    axum::serve(listener, http::router(hub, root)).await.unwrap();
}
