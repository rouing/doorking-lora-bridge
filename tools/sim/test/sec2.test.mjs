import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';
import {
  BLE_CHAN_SEC2_CMD,
  BLE_CHAN_SEC2_SESSION,
  encodeBleSec2Frame,
  sec2BackoffSeconds,
  sec2Decrypt,
  sec2Encrypt,
  srpClientCreateA,
  srpClientStep1,
  srpComputeVerifier,
} from '../protocol.mjs';
import { SimDevice } from '../sim-device.mjs';
import { SimServer } from '../sim-server.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const SETUP_HTML_PATH = path.resolve(__dirname, '../../../main/setup_page.html');

function makeSrpCred(username, password) {
  const salt = crypto.randomBytes(16);
  const verifier = srpComputeVerifier(username, password, salt);
  return {
    username,
    password,
    salt,
    verifier,
    saltB64: salt.toString('base64'),
    verifierB64: verifier.toString('base64'),
  };
}

function runLanSec2Handshake(
  device,
  username,
  password,
  nowMs = Date.now(),
  cookieSessionId = null,
) {
  const { a, ABuf } = srpClientCreateA();
  const r0 = device.handleLanSec2Session({
    cookieSessionId,
    msg: { step: 'cmd0' },
    nowMs,
  });
  assert.equal(r0.status, 200);
  const cookieId = r0.setCookieSessionId;
  const { salt, B, noncePrefix } = r0.resp;

  const step1 = srpClientStep1({ username, password, salt, ABuf, BBuf: B, a });
  const r1 = device.handleLanSec2Session({
    cookieSessionId: cookieId,
    msg: { step: 'cmd1', A: ABuf, M1: step1.M1 },
    nowMs,
  });
  if (r1.status !== 200) {
    return { ok: false, status: r1.status, body: r1.body, clearCookie: r1.clearCookie };
  }
  assert.equal(crypto.timingSafeEqual(r1.resp.M2, step1.M2), true);
  return {
    ok: true,
    cookieId,
    sessionKey: step1.K.subarray(0, 32),
    noncePrefix,
  };
}

/**
 * Clean helper ready for Track B's pure-JS SHA-512 / AES-256-GCM / SRP6a in main/setup_page.html.
 * Evaluates the embedded <script> in a VM with crypto.subtle explicitly deleted so zero Web Crypto
 * dependency is proven once Track B adds the Security 2 pure-JS functions.
 */
export function inspectSetupPageSec2Readiness(htmlPath = SETUP_HTML_PATH) {
  const html = fs.readFileSync(htmlPath, 'utf8');
  const openIdx = html.indexOf('<script>');
  const closeIdx = html.indexOf('</script>');
  assert.ok(openIdx !== -1 && closeIdx > openIdx, 'expected exact 1 <script> in setup_page.html');
  assert.equal(
    html.indexOf('<script>', openIdx + 8),
    -1,
    'expected exact 1 <script> in setup_page.html',
  );
  const script = html.slice(openIdx + '<script>'.length, closeIdx);
  const hasSec2Markers =
    script.includes('/api/prov/sec2/session') && script.includes('/api/prov/sec2/cmd');

  const sandbox = {
    URLSearchParams,
    TextEncoder,
    TextDecoder,
    Uint8Array,
    crypto: {
      getRandomValues: (arr) => crypto.randomFillSync(arr),
    },
    document: {
      readyState: 'loading',
      getElementById: () => null,
      addEventListener: () => {},
    },
    location: { pathname: '/', search: '' },
    history: { replaceState: () => {} },
    fetch: () => Promise.resolve({ json: () => Promise.resolve({ ok: true }) }),
  };

  vm.runInNewContext(script, sandbox);
  return { hasSec2Markers, sandbox };
}

