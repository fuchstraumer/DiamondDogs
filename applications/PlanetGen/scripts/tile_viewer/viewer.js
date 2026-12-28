// A small globe that zooms down to the finest erosion tiles. One square height field per level, nested; each level leaves holes for all finer ones.
// Points are computed relative to the centre of their chunk and to the eye, in doubles here and in floats on the GPU, so 20 m cells stay steady on a 6371 km sphere.

const canvas = document.getElementById("view");
const gl = canvas.getContext("webgl2", { antialias: true, powerPreference: "high-performance" });
const status = document.getElementById("status");

if (!gl || !gl.getExtension("OES_texture_float_linear")) {
  status.textContent = "This viewer needs WebGL 2 with linear filtering of float textures.";
  throw new Error("WebGL 2 is missing");
}

const aniso = gl.getExtension("EXT_texture_filter_anisotropic");
const GRID = 64, FOV = 42 * Math.PI / 180, DEG = Math.PI / 180;
const FAR = 4.0e7;

// ---- vectors in double precision ----
const add = (a, b) => [a[0] + b[0], a[1] + b[1], a[2] + b[2]];
const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
const mul = (a, s) => [a[0] * s, a[1] * s, a[2] * s];
const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const unit = (a) => mul(a, 1 / Math.hypot(...a));
const fromLatLon = (lat, lon) => [Math.cos(lat) * Math.cos(lon), Math.cos(lat) * Math.sin(lon), Math.sin(lat)];
const eastOf = (p) => { const l = Math.hypot(p[0], p[1]); return l > 1e-9 ? [-p[1] / l, p[0] / l, 0] : [0, 1, 0]; };

const LOG_DEPTH = `gl_FragDepth = log2(max(vW, 1.0)) * ${(1 / Math.log2(FAR)).toFixed(9)};`;
const LIGHT = `
uniform vec3 sun, haze; uniform float hazeAt;
vec3 lit(vec3 color, vec3 normal, vec3 up, vec3 toEye, float water) {
  float d = max(dot(normal, sun), 0.0);
  float sky = 0.5 + 0.5 * dot(normal, up);
  vec3 c = color * (0.26 * sky + 1.02 * d);
  c += water * 0.35 * pow(max(dot(reflect(-sun, normal), toEye), 0.0), 40.0) * vec3(1.0, 0.95, 0.85);
  return c;
}
vec3 far(vec3 c, float dist) { return mix(haze, c, exp(-dist / hazeAt)); }`;

const levelVs = `#version 300 es
precision highp float; precision highp int; precision highp sampler2D;
layout(location=0) in vec3 grid;
uniform sampler2D heights; uniform ivec2 size, first; uniform int stride; uniform vec2 centerCell, g0; uniform float dx, radius, stretch, skirt;
uniform vec3 C, E, N, fromEye; uniform mat4 view;
out vec2 vCell; out vec3 vUp, vRel; out float vW;
void main() {
  ivec2 cell = min(first + ivec2(grid.xy) * stride, size - 1);
  float h = texelFetch(heights, cell, 0).r * stretch - grid.z * skirt;
  vec2 d = (vec2(cell) - centerCell) * (dx / radius); d.y = -d.y;
  float inv0 = inversesqrt(1.0 + dot(g0, g0)), len0 = 1.0 / inv0;
  vec2 g = g0 + d; float len = sqrt(1.0 + dot(g, g));
  float dInv = -(dot(d, 2.0 * g0 + d)) / (len * len0 * (len + len0));
  vec3 start = C + g0.x * E + g0.y * N;
  vec3 dn = (d.x * E + d.y * N) / len + start * dInv;
  vUp = start * inv0 + dn;
  vRel = fromEye + radius * dn + h * vUp;
  vCell = vec2(cell);
  gl_Position = view * vec4(vRel, 1.0);
  vW = gl_Position.w + 1.0;
}`;

