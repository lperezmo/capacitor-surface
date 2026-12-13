// Foil Touch Grid: a 3D model of the pad (three.js r128) with a simplified
// version of the firmware's signal model, for sizing a pad and seeing what
// the ESP32 reads. Strip names, pins and gesture rules follow the firmware:
// rows R0..R4 (R0 toward the knee, "up"), columns C0..C4 (C0 the left edge).
(function () {
"use strict";

// ---------- shared data ----------
const ROW_COLORS = ['#e5484d', '#f5a524', '#f2d21b', '#46a758', '#3e8ed0'];
const COL_COLORS = ['#8e4ec6', '#9ba1a6', '#f4f4f4', '#8d5a3b', '#e93d82'];
const ROW_PINS = [{g: 4, t: 'T0'}, {g: 13, t: 'T4'}, {g: 14, t: 'T6'}, {g: 27, t: 'T7'}, {g: 32, t: 'T9'}];
const COL_PINS = [{g: 33, t: 'T8'}, {g: 15, t: 'T3', boot: 1}, {g: 2, t: 'T2', boot: 1}, {g: 0, t: 'T1', boot: 1}, {g: 12, t: 'T5', boot: 1}];
// ESP32-DevKitC 38-pin headers, antenna end first
const HEAD_A = ['3V3', 'EN', 'VP', 'VN', '34', '35', '32', '33', '25', '26', '27', '14', '12', 'GND', '13', 'D2', 'D3', 'CMD', '5V'];
const HEAD_B = ['GND', '23', '22', 'TX', 'RX', '21', 'GND', '19', '18', '5', '17', '16', '4', '0', '2', '15', 'D1', 'D0', 'CLK'];

const P = {w: 12, h: 9, rowW: 10, colW: 16, explode: 0.30, banana: true, bags: true, foam: true};
let geo = null; // derived layout of the current build

function derive() {
  const w = P.w, h = P.h, pitchX = w / 5, pitchZ = h / 5;
  const rowW = Math.min(P.rowW / 10, pitchZ - 0.1), colW = Math.min(P.colW / 10, pitchX - 0.1);
  const rowZ = [0, 1, 2, 3, 4].map(i => -h / 2 + pitchZ * (i + 0.5));
  const colX = [0, 1, 2, 3, 4].map(j => -w / 2 + pitchX * (j + 0.5));
  return {w, h, pitchX, pitchZ, rowW, colW, rowZ, colX, rowCapped: P.rowW / 10 > pitchZ - 0.1, colCapped: P.colW / 10 > pitchX - 0.1};
}

// ---------- signal model ----------
function sunflower(n) { const pts = [], g = Math.PI * (3 - Math.sqrt(5)); for (let i = 0; i < n; i++) { const r = Math.sqrt((i + 0.5) / n), a = i * g; pts.push([r * Math.cos(a), r * Math.sin(a)]); } return pts; }
const SAMPLES = sunflower(220);
const TH = 0.03;
// A fingertip pulls charge most right under it and a little from around it
// (a soft, bell-shaped spot about 1.3 cm across). Rows sit right under the
// top film; columns are one film further down and mostly hidden where a row
// covers them.
function signals(d, fx, fz, hgt, rows, cols) {
  rows.fill(0); cols.fill(0);
  const sg = 0.5 + hgt * 0.6, R = 3 * sg, k = Math.exp(-hgt / 0.35);
  const halfW = d.w / 2, halfH = d.h / 2, rw = d.rowW / 2, cw = d.colW / 2;
  let wsum = 0;
  for (const s of SAMPLES) {
    const dx = R * s[0], dz = R * s[1], wt = Math.exp(-(dx * dx + dz * dz) / (2 * sg * sg)); wsum += wt;
    const px = fx + dx, pz = fz + dz;
    let under = -1;
    if (px >= -halfW - 1.2 && px <= halfW) { for (let i = 0; i < 5; i++) { if (Math.abs(pz - d.rowZ[i]) <= rw) { under = i; break; } } }
    if (under >= 0) rows[under] += wt;
    if (pz >= -halfH - 1.2 && pz <= halfH) { for (let j = 0; j < 5; j++) { if (Math.abs(px - d.colX[j]) <= cw) { cols[j] += under >= 0 ? 0.15 * wt : wt; break; } } }
  }
  for (let i = 0; i < 5; i++) { rows[i] *= k / wsum; cols[i] *= k * 0.7 / wsum; }
}
function estimate(d, rows, cols) {
  let sr = 0, sz = 0, sc = 0, sx = 0;
  for (let i = 0; i < 5; i++) { const v = Math.max(0, rows[i] - TH); sr += v; sz += v * d.rowZ[i]; }
  for (let j = 0; j < 5; j++) { const v = Math.max(0, cols[j] - TH); sc += v; sx += v * d.colX[j]; }
  return {x: sc > 0 ? sx / sc : null, z: sr > 0 ? sz / sr : null};
}
function gridCheck(d) {
  const rows = new Float32Array(5), cols = new Float32Array(5);
  const nx = 36, nz = 27; let dead = 0, n = 0, err = 0, colSum = 0;
  for (let a = 0; a < nx; a++) for (let b = 0; b < nz; b++) {
    const x = -d.w / 2 + 0.4 + (d.w - 0.8) * a / (nx - 1), z = -d.h / 2 + 0.4 + (d.h - 0.8) * b / (nz - 1);
    signals(d, x, z, 0, rows, cols); n++;
    let mc = 0; for (let i = 0; i < 5; i++) mc = Math.max(mc, cols[i]);
    colSum += mc / 0.7;
    const e = estimate(d, rows, cols);
    if (e.x === null || e.z === null) { dead++; continue; }
    err += Math.hypot(e.x - x, e.z - z);
  }
  const live = n - dead;
  return {dead: dead / n, err: live ? err / live * 10 : 0, col: colSum / n};
}

// ---------- DOM: bars, pin table ----------
const $ = id => document.getElementById(id);
function mkBars(el, pins, colors, prefix) {
  return pins.map((p, i) => {
    const row = document.createElement('div'); row.className = 'bar';
    row.innerHTML = `<span class="tag"><span class="dot" style="background:${colors[i]}"></span>${prefix}${i} · GPIO${p.g}</span><span class="track"><span class="fill" style="background:${colors[i]}"></span></span><span class="v">0</span>`;
    el.appendChild(row);
    return {fill: row.querySelector('.fill'), v: row.querySelector('.v')};
  });
}
const rowBars = mkBars($('rowBars'), ROW_PINS, ROW_COLORS, 'R');
const colBars = mkBars($('colBars'), COL_PINS, COL_COLORS, 'C');

let highlight = null; // e.g. 'r2' or 'c0'
(function pinTable() {
  const tb = $('pinBody');
  const add = (id, name, p, color) => {
    const tr = document.createElement('tr'); tr.dataset.id = id; tr.tabIndex = 0;
    tr.innerHTML = `<td><span class="tag" style="display:flex;gap:6px;align-items:center"><span class="dot" style="background:${color}"></span>${name}</span></td><td>GPIO${p.g}</td><td>${p.t}</td><td>${p.boot ? '<span class="boot">boot pin</span>' : ''}</td>`;
    const on = () => { highlight = id; [...tb.children].forEach(r => r.classList.toggle('on', r === tr)); };
    const off = () => { if (highlight === id) { highlight = null; tr.classList.remove('on'); } };
    const toggle = () => { if (highlight === id && tr.classList.contains('on')) off(); else on(); };
    tr.addEventListener('pointerenter', ev => { if (ev.pointerType === 'mouse') on(); });
    tr.addEventListener('pointerleave', ev => { if (ev.pointerType === 'mouse') off(); });
    tr.addEventListener('click', toggle);
    tr.addEventListener('keydown', ev => { if (ev.key === 'Enter' || ev.key === ' ') { ev.preventDefault(); toggle(); } });
    tb.appendChild(tr);
  };
  ROW_PINS.forEach((p, i) => add('r' + i, 'Row R' + i, p, ROW_COLORS[i]));
  COL_PINS.forEach((p, i) => add('c' + i, 'Column C' + i, p, COL_COLORS[i]));
})();

function updateControlsText() {
  const d = derive();
  $('oW').textContent = P.w.toFixed(1).replace('.0', '') + ' cm';
  $('oH').textContent = P.h.toFixed(1).replace('.0', '') + ' cm';
  $('oR').textContent = `${Math.round(d.rowW * 10)} mm, gap ${Math.round((d.pitchZ - d.rowW) * 10)} mm`;
  $('oC').textContent = `${Math.round(d.colW * 10)} mm, gap ${Math.round((d.pitchX - d.colW) * 10)} mm`;
  $('oE').textContent = Math.round(P.explode * 100) + '%';
  $('nR').textContent = d.rowCapped ? 'Capped: any wider and neighbours would touch.' : '';
  $('nC').textContent = d.colCapped ? 'Capped: any wider and neighbours would touch.' : '';
  const g = gridCheck(d);
  $('stDead').textContent = Math.round(g.dead * 100) + '%';
  $('stErr').textContent = g.err.toFixed(1) + ' mm';
  $('stCol').textContent = Math.round(g.col * 100) + '%';
  const v = $('verdict'); let msg, cls;
  if (g.dead > 0.04) { cls = 'bad'; msg = `Gaps too wide: ${Math.round(g.dead * 100)}% of the pad is a blind spot. Make the strips wider or the pad smaller.`; }
  else if (g.col < 0.2) { cls = 'meh'; msg = 'The rows are hiding the columns. Make the rows narrower so the columns can feel the finger through the gaps.'; }
  else if (g.err > 8) { cls = 'meh'; msg = 'Works, but the dot jumps from strip to strip. Fine for swipes; letters will come out blocky. A smaller pad helps.'; }
  else { cls = 'good'; msg = 'Good: swipes and letters should both read cleanly.'; }
  if (cls === 'good' && g.col < 0.3) { cls = 'meh'; msg = 'Works. Narrower rows would let the columns feel the finger a bit better.'; }
  v.className = cls; v.textContent = msg;
}

const log = [];
function pushLog(txt) {
  $('gestureText').textContent = txt;
  log.unshift(txt); if (log.length > 4) log.pop();
  const ul = $('gestureLog'); ul.textContent = '';
  log.forEach(t => { const li = document.createElement('li'); li.textContent = t; ul.appendChild(li); });
}

function wireSliders(onChange) {
  const bind = (id, key, scale) => { const el = $(id); el.addEventListener('input', () => { P[key] = parseFloat(el.value) * (scale || 1); schedule(); }); };
  bind('sW', 'w'); bind('sH', 'h'); bind('sR', 'rowW'); bind('sC', 'colW'); bind('sE', 'explode', 0.01);
  [['tBanana', 'banana'], ['tBags', 'bags'], ['tFoam', 'foam']].forEach(([id, k]) => $(id).addEventListener('change', e => { P[k] = e.target.checked; schedule(); }));
  let pending = false;
  function schedule() { if (pending) return; pending = true; requestAnimationFrame(() => { pending = false; if (onChange) onChange(); updateControlsText(); }); }
}

function noWebGL() {
  $('simErr').style.display = 'flex';
  ['gestureChip', 'hint'].forEach(id => { $(id).style.display = 'none'; });
  document.querySelector('.stage-btns').style.display = 'none';
  wireSliders(null); updateControlsText();
}

// ---------- three.js ----------
const stage = $('stage');
if (!window.THREE || !THREE.OrbitControls) { noWebGL(); return; }
let renderer;
try {
  renderer = new THREE.WebGLRenderer({antialias: true, alpha: true});
} catch (e) { noWebGL(); return; }
renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
renderer.shadowMap.enabled = true; renderer.shadowMap.type = THREE.PCFSoftShadowMap;
renderer.domElement.setAttribute('role', 'img');
renderer.domElement.setAttribute('aria-label', '3D model of the foil touch grid wired to an ESP32, with a banana for scale');
stage.insertBefore(renderer.domElement, stage.firstChild);
const scene = new THREE.Scene();
const camera = new THREE.PerspectiveCamera(38, 1, 0.1, 600);
const controls = new THREE.OrbitControls(camera, renderer.domElement);
controls.enableDamping = true; controls.dampingFactor = 0.09; controls.maxPolarAngle = Math.PI * 0.495; controls.minDistance = 4; controls.maxDistance = 140;

scene.add(new THREE.HemisphereLight(0xffffff, 0x3e5a50, 0.78));
const sun = new THREE.DirectionalLight(0xffffff, 0.8);
sun.position.set(14, 34, 18); sun.castShadow = true; sun.shadow.mapSize.set(2048, 2048);
Object.assign(sun.shadow.camera, {left: -34, right: 34, top: 34, bottom: -34, near: 1, far: 100}); sun.shadow.bias = -0.0004; sun.shadow.camera.updateProjectionMatrix();
scene.add(sun);
const fillLight = new THREE.DirectionalLight(0xbfd8ff, 0.25); fillLight.position.set(-20, 12, -10); scene.add(fillLight);

// cutting mat
const matMesh = new THREE.Mesh(new THREE.PlaneGeometry(80, 80), new THREE.MeshStandardMaterial({color: 0x2d5a4d, roughness: 0.95}));
matMesh.rotation.x = -Math.PI / 2; matMesh.position.y = -0.02; matMesh.receiveShadow = true; scene.add(matMesh);
const g1 = new THREE.GridHelper(80, 80, 0x4c7f70, 0x3f7062); g1.position.y = -0.012; scene.add(g1);
const g2 = new THREE.GridHelper(80, 16, 0x7fb3a3, 0x7fb3a3); g2.position.y = -0.008; scene.add(g2);

// textures
function noiseTex() {
  const c = document.createElement('canvas'); c.width = c.height = 256; const x = c.getContext('2d');
  const img = x.createImageData(256, 256);
  for (let i = 0; i < img.data.length; i += 4) { const v = 110 + Math.random() * 90; img.data[i] = img.data[i + 1] = img.data[i + 2] = v; img.data[i + 3] = 255; }
  x.putImageData(img, 0, 0);
  for (let k = 0; k < 70; k++) {
    x.strokeStyle = `rgba(${Math.random() < .5 ? 40 : 230},${Math.random() < .5 ? 40 : 230},${Math.random() < .5 ? 40 : 230},.35)`; x.lineWidth = 1 + Math.random() * 2; x.beginPath();
    let px = Math.random() * 256, py = Math.random() * 256; x.moveTo(px, py);
    for (let s = 0; s < 4; s++) { px += (Math.random() - .5) * 90; py += (Math.random() - .5) * 90; x.lineTo(px, py); }
    x.stroke();
  }
  const t = new THREE.CanvasTexture(c); t.wrapS = t.wrapT = THREE.RepeatWrapping; t.repeat.set(2, 2); return t;
}
const BUMP = noiseTex();
function dotTex() { const c = document.createElement('canvas'); c.width = c.height = 64; const x = c.getContext('2d'); x.fillStyle = '#fff'; x.beginPath(); x.arc(32, 32, 28, 0, Math.PI * 2); x.fill(); return new THREE.CanvasTexture(c); }
const DOT = dotTex();

function label(text, {size = 0.55, color = '#ffffff', bg = 'rgba(16,19,24,0.82)'} = {}) {
  const c = document.createElement('canvas'), x = c.getContext('2d'), fs = 46;
  x.font = `600 ${fs}px system-ui, -apple-system, Segoe UI, sans-serif`;
  const tw = Math.ceil(x.measureText(text).width);
  c.width = tw + 34; c.height = fs + 26;
  x.font = `600 ${fs}px system-ui, -apple-system, Segoe UI, sans-serif`;
  x.fillStyle = bg; const r = 16; x.beginPath(); x.moveTo(r, 0); x.arcTo(c.width, 0, c.width, c.height, r); x.arcTo(c.width, c.height, 0, c.height, r); x.arcTo(0, c.height, 0, 0, r); x.arcTo(0, 0, c.width, 0, r); x.fill();
  x.fillStyle = color; x.textBaseline = 'middle'; x.fillText(text, 17, c.height / 2 + 2);
  const tex = new THREE.CanvasTexture(c); tex.minFilter = THREE.LinearFilter;
  const m = new THREE.SpriteMaterial({map: tex, depthTest: false, transparent: true}); m.userData.ownMap = true;
  const s = new THREE.Sprite(m); s.scale.set(size * c.width / c.height, size, 1); s.renderOrder = 20; return s;
}
function box(w, h, d, mat) { const m = new THREE.Mesh(new THREE.BoxGeometry(w, h, d), mat); m.castShadow = true; m.receiveShadow = true; return m; }
function disposeTree(o) {
  o.traverse(c => {
    if (c.geometry) c.geometry.dispose();
    if (c.material) { (Array.isArray(c.material) ? c.material : [c.material]).forEach(m => { if (m.userData && m.userData.ownMap && m.map) m.map.dispose(); m.dispose(); }); }
  });
}

// ---------- banana (about 19 cm along the curve) ----------
const banana = (function () {
  const grp = new THREE.Group();
  const curve = new THREE.CatmullRomCurve3([
    new THREE.Vector3(-9.4, 2.6, 0.4), new THREE.Vector3(-6, 1.95, -1.6), new THREE.Vector3(-2, 1.9, -2.7),
    new THREE.Vector3(2, 1.9, -2.7), new THREE.Vector3(6, 1.95, -1.5), new THREE.Vector3(9, 2.7, 0.6)]);
  const tub = 90, rad = 20, frames = curve.computeFrenetFrames(tub, false);
  const pos = [], col = [], idx = []; const cA = new THREE.Color(), yellow = new THREE.Color(0xf3d23c), green = new THREE.Color(0xb7c43a), brown = new THREE.Color(0x5a3b1c);
  const spots = []; for (let i = 0; i < 26; i++) spots.push([0.15 + Math.random() * 0.75, Math.random() * Math.PI * 2, 0.015 + Math.random() * 0.02]);
  for (let i = 0; i <= tub; i++) {
    const t = i / tub, Pt = curve.getPointAt(t), N = frames.normals[i], B = frames.binormals[i];
    const r = 1.78 * Math.pow(Math.sin(Math.PI * Math.min(Math.max(t, 0.02), 0.98)), 0.5) + 0.12;
    for (let j = 0; j <= rad; j++) {
      const a = j / rad * Math.PI * 2, rr = r * (1 + 0.07 * Math.cos(5 * a));
      const cx = -rr * Math.cos(a), cy = rr * Math.sin(a);
      pos.push(Pt.x + cx * N.x + cy * B.x, Pt.y + cx * N.y + cy * B.y, Pt.z + cx * N.z + cy * B.z);
      cA.copy(yellow); if (t < 0.14) cA.lerp(green, (0.14 - t) / 0.14 * 0.8); if (t > 0.95) cA.lerp(brown, (t - 0.95) / 0.05);
      for (const s of spots) { const dt = t - s[0], da = Math.atan2(Math.sin(a - s[1]), Math.cos(a - s[1])) * 0.08; if (dt * dt + da * da < s[2] * s[2]) cA.lerp(brown, 0.6); }
      col.push(cA.r, cA.g, cA.b);
    }
  }
  for (let i = 0; i < tub; i++) for (let j = 0; j < rad; j++) { const a = (rad + 1) * i + j, b = (rad + 1) * (i + 1) + j; idx.push(a, b, a + 1, b, b + 1, a + 1); }
  const gm = new THREE.BufferGeometry(); gm.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3)); gm.setAttribute('color', new THREE.Float32BufferAttribute(col, 3)); gm.setIndex(idx); gm.computeVertexNormals();
  const body = new THREE.Mesh(gm, new THREE.MeshStandardMaterial({vertexColors: true, roughness: 0.62, side: THREE.DoubleSide})); body.castShadow = true; body.receiveShadow = true; grp.add(body);
  const end = curve.getPointAt(0), tan = curve.getTangentAt(0).negate();
  const stem = new THREE.Mesh(new THREE.CylinderGeometry(0.32, 0.42, 2.4, 8), new THREE.MeshStandardMaterial({color: 0x7b8a35, roughness: 0.8}));
  stem.position.copy(end).addScaledVector(tan, 1.1); stem.quaternion.setFromUnitVectors(new THREE.Vector3(0, 1, 0), tan); stem.castShadow = true; grp.add(stem);
  const tipP = curve.getPointAt(1); const tip = new THREE.Mesh(new THREE.SphereGeometry(0.28, 10, 8), new THREE.MeshStandardMaterial({color: 0x3a2614, roughness: 0.9})); tip.position.copy(tipP); grp.add(tip);
  const l = label('Banana, about 19 cm', {size: 0.62}); l.position.set(0, 5.2, -2.2); grp.add(l);
  grp.rotation.y = -Math.PI / 2; scene.add(grp); return grp;
})();