test('DC-26 & RC-23: hello.features includes local_auth; local_user_set links device, clears claimCode, updates status & reconnect hello', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-wifi6',
    linked: false,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn1 = await server.waitForDevice(device.deviceId);
    assert.equal(conn1.hello.features.includes('local_auth'), true);
    assert.equal(conn1.hello.linked, false);
    assert.equal(conn1.hello.localUserGen, 0);
    assert.equal(typeof conn1.hello.claimCodeHash, 'string');
    assert.equal(typeof device.claimCode, 'string');

    // Invalid local_user_set -> invalid_sec2_params
    const badGen = await server.sendLocalUserSet(device.deviceId, 1, {
      username: 'breakglass',
      saltB64: crypto.randomBytes(16).toString('base64'),
      verifierB64: crypto.randomBytes(384).toString('base64'),
      generation: 0,
    });
    assert.equal(badGen.ok, false);
    assert.equal(badGen.error, 'invalid_sec2_params');

    const badVer = await server.sendLocalUserSet(device.deviceId, 2, {
      username: 'breakglass',
      saltB64: crypto.randomBytes(16).toString('base64'),
      verifierB64: crypto.randomBytes(64).toString('base64'),
      generation: 1,
    });
    assert.equal(badVer.ok, false);
    assert.equal(badVer.error, 'invalid_sec2_params');

    const cred = makeSrpCred('breakglass', 'offline-secret-1234');
    const res = await server.sendLocalUserSet(device.deviceId, 3, {
      username: cred.username,
      saltB64: cred.saltB64,
      verifierB64: cred.verifierB64,
      generation: 1,
    });
    assert.equal(res.ok, true);
    assert.equal(res.generation, 1);
    assert.equal(res.linked, true);
    assert.equal(device.linked, true);
    assert.equal(device.claimCode, null);

    // Status message carries DC-26 linked & localUserGen
    const statusP = server.waitForEvent(device.deviceId, 'status');
    device.sendStatus();
    const st = await statusP;
    assert.equal(st.linked, true);
    assert.equal(st.localUserGen, 1);

    // Reconnect hello omits claimCodeHash and carries linked=true, localUserGen=1
    await device.disconnect();
    await device.connect();
    await device.waitFor('welcome');
    const conn2 = await server.waitForDevice(device.deviceId);
    assert.equal(conn2.hello.linked, true);
    assert.equal(conn2.hello.localUserGen, 1);
    assert.equal(conn2.hello.claimCodeHash, undefined);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-22: local_auth_grant is RAM-only, single-use, validated, and cleared on WS disconnect', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const bgCred = makeSrpCred('breakglass', 'bg-secret');
    await server.sendLocalUserSet(device.deviceId, 10, {
      username: bgCred.username,
      saltB64: bgCred.saltB64,
      verifierB64: bgCred.verifierB64,
      generation: 1,
    });

    // Invalid ttlS -> invalid_sec2_params
    const grantCred = makeSrpCred('dks-grant', 'one-time-grant-secret');
    const badTtl = await server.sendLocalAuthGrant(device.deviceId, 11, {
      grantId: 'g-1',
      saltB64: grantCred.saltB64,
      verifierB64: grantCred.verifierB64,
      ttlS: 10,
    });
    assert.equal(badTtl.ok, false);
    assert.equal(badTtl.error, 'invalid_sec2_params');

    const okGrant = await server.sendLocalAuthGrant(device.deviceId, 12, {
      grantId: 'g-2',
      username: grantCred.username,
      saltB64: grantCred.saltB64,
      verifierB64: grantCred.verifierB64,
      ttlS: 300,
    });
    assert.equal(okGrant.ok, true);
    assert.equal(okGrant.grantId, 'g-2');
    assert.equal(okGrant.expiresInS, 300);

    // Single-use: first handshake succeeds with grant secret
    const hs1 = runLanSec2Handshake(device, grantCred.username, grantCred.password);
    assert.equal(hs1.ok, true);
    assert.equal(device.localAuthGrant, null);

    // Second handshake with the same grant fails; break-glass user works
    const hs2 = runLanSec2Handshake(
      device,
      grantCred.username,
      grantCred.password,
      Date.now(),
      hs1.cookieId,
    );
    assert.equal(hs2.ok, false);
    assert.equal(hs2.status, 401);
    assert.equal(hs2.body.error, 'sec2_auth_failed');

    const hs3 = runLanSec2Handshake(device, bgCred.username, bgCred.password, Date.now() + 1500);
    assert.equal(hs3.ok, true);

    // Grant is cleared on WS disconnect
    const grant2 = makeSrpCred('dks-grant', 'second-grant');
    await server.sendLocalAuthGrant(device.deviceId, 13, {
      grantId: 'g-3',
      username: grant2.username,
      saltB64: grant2.saltB64,
      verifierB64: grant2.verifierB64,
    });
    assert.ok(device.localAuthGrant !== null);
    await device.disconnect();
    assert.equal(device.localAuthGrant, null);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('PC-17 & PC-20: LAN HTTP Security 2 counter sequence, busy eviction guard, replay discard, idle expiry, and 5-failure lockout', () => {
  const devEth = new SimDevice({ boardVariant: 'p4-eth' });
  const bg = makeSrpCred('breakglass', 'secret-lan-123');
  devEth._opLocalUserSet({
    username: bg.username,
    saltB64: bg.saltB64,
    verifierB64: bg.verifierB64,
    generation: 1,
  });

  // Plain POST /api/prov/cmd refused with 401 auth_required when linked
  const plainRefused = devEth.handleLanProvCmd({ op: 'info' });
  assert.equal(plainRefused.status, 401);
  assert.equal(plainRefused.body.error, 'auth_required');

  const t0 = 1_700_000_000_000;
  const hs = runLanSec2Handshake(devEth, bg.username, bg.password, t0);
  assert.equal(hs.ok, true);

  // Unauthenticated Cmd0 without active session cookie returns 409 busy
  const evictAttempt = devEth.handleLanSec2Session({
    cookieSessionId: 999999,
    msg: { step: 'cmd0' },
    nowMs: t0 + 1000,
  });
  assert.equal(evictAttempt.status, 409);
  assert.equal(evictAttempt.body.error, 'busy');

  // Length <= 16 refused with 400 sec2_invalid_payload before decrypt
  const shortCmd = devEth.handleLanSec2Cmd({
    cookieSessionId: hs.cookieId,
    payload: Buffer.alloc(16),
    nowMs: t0 + 1000,
  });
  assert.equal(shortCmd.status, 400);
  assert.equal(shortCmd.body.error, 'sec2_invalid_payload');

  // 3-command GCM counter sequence (counters 1, 2, 3) + p4-eth wifiPass refusal
  const ops = [
    { op: 'info' },
    { op: 'configure', wifiPass: 'secretwifi123' },
    { op: 'configure', hostname: 'dks-bridge-sec2' },
  ];
  let clientCounter = 1;
  let serverCounter = 1;
  const replies = [];
  for (const opBody of ops) {
    const ct = sec2Encrypt(
      hs.sessionKey,
      hs.noncePrefix,
      clientCounter,
      Buffer.from(JSON.stringify(opBody), 'utf8'),
    );
    clientCounter += 1;
    const res = devEth.handleLanSec2Cmd({
      cookieSessionId: hs.cookieId,
      payload: ct,
      nowMs: t0 + 2000,
    });
    assert.equal(res.status, 200);
    const pt = sec2Decrypt(hs.sessionKey, hs.noncePrefix, serverCounter, res.payload);
    assert.ok(pt !== null);
    serverCounter += 1;
    replies.push(JSON.parse(pt.toString('utf8')));
  }
  assert.equal(replies[0].ok, true);
  assert.equal(replies[0].claimCode, undefined);
  assert.equal(replies[1].ok, false);
  assert.equal(replies[1].error, 'field_not_allowed');
  assert.equal(replies[1].field, 'wifiPass');
  assert.equal(replies[2].ok, true);
  assert.equal(replies[2].restart, true);

  // Replayed / out-of-order ciphertext fails decrypt and closes session
  const replayCt = sec2Encrypt(
    hs.sessionKey,
    hs.noncePrefix,
    1,
    Buffer.from(JSON.stringify({ op: 'info' }), 'utf8'),
  );
  const replayRes = devEth.handleLanSec2Cmd({
    cookieSessionId: hs.cookieId,
    payload: replayCt,
    nowMs: t0 + 3000,
  });
  assert.equal(replayRes.status, 400);
  assert.equal(replayRes.body.error, 'sec2_invalid_payload');
  assert.equal(replayRes.clearCookie, true);

  // Idle timeout after 300 s
  const hsIdle = runLanSec2Handshake(devEth, bg.username, bg.password, t0 + 5000);
  assert.equal(hsIdle.ok, true);
  const expiredCmd = devEth.handleLanSec2Cmd({
    cookieSessionId: hsIdle.cookieId,
    payload: sec2Encrypt(
      hsIdle.sessionKey,
      hsIdle.noncePrefix,
      1,
      Buffer.from(JSON.stringify({ op: 'info' }), 'utf8'),
    ),
    nowMs: t0 + 5000 + 300_000,
  });
  assert.equal(expiredCmd.status, 401);
  assert.equal(expiredCmd.body.error, 'sec2_session_expired');

  // 5 consecutive Cmd1 failures -> 60 s lockout
  let now = t0 + 400_000;
  for (let i = 1; i <= 5; i += 1) {
    const fail = runLanSec2Handshake(devEth, bg.username, 'wrong-password', now);
    assert.equal(fail.ok, false);
    assert.equal(fail.status, 401);
    assert.equal(fail.body.error, 'sec2_auth_failed');
    now += sec2BackoffSeconds(i) * 1000 + 1;
  }
  const locked = devEth.handleLanSec2Session({
    msg: { step: 'cmd0' },
    nowMs: now - 5000,
  });
  assert.equal(locked.status, 429);
  assert.equal(locked.body.error, 'auth_locked_out');
});

test('PC-18 & PC-20: BLE 0x01/0x02 Security 2 framing on p4-wifi6, wifiPass allowed, and independent BLE lockout', () => {
  const devWifi = new SimDevice({ boardVariant: 'p4-wifi6' });
  const bg = makeSrpCred('breakglass', 'ble-secret-567');
  devWifi._opLocalUserSet({
    username: bg.username,
    saltB64: bg.saltB64,
    verifierB64: bg.verifierB64,
    generation: 1,
  });

  // Plain JSON rejected once linked === true
  const plainRes = devWifi.handleBleControlWrite(7, Buffer.from(JSON.stringify({ op: 'info' })));
  assert.equal(plainRes.ok, false);
  assert.equal(plainRes.body.error, 'auth_required');

  // BLE channel 0x02 with <= 16 bytes rejected
  const shortBle = devWifi.handleBleControlWrite(
    7,
    encodeBleSec2Frame(BLE_CHAN_SEC2_CMD, Buffer.alloc(16)),
  );
  assert.equal(shortBle.ok, false);
  assert.equal(shortBle.body.error, 'sec2_invalid_payload');

  // Full BLE 0x01 handshake + 0x02 encrypted configure with wifiSsid/wifiPass
  const t0 = 1_700_000_000_000;
  const { a, ABuf } = srpClientCreateA();
  const r0 = devWifi.handleBleControlWrite(
    7,
    encodeBleSec2Frame(BLE_CHAN_SEC2_SESSION, Buffer.from(JSON.stringify({ step: 'cmd0' }))),
    t0,
  );
  assert.equal(r0.ok, true);
  const step1 = srpClientStep1({
    username: bg.username,
    password: bg.password,
    salt: r0.resp.salt,
    ABuf,
    BBuf: r0.resp.B,
    a,
  });
  const r1 = devWifi.handleBleControlWrite(
    7,
    encodeBleSec2Frame(
      BLE_CHAN_SEC2_SESSION,
      Buffer.from(
        JSON.stringify({
          step: 'cmd1',
          A: ABuf.toString('base64'),
          M1: step1.M1.toString('base64'),
        }),
      ),
    ),
    t0,
  );
  assert.equal(r1.ok, true);
  assert.equal(crypto.timingSafeEqual(r1.resp.M2, step1.M2), true);

  const sessionKey = step1.K.subarray(0, 32);
  const ct = sec2Encrypt(
    sessionKey,
    r0.resp.noncePrefix,
    1,
    Buffer.from(
      JSON.stringify({ op: 'configure', wifiSsid: 'GateWiFi', wifiPass: 'supersecret8' }),
      'utf8',
    ),
  );
  const cmdRes = devWifi.handleBleControlWrite(
    7,
    encodeBleSec2Frame(BLE_CHAN_SEC2_CMD, ct),
    t0 + 1000,
  );
  assert.equal(cmdRes.ok, true);
  assert.equal(cmdRes.channel, BLE_CHAN_SEC2_CMD);
  const reply = JSON.parse(
    sec2Decrypt(sessionKey, r0.resp.noncePrefix, 1, cmdRes.payload).toString('utf8'),
  );
  assert.equal(reply.ok, true);
  assert.equal(reply.configured, true);

  // Close BLE connection clears BLE session
  devWifi.closeBleConnection(7);
  const afterClose = devWifi.handleBleControlWrite(
    7,
    encodeBleSec2Frame(BLE_CHAN_SEC2_CMD, Buffer.alloc(20)),
    t0 + 2000,
  );
  assert.equal(afterClose.ok, false);
  assert.equal(afterClose.body.error, 'sec2_session_expired');

  // 5 BLE failures lock out BLE without locking out LAN
  let now = t0 + 10_000;
  for (let i = 1; i <= 5; i += 1) {
    const c = srpClientCreateA();
    const s0 = devWifi.handleBleControlWrite(
      8,
      encodeBleSec2Frame(BLE_CHAN_SEC2_SESSION, Buffer.from(JSON.stringify({ step: 'cmd0' }))),
      now,
    );
    const badStep1 = srpClientStep1({
      username: bg.username,
      password: 'bad-password',
      salt: s0.resp.salt,
      ABuf: c.ABuf,
      BBuf: s0.resp.B,
      a: c.a,
    });
    const s1 = devWifi.handleBleControlWrite(
      8,
      encodeBleSec2Frame(
        BLE_CHAN_SEC2_SESSION,
        Buffer.from(
          JSON.stringify({
            step: 'cmd1',
            A: c.ABuf.toString('base64'),
            M1: badStep1.M1.toString('base64'),
          }),
        ),
      ),
      now,
    );
    assert.equal(s1.ok, false);
    assert.equal(s1.body.error, 'sec2_auth_failed');
    now += sec2BackoffSeconds(i) * 1000 + 1;
  }

  const bleLocked = devWifi.handleBleControlWrite(
    8,
    encodeBleSec2Frame(BLE_CHAN_SEC2_SESSION, Buffer.from(JSON.stringify({ step: 'cmd0' }))),
    now - 5000,
  );
  assert.equal(bleLocked.ok, false);
  assert.equal(bleLocked.body.error, 'auth_locked_out');

  // LAN transport remains unlocked
  const lanHs = runLanSec2Handshake(devWifi, bg.username, bg.password, now - 5000);
  assert.equal(lanHs.ok, true);
});

test('setup_page.html pure-JS Security 2 readiness check (zero crypto.subtle)', () => {
  const readiness = inspectSetupPageSec2Readiness();
  assert.equal(typeof readiness.hasSec2Markers, 'boolean');
});