const levelFs = `#version 300 es
precision highp float; precision highp int; precision highp sampler2D;
in vec2 vCell; in vec3 vUp, vRel; in float vW; out vec4 color;
uniform sampler2D heights, picture, water; uniform ivec2 size; uniform int holeCount; uniform vec4 holes[8]; uniform float dx, stretch, tiles, showGrid; uniform vec3 E, N, tint;
${LIGHT}
void main() {
  for (int i = 0; i < holeCount; ++i) {
    if (vCell.x > holes[i].x && vCell.y > holes[i].y && vCell.x < holes[i].z && vCell.y < holes[i].w) discard;
  }
  vec2 texel = 1.0 / vec2(size), uv = (vCell + 0.5) * texel;
  vec2 wide = max(abs(dFdx(vCell)), abs(dFdy(vCell)));
  float s = max(1.0, max(wide.x, wide.y));
  float hx = textureLod(heights, uv + vec2(s, 0) * texel, 0.0).r - textureLod(heights, uv - vec2(s, 0) * texel, 0.0).r;
  float hy = textureLod(heights, uv + vec2(0, s) * texel, 0.0).r - textureLod(heights, uv - vec2(0, s) * texel, 0.0).r;
  vec3 up = normalize(vUp), e = normalize(E - up * dot(E, up)), n = normalize(N - up * dot(N, up));
  vec3 normal = normalize(up - (hx * e - hy * n) * stretch / (2.0 * s * dx));
  float wet = texture(water, uv).r; normal = normalize(mix(normal, up, step(0.5, wet)));
  vec3 c = texture(picture, uv).rgb * tint;
  c = lit(c, normal, up, normalize(-vRel), wet);
  if (tiles > 0.0 && showGrid > 0.0) {
    vec2 f = abs(fract(vCell / tiles + 0.5) - 0.5) * tiles / max(wide, vec2(1e-6));
    c = mix(vec3(1.0, 0.82, 0.4), c, smoothstep(0.6, 1.6, min(f.x, f.y)));
  }
  color = vec4(far(c, length(vRel)), 1.0);
  ${LOG_DEPTH}
}`;

const globeVs = `#version 300 es
precision highp float; precision highp int; precision highp sampler2D;
layout(location=0) in vec2 at; uniform sampler2D heights; uniform mat4 view; uniform vec3 eye; uniform float radius, stretch;
out vec2 vUv; out vec3 vUp, vRel; out float vW;
void main() {
  float lon = at.x * 6.283185307, lat = 1.570796327 - at.y * 3.141592654;
  vUp = vec3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat)); vUv = at;
  vRel = vUp * (radius + textureLod(heights, at, 0.0).r * stretch) - eye;
  gl_Position = view * vec4(vRel, 1.0); vW = gl_Position.w + 1.0;
}`;

const globeFs = `#version 300 es
precision highp float; precision highp int; precision highp sampler2D;
in vec2 vUv; in vec3 vUp, vRel; in float vW; out vec4 color;
uniform sampler2D heights, picture; uniform float radius, stretch; uniform int boxes; uniform vec3 bC[4], bE[4], bN[4]; uniform vec4 bBox[4];
${LIGHT}
void main() {
  vec3 up = normalize(vUp);
  for (int i = 0; i < boxes; ++i) {
    float d = dot(up, bC[i]);
    if (d > 0.0) { vec2 g = vec2(dot(up, bE[i]), -dot(up, bN[i])) / d * radius; if (g.x > bBox[i].x && g.y > bBox[i].y && g.x < bBox[i].z && g.y < bBox[i].w) discard; }
  }
  vec2 t = 1.0 / vec2(textureSize(heights, 0));
  float hx = textureLod(heights, vUv + vec2(t.x, 0), 0.0).r - textureLod(heights, vUv - vec2(t.x, 0), 0.0).r;
  float hy = textureLod(heights, vUv + vec2(0, t.y), 0.0).r - textureLod(heights, vUv - vec2(0, t.y), 0.0).r;
  float c0 = max(length(up.xy), 0.05); vec3 e = vec3(-up.y, up.x, 0.0) / c0, n = cross(up, e); float cell = 3.141592654 * t.y * radius;
  vec3 normal = normalize(up - (hx / c0 * e - hy * n) * max(stretch, 4.0) / (2.0 * cell));
  vec3 c = texture(picture, vUv).rgb; float wet = step(textureLod(heights, vUv, 0.0).r, 0.5);
  color = vec4(far(lit(c, normal, up, normalize(-vRel), wet), length(vRel)), 1.0);
  ${LOG_DEPTH}
}`;

function program(vs, fs) {
  const p = gl.createProgram();
  for (const [kind, text] of [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]]) {
    const s = gl.createShader(kind); gl.shaderSource(s, text); gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
    gl.attachShader(p, s);
  }
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p));
  const at = {};
  for (let i = 0; i < gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS); ++i) { const n = gl.getActiveUniform(p, i).name; at[n] = gl.getUniformLocation(p, n); }
  return { p, at };
}

function mesh(points, width, indices) {
  const vao = gl.createVertexArray(); gl.bindVertexArray(vao);
  gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer()); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(points), gl.STATIC_DRAW);
  gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, width, gl.FLOAT, false, 0, 0);
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, gl.createBuffer()); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint32Array(indices), gl.STATIC_DRAW);
  gl.bindVertexArray(null);
  return { vao, count: indices.length };
}