// ---------- ESP32 DevKitC ----------
const PITCH = 0.254, BW = 5.5, BD = 2.8, PCB_T = 0.16, HDR_H = 0.25, PIN_H = 0.6, HZ = 1.15;
const esp = (function () {
  const grp = new THREE.Group();
  const pcb = box(BW, PCB_T, BD, new THREE.MeshStandardMaterial({color: 0x1b1d22, roughness: 0.7})); pcb.position.y = PCB_T / 2; grp.add(pcb);
  const can = box(1.8, 0.3, 1.6, new THREE.MeshStandardMaterial({color: 0xc7cbd1, metalness: 0.7, roughness: 0.3})); can.position.set(-BW / 2 + 0.75 + 0.9, PCB_T + 0.15, 0); grp.add(can);
  const ant = box(0.65, 0.03, 1.6, new THREE.MeshStandardMaterial({color: 0x1f3a6b, roughness: 0.6})); ant.position.set(-BW / 2 + 0.35, PCB_T + 0.015, 0); grp.add(ant);
  const usb = box(0.7, 0.3, 0.8, new THREE.MeshStandardMaterial({color: 0xd0d4d9, metalness: 0.8, roughness: 0.25})); usb.position.set(BW / 2 - 0.2, PCB_T + 0.15, 0); grp.add(usb);
  [-0.75, 0.75].forEach(z => {
    const b = box(0.35, 0.18, 0.35, new THREE.MeshStandardMaterial({color: 0x2a2c30})); b.position.set(BW / 2 - 1.0, PCB_T + 0.09, z); grp.add(b);
    const k = box(0.16, 0.08, 0.16, new THREE.MeshStandardMaterial({color: 0x111111})); k.position.set(BW / 2 - 1.0, PCB_T + 0.22, z); grp.add(k);
  });
  const led = box(0.12, 0.06, 0.08, new THREE.MeshStandardMaterial({color: 0xff3b30, emissive: 0xff2a20, emissiveIntensity: 0.8})); led.position.set(BW / 2 - 1.6, PCB_T + 0.03, 0.3); grp.add(led);
  const hdrMat = new THREE.MeshStandardMaterial({color: 0x101114, roughness: 0.8}), pinMat = new THREE.MeshStandardMaterial({color: 0xd9b44a, metalness: 0.8, roughness: 0.3});
  const x0 = -(18 * PITCH) / 2;
  [HZ, -HZ].forEach(z => {
    const h = box(19 * PITCH, HDR_H, 0.25, hdrMat); h.position.set(0, PCB_T + HDR_H / 2, z); grp.add(h);
    for (let i = 0; i < 19; i++) { const p = box(0.06, PIN_H, 0.06, pinMat); p.position.set(x0 + i * PITCH, PCB_T + HDR_H + PIN_H / 2, z); grp.add(p); }
  });
  const l = label('ESP32 DevKitC, 38 pins', {size: 0.6}); l.position.set(0, 3.6, 0); grp.add(l);
  const cableCurve = new THREE.CatmullRomCurve3([new THREE.Vector3(BW / 2 + 0.15, PCB_T + 0.15, 0), new THREE.Vector3(BW / 2 + 2, 0.25, 0), new THREE.Vector3(BW / 2 + 6, 0.2, -2.5), new THREE.Vector3(BW / 2 + 11, 0.2, -2.0)]);
  const cable = new THREE.Mesh(new THREE.TubeGeometry(cableCurve, 60, 0.2, 10), new THREE.MeshStandardMaterial({color: 0x3a3d44, roughness: 0.6})); cable.castShadow = true; grp.add(cable);
  const plug = box(0.9, 0.4, 0.6, new THREE.MeshStandardMaterial({color: 0x2b2d33})); plug.position.set(BW / 2 + 0.9, PCB_T + 0.15, 0); grp.add(plug);
  const cl = label('to car USB', {size: 0.5}); cl.position.set(BW / 2 + 11, 1.3, -2.0); grp.add(cl);
  scene.add(grp);
  function pinLocal(gpio) {
    const ia = HEAD_A.indexOf(String(gpio)); if (ia >= 0) return new THREE.Vector3(x0 + ia * PITCH, PCB_T + HDR_H, HZ);
    const ib = HEAD_B.indexOf(String(gpio)); return new THREE.Vector3(x0 + ib * PITCH, PCB_T + HDR_H, -HZ);
  }
  return {grp, pinLocal};
})();

