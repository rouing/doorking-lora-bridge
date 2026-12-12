#!/usr/bin/env node
/**
 * Standalone zero-dependency WebSocket test harness for DKS-RS232-USB-BRIDGE.
 *
 * Authenticates devices via:
 *   1. Upgrade header: `Authorization: DKS-Bridge <deviceId>`
 *   2. Challenge-response: server sends `challenge`, device replies `auth` with
 *      SPKI DER public key + DER-encoded ECDSA SHA-256 signature over:
 *      `dks-bridge-auth-v1\n<host_lowercase>\n<deviceId>\n<nonce>`
 *   3. Server sends `welcome` (with `state` and `pingSec`)
 *
 * Usage:
 *   node tools/mock_bridge_server.mjs [--pubkey-b64 <spki_base64>]
 *        [--port 8443] [--path /api/bridge/v1]
 *        [--state pending|unassigned|assigned]
 *        [--tls-cert cert.pem --tls-key key.pem]
 *        [--test loopback|restart|replace]
 *        [--tcp-port 1040]
 */

import crypto from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';

const WS_MAGIC = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
const OP_CONT = 0x0;
const OP_TEXT = 0x1;
const OP_BIN = 0x2;
const OP_CLOSE = 0x8;
const OP_PING = 0x9;
const OP_PONG = 0xa;

const LOOPBACK_TOTAL_BYTES = 131072; // 128 KiB
const LOOPBACK_CHUNK_BYTES = 1024;
const CLOSE_CODE_AUTH_FAILED = 4001;
const CLOSE_CODE_REPLACED = 4002;
const CHALLENGE_TIMEOUT_MS = 10000;

function parseArgs(argv) {
  const opts = {
    host: '0.0.0.0',
    port: 8443,
    path: '/api/bridge/v1',
    pubkeyB64: '',
    state: 'assigned',
    tlsCert: '',
    tlsKey: '',
    test: '',
    tcpPort: 0,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const eq = a.indexOf('=');
    const key = eq >= 0 ? a.slice(0, eq) : a;
    const val = eq >= 0 ? a.slice(eq + 1) : argv[i + 1];
    const consumeNext = eq < 0;

    switch (key) {
      case '--host':
        opts.host = val;
        if (consumeNext) i++;
        break;
      case '--port':
        opts.port = Number(val);
        if (consumeNext) i++;
        break;
      case '--path':
        opts.path = val;
        if (consumeNext) i++;
        break;
      case '--pubkey-b64':
        opts.pubkeyB64 = val;
        if (consumeNext) i++;
        break;
      case '--state':
        opts.state = val;
        if (consumeNext) i++;
        break;
      case '--tls-cert':
        opts.tlsCert = val;
        if (consumeNext) i++;
        break;
      case '--tls-key':
        opts.tlsKey = val;
        if (consumeNext) i++;
        break;
      case '--test':
        opts.test = val;
        if (consumeNext) i++;
        break;
      case '--tcp-port':
        opts.tcpPort = Number(val);
        if (consumeNext) i++;
        break;
      case '--help':
      case '-h':
        console.log(
          'Usage: node tools/mock_bridge_server.mjs [--host 0.0.0.0] [--port 8443] ' +
            '[--path /api/bridge/v1] [--pubkey-b64 <spki_b64>] ' +
            '[--state pending|unassigned|assigned] ' +
            '[--tls-cert cert.pem --tls-key key.pem] ' +
            '[--test loopback|restart|replace] [--tcp-port 1040]'
        );
        process.exit(0);
      default:
        console.error(`Unknown argument: ${a}`);
        process.exit(2);
    }
  }
  return opts;
}

export function normalizeHostHeader(hostHeader) {
  if (!hostHeader || typeof hostHeader !== 'string') {
    return '';
  }
  const lower = hostHeader.trim().toLowerCase();
  return lower.endsWith(':443') ? lower.slice(0, -4) : lower;
}