// a chunk of GRID x GRID quads with a ring of skirts, which hides the gaps between chunks of different detail
function chunkMesh() {
  const points = [], indices = [], n = GRID + 3;
  for (let y = 0; y < n; ++y) for (let x = 0; x < n; ++x) points.push(Math.min(Math.max(x - 1, 0), GRID), Math.min(Math.max(y - 1, 0), GRID), (x === 0 || y === 0 || x === n - 1 || y === n - 1) ? 1 : 0);
  for (let y = 0; y < n - 1; ++y) for (let x = 0; x < n - 1; ++x) { const a = y * n + x; indices.push(a, a + n, a + 1, a + 1, a + n, a + n + 1); }
  return mesh(points, 3, indices);
}

function globeMesh(w, h) {
  const points = [], indices = [];
  for (let y = 0; y <= h; ++y) for (let x = 0; x <= w; ++x) points.push(x / w, y / h);
  for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) { const a = y * (w + 1) + x; indices.push(a, a + w + 1, a + 1, a + 1, a + w + 1, a + w + 2); }
  return mesh(points, 2, indices);
}

const levelProgram = program(levelVs, levelFs), globeProgram = program(globeVs, globeFs), chunk = chunkMesh(), ball = globeMesh(768, 384);

function heightTexture(data, w, h) {
  const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.R32F, w, h, 0, gl.RED, gl.FLOAT, data);
  for (const [k, v] of [[gl.TEXTURE_MIN_FILTER, gl.LINEAR], [gl.TEXTURE_MAG_FILTER, gl.LINEAR], [gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE], [gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE]]) gl.texParameteri(gl.TEXTURE_2D, k, v);
  return t;
}

function colorTexture(source, w, h) {
  const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);
  if (source instanceof Uint8Array) { gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1); gl.texImage2D(gl.TEXTURE_2D, 0, gl.R8, w, h, 0, gl.RED, gl.UNSIGNED_BYTE, source); gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4); }
  else gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, source);
  gl.generateMipmap(gl.TEXTURE_2D);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE); gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  if (aniso) gl.texParameterf(gl.TEXTURE_2D, aniso.TEXTURE_MAX_ANISOTROPY_EXT, 8);
  return t;
}

const bytes = async (url) => { const r = await fetch(url); if (!r.ok) throw new Error(`${url}: ${r.status}`); return r.arrayBuffer(); };
const image = async (url) => createImageBitmap(await (await fetch(url)).blob(), { colorSpaceConversion: "none" });

// ---- state ----
const settings = { layer: "look", stretch: 1, fade: true, grid: false, tint: false };
const camera = { lat: 26 * DEG, lon: 140 * DEG, range: 1.9e7, tilt: 0, heading: 0 };
// two runs can cover the same ground (tiles, and one large piece): one of them shows
const shownPlaces = () => places.filter((q) => q.on);
function show(place) { for (const q of places) if (dot(q.C, place.C) > 0.9999) q.on = q === place; dirty = true; }
let places = [], planet = null, flight = null, dirty = true, pending = 0;

function toPlane(place, dir) {
  const d = dot(dir, place.C);
  return d <= 0.05 ? null : [dot(dir, place.E) / d * place.radius_m, -dot(dir, place.N) / d * place.radius_m];
}

function heightAt(dir) {
  for (const place of shownPlaces()) {
    const at = toPlane(place, dir);
    if (!at) continue;
    for (let i = place.levels.length - 1; i >= 0; --i) {
      const l = place.levels[i], x = (at[0] - l.x_m) / l.dx, y = (at[1] - l.y_m) / l.dx;
      if (!l.data || x < 0 || y < 0 || x >= l.width - 1 || y >= l.height - 1) continue;
      const c = Math.floor(x), r = Math.floor(y), u = x - c, v = y - r, k = r * l.width + c, d = l.data;
      return { h: (d[k] * (1 - u) + d[k + 1] * u) * (1 - v) + (d[k + l.width] * (1 - u) + d[k + l.width + 1] * u) * v, place, level: l, at };
    }
  }
  if (!planet) return { h: 0 };
  const lon = Math.atan2(dir[1], dir[0]), x = Math.floor(((lon / (2 * Math.PI)) % 1 + 1) % 1 * 2048), y = Math.min(1023, Math.floor((0.5 - Math.asin(Math.max(-1, Math.min(1, dir[2]))) / Math.PI) * 1024));
  return { h: planet.data[y * 2048 + x] };
}