// ---------- finger ----------
const finger = (function () {
  const grp = new THREE.Group(), skin = new THREE.MeshStandardMaterial({color: 0xe2ad8b, roughness: 0.65});
  const dir = new THREE.Vector3(0, 1, 0.85).normalize();
  const tip = new THREE.Mesh(new THREE.SphereGeometry(0.8, 24, 16), skin); tip.position.set(0, 0.8, 0); tip.castShadow = true; grp.add(tip);
  const shaft = new THREE.Mesh(new THREE.CylinderGeometry(0.82, 0.9, 7, 24), skin); shaft.castShadow = true;
  shaft.position.copy(tip.position).addScaledVector(dir, 3.5); shaft.quaternion.setFromUnitVectors(new THREE.Vector3(0, 1, 0), dir); grp.add(shaft);
  const nail = new THREE.Mesh(new THREE.SphereGeometry(0.62, 18, 10, 0, Math.PI * 2, 0, Math.PI / 2.6), new THREE.MeshStandardMaterial({color: 0xf3cfc0, roughness: 0.3}));
  nail.position.copy(tip.position).addScaledVector(dir, 0.9).add(new THREE.Vector3(0, 0.15, -0.5)); nail.quaternion.setFromUnitVectors(new THREE.Vector3(0, 1, 0), new THREE.Vector3(0, 0.85, -1).normalize()); grp.add(nail);
  scene.add(grp); return grp;
})();
const contact = new THREE.Mesh(new THREE.CircleGeometry(1, 40), new THREE.MeshBasicMaterial({color: 0xff9a6b, transparent: true, opacity: 0.35, depthWrite: false}));
contact.rotation.x = -Math.PI / 2; contact.renderOrder = 5; scene.add(contact);
const estMark = new THREE.Mesh(new THREE.RingGeometry(0.22, 0.4, 32), new THREE.MeshBasicMaterial({color: 0x2fd3ff, depthTest: false, transparent: true}));
estMark.rotation.x = -Math.PI / 2; estMark.renderOrder = 15; scene.add(estMark);

