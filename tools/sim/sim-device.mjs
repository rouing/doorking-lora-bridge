import { WebSocket } from 'ws';
import {
  BRIDGE_WS_PATH,
  buildCredit,
  buildHello,
  buildSessionAck,
  computeClaimCodeHash,
  generateClaimCode,
  generateDeviceKeyPair,
  getCloseBackoffSeconds,
  getHttpBackoffSeconds,
  parseWssUrl,
  signAuthPayload,
  validateSessionMsg,
} from './protocol.mjs';

export class SimDevice {
  constructor(options = {}) {
    this.url = options.url ?? 'wss://bridge.example.test/api/bridge/v1';
    this.connectHost = options.connectHost ?? null;
    this.connectPort = options.connectPort ?? null;
    this.ca = options.ca ?? undefined;
    this.rejectUnauthorized = options.rejectUnauthorized ?? true;

    this.firmware = options.firmware ?? '0.1.0-sim';
    this.boardVariant = options.boardVariant ?? 'p4-eth';
    this.chipRev = options.chipRev ?? '3.0';
    this.keySource = options.keySource ?? 'nvs_sw';
    this.link =
      options.link ?? (this.boardVariant === 'p4-wifi6' ? 'wifi' : 'ethernet');
    this.serialReady = options.serialReady ?? true;
    this.linked = options.linked ?? false;
    this.localUserGen = options.localUserGen ?? 0;
    this.features =
      options.features ?? this._defaultFeatures(this.boardVariant, this.keySource);

    this.keys = options.keys ?? generateDeviceKeyPair();
    this.deviceId = this.keys.deviceId;
    this.claimCode =
      options.claimCode ?? (this.linked ? null : generateClaimCode());

    this.ws = null;
    this.activeSessionId = null;
    this.sessionWritten = 0;
    this.receivedBinary = [];
    this.welcomed = false;
    this.authSent = false;
    this.challengeCount = 0;
    this.lastCloseCode = null;
    this.lastHttpStatus = null;
    this.lastBackoffS = null;
    this.lastError = null;
    this.serverStates = [];
    this._waiters = new Map();
  }

  _defaultFeatures(boardVariant, keySource) {
    const f = [];
    if (boardVariant === 'p4-wifi6') {
      f.push('wifi', 'ble');
    }
    if (keySource === 'ecdsa_efuse') {
      f.push('hw_ecdsa');
    }
    f.push('local_setup_page', 'admin');
    return f;
  }

  getClaimCodeHash() {
    if (this.linked || !this.claimCode) return undefined;
    return computeClaimCodeHash(this.deviceId, this.claimCode);
  }

  setLinked(linked) {
    this.linked = Boolean(linked);
    if (this.linked) {
      this.claimCode = null;
    } else if (!this.claimCode) {
      this.claimCode = generateClaimCode();
    }
  }

  _resolveWaiter(event, val) {
    const list = this._waiters.get(event);
    if (list && list.length > 0) {
      const fn = list.shift();
      fn(val);
    }
  }