function pose() {
  const R = planet ? planet.radius : 6.371e6, up = fromLatLon(camera.lat, camera.lon), e = eastOf(up), n = cross(up, e);
  const ahead = add(mul(n, Math.cos(camera.heading)), mul(e, Math.sin(camera.heading)));
  const side = cross(ahead, up);
  const target = mul(up, R + heightAt(up).h * settings.stretch);
  let eye = add(target, add(mul(up, camera.range * Math.cos(camera.tilt)), mul(ahead, -camera.range * Math.sin(camera.tilt))));
  const below = unit(eye), ground = R + heightAt(below).h * settings.stretch + Math.max(8, camera.range * 0.04), high = Math.hypot(...eye);
  if (high < ground) eye = mul(below, ground);
  const forward = unit(sub(target, eye)), right = side, top = cross(right, forward);
  return { R, up, e, n, ahead, side, target, eye, forward, right, top };
}

function viewMatrix(p) {
  const f = 1 / Math.tan(FOV / 2), aspect = canvas.width / canvas.height, near = Math.max(1, camera.range * 0.002);
  // columns; depth comes from the fragment shader
  const z = p.forward, a = (FAR + near) / (FAR - near), b = -2 * FAR * near / (FAR - near), r = p.right, u = p.top;
  return new Float32Array([r[0] * f / aspect, u[0] * f, z[0] * a, z[0], r[1] * f / aspect, u[1] * f, z[1] * a, z[1], r[2] * f / aspect, u[2] * f, z[2] * a, z[2], 0, 0, b, 0]);
}

function rayAt(px, py, p) {
  const f = Math.tan(FOV / 2), x = (2 * px / canvas.clientWidth - 1) * f * canvas.clientWidth / canvas.clientHeight, y = (1 - 2 * py / canvas.clientHeight) * f;
  return unit(add(p.forward, add(mul(p.right, x), mul(p.top, y))));
}

// where a ray meets the ground: march in growing steps, then halve
function pick(px, py) {
  const p = pose(), ray = rayAt(px, py, p), over = (t) => { const q = add(p.eye, mul(ray, t)); return Math.hypot(...q) - p.R - heightAt(unit(q)).h * settings.stretch; };
  const b = dot(p.eye, ray), outer = p.R + 12000 * settings.stretch, c = dot(p.eye, p.eye) - outer * outer, disc = b * b - c;
  if (disc < 0) return null;
  let t = Math.max(0, -b - Math.sqrt(disc)), last = t;
  const end = -b + Math.sqrt(disc);
  for (let i = 0; i < 400 && t < end; ++i) {
    const h = over(t);
    if (h < 0) {
      for (let k = 0; k < 24; ++k) { const m = 0.5 * (last + t); if (over(m) < 0) t = m; else last = m; }
      return unit(add(p.eye, mul(ray, t)));
    }
    last = t; t += Math.max(h * 0.5, camera.range * 0.002);
  }
  return null;
}

// ---- drawing ----
const LEVEL_TINTS = [[1, 1, 1], [1, 0.9, 0.82], [0.86, 1, 0.88], [0.86, 0.93, 1.08], [1.05, 0.88, 1], [1.08, 1.04, 0.78], [0.82, 1.05, 1.05], [1.1, 0.9, 0.84]];

