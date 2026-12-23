// The mod's glove on a handle, valve or button: a port of src/vr_hands.cpp (BuildSummaryCurlPalette, EditPalette,
// WrapGloveOnRung, PlaceGloveOnProp) and of VR::LadderRungGrip's lever / wheel part (src/vr.cpp), left glove only.
// The right hand is the mirror image: its inputs are mirrored across y, the result mirrored back.
// Matrices: 3x4 rows as flat [12]. Vectors: [x, y, z]. Units: game units.
const D2R = Math.PI / 180;
export const UNITS_PER_CM = 0.3937;

export function mul(a, b) {
  const r = new Array(12);
  for (let i = 0; i < 3; i++) {
    for (let j = 0; j < 4; j++) r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j];
    r[i * 4 + 3] += a[i * 4 + 3];
  }
  return r;
}
export function inv(m) {
  const [a, b, c, , d, e, f, , g, h, i] = m;
  const A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g, s = 1 / (a * A + b * B + c * C);
  const r = [A * s, -(b * i - c * h) * s, (b * f - c * e) * s, 0, B * s, (a * i - c * g) * s, -(a * f - c * d) * s, 0,
    C * s, -(a * h - b * g) * s, (a * e - b * d) * s, 0];
  for (let k = 0; k < 3; k++) r[k * 4 + 3] = -(r[k * 4] * m[3] + r[k * 4 + 1] * m[7] + r[k * 4 + 2] * m[11]);
  return r;
}
export const add = (a, b, k = 1) => [a[0] + b[0] * k, a[1] + b[1] * k, a[2] + b[2] * k];
export const sub = (a, b) => add(a, b, -1);
export const scale = (a, k) => [a[0] * k, a[1] * k, a[2] * k];
export const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
export const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
export const len = (a) => Math.hypot(a[0], a[1], a[2]);
export const norm = (a) => { const l = len(a); return l > 1e-9 ? scale(a, 1 / l) : [0, 0, 0]; };
export const square = (v, axis) => norm(add(v, axis, -dot(v, axis)));   // v made square to a unit axis
export const turn = (m, v) => [0, 4, 8].map((r) => m[r] * v[0] + m[r + 1] * v[1] + m[r + 2] * v[2]);
export const apply = (m, v) => { const t = turn(m, v); return [t[0] + m[3], t[1] + m[7], t[2] + m[11]]; };
export const origin = (m) => [m[3], m[7], m[11]];
export const mirror = (v) => [v[0], -v[1], v[2]];
// Rotation about a unit axis, radians.
export function about(a, t) {
  const c = Math.cos(t), s = Math.sin(t), k = 1 - c, [x, y, z] = a;
  return [c + x * x * k, x * y * k - z * s, x * z * k + y * s, 0, y * x * k + z * s, c + y * y * k, y * z * k - x * s, 0,
    z * x * k - y * s, z * y * k + x * s, c + z * z * k, 0];
}
const rows = (m16) => m16.slice(0, 12);

// ---------------------------------------------------------------- fingers
const MAX_CURL = [[0.75, 0.90, 0.65], [1.15, 1.25, 0.90], [1.15, 1.25, 0.90], [1.15, 1.25, 0.90], [1.15, 1.25, 0.90]];

