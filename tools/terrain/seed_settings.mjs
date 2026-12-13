// Writes a world's generation settings with only the seed in it, so `Falcon --compare-vanilla` can be pointed at a world a dedicated server made.
//
// The game keeps a world's generation settings in data/minecraft/world_gen_settings.dat (26.x); an integrated server writes it, a dedicated server does not (it keeps the seed in
// server.properties, which is not part of the world). Falcon's older comparison reads the seed from that file, so this puts the one field it needs there. The field is TAG_Long
// "seed", the same one the game writes; nothing else is invented.
//
//   node seed_settings.mjs <world folder>/data/minecraft/world_gen_settings.dat <seed>
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';

const [target, seedText] = process.argv.slice(2);
if (!target || seedText === undefined) throw new Error('usage: node seed_settings.mjs <file> <seed>');
const seed = BigInt(seedText);
const name = Buffer.from('seed', 'latin1');
const payload = Buffer.alloc(1 + 2 + name.length + 8 + 1);
let at = 0;
payload[at++] = 0x04;                                   // TAG_Long
payload.writeUInt16BE(name.length, at); at += 2;
name.copy(payload, at); at += name.length;
payload.writeBigInt64BE(seed, at); at += 8;
payload[at] = 0x00;                                     // TAG_End of the root compound
const root = Buffer.concat([Buffer.from([0x0a, 0x00, 0x00], 'latin1'), payload]);  // TAG_Compound, empty root name
fs.mkdirSync(path.dirname(target), { recursive: true });
fs.writeFileSync(target, zlib.gzipSync(root));
console.log(`seed ${seed} written to ${target}`);
