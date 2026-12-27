import assert from 'node:assert/strict';
import { test } from 'node:test';
import { isValidAtCommand } from '../protocol.mjs';
import { SimDevice } from '../sim-device.mjs';
import { SimServer } from '../sim-server.mjs';

test('RC-6 & DC-21: hello.features includes admin and status_get returns full RC-6 fields', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-wifi6',
    serialReady: false,
    keySource: 'ecdsa_efuse',
    flashEncryptionEnabled: true,
    nvsEncrypted: true,
    linked: true,
    lastChange: 'committed',
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);
    assert.equal(conn.hello.features.includes('admin'), true);
    assert.equal(conn.hello.features.filter((feature) => feature === 'serverHost').length, 1);

    const res = await server.requestAdmin(device.deviceId, 1, 'status_get');
    assert.equal(res.type, 'admin_result');
    assert.equal(res.id, 1);
    assert.equal(res.ok, true);
    assert.equal(res.boardVariant, 'p4-wifi6');
    assert.equal(res.chipRev, '3.0');
    assert.equal(res.keySource, 'ecdsa_efuse');
    assert.equal(res.features.includes('admin'), true);
    assert.equal(res.features.includes('serverHost'), true);
    assert.equal(res.server.host, new URL(info.url).host);
    assert.equal(res.server.url, undefined);
    assert.equal(res.flashEncryptionEnabled, true);
    assert.equal(res.nvsEncrypted, true);
    assert.equal(res.config.lastChange, 'committed');
    assert.equal(res.config.linked, true);
    assert.equal(res.clock.floorSet, true);
    assert.equal(typeof res.clock.lastServerTimeAt, 'number');
    assert.ok(res.clock.lastServerTimeAt > 0);
    assert.equal(res.serial.baud, 19200);
    assert.equal(res.serial.usbVid, null);
    assert.equal(res.serial.usbPid, null);
    assert.equal(typeof res.network.wifiSsid, 'string');
    assert.equal(typeof res.heap.internalFree, 'number');
    assert.equal(typeof res.stacks.admin, 'number');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-5 & RC-7: config_get and config_set (unchanged vs 300s trial vs invalid_field)', async () => {
  const server = new SimServer({ initialState: 'unassigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    boardVariant: 'p4-eth',
    hostname: 'dks-bridge-1234',
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const cfg = await server.requestAdmin(device.deviceId, 10, 'config_get');
    assert.equal(cfg.ok, true);
    assert.equal(cfg.hostname, 'dks-bridge-1234');
    const host = new URL(info.url).host;
    assert.equal(cfg.serverHost, host);
    assert.equal(cfg.serverUrl, undefined);
    assert.equal(cfg.wifiSsid, undefined);
    assert.equal(cfg.wifiPassSet, undefined);

    const unchanged = await server.requestAdmin(device.deviceId, 11, 'config_set', {
      hostname: 'dks-bridge-1234',
      serverHost: host,
    });
    assert.equal(unchanged.ok, true);
    assert.equal(unchanged.restarting, false);
    assert.equal(unchanged.trial, false);
    assert.equal(unchanged.trialSeconds, undefined);

    const bad = await server.requestAdmin(device.deviceId, 12, 'config_set', {
      serverHost: 'wss://bridge.example.test/api/bridge/v1',
    });
    assert.equal(bad.ok, false);
    assert.equal(bad.error, 'invalid_field');
    assert.equal(bad.field, 'serverHost');

    const changed = await server.requestAdmin(device.deviceId, 13, 'config_set', {
      serverHost: 'next.example.test:443',
      hostname: 'dks-bridge-new',
      ethUseStatic: true,
      ethIp: '192.0.2.55',
    });
    assert.equal(changed.ok, true);
    assert.equal(changed.restarting, true);
    assert.equal(changed.trial, true);
    assert.equal(changed.trialSeconds, 300);

    const after = await server.requestAdmin(device.deviceId, 14, 'status_get');
    assert.equal(after.config.lastChange, 'committed');
    assert.equal(after.server.host, 'next.example.test:443');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-5, RC-9, RC-10: radio_at, radio_recover, and radio error cases', async () => {
  const server = new SimServer({ initialState: 'assigned' });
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
    await server.waitForDevice(device.deviceId);

    const okAt = await server.requestAdmin(device.deviceId, 20, 'radio_at', {
      commands: ['AT+VER', 'AT+SF=9', 'AT+BAUD?', 'AT+COMM="8N1"'],
    });
    assert.equal(okAt.ok, true);
    assert.equal(okAt.entered, true);
    assert.equal(okAt.exitConfirmed, true);
    assert.equal(okAt.radio, 'ok');
    assert.equal(okAt.results.length, 4);
    assert.equal(okAt.results[0].command, 'AT+VER');

    const rejAt = await server.requestAdmin(device.deviceId, 21, 'radio_at', {
      commands: ['AT+VER', 'AT+BAUD=9600'],
    });
    assert.equal(rejAt.ok, false);
    assert.equal(rejAt.error, 'radio_command_rejected');
    assert.equal(rejAt.index, 1);

    assert.equal(isValidAtCommand('AT+NETID=255'), true);
    assert.equal(isValidAtCommand('AT+NETID=256'), false);
    assert.equal(isValidAtCommand('AT+KEY=0'), true);
    assert.equal(isValidAtCommand('AT+KEY=00'), false);
    assert.equal(isValidAtCommand('AT+KEY=1'), false);
    assert.equal(isValidAtCommand('AT+NETID=01'), false);
    assert.equal(isValidAtCommand('AT+TXCH=81'), true);
    assert.equal(isValidAtCommand('AT+TXCH=82'), false);
    assert.equal(isValidAtCommand('AT+RXCH=81'), true);
    assert.equal(isValidAtCommand('AT+RXCH=82'), false);
    assert.equal(isValidAtCommand('AT+ADDR=65535'), true);

    const fiveVer = await server.requestAdmin(device.deviceId, 25, 'radio_at', {
      commands: ['AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+VER'],
    });
    assert.equal(fiveVer.ok, true);

    const sixVer = await server.requestAdmin(device.deviceId, 26, 'radio_at', {
      commands: ['AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+VER'],
    });
    assert.equal(sixVer.ok, false);
    assert.equal(sixVer.error, 'radio_command_rejected');
    assert.equal(sixVer.index, 5);

    const fiveVerOneStd = await server.requestAdmin(device.deviceId, 27, 'radio_at', {
      commands: ['AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+SF?'],
    });
    assert.equal(fiveVerOneStd.ok, false);
    assert.equal(fiveVerOneStd.error, 'radio_command_rejected');
    assert.equal(fiveVerOneStd.index, 5);

    const fourVerTwoStd = await server.requestAdmin(device.deviceId, 28, 'radio_at', {
      commands: ['AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+SF?', 'AT+SF?'],
    });
    assert.equal(fourVerTwoStd.ok, true);

    const fourVerThreeStd = await server.requestAdmin(device.deviceId, 29, 'radio_at', {
      commands: ['AT+VER', 'AT+VER', 'AT+VER', 'AT+VER', 'AT+SF?', 'AT+SF?', 'AT+SF?'],
    });
    assert.equal(fourVerThreeStd.ok, false);
    assert.equal(fourVerThreeStd.error, 'radio_command_rejected');
    assert.equal(fourVerThreeStd.index, 6);

    device.radioFailureMode = 'no_entry_reply';
    const failAt = await server.requestAdmin(device.deviceId, 22, 'radio_at', {
      commands: ['AT+VER'],
    });
    assert.equal(failAt.ok, false);
    assert.equal(failAt.error, 'radio_no_entry_reply');
    assert.equal(failAt.radio, 'unknown');

    device.radioFailureMode = null;
    const rec = await server.requestAdmin(device.deviceId, 23, 'radio_recover');
    assert.equal(rec.ok, true);
    assert.equal(rec.entered, true);
    assert.equal(rec.exitConfirmed, true);
    assert.equal(rec.radio, 'ok');

    device.radioProfileVerified = false;
    const unverified = await server.requestAdmin(device.deviceId, 24, 'radio_recover');
    assert.equal(unverified.ok, false);
    assert.equal(unverified.error, 'radio_profile_unverified');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-5, RC-11, RC-12, RC-13: restart, logs_get paging/lost, and unknown_op', async () => {
  const server = new SimServer({ initialState: 'assigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    logBaseSeq: 100,
    logText: 'line1\nline2\nline3\n',
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const p1 = await server.requestAdmin(device.deviceId, 30, 'logs_get', {
      since: 0,
      max: 6,
    });
    assert.equal(p1.ok, true);
    assert.equal(p1.since, 0);
    assert.equal(p1.lost, true);
    assert.equal(p1.text, 'line1\n');
    assert.equal(p1.next, 106);

    const p2 = await server.requestAdmin(device.deviceId, 31, 'logs_get', {
      since: p1.next,
      max: 64,
    });
    assert.equal(p2.ok, true);
    assert.equal(p2.lost, false);
    assert.equal(p2.text, 'line2\nline3\n');
    assert.equal(p2.next, 118);

    const unk = await server.requestAdmin(device.deviceId, 32, 'bogus_op');
    assert.equal(unk.ok, false);
    assert.equal(unk.error, 'unknown_op');

    const rst = await server.requestAdmin(device.deviceId, 33, 'restart');
    assert.equal(rst.ok, true);
    assert.equal(rst.restarting, true);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('RC-2 & RC-3: not_registered, session_open, and busy when another op is in flight', async () => {
  const server = new SimServer({ initialState: 'pending' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    adminDelayMs: 60,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    // RC-2: pending state -> not_registered
    const notReg = await server.requestAdmin(device.deviceId, 40, 'status_get');
    assert.equal(notReg.ok, false);
    assert.equal(notReg.error, 'not_registered');

    // Transition to assigned
    server.sendState(device.deviceId, 'assigned');
    await device.waitFor('state');

    // RC-3: open session blocks no-session ops, allows status_get/logs_get
    const ackP = server.waitForEvent(device.deviceId, 'session_ack');
    server.openSession(device.deviceId, 77);
    await ackP;

    const blockedRestart = await server.requestAdmin(device.deviceId, 41, 'restart');
    assert.equal(blockedRestart.ok, false);
    assert.equal(blockedRestart.error, 'session_open');

    const blockedConfigSet = await server.requestAdmin(device.deviceId, 42, 'config_set', {
      hostname: 'other-host',
    });
    assert.equal(blockedConfigSet.ok, false);
    assert.equal(blockedConfigSet.error, 'session_open');

    const allowedStatus = await server.requestAdmin(device.deviceId, 43, 'status_get');
    assert.equal(allowedStatus.ok, true);

    const closeAckP = server.waitForEvent(device.deviceId, 'session_ack');
    server.closeSession(device.deviceId, 77);
    await closeAckP;

    // RC-3: concurrent admin ops -> second gets busy immediately
    const firstP = server.waitForEvent(device.deviceId, 'admin_result:44');
    const secondP = server.waitForEvent(device.deviceId, 'admin_result:45');
    server.sendAdmin(device.deviceId, 44, 'status_get');
    await new Promise((r) => setTimeout(r, 10));
    server.sendAdmin(device.deviceId, 45, 'config_get');

    const [first, second] = await Promise.all([firstP, secondP]);
    assert.equal(first.ok, true);
    assert.equal(second.ok, false);
    assert.equal(second.error, 'busy');
  } finally {
    await device.disconnect();
    await server.close();
  }
});
