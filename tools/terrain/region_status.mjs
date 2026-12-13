// How many chunks of a square the region files hold, and of which generation status. A chunk that is not `minecraft:full` is not a chunk of the world's terrain yet: Paper (like
// the game) saves the chunks that only hold a structure start, and they are all air. The comparison must skip them, and the reference generator must wait for the full ones.
//
//   node region_status.mjs <region folder> [x1 z1 x2 z2] [--list]
//
// prints `full=<n> total=<m> status[x]=<count> ...`; --list prints each non-full chunk's coordinate and status.
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';

const args = process.argv.slice(2);
const list = args.includes('--list');
const dir = args[0];
if (!dir) throw new Error('usage: node region_status.mjs <region folder> [x1 z1 x2 z2] [--list]');
const bounds = args.length >= 5 ? args.slice(1, 5).map(Number) : null;

function parseNbt(buf) {
  let p = 0;
  const u8 = () => buf[p++];
  const u16 = () => { const v = buf.readUInt16BE(p); p += 2; return v; };
  const i32 = () => { const v = buf.readInt32BE(p); p += 4; return v; };
  const i64 = () => { const v = buf.readBigInt64BE(p); p += 8; return v; };
  const str = () => { const n = u16(); const s = buf.subarray(p, p + n).toString('utf8'); p += n; return s; };
  function payload(t) {
    switch (t) {
      case 1: { const v = buf.readInt8(p); p += 1; return v; }
      case 2: { const v = buf.readInt16BE(p); p += 2; return v; }
      case 3: return i32();
      case 4: return i64();
      case 5: { const v = buf.readFloatBE(p); p += 4; return v; }
      case 6: { const v = buf.readDoubleBE(p); p += 8; return v; }
      case 7: { const n = i32(); p += n; return null; }
      case 8: return str();
      case 9: { const tt = u8(); const n = i32(); const a = []; for (let i = 0; i < n; ++i) a.push(payload(tt)); return a; }
      case 10: { const o = {}; for (;;) { const tt = u8(); if (tt === 0) break; const nm = str(); o[nm] = payload(tt); } return o; }
      case 11: { const n = i32(); for (let i = 0; i < n; ++i) i32(); return null; }
      case 12: { const n = i32(); for (let i = 0; i < n; ++i) i64(); return null; }
      default: throw new Error('tag ' + t);
    }
  }
  const t = u8(); if (t !== 10) throw new Error('root'); str(); return payload(10);
}

function chunkRoot(file, cx, cz) {
  const index = ((cx & 31) + (cz & 31) * 32) * 4;
  const entry = file.readUInt32BE(index);
  if (!entry) return null;
  const off = (entry >>> 8) * 4096;
  if (off + 5 > file.length) return null;
  const len = file.readUInt32BE(off), comp = file[off + 4];
  if (len < 1 || off + 4 + len > file.length) return null;
  const data = file.subarray(off + 5, off + 4 + len);
  const raw = comp === 2 ? zlib.inflateSync(data) : comp === 1 ? zlib.gunzipSync(data) : data;
  return parseNbt(raw);
}

const counts = new Map();
const partial = [];
let total = 0;
for (const name of fs.readdirSync(dir)) {
  const m = /^r\.(-?\d+)\.(-?\d+)\.mca$/.exec(name);
  if (!m) continue;
  const rx = +m[1], rz = +m[2];
  const file = fs.readFileSync(path.join(dir, name));
  if (file.length < 8192) continue;
  for (let i = 0; i < 1024; ++i) {
    if (!file.readUInt32BE(i * 4)) continue;
    const cx = rx * 32 + (i & 31), cz = rz * 32 + (i >>> 5);
    if (bounds && (cx < bounds[0] || cz < bounds[1] || cx > bounds[2] || cz > bounds[3])) continue;
    let status = '(unreadable)';
    try {
      const root = chunkRoot(file, cx, cz);
      if (root) status = root.Status || '(none)';
    } catch (e) { status = '(error: ' + e.message + ')'; }
    ++total;
    counts.set(status, (counts.get(status) || 0) + 1);
    if (status !== 'minecraft:full') partial.push([cx, cz, status]);
  }
}
const order = [...counts.entries()].sort((a, b) => b[1] - a[1]);
const line = `full=${counts.get('minecraft:full') || 0} total=${total} ` + order.map(([s, n]) => `${s.replace('minecraft:', '')}=${n}`).join(' ');
console.log(line);
if (list) for (const [cx, cz, status] of partial.slice(0, 400)) console.log(`  partial ${cx},${cz} ${status}`);
if (partial.length > 400) console.log(`  ... ${partial.length - 400} more partial chunks`);
