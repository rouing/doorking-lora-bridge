import assert from 'node:assert/strict';
import { test } from 'node:test';
import { isValidClaimCode } from '../protocol.mjs';
import { SimDevice } from '../sim-device.mjs';
import { SimServer } from '../sim-server.mjs';

test('DC-24 & CC-11..12: console_auth happy path (start -> challenge -> approved -> gate assign -> audit)', async () => {
  const server = new SimServer({
    initialState: 'pending',
    consoleAuthGates: [
      { phone: '+15550100100', name: 'Main Gate', assigned: false },
      { phone: '+15550100200', name: 'North Gate', assigned: true },
    ],
  });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    linked: false,
  });

  try {
    // Offline start is refused cleanly before connecting
    const offline = device.startConsoleAuth();
    assert.deepEqual(offline, { ok: false, error: 'offline' });

    await device.connect();
    await device.waitFor('welcome');
    const conn = await server.waitForDevice(device.deviceId);
    assert.equal(conn.hello.features.includes('console_auth'), true);
    assert.equal(conn.linked, false);

    const challengePromise = device.waitFor('console_auth_challenge');
    const started = device.startConsoleAuth(42);
    assert.deepEqual(started, { ok: true, id: 42 });

    const challenge = await challengePromise;
    assert.equal(challenge.type, 'console_auth_challenge');
    assert.equal(challenge.id, 42);
    assert.equal(isValidClaimCode(challenge.code), true);
    assert.equal(challenge.url, `https://${server.expectedHost}/approve`);
    assert.equal(challenge.expiresInS, 300);

    const resultPromise = device.waitFor('console_auth_result');
    server.approveConsoleAuth(challenge.code, { user: 'Operator Alice' });
    const authResult = await resultPromise;
    assert.equal(authResult.type, 'console_auth_result');
    assert.equal(authResult.id, 42);
    assert.equal(authResult.status, 'approved');
    assert.equal(authResult.user, 'Operator Alice');
    assert.equal(authResult.gates.length, 2);
    assert.equal(conn.linked, true);

    const assignPromise = device.waitFor('console_gate_assign_result');
    device.sendConsoleGateAssign('+15550100100');
    const assignResult = await assignPromise;
    assert.deepEqual(assignResult, {
      type: 'console_gate_assign_result',
      id: 42,
      ok: true,
    });

    assert.equal(server.consoleAuthAuditLog.length, 1);
    assert.equal(server.consoleAuthAuditLog[0].deviceId, device.deviceId);
    assert.equal(server.consoleAuthAuditLog[0].user, 'Operator Alice');
    assert.equal(server.consoleAuthAuditLog[0].gatePhone, '+15550100100');
    assert.equal(server.consoleAuthAuditLog[0].gateName, 'Main Gate');
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('DC-24: console_auth denied and expired flows', async () => {
  const server = new SimServer({ initialState: 'unassigned' });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    // 1) Denied auth
    const ch1Promise = device.waitFor('console_auth_challenge');
    device.startConsoleAuth(101);
    const ch1 = await ch1Promise;

    const res1Promise = device.waitFor('console_auth_result');
    server.denyConsoleAuth(ch1.code);
    const res1 = await res1Promise;
    assert.deepEqual(res1, {
      type: 'console_auth_result',
      id: 101,
      status: 'denied',
    });

    // 2) Expired auth
    const ch2Promise = device.waitFor('console_auth_challenge');
    device.startConsoleAuth(102);
    const ch2 = await ch2Promise;

    const res2Promise = device.waitFor('console_auth_result');
    server.expireConsoleAuth(ch2.code);
    const res2 = await res2Promise;
    assert.deepEqual(res2, {
      type: 'console_auth_result',
      id: 102,
      status: 'expired',
    });

    assert.equal(server.consoleAuthAuditLog.length, 0);
  } finally {
    await device.disconnect();
    await server.close();
  }
});

test('DC-24: console_gate_assign rejects unknown gatePhone', async () => {
  const server = new SimServer({
    initialState: 'assigned',
    consoleAuthGates: [
      { phone: '+15550100100', name: 'Main Gate', assigned: true },
    ],
  });
  const info = await server.listen();
  const device = new SimDevice({
    url: info.url,
    connectHost: info.host,
    connectPort: info.port,
    ca: info.certPem,
    linked: true,
  });

  try {
    await device.connect();
    await device.waitFor('welcome');
    await server.waitForDevice(device.deviceId);

    const chPromise = device.waitFor('console_auth_challenge');
    device.startConsoleAuth(201);
    const ch = await chPromise;

    const resPromise = device.waitFor('console_auth_result');
    server.approveConsoleAuth(ch.code, { user: 'Operator Bob' });
    await resPromise;

    const assignPromise = device.waitFor('console_gate_assign_result');
    device.sendConsoleGateAssign('+15559999999');
    const assignResult = await assignPromise;
    assert.deepEqual(assignResult, {
      type: 'console_gate_assign_result',
      id: 201,
      ok: false,
      error: 'gate_not_found',
    });
    assert.equal(server.consoleAuthAuditLog.length, 0);
  } finally {
    await device.disconnect();
    await server.close();
  }
});
