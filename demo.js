// The demo: signal points with noise, and a drawn picture that loses blocks below the limits measured with real recordings.
const calm = matchMedia("(prefers-reduced-motion: reduce)").matches;
const view = document.getElementById("view"), dots = document.getElementById("dots"), g = view.getContext("2d"), d = dots.getContext("2d");
const slider = document.getElementById("snr"), out = document.getElementById("snrOut"), verdict = document.getElementById("verdict");
const MODS = { 2: { name: "QPSK", side: 2, limit: 8 }, 3: { name: "16QAM", side: 4, limit: 13 }, 4: { name: "64QAM", side: 8, limit: 23 } };
const W = view.width, H = view.height, BW = 48, BH = 45;
const scene = document.createElement("canvas"); scene.width = W; scene.height = H; const s = scene.getContext("2d");
let mod = 4, snr = 26, t = 0;

const normal = () => Math.sqrt(-2 * Math.log(1 - Math.random())) * Math.cos(2 * Math.PI * Math.random());
const lost = () => 1 / (1 + Math.exp((snr - MODS[mod].limit) * 2.2));     // share of blocks that cannot be read

function gate(z, x, colour) {                                              // a race gate at distance z
  const k = 330 / z, cx = W / 2 + x * k - Math.sin(t / 2) * 60 / z, y = H * .47, w = 1.5 * k, h = 1.35 * k;
  s.strokeStyle = colour; s.lineWidth = Math.max(2, .22 * k); s.lineJoin = "round";
  s.beginPath(); s.moveTo(cx - w / 2, y + .7 * k); s.lineTo(cx - w / 2, y + .7 * k - h); s.lineTo(cx + w / 2, y + .7 * k - h); s.lineTo(cx + w / 2, y + .7 * k); s.stroke();
}

function draw() {
  s.save(); s.translate(W / 2, H / 2); s.rotate(Math.sin(t / 2) * .07); s.scale(1.12, 1.12); s.translate(-W / 2, -H / 2);
  const sky = s.createLinearGradient(0, 0, 0, H * .5); sky.addColorStop(0, "#6fa9d6"); sky.addColorStop(1, "#dcebf5");
  s.fillStyle = sky; s.fillRect(-60, -60, W + 120, H * .5 + 60);
  s.fillStyle = "#7f9fb0"; s.beginPath(); s.moveTo(-60, H * .5);
  for (let x = -60; x <= W + 60; x += 20) s.lineTo(x, H * .47 - 22 * Math.sin(x / 130) - 12 * Math.sin(x / 47)); s.lineTo(W + 60, H * .5); s.fill();
  s.fillStyle = "#4f8f58"; s.fillRect(-60, H * .5, W + 120, H);
  for (let i = 14; i > 0; i--) {                                           // mown stripes coming closer
    const a = i - (t * 1.6) % 2, b = a - 1; if (i % 2 || b < .25) continue;
    s.fillStyle = "#5c9d63"; s.fillRect(-60, H * .5 + 230 / a, W + 120, 230 / b - 230 / a);
  }
  for (let i = 4; i >= 0; i--) { const z = i * 3 + 3.6 - (t * 1.6) % 3, n = i + Math.floor(t * 1.6 / 3); if (z > .8) gate(z, Math.sin(n * 1.7) * .9, n % 2 ? "#e2512b" : "#f6c62f"); }
  s.restore();
  s.font = "700 24px Atkinson, sans-serif"; s.fillStyle = "#fff"; s.strokeStyle = "#14274a"; s.lineWidth = 5; s.lineJoin = "round";
  const time = Math.floor(t) % 600, osd = [["3.9 V", 36, H - 34], [`${String(Math.floor(time / 60)).padStart(2, "0")}:${String(time % 60).padStart(2, "0")}`, 36, 50]];
  for (const [w, x, y] of osd) { s.strokeText(w, x, y); s.fillText(w, x, y); }

  const p = lost();                                                         // lost blocks keep what was there before, moved a little
  for (let y = 0; y < H; y += BH) for (let x = 0; x < W; x += BW) {
    if (Math.random() >= p) g.drawImage(scene, x, y, BW, BH, x, y, BW, BH);
    else if (Math.random() < .25) g.drawImage(view, Math.max(0, Math.min(W - BW, x + (Math.random() * 60 - 30))), y, BW, BH, x, y, BW, BH);
  }
}

function points() {
  const n = MODS[mod].side, R = dots.width / 2, unit = R * .62 / (n - 1), power = Math.sqrt(2 * (n * n - 1) / 3) * unit, sigma = power * 10 ** (-snr / 20) / Math.SQRT2;
  d.clearRect(0, 0, 2 * R, 2 * R); d.fillStyle = "#d9431e";
  for (let i = 0; i < 900; i++) {
    const a = 2 * Math.floor(Math.random() * n) - n + 1, b = 2 * Math.floor(Math.random() * n) - n + 1;
    d.globalAlpha = .55; d.beginPath(); d.arc(R + a * unit + normal() * sigma, R + b * unit + normal() * sigma, 2.6, 0, 7); d.fill();
  }
  d.globalAlpha = 1;
}

function say() {
  const m = MODS[mod], gap = snr - m.limit; out.textContent = `${snr} dB`;
  verdict.textContent = gap > 1.2 ? `${m.name} reads cleanly.` : gap > -1.2 ? `${m.name} is at its limit.` : mod > 2 ? `Too weak for ${m.name}. Try a simpler modulation.` : "Too weak, even for QPSK.";
}

const all = () => { draw(); points(); };
slider.addEventListener("input", () => { snr = +slider.value; say(); if (calm) all(); });
document.querySelectorAll("[name=mod]").forEach(r => { r.checked = +r.value === mod; r.addEventListener("change", () => { mod = +r.value; say(); if (calm) all(); }); });
slider.value = snr; say(); t = 1; g.drawImage(scene, 0, 0); all(); g.drawImage(scene, 0, 0);

let last = 0, seen = true;
new IntersectionObserver(e => seen = e[0].isIntersecting).observe(view);
function frame(now) { if (seen && now - last > 40) { t += Math.min(.1, (now - last) / 1000); last = now; all(); } requestAnimationFrame(frame); }
if (!calm) requestAnimationFrame(frame);

// The time line: six turns, beacons in every third
let svg = "";
for (let i = 0; i < 6; i++) {
  const x = 110 + i * 147;
  svg += `<path d="M${x} 28V150" stroke="#14274a" stroke-width="1.5" opacity=".35"/>`;
  if (i % 3 === 0) svg += `<rect x="${x + 6}" y="34" width="19" height="42" rx="3" fill="#d9431e"/>`;
  svg += `<rect x="${x + 34}" y="100" width="105" height="42" rx="3" fill="#2f7350"/>`;
}
document.getElementById("turns").innerHTML = `<text x="0" y="61">Adapter</text><text x="0" y="127">VTX</text>${svg}<text x="143" y="61">beacon</text><text x="110" y="18">one turn, 7.163 ms</text><text x="144" y="168">video burst</text>`;
