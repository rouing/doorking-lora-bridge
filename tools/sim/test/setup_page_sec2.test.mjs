import test from 'node:test';
import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const HTML_PATH = path.resolve(__dirname, '../../../main/setup_page.html');

const N_HEX =
  'FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74' +
  '020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437' +
  '4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED' +
  'EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05' +
  '98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB' +
  '9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B' +
  'E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718' +
  '3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33' +
  'A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7' +
  'ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864' +
  'D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2' +
  '08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF';
const N_3072 = BigInt('0x' + N_HEX);
const G_3072 = 5n;

function sha512Node(buf) {
  return new Uint8Array(crypto.createHash('sha512').update(buf).digest());
}

function u8ToBig(u) {
  const hex = Buffer.from(u).toString('hex');
  return hex ? BigInt('0x' + hex) : 0n;
}

function bigToBytes(n, padLen = 0) {
  let hex = n.toString(16);
  if (hex.length & 1) hex = '0' + hex;
  const raw = Buffer.from(hex, 'hex');
  if (!padLen) return n === 0n ? new Uint8Array(0) : new Uint8Array(raw);
  if (raw.length >= padLen) return new Uint8Array(raw);
  const out = new Uint8Array(padLen);
  out.set(raw, padLen - raw.length);
  return out;
}

function modPow(base, exp, mod) {
  let res = 1n;
  let b = ((base % mod) + mod) % mod;
  let e = exp;
  while (e > 0n) {
    if (e & 1n) res = (res * b) % mod;
    b = (b * b) % mod;
    e >>= 1n;
  }
  return res;
}

function pbVarint(n) {
  const out = [];
  while (n >= 128) {
    out.push((n & 127) | 128);
    n >>>= 7;
  }
  out.push(n & 127);
  return Buffer.from(out);
}

function pbBytes(fn, b) {
  const buf = Buffer.from(b);
  return Buffer.concat([pbVarint((fn << 3) | 2), pbVarint(buf.length), buf]);
}

function pbEnum(fn, v) {
  return v ? Buffer.concat([pbVarint(fn << 3), pbVarint(v)]) : Buffer.alloc(0);
}

function pbDecode(buf) {
  let pos = 0;
  const m = {};
  function rVar() {
    let v = 0;
    let sh = 0;
    while (pos < buf.length) {
      const b = buf[pos++];
      v += (b & 127) * Math.pow(2, sh);
      if ((b & 128) === 0) return v;
      sh += 7;
    }
    throw new Error('pb');
  }
  while (pos < buf.length) {
    const tag = rVar();
    const fn = tag >>> 3;
    const wt = tag & 7;
    if (wt === 0) m[fn] = rVar();
    else if (wt === 2) {
      const len = rVar();
      m[fn] = buf.subarray(pos, pos + len);
      pos += len;
    } else throw new Error('wt');
  }
  return m;
}

function extractScript(html) {
  const openIdx = html.indexOf('<script>');
  const closeIdx = html.indexOf('</script>');
  assert.ok(openIdx !== -1 && closeIdx > openIdx);
  assert.equal(html.indexOf('<script>', openIdx + 8), -1);
  return html.slice(openIdx + '<script>'.length, closeIdx);
}

test('setup_page.html size stays <= 40960 bytes', () => {
  const sz = fs.statSync(HTML_PATH).size;
  assert.ok(sz <= 40960, `setup_page.html size ${sz} exceeds 40960 bytes`);
});