function makeTrail(color, size, opacity) {
  const max = 500, arr = new Float32Array(max * 3), g = new THREE.BufferGeometry();
  g.setAttribute('position', new THREE.BufferAttribute(arr, 3)); g.setDrawRange(0, 0);
  const pts = new THREE.Points(g, new THREE.PointsMaterial({color, size, map: DOT, transparent: true, opacity, depthTest: false, alphaTest: 0.3}));
  pts.renderOrder = 14; pts.frustumCulled = false; scene.add(pts);
  let n = 0;
  return {
    reset() { n = 0; g.setDrawRange(0, 0); },
    push(x, y, z) { if (n >= max) { arr.copyWithin(0, 3); n = max - 1; } arr[n * 3] = x; arr[n * 3 + 1] = y; arr[n * 3 + 2] = z; n++; g.setDrawRange(0, n); g.attributes.position.needsUpdate = true; }
  };
}
const trailReal = makeTrail(0xffffff, 0.16, 0.55), trailEst = makeTrail(0x2fd3ff, 0.3, 0.95);

// ---------- build the pad ----------
let padGroup = null; const stripMats = {}; const wireMats = {}; let layerLabels = [];
function build() {
  if (padGroup) { scene.remove(padGroup); disposeTree(padGroup); }
  padGroup = new THREE.Group(); scene.add(padGroup);
  const d = derive(); geo = d;
  const w = d.w, h = d.h, e = P.explode, FILM = 0.012, FOIL = 0.012, CARD = 0.05;
  const foamT = P.foam ? 0.5 : 0;
  if (P.foam) { const f = box(w + 6.5, foamT, h + 6.5, new THREE.MeshStandardMaterial({color: 0x34373d, roughness: 1})); f.position.y = foamT / 2; padGroup.add(f); }
  const order = [['bag2b', FILM, 'Outer bag, bottom'], ['bag1b', FILM, 'Inner bag, bottom'], ['card', CARD, 'Card stiffener'], ['cols', FOIL, 'Columns: 5 foil strips'], ['bag1t', FILM, 'Inner bag wall'], ['rows', FOIL, 'Rows: 5 foil strips'], ['bag2t', FILM, 'Outer bag, top']];
  const Y = {}; let cur = foamT;
  order.forEach(([k, t]) => { cur += 0.02 + e * 1.6; Y[k] = cur; cur += t; });
  d.topY = Y.bag2t + FILM;
  const filmMat = () => new THREE.MeshStandardMaterial({color: 0xd8ecff, transparent: true, opacity: 0.2, roughness: 0.15, metalness: 0, depthWrite: false, side: THREE.DoubleSide});
  const bag = (k, W, H, zip) => {
    if (!P.bags) return;
    const b = new THREE.Mesh(new THREE.BoxGeometry(W, FILM, H), filmMat()); b.position.y = Y[k] + FILM / 2; b.renderOrder = 3; padGroup.add(b);
    if (zip) { const z = new THREE.Mesh(new THREE.BoxGeometry(W, 0.05, 0.35), new THREE.MeshStandardMaterial({color: 0x3b7fe0, transparent: true, opacity: 0.75, depthWrite: false})); z.position.set(0, Y[k] + FILM + 0.025, -H / 2 + 0.45); padGroup.add(z); }
  };
  bag('bag2b', w + 5.5, h + 5.5, false); bag('bag1b', w + 4, h + 4, false); bag('bag1t', w + 4, h + 4, true); bag('bag2t', w + 5.5, h + 5.5, true);
  const card = box(w + 3, CARD, h + 3, new THREE.MeshStandardMaterial({color: 0xc9a46e, roughness: 0.95})); card.position.y = Y.card + CARD / 2; padGroup.add(card);
  const foilMat = () => new THREE.MeshStandardMaterial({color: 0xd3d8de, metalness: 0.55, roughness: 0.32, bumpMap: BUMP, bumpScale: 0.015, emissive: 0x16c8ff, emissiveIntensity: 0});
  for (let j = 0; j < 5; j++) { const m = foilMat(); stripMats['c' + j] = m; const s = box(d.colW, FOIL, h + 1.2, m); s.position.set(d.colX[j], Y.cols + FOIL / 2, -0.6); padGroup.add(s); }
  for (let i = 0; i < 5; i++) { const m = foilMat(); stripMats['r' + i] = m; const s = box(w + 1.2, FOIL, d.rowW, m); s.position.set(-0.6, Y.rows + FOIL / 2, d.rowZ[i]); padGroup.add(s); }

  // strip labels
  for (let i = 0; i < 5; i++) { const l = label('R' + i, {size: 0.5, color: ROW_COLORS[i]}); l.position.set(w / 2 + 0.9, d.topY + 0.4, d.rowZ[i]); padGroup.add(l); }
  for (let j = 0; j < 5; j++) { const l = label('C' + j, {size: 0.5, color: COL_COLORS[j]}); l.position.set(d.colX[j], d.topY + 0.4, h / 2 + 0.9); padGroup.add(l); }
  const dim = label(`${+w.toFixed(1)} x ${+h.toFixed(1)} cm writing area`, {size: 0.5}); dim.position.set(0, d.topY + 0.4, h / 2 + 2.6); padGroup.add(dim);

  // layer labels for the exploded view
  layerLabels = order.map(([k, , txt]) => {
    if (!P.bags && k.startsWith('bag')) return null;
    const l = label(txt, {size: 0.48}); l.center.set(1, 0.5); l.position.set(-w / 2 - 3.4, Y[k], h / 2 - 0.5); padGroup.add(l); return l;
  }).filter(Boolean);
  if (P.foam) { const l = label('Foam or mouse pad', {size: 0.48}); l.center.set(1, 0.5); l.position.set(-w / 2 - 3.4, foamT / 2, h / 2 + 1.5); padGroup.add(l); layerLabels.push(l); }
  const lo = Math.min(1, Math.max(0, (e - 0.12) / 0.18)); layerLabels.forEach(l => { l.material.opacity = lo; l.visible = lo > 0.01; });

  // ESP32 placement
  esp.grp.position.set(-1.5, 0, -h / 2 - 7.2);
  banana.position.set(w / 2 + 5.2, 0, 0.5); banana.visible = P.banana;

  // jumper ends taped to the tabs, and the wires
  const housingMat = new THREE.MeshStandardMaterial({color: 0x15161a, roughness: 0.6});
  const pinMat = new THREE.MeshStandardMaterial({color: 0xd9b44a, metalness: 0.8, roughness: 0.3});
  const tapeMat = () => new THREE.MeshStandardMaterial({color: 0xe8d9b0, transparent: true, opacity: 0.55, roughness: 0.5, depthWrite: false});
  function wire(id, color, start, dirOut, pinG, lift) {
    const wm = new THREE.MeshStandardMaterial({color, roughness: 0.5, emissive: color, emissiveIntensity: 0}); wireMats[id] = wm;
    const pl = esp.pinLocal(pinG).add(esp.grp.position);
    const hous = box(0.25, 1.2, 0.25, housingMat); hous.position.set(pl.x, pl.y + 0.6, pl.z); padGroup.add(hous);
    const top = new THREE.Vector3(pl.x, pl.y + 1.2, pl.z);
    const p1 = start.clone().addScaledVector(dirOut, 1.3).add(new THREE.Vector3(0, 0.5 + lift * 0.25, 0));
    const mid = new THREE.Vector3((p1.x + top.x) / 2 + dirOut.x * 1.5, 2.0 + lift * 0.35, (p1.z + top.z) / 2 + dirOut.z * 0.8);
    const above = top.clone().add(new THREE.Vector3(0, 1.6 + lift * 0.2, pl.z > esp.grp.position.z ? 0.9 : -0.9));
    const curve = new THREE.CatmullRomCurve3([start, p1, mid, above, top]);
    const t = new THREE.Mesh(new THREE.TubeGeometry(curve, 90, 0.07, 8), wm); t.castShadow = true; padGroup.add(t);
    const gl = label('GPIO' + pinG, {size: 0.34, color}); gl.position.set(pl.x, pl.y + 1.65, pl.z + (pl.z > esp.grp.position.z ? 0.55 : -0.55)); padGroup.add(gl);
  }
  // rows: tab sticks out to the left (-x)
  for (let i = 0; i < 5; i++) {
    const y = Y.rows + FOIL, z = d.rowZ[i], tabX = -w / 2 - 1.2;
    const pin = box(0.6, 0.06, 0.06, pinMat); pin.position.set(tabX + 0.4, y + 0.03, z); padGroup.add(pin);
    const hous = box(1.3, 0.25, 0.25, housingMat); hous.position.set(tabX - 0.55, y + 0.125, z); padGroup.add(hous);
    const flap = box(0.75, FOIL, Math.min(d.rowW, 0.9), stripMats['r' + i]); flap.position.set(tabX + 0.38, y + 0.075, z); padGroup.add(flap);
    const tape = box(2.4, 0.012, Math.max(d.rowW + 0.5, 1.2), tapeMat()); tape.position.set(tabX - 0.1, y + 0.26, z); tape.renderOrder = 4; padGroup.add(tape);
    wire('r' + i, ROW_COLORS[i], new THREE.Vector3(tabX - 1.2, y + 0.125, z), new THREE.Vector3(-1, 0, 0), ROW_PINS[i].g, i);
  }
  // columns: tab sticks out toward the ESP32 (-z)
  for (let j = 0; j < 5; j++) {
    const y = Y.cols + FOIL, x = d.colX[j], tabZ = -h / 2 - 1.2;
    const pin = box(0.06, 0.06, 0.6, pinMat); pin.position.set(x, y + 0.03, tabZ + 0.4); padGroup.add(pin);
    const hous = box(0.25, 0.25, 1.3, housingMat); hous.position.set(x, y + 0.125, tabZ - 0.55); padGroup.add(hous);
    const flap = box(Math.min(d.colW, 0.9), FOIL, 0.75, stripMats['c' + j]); flap.position.set(x, y + 0.075, tabZ + 0.38); padGroup.add(flap);
    const tape = box(Math.max(d.colW + 0.5, 1.2), 0.012, 2.4, tapeMat()); tape.position.set(x, y + 0.26, tabZ - 0.1); tape.renderOrder = 4; padGroup.add(tape);
    wire('c' + j, COL_COLORS[j], new THREE.Vector3(x, y + 0.125, tabZ - 1.2), new THREE.Vector3(0, 0, -1), COL_PINS[j].g, j);
  }
  padGroup.traverse(o => { if (o.isMesh && o.material && !o.material.transparent) { o.castShadow = true; o.receiveShadow = true; } });
  trailReal.reset(); trailEst.reset();
  contact.position.y = d.topY + 0.006; estMark.position.y = d.topY + 0.03;
  requestRender();
}

