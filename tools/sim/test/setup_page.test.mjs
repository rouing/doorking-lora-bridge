import test from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const HTML_PATH = path.resolve(__dirname, "../../../main/setup_page.html");

function extractScript(html) {
  const openIdx = html.indexOf("<script>");
  const closeIdx = html.indexOf("</script>");
  assert.ok(openIdx !== -1 && closeIdx > openIdx, "expected exact 1 <script> in setup_page.html");
  assert.equal(html.indexOf("<script>", openIdx + 8), -1, "expected exact 1 <script> in setup_page.html");
  return html.slice(openIdx + "<script>".length, closeIdx);
}

function createStubDom(search, infoPayload, postResponse = { ok: true, restart: true }) {
  const elements = new Map();
  const ids = [
    "deviceId",
    "claimRow",
    "claimCode",
    "boardVariant",
    "chipRev",
    "network",
    "server",
    "loginCard",
    "loginForm",
    "loginUser",
    "loginPass",
    "loginBtn",
    "loginMsg",
    "setupCard",
    "setupTitle",
    "setupForm",
    "serverUrl",
    "targetHost",
    "hostname",
    "wifiFields",
    "wifiSsid",
    "wifiPass",
    "wifiClear",
    "ethUseStatic",
    "staticFields",
    "ethIp",
    "ethNetmask",
    "ethGateway",
    "ethDns",
    "saveBtn",
    "identBtn",
    "logoutBtn",
    "statusMsg",
  ];

  let createdElements = 0;

  for (const id of ids) {
    const listeners = {};
    const classes = new Set();
    if (id === "loginCard" || id === "staticFields" || id === "wifiFields" || id === "identBtn" || id === "logoutBtn") {
      classes.add("hidden");
    }
    const el = {
      id,
      _textContent: "",
      value: "",
      checked: false,
      disabled: false,
      className: "",
      get textContent() {
        return this._textContent;
      },
      set textContent(v) {
        this._textContent = String(v);
      },
      set innerHTML(_v) {
        throw new Error("innerHTML must never be used");
      },
      classList: {
        add(c) { classes.add(c); },
        remove(c) { classes.delete(c); },
        contains(c) { return classes.has(c); },
        toggle(c, force) {
          if (force === undefined) {
            if (classes.has(c)) classes.delete(c);
            else classes.add(c);
          } else if (force) {
            classes.add(c);
          } else {
            classes.delete(c);
          }
        },
      },
      addEventListener(evt, fn) {
        listeners[evt] = listeners[evt] || [];
        listeners[evt].push(fn);
      },
      dispatch(evt, evObj = { preventDefault() {} }) {
        for (const fn of listeners[evt] || []) {
          fn(evObj);
        }
      },
    };
    elements.set(id, el);
  }

  const fetchCalls = [];
  const replaceStateCalls = [];
  const locationObj = {
    pathname: "/",
    search,
  };

  const sandbox = {
    URLSearchParams,
    TextEncoder,
    TextDecoder,
    Uint8Array,
    Uint32Array,
    BigInt,
    crypto: {
      getRandomValues(arr) {
        return crypto.webcrypto.getRandomValues(arr);
      },
    },
    document: {
      readyState: "complete",
      getElementById(id) {
        return elements.get(id) || null;
      },
      createElement() {
        createdElements++;
        return {};
      },
      addEventListener() {},
    },
    location: locationObj,
    history: {
      replaceState(_state, _title, url) {
        replaceStateCalls.push(url);
        locationObj.search = "";
      },
    },
    fetch(url, opts = {}) {
      fetchCalls.push({ url, opts });
      if (url === "/api/prov/info") {
        return Promise.resolve({
          ok: true,
          json: () => Promise.resolve(infoPayload),
        });
      }
      return Promise.resolve({
        ok: true,
        json: () => Promise.resolve(postResponse),
      });
    },
  };

  return { sandbox, elements, fetchCalls, replaceStateCalls, locationObj, getCreatedElements: () => createdElements };
}

async function runSetupPage(search, infoPayload, postResponse) {
  const html = fs.readFileSync(HTML_PATH, "utf8");
  const script = extractScript(html);
  const env = createStubDom(search, infoPayload, postResponse);
  vm.runInNewContext(script, env.sandbox);
  await new Promise((r) => setTimeout(r, 10));
  return env;
}

test("setup_page renders XSS payloads via textContent/value only with zero element creation", async () => {
  const xss = "<img src=x onerror=alert(1)>";
  const env = await runSetupPage(
    `?serverUrl=${encodeURIComponent(xss)}`,
    {
      ok: true,
      deviceId: "0123456789abcdef",
      firmware: "1.0.0",
      boardVariant: "p4-eth",
      chipRev: "3.1",
      linked: false,
      claimCode: "ABCD-EFGH",
      network: { link: "ethernet", ipv4Mode: "dhcp", hostname: "dks-bridge" },
      server: { url: xss, stage: "dns", state: "pending" },
    }
  );

  assert.equal(env.getCreatedElements(), 0);
  assert.equal(env.elements.get("server").textContent.includes(xss), true);
  assert.equal(env.elements.get("serverUrl").value, xss);
  assert.equal(env.elements.get("claimCode").textContent, "ABCD-EFGH");
  assert.deepEqual(env.replaceStateCalls, ["/"]);
  assert.equal(env.locationObj.search, "");
  assert.equal(env.fetchCalls.length, 1);
  assert.equal(env.fetchCalls[0].url, "/api/prov/info");
});