function drawLevel(place, index, p) {
  const l = place.levels[index], u = levelProgram.at, picture = l.pictures[settings.layer] || l.pictures.look;
  if (!l.texture || !picture) return 0;
  // a finer level can reach over the edge of the level between, so the next one alone is not enough
  const finer = place.levels.slice(index + 1).filter((k) => k.texture && (k.pictures[settings.layer] || k.pictures.look)).slice(0, 8), pad = 0.25;
  const holes = finer.map((k) => [(k.x_m - l.x_m) / l.dx + pad, (k.y_m - l.y_m) / l.dx + pad, (k.x_m + k.width * k.dx - l.x_m) / l.dx - pad, (k.y_m + k.height * k.dx - l.y_m) / l.dx - pad]);
  [[0, l.texture], [1, picture], [2, l.water]].forEach(([k, t]) => { gl.activeTexture(gl.TEXTURE0 + k); gl.bindTexture(gl.TEXTURE_2D, t); });
  gl.uniform2i(u.size, l.width, l.height); gl.uniform1i(u.holeCount, holes.length); if (holes.length) gl.uniform4fv(u["holes[0]"], holes.flat()); gl.uniform1f(u.dx, l.dx);
  gl.uniform1f(u.tiles, l.core); gl.uniform3fv(u.tint, settings.tint ? LEVEL_TINTS[index % 8] : [1, 1, 1]);
  let drawn = 0;

  const visit = (x, y, stride) => {
    const size = GRID * stride, x1 = Math.min(x + size, l.width - 1), y1 = Math.min(y + size, l.height - 1);
    if (x >= l.width - 1 || y >= l.height - 1 || holes.some((q) => x > q[0] && y > q[1] && x1 < q[2] && y1 < q[3])) return;
    const cx = 0.5 * (x + x1), cy = 0.5 * (y + y1), g = [(l.x_m + cx * l.dx) / place.radius_m, -(l.y_m + cy * l.dx) / place.radius_m];
    const dir = unit(add(place.C, add(mul(place.E, g[0]), mul(place.N, g[1])))), from = sub(mul(dir, place.radius_m), p.eye), reach = 0.75 * size * l.dx + 9000 * settings.stretch;
    const away = Math.max(Math.hypot(...from) - 0.72 * size * l.dx, 1), ahead = dot(from, p.forward);
    // outside the view, or behind the horizon
    if (ahead < -reach || Math.abs(dot(from, p.right)) > (ahead + reach) * Math.tan(FOV / 2) * canvas.width / canvas.height * 1.15 + reach || Math.abs(dot(from, p.top)) > (ahead + reach) * Math.tan(FOV / 2) * 1.15 + reach) return;
    if (dot(p.eye, dir) < place.radius_m * 0.985 - reach && dot(from, from) > 9 * reach * reach && dot(p.eye, dir) < 0) return;
    if (stride > 1 && stride * l.dx / away > 0.0022) { const s = stride / 2, h = size / 2; visit(x, y, s); visit(x + h, y, s); visit(x, y + h, s); visit(x + h, y + h, s); return; }
    gl.uniform2i(u.first, x, y); gl.uniform1i(u.stride, stride); gl.uniform2f(u.centerCell, cx, cy); gl.uniform2fv(u.g0, g); gl.uniform3fv(u.fromEye, from); gl.uniform1f(u.skirt, stride * l.dx * 0.6);
    gl.drawElements(gl.TRIANGLES, chunk.count, gl.UNSIGNED_INT, 0); ++drawn;
  };

  for (let y = 0; y < l.height; y += GRID * 16) for (let x = 0; x < l.width; x += GRID * 16) visit(x, y, 16);
  return drawn;
}

function draw() {
  const ratio = Math.min(window.devicePixelRatio || 1, 2), w = Math.round(canvas.clientWidth * ratio), h = Math.round(canvas.clientHeight * ratio);
  if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
  const p = pose(), view = viewMatrix(p), high = Math.max(Math.hypot(...p.eye) - p.R, 1), low = Math.exp(-high / 60000);
  const haze = [0.02 + 0.62 * low, 0.04 + 0.70 * low, 0.07 + 0.77 * low], sun = unit(add(mul(p.up, 0.75), add(mul(p.n, 0.62), mul(p.e, -0.62))));
  const hazeAt = high > 400000 ? 1e12 : 160000 + high * 12;
  gl.viewport(0, 0, w, h); gl.clearColor(...haze, 1); gl.clearDepth(1); gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT); gl.enable(gl.DEPTH_TEST); gl.disable(gl.CULL_FACE);
  let drawn = 0;

  if (planet) {
    const u = globeProgram.at, open = shownPlaces().filter((q) => q.levels[0].texture).slice(0, 4); gl.useProgram(globeProgram.p);
    gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D, planet.texture); gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, planet.picture);
    gl.uniform1i(u.heights, 0); gl.uniform1i(u.picture, 1); gl.uniformMatrix4fv(u.view, false, view); gl.uniform3fv(u.eye, p.eye); gl.uniform1f(u.radius, p.R); gl.uniform1f(u.stretch, settings.stretch);
    gl.uniform3fv(u.sun, sun); gl.uniform3fv(u.haze, haze); gl.uniform1f(u.hazeAt, hazeAt); gl.uniform1i(u.boxes, open.length);
    if (open.length) {
      const l = (q) => q.levels[0]; gl.uniform3fv(u["bC[0]"], open.flatMap((q) => q.C)); gl.uniform3fv(u["bE[0]"], open.flatMap((q) => q.E)); gl.uniform3fv(u["bN[0]"], open.flatMap((q) => q.N));
      gl.uniform4fv(u["bBox[0]"], open.flatMap((q) => [l(q).x_m + 10000, l(q).y_m + 10000, l(q).x_m + l(q).width * l(q).dx - 15000, l(q).y_m + l(q).height * l(q).dx - 15000]));
    }
    gl.bindVertexArray(ball.vao); gl.drawElements(gl.TRIANGLES, ball.count, gl.UNSIGNED_INT, 0);
  }

  const u = levelProgram.at; gl.useProgram(levelProgram.p); gl.bindVertexArray(chunk.vao);
  gl.uniform1i(u.heights, 0); gl.uniform1i(u.picture, 1); gl.uniform1i(u.water, 2); gl.uniformMatrix4fv(u.view, false, view); gl.uniform1f(u.stretch, settings.stretch);
  gl.uniform3fv(u.sun, sun); gl.uniform3fv(u.haze, haze); gl.uniform1f(u.hazeAt, hazeAt); gl.uniform1f(u.showGrid, settings.grid ? 1 : 0);
  for (const place of shownPlaces()) {
    if (dot(place.C, unit(p.eye)) < 0.2 && high < 3e6) continue;
    gl.uniform3fv(u.C, place.C); gl.uniform3fv(u.E, place.E); gl.uniform3fv(u.N, place.N); gl.uniform1f(u.radius, place.radius_m);
    place.levels.forEach((_, i) => { drawn += drawLevel(place, i, p); });
  }

  // a round length for about a fifth of the window
  const metres = 2 * camera.range * Math.tan(FOV / 2) / canvas.clientHeight, raw = metres * canvas.clientWidth * 0.2, step = Math.pow(10, Math.floor(Math.log10(raw))), round = [5, 2, 1].map((k) => k * step).find((k) => k <= raw);
  document.getElementById("scale").innerHTML = `<b style="display:inline-block;height:5px;border:1px solid #9fb0bd;border-top:0;width:${(round / metres).toFixed(0)}px;margin-right:8px"></b>${round >= 1000 ? round / 1000 + " km" : round + " m"}`;
  status.textContent = pending ? `loading ${pending} files` : `eye ${high >= 10000 ? (high / 1000).toFixed(0) + " km" : high.toFixed(0) + " m"} up, ${drawn} chunks`;
}

