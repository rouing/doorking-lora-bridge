import assert from 'node:assert/strict';
import { test } from 'node:test';
import { SimDevice } from '../sim-device.mjs';
import { SimServer } from '../sim-server.mjs';

test('happy path: p4-eth unlinked auth -> welcome -> hello with claimCodeHash', async () => {
  const server = new SimServer();
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    keySource: 'nvs_sw',
    linked: false,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);

    assert.equal(conn.authenticated, true);
    assert.equal(conn.hello.boardVariant, 'p4-eth');
    assert.equal(conn.hello.board, 'waveshare-esp32-p4-poe-eth');
    assert.equal(conn.hello.keySource, 'nvs_sw');
    assert.equal(conn.hello.serialBaud, 19200);
    assert.equal(conn.hello.linked, false);
    assert.equal(conn.hello.claimCodeHash, device.getClaimCodeHash());
    assert.equal(conn.hello.features.includes('wifi'), false);
    assert.equal(conn.hello.features.includes('ble'), false);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('p4-wifi6 linked mode: wifi/ble/hw_ecdsa features and claimCodeHash omitted', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-wifi6',
    keySource: 'ecdsa_efuse',
    linked: true,
    localUserGen: 2,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);

    assert.equal(conn.hello.boardVariant, 'p4-wifi6');
    assert.equal(conn.hello.board, 'waveshare-esp32-p4-nano-wifi6-db');
    assert.equal(conn.hello.keySource, 'ecdsa_efuse');
    assert.equal(conn.hello.linked, true);
    assert.equal(conn.hello.claimCodeHash, undefined);
    assert.equal(conn.hello.features.includes('wifi'), true);
    assert.equal(conn.hello.features.includes('ble'), true);
    assert.equal(conn.hello.features.includes('hw_ecdsa'), true);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('coalesce101AndChallenge: HTTP 101 and WS challenge in one raw tlsSocket.write()', async () => {
  const server = new SimServer({ coalesce101AndChallenge: true });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);
    assert.equal(conn.authenticated, true);
    assert.equal(device.challengeCount, 1);
    assert.equal(conn.hello.type, 'hello');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('redirect302: HTTP 302 triggers 1800 s backoff', async () => {
  const server = new SimServer({ redirect302: true });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
  });

  try {
    await device.connect();
    const status = await device.waitFor('unexpected-response');
    assert.equal(status, 302);
    assert.equal(device.lastBackoffS, 1800);
  } finally {
    await server.close();
  }
});

for (const [code, expectedBackoff] of [
  [1013, 60],
  [4003, 3600],
  [4004, 300],
]) {
  test(`closeCode ${code}: device observes close code and ${expectedBackoff}s backoff`, async () => {
    const server = new SimServer({ closeCode: code, closeAfter: 'hello' });
    const info = await server.listen();
    const device = new SimDevice({
      url: info.url,
      connectHost: info.host,
      connectPort: info.port,
      ca: info.certPem,
    });

    try {
      await device.connect();
      const closedCode = await device.waitFor('close');
      assert.equal(closedCode, code);
      assert.equal(device.lastBackoffS, expectedBackoff);
    } finally {
      await server.close();
    }
  });
}

test('credit flow and uint32 session ID 2^32 - 1 (4294967295)', async () => {
  const server = new SimServer({ creditWindow: 2048 });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
  });

  const maxUint32SessionId = 4294967295;
  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);

    const ackOpenP = server.waitForEvent(device.deviceId, 'session_ack');
    server.openSession(device.deviceId, maxUint32SessionId);
    const ackOpen = await ackOpenP;
    assert.equal(ackOpen.id, maxUint32SessionId);
    assert.equal(ackOpen.state, 'open');

    // Send 5000 bytes (> 2048 creditWindow) to exercise credit pacing
    const payload = Buffer.alloc(5000, 0x41);
    await server.sendBinaryWithCredits(device.deviceId, payload);

    // Wait until all 5000 bytes are acknowledged via credits
    const start = Date.now();
    while (conn.lastCreditWritten < 5000 && Date.now() - start < 3000) {
      await new Promise((r) => setTimeout(r, 15));
    }
    assert.equal(conn.lastCreditWritten, 5000);
    assert.equal(Buffer.concat(device.receivedBinary).length, 5000);

    const ackCloseP = server.waitForEvent(device.deviceId, 'session_ack');
    server.closeSession(device.deviceId, maxUint32SessionId);
    const ackClose = await ackCloseP;
    assert.equal(ackClose.id, maxUint32SessionId);
    assert.equal(ackClose.state, 'closed');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('expired TLS certificate is rejected when rejectUnauthorized is true', async () => {
  const server = new SimServer({ certMode: 'expired' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    rejectUnauthorized: true,
  });

  try {
    await assert.rejects(() => device.connect(), /CERT_HAS_EXPIRED|expired/i);
  } finally {
    await server.close();
  }
});