// BuildSummaryCurlPalette. o: curls[5], thumbSwing (deg), straightIndex, straightFlat, v (flag values).
export function curlPalette(G, o) {
  const n = G.joints.length, bind = G.joints.map((j) => rows(j.bindLocal)), local = bind.map((m) => m.slice());
  for (let f = 0; f < 5; f++) {
    const sign = G.valve && f > 0 ? -1 : 1, curl = Math.min(1, Math.max(-0.5, o.curls[f]));
    for (let s = 0; s < 3; s++) {
      const j = G.fingers[f][s];
      if (f === 0 && s === 0 && o.thumbSwing) local[j] = mul(local[j], about([0, 1, 0], o.thumbSwing * D2R));
      local[j] = mul(local[j], about([0, 0, 1], sign * curl * MAX_CURL[f][s]));
    }
  }
  const straighten = (f, amount, rot3) => {
    const fj = G.fingers[f], sign = G.valve ? -1 : 1;
    for (let s = 0; s < 3; s++) {
      const j = fj[s], bone = norm(origin(bind[fj[s < 2 ? s + 1 : 2]])), want = norm(origin(bind[j])), L = bind[j];
      if (!len(bone) || !len(want)) continue;
      const a = [0, 1, 2].map((r) => L[r] * want[0] + L[4 + r] * want[1] + L[8 + r] * want[2]);
      const ax = cross(bone, a), sn = len(ax);
      local[j] = sn < 1e-6 ? L.slice() : mul(L, about(scale(ax, 1 / sn), Math.atan2(sn, dot(bone, a)) * amount));
      const bend = square([0, 0, 1], bone), side = cross(bone, bend), w = Math.min(1, amount) * D2R, r = rot3[s];
      if (r[0]) local[j] = mul(local[j], about(bend, sign * r[0] * w));
      if (r[1]) local[j] = mul(local[j], about(side, r[1] * w));
      if (r[2]) local[j] = mul(local[j], about(bone, r[2] * w));
    }
  };
  if (o.straightIndex > 0) straighten(1, o.straightIndex, o.v.ButtonFingerRot);
  if (o.straightFlat > 0) {
    const w = Math.min(1, o.straightFlat / Math.max(0.01, o.v.ButtonFlatStraight)), fan = [0, 1, 0, -1, -2];
    const k = 1 / Math.max(0.01, Math.min(1, o.straightFlat)), b = o.v.ButtonFlatBendDeg * w * k, sp = o.v.ButtonFlatSpreadDeg * w * k;
    for (let f = 1; f < 5; f++) straighten(f, o.straightFlat, [[b, sp * fan[f], 0], [b, 0, 0], [b, 0, 0]]);
  }
  const model = new Array(n);
  const get = (j) => model[j] || (model[j] = G.joints[j].parent >= 0 ? mul(get(G.joints[j].parent), local[j]) : local[j]);
  return G.joints.map((jt, j) => mul(get(j), rows(jt.invBind)));
}

// Rz * Ry * Rx, degrees (PoseEdit::RotationRows).
function rot(d) {
  return mul(about([0, 0, 1], d[2] * D2R), mul(about([0, 1, 0], d[1] * D2R), about([1, 0, 0], d[0] * D2R)));
}
// EditPalette + PoseEdit::ApplyChain. edits: [15] of [rx, ry, rz] or null.
export function editPalette(G, pal, edits) {
  const out = pal.slice();
  for (let f = 0; f < 5; f++) {
    let carry = null;
    for (let s = 0; s < 3; s++) {
      const j = G.fingers[f][s], e = edits[f * 3 + s], has = e && (e[0] || e[1] || e[2]);
      if (!has && !carry) continue;
      const src = rows(G.joints[j].source), old = mul(pal[j], src);
      let cur = carry ? mul(carry, old) : old;
      if (has) cur = mul(cur, rot(e));
      carry = mul(cur, inv(old));
      out[j] = mul(cur, inv(src));
    }
  }
  return out;
}

// ---------------------------------------------------------------- the hand on a bar
// Joint origin in the world (GloveJointWorld).
export const jointAt = (G, pal, world, j) => apply(world, apply(pal[j], origin(inv(rows(G.joints[j].invBind)))));