test("setup_page ignores invalid ?serverUrl= values (wrong port, @, query, path)", async () => {
  const invalidUrls = [
    "wss://evil.com:8443/api/bridge/v1",
    "wss://user@evil.com/api/bridge/v1",
    "wss://evil.com/api/bridge/v1?x=1",
    "wss://evil.com/other/path",
    "http://evil.com/api/bridge/v1",
  ];

  for (const bad of invalidUrls) {
    const env = await runSetupPage(`?serverUrl=${encodeURIComponent(bad)}`, {
      ok: true,
      deviceId: "0123456789abcdef",
      boardVariant: "p4-eth",
      chipRev: "3.1",
      linked: false,
      claimCode: "ABCD-EFGH",
      network: { link: "ethernet", ipv4Mode: "dhcp", hostname: "dks-bridge" },
      server: { url: "", stage: "no_network", state: "unknown" },
    });

    assert.equal(env.elements.get("serverUrl").value, "", `should ignore ${bad}`);
    assert.equal(env.elements.get("targetHost").textContent, "");
    assert.equal(env.elements.get("statusMsg").textContent, "The link carried an invalid server address.");
    assert.deepEqual(env.replaceStateCalls, ["/"]);
    assert.equal(env.fetchCalls.length, 1);
  }
});

test("setup_page fills valid ?serverUrl= into input.value + targetHost without auto-submitting", async () => {
  const validUrl = "wss://bridge.example.com:443/api/bridge/v1";
  const env = await runSetupPage(`?serverUrl=${encodeURIComponent(validUrl)}`, {
    ok: true,
    deviceId: "0123456789abcdef",
    boardVariant: "p4-wifi6",
    chipRev: "3.1",
    linked: false,
    claimCode: "WXYZ-2345",
    network: { link: "ethernet", ipv4Mode: "dhcp", hostname: "dks-bridge" },
    server: { url: "wss://old.example.com/api/bridge/v1", stage: "connected", state: "unassigned" },
  });

  assert.equal(env.elements.get("serverUrl").value, validUrl);
  assert.match(env.elements.get("targetHost").textContent, /bridge\.example\.com/);
  assert.deepEqual(env.replaceStateCalls, ["/"]);
  assert.equal(env.locationObj.search, "");
  assert.equal(env.fetchCalls.length, 1, "must NOT auto-submit POST /api/prov/cmd");
});

test("setup_page ignores ?serverUrl= when info.linked === true", async () => {
  const validUrl = "wss://bridge.example.com/api/bridge/v1";
  const env = await runSetupPage(`?serverUrl=${encodeURIComponent(validUrl)}`, {
    ok: true,
    deviceId: "0123456789abcdef",
    boardVariant: "p4-eth",
    chipRev: "3.1",
    linked: true,
    network: { link: "ethernet", ipv4Mode: "dhcp", hostname: "dks-bridge" },
    server: { url: "wss://prod.example.com/api/bridge/v1", stage: "connected", state: "assigned" },
  });

  assert.equal(env.elements.get("serverUrl").value, "wss://prod.example.com/api/bridge/v1");
  assert.notEqual(env.elements.get("serverUrl").value, validUrl);
  assert.equal(env.elements.get("setupCard").classList.contains("hidden"), true);
  assert.equal(env.elements.get("loginCard").classList.contains("hidden"), false);
  assert.deepEqual(env.replaceStateCalls, ["/"]);
  assert.equal(env.fetchCalls.length, 1);
});

test("setup_page omits serverUrl when empty or unchanged from loaded info.server.url", async () => {
  const loadedUrl = "wss://prod.example.com/api/bridge/v1";
  const env = await runSetupPage("", {
    ok: true,
    deviceId: "0123456789abcdef",
    boardVariant: "p4-eth",
    chipRev: "3.1",
    linked: false,
    claimCode: "ABCD-EFGH",
    network: { link: "ethernet", ipv4Mode: "dhcp", hostname: "dks-bridge" },
    server: { url: loadedUrl, stage: "connected", state: "unassigned" },
  });

  // Case 1: unchanged from loaded info.server.url
  env.elements.get("hostname").value = "dks-bridge-2";
  env.elements.get("setupForm").dispatch("submit");
  await new Promise((r) => setTimeout(r, 10));

  assert.equal(env.fetchCalls.length, 2);
  const body1 = JSON.parse(env.fetchCalls[1].opts.body);
  assert.equal("serverUrl" in body1, false, "unchanged serverUrl must be omitted");
  assert.equal(body1.hostname, "dks-bridge-2");

  // Case 2: empty input
  env.elements.get("serverUrl").value = "";
  env.elements.get("setupForm").dispatch("submit");
  await new Promise((r) => setTimeout(r, 10));

  assert.equal(env.fetchCalls.length, 3);
  const body2 = JSON.parse(env.fetchCalls[2].opts.body);
  assert.equal("serverUrl" in body2, false, "empty serverUrl must be omitted");

  // Case 3: changed valid URL
  const newUrl = "wss://new.example.com/api/bridge/v1";
  env.elements.get("serverUrl").value = newUrl;
  env.elements.get("setupForm").dispatch("submit");
  await new Promise((r) => setTimeout(r, 10));

  assert.equal(env.fetchCalls.length, 4);
  const body3 = JSON.parse(env.fetchCalls[3].opts.body);
  assert.equal(body3.serverUrl, newUrl);
});
