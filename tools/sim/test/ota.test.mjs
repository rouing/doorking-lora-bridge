import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import { test } from 'node:test';
import { buildSimOtaImage } from '../protocol.mjs';
import { SimDevice } from '../sim-device.mjs';
import { SimServer } from '../sim-server.mjs';

function sha256Hex(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

test('DC-25 & RC-24..RC-26: happy path OTA download, progress frames, and ota_result ok:true', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);
    assert.equal(conn.hello.features.includes('ota'), true);

    const image = buildSimOtaImage({
      boardVariant: 'p4-eth',
      version: '1.10.0',
      payloadSize: 16384,
    });
    const sha256 = sha256Hex(image);
    const otaToken = 'tok_happy_0123456789abcdef';
    server.registerOtaRelease({
      releaseId: 'rel_1_10_0_eth',
      boardVariant: 'p4-eth',
      version: '1.10.0',
      data: image,
      sha256,
      otaToken,
      chunkSize: 2048,
      chunkDelayMs: 5,
    });

    const resultPromise = server.waitForEvent(device.deviceId, 'ota_result');
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_1_10_0_eth',
      version: '1.10.0',
      boardVariant: 'p4-eth',
      sha256,
      size: image.length,
      otaToken,
      pqSig: null,
    });
    assert.equal(startRes.ok, true);
    assert.equal(startRes.accepted, true);
    assert.equal(startRes.releaseId, 'rel_1_10_0_eth');

    const otaResult = await resultPromise;
    assert.equal(otaResult.type, 'ota_result');
    assert.equal(otaResult.releaseId, 'rel_1_10_0_eth');
    assert.equal(otaResult.ok, true);
    assert.equal(otaResult.version, '1.10.0');

    assert.ok(conn.otaProgress.length >= 2);
    const lastProgress = conn.otaProgress[conn.otaProgress.length - 1];
    assert.equal(lastProgress.releaseId, 'rel_1_10_0_eth');
    assert.equal(lastProgress.bytesWritten, image.length);
    assert.equal(lastProgress.totalBytes, image.length);
    assert.equal(lastProgress.percent, 100);

    assert.equal(server.otaRequests.length, 1);
    assert.equal(server.otaRequests[0].auth, `Bearer ${otaToken}`);

    const statusRes = await server.requestAdmin(device.deviceId, 2, 'ota_status');
    assert.equal(statusRes.ok, true);
    assert.equal(statusRes.state, 'idle');
    assert.equal(statusRes.lastResult, 'ok');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('DC-25: 302 redirect on OTA endpoint returns ota_redirect_refused with 0 requests to redirect target', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const image = buildSimOtaImage({ boardVariant: 'p4-eth', payloadSize: 4096 });
    const sha256 = sha256Hex(image);
    const otaToken = 'tok_redir_0123456789abcdef';
    server.registerOtaRelease({
      releaseId: 'rel_redirect',
      boardVariant: 'p4-eth',
      version: '1.10.0',
      data: image,
      sha256,
      otaToken,
      redirectTo: `https://${info.host}:${info.port}/redirect-target/fw.bin`,
    });

    const resultPromise = server.waitForEvent(device.deviceId, 'ota_result');
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_redirect',
      version: '1.10.0',
      boardVariant: 'p4-eth',
      sha256,
      size: image.length,
      otaToken,
    });
    assert.equal(startRes.ok, true);

    const otaResult = await resultPromise;
    assert.equal(otaResult.ok, false);
    assert.equal(otaResult.error, 'ota_redirect_refused');
    assert.equal(server.otaRequests.length, 1);
    assert.equal(server.redirectTargetHits, 0);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('DC-25: wrong SHA-256 returns ota_sha256_mismatch', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-wifi6',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const image = buildSimOtaImage({ boardVariant: 'p4-wifi6', payloadSize: 4096 });
    const wrongSha = '0'.repeat(64);
    const otaToken = 'tok_badsha_0123456789abcdef';
    server.registerOtaRelease({
      releaseId: 'rel_bad_sha',
      boardVariant: 'p4-wifi6',
      version: '1.10.0',
      data: image,
      sha256: wrongSha,
      otaToken,
    });

    const resultPromise = server.waitForEvent(device.deviceId, 'ota_result');
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_bad_sha',
      version: '1.10.0',
      boardVariant: 'p4-wifi6',
      sha256: wrongSha,
      size: image.length,
      otaToken,
    });
    assert.equal(startRes.ok, true);

    const otaResult = await resultPromise;
    assert.equal(otaResult.ok, false);
    assert.equal(otaResult.error, 'ota_sha256_mismatch');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-24 & RC-26: wrong boardVariant returns ota_variant_mismatch before any GET', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const image = buildSimOtaImage({ boardVariant: 'p4-wifi6', payloadSize: 4096 });
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_wrong_variant',
      version: '1.10.0',
      boardVariant: 'p4-wifi6',
      sha256: sha256Hex(image),
      size: image.length,
      otaToken: 'tok_wrong_var_0123456789',
    });

    assert.equal(startRes.ok, false);
    assert.equal(startRes.error, 'ota_variant_mismatch');
    assert.equal(server.otaRequests.length, 0);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-24: missing boardVariant returns invalid_field before any GET', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const image = buildSimOtaImage({ boardVariant: 'p4-eth', payloadSize: 4096 });
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_missing_variant',
      version: '1.10.0',
      sha256: sha256Hex(image),
      size: image.length,
      otaToken: 'tok_missing_var_0123456789',
    });

    assert.equal(startRes.ok, false);
    assert.equal(startRes.error, 'invalid_field');
    assert.equal(startRes.field, 'boardVariant');
    assert.equal(server.otaRequests.length, 0);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-26: correctly labelled ota_start serving other variant project_name at offset 80 fails ota_variant_mismatch before esp_ota_begin', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const mislabelledBinary = buildSimOtaImage({
      boardVariant: 'p4-wifi6',
      version: '1.10.0',
      payloadSize: 4096,
    });
    const sha256 = sha256Hex(mislabelledBinary);
    const otaToken = 'tok_hdr_mismatch_0123456789';
    server.registerOtaRelease({
      releaseId: 'rel_spoofed_hdr',
      boardVariant: 'p4-eth',
      version: '1.10.0',
      data: mislabelledBinary,
      sha256,
      otaToken,
    });

    const resultPromise = server.waitForEvent(device.deviceId, 'ota_result');
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_spoofed_hdr',
      version: '1.10.0',
      boardVariant: 'p4-eth',
      sha256,
      size: mislabelledBinary.length,
      otaToken,
    });
    assert.equal(startRes.ok, true);

    const otaResult = await resultPromise;
    assert.equal(otaResult.ok, false);
    assert.equal(otaResult.error, 'ota_variant_mismatch');
    assert.equal(device.ota.espOtaBeginCalled, false);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-26: body delivered in 100-byte chunks still passes the 288-byte header check', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-wifi6',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const image = buildSimOtaImage({
      boardVariant: 'p4-wifi6',
      version: '1.10.0',
      payloadSize: 1024,
    });
    const sha256 = sha256Hex(image);
    const otaToken = 'tok_chunk100_0123456789';
    server.registerOtaRelease({
      releaseId: 'rel_chunk_100',
      boardVariant: 'p4-wifi6',
      version: '1.10.0',
      data: image,
      sha256,
      otaToken,
      chunkSize: 100,
      chunkDelayMs: 2,
    });

    const resultPromise = server.waitForEvent(device.deviceId, 'ota_result');
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_chunk_100',
      version: '1.10.0',
      boardVariant: 'p4-wifi6',
      sha256,
      size: image.length,
      otaToken,
    });
    assert.equal(startRes.ok, true);

    const otaResult = await resultPromise;
    assert.equal(otaResult.ok, true);
    assert.equal(device.ota.espOtaBeginCalled, true);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-25: ota_abort mid-download cancels transfer and emits ota_result ok:false', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const image = buildSimOtaImage({
      boardVariant: 'p4-eth',
      version: '1.10.0',
      payloadSize: 32768,
    });
    const sha256 = sha256Hex(image);
    const otaToken = 'tok_abort_0123456789abcdef';
    server.registerOtaRelease({
      releaseId: 'rel_abort_mid',
      boardVariant: 'p4-eth',
      version: '1.10.0',
      data: image,
      sha256,
      otaToken,
      chunkSize: 1024,
      chunkDelayMs: 20,
    });

    const progressPromise = server.waitForEvent(device.deviceId, 'ota_progress');
    const resultPromise = server.waitForEvent(device.deviceId, 'ota_result');
    const startRes = await server.requestAdmin(device.deviceId, 1, 'ota_start', {
      releaseId: 'rel_abort_mid',
      version: '1.10.0',
      boardVariant: 'p4-eth',
      sha256,
      size: image.length,
      otaToken,
    });
    assert.equal(startRes.ok, true);

    await progressPromise;
    const abortRes = await server.requestAdmin(device.deviceId, 2, 'ota_abort', {
      releaseId: 'rel_abort_mid',
    });
    assert.equal(abortRes.ok, true);
    assert.equal(abortRes.aborted, true);

    const otaResult = await resultPromise;
    assert.equal(otaResult.ok, false);
    assert.equal(otaResult.releaseId, 'rel_abort_mid');
    assert.equal(otaResult.error, 'ota_aborted');
  } finally {
    await device.disconnect();
    await server.close();
  }
});