// ---- loading ----
const track = async (work) => { ++pending; dirty = true; try { return await work; } finally { --pending; dirty = true; } };

async function loadLevel(place, level) {
  if (level.started) return;
  level.started = true;
  const base = `/data/${place.name}/${level.name}`;
  const [heights, water] = await track(Promise.all([bytes(`${base}_height.bin`), bytes(`${base}_water.bin`)]));
  level.soft = new Float32Array(heights); level.data = level.soft; level.water = colorTexture(new Uint8Array(water), level.width, level.height);
  await loadPicture(place, level, "look");
  level.softTexture = heightTexture(level.soft, level.width, level.height); level.texture = level.softTexture;
  await applyFade(place, level); await loadPicture(place, level, settings.layer);
}

async function loadPicture(place, level, layer) {
  if (level.pictures[layer] !== undefined) return;
  level.pictures[layer] = null;
  level.pictures[layer] = colorTexture(await track(image(`/data/${place.name}/${level.name}_${layer}.png`)));
}

async function applyFade(place, level) {
  if (!level.soft) return;
  if (!settings.fade && !level.hard) { level.hard = new Float32Array(await track(bytes(`/data/${place.name}/${level.name}_height_raw.bin`))); level.hardTexture = heightTexture(level.hard, level.width, level.height); }
  level.data = settings.fade ? level.soft : level.hard; level.texture = settings.fade ? level.softTexture : level.hardTexture; dirty = true;
}

function loadNear() {
  const up = fromLatLon(camera.lat, camera.lon);
  for (const place of shownPlaces()) {
    const away = Math.acos(Math.min(1, dot(up, place.C))) * place.radius_m;
    place.levels.forEach((l, i) => { if (i === 0 || (away < 1.5e6 && camera.range < 400 * l.dx * (i < 2 ? 40 : 12))) loadLevel(place, l).catch((e) => { status.textContent = e.message; }); });
  }
}

// ---- controls ----
function flyTo(lat, lon, range, tilt, heading, seconds) {
  const from = { ...camera }, a = fromLatLon(from.lat, from.lon), b = fromLatLon(lat, lon), angle = Math.acos(Math.max(-1, Math.min(1, dot(a, b)))), start = performance.now();
  const turn = ((heading - from.heading + Math.PI) % (2 * Math.PI) + 2 * Math.PI) % (2 * Math.PI) - Math.PI, peak = Math.max(angle * 6.371e6 * 1.1, from.range, range);
  flight = (now) => {
    const t = Math.min((now - start) / (1000 * seconds), 1), s = t * t * (3 - 2 * t), q = angle < 1e-7 ? b : unit(add(mul(a, Math.sin((1 - s) * angle)), mul(b, Math.sin(s * angle))));
    camera.lat = Math.asin(q[2]); camera.lon = Math.atan2(q[1], q[0]);
    const line = (1 - s) * Math.log(from.range) + s * Math.log(range), lift = Math.max(0, Math.log(peak) - Math.max(Math.log(from.range), Math.log(range)));
    camera.range = Math.exp(line + lift * 4 * s * (1 - s)); camera.tilt = from.tilt * (1 - s) + tilt * s; camera.heading = from.heading + turn * s;
    if (t >= 1) flight = null;
  };
}