export function deriveDeviceIdFromSpkiDer(spkiDer) {
  return crypto.createHash('sha256').update(spkiDer).digest('hex').slice(0, 16);
}

export function verifyChallengeResponse({
  headerDeviceId,
  hostHeader,
  nonce,
  authMsg,
  pinnedSpkiDer = null,
}) {
  if (!authMsg || authMsg.type !== 'auth' || authMsg.v !== 1) {
    return { ok: false, reason: 'invalid_auth_envelope' };
  }
  if (typeof authMsg.deviceId !== 'string' || authMsg.deviceId !== headerDeviceId) {
    return { ok: false, reason: 'device_id_mismatch' };
  }
  if (typeof authMsg.publicKey !== 'string' || typeof authMsg.signature !== 'string') {
    return { ok: false, reason: 'missing_key_or_signature' };
  }

  let spkiDer;
  let sigDer;
  let pubKey;
  try {
    spkiDer = Buffer.from(authMsg.publicKey, 'base64');
    sigDer = Buffer.from(authMsg.signature, 'base64');
    pubKey = crypto.createPublicKey({ key: spkiDer, format: 'der', type: 'spki' });
  } catch {
    return { ok: false, reason: 'invalid_der_encoding' };
  }

  const derivedId = deriveDeviceIdFromSpkiDer(spkiDer);
  if (derivedId !== authMsg.deviceId) {
    return { ok: false, reason: 'pubkey_device_id_mismatch' };
  }

  if (pinnedSpkiDer && !spkiDer.equals(pinnedSpkiDer)) {
    return { ok: false, reason: 'pubkey_not_pinned' };
  }

  const hostLower = normalizeHostHeader(hostHeader);
  const signedText = `dks-bridge-auth-v1\n${hostLower}\n${authMsg.deviceId}\n${nonce}`;
  const valid = crypto.verify(
    'sha256',
    Buffer.from(signedText, 'utf8'),
    { key: pubKey, dsaEncoding: 'der' },
    sigDer
  );
  if (!valid) {
    return { ok: false, reason: 'invalid_signature' };
  }

  return { ok: true, deviceId: authMsg.deviceId };
}

function parseDksBridgeAuthHeader(authHeader) {
  if (!authHeader || !authHeader.startsWith('DKS-Bridge ')) {
    return { ok: false, reason: 'missing_dks_bridge_header' };
  }
  const deviceId = authHeader.slice('DKS-Bridge '.length).trim();
  if (!/^[0-9a-f]{16}$/.test(deviceId)) {
    return { ok: false, reason: 'invalid_device_id_format' };
  }
  return { ok: true, deviceId };
}

function encodeWsFrame(opcode, payload = Buffer.alloc(0), fin = true) {
  const len = payload.length;
  let header;
  if (len < 126) {
    header = Buffer.alloc(2);
    header[0] = (fin ? 0x80 : 0x00) | (opcode & 0x0f);
    header[1] = len;
  } else if (len < 65536) {
    header = Buffer.alloc(4);
    header[0] = (fin ? 0x80 : 0x00) | (opcode & 0x0f);
    header[1] = 126;
    header.writeUInt16BE(len, 2);
  } else {
    header = Buffer.alloc(10);
    header[0] = (fin ? 0x80 : 0x00) | (opcode & 0x0f);
    header[1] = 127;
    header.writeBigUInt64BE(BigInt(len), 2);
  }
  return Buffer.concat([header, payload]);
}

class WsConnection {
  constructor(socket, id) {
    this.socket = socket;
    this.id = id;
    this.closed = false;
    this.authenticated = false;
    this.deviceId = '';
    this.buf = Buffer.alloc(0);
    this.fragOpcode = 0;
    this.fragChunks = [];
    this.onText = () => {};
    this.onBinary = () => {};
    this.onClose = () => {};

    socket.on('data', (chunk) => this._onData(chunk));
    socket.on('close', () => this._handleClosed(1006, ''));
    socket.on('error', () => this._handleClosed(1006, ''));
  }