// ---------- views ----------
let tween = null;
function views() {
  const d = geo || derive(), s = Math.max(d.w / 12, d.h / 9, 1), portrait = camera.aspect < 0.85 ? 1.55 : 1;
  const tgt = new THREE.Vector3(1.2, 0, -d.h * 0.28);
  return {
    home: {pos: tgt.clone().add(new THREE.Vector3(13, 22, 24).multiplyScalar(s * (camera.aspect < 0.85 ? 1.35 : camera.aspect < 1.7 ? 1.3 : 1.12))), tgt},
    top: {pos: new THREE.Vector3(tgt.x, 44 * s * portrait, tgt.z + 0.01), tgt},
    tab: {pos: new THREE.Vector3(-d.w / 2 - 0.5, 6.5, d.rowZ[2] + 6.5), tgt: new THREE.Vector3(-d.w / 2 - 1.6, 0.5, d.rowZ[2])}
  };
}
function flyTo(v, ms = 750) { tween = {p0: camera.position.clone(), t0: controls.target.clone(), p1: v.pos.clone(), t1: v.tgt.clone(), s: performance.now(), d: ms}; requestRender(); }

// ---------- finger state and input ----------
const F = {x: 0, z: 0, h: 4, targetH: 4};
// When the finger went down and came up, from input events (or the demo's
// clock), so a stroke's duration does not depend on the frame rate.
const T = {down: 0, up: 0};
let dragging = false, demo = null;
const ray = new THREE.Raycaster(), ndc = new THREE.Vector2(), plane = new THREE.Plane(new THREE.Vector3(0, 1, 0), 0), hit = new THREE.Vector3();
function padHit(ev) {
  const r = renderer.domElement.getBoundingClientRect();
  ndc.set(((ev.clientX - r.left) / r.width) * 2 - 1, -((ev.clientY - r.top) / r.height) * 2 + 1);
  ray.setFromCamera(ndc, camera); plane.constant = -geo.topY;
  if (!ray.ray.intersectPlane(plane, hit)) return null;
  const m = 0.4; if (Math.abs(hit.x) > geo.w / 2 + m || Math.abs(hit.z) > geo.h / 2 + m) return null;
  return {x: Math.max(-geo.w / 2, Math.min(geo.w / 2, hit.x)), z: Math.max(-geo.h / 2, Math.min(geo.h / 2, hit.z))};
}
const hint = $('hint');
stage.addEventListener('pointerdown', ev => {
  if (ev.target !== renderer.domElement) return;
  const p = padHit(ev); if (!p) return;
  demo = null; hint.style.opacity = '0';
  dragging = true; controls.enabled = false; F.x = p.x; F.z = p.z; F.h = 0; F.targetH = 0; T.down = performance.now(); T.up = 0;
  try { renderer.domElement.setPointerCapture(ev.pointerId); } catch (_) {}
  requestRender();
}, {capture: true});
window.addEventListener('pointermove', ev => {
  if (dragging) { const p = padHit(ev); if (p) { F.x = p.x; F.z = p.z; } return; }
  if (demo || ev.pointerType !== 'mouse' || ev.target !== renderer.domElement) return;
  const p = padHit(ev); if (p) { F.x = p.x; F.z = p.z; F.targetH = 1.3; } else F.targetH = 4;
  requestRender();
});
function endDrag() { if (!dragging) return; T.up = performance.now(); dragging = false; controls.enabled = true; F.targetH = 1.3; requestRender(); }
window.addEventListener('pointerup', endDrag); window.addEventListener('pointercancel', endDrag);
renderer.domElement.addEventListener('pointerleave', () => { if (!dragging && !demo) { F.targetH = 4; requestRender(); } });

