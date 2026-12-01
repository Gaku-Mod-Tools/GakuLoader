#!/usr/bin/env node
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

const DOMAIN_PREFIX = 'gakuloader release';

function usage() {
  console.error(
    'Usage:\n' +
    '  node tools/sign-release.mjs keygen [--out-key <pemPath>]\n' +
    '  node tools/sign-release.mjs sign --dir <releaseDir> --version <semver> --key <pemPathOrEnv:GAKULOADER_SIGNING_KEY>\n' +
    '  node tools/sign-release.mjs verify --dir <releaseDir> --version <semver> --pubkey <base64>'
  );
  process.exit(2);
}

function parseArgs(argv) {
  const args = {};
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a.startsWith('--')) {
      const k = a.slice(2);
      const v = argv[i + 1];
      if (v === undefined || v.startsWith('--')) usage();
      args[k] = v;
      i++;
    }
  }
  return args;
}

function collectFiles(rootDir) {
  const out = [];
  function walk(dir) {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
      const full = path.join(dir, ent.name);
      if (ent.isDirectory()) {
        walk(full);
      } else if (ent.isFile()) {
        const rel = path.relative(rootDir, full).replace(/\\/g, '/');
        if (rel === 'SHA256SUMS.txt' || rel === 'SHA256SUMS.sig') continue;
        out.push({ rel, full });
      }
    }
  }
  walk(rootDir);
  out.sort((a, b) => (a.rel < b.rel ? -1 : a.rel > b.rel ? 1 : 0));
  return out;
}

function sha256Hex(filePath) {
  const hash = crypto.createHash('sha256');
  hash.update(fs.readFileSync(filePath));
  return hash.digest('hex');
}

function spkiFromRawPub32(rawPub) {
  if (rawPub.length !== 32) {
    throw new Error(`Expected 32-byte Ed25519 public key, got ${rawPub.length}`);
  }
  const spkiPrefix = Buffer.from('302a300506032b6570032100', 'hex');
  return crypto.createPublicKey({ key: Buffer.concat([spkiPrefix, rawPub]), format: 'der', type: 'spki' });
}

const cmd = process.argv[2];
const args = parseArgs(process.argv.slice(3));

if (cmd === 'keygen') {
  const { publicKey, privateKey } = crypto.generateKeyPairSync('ed25519');
  const rawPub = publicKey.export({ format: 'der', type: 'spki' }).subarray(-32);
  const pem = privateKey.export({ format: 'pem', type: 'pkcs8' });
  if (args['out-key']) {
    fs.writeFileSync(args['out-key'], pem, 'utf8');
  } else {
    process.stdout.write(pem);
  }
  console.log('PUBLIC_KEY_BASE64=' + rawPub.toString('base64'));
  process.exit(0);
}

if (cmd === 'sign') {
  const dir = args.dir;
  const version = args.version;
  const keyArg = args.key;
  if (!dir || !version) usage();
  const pem = keyArg
    ? fs.readFileSync(keyArg, 'utf8')
    : process.env.GAKULOADER_SIGNING_KEY || '';
  if (!pem) {
    throw new Error('Missing signing key (--key <path> or GAKULOADER_SIGNING_KEY)');
  }
  const files = collectFiles(dir);
  if (files.length === 0) throw new Error(`No files found in ${dir}`);
  const lines = files.map((f) => `${sha256Hex(f.full)}  ${f.rel}`);
  const sumsText = lines.join('\n') + '\n';
  const payload = Buffer.from(`${DOMAIN_PREFIX} ${version}\n${sumsText}`, 'utf8');
  const sig = crypto.sign(null, payload, crypto.createPrivateKey(pem));
  fs.writeFileSync(path.join(dir, 'SHA256SUMS.txt'), sumsText, 'utf8');
  fs.writeFileSync(path.join(dir, 'SHA256SUMS.sig'), sig.toString('base64') + '\n', 'utf8');
  console.log(`Signed ${files.length} files for ${version} -> SHA256SUMS.txt + SHA256SUMS.sig`);
  process.exit(0);
}

if (cmd === 'verify') {
  const dir = args.dir;
  const version = args.version;
  const pubB64 = args.pubkey;
  if (!dir || !version || !pubB64) usage();
  const sumsText = fs.readFileSync(path.join(dir, 'SHA256SUMS.txt'), 'utf8');
  const sigB64 = fs.readFileSync(path.join(dir, 'SHA256SUMS.sig'), 'utf8').trim();
  const pubKey = spkiFromRawPub32(Buffer.from(pubB64, 'base64'));
  const payload = Buffer.from(`${DOMAIN_PREFIX} ${version}\n${sumsText}`, 'utf8');
  const ok = crypto.verify(null, payload, pubKey, Buffer.from(sigB64, 'base64'));
  if (!ok) {
    console.error('Signature verification failed');
    process.exit(1);
  }
  for (const line of sumsText.split(/\r?\n/)) {
    if (!line.trim()) continue;
    const m = /^([0-9a-fA-F]{64})\s+\*?(.+)$/.exec(line.trim());
    if (!m) throw new Error(`Malformed SHA256SUMS line: ${line}`);
    const actual = sha256Hex(path.join(dir, m[2]));
    if (actual.toLowerCase() !== m[1].toLowerCase()) {
      throw new Error(`Checksum mismatch for ${m[2]}: expected ${m[1]}, got ${actual}`);
    }
  }
  console.log(`Verified ${version} SHA256SUMS.sig and all file hashes.`);
  process.exit(0);
}

usage();