test('setup_page pure-JS SHA-512 and AES-256-GCM match Node crypto with crypto.subtle === undefined', () => {
  const html = fs.readFileSync(HTML_PATH, 'utf8');
  const script = extractScript(html);

  const injected = script.replace(
    '/* Sec2 Session State',
    'globalThis.__sec2Test = { sha512: sha512, gcmCrypt: gcmCrypt }; /* Sec2 Session State',
  );

  const elements = new Map();
  const sandbox = {
    globalThis: null,
    URLSearchParams,
    TextEncoder,
    TextDecoder,
    Uint8Array,
    Uint32Array,
    BigInt,
    crypto: {
      subtle: undefined,
      getRandomValues: (arr) => crypto.webcrypto.getRandomValues(arr),
    },
    document: {
      readyState: 'loading',
      getElementById: (id) => elements.get(id) || null,
      addEventListener() {},
    },
    location: { pathname: '/', search: '' },
    history: { replaceState() {} },
    fetch: () => Promise.resolve({ ok: true, json: () => Promise.resolve({ ok: false }) }),
  };
  sandbox.globalThis = sandbox;
  vm.runInNewContext(injected, sandbox);

  const { sha512, gcmCrypt } = sandbox.__sec2Test;
  assert.equal(sandbox.crypto.subtle, undefined);

  // Test SHA-512 across empty, short, 1-block, and multi-block inputs
  const inputs = [
    Buffer.alloc(0),
    Buffer.from('abc'),
    Buffer.from('abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq'),
    Buffer.from(
      'abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu',
    ),
    crypto.randomBytes(513),
  ];
  for (const inp of inputs) {
    const got = Buffer.from(sha512(new Uint8Array(inp)));
    const exp = crypto.createHash('sha512').update(inp).digest();
    assert.deepEqual(got, exp, `SHA-512 mismatch for len=${inp.length}`);
  }

  // Test AES-256-GCM encrypt & decrypt against Node crypto
  const key = crypto.randomBytes(32);
  const iv = crypto.randomBytes(12);
  const pt = Buffer.from('{"op":"configure","hostname":"dks-bridge-test","ethUseStatic":false}');

  const jsCt = Buffer.from(
    gcmCrypt(new Uint8Array(key), new Uint8Array(iv), new Uint8Array(pt), true),
  );
  const cipher = crypto.createCipheriv('aes-256-gcm', key, iv);
  const nodeCt = Buffer.concat([cipher.update(pt), cipher.final(), cipher.getAuthTag()]);
  assert.deepEqual(jsCt, nodeCt, 'AES-256-GCM ciphertext+tag must match Node crypto');

  const jsPt = gcmCrypt(new Uint8Array(key), new Uint8Array(iv), new Uint8Array(nodeCt), false);
  assert.deepEqual(Buffer.from(jsPt), pt, 'AES-256-GCM decrypt must match plaintext');

  // Tampered tag must return null
  const tampered = new Uint8Array(nodeCt);
  tampered[tampered.length - 1] ^= 0x01;
  assert.equal(gcmCrypt(new Uint8Array(key), new Uint8Array(iv), tampered, false), null);
});