// The page must still scroll over the model. Mouse: the wheel scrolls the
// page; Ctrl or Cmd plus the wheel (or a trackpad pinch) zooms. Touch: one
// finger on the pad writes, one finger elsewhere scrolls the page, two
// fingers turn and zoom the view.
const coarse = window.matchMedia && window.matchMedia('(pointer: coarse)').matches;
hint.textContent = coarse
  ? 'One finger on the pad to write. Two fingers to turn and zoom.'
  : 'Drag on the pad to write. Drag outside it to turn the view; Ctrl or Cmd and scroll to zoom.';
renderer.domElement.style.touchAction = 'pan-y';
controls.touches = {ONE: THREE.TOUCH.ROTATE, TWO: THREE.TOUCH.DOLLY_ROTATE};
let zoomTipTimer = 0;
stage.addEventListener('wheel', ev => {
  const zoom = ev.ctrlKey || ev.metaKey;
  controls.enableZoom = zoom;
  if (!zoom && ev.target === renderer.domElement) {
    hint.textContent = 'Hold Ctrl or Cmd and scroll to zoom.'; hint.style.opacity = '1';
    clearTimeout(zoomTipTimer); zoomTipTimer = setTimeout(() => { hint.style.opacity = '0'; }, 1400);
  }
}, {capture: true, passive: true});
stage.addEventListener('touchstart', ev => {
  if (ev.target !== renderer.domElement) return;
  if (ev.touches.length >= 2) { endDrag(); controls.enabled = true; return; }
  if (dragging) { ev.preventDefault(); return; } // writing on the pad
  controls.enabled = false; // one finger off the pad: let the page scroll
}, {capture: true, passive: false});
stage.addEventListener('touchend', ev => { if (ev.touches.length === 0 && !dragging) controls.enabled = true; }, {capture: true});
stage.addEventListener('touchcancel', ev => { if (ev.touches.length === 0 && !dragging) controls.enabled = true; }, {capture: true});
controls.addEventListener('start', () => { hint.style.opacity = '0'; });
controls.addEventListener('change', requestRender);

