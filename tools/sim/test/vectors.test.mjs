import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import {
  CROCKFORD_ALPHABET,
  buildAuthSigningInput,
  computeClaimCodeHash,
  encodeClaimCode,
  generateDeviceKeyPair,
  getCloseBackoffRange,
  getCloseBackoffSeconds,
  getHttpBackoffSeconds,
  getSignedHost,
  isValidClaimCode,
  isValidWssUrl,
  shouldPersistBackoff,
  signAuthPayload,
  validateCredit,
  validateHello,
  validateSessionAck,
  validateSessionMsg,
  verifyAuthSignature,
} from '../protocol.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const claimVectors = JSON.parse(
  fs.readFileSync(path.join(__dirname, '../vectors/claim_code.json'), 'utf8'),
);
const protoVectors = JSON.parse(
  fs.readFileSync(path.join(__dirname, '../vectors/protocol.json'), 'utf8'),
);

test('claim_code.json: Crockford alphabet and 5-byte -> XXXX-XXXX -> SHA-256 vectors', () => {
  assert.equal(CROCKFORD_ALPHABET, claimVectors.alphabet);
  assert.equal(CROCKFORD_ALPHABET.length, 32);

  for (const c of claimVectors.cases) {
    const bytes = Buffer.from(c.bytesHex, 'hex');
    const code = encodeClaimCode(bytes);
    assert.equal(code, c.claimCode, c.name);
    assert.equal(isValidClaimCode(code), true, c.name);
    const hash = computeClaimCodeHash(claimVectors.deviceId, code);
    assert.equal(hash, c.claimCodeHash, c.name);
  }
});

test('claim_code.json: negative unhyphenated case and invalid formats', () => {
  const neg = claimVectors.negativeUnhyphenated;
  assert.equal(isValidClaimCode(neg.canonicalClaimCode), true);
  assert.equal(isValidClaimCode(neg.unhyphenatedClaimCode), false);

  const canonHash = computeClaimCodeHash(
    claimVectors.deviceId,
    neg.canonicalClaimCode,
  );
  const unhyphHash = computeClaimCodeHash(
    claimVectors.deviceId,
    neg.unhyphenatedClaimCode,
  );
  assert.equal(canonHash, neg.canonicalHash);
  assert.equal(unhyphHash, neg.unhyphenatedHash);
  assert.notEqual(canonHash, unhyphHash);

  for (const bad of claimVectors.invalidFormats) {
    assert.equal(isValidClaimCode(bad), false, `expected invalid: ${bad}`);
  }
});

test('protocol.json: valid and rejected wss:// URLs and signedHost', () => {
  for (const entry of protoVectors.urls.valid) {
    assert.equal(isValidWssUrl(entry.url), true, entry.url);
    assert.equal(getSignedHost(entry.url), entry.signedHost, entry.url);
  }
  for (const bad of protoVectors.urls.rejected) {
    assert.equal(isValidWssUrl(bad), false, `expected rejected: ${JSON.stringify(bad)}`);
    assert.equal(getSignedHost(bad), null, `expected null signedHost: ${bad}`);
  }
});

test('protocol.json: auth signature golden vector and tamper rejections', () => {
  const a = protoVectors.auth;
  assert.equal(buildAuthSigningInput(a.host, a.deviceId, a.nonce), a.signingInput);

  assert.equal(
    verifyAuthSignature({
      publicKeySpkiBase64: a.publicKeySpkiBase64,
      host: a.host,
      deviceId: a.deviceId,
      nonce: a.nonce,
      signatureBase64: a.signatureBase64,
    }),
    true,
  );

  // Wrong host rejected
  assert.equal(
    verifyAuthSignature({
      publicKeySpkiBase64: a.publicKeySpkiBase64,
      host: 'other.example.test',
      deviceId: a.deviceId,
      nonce: a.nonce,
      signatureBase64: a.signatureBase64,
    }),
    false,
  );

  // Wrong deviceId rejected
  assert.equal(
    verifyAuthSignature({
      publicKeySpkiBase64: a.publicKeySpkiBase64,
      host: a.host,
      deviceId: '0000000000000000',
      nonce: a.nonce,
      signatureBase64: a.signatureBase64,
    }),
    false,
  );

  // Runtime sign + verify round-trip
  const kp = generateDeviceKeyPair();
  const sig = signAuthPayload({
    privateKey: kp.privateKey,
    host: 'bridge.example.test',
    deviceId: kp.deviceId,
    nonce: 'test-nonce',
  });
  assert.equal(
    verifyAuthSignature({
      publicKeySpkiBase64: kp.publicKeySpkiBase64,
      host: 'bridge.example.test',
      deviceId: kp.deviceId,
      nonce: 'test-nonce',
      signatureBase64: sig,
    }),
    true,
  );
});

test('protocol.json: uint32 session_open / session_ack / credit vectors (incl. 2^32 - 1 vs 2^32)', () => {
  for (const s of protoVectors.sessions.valid) {
    assert.equal(validateSessionMsg(s), true, JSON.stringify(s));
  }
  for (const s of protoVectors.sessions.rejected) {
    assert.equal(validateSessionMsg(s), false, JSON.stringify(s));
  }
  for (const ack of protoVectors.sessions.validAcks) {
    assert.equal(validateSessionAck(ack), true, JSON.stringify(ack));
  }
  for (const ack of protoVectors.sessions.rejectedAcks) {
    assert.equal(validateSessionAck(ack), false, JSON.stringify(ack));
  }
  for (const cr of protoVectors.sessions.validCredits) {
    assert.equal(validateCredit(cr), true, JSON.stringify(cr));
  }
  for (const cr of protoVectors.sessions.rejectedCredits) {
    assert.equal(validateCredit(cr), false, JSON.stringify(cr));
  }
});

test('protocol.json: DC-27 hello p4-eth & p4-wifi6 valid and rejected vectors', () => {
  for (const h of protoVectors.hello.valid) {
    assert.equal(validateHello(h), true, JSON.stringify(h));
  }
  for (const h of protoVectors.hello.rejected) {
    assert.equal(validateHello(h), false, JSON.stringify(h));
  }
});

test('protocol.json: DC-4 and DC-7 close-code and HTTP status back-off tables', () => {
  for (const row of protoVectors.backoff.closeCodes) {
    const range = getCloseBackoffRange(row.code);
    assert.deepEqual(range, { minS: row.minS, maxS: row.maxS }, `close ${row.code}`);
    const secs = getCloseBackoffSeconds(row.code);
    assert.ok(secs >= row.minS && secs <= row.maxS, `close ${row.code}: ${secs}`);
    assert.equal(shouldPersistBackoff(secs), row.persist, `persist ${row.code}`);
  }
  for (const row of protoVectors.backoff.httpStatuses) {
    const secs = getHttpBackoffSeconds(row.status);
    assert.equal(secs, row.seconds, `http ${row.status}`);
    assert.equal(shouldPersistBackoff(secs), row.persist, `persist http ${row.status}`);
  }
});
