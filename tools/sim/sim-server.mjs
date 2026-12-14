import crypto from 'node:crypto';
import https from 'node:https';
import { WebSocket, WebSocketServer } from 'ws';
import {
  BRIDGE_WS_PATH,
  MAX_BINARY_FRAME_BYTES,
  MAX_TEXT_FRAME_BYTES,
  buildAdminRequest,
  buildConsoleAuthChallenge,
  buildConsoleAuthResult,
  buildConsoleGateAssignResult,
  buildSessionClose,
  buildSessionOpen,
  generateClaimCode,
  validateAdminResult,
  validateConsoleAuthStart,
  validateConsoleGateAssign,
  validateCredit,
  validateHello,
  validateOtaProgress,
  validateOtaResult,
  validateSessionAck,
  verifyAuthSignature,
} from './protocol.mjs';

// --- Minimal pure-JS ASN.1 DER X.509 v3 self-signed EC P-256 cert generator ---
// Generates ephemeral test-only certs in memory (no openssl binary or disk secrets).

function derLen(len) {
  if (len < 0x80) return Buffer.from([len]);
  const bytes = [];
  let n = len;
  while (n > 0) {
    bytes.unshift(n & 0xff);
    n >>= 8;
  }
  return Buffer.from([0x80 | bytes.length, ...bytes]);
}

function derTlv(tag, content) {
  const buf = Buffer.isBuffer(content) ? content : Buffer.from(content);
  return Buffer.concat([Buffer.from([tag]), derLen(buf.length), buf]);
}

function derSeq(...items) {
  return derTlv(0x30, Buffer.concat(items));
}

function derSet(...items) {
  return derTlv(0x31, Buffer.concat(items));
}

function derOid(bytes) {
  return derTlv(0x06, Buffer.from(bytes));
}

function derInt(bytes) {
  let b = Buffer.from(bytes);
  if (b[0] & 0x80) b = Buffer.concat([Buffer.from([0x00]), b]);
  return derTlv(0x02, b);
}

function derBitString(buf) {
  return derTlv(0x03, Buffer.concat([Buffer.from([0x00]), buf]));
}

function derUtcTime(date) {
  const pad = (n) => String(n).padStart(2, '0');
  const yy = pad(date.getUTCFullYear() % 100);
  const mm = pad(date.getUTCMonth() + 1);
  const dd = pad(date.getUTCDate());
  const hh = pad(date.getUTCHours());
  const mi = pad(date.getUTCMinutes());
  const ss = pad(date.getUTCSeconds());
  return derTlv(0x17, Buffer.from(`${yy}${mm}${dd}${hh}${mi}${ss}Z`, 'ascii'));
}

export function generateEphemeralTestCert({
  commonName = 'bridge.example.test',
  expired = false,
} = {}) {
  const { publicKey, privateKey } = crypto.generateKeyPairSync('ec', {
    namedCurve: 'prime256v1',
  });
  const spkiDer = publicKey.export({ format: 'der', type: 'spki' });
  const keyPem = privateKey.export({ format: 'pem', type: 'pkcs8' });

  const now = Date.now();
  const notBefore = expired
    ? new Date(now - 365 * 86400_000)
    : new Date(now - 60_000);
  const notAfter = expired
    ? new Date(now - 86400_000)
    : new Date(now + 30 * 86400_000);

  // OIDs: ecdsa-with-SHA256 (1.2.840.10045.4.3.2), CN (2.5.4.3),
  // basicConstraints (2.5.29.19), subjectAltName (2.5.29.17)
  const sigAlg = derSeq(derOid([0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02]));
  const serial = derInt(Buffer.concat([Buffer.from([0x01]), crypto.randomBytes(7)]));
  const name = derSeq(
    derSet(
      derSeq(
        derOid([0x55, 0x04, 0x03]),
        derTlv(0x0c, Buffer.from(commonName, 'utf8')),
      ),
    ),
  );
  const validity = derSeq(derUtcTime(notBefore), derUtcTime(notAfter));

  const basicConstraintsExt = derSeq(
    derOid([0x55, 0x1d, 0x13]),
    derTlv(0x01, Buffer.from([0xff])), // critical: TRUE
    derTlv(0x04, derSeq(derTlv(0x01, Buffer.from([0xff])))), // cA: TRUE
  );
  const sanSeq = derSeq(
    derTlv(0x82, Buffer.from(commonName, 'ascii')),
    derTlv(0x82, Buffer.from('localhost', 'ascii')),
    derTlv(0x87, Buffer.from([127, 0, 0, 1])),
  );
  const sanExt = derSeq(derOid([0x55, 0x1d, 0x11]), derTlv(0x04, sanSeq));
  const extensions = derTlv(0xa3, derSeq(basicConstraintsExt, sanExt));

  const tbs = derSeq(
    derTlv(0xa0, derInt([0x02])), // v3
    serial,
    sigAlg,
    name,
    validity,
    name,
    spkiDer,
    extensions,
  );

  const sig = crypto.sign('sha256', tbs, privateKey);
  const certDer = derSeq(tbs, sigAlg, derBitString(sig));
  const b64 = certDer.toString('base64').match(/.{1,64}/g).join('\n');
  const certPem = `-----BEGIN CERTIFICATE-----\n${b64}\n-----END CERTIFICATE-----\n`;
  return { keyPem, certPem };
}