// ---------- demo ----------
const DEMO = [
  {name: 'stroke', from: [-0.38, 0.14], to: [0.38, 0.08], dur: 520},
  {name: 'stroke', from: [0.36, -0.12], to: [-0.38, -0.16], dur: 520},
  {name: 'stroke', from: [0.04, 0.4], to: [0.0, -0.4], dur: 560},
  {name: 'tap', from: [0.16, 0.18], dur: 110},
  {name: 'circle', c: [0, 0], r: 0.3, dur: 1300},
];
function startDemo() {
  const steps = []; let cx = F.x, cz = F.z;
  const toCm = (u, v) => [u * geo.w, v * geo.h];
  DEMO.forEach(it => {
    const path = it.name === 'circle'
      ? p => { const a = -Math.PI / 2 + p * Math.PI * 2.05; return [it.c[0] * geo.w + Math.cos(a) * it.r * Math.min(geo.w, geo.h), it.c[1] * geo.h + Math.sin(a) * it.r * Math.min(geo.w, geo.h)]; }
      : it.name === 'tap' ? () => toCm(it.from[0], it.from[1])
      : p => { const a = toCm(it.from[0], it.from[1]), b = toCm(it.to[0], it.to[1]); return [a[0] + (b[0] - a[0]) * p, a[1] + (b[1] - a[1]) * p]; };
    const st = path(0), sx = cx, sz = cz;
    steps.push({d: 520, f: p => { const e = p * p * (3 - 2 * p); F.x = sx + (st[0] - sx) * e; F.z = sz + (st[1] - sz) * e; F.targetH = 1.3; }});
    steps.push({d: 240, f: () => { F.x = st[0]; F.z = st[1]; F.targetH = 0.25; }});
    // Touching for exactly the stroke's duration, whatever the frame rate.
    steps.push({d: it.dur, f: (p, t0) => { const q = path(p); F.x = q[0]; F.z = q[1]; F.targetH = 0; F.h = 0; if (T.down !== t0) { T.down = t0; T.up = 0; } }});
    steps.push({d: 520, f: (p, t0) => { F.targetH = 1.3; if (!T.up) T.up = t0; }});
    const en = path(1); cx = en[0]; cz = en[1];
  });
  steps.push({d: 400, f: () => { F.targetH = 4; }});
  demo = {steps, i: 0, s: performance.now()};
  requestRender();
}

// ---------- gestures (the firmware's rules, in pad units: 1.0 = full width or height) ----------
let stroke = null, wasTouching = false;
// Key cooldown (250 ms) and writing window (1.5 s after a scribble), as in
// the firmware: the gesture is still recognised, but no key goes out.
const KEY_COOLDOWN_MS = 250, WRITING_HOLD_MS = 1500;
let lastStrokeEnd = -1e9, lastKeyEnd = -1e9, writing = false;
function classify(s, now) {
  const r = recognise(s, T.up > T.down && T.down >= s.t0 - 1000 ? T.up - T.down : now - s.t0);
  lastStrokeEnd = now;
  if (r.key) {
    const held = writing ? 'held back: writing' : (now - lastKeyEnd < KEY_COOLDOWN_MS ? 'held back: cooldown' : null);
    lastKeyEnd = now;
    pushLog(held ? `${r.name}, no key (${held})` : `${r.name}: ${r.key}`);
    return;
  }
  if (r.scribble) writing = true;
  pushLog(r.text);
}
function recognise(s, dur) {
  const pts = s.pts;
  if (pts.length < 1 || dur < 30) return {text: 'Too short: nothing'};
  const a = pts[0], b = pts[pts.length - 1], dx = b[0] - a[0], dy = b[1] - a[1];
  let path = 0, far = 0;
  for (let i = 1; i < pts.length; i++) {
    path += Math.hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]);
    far = Math.max(far, Math.hypot(pts[i][0] - a[0], pts[i][1] - a[1]));
  }
  if (dur < 300 && far <= 0.15) return {name: 'Tap', key: 'play / pause'};
  const ax = Math.abs(dx), ay = Math.abs(dy), dom = Math.max(ax, ay), minor = Math.min(ax, ay);
  if (dom > 0.35 && dom > 2 * minor && dur < 900 && path < 1.6 * Math.hypot(dx, dy)) {
    if (ax >= ay) return dx > 0 ? {name: 'Swipe right', key: 'next track'} : {name: 'Swipe left', key: 'previous track'};
    return dy < 0 ? {name: 'Swipe up', key: 'volume up'} : {name: 'Swipe down', key: 'volume down'};
  }
  if (far <= 0.15) return {text: 'Hold: nothing'};
  if (path >= 0.2) return {text: 'Writing: stroke sent to the phone for handwriting', scribble: true};
  return {text: 'Too short: nothing'};
}