  sendText(str) {
    if (this.closed) return;
    this.socket.write(encodeWsFrame(OP_TEXT, Buffer.from(str, 'utf8')));
  }

  sendJson(obj) {
    this.sendText(JSON.stringify(obj));
  }

  sendBinary(buf) {
    if (this.closed) return;
    this.socket.write(encodeWsFrame(OP_BIN, buf));
  }

  sendPong(payload) {
    if (this.closed) return;
    this.socket.write(encodeWsFrame(OP_PONG, payload));
  }

  close(code = 1000, reason = '') {
    if (this.closed) return;
    const reasonBuf = Buffer.from(reason, 'utf8');
    const payload = Buffer.alloc(2 + reasonBuf.length);
    payload.writeUInt16BE(code, 0);
    reasonBuf.copy(payload, 2);
    this.socket.write(encodeWsFrame(OP_CLOSE, payload));
    this.socket.end();
    this._handleClosed(code, reason);
  }

  destroy() {
    this.socket.destroy();
    this._handleClosed(1006, 'destroyed');
  }

  _handleClosed(code, reason) {
    if (this.closed) return;
    this.closed = true;
    this.onClose(code, reason);
  }

  _onData(chunk) {
    this.buf = Buffer.concat([this.buf, chunk]);
    while (this.buf.length >= 2) {
      const b0 = this.buf[0];
      const b1 = this.buf[1];
      const fin = (b0 & 0x80) !== 0;
      const opcode = b0 & 0x0f;
      const masked = (b1 & 0x80) !== 0;
      let len = b1 & 0x7f;
      let offset = 2;

      if (len === 126) {
        if (this.buf.length < offset + 2) return;
        len = this.buf.readUInt16BE(offset);
        offset += 2;
      } else if (len === 127) {
        if (this.buf.length < offset + 8) return;
        const bigLen = this.buf.readBigUInt64BE(offset);
        len = Number(bigLen);
        offset += 8;
      }

      const maskLen = masked ? 4 : 0;
      if (this.buf.length < offset + maskLen + len) return;

      const maskKey = masked ? this.buf.subarray(offset, offset + 4) : null;
      offset += maskLen;
      const payload = Buffer.from(this.buf.subarray(offset, offset + len));
      this.buf = this.buf.subarray(offset + len);

      if (maskKey) {
        for (let i = 0; i < payload.length; i++) {
          payload[i] ^= maskKey[i & 3];
        }
      }

      if (opcode === OP_PING) {
        this.sendPong(payload);
      } else if (opcode === OP_PONG) {
        // liveness ack
      } else if (opcode === OP_CLOSE) {
        const code = payload.length >= 2 ? payload.readUInt16BE(0) : 1005;
        const reason = payload.length > 2 ? payload.subarray(2).toString('utf8') : '';
        this.close(code, reason);
        return;
      } else if (opcode === OP_TEXT || opcode === OP_BIN || opcode === OP_CONT) {
        if (opcode !== OP_CONT) {
          this.fragOpcode = opcode;
          this.fragChunks = [payload];
        } else {
          this.fragChunks.push(payload);
        }
        if (fin) {
          const full = this.fragChunks.length === 1 ? this.fragChunks[0] : Buffer.concat(this.fragChunks);
          const msgOp = this.fragOpcode;
          this.fragOpcode = 0;
          this.fragChunks = [];
          if (msgOp === OP_TEXT) {
            this.onText(full.toString('utf8'));
          } else if (msgOp === OP_BIN) {
            this.onBinary(full);
          }
        }
      }
    }
  }
}

function buildLoopbackPayload() {
  const buf = crypto.randomBytes(LOOPBACK_TOTAL_BYTES);
  buf.fill(0x00, 0, 256);
  buf.fill(0xff, 256, 512);
  buf.fill(0x00, 65536, 65792);
  buf.fill(0xff, LOOPBACK_TOTAL_BYTES - 256, LOOPBACK_TOTAL_BYTES);
  return buf;
}