function encodeWsTextFrame(text) {
  const payload = Buffer.from(text, 'utf8');
  if (payload.length < 126) {
    return Buffer.concat([Buffer.from([0x81, payload.length]), payload]);
  }
  if (payload.length <= 0xffff) {
    const hdr = Buffer.allocUnsafe(4);
    hdr[0] = 0x81;
    hdr[1] = 126;
    hdr.writeUInt16BE(payload.length, 2);
    return Buffer.concat([hdr, payload]);
  }
  throw new Error('Payload too large for simulator single-frame helper');
}

export class SimServer {
  constructor(options = {}) {
    this.host = options.host ?? '127.0.0.1';
    this.port = options.port ?? 0;
    this.expectedHost = options.expectedHost ?? 'bridge.example.test';
    this.pingSec = options.pingSec ?? 30;
    this.initialState = options.initialState ?? 'unassigned';

    // Configurable fault / misbehavior switches
    this.coalesce101AndChallenge = Boolean(options.coalesce101AndChallenge);
    this.redirect302 = options.redirect302 ?? false;
    this.closeCode = options.closeCode ?? null;
    this.closeAfter = options.closeAfter ?? 'hello';
    this.withholdAck = Boolean(options.withholdAck);
    this.creditWindow = options.creditWindow ?? 16384;
    this.messageFlood = options.messageFlood ?? 0;
    this.certMode = options.certMode ?? 'valid';
    this.consoleAuthGates = (
      options.consoleAuthGates ?? [
        { phone: '+15550100100', name: 'Main Gate', assigned: false },
        { phone: '+15550100200', name: 'North Gate', assigned: true },
      ]
    ).map((g) => ({ ...g }));
    this.pendingConsoleAuths = new Map();
    this.consoleAuthAuditLog = [];
    this.otaReleases = new Map();
    this.otaRequests = [];
    this.redirectTargetHits = 0;

    const { keyPem, certPem } =
      options.keyPem && options.certPem
        ? { keyPem: options.keyPem, certPem: options.certPem }
        : generateEphemeralTestCert({
            commonName: this.expectedHost,
            expired: this.certMode === 'expired',
          });

    this.keyPem = keyPem;
    this.certPem = certPem;
    this.devices = new Map();
    this._httpServer = null;
    this._wss = null;
  }