  waitFor(event, timeoutMs = 5000) {
    if (event === 'welcome' && this.welcomed) return Promise.resolve(true);
    if (event === 'close' && this.lastCloseCode !== null) {
      return Promise.resolve(this.lastCloseCode);
    }
    if (event === 'unexpected-response' && this.lastHttpStatus !== null) {
      return Promise.resolve(this.lastHttpStatus);
    }
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        reject(new Error(`SimDevice timed out waiting for ${event}`));
      }, timeoutMs);
      const list = this._waiters.get(event) ?? [];
      list.push((val) => {
        clearTimeout(timer);
        resolve(val);
      });
      this._waiters.set(event, list);
    });
  }

  connect() {
    const parsed = parseWssUrl(this.url);
    if (!parsed) {
      throw new Error(`Invalid DC-1 serverUrl: ${this.url}`);
    }

    this.welcomed = false;
    this.authSent = false;
    this.challengeCount = 0;
    this.lastCloseCode = null;
    this.lastHttpStatus = null;
    this.lastBackoffS = null;
    this.lastError = null;
    this.activeSessionId = null;
    this.sessionWritten = 0;
    this.receivedBinary = [];

    const dialHost = this.connectHost ?? parsed.host;
    const dialPort = this.connectPort ?? parsed.port;
    const dialUrl = `wss://${dialHost}:${dialPort}${BRIDGE_WS_PATH}`;

    return new Promise((resolve, reject) => {
      let settled = false;
      const ws = new WebSocket(dialUrl, {
        ca: this.ca,
        rejectUnauthorized: this.rejectUnauthorized,
        servername: parsed.signedHost,
        followRedirects: false,
        headers: {
          Authorization: `DKS-Bridge ${this.deviceId}`,
          'User-Agent': `dks-bridge/${this.firmware}`,
        },
      });
      this.ws = ws;

      const sendJson = (obj) => {
        if (ws.readyState === WebSocket.OPEN) {
          ws.send(JSON.stringify(obj));
        }
      };

      ws.on('open', () => {
        if (!settled) {
          settled = true;
          resolve();
        }
      });

      ws.on('unexpected-response', (_req, res) => {
        this.lastHttpStatus = res.statusCode;
        this.lastBackoffS = getHttpBackoffSeconds(res.statusCode);
        res.resume();
        this._resolveWaiter('unexpected-response', res.statusCode);
        ws.terminate();
        if (!settled) {
          settled = true;
          resolve();
        }
      });

      ws.on('error', (err) => {
        this.lastError = err;
        this._resolveWaiter('error', err);
        if (!settled) {
          settled = true;
          reject(err);
        }
      });

      ws.on('close', (code) => {
        this.lastCloseCode = code;
        if (this.lastHttpStatus === null) {
          this.lastBackoffS = getCloseBackoffSeconds(code);
        }
        this.activeSessionId = null;
        this._resolveWaiter('close', code);
      });

      ws.on('message', (data, isBinary) => {
        if (isBinary) {
          if (this.activeSessionId === null) return;
          const buf = Buffer.from(data);
          this.receivedBinary.push(buf);
          this.sessionWritten += buf.length;
          sendJson(buildCredit(this.activeSessionId, this.sessionWritten));
          this._resolveWaiter('binary', buf);
          return;
        }

        let msg;
        try {
          msg = JSON.parse(data.toString('utf8'));
        } catch {
          return;
        }

        if (msg.type === 'challenge') {
          if (this.challengeCount > 0) return;
          this.challengeCount += 1;
          const signature = signAuthPayload({
            privateKey: this.keys.privateKey,
            host: parsed.signedHost,
            deviceId: this.deviceId,
            nonce: msg.nonce,
          });
          sendJson({
            type: 'auth',
            v: 1,
            deviceId: this.deviceId,
            publicKey: this.keys.publicKeySpkiBase64,
            signature,
          });
          this.authSent = true;
          return;
        }

        if (msg.type === 'welcome') {
          if (!this.authSent) return;
          this.welcomed = true;
          this.serverStates.push(msg.state);
          const hello = buildHello({
            firmware: this.firmware,
            boardVariant: this.boardVariant,
            chipRev: this.chipRev,
            keySource: this.keySource,
            link: this.link,
            serialReady: this.serialReady,
            linked: this.linked,
            localUserGen: this.localUserGen,
            claimCodeHash: this.getClaimCodeHash(),
            features: this.features,
          });
          sendJson(hello);
          this._resolveWaiter('welcome', msg);
          return;
        }

        if (!this.welcomed) return;

        if (msg.type === 'state') {
          this.serverStates.push(msg.state);
          this._resolveWaiter('state', msg.state);
          return;
        }

        if (msg.type === 'session') {
          if (!validateSessionMsg(msg)) return;
          if (msg.state === 'open') {
            this.activeSessionId = msg.id;
            this.sessionWritten = 0;
            sendJson(buildSessionAck(msg.id, 'open'));
            this._resolveWaiter('session_open', msg.id);
          } else if (msg.state === 'closed') {
            this.activeSessionId = null;
            sendJson(buildSessionAck(msg.id, 'closed'));
            this._resolveWaiter('session_closed', msg.id);
          }
        }
      });
    });
  }

  async disconnect(code = 1000) {
    if (!this.ws) return;
    if (
      this.ws.readyState === WebSocket.OPEN ||
      this.ws.readyState === WebSocket.CONNECTING
    ) {
      await new Promise((resolve) => {
        this.ws.once('close', resolve);
        this.ws.close(code);
      });
    }
    this.ws = null;
  }
}