function runCli() {
  const opts = parseArgs(process.argv.slice(2));
  const pinnedSpkiDer = opts.pubkeyB64 ? Buffer.from(opts.pubkeyB64, 'base64') : null;
  const pinnedDeviceId = pinnedSpkiDer ? deriveDeviceIdFromSpkiDer(pinnedSpkiDer) : null;

  if (pinnedDeviceId) {
    console.log(`[auth] Pinning DER ECDSA challenge-response to deviceId=${pinnedDeviceId}`);
  } else {
    console.log('[auth] Verifying DER ECDSA challenge-response against device-supplied SPKI key');
  }

  let activeWs = null;
  let nextConnId = 1;
  let nextSessionSeq = 1;
  let restartDropped = false;
  let replaceClosedAtMs = 0;
  let tcpClient = null;
  let server = null;

  function attachWsHandlers(ws, headerDeviceId, hostHeader) {
    const nonce = crypto.randomBytes(24).toString('base64url');
    let loopbackExpected = null;
    let loopbackRxOffset = 0;
    let loopbackStartedAt = 0;
    let loopbackSessionId = '';

    const authTimer = setTimeout(() => {
      if (!ws.authenticated && !ws.closed) {
        console.warn(`[ws#${ws.id}] auth challenge timed out; closing with ${CLOSE_CODE_AUTH_FAILED}`);
        ws.close(CLOSE_CODE_AUTH_FAILED, 'auth timeout');
      }
    }, CHALLENGE_TIMEOUT_MS);

    ws.sendJson({
      type: 'challenge',
      v: 1,
      nonce,
      serverTime: Math.floor(Date.now() / 1000),
    });

    ws.onText = (raw) => {
      let msg;
      try {
        msg = JSON.parse(raw);
      } catch {
        console.warn(`[ws#${ws.id}] malformed JSON: ${raw}`);
        return;
      }

      if (!ws.authenticated) {
        clearTimeout(authTimer);
        const res = verifyChallengeResponse({
          headerDeviceId,
          hostHeader,
          nonce,
          authMsg: msg,
          pinnedSpkiDer,
        });
        if (!res.ok) {
          console.warn(`[ws#${ws.id}] challenge auth failed (${res.reason}); closing ${CLOSE_CODE_AUTH_FAILED}`);
          ws.close(CLOSE_CODE_AUTH_FAILED, res.reason);
          return;
        }

        ws.authenticated = true;
        ws.deviceId = res.deviceId;
        console.log(`[ws#${ws.id}] authenticated deviceId=${ws.deviceId} (DER ECDSA verified)`);

        if (activeWs && activeWs !== ws && !activeWs.closed) {
          console.log(`[ws#${activeWs.id}] replacing existing connection with WS close code ${CLOSE_CODE_REPLACED}`);
          if (opts.test === 'replace') {
            replaceClosedAtMs = Date.now();
          }
          activeWs.close(CLOSE_CODE_REPLACED, 'replaced by a newer connection');
        }
        activeWs = ws;

        ws.sendJson({ type: 'welcome', v: 1, state: opts.state, pingSec: 30 });

        if (tcpClient && !tcpClient.destroyed) {
          const sid = `tcp-${nextSessionSeq++}`;
          ws.sendJson({ type: 'session', id: sid, state: 'open' });
        }
        return;
      }

      console.log(`[ws#${ws.id}] <- control:`, JSON.stringify(msg));

      if (msg.type === 'hello') {
        if (opts.test === 'loopback') {
          loopbackExpected = buildLoopbackPayload();
          loopbackRxOffset = 0;
          loopbackStartedAt = Date.now();
          loopbackSessionId = `loopback-${nextSessionSeq++}`;
          ws.sendJson({ type: 'session', id: loopbackSessionId, state: 'open' });
          console.log(`[test=loopback] Requested session open (${loopbackSessionId}); awaiting session_ack...`);
        } else if (opts.test === 'restart') {
          if (!restartDropped) {
            restartDropped = true;
            console.log('[test=restart] Received initial hello; restarting server in 1s...');
            setTimeout(() => {
              ws.destroy();
              server.close(() => {
                console.log('[test=restart] Server stopped; restarting in 1s...');
                setTimeout(() => startServer(), 1000);
              });
            }, 1000);
          } else {
            console.log('[test=restart] PASS: Device reconnected cleanly after server restart!');
            ws.sendJson({ type: 'session', id: `restart-${nextSessionSeq++}`, state: 'open' });
          }
        } else if (opts.test === 'replace') {
          if (replaceClosedAtMs > 0) {
            const elapsedS = ((Date.now() - replaceClosedAtMs) / 1000).toFixed(2);
            console.log(`[test=replace] Client reconnected ${elapsedS}s after WS 4002 close (expected ~30s)`);
            replaceClosedAtMs = 0;
          }
        }
      } else if (msg.type === 'session_ack') {
        if (opts.test === 'loopback' && msg.id === loopbackSessionId && msg.state === 'open' && loopbackExpected) {
          console.log(`[test=loopback] Session ack(open) received; streaming ${LOOPBACK_TOTAL_BYTES} bytes...`);
          let off = 0;
          const pump = () => {
            if (ws.closed || off >= loopbackExpected.length) return;
            const end = Math.min(off + LOOPBACK_CHUNK_BYTES, loopbackExpected.length);
            ws.sendBinary(loopbackExpected.subarray(off, end));
            off = end;
            setTimeout(pump, 5);
          };
          setTimeout(pump, 20);
        } else if (opts.test === 'loopback' && msg.id === loopbackSessionId && msg.state === 'closed') {
          console.log(`[test=loopback] Session ack(closed) received cleanly (${msg.id})`);
        }
      } else if (msg.type === 'credit') {
        console.log(`[ws#${ws.id}] flow-control credit: id=${msg.id} written=${msg.written}`);
      } else if (msg.type === 'button') {
        console.log(`[ws#${ws.id}] button event: press=${msg.press}`);
      } else if (msg.type === 'status') {
        console.log(`[ws#${ws.id}] status update: link=${msg.link} baud=${msg.serialBaud} ready=${msg.serialReady}`);
      }
    };

    ws.onBinary = (buf) => {
      if (!ws.authenticated) {
        console.warn(`[ws#${ws.id}] ignoring binary frame before authentication`);
        return;
      }

      if (opts.test === 'loopback' && loopbackExpected) {
        for (let i = 0; i < buf.length; i++) {
          const idx = loopbackRxOffset + i;
          if (idx >= loopbackExpected.length) {
            console.error(`[test=loopback] FAIL: received extra byte at offset ${idx}`);
            ws.sendJson({ type: 'session', id: loopbackSessionId, state: 'closed' });
            return;
          }
          if (buf[i] !== loopbackExpected[idx]) {
            console.error(
              `[test=loopback] FAIL: mismatch at byte ${idx} (expected 0x${loopbackExpected[idx]
                .toString(16)
                .padStart(2, '0')}, got 0x${buf[i].toString(16).padStart(2, '0')})`
            );
            ws.sendJson({ type: 'session', id: loopbackSessionId, state: 'closed' });
            return;
          }
        }
        loopbackRxOffset += buf.length;
        if (loopbackRxOffset === loopbackExpected.length) {
          const elapsedMs = Date.now() - loopbackStartedAt;
          console.log(
            `[test=loopback] PASS: ${LOOPBACK_TOTAL_BYTES} bytes verified byte-for-byte in ${elapsedMs}ms`
          );
          ws.sendJson({ type: 'session', id: loopbackSessionId, state: 'closed' });
        }
        return;
      }

      if (tcpClient && !tcpClient.destroyed) {
        tcpClient.write(buf);
      }
    };

    ws.onClose = (code, reason) => {
      clearTimeout(authTimer);
      console.log(`[ws#${ws.id}] closed (code=${code}${reason ? `, reason=${reason}` : ''})`);
      if (activeWs === ws) {
        activeWs = null;
      }
    };
  }

  function handleUpgrade(req, socket) {
    const urlPath = (req.url || '').split('?')[0];
    if (urlPath !== opts.path) {
      socket.write('HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }

    const authHdr = parseDksBridgeAuthHeader(req.headers['authorization'] || '');
    if (!authHdr.ok) {
      console.warn(`[auth] Rejected upgrade to ${urlPath} (${authHdr.reason})`);
      socket.write('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }

    if (pinnedDeviceId && authHdr.deviceId !== pinnedDeviceId) {
      console.warn(`[auth] Rejected unknown deviceId=${authHdr.deviceId}`);
      socket.write('HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }

    const wsKey = req.headers['sec-websocket-key'];
    if (!wsKey) {
      socket.write('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }

    const accept = crypto
      .createHash('sha1')
      .update(wsKey + WS_MAGIC)
      .digest('base64');

    socket.write(
      'HTTP/1.1 101 Switching Protocols\r\n' +
        'Upgrade: websocket\r\n' +
        'Connection: Upgrade\r\n' +
        `Sec-WebSocket-Accept: ${accept}\r\n\r\n`
    );

    const id = nextConnId++;
    const ws = new WsConnection(socket, id);
    console.log(`[ws#${id}] upgraded deviceId=${authHdr.deviceId} from ${socket.remoteAddress}; sending challenge`);
    attachWsHandlers(ws, authHdr.deviceId, req.headers['host'] || '');
  }

  function startServer() {
    const useTls = Boolean(opts.tlsCert && opts.tlsKey);
    if (useTls) {
      server = https.createServer({
        cert: fs.readFileSync(opts.tlsCert),
        key: fs.readFileSync(opts.tlsKey),
      });
    } else {
      server = http.createServer();
    }

    server.on('request', (_req, res) => {
      res.writeHead(426, { 'Content-Type': 'text/plain' });
      res.end('Upgrade Required');
    });

    server.on('upgrade', handleUpgrade);

    server.listen(opts.port, opts.host, () => {
      const scheme = useTls ? 'wss' : 'ws';
      console.log(
        `Mock bridge server listening on ${scheme}://${opts.host}:${opts.port}${opts.path}` +
          (opts.test ? ` (test=${opts.test})` : '')
      );
    });
  }

  if (opts.tcpPort > 0) {
    let tcpSessionId = '';
    const tcpServer = net.createServer((sock) => {
      if (tcpClient && !tcpClient.destroyed) {
        tcpClient.destroy();
      }
      tcpClient = sock;
      console.log(`[tcp] client connected from ${sock.remoteAddress}`);
      if (activeWs && !activeWs.closed && activeWs.authenticated) {
        tcpSessionId = `tcp-${nextSessionSeq++}`;
        activeWs.sendJson({ type: 'session', id: tcpSessionId, state: 'open' });
      }
      sock.on('data', (chunk) => {
        if (activeWs && !activeWs.closed && activeWs.authenticated) {
          activeWs.sendBinary(chunk);
        }
      });
      sock.on('close', () => {
        console.log('[tcp] client disconnected');
        if (tcpClient === sock) {
          tcpClient = null;
          if (activeWs && !activeWs.closed && activeWs.authenticated) {
            activeWs.sendJson({ type: 'session', id: tcpSessionId, state: 'closed' });
          }
        }
      });
      sock.on('error', () => {
        if (tcpClient === sock) {
          tcpClient = null;
        }
      });
    });

    tcpServer.listen(opts.tcpPort, '127.0.0.1', () => {
      console.log(`TCP bridge listener active on 127.0.0.1:${opts.tcpPort}`);
    });
  }

  startServer();
}

if (import.meta.url === `file://${process.argv[1]}`) {
  runCli();
}