  async listen() {
    this._wss = new WebSocketServer({ noServer: true, maxPayload: 65536 });
    this._httpServer = https.createServer({
      key: this.keyPem,
      cert: this.certPem,
    });

    this._httpServer.on('request', (req, res) => {
      if (this.redirect302) {
        res.writeHead(302, {
          Location:
            typeof this.redirect302 === 'string'
              ? this.redirect302
              : 'https://example.invalid/redirect',
        });
        res.end();
        return;
      }

      const urlPath = (req.url || '').split('?')[0];
      if (urlPath.startsWith('/redirect-target')) {
        this.redirectTargetHits += 1;
        res.writeHead(200, { 'Content-Type': 'text/plain' });
        res.end('redirect target');
        return;
      }

      const otaPrefix = '/api/bridge/v1/ota/';
      if (req.method === 'GET' && urlPath.startsWith(otaPrefix)) {
        const releaseId = urlPath.slice(otaPrefix.length);
        const auth = req.headers.authorization || '';
        this.otaRequests.push({ method: req.method, path: urlPath, releaseId, auth });

        const release = this.otaReleases.get(releaseId);
        if (!release) {
          res.writeHead(404);
          res.end();
          return;
        }
        if (auth !== `Bearer ${release.otaToken}`) {
          res.writeHead(401);
          res.end();
          return;
        }
        if (release.redirectTo) {
          res.writeHead(302, { Location: release.redirectTo });
          res.end();
          return;
        }

        res.writeHead(200, {
          'Content-Type': 'application/octet-stream',
          'Content-Length': String(release.data.length),
          'X-DKS-OTA-SHA256': release.sha256,
        });

        if (release.chunkSize > 0 || release.chunkDelayMs > 0) {
          const step = release.chunkSize > 0 ? release.chunkSize : 1024;
          const delay = release.chunkDelayMs > 0 ? release.chunkDelayMs : 0;
          let offset = 0;
          let closed = false;
          req.on('close', () => {
            closed = true;
          });
          const pump = () => {
            if (closed || res.destroyed) return;
            if (offset >= release.data.length) {
              res.end();
              return;
            }
            const end = Math.min(release.data.length, offset + step);
            res.write(release.data.subarray(offset, end));
            offset = end;
            setTimeout(pump, delay);
          };
          pump();
          return;
        }

        res.end(release.data);
        return;
      }

      res.writeHead(404);
      res.end();
    });

    this._httpServer.on('upgrade', (req, socket, head) => {
      if (this.redirect302) {
        const loc =
          typeof this.redirect302 === 'string'
            ? this.redirect302
            : 'https://example.invalid/redirect';
        socket.write(
          `HTTP/1.1 302 Found\r\nLocation: ${loc}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n`,
        );
        socket.end();
        return;
      }

      const urlPath = (req.url || '').split('?')[0];
      if (urlPath !== BRIDGE_WS_PATH) {
        socket.write('HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n');
        socket.destroy();
        return;
      }

      const authHeader = req.headers.authorization || '';
      const match = /^DKS-Bridge ([0-9a-f]{16})$/.exec(authHeader);
      if (!match) {
        socket.write('HTTP/1.1 401 Unauthorized\r\nConnection: close\r\n\r\n');
        socket.destroy();
        return;
      }

      const headerDeviceId = match[1];
      const nonce = crypto.randomBytes(32).toString('base64url');
      const challengeMsg = {
        type: 'challenge',
        v: 1,
        nonce,
        serverTime: new Date().toISOString(),
      };

      if (this.coalesce101AndChallenge) {
        // Reproduce DC-20: write HTTP 101 + first WS frame in ONE tlsSocket.write()
        const wsKey = req.headers['sec-websocket-key'];
        const accept = crypto
          .createHash('sha1')
          .update(`${wsKey}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
          .digest('base64');
        const http101 = [
          'HTTP/1.1 101 Switching Protocols',
          'Upgrade: websocket',
          'Connection: Upgrade',
          `Sec-WebSocket-Accept: ${accept}`,
          '\r\n',
        ].join('\r\n');
        const frame = encodeWsTextFrame(JSON.stringify(challengeMsg));
        socket.write(Buffer.concat([Buffer.from(http101, 'ascii'), frame]));

        const ws = new WebSocket(null, undefined, { maxPayload: 65536 });
        ws.setSocket(socket, head, {
          allowSynchronousEvents: true,
          maxPayload: 65536,
          skipUTF8Validation: false,
        });
        this._attachConnection(ws, headerDeviceId, challengeMsg, true);
        return;
      }

      this._wss.handleUpgrade(req, socket, head, (ws) => {
        this._attachConnection(ws, headerDeviceId, challengeMsg, false);
      });
    });

    await new Promise((resolve, reject) => {
      this._httpServer.once('error', reject);
      this._httpServer.listen(this.port, this.host, () => {
        this._httpServer.removeListener('error', reject);
        resolve();
      });
    });

    const addr = this._httpServer.address();
    return {
      host: this.host,
      port: addr.port,
      url: `wss://${this.expectedHost}/api/bridge/v1`,
      certPem: this.certPem,
    };
  }

  _attachConnection(ws, headerDeviceId, challengeMsg, challengeAlreadySent) {
    const conn = {
      ws,
      deviceId: headerDeviceId,
      nonce: challengeMsg.nonce,
      authenticated: false,
      welcomed: false,
      hello: null,
      linked: false,
      localUserGen: 0,
      statuses: [],
      errors: [],
      adminResults: [],
      sessionAcks: [],
      consoleAuthRequests: [],
      consoleGateAssigns: [],
      consoleAuthUser: null,
      consoleAuthGates: null,
      consoleAuthApproved: false,
      otaProgress: [],
      otaResults: [],
      credits: [],
      binaryReceived: [],
      unackedBytes: 0,
      totalSentBytes: 0,
      lastCreditWritten: 0,
      creditWaiters: [],
      waiters: new Map(),
      closed: false,
      closeCode: null,
    };

    this.devices.set(headerDeviceId, conn);

    const sendJson = (obj) => {
      if (ws.readyState !== WebSocket.OPEN) return;
      const text = JSON.stringify(obj);
      if (Buffer.byteLength(text, 'utf8') > MAX_TEXT_FRAME_BYTES) {
        throw new Error('Server text frame exceeds MAX_TEXT_FRAME_BYTES');
      }
      ws.send(text);
    };

    const resolveWaiter = (event, val) => {
      const list = conn.waiters.get(event);
      if (list && list.length > 0) {
        const next = list.shift();
        next(val);
      }
    };

    if (!challengeAlreadySent) {
      sendJson(challengeMsg);
    }

    ws.on('message', (data, isBinary) => {
      if (isBinary) {
        conn.binaryReceived.push(Buffer.from(data));
        resolveWaiter('binary', Buffer.from(data));
        return;
      }

      let msg;
      try {
        msg = JSON.parse(data.toString('utf8'));
      } catch {
        return;
      }

      if (msg.type === 'auth') {
        const ok =
          msg.v === 1 &&
          msg.deviceId === headerDeviceId &&
          verifyAuthSignature({
            publicKeySpkiBase64: msg.publicKey,
            host: this.expectedHost,
            deviceId: msg.deviceId,
            nonce: conn.nonce,
            signatureBase64: msg.signature,
          });
        if (!ok) {
          ws.close(4001, 'auth_failed');
          return;
        }
        conn.authenticated = true;
        if (this.closeCode && this.closeAfter === 'auth') {
          ws.close(this.closeCode, 'fault_after_auth');
          return;
        }
        sendJson({
          type: 'welcome',
          v: 1,
          state: this.initialState,
          pingSec: this.pingSec,
        });
        conn.welcomed = true;
        if (this.closeCode && this.closeAfter === 'welcome') {
          ws.close(this.closeCode, 'fault_after_welcome');
          return;
        }
        if (this.messageFlood > 0) {
          for (let i = 0; i < this.messageFlood; i += 1) {
            sendJson({ type: 'state', state: this.initialState });
          }
        }
        resolveWaiter('auth', msg);
        return;
      }

      if (!conn.authenticated) {
        ws.close(4001, 'unauthenticated');
        return;
      }

      switch (msg.type) {
        case 'hello': {
          if (!validateHello(msg)) {
            ws.close(4002, 'invalid_hello');
            return;
          }
          conn.hello = msg;
          conn.linked = msg.linked;
          conn.localUserGen = msg.localUserGen;
          resolveWaiter('hello', msg);
          if (this.closeCode && this.closeAfter === 'hello') {
            ws.close(this.closeCode, 'fault_after_hello');
          }
          break;
        }
        case 'status': {
          conn.statuses.push(msg);
          if (typeof msg.linked === 'boolean') conn.linked = msg.linked;
          if (Number.isInteger(msg.localUserGen)) conn.localUserGen = msg.localUserGen;
          resolveWaiter('status', msg);
          break;
        }
        case 'error': {
          conn.errors.push(msg);
          resolveWaiter('error', msg);
          break;
        }
        case 'admin_result': {
          if (validateAdminResult(msg)) {
            conn.adminResults.push(msg);
            resolveWaiter('admin_result', msg);
            resolveWaiter(`admin_result:${msg.id}`, msg);
          }
          break;
        }
        case 'session_ack': {
          if (validateSessionAck(msg) && !this.withholdAck) {
            conn.sessionAcks.push(msg);
            resolveWaiter('session_ack', msg);
          }
          break;
        }
        case 'credit': {
          if (validateCredit(msg)) {
            conn.credits.push(msg);
            conn.lastCreditWritten = msg.written;
            conn.unackedBytes = Math.max(0, conn.totalSentBytes - msg.written);
            while (conn.creditWaiters.length > 0 && conn.unackedBytes < this.creditWindow) {
              const wake = conn.creditWaiters.shift();
              wake();
            }
            resolveWaiter('credit', msg);
          }
          break;
        }
        case 'console_auth_start': {
          if (!validateConsoleAuthStart(msg)) break;
          conn.consoleAuthRequests.push(msg);
          const code = generateClaimCode();
          const url = `https://${this.expectedHost}/approve`;
          const expiresInS = 300;
          this.pendingConsoleAuths.set(code, {
            deviceId: conn.deviceId,
            id: msg.id,
            code,
            url,
            expiresInS,
            status: 'pending',
            user: null,
            gates: null,
          });
          sendJson(
            buildConsoleAuthChallenge({
              id: msg.id,
              code,
              url,
              expiresInS,
            }),
          );
          resolveWaiter('console_auth_start', { ...msg, code, url, expiresInS });
          break;
        }
        case 'console_gate_assign': {
          if (!validateConsoleGateAssign(msg)) break;
          conn.consoleGateAssigns.push(msg);
          if (!conn.consoleAuthApproved || !Array.isArray(conn.consoleAuthGates)) {
            sendJson(
              buildConsoleGateAssignResult({
                id: msg.id,
                ok: false,
                error: 'unauthorized',
              }),
            );
            resolveWaiter('console_gate_assign', msg);
            break;
          }
          const gate = conn.consoleAuthGates.find((g) => g.phone === msg.gatePhone);
          if (!gate) {
            sendJson(
              buildConsoleGateAssignResult({
                id: msg.id,
                ok: false,
                error: 'gate_not_found',
              }),
            );
            resolveWaiter('console_gate_assign', msg);
            break;
          }
          for (const g of this.consoleAuthGates) {
            g.assigned = g.phone === msg.gatePhone;
          }
          for (const g of conn.consoleAuthGates) {
            g.assigned = g.phone === msg.gatePhone;
          }
          this.consoleAuthAuditLog.push({
            deviceId: conn.deviceId,
            id: msg.id,
            user: conn.consoleAuthUser,
            gatePhone: gate.phone,
            gateName: gate.name,
            at: Date.now(),
          });
          sendJson(
            buildConsoleGateAssignResult({
              id: msg.id,
              ok: true,
            }),
          );
          resolveWaiter('console_gate_assign', msg);
          break;
        }
        case 'ota_progress': {
          if (validateOtaProgress(msg)) {
            conn.otaProgress.push(msg);
            resolveWaiter('ota_progress', msg);
          }
          break;
        }
        case 'ota_result': {
          if (validateOtaResult(msg)) {
            conn.otaResults.push(msg);
            resolveWaiter('ota_result', msg);
          }
          break;
        }
        default:
          break;
      }
    });

    ws.on('close', (code) => {
      conn.closed = true;
      conn.closeCode = code;
      resolveWaiter('close', code);
    });
  }

  waitForEvent(deviceId, event, timeoutMs = 5000) {
    const conn = this.devices.get(deviceId);
    if (!conn) {
      return Promise.reject(new Error(`Unknown deviceId: ${deviceId}`));
    }
    if (event === 'hello' && conn.hello) return Promise.resolve(conn.hello);
    if (event === 'close' && conn.closed) return Promise.resolve(conn.closeCode);

    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        reject(new Error(`Timed out waiting for ${event} on ${deviceId}`));
      }, timeoutMs);
      const list = conn.waiters.get(event) ?? [];
      list.push((val) => {
        clearTimeout(timer);
        resolve(val);
      });
      conn.waiters.set(event, list);
    });
  }

  async waitForDevice(deviceId, timeoutMs = 5000) {
    const start = Date.now();
    while (Date.now() - start < timeoutMs) {
      const conn = this.devices.get(deviceId);
      if (conn && conn.hello) return conn;
      await new Promise((r) => setTimeout(r, 15));
    }
    throw new Error(`Timed out waiting for device ${deviceId} hello`);
  }

  openSession(deviceId, sessionId) {
    const conn = this.devices.get(deviceId);
    if (!conn) throw new Error(`Unknown deviceId: ${deviceId}`);
    conn.ws.send(JSON.stringify(buildSessionOpen(sessionId)));
  }

  closeSession(deviceId, sessionId) {
    const conn = this.devices.get(deviceId);
    if (!conn) throw new Error(`Unknown deviceId: ${deviceId}`);
    conn.ws.send(JSON.stringify(buildSessionClose(sessionId)));
  }

  sendState(deviceId, state) {
    const conn = this.devices.get(deviceId);
    if (!conn) throw new Error(`Unknown deviceId: ${deviceId}`);
    conn.ws.send(JSON.stringify({ type: 'state', state }));
  }

  sendAdmin(deviceId, id, op, fields = {}) {
    const conn = this.devices.get(deviceId);
    if (!conn) throw new Error(`Unknown deviceId: ${deviceId}`);
    const req = buildAdminRequest(id, op, fields);
    const text = JSON.stringify(req);
    if (Buffer.byteLength(text, 'utf8') > MAX_TEXT_FRAME_BYTES) {
      throw new Error('Admin request exceeds MAX_TEXT_FRAME_BYTES');
    }
    conn.ws.send(text);
    return req;
  }

  async requestAdmin(deviceId, id, op, fields = {}, timeoutMs = 5000) {
    const p = this.waitForEvent(deviceId, `admin_result:${id}`, timeoutMs);
    this.sendAdmin(deviceId, id, op, fields);
    return p;
  }

  registerOtaRelease({
    releaseId,
    boardVariant = 'p4-eth',
    version = '1.10.0',
    data,
    sha256,
    otaToken,
    redirectTo = null,
    chunkSize = 0,
    chunkDelayMs = 0,
  }) {
    const computedSha =
      sha256 ?? crypto.createHash('sha256').update(data).digest('hex');
    const entry = {
      releaseId,
      boardVariant,
      version,
      data,
      sha256: computedSha,
      otaToken,
      redirectTo,
      chunkSize,
      chunkDelayMs,
    };
    this.otaReleases.set(releaseId, entry);
    return entry;
  }

  async sendLocalAuthGrant(deviceId, id, { grantId, saltB64, verifierB64, ttlS, username }, timeoutMs = 5000) {
    const fields = { grantId, saltB64, verifierB64 };
    if (ttlS !== undefined) fields.ttlS = ttlS;
    if (username !== undefined) fields.username = username;
    return this.requestAdmin(deviceId, id, 'local_auth_grant', fields, timeoutMs);
  }

  async sendLocalUserSet(deviceId, id, { username, saltB64, verifierB64, generation }, timeoutMs = 5000) {
    return this.requestAdmin(
      deviceId,
      id,
      'local_user_set',
      { username, saltB64, verifierB64, generation },
      timeoutMs,
    );
  }

  approveConsoleAuth(code, { user = 'Operator Alice', gates } = {}) {
    const pending = this.pendingConsoleAuths.get(code);
    if (!pending || pending.status !== 'pending') {
      throw new Error(`No pending console auth for code: ${code}`);
    }
    const conn = this.devices.get(pending.deviceId);
    if (!conn || conn.closed || conn.ws.readyState !== WebSocket.OPEN) {
      throw new Error(`Device ${pending.deviceId} is not connected`);
    }
    const gateList = (gates ?? this.consoleAuthGates).map((g) => ({ ...g }));
    pending.status = 'approved';
    pending.user = user;
    pending.gates = gateList;
    conn.consoleAuthUser = user;
    conn.consoleAuthGates = gateList;
    conn.consoleAuthApproved = true;
    if (!conn.linked) {
      conn.linked = true;
    }
    conn.ws.send(
      JSON.stringify(
        buildConsoleAuthResult({
          id: pending.id,
          status: 'approved',
          user,
          gates: gateList,
        }),
      ),
    );
    return pending;
  }

  denyConsoleAuth(code) {
    const pending = this.pendingConsoleAuths.get(code);
    if (!pending || pending.status !== 'pending') {
      throw new Error(`No pending console auth for code: ${code}`);
    }
    const conn = this.devices.get(pending.deviceId);
    if (!conn || conn.closed || conn.ws.readyState !== WebSocket.OPEN) {
      throw new Error(`Device ${pending.deviceId} is not connected`);
    }
    pending.status = 'denied';
    conn.ws.send(
      JSON.stringify(
        buildConsoleAuthResult({
          id: pending.id,
          status: 'denied',
        }),
      ),
    );
    return pending;
  }

  expireConsoleAuth(code) {
    const pending = this.pendingConsoleAuths.get(code);
    if (!pending || pending.status !== 'pending') {
      throw new Error(`No pending console auth for code: ${code}`);
    }
    const conn = this.devices.get(pending.deviceId);
    if (!conn || conn.closed || conn.ws.readyState !== WebSocket.OPEN) {
      throw new Error(`Device ${pending.deviceId} is not connected`);
    }
    pending.status = 'expired';
    conn.ws.send(
      JSON.stringify(
        buildConsoleAuthResult({
          id: pending.id,
          status: 'expired',
        }),
      ),
    );
    return pending;
  }

  async sendBinaryWithCredits(deviceId, payload) {
    const conn = this.devices.get(deviceId);
    if (!conn) throw new Error(`Unknown deviceId: ${deviceId}`);
    const buf = Buffer.isBuffer(payload) ? payload : Buffer.from(payload);
    let offset = 0;
    while (offset < buf.length) {
      while (conn.unackedBytes >= this.creditWindow) {
        if (conn.closed) throw new Error('Connection closed while waiting for credits');
        await new Promise((resolve) => conn.creditWaiters.push(resolve));
      }
      const room = Math.max(1, this.creditWindow - conn.unackedBytes);
      const chunkLen = Math.min(MAX_BINARY_FRAME_BYTES, room, buf.length - offset);
      const chunk = buf.subarray(offset, offset + chunkLen);
      conn.ws.send(chunk, { binary: true });
      conn.totalSentBytes += chunkLen;
      conn.unackedBytes += chunkLen;
      offset += chunkLen;
    }
  }

  async close() {
    for (const conn of this.devices.values()) {
      try {
        conn.ws.terminate();
      } catch {
        // ignore
      }
    }
    this.devices.clear();
    if (this._wss) {
      await new Promise((resolve) => this._wss.close(resolve));
      this._wss = null;
    }
    if (this._httpServer) {
      await new Promise((resolve) => this._httpServer.close(resolve));
      this._httpServer = null;
    }
  }
}