test('setup_page 3072-bit SRP6a handshake + encrypted /sec2/cmd works end-to-end against Node crypto', async () => {
  const html = fs.readFileSync(HTML_PATH, 'utf8');
  const script = extractScript(html);

  const user = 'dks-local';
  const pass = 'correct-horse-battery-staple';
  const salt = crypto.randomBytes(16);
  const NBytes = bigToBytes(N_3072, 384);
  const GPad = bigToBytes(G_3072, 384);

  // Server-side SRP6a verifier v = g^x mod N
  const x = u8ToBig(
    sha512Node(Buffer.concat([salt, sha512Node(Buffer.from(`${user}:${pass}`, 'utf8'))])),
  );
  const verifier = modPow(G_3072, x, N_3072);

  let serverState = null;
  let serverKey = null;
  let serverIv = null;
  let serverTxCounter = 0;
  let clientRxCounter = 0;

  function nextServerIv(counter) {
    const iv = Buffer.from(serverIv);
    const c = (iv.readUInt32BE(8) + counter) >>> 0;
    iv.writeUInt32BE(c, 8);
    return iv;
  }

  const elements = new Map();
  const ids = [
    'deviceId',
    'claimRow',
    'claimCode',
    'boardVariant',
    'chipRev',
    'network',
    'server',
    'loginCard',
    'loginForm',
    'loginUser',
    'loginPass',
    'loginBtn',
    'loginMsg',
    'setupCard',
    'setupTitle',
    'setupForm',
    'serverHost',
    'targetHost',
    'hostname',
    'wifiFields',
    'wifiSsid',
    'wifiPass',
    'wifiClear',
    'ethUseStatic',
    'staticFields',
    'ethIp',
    'ethNetmask',
    'ethGateway',
    'ethDns',
    'saveBtn',
    'identBtn',
    'logoutBtn',
    'statusMsg',
  ];
  for (const id of ids) {
    const listeners = {};
    const classes = new Set();
    if (['loginCard', 'staticFields', 'wifiFields', 'identBtn', 'logoutBtn'].includes(id)) {
      classes.add('hidden');
    }
    elements.set(id, {
      id,
      _textContent: '',
      value: '',
      checked: false,
      disabled: false,
      className: '',
      get textContent() {
        return this._textContent;
      },
      set textContent(v) {
        this._textContent = String(v);
      },
      set innerHTML(_) {
        throw new Error('innerHTML forbidden');
      },
      classList: {
        add(c) {
          classes.add(c);
        },
        remove(c) {
          classes.delete(c);
        },
        contains(c) {
          return classes.has(c);
        },
        toggle(c, force) {
          if (force === undefined) classes.has(c) ? classes.delete(c) : classes.add(c);
          else if (force) classes.add(c);
          else classes.delete(c);
        },
      },
      addEventListener(evt, fn) {
        listeners[evt] = listeners[evt] || [];
        listeners[evt].push(fn);
      },
      dispatch(evt, evObj = { preventDefault() {} }) {
        for (const fn of listeners[evt] || []) fn(evObj);
      },
    });
  }

  const sandbox = {
    URLSearchParams,
    TextEncoder,
    TextDecoder,
    Uint8Array,
    Uint32Array,
    BigInt,
    crypto: {
      subtle: undefined,
      getRandomValues: (arr) => crypto.webcrypto.getRandomValues(arr),
    },
    document: {
      readyState: 'complete',
      getElementById: (id) => elements.get(id) || null,
      addEventListener() {},
    },
    location: { pathname: '/', search: '' },
    history: { replaceState() {} },
    fetch(url, opts = {}) {
      if (url === '/api/prov/info') {
        return Promise.resolve({
          ok: true,
          json: () =>
            Promise.resolve({
              ok: true,
              deviceId: '0123456789abcdef',
              boardVariant: 'p4-eth',
              chipRev: '3.1',
              linked: true,
              features: ['wifi'],
              network: { link: 'ethernet', ipv4Mode: 'dhcp', hostname: 'dks-bridge' },
              server: { host: 'prod.example.com', stage: 'connected', state: 'assigned' },
            }),
        });
      }
      if (url === '/api/prov/sec2/session') {
        const body = Buffer.from(opts.body);
        const sd = pbDecode(body);
        const s2 = pbDecode(sd[12]);
        if (s2[20]) {
          // Cmd0
          const sc0 = pbDecode(s2[20]);
          assert.equal(Buffer.from(sc0[1]).toString('utf8'), user);
          const A = u8ToBig(sc0[2]);
          assert.notEqual(A % N_3072, 0n);
          const ABytes = bigToBytes(A, 384);

          const b = u8ToBig(crypto.randomBytes(32));
          const k = u8ToBig(sha512Node(Buffer.concat([NBytes, GPad])));
          const B = (k * verifier + modPow(G_3072, b, N_3072)) % N_3072;
          const BBytes = bigToBytes(B, 384);

          const u = u8ToBig(sha512Node(Buffer.concat([ABytes, BBytes])));
          const S = modPow((A * modPow(verifier, u, N_3072)) % N_3072, b, N_3072);
          const K = sha512Node(bigToBytes(S, 0));

          const hn = sha512Node(NBytes);
          const hg = sha512Node(GPad);
          const hng = Buffer.alloc(64);
          for (let i = 0; i < 64; i++) hng[i] = hn[i] ^ hg[i];
          const expM1 = sha512Node(
            Buffer.concat([hng, sha512Node(Buffer.from(user, 'utf8')), salt, ABytes, BBytes, K]),
          );
          const expM2 = sha512Node(Buffer.concat([ABytes, expM1, K]));
          serverState = { expM1, expM2, K };

          const sr0 = Buffer.concat([pbBytes(2, BBytes), pbBytes(3, salt)]);
          const respS2 = Buffer.concat([pbEnum(1, 1), pbBytes(21, sr0)]);
          const respSd = Buffer.concat([pbEnum(2, 2), pbBytes(12, respS2)]);
          return Promise.resolve({
            ok: true,
            arrayBuffer: () =>
              Promise.resolve(
                respSd.buffer.slice(respSd.byteOffset, respSd.byteOffset + respSd.byteLength),
              ),
          });
        }
        if (s2[22]) {
          // Cmd1
          const sc1 = pbDecode(s2[22]);
          assert.deepEqual(
            Buffer.from(sc1[1]),
            Buffer.from(serverState.expM1),
            'SRP6a M1 proof must match',
          );
          serverKey = Buffer.from(serverState.K.subarray(0, 32));
          serverIv = crypto.randomBytes(12);
          serverTxCounter = 0;
          clientRxCounter = 0;

          const sr1 = Buffer.concat([pbBytes(2, serverState.expM2), pbBytes(3, serverIv)]);
          const respS2 = Buffer.concat([pbEnum(1, 3), pbBytes(23, sr1)]);
          const respSd = Buffer.concat([pbEnum(2, 2), pbBytes(12, respS2)]);
          return Promise.resolve({
            ok: true,
            arrayBuffer: () =>
              Promise.resolve(
                respSd.buffer.slice(respSd.byteOffset, respSd.byteOffset + respSd.byteLength),
              ),
          });
        }
      }
      if (url === '/api/prov/sec2/cmd') {
        const body = Buffer.from(opts.body);
        const ct = body.subarray(0, body.length - 16);
        const tag = body.subarray(body.length - 16);
        const decipher = crypto.createDecipheriv(
          'aes-256-gcm',
          serverKey,
          nextServerIv(clientRxCounter++),
        );
        decipher.setAuthTag(tag);
        const pt = Buffer.concat([decipher.update(ct), decipher.final()]);
        const cmdObj = JSON.parse(pt.toString('utf8'));
        assert.equal(cmdObj.op, 'configure');
        assert.equal(cmdObj.hostname, 'dks-bridge-sec2');

        const replyPt = Buffer.from(
          JSON.stringify({ ok: true, op: 'configure', configured: true, restart: false }),
        );
        const cipher = crypto.createCipheriv(
          'aes-256-gcm',
          serverKey,
          nextServerIv(clientRxCounter++),
        );
        const replyCt = Buffer.concat([
          cipher.update(replyPt),
          cipher.final(),
          cipher.getAuthTag(),
        ]);
        return Promise.resolve({
          ok: true,
          arrayBuffer: () =>
            Promise.resolve(
              replyCt.buffer.slice(replyCt.byteOffset, replyCt.byteOffset + replyCt.byteLength),
            ),
        });
      }
      throw new Error(`Unexpected fetch: ${url}`);
    },
  };

  vm.runInNewContext(script, sandbox);
  await new Promise((r) => setTimeout(r, 20));

  elements.get('loginUser').value = user;
  elements.get('loginPass').value = pass;
  elements.get('loginForm').dispatch('submit');
  await new Promise((r) => setTimeout(r, 50));

  assert.equal(elements.get('loginCard').classList.contains('hidden'), true);
  assert.equal(elements.get('setupCard').classList.contains('hidden'), false);
  assert.equal(elements.get('statusMsg').textContent, 'Signed in over Security 2.');
  assert.equal(elements.get('saveBtn').disabled, false);

  elements.get('hostname').value = 'dks-bridge-sec2';
  elements.get('setupForm').dispatch('submit');
  await new Promise((r) => setTimeout(r, 30));

  assert.equal(elements.get('statusMsg').textContent, 'Saved.');
  assert.equal(
    elements.get('saveBtn').disabled,
    false,
    'saveBtn must re-enable when restart === false',
  );
});
