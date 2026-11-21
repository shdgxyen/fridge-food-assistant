// Run with: node web/check_dashboard.mjs
// Uses a small DOM adapter to test network/lifecycle behavior without dependencies.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import { gzipSync } from 'node:zlib';

const html = readFileSync(new URL('./index.html', import.meta.url), 'utf8');
const scripts = [...html.matchAll(/<script>([\s\S]*?)<\/script>/g)];
assert.equal(scripts.length, 1, 'A single inline script is required');
const source = scripts[0][1];
new vm.Script(source);
assert(!/<(?:script|link)\b[^>]*(?:src|href)=/i.test(html), 'No external scripts or styles');
assert(!/\b(?:innerHTML|outerHTML|insertAdjacentHTML)\b|document\.write\s*\(|\beval\s*\(/.test(source), 'User text must never reach HTML execution sinks');
assert(!/fetch\s*\(\s*['"]https?:/.test(source), 'Dashboard API must be same-origin');
assert(!/method\s*:\s*['"](?:POST|PUT|PATCH|DELETE)/i.test(source), 'Dashboard must be read-only');
assert(html.includes('font-size:16px'), 'Base font must remain at least 16 px');

class Element {
  constructor(tag, document) {
    this.tagName = tag.toUpperCase(); this.ownerDocument = document;
    this.children = []; this.dataset = {}; this.attributes = {};
    this.listeners = {}; this.hidden = false; this.disabled = false;
    this.value = ''; this.open = false; this._text = ''; this.className = '';
    this.classList = {
      add: name => { this.className = [...new Set(this.className.split(/\s+/).filter(Boolean).concat(name))].join(' '); },
      remove: name => { this.className = this.className.split(/\s+/).filter(n => n !== name).join(' '); }
    };
  }
  set textContent(value) { this._text = String(value); this.children = []; }
  get textContent() { return this._text + this.children.map(child => child.textContent).join(''); }
  setAttribute(name, value) { this.attributes[name] = String(value); if (name === 'class') this.className = value; }
  append(...nodes) {
    for (const node of nodes) {
      if (node.tagName === '#FRAGMENT') { this.append(...node.children); continue; }
      node.parentElement = this; this.children.push(node);
    }
  }
  replaceChildren(...nodes) { this.children = []; this._text = ''; this.append(...nodes); }
  addEventListener(name, fn) { (this.listeners[name] ||= []).push(fn); }
  dispatch(name) { for (const fn of this.listeners[name] || []) fn({ target: this }); }
  querySelectorAll(selector) {
    const result = [];
    const matches = node => selector === 'details[open]' ? node.tagName === 'DETAILS' && node.open : node.tagName.toLowerCase() === selector;
    const walk = node => { for (const child of node.children) { if (matches(child)) result.push(child); walk(child); } };
    walk(this); return result;
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
  focus() { this.ownerDocument.activeElement = this; }
}

function harness(search = '') {
  const nodes = new Map(), documentListeners = {}, windowListeners = {}, timers = new Map(), requests = [];
  let nextTimer = 0;
  const document = {
    visibilityState: 'visible', activeElement: null,
    getElementById: id => { assert(nodes.has(id), `Missing HTML node: ${id}`); return nodes.get(id); },
    createElement: tag => new Element(tag, document),
    createDocumentFragment: () => new Element('#fragment', document),
    addEventListener: (name, fn) => { (documentListeners[name] ||= []).push(fn); }
  };
  for (const match of html.matchAll(/<([a-z][a-z0-9-]*)\b([^>]*\bid="([^"]+)"[^>]*)>/gi)) {
    const node = new Element(match[1], document);
    node.hidden = /\bhidden\b/.test(match[2]); nodes.set(match[3], node);
  }
  nodes.get('filter').value = 'all'; nodes.get('sort').value = 'expiry';
  const window = { location: { search }, addEventListener: (name, fn) => { (windowListeners[name] ||= []).push(fn); } };
  const fetch = (url, options) => new Promise((resolve, reject) => {
    const request = { url, options, resolve: payload => resolve({ ok: true, status: 200, text: async () => JSON.stringify(payload) }), reject };
    options.signal.addEventListener('abort', () => reject(new Error('aborted')), { once: true });
    requests.push(request);
  });
  vm.runInNewContext(source, {
    document, window, fetch, AbortController, URLSearchParams, Date, console,
    setTimeout: (fn, delay) => { const id = ++nextTimer; timers.set(id, { fn, delay }); return id; },
    clearTimeout: id => timers.delete(id)
  });
  return {
    nodes, requests, timers, document,
    node: id => nodes.get(id),
    trigger: (id, event) => nodes.get(id).dispatch(event),
    fireTimer: delay => { const match = [...timers].find(([, timer]) => timer.delay === delay); assert(match, `No pending ${delay} ms timer`); timers.delete(match[0]); match[1].fn(); },
    visibility: state => { document.visibilityState = state; for (const fn of documentListeners.visibilitychange || []) fn(); },
    windowEvent: name => { for (const fn of windowListeners[name] || []) fn(); }
  };
}
const flush = () => new Promise(resolve => setImmediate(resolve));
const record = (id, extra = {}) => ({ id, name: '食物 ' + id, quantity: 1, produced_on: '2026-11-15', expires_on: '2026-11-24', stored_on: '2026-11-20', opened_on: '', opened_expires_on: '', effective_expires_on: '2026-11-24', days_remaining: 3, status: 'in_date', opened_deadline_unknown: false, ...extra });
const fixture = items => ({ device: { name: '测试设备', firmware: 'test', ip: '192.168.1.12', uptime_s: 3601, clock_valid: true, local_date: '2026-11-21', battery: { available: true, voltage_v: 3.86, level: 'medium', method: 'voltage_estimate' } }, inventory: { revision: 1, items } });
const cards = app => app.node('food-grid').children;

// The public default always attempts the real device, including on the first failure.
const offline = harness();
assert.equal(offline.requests.length, 1);
assert.equal(cards(offline).length, 0);
assert.equal(offline.requests[0].url, '/api/state');
assert.equal(offline.requests[0].options.method, 'GET');
offline.trigger('refresh', 'click');
assert.equal(offline.requests.length, 1, 'Manual refresh must not overlap an active request');
offline.requests[0].reject(new Error('offline')); await flush();
assert.equal(cards(offline).length, 0, 'First failure must never invent sample data');
assert.equal(offline.node('connection').dataset.state, 'offline');
assert(offline.node('demo-notice').hidden);

// A real successful response is kept through both network errors and invalid payloads.
const live = harness();
const payload = fixture([record(2, { name: '<img src=x onerror=alert(1)>', quantity: 2 }), record(1, { name: '酸奶', expires_on: '2026-11-20', effective_expires_on: '2026-11-20', days_remaining: -1, status: 'expired' })]);
live.requests[0].resolve(payload); await flush();
assert.equal(live.node('connection').dataset.state, 'online');
assert.equal(cards(live).length, 2);
assert.equal(live.node('stat-quantity').textContent, '3');
assert.equal(live.node('stat-expired').textContent, '1');
assert(cards(live)[1].textContent.includes('<img src=x onerror=alert(1)>'), 'Names remain literal text');
assert.equal(live.node('food-grid').querySelectorAll('img').length, 0);
assert.equal(live.node('battery-voltage').textContent, '3.86');
const details = cards(live)[0].querySelector('details'); details.open = true; details.querySelector('summary').focus();
live.fireTimer(2000); live.requests.at(-1).reject(new Error('lost_wifi')); await flush();
assert.equal(cards(live).length, 2, 'Offline state preserves last inventory');
assert.equal(live.node('connection').dataset.state, 'offline');
assert(live.node('connection-notice').textContent.includes('保留上次'));
assert(live.node('update-info').textContent.includes('上次更新'));
live.fireTimer(2000); live.requests.at(-1).resolve({ device: {}, inventory: { revision: 2, items: [{}] } }); await flush();
assert.equal(cards(live).length, 2, 'Malformed payload must not replace last state');
live.fireTimer(2000); live.requests.at(-1).resolve({ ...payload, inventory: { ...payload.inventory, revision: 2, items: payload.inventory.items.map(item => ({ ...item, quantity: 3 })) } }); await flush();
assert.equal(live.node('connection').dataset.state, 'online');
assert(cards(live)[0].querySelector('details').open, 'Expanded details survive a data update');
assert.equal(live.document.activeElement.tagName, 'SUMMARY', 'Keyboard focus survives an update');

// Hidden/abandoned pages stop polling and abort active work. Visibility return resumes.
live.fireTimer(2000); const interrupted = live.requests.at(-1);
live.visibility('hidden'); await flush();
assert(interrupted.options.signal.aborted);
assert.equal(live.timers.size, 0);
const previousCalls = live.requests.length;
live.trigger('refresh', 'click'); assert.equal(live.requests.length, previousCalls);
live.visibility('visible'); assert.equal(live.requests.length, previousCalls + 1);
live.requests.at(-1).resolve(payload); await flush();
live.windowEvent('pagehide'); assert.equal(live.timers.size, 0);
live.windowEvent('pageshow'); assert.equal(live.requests.length, previousCalls + 2);
live.fireTimer(5000); await flush();
assert(live.requests.at(-1).options.signal.aborted, 'Requests must time out');
assert.equal(live.node('connection').dataset.state, 'offline');
assert.equal(cards(live).length, 2);

// Invalid time disables expiry judgments while retaining labels and dates.
const time = harness(); const unsynced = fixture([record(1, { status: 'expired', days_remaining: -2 })]);
unsynced.device.clock_valid = false; time.requests[0].resolve(unsynced); await flush();
assert.equal(time.node('stat-expired').textContent, '—');
assert(cards(time)[0].textContent.includes('待校时'));
assert(!cards(time)[0].textContent.includes('已超 2 天'));
assert(!time.node('clock-notice').hidden);

// Storage failure is independent of network reachability; never report a healthy empty book.
const storage = harness();
const broken = fixture([]); broken.inventory.storage_ready = false; broken.inventory.storage_error = '读取失败 <b>test</b>';
storage.requests[0].resolve(broken); await flush();
assert.equal(storage.node('connection').dataset.state, 'online');
assert(!storage.node('storage-notice').hidden);
assert.equal(storage.node('stat-batches').textContent, '—');
assert.equal(storage.node('empty-title').textContent, '无法读取本地账本');
assert(storage.node('storage-notice').textContent.includes('<b>test</b>'));
assert.equal(storage.node('storage-notice').querySelectorAll('b').length, 0);
storage.fireTimer(2000); storage.requests.at(-1).resolve(payload); await flush();
assert(storage.node('storage-notice').hidden); assert.equal(cards(storage).length, 2);
storage.fireTimer(2000); storage.requests.at(-1).resolve(broken); await flush();
assert.equal(cards(storage).length, 2, 'Storage failures retain last valid inventory');
assert.equal(storage.node('stat-expired').textContent, '—');
assert(storage.node('update-info').textContent.includes('上次有效记录'));
storage.fireTimer(2000); storage.requests.at(-1).resolve(fixture([])); await flush();
assert.equal(cards(storage).length, 0, 'A valid empty inventory can replace old records');
storage.fireTimer(2000); storage.requests.at(-1).resolve(broken); await flush();
assert.equal(storage.node('empty-title').textContent, '无法读取本地账本');

// Demo is opt-in, isolated from network, and exercises search/filter and effective expiry.
const demo = harness('?demo=1');
assert.equal(demo.requests.length, 0);
assert.equal(demo.timers.size, 0);
assert(!demo.node('demo-notice').hidden);
assert.equal(demo.node('connection').dataset.state, 'demo');
assert.equal(cards(demo).length, 6);
assert.equal(demo.node('stat-quantity').textContent, '9');
assert.equal(demo.node('stat-soon').textContent, '3');
assert.deepEqual(cards(demo).map(card => card.querySelector('details').dataset.id), ['1', '2', '3', '6', '4', '5']);
demo.node('search').value = '牛奶'; demo.trigger('search', 'input'); assert.equal(cards(demo).length, 2);
demo.node('search').value = ''; demo.node('filter').value = 'opened'; demo.trigger('filter', 'change');
assert.equal(cards(demo).length, 2);
assert(demo.node('food-grid').textContent.includes('开封后的期限尚未登记'));
demo.node('search').value = '不存在'; demo.trigger('search', 'input');
assert.equal(cards(demo).length, 0); assert(!demo.node('empty').hidden);
assert.equal(harness('?demo=true').requests.length, 1, 'Only the explicit value demo=1 enables fixtures');

console.log('PASS: syntax, read-only/same-origin, explicit demo, XSS text rendering, filtering/sorting, time validity, offline/storage failure retention, malformed responses, focus retention, no overlap, timeout, hidden pause, page restore.');
console.log(`HTML: ${Buffer.byteLength(html)} bytes; gzip: ${gzipSync(html).length} bytes.`);
