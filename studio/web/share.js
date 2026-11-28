// Client popover (top bar): the /client viewer as a pop-out window for a second monitor, and its LAN URL as a
// QR code (qr.js, no CDN) when the server listens beyond loopback. The PIN is never in the URL or the code.
import { $, el, S, api } from "./core.js";
import { qrSvg } from "./qr.js";

$("#share-open").onclick = () => window.open("/client", "kp-client", "popup,width=1400,height=900");
$("#share-pop").addEventListener("toggle", async (e) => {
  if (e.newState !== "open") return;
  const box = $("#share-lan");
  const j = S.demo ? null : await api("/api/client", undefined, { quiet: true });
  if (!j?.lan_url) {
    box.replaceChildren(el("p", { className: "dim", textContent: "LAN access is off. Start the server with --listen 0.0.0.0:8732 --client-pin <PIN> to let an iPad or laptop on the network open the viewer." }));
    return;
  }
  const qr = el("div", { className: "qr", role: "img", ariaLabel: `QR code of ${j.lan_url}` });
  qr.innerHTML = qrSvg(j.lan_url, 5); // our own markup: only path numbers, no text from outside
  box.replaceChildren(qr, el("p", { className: "mono", textContent: j.lan_url }),
    el("p", { className: "dim", textContent: "Scan it on the iPad, then type the PIN. LAN clients can only see the downloaded shots and rate, label and comment them." }));
});