function knuckles(G, pal, world) {
  const F = G.fingers, p = [F[1][0], F[4][0], F[2][0], F[2][1], F[2][2]].map((j) => jointAt(G, pal, world, j));
  let c = scale(add(add(p[2], p[3]), p[4]), 1 / 3);
  const flat = c, u = sub(p[3], p[2]), v = sub(p[4], p[2]), n = cross(u, v), n2 = dot(n, n);
  if (n2 > 1e-4) c = add(p[2], add(scale(cross(n, u), dot(v, v)), scale(cross(v, n), dot(u, u))), 0.5 / n2);
  if (len(sub(c, p[3])) > 6) c = flat;
  return { p, c, a: norm(sub(p[0], p[1])) };   // a: knuckle line, pinky -> index
}
// WrapGloveOnRung, left glove, a fresh grab; axis already signed toward the index finger.
export function wrap(G, pal, world, o) {
  const { p, c, a } = knuckles(G, pal, world), ax = o.axis;
  const v = cross(a, ax), cs = dot(a, ax);
  let R = len(v) < 1e-7 ? about([1, 0, 0], 0) : about(norm(v), Math.atan2(len(v), cs));
  if (cs <= -0.999) {
    const q = norm(cross(a, sub(p[3], p[2])));
    R = about(q, Math.PI);
  }
  if (o.roll) R = mul(about(ax, -o.roll * D2R), R);
  const mid = sub(scale(add(p[0], p[1]), 0.5), c);
  if (o.tilt) {
    const hk = square(turn(R, mid), ax);
    if (len(hk)) R = mul(about(hk, -o.tilt * D2R), R);
  }
  const t = sub(origin(world), c);
  let to = o.point;
  if (o.shiftK || o.shiftW) {
    const ek = square(turn(R, mid), ax);
    let ew = square(turn(R, t), ax);
    if (len(ek)) {
      ew = square(ew, ek);
      if (!len(ew)) ew = cross(ax, ek);
      to = add(add(to, ek, o.shiftK || 0), ew, o.shiftW || 0);
    }
  }
  const W = mul(R, world), wt = add(turn(R, t), to);
  W[3] = wt[0]; W[7] = wt[1]; W[11] = wt[2];
  return { world: W, to };
}
// The hand's own axes (PoseEdit::HandFrame): fwd, side (toward the index finger), out of the palm.
export function handFrame(G, pal, world) {
  const at = (j) => jointAt(G, pal, world, j), F = G.fingers;
  const fwd = norm(sub(at(F[2][0]), at(0))), side = square(sub(at(F[1][0]), at(F[4][0])), fwd);
  return [fwd, side, cross(fwd, side)];
}
// PlaceGloveOnProp: "<prop> hold hand move / turn".
export function place(G, pal, world, to, hold) {
  if (![...hold.move, ...hold.turn].some((x) => x)) return world;
  const H = handFrame(G, pal, world);
  const R = mul(about(H[2], hold.turn[2] * D2R), mul(about(H[0], hold.turn[1] * D2R), about(H[1], hold.turn[0] * D2R)));
  let at = to;
  for (let k = 0; k < 3; k++) at = add(at, H[k], hold.move[k] * UNITS_PER_CM);
  const W = mul(R, world), t = add(turn(R, sub(origin(world), to)), at);
  W[3] = t[0]; W[7] = t[1]; W[11] = t[2];
  return W;
}

// ---------------------------------------------------------------- where the fist goes (VR::LadderRungGrip)
export function rungGrip(h, v, right, rimDeg) {
  const u = UNITS_PER_CM;
  if (h.kind === "wheel") {
    const curls = [v.ValveTuneThumbCurl, ...Array(4).fill(v.ValveTuneCurl)];
    const o = { curls, thumbSwing: v.ValveTuneThumbSwingDeg, roll: v.ValveTuneRollDeg, tilt: v.ValveTuneTiltDeg,
      shiftK: v.ValveTuneKnucklesCm * u, shiftW: v.ValveTuneWristCm * u };
    if (h.knob) return { ...o, point: add(add(h.hub, h.axis, h.half), h.axis, v.ValveTuneTowardCm * u), axis: h.ridge };
    const radial = turn(about(h.axis, rimDeg * D2R), square([1, 0, 0], h.axis));
    return { ...o, point: add(add(h.hub, radial, h.rim + v.ValveTuneRimOutCm * u), h.axis, v.ValveTuneTowardCm * u),
      axis: cross(h.axis, radial) };
  }
  const g = h.tune;
  // The tram lever's bar runs toward the thumb, palm down (VR::HeldDoorForDraw): the other way in the left hand.
  if (h.perHand && !right) h = { ...h, bar: scale(h.bar, -1), line: scale(h.line, -1) };
  let across = norm(cross(h.bar, h.out));
  if ((h.door && h.side === 1) || (h.oneWay && right)) across = scale(across, -1);
  const point = add(add(add(h.grip, h.bar, g.along * u), h.out, g.barOut * u), across, g.barAcross * u);
  let axis = norm(h.stick ? h.line : h.bar);
  if (g.barTilt || g.barTurn) {
    const tu = g.barTurn * D2R, ti = g.barTilt * D2R;
    const a = add(scale(axis, Math.cos(tu)), across, Math.sin(tu));
    axis = norm(add(scale(a, Math.cos(ti)), h.stick ? h.bar : h.out, Math.sin(ti)));
  }
  const curl = g.curl >= 0 ? g.curl : v.LadderGripCurl;
  return { point, axis, curls: [g.thumb >= 0 ? g.thumb : curl, curl, curl, curl, curl], thumbSwing: g.thumbSwing,
    roll: g.roll, tilt: g.tilt, shiftK: g.out * u, shiftW: g.toward * u };
}