// ---------- loop ----------
const rows = new Float32Array(5), cols = new Float32Array(5);
let last = performance.now(), frameN = 0, visible = false, rafId = 0, idleFrames = 0, demoPending = false;
function resize() {
  const r = stage.getBoundingClientRect(); if (!r.width || !r.height) return;
  renderer.setSize(r.width, r.height, false); camera.aspect = r.width / Math.max(1, r.height); camera.updateProjectionMatrix(); requestRender();
}
new ResizeObserver(resize).observe(stage);

// Render only while the stage is on screen and something is moving.
function requestRender() { idleFrames = 0; if (visible && !rafId) { last = performance.now(); rafId = requestAnimationFrame(frame); } }

function frame(now) {
  rafId = 0;
  const dt = Math.min(0.05, (now - last) / 1000); last = now; frameN++;
  if (demo) {
    let st = demo.steps[demo.i]; let p = (now - demo.s) / st.d;
    while (p >= 1) { st.f(1, demo.s); demo.i++; demo.s += st.d; if (demo.i >= demo.steps.length) { demo = null; break; } st = demo.steps[demo.i]; p = (now - demo.s) / st.d; }
    if (demo) st.f(Math.max(0, p), demo.s);
  }
  F.h += (F.targetH - F.h) * Math.min(1, dt * 20); if (F.targetH === 0 && F.h < 0.01) F.h = 0;
  const d = geo, touching = F.targetH === 0 && F.h < 0.03;
  finger.position.set(F.x, d.topY + F.h, F.z);

  signals(d, F.x, F.z, F.h, rows, cols);
  for (let i = 0; i < 5; i++) { rows[i] = Math.max(0, rows[i] + (Math.random() - 0.5) * 0.012); cols[i] = Math.max(0, cols[i] + (Math.random() - 0.5) * 0.012); }
  const est = estimate(d, rows, cols);
  for (let i = 0; i < 5; i++) {
    const hr = highlight === 'r' + i, hc = highlight === 'c' + i;
    stripMats['r' + i].emissiveIntensity = Math.min(1.3, rows[i] * 2.4) + (hr ? 0.55 : 0);
    stripMats['c' + i].emissiveIntensity = Math.min(1.3, cols[i] * 2.4 / 0.7) + (hc ? 0.55 : 0);
    wireMats['r' + i].emissiveIntensity = hr ? 0.7 : 0; wireMats['c' + i].emissiveIntensity = hc ? 0.7 : 0;
  }
  if (frameN % 2 === 0) {
    for (let i = 0; i < 5; i++) {
      const rv = Math.min(1, rows[i] / 0.75), cv = Math.min(1, cols[i] / 0.5);
      rowBars[i].fill.style.width = (rv * 100).toFixed(0) + '%'; rowBars[i].v.textContent = Math.round(rv * 100);
      colBars[i].fill.style.width = (cv * 100).toFixed(0) + '%'; colBars[i].v.textContent = Math.round(cv * 100);
    }
    const onPad = F.h < 2;
    $('rFinger').textContent = onPad ? `${(F.x * 10).toFixed(0)}, ${(F.z * 10).toFixed(0)} mm ${touching ? '(touching)' : '(hovering)'}` : 'off the pad';
    if (est.x !== null && est.z !== null) { $('rEst').textContent = `${(est.x * 10).toFixed(0)}, ${(est.z * 10).toFixed(0)} mm`; $('rErr').textContent = `${(Math.hypot(est.x - F.x, est.z - F.z) * 10).toFixed(1)} mm`; }
    else { $('rEst').textContent = touching ? 'lost it (blind spot)' : 'none'; $('rErr').textContent = '-'; }
  }
  contact.visible = touching; if (touching) { contact.scale.set(0.75, 0.75, 1); contact.position.x = F.x; contact.position.z = F.z; }
  estMark.visible = est.x !== null && est.z !== null; if (estMark.visible) { estMark.position.x = est.x; estMark.position.z = est.z; }

  // Strokes in pad units: x 0..1 left to right, y 0..1 from row 0 (the knee, "up").
  if (touching && !wasTouching) {
    if (writing && now - lastStrokeEnd >= WRITING_HOLD_MS) writing = false;
    stroke = {pts: [], t0: now}; trailReal.reset(); trailEst.reset();
  }
  if (touching && stroke) {
    trailReal.push(F.x, d.topY + 0.02, F.z);
    if (est.x !== null && est.z !== null) { stroke.pts.push([(est.x + d.w / 2) / d.w, (est.z + d.h / 2) / d.h]); trailEst.push(est.x, d.topY + 0.04, est.z); }
  }
  if (!touching && wasTouching && stroke) { classify(stroke, now); stroke = null; }
  wasTouching = touching;

  if (tween) { const p = Math.min(1, (now - tween.s) / tween.d), e = 1 - Math.pow(1 - p, 3); camera.position.lerpVectors(tween.p0, tween.p1, e); controls.target.lerpVectors(tween.t0, tween.t1, e); if (p >= 1) tween = null; }
  controls.update();
  renderer.render(scene, camera);
  // The first frame compiles the shaders and can take a while: start the
  // demo after it, so the slow frame does not swallow the first swipe.
  if (demoPending) { demoPending = false; setTimeout(() => { if (!dragging && !demo && visible) startDemo(); }, 600); }

  // Keep going while anything moves; settle for a second after the last change.
  const busy = demo || dragging || tween || Math.abs(F.targetH - F.h) > 0.002 || touching;
  if (busy) idleFrames = 0; else idleFrames++;
  if (visible && idleFrames < 60) rafId = requestAnimationFrame(frame);
}

// ---------- wiring up ----------
wireSliders(build);
$('btnDemo').addEventListener('click', () => { hint.style.opacity = '0'; startDemo(); });
$('btnTop').addEventListener('click', () => flyTo(views().top));
$('btnTab').addEventListener('click', () => flyTo(views().tab));
$('btnReset').addEventListener('click', () => flyTo(views().home));
$('pinBody').addEventListener('click', requestRender);
$('pinBody').addEventListener('pointerover', requestRender);
$('pinBody').addEventListener('keydown', requestRender);
$('pinBody').addEventListener('pointerleave', requestRender);

build(); updateControlsText(); resize();
const v0 = views().home; camera.position.copy(v0.pos); controls.target.copy(v0.tgt); controls.update();
F.x = 0; F.z = 0;

// Play the demo once, the first time the model scrolls into view, unless the
// visitor asked for less motion.
const reduceMotion = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
let demoShown = false;
new IntersectionObserver(entries => {
  visible = entries[0].isIntersecting;
  if (!visible) {
    // Frames stop off screen: drop a stroke or demo in progress rather than
    // judge it later with a stale clock.
    demo = null; stroke = null; wasTouching = false; endDrag();
    F.h = F.targetH = 4; trailReal.reset(); trailEst.reset();
    return;
  }
  resize(); requestRender();
  if (!demoShown && !reduceMotion) { demoShown = true; demoPending = true; }
}, {threshold: 0.25}).observe(stage);
})();