const pointers = new Map(); let button = 0, lastPinch = 0;
const turnBy = (dx, dy) => { camera.heading -= dx * 0.005; camera.tilt = Math.min(Math.max(camera.tilt - dy * 0.005, 0), 84 * DEG); };
function slide(dx, dy) {
  const p = pose(), scale = 2 * camera.range * Math.tan(FOV / 2) / canvas.clientHeight / p.R;
  const q = unit(add(p.up, add(mul(p.side, -dx * scale), mul(p.ahead, dy * scale / Math.max(Math.cos(camera.tilt), 0.25)))));
  camera.lat = Math.asin(q[2]); camera.lon = Math.atan2(q[1], q[0]);
}
function zoomBy(factor, px, py) {
  const spot = camera.range < 8e6 ? pick(px, py) : null, before = camera.range;
  camera.range = Math.min(Math.max(camera.range * factor, 60), 2.6e7);
  if (spot) { const share = 1 - camera.range / before, q = unit(add(mul(fromLatLon(camera.lat, camera.lon), 1 - share), mul(spot, share))); camera.lat = Math.asin(q[2]); camera.lon = Math.atan2(q[1], q[0]); }
}
canvas.addEventListener("contextmenu", (e) => e.preventDefault());
canvas.addEventListener("pointerdown", (e) => { document.getElementById("help").hidden = true; canvas.setPointerCapture(e.pointerId); pointers.set(e.pointerId, [e.clientX, e.clientY]); button = e.button || (e.shiftKey ? 2 : 0); lastPinch = 0; flight = null; canvas.classList.add("moving"); });
const release = (e) => { pointers.delete(e.pointerId); lastPinch = 0; canvas.classList.toggle("moving", pointers.size > 0); };
canvas.addEventListener("pointerup", release); canvas.addEventListener("pointercancel", release);
canvas.addEventListener("pointermove", (e) => {
  const old = pointers.get(e.pointerId);
  if (!old) { hover(e.clientX, e.clientY); return; }
  const dx = e.clientX - old[0], dy = e.clientY - old[1]; pointers.set(e.pointerId, [e.clientX, e.clientY]);
  if (pointers.size === 2) {
    const [a, b] = [...pointers.values()], wide = Math.hypot(a[0] - b[0], a[1] - b[1]);
    if (lastPinch) zoomBy(lastPinch / wide, (a[0] + b[0]) / 2, (a[1] + b[1]) / 2);
    lastPinch = wide; turnBy(0, dy * 0.5);
  } else if (button === 2) turnBy(dx, dy); else slide(dx, dy);
  dirty = true;
});
canvas.addEventListener("wheel", (e) => { e.preventDefault(); flight = null; zoomBy(Math.exp(Math.max(-120, Math.min(120, e.deltaY)) * 0.0016), e.clientX, e.clientY); dirty = true; }, { passive: false });
canvas.addEventListener("dblclick", (e) => { const q = pick(e.clientX, e.clientY); if (q) flyTo(Math.asin(q[2]), Math.atan2(q[1], q[0]), Math.max(camera.range * 0.25, 300), camera.tilt, camera.heading, 1.2); });
canvas.addEventListener("keydown", (e) => {
  const k = { ArrowLeft: () => slide(60, 0), ArrowRight: () => slide(-60, 0), ArrowUp: () => slide(0, 60), ArrowDown: () => slide(0, -60), "+": () => zoomBy(0.8, canvas.clientWidth / 2, canvas.clientHeight / 2), "=": () => zoomBy(0.8, canvas.clientWidth / 2, canvas.clientHeight / 2),
    "-": () => zoomBy(1.25, canvas.clientWidth / 2, canvas.clientHeight / 2), q: () => turnBy(30, 0), e: () => turnBy(-30, 0), r: () => turnBy(0, -30), f: () => turnBy(0, 30) }[e.key];
  if (k) { e.preventDefault(); flight = null; k(); dirty = true; }
});