// ---------------------------------------------------------------- one hand on one prop
// view: { right, turn (deg), flip, rim (deg), lean (deg) }: how the player's hand comes to it. In game that is the
// controller at the grab; here it is a preview only. Returns { pal, world, mirrored } (left glove, mirrored for right).
export function pose(G, h, v, view, edits, hold) {
  const M = view.right ? mirror : (x) => x, s0 = G.world4scale, base = [s0, 0, 0, 0, 0, s0, 0, 0, 0, 0, s0, 0];
  const down = [0, 0, -1];
  if (h.kind !== "press") {
    const g = rungGrip(h, v, view.right, view.rim || 0), raw = curlPalette(G, { ...g, v }), pal = editPalette(G, raw, edits);
    const player = M(h.player);
    let axis = M(g.axis);
    // Forward: at the prop from the player's side; the thumb up on an upright bar, inward on a level one.
    let D = square(scale(player, -1), axis);
    if (!len(D)) D = square(Math.abs(axis[2]) < 0.9 ? down : [1, 0, 0], axis);
    if (!h.oneWay) {
      const thumb = Math.abs(axis[2]) > 0.7 ? [0, 0, 1] : Math.abs(player[2]) > 0.7 ? cross(down, [0, 1, 0]) : cross(down, D);
      let sign = dot(axis, thumb) >= 0 ? 1 : -1;
      if (view.flip) sign = -sign;
      axis = scale(axis, sign);
      if (h.knob && Math.abs(dot(D, axis)) > 0.9) D = square(down, axis);
    }
    D = turn(about(axis, (view.right ? -1 : 1) * (view.turn || 0) * D2R), D);
    // The controller's turn that puts the unedited hand there: knuckle line on the axis, wrist -> knuckles along D.
    const K = knuckles(G, raw, base), k = square(sub(scale(add(K.p[0], K.p[1]), 0.5), K.c), K.a), n = cross(K.a, k);
    const f = square(handFrame(G, raw, base)[0], K.a), ph = Math.atan2(dot(f, n), dot(f, k));
    const kd = add(scale(D, Math.cos(ph)), cross(axis, D), -Math.sin(ph)), nd = cross(axis, kd);
    const R = basis([axis, kd, nd], [K.a, k, n]);
    const pre = mul(R, base);
    const w = wrap(G, pal, pre, { ...g, point: M(g.point), axis });
    return { pal, world: place(G, pal, w.world, w.to, hold), to: w.to, mirrored: !!view.right, input: { ...g, point: M(g.point), axis, pre } };
  }
  // A free hand at a button: the game only shapes the fingers; where the hand is, is the player's own.
  const flat = h.slot === "flat";
  const o = flat ? { curls: [v.ButtonFlatThumbCurl, 0, 0, 0, 0], thumbSwing: v.ButtonFlatThumbSwingDeg, straightFlat: v.ButtonFlatStraight }
    : { curls: [v.ButtonThumbCurl, 0, 1, 1, 1], thumbSwing: 0, straightIndex: v.ButtonFingerStraight };
  const raw = curlPalette(G, { ...o, v }), pal = editPalette(G, raw, edits), nrm = M(h.normal), top = nrm[2] > 0.6;
  const away = square(top ? M(h.away || [-1, 0, 0]) : [0, 0, 1], nrm);
  const lean = (view.lean || 0) * D2R;
  let from, to;
  if (flat) {
    const H = handFrame(G, raw, base), side = cross(nrm, away);
    to = [away, cross(scale(nrm, -1), away), scale(nrm, -1)].map((x) => turn(about(side, lean), x));
    from = H;
  } else {
    const F = G.fingers[1], at = (j) => jointAt(G, raw, base, j), d = norm(sub(at(F[2]), at(F[0])));
    const palm = square(handFrame(G, raw, base)[2], d), D = norm(add(scale(nrm, -Math.cos(lean)), top ? away : down, Math.sin(lean)));
    const pd = square(top ? add(down, away, -1) : down, D);
    from = [d, palm, cross(d, palm)];
    to = [D, pd, cross(D, pd)];
  }
  const tw = about(nrm, (view.right ? -1 : 1) * (view.turn || 0) * D2R);
  to = to.map((x) => turn(tw, x));
  const W = mul(basis(to, from), base), pt = M(h.point);
  // Touching it: the fingertip on the spot, or the palm over it with the hand's lowest point on the surface.
  let anchor;
  if (flat) {
    const mid = add(scale(jointAt(G, pal, W, 0), 0.35), jointAt(G, pal, W, G.fingers[2][0]), 0.65);
    let low = 1e9;
    eachVertex(G, pal, W, (p) => { low = Math.min(low, dot(p, nrm)); });
    anchor = add(mid, nrm, low - dot(mid, nrm));
  } else {
    const F = G.fingers[1], tipDir = norm(sub(jointAt(G, pal, W, F[2]), jointAt(G, pal, W, F[1])));
    let best = -1e9;
    eachVertex(G, pal, W, (p, j) => { if (j === F[2] && dot(p, tipDir) > best) { best = dot(p, tipDir); anchor = p; } });
  }
  W[3] += pt[0] - anchor[0]; W[7] += pt[1] - anchor[1]; W[11] += pt[2] - anchor[2];
  return { pal, world: W, to: pt, mirrored: !!view.right, input: o };
}
// Rotation taking the orthonormal triple `from` onto `to`.
function basis(to, from) {
  const r = new Array(12).fill(0);
  for (let i = 0; i < 3; i++) for (let j = 0; j < 3; j++) for (let k = 0; k < 3; k++) r[i * 4 + j] += to[k][i] * from[k][j];
  return r;
}
// Skinned vertices in the world: fn(point, strongest joint, index).
export function eachVertex(G, pal, world, fn) {
  const skin = pal.map((m) => mul(world, m));
  for (let i = 0, n = G.pos.length / 3; i < n; i++) {
    const p = [G.pos[i * 3], G.pos[i * 3 + 1], G.pos[i * 3 + 2]];
    let o = [0, 0, 0], ws = 0, best = 0, bj = 0;
    for (let k = 0; k < 4; k++) {
      const w = G.weights[i * 4 + k], j = G.bones[i * 4 + k];
      if (w <= 0) continue;
      o = add(o, apply(skin[j], p), w);
      ws += w;
      if (w > best) { best = w; bj = j; }
    }
    fn(ws > 0 ? scale(o, 1 / ws) : o, bj, i);
  }
}
// A joint's raw bone frame in the scene, for the joint points and axes.
export function boneFrame(G, r, j) {
  const m = mul(r.world, mul(r.pal[j], rows(G.joints[j].source)));
  if (!r.mirrored) return m;
  return m.map((x, i) => ((Math.floor(i / 4) === 1) !== (i % 4 === 1) ? -x : x));   // mirrored in space and in the bone's y
}