let asked = 0;
function hover(px, py) {
  clearTimeout(asked);
  asked = setTimeout(async () => {
    const q = pick(px, py), box = document.getElementById("probe");
    if (!q) { box.textContent = ""; return; }
    const found = heightAt(q), rows = [["Place", `${(Math.asin(q[2]) / DEG).toFixed(3)}, ${((Math.atan2(q[1], q[0]) / DEG + 360) % 360).toFixed(3)}`], ["Surface", `${found.h.toFixed(0)} m`]];
    if (found.place) {
      const v = await (await fetch(`/probe/${found.place.name}?x=${found.at[0]}&y=${found.at[1]}`)).json();
      if (v.tile) {
        rows.push(["Tile", `${v.tile}, ${v.dx.toFixed(v.dx < 100 ? 1 : 0)} m`]);
        if (v.ocean > 0.5) rows.push(["Sea floor", `${v.height_m.toFixed(0)} m`]);
        else rows.push(["Rock", v.rock_layer === 32 ? "basin fill" : Object.keys(found.place.rocks)[v.rock_family] || "other"], ["Water from", v.area_m2 > 1e9 ? `${(v.area_m2 / 1e6).toFixed(0)} km\u00b2` : `${(v.area_m2 / 1e6).toFixed(2)} km\u00b2`], ["Sediment", `${v.sediment_m.toFixed(1)} m`], ["Rock worn off", `${v.wear_m.toFixed(0)} m`]);
        if (v.lake_depth_m > 1) rows.push(["Lake", `${v.lake_depth_m.toFixed(0)} m deep`]);
        if (v.ice_m > 1) rows.push(["Ice", `${v.ice_m.toFixed(0)} m`]);
      }
    }
    box.innerHTML = `<dl>${rows.map(([a, b]) => `<dt>${a}</dt><dd>${b}</dd>`).join("")}</dl>`;
  }, 90);
}

function legend() {
  const box = document.getElementById("legend"), place = places[0], scale = place && place.scales[settings.layer], css = (c) => `background:rgb(${c.join()})`;
  if (!place) return;
  if (settings.layer === "rock") box.innerHTML = Object.entries(place.rocks).map(([n, c]) => `<span><i style="${css(c)}"></i>${n}</span>`).join("");
  else if (scale) box.innerHTML = `<span>${scale.unit}</span>` + scale.stops.map(([v, c]) => `<span><i style="${css(c)}"></i>${v}</span>`).join("");
  else box.innerHTML = "";
}

async function start() {
  places = await (await fetch("/places")).json();
  if (!places.length) { status.textContent = "No place is ready yet. Run export_place.py on a tile run, then reload."; return; }
  for (const q of places) { q.C = fromLatLon(q.lat * DEG, q.lon * DEG); q.E = eastOf(q.C); q.N = cross(q.C, q.E); q.levels.forEach((l) => { l.pictures = {}; }); }
  [...places].reverse().forEach(show);
  const names = { look: "Terrain", rock: "Rock" }, select = document.getElementById("layer");
  for (const l of places[0].layers) select.add(new Option(names[l] || places[0].scales[l].title, l));
  select.onchange = () => { settings.layer = select.value; legend(); places.forEach((q) => q.levels.filter((l) => l.soft).forEach((l) => loadPicture(q, l, settings.layer))); dirty = true; };
  document.getElementById("stretch").oninput = (e) => { settings.stretch = +e.target.value; document.getElementById("stretchOut").value = e.target.value; dirty = true; };
  document.getElementById("fade").onchange = (e) => { settings.fade = e.target.checked; places.forEach((q) => q.levels.forEach((l) => applyFade(q, l))); };
  for (const k of ["grid", "tint"]) document.getElementById(k).onchange = (e) => { settings[k] = e.target.checked; dirty = true; };
  const nav = document.getElementById("places"), button = (text, go) => { const b = document.createElement("button"); b.textContent = text; b.onclick = go; nav.append(b); };
  button("Planet", () => flyTo(camera.lat, camera.lon, 1.9e7, 0, 0, 2.5));
  for (const q of places) {
    const d = q.levels.at(-1), x = (d.x_m + 0.5 * d.width * d.dx) / q.radius_m, y = -(d.y_m + 0.5 * d.height * d.dx) / q.radius_m, dir = unit(add(q.C, add(mul(q.E, x), mul(q.N, y))));
    q.focus = [Math.asin(dir[2]), Math.atan2(dir[1], dir[0])];
    button(q.name.replace("basecreep_whole", "base, slow creep").replace("_whole", ", one piece"), () => { show(q); flyTo(...q.focus, d.dx * d.width * 0.55, 60 * DEG, 0, 5); });
  }
  const base = `/data/${places[0].name}/planet`, [heights, picture] = await track(Promise.all([bytes(`${base}_height.bin`), image(`${base}.png`)]));
  const data = new Float32Array(heights); planet = { data, texture: heightTexture(data, 2048, 1024), picture: colorTexture(picture), radius: places[0].radius_m };
  legend(); dirty = true;
}

let shown = "";
function frame(now) {
  if (flight) { flight(now); dirty = true; }
  const size = `${canvas.clientWidth}x${canvas.clientHeight}`;
  if (dirty || size !== shown) { dirty = false; shown = size; loadNear(); draw(); }
  requestAnimationFrame(frame);
}

window.viewer = { camera, settings, places: () => places, pending: () => pending, redraw: () => { dirty = true; }, pick, flyTo };
start().catch((e) => { status.textContent = e.message; });
requestAnimationFrame(frame);
