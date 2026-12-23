// The browser side of JavaScript: window, document and the DOM classes, built
// on the small native functions in N (js.c). tools/gen_prelude.py turns this
// file into prelude_js.h.
(function (N) {
'use strict';
const G = globalThis, W = N.wants = Object.create(null), hid = v => ({ value: v, writable: true, configurable: true, enumerable: false });
const def = (o, props) => { for (const k of Reflect.ownKeys(props)) Object.defineProperty(o, k, hid(props[k])); return o; };
const getters = (o, props) => { for (const k in props) { const p = props[k]; Object.defineProperty(o, k, { get: p[0] || p, set: p[1], configurable: true, enumerable: true }); } return o; };
const str = v => String(v), act = N.act, noop = () => {};
class DOMException extends Error { constructor(m, n) { super(m); def(this, { name: n || 'Error' }); } get code() { return 0; } }

// --- Events ---
const L = Symbol('listeners');
class Event {
  constructor(type, o = {}) {
    this.type = str(type); this.bubbles = !!o.bubbles; this.cancelable = !!o.cancelable; this.composed = !!o.composed;
    this.target = this.currentTarget = null; this.eventPhase = 0; this.defaultPrevented = false; this.timeStamp = performance.now(); this.isTrusted = false;
    def(this, { _stop: 0, _path: [] });
  }
  preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
  stopPropagation() { this._stop = Math.max(this._stop, 1); }
  stopImmediatePropagation() { this._stop = 2; }
  composedPath() { return this._path.slice(); }
  initEvent(t, b, c) { this.type = t; this.bubbles = !!b; this.cancelable = !!c; }
  get srcElement() { return this.target; }
  get returnValue() { return !this.defaultPrevented; }
  set returnValue(v) { if (!v) this.preventDefault(); }
  get cancelBubble() { return this._stop > 0; }
  set cancelBubble(v) { if (v) this.stopPropagation(); }
}
Object.assign(Event, { NONE: 0, CAPTURING_PHASE: 1, AT_TARGET: 2, BUBBLING_PHASE: 3 });
const evClass = (name, base, fields) => {
  const C = { [name]: class extends base { constructor(t, o = {}) { super(t, o); for (const k in fields) this[k] = o && o[k] !== undefined ? o[k] : fields[k]; } } }[name];
  G[name] = C; return C;
};
const CustomEvent = evClass('CustomEvent', Event, { detail: null });
CustomEvent.prototype.initCustomEvent = function (t, b, c, d) { this.initEvent(t, b, c); this.detail = d; };
const UIEvent = evClass('UIEvent', Event, { view: null, detail: 0 });
const mods = { ctrlKey: false, shiftKey: false, altKey: false, metaKey: false };
const MouseEvent = evClass('MouseEvent', UIEvent, { ...mods, clientX: 0, clientY: 0, screenX: 0, screenY: 0, button: 0, buttons: 0, relatedTarget: null });
getters(MouseEvent.prototype, { pageX() { return this.clientX + scrollX; }, pageY() { return this.clientY + scrollY; }, x() { return this.clientX; }, y() { return this.clientY; }, which() { return this.button + 1; },
  offsetX() { const r = this.target && this.target.getBoundingClientRect ? this.target.getBoundingClientRect() : { left: 0 }; return this.clientX - r.left; },
  offsetY() { const r = this.target && this.target.getBoundingClientRect ? this.target.getBoundingClientRect() : { top: 0 }; return this.clientY - r.top; } });
const PointerEvent = evClass('PointerEvent', MouseEvent, { pointerId: 1, pointerType: 'mouse', isPrimary: true, width: 1, height: 1, pressure: 0 });
const KeyboardEvent = evClass('KeyboardEvent', UIEvent, { ...mods, key: '', code: '', keyCode: 0, which: 0, charCode: 0, location: 0, repeat: false, isComposing: false });
const InputEvent = evClass('InputEvent', UIEvent, { data: null, inputType: 'insertText', isComposing: false });
const FocusEvent = evClass('FocusEvent', UIEvent, { relatedTarget: null });
evClass('WheelEvent', MouseEvent, { deltaX: 0, deltaY: 0, deltaZ: 0, deltaMode: 0 });
evClass('TouchEvent', UIEvent, { touches: [], targetTouches: [], changedTouches: [] });
evClass('ErrorEvent', Event, { message: '', filename: '', lineno: 0, colno: 0, error: null });
evClass('PromiseRejectionEvent', Event, { promise: null, reason: null });
evClass('PopStateEvent', Event, { state: null }); evClass('HashChangeEvent', Event, { oldURL: '', newURL: '' });
evClass('MessageEvent', Event, { data: null, origin: '', lastEventId: '', source: null, ports: [] });
evClass('ProgressEvent', Event, { lengthComputable: false, loaded: 0, total: 0 });
evClass('StorageEvent', Event, { key: null, oldValue: null, newValue: null, url: '', storageArea: null });
evClass('SubmitEvent', Event, { submitter: null }); evClass('AnimationEvent', Event, { animationName: '', elapsedTime: 0 }); evClass('TransitionEvent', Event, { propertyName: '', elapsedTime: 0 });
evClass('ClipboardEvent', Event, { clipboardData: null }); evClass('PageTransitionEvent', Event, { persisted: false });

const report = e => { const m = e && e.message !== undefined ? (e.name || 'Error') + ': ' + e.message : str(e); act(19, 'Uncaught ' + m + (e && e.stack ? '\n' + e.stack : ''));
  const h = G.onerror; if (typeof h === 'function') try { h.call(G, m, location.href, 0, 0, e); } catch (_) {} };
const handler = (o, type) => { // onclick = ... or onclick="..."
  const k = 'on' + type, p = Object.prototype.hasOwnProperty.call(o, k) ? o[k] : undefined;
  if (typeof p === 'function') return p;
  if (p === undefined && o instanceof Element) {
    const src = N.attr(o, k); if (src === null) return null;
    const c = o['_a' + k]; if (c && c[0] === src) return c[1];
    let f = null; try { f = new Function('event', 'with(document){with(this){' + src + '\n}}'); } catch (e) { report(e); }
    def(o, { ['_a' + k]: [src, f] }); return f;
  }
  return null;
};
class EventTarget {
  addEventListener(type, fn, o) {
    if (!fn) return; type = str(type); W[type] = true;
    if (!this[L]) Object.defineProperty(this, L, hid(new Map()));
    const cap = typeof o === 'object' && o ? !!o.capture : !!o, l = this[L].get(type) || [];
    if (l.some(x => x.fn === fn && x.cap === cap)) return;
    const e = { fn, cap, once: !!(o && o.once), passive: !!(o && o.passive) };
    this[L].set(type, l.concat(e));
    if (o && o.signal) o.signal.addEventListener('abort', () => this.removeEventListener(type, fn, cap));
  }
  removeEventListener(type, fn, o) {
    const m = this[L]; if (!m || !m.has(type)) return; const cap = typeof o === 'object' && o ? !!o.capture : !!o;
    m.set(type, m.get(type).filter(x => x.fn !== fn || x.cap !== cap));
  }
  dispatchEvent(ev) {
    const path = [this];
    if (this instanceof Node) { let n = this; while ((n = n.parentNode)) path.push(n); if (path[path.length - 1] === document && ev.type !== 'load') path.push(G); }
    ev.target = this; ev._path = path; ev._stop = 0;
    const call = (o, cap) => {
      ev.currentTarget = o;
      const run = (f, th) => { try { const r = typeof f === 'function' ? f.call(th, ev) : f.handleEvent(ev); return r; } catch (e) { report(e); } };
      const l = o[L] && o[L].get(ev.type);
      if (!cap) { const h = handler(o, ev.type); if (h) { const r = run(h, o); if (r === false) ev.preventDefault(); } }
      if (l) for (const x of l) { if (x.cap !== cap || ev._stop === 2) continue; if (x.once) o.removeEventListener(ev.type, x.fn, x.cap); run(x.fn, o); }
    };
    for (let i = path.length - 1; i >= 0 && !ev._stop; --i) { ev.eventPhase = i ? 1 : 2; call(path[i], true); }
    for (let i = 0; i < path.length && !ev._stop && (i === 0 || ev.bubbles); ++i) { ev.eventPhase = i ? 3 : 2; call(path[i], false); }
    ev.eventPhase = 0; ev.currentTarget = null;
    return !ev.defaultPrevented;
  }
}
const KEYS = { 8: ['Backspace', 8], 9: ['Tab', 9], 10: ['Enter', 13], 27: ['Escape', 27], 127: ['Delete', 46], 0x11: ['ArrowUp', 38], 0x12: ['ArrowDown', 40], 0x13: ['ArrowLeft', 37], 0x14: ['ArrowRight', 39],
  0x1C: ['Home', 36], 0x1D: ['End', 35], 0x1E: ['PageUp', 33], 0x1F: ['PageDown', 34], 32: [' ', 32] };
N.fire = (n, type, i = {}) => { // called by the browser
  let o = { bubbles: i.b !== 0, cancelable: true, view: G }, C = Event;
  if (i.x !== undefined || type === 'click') { C = type[0] === 'p' ? PointerEvent : MouseEvent; Object.assign(o, { clientX: i.x | 0, clientY: i.y | 0, screenX: i.x | 0, screenY: i.y | 0, detail: 1, buttons: type.endsWith('down') ? 1 : 0 }); }
  else if (i.k !== undefined) {
    C = KeyboardEvent; const k = KEYS[i.k];
    if (k) Object.assign(o, { key: k[0], keyCode: k[1], code: k[0] === ' ' ? 'Space' : k[0] });
    else if (i.k < 27) { const c = String.fromCharCode(i.k + 96); Object.assign(o, { key: c, ctrlKey: true, keyCode: i.k + 64, code: 'Key' + c.toUpperCase() }); }
    else { const c = String.fromCharCode(i.k), u = c.toUpperCase(); Object.assign(o, { key: c, keyCode: type === 'keypress' ? i.k : u.charCodeAt(0), charCode: type === 'keypress' ? i.k : 0, shiftKey: c !== c.toLowerCase(), code: /[a-z]/i.test(c) ? 'Key' + u : /\d/.test(c) ? 'Digit' + c : '' }); }
    o.which = o.keyCode;
  } else if (type === 'input') C = InputEvent; else if (/^focus|^blur/.test(type)) C = FocusEvent; else if (type === 'submit') C = G.SubmitEvent;
  if (type === 'DOMContentLoaded') document.readyState = 'interactive';
  if (type === 'load' && i.w) document.readyState = 'complete';
  let t = i.w ? G : i.d ? document : n;
  const e = new C(type, o); e.isTrusted = true;
  if (type === 'DOMContentLoaded') document.dispatchEvent(new Event('readystatechange'));
  const ok = t.dispatchEvent(e);
  if (type === 'load' && i.w) { document.dispatchEvent(new Event('readystatechange')); G.dispatchEvent(new G.PageTransitionEvent('pageshow')); const b = document.body, f = b && N.attr(b, 'onload'); if (f && !G.onload) try { new Function('event', f).call(G, e); } catch (x) { report(x); } }
  if ((type === 'mouseover' || type === 'mouseout') && (W.mouseenter || W.mouseleave || W.pointerenter)) { // enter and leave for the elements between
    if (type === 'mouseout') N.left = n;
    else { const from = N.left, up = x => { const r = []; while (x && x !== document) { r.push(x); x = x.parentNode; } return r; }, a = up(from), b = up(n);
      const send = (x, ty) => x.dispatchEvent(new MouseEvent(ty, { clientX: i.x, clientY: i.y }));
      for (const x of a) if (!b.includes(x)) { send(x, 'mouseleave'); send(x, 'pointerleave'); }
      for (const x of b.reverse()) if (!a.includes(x)) { send(x, 'mouseenter'); send(x, 'pointerenter'); } N.left = null; }
  }
  return !ok;
};

// --- Lists ---
class NodeList extends Array { item(i) { return this[i] || null; } namedItem(n) { return this.find(x => x.id === n || x.getAttribute('name') === n) || null; } static get [Symbol.species]() { return Array; } }
const list = a => Object.setPrototypeOf(a, NodeList.prototype);
class HTMLCollection extends NodeList {}
const split = s => (s || '').split(/\s+/).filter(Boolean);
class DOMTokenList {
  constructor(el, name) { def(this, { el, name }); }
  get value() { return N.attr(this.el, this.name) || ''; } set value(v) { N.attr(this.el, this.name, str(v)); changedAttr(this.el, this.name); }
  get length() { return split(this.value).length; }
  item(i) { return split(this.value)[i] || null; } contains(c) { return split(this.value).includes(str(c)); }
  add(...c) { const l = split(this.value), n = l.length; for (const x of c) if (!l.includes(str(x))) l.push(str(x)); if (l.length !== n) this.value = l.join(' '); }
  remove(...c) { const l = split(this.value), r = l.filter(x => !c.map(str).includes(x)); if (r.length !== l.length) this.value = r.join(' '); }
  toggle(c, f) { const h = this.contains(c); if (f === undefined ? h : !f) { if (h) this.remove(c); return false; } if (!h) this.add(c); return true; }
  replace(a, b) { if (!this.contains(a)) return false; this.value = split(this.value).map(x => x === a ? b : x).join(' '); return true; }
  supports() { return true; } forEach(f, t) { split(this.value).forEach(f, t); } toString() { return this.value; }
  [Symbol.iterator]() { return split(this.value)[Symbol.iterator](); } entries() { return split(this.value).entries(); } keys() { return split(this.value).keys(); } values() { return split(this.value).values(); }
}

// --- element.style ---
const dash = k => k.startsWith('--') ? k : k === 'cssFloat' ? 'float' : k.replace(/[A-Z]/g, c => '-' + c.toLowerCase()).replace(/^(webkit|moz|ms)-/, '-$1-');
const parseStyle = t => { const m = new Map(); let i = 0, s = 0, d = 0, q = ''; const put = p => { const c = p.indexOf(':'); if (c > 0) { const k = p.slice(0, c).trim(); m.delete(k); m.set(k.startsWith('--') ? k : k.toLowerCase(), p.slice(c + 1).trim()); } };
  for (; i < t.length; ++i) { const c = t[i]; if (q) { if (c === q) q = ''; } else if (c === '"' || c === "'") q = c; else if (c === '(') ++d; else if (c === ')') --d; else if (c === ';' && d <= 0) { put(t.slice(s, i)); s = i + 1; } } put(t.slice(s)); return m; };
class CSSStyleDeclaration {
  constructor(el) { def(this, { _el: el, _src: null, _m: null }); }
  _get() { const s = N.attr(this._el, 'style') || ''; if (s !== this._src) { this._src = s; this._m = parseStyle(s); } return this._m; }
  _put() { let s = ''; for (const [k, v] of this._m) s += k + ': ' + v + '; '; s = s.trim(); this._src = s; N.attr(this._el, 'style', s); changedAttr(this._el, 'style'); }
  getPropertyValue(k) { return (this._get().get(dash(k)) || '').replace(/\s*!important$/, ''); }
  getPropertyPriority(k) { return /!important$/.test(this._get().get(dash(k)) || '') ? 'important' : ''; }
  setProperty(k, v, p) { k = dash(k); const m = this._get(); if (v === null || v === undefined || v === '') { if (!m.delete(k)) return; } else { v = str(v) + (p ? ' !important' : ''); if (m.get(k) === v) return; m.set(k, v); } this._put(); }
  removeProperty(k) { const v = this.getPropertyValue(k); this.setProperty(k, ''); return v; }
  get cssText() { return N.attr(this._el, 'style') || ''; } set cssText(v) { N.attr(this._el, 'style', str(v)); changedAttr(this._el, 'style'); }
  get length() { return this._get().size; } item(i) { return [...this._get().keys()][i] || ''; }
}
const styleProxy = { get(t, k) { if (typeof k !== 'string' || k in t) { const v = Reflect.get(t, k, t); return typeof v === 'function' ? v.bind(t) : v; } return /^\d+$/.test(k) ? t.item(+k) : t.getPropertyValue(k); },
  set(t, k, v) { if (k in t) t[k] = v; else t.setProperty(k, v); return true; }, has(t, k) { return typeof k === 'string'; } };
const computedProxy = { get(n, k) { if (k === 'getPropertyValue') return p => N.computed(n.el, dash(p)); if (k === 'length') return 0; if (typeof k !== 'string') return undefined; if (k === 'getPropertyPriority') return () => ''; if (k === 'cssText') return ''; if (k === 'margin' || k === 'padding') return N.computed(n.el, k + '-top'); return N.computed(n.el, dash(k)); } };

// --- Nodes ---
const registry = new Map(), waiting = new Map(); let upgrading = null;
const observers = new Set();
const mutated = (type, target, x) => { for (const o of observers) o._note(type, target, x); };
const changedAttr = (el, name, old) => { if (observers.size) mutated('attributes', el, { attributeName: name, oldValue: old === undefined ? null : old }); };
const upgrade = el => { const C = registry.get(el.localName); if (!C || el._up) return; def(el, { _up: true }); Object.setPrototypeOf(el, C.prototype); upgrading = el; try { new C(); } catch (e) { report(e); } upgrading = null;
  const seen = C.observedAttributes || []; if (el.attributeChangedCallback) for (const a of N.attrs(el)) if (seen.includes(a)) try { el.attributeChangedCallback(a, null, N.attr(el, a), null); } catch (e) { report(e); } };
const each = (n, f) => { if (n.nodeType === 1) f(n); if (n.nodeType === 1 || n.nodeType === 11) for (const e of N.by(n, '*', 2)) f(e); };
const joined = n => { if (registry.size && n.isConnected) each(n, e => { if (e.localName.includes('-')) { upgrade(e); if (e._up && e.connectedCallback) try { e.connectedCallback(); } catch (x) { report(x); } } }); };
const parted = (n, was) => { if (registry.size && was) each(n, e => { if (e._up && e.disconnectedCallback) try { e.disconnectedCallback(); } catch (x) { report(x); } }); };
const put = (p, n, before) => {
  if (!(n instanceof Node)) throw new TypeError('parameter is not a Node');
  const old = n.parentNode, was = registry.size && n.isConnected, kids = n.nodeType === 11 ? N.kids(n, false) : [n];
  N.insert(p, n, before || null);
  if (observers.size) { if (old && n.nodeType !== 11) mutated('childList', old, { removedNodes: kids }); mutated('childList', p, { addedNodes: kids, nextSibling: before || null }); }
  if (registry.size) for (const k of kids) { if (k.nodeType !== 1) continue; parted(k, was); joined(k); }
  return n;
};
const toNode = x => x instanceof Node ? x : document.createTextNode(str(x));
const pack = a => { if (a.length === 1) return toNode(a[0]); const f = document.createDocumentFragment(); for (const x of a) N.insert(f, toNode(x), null); return f; };
class Node extends EventTarget {
  get nodeType() { return this instanceof Element ? 1 : 3; }
  get nodeName() { return N.name(this); } get nodeValue() { return null; } set nodeValue(v) {}
  get parentNode() { return N.walk(this, 0) || (this === document.documentElement ? document : null); }
  get parentElement() { return N.walk(this, 9); }
  get firstChild() { return N.walk(this, 1); } get lastChild() { return N.walk(this, 2); } get nextSibling() { return N.walk(this, 3); } get previousSibling() { return N.walk(this, 4); }
  get childNodes() { return list(N.kids(this, false)); } get ownerDocument() { return document; } get baseURI() { return document.baseURI; }
  get isConnected() { let n = this, p; while ((p = N.walk(n, 0))) n = p; return n === document.documentElement; }
  get textContent() { return N.text(this); } set textContent(v) { const old = observers.size ? N.kids(this, false) : null; N.text(this, v === null || v === undefined ? '' : str(v)); if (old) mutated('childList', this, { removedNodes: old, addedNodes: N.kids(this, false) }); }
  hasChildNodes() { return N.walk(this, 1) !== null; } getRootNode() { let n = this, p; while ((p = n.parentNode)) n = p; return n; }
  appendChild(n) { return put(this, n, null); } insertBefore(n, b) { return put(this, n, b); }
  removeChild(n) { if (!n || N.walk(n, 0) !== this) throw new DOMException('The node to be removed is not a child of this node.', 'NotFoundError'); n.remove(); return n; }
  replaceChild(n, o) { const b = o.nextSibling === n ? n.nextSibling : o.nextSibling; o.remove(); put(this, n, b); return o; }
  remove() { const p = N.walk(this, 0); if (!p) return; const was = registry.size && this.isConnected; N.remove(this); if (observers.size) mutated('childList', p, { removedNodes: [this] }); parted(this, was); }
  cloneNode(d) { const c = N.clone(this, !!d); if (registry.size) each(c, e => { if (registry.has(e.localName)) upgrade(e); }); return c; }
  contains(n) { for (; n; n = n.parentNode) if (n === this) return true; return false; }
  isSameNode(n) { return n === this; } isEqualNode(n) { return !!n && (n === this || (n.nodeType === this.nodeType && N.html(n, true) === N.html(this, true))); }
  compareDocumentPosition(o) { if (o === this) return 0; if (this.contains(o)) return 20; if (o.contains && o.contains(this)) return 10; const up = n => { const r = []; for (; n; n = n.parentNode) r.unshift(n); return r; }, a = up(this), b = up(o); if (a[0] !== b[0]) return 37; let i = 0; while (a[i] === b[i]) ++i; for (let n = a[i]; n; n = n.nextSibling) if (n === b[i]) return 4; return 2; }
  normalize() {}
  append(...a) { put(this, pack(a), null); } prepend(...a) { put(this, pack(a), this.firstChild); } replaceChildren(...a) { while (this.firstChild) this.firstChild.remove(); if (a.length) put(this, pack(a), null); }
  before(...a) { const p = this.parentNode; if (p) put(p, pack(a), this); } after(...a) { const p = this.parentNode, n = this.nextSibling; if (p) put(p, pack(a), a.includes(n) ? null : n); }
  replaceWith(...a) { const p = this.parentNode, n = this.nextSibling; if (!p) return; this.remove(); put(p, pack(a), n); }
  querySelector(s) { return N.query(this, str(s), 0, false); } querySelectorAll(s) { return list(N.query(this, str(s), 1, false)); }
  getElementsByClassName(c) { return list(N.by(this, str(c), 1)); } getElementsByTagName(t) { return list(N.by(this, str(t), 2)); } getElementsByTagNameNS(_, t) { return this.getElementsByTagName(t); }
  get children() { return list(N.kids(this, true)); } get childElementCount() { return N.kids(this, true).length; } get firstElementChild() { return N.walk(this, 5); } get lastElementChild() { return N.walk(this, 6); }
}
const TYPES = { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2, DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16 };
Object.assign(Node, TYPES); def(Node.prototype, TYPES);
class CharacterData extends Node {
  get data() { return N.text(this); } set data(v) { const o = observers.size ? N.text(this) : null; N.text(this, v === null ? '' : str(v)); if (observers.size) mutated('characterData', this, { oldValue: o }); }
  get nodeValue() { return this.data; } set nodeValue(v) { this.data = v; } get textContent() { return this.data; } set textContent(v) { this.data = v; } get length() { return this.data.length; }
  get nextElementSibling() { return N.walk(this, 7); } get previousElementSibling() { return N.walk(this, 8); }
  appendData(s) { this.data += s; } substringData(a, n) { return this.data.substr(a, n); } insertData(i, s) { const d = this.data; this.data = d.slice(0, i) + s + d.slice(i); } deleteData(i, n) { const d = this.data; this.data = d.slice(0, i) + d.slice(i + n); } replaceData(i, n, s) { const d = this.data; this.data = d.slice(0, i) + s + d.slice(i + n); }
}
class Text extends CharacterData { constructor(s = '') { return document.createTextNode(s); } get nodeType() { return 3; } get wholeText() { return this.data; } splitText(i) { const t = document.createTextNode(this.data.slice(i)); this.data = this.data.slice(0, i); if (this.parentNode) this.after(t); return t; } }
class Comment extends CharacterData { constructor(s = '') { return document.createComment(s); } get nodeType() { return 8; } get data() { return this._c || ''; } set data(v) { def(this, { _c: str(v) }); } }
class DocumentFragment extends Node { constructor() { return document.createDocumentFragment(); } get nodeType() { return 11; } getElementById(i) { return N.by(this, str(i), 0); } }
class DOMRect { constructor(x = 0, y = 0, w = 0, h = 0) { this.x = this.left = x; this.y = this.top = y; this.width = w; this.height = h; this.right = x + w; this.bottom = y + h; } toJSON() { return { ...this }; } }
class Attr { constructor(el, name) { def(this, { ownerElement: el }); this.name = this.localName = this.nodeName = name; this.specified = true; } get value() { return N.attr(this.ownerElement, this.name) || ''; } set value(v) { this.ownerElement.setAttribute(this.name, v); } get nodeValue() { return this.value; } }
const px = v => parseFloat(v) || 0;
class Element extends Node {
  constructor() { super(); if (upgrading) { const e = upgrading; upgrading = null; return e; } const n = [...registry].find(([, c]) => c === new.target); if (!n) throw new TypeError('Illegal constructor'); const e = N.create(n[0], 0); def(e, { _up: true }); Object.setPrototypeOf(e, new.target.prototype); return e; }
  get nodeType() { return 1; } get tagName() { const n = N.name(this); return this.namespaceURI === XHTML ? n.toUpperCase() : n; } get nodeName() { return this.tagName; } get localName() { return N.name(this); } get prefix() { return null; } get namespaceURI() { return XHTML; }
  get id() { return N.attr(this, 'id') || ''; } set id(v) { this.setAttribute('id', v); } get className() { return N.attr(this, 'class') || ''; } set className(v) { this.setAttribute('class', v); }
  get classList() { if (!this._cl) def(this, { _cl: new DOMTokenList(this, 'class') }); return this._cl; } set classList(v) { this.className = v; }
  getAttribute(n) { return N.attr(this, str(n).toLowerCase()); } hasAttribute(n) { return N.attr(this, str(n).toLowerCase()) !== null; } hasAttributes() { return N.attrs(this).length > 0; } getAttributeNames() { return N.attrs(this); }
  setAttribute(n, v) { n = str(n).toLowerCase(); v = str(v); const old = N.attr(this, n); N.attr(this, n, v); if (n === 'value' && this instanceof HTMLInputElement && !this._dirty) N.state(this, 0, v); if (n === 'checked' && 'checked' in this) N.state(this, 1, true); this._changed(n, old, v); if (n.startsWith('on')) W[n.slice(2)] = true; }
  removeAttribute(n) { n = str(n).toLowerCase(); const old = N.attr(this, n); if (old === null) return; N.attr(this, n, null); if (n === 'checked' && 'checked' in this) N.state(this, 1, false); this._changed(n, old, null); }
  _changed(n, old, v) { changedAttr(this, n, old); if (this._up && this.attributeChangedCallback && (this.constructor.observedAttributes || []).includes(n)) try { this.attributeChangedCallback(n, old, v, null); } catch (e) { report(e); } }
  toggleAttribute(n, f) { const h = this.hasAttribute(n); if (f === undefined ? h : !f) { this.removeAttribute(n); return false; } if (!h) this.setAttribute(n, ''); return true; }
  getAttributeNS(_, n) { return this.getAttribute(n); } setAttributeNS(_, n, v) { this.setAttribute(n, v); } removeAttributeNS(_, n) { this.removeAttribute(n); } hasAttributeNS(_, n) { return this.hasAttribute(n); }
  getAttributeNode(n) { return this.hasAttribute(n) ? new Attr(this, n) : null; } get attributes() { const a = list(N.attrs(this).map(n => new Attr(this, n))); for (const x of a) if (!(x.name in a)) a[x.name] = x; a.getNamedItem = n => a.find(x => x.name === n) || null; return a; }
  get innerHTML() { return N.html(this, false); } set innerHTML(v) { const old = observers.size ? N.kids(this, false) : null; N.html(this, false, v === null ? '' : str(v)); if (old) mutated('childList', this, { removedNodes: old, addedNodes: N.kids(this, false) }); if (registry.size) for (const e of N.kids(this, true)) joined(e); }
  get outerHTML() { return N.html(this, true); } set outerHTML(v) { N.html(this, true, str(v)); }
  insertAdjacentHTML(w, h) { this._adj(w, N.parse(str(h), this instanceof SVGElement)); } insertAdjacentElement(w, e) { this._adj(w, e); return e; } insertAdjacentText(w, t) { this._adj(w, document.createTextNode(t)); }
  _adj(w, n) { w = str(w).toLowerCase(); if (w === 'beforebegin') put(this.parentNode, n, this); else if (w === 'afterbegin') put(this, n, this.firstChild); else if (w === 'beforeend') put(this, n, null); else if (w === 'afterend') put(this.parentNode, n, this.nextSibling); else throw new SyntaxError('bad position'); }
  matches(s) { return N.query(this, str(s), 2, false); } webkitMatchesSelector(s) { return this.matches(s); } msMatchesSelector(s) { return this.matches(s); } closest(s) { return N.query(this, str(s), 3, false); }
  get nextElementSibling() { return N.walk(this, 7); } get previousElementSibling() { return N.walk(this, 8); }
  getBoundingClientRect() { const r = N.rect(this); return new DOMRect(r[0], r[1], r[2], r[3]); } getClientRects() { const r = N.rect(this); return list(r[4] ? [new DOMRect(r[0], r[1], r[2], r[3])] : []); }
  get clientWidth() { if (this === document.documentElement || this === document.body) return N.view()[0]; const r = N.rect(this); return Math.max(0, Math.round(r[2] - px(N.computed(this, 'border-left-width')) - px(N.computed(this, 'border-right-width')))); }
  get clientHeight() { if (this === document.documentElement) return N.view()[1]; const r = N.rect(this); return Math.max(0, Math.round(r[3] - px(N.computed(this, 'border-top-width')) - px(N.computed(this, 'border-bottom-width')))); }
  get clientTop() { return px(N.computed(this, 'border-top-width')); } get clientLeft() { return px(N.computed(this, 'border-left-width')); }
  get scrollWidth() { return this.clientWidth; } get scrollHeight() { return this === document.documentElement || this === document.body ? N.view()[3] : this.clientHeight; }
  get scrollTop() { return this === document.documentElement ? N.view()[2] : 0; } set scrollTop(v) { if (this === document.documentElement || this === document.body) act(3, +v || 0); } get scrollLeft() { return 0; } set scrollLeft(v) {}
  scrollIntoView(o) { const r = N.rect(this), v = N.view(); act(3, v[2] + r[1] - (o && o.block === 'center' ? (v[1] - r[3]) / 2 : 8)); } scroll() {} scrollTo() {} scrollBy() {}
  animate() { const a = { finished: Promise.resolve(), cancel: noop, finish: noop, play: noop, pause: noop, onfinish: null, addEventListener: (t, f) => t === 'finish' && setTimeout(f, 0) }; setTimeout(() => a.onfinish && a.onfinish({}), 0); return a; } getAnimations() { return []; }
  attachShadow() { const f = document.createDocumentFragment(); def(f, { host: this }); def(this, { shadowRoot: f }); return f; } get shadowRoot() { return null; } get slot() { return ''; } get part() { return new DOMTokenList(this, 'part'); }
  setPointerCapture() {} releasePointerCapture() {} hasPointerCapture() { return false; } requestFullscreen() { return Promise.reject(new TypeError('not supported')); } checkVisibility() { return N.rect(this)[4]; }
  get role() { return this.getAttribute('role'); } set role(v) { this.setAttribute('role', v); }
}
const XHTML = 'http://www.w3.org/1999/xhtml', SVGNS = 'http://www.w3.org/2000/svg';
class HTMLElement extends Element {
  get style() { if (!this._st) def(this, { _st: new Proxy(new CSSStyleDeclaration(this), styleProxy) }); return this._st; } set style(v) { this.style.cssText = v; }
  get dataset() { if (!this._ds) { const el = this, k = p => 'data-' + str(p).replace(/[A-Z]/g, c => '-' + c.toLowerCase());
    def(this, { _ds: new Proxy({}, { get: (_, p) => typeof p === 'string' ? N.attr(el, k(p)) ?? undefined : undefined, set: (_, p, v) => { el.setAttribute(k(p), v); return true; }, has: (_, p) => N.attr(el, k(p)) !== null, deleteProperty: (_, p) => { el.removeAttribute(k(p)); return true; },
      ownKeys: () => N.attrs(el).filter(a => a.startsWith('data-')).map(a => a.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase())), getOwnPropertyDescriptor: (_, p) => N.attr(el, k(p)) === null ? undefined : { value: N.attr(el, k(p)), enumerable: true, configurable: true } }) }); } return this._ds; }
  get offsetWidth() { return Math.round(N.rect(this)[2]); } get offsetHeight() { return Math.round(N.rect(this)[3]); }
  get offsetParent() { if (!N.rect(this)[4]) return null; for (let p = this.parentElement; p; p = p.parentElement) if (p === document.body || N.computed(p, 'position') !== 'static') return p; return null; }
  get offsetTop() { const p = this.offsetParent, r = N.rect(this); return Math.round(p && p !== document.body ? r[1] - N.rect(p)[1] : r[1] + N.view()[2]); } get offsetLeft() { const p = this.offsetParent, r = N.rect(this); return Math.round(p && p !== document.body ? r[0] - N.rect(p)[0] : r[0]); }
  get innerText() { return N.text(this).replace(/[ \t\r\n]+/g, ' ').trim(); } set innerText(v) { this.textContent = v; } get outerText() { return this.innerText; }
  get hidden() { return this.hasAttribute('hidden'); } set hidden(v) { this.toggleAttribute('hidden', !!v); } get tabIndex() { const t = this.getAttribute('tabindex'); return t === null ? (/^(a|input|button|select|textarea)$/.test(this.localName) ? 0 : -1) : +t; } set tabIndex(v) { this.setAttribute('tabindex', v); }
  get isContentEditable() { return false; } get contentEditable() { return 'inherit'; } set contentEditable(v) {}
  click() { const e = new MouseEvent('click', { bubbles: true, cancelable: true, view: G, detail: 1 }); if (this.disabled) return; const box = this instanceof HTMLInputElement && /^(checkbox|radio)$/.test(this.type), was = box && this.checked; if (box) this.checked = this.type === 'radio' ? true : !was; if (!this.dispatchEvent(e)) { if (box) this.checked = was; return; } if (box) { this.dispatchEvent(new Event('input', { bubbles: true })); this.dispatchEvent(new Event('change', { bubbles: true })); return; } this._default(); }
  _default() { const a = this.closest('a[href]'), s = this.closest('button,input[type=submit],summary'); if (s && s.localName === 'summary') { s.parentElement.toggleAttribute('open'); return; } if (s && s.form && s.type === 'submit') { s.form.requestSubmit(s); return; } if (a) { const h = a.getAttribute('href'); if (/^javascript:/i.test(h)) { try { (0, eval)(decodeURIComponent(h.slice(11))); } catch (e) { report(e); } } else act(0, h, a.target === '_blank' ? 3 : 0); } }
  focus() { if (document.activeElement === this) return; const t = this.matches('input,textarea,select'); if (t) act(5, this); else { document._active = this; this.dispatchEvent(new FocusEvent('focus')); this.dispatchEvent(new FocusEvent('focusin', { bubbles: true })); } }
  blur() { if (document.activeElement !== this) return; if (this.matches('input,textarea,select')) act(5, null); else { document._active = null; this.dispatchEvent(new FocusEvent('blur')); this.dispatchEvent(new FocusEvent('focusout', { bubbles: true })); } }
  showPopover() { this.style.display = 'block'; } hidePopover() { this.style.display = 'none'; } attachInternals() { return { setFormValue: noop, setValidity: noop, states: new Set() }; }
}
class SVGElement extends Element { get namespaceURI() { return SVGNS; } get className() { return { baseVal: N.attr(this, 'class') || '', toString() { return this.baseVal; } }; } set className(v) { this.setAttribute('class', v); } getBBox() { const r = N.rect(this); return new DOMRect(0, 0, r[2], r[3]); } get ownerSVGElement() { return this.parentElement ? this.parentElement.closest('svg') : null; } focus() {} blur() {} getTotalLength() { return 0; } }
for (const k of ['style', 'dataset', 'tabIndex']) Object.defineProperty(SVGElement.prototype, k, Object.getOwnPropertyDescriptor(HTMLElement.prototype, k));
class HTMLUnknownElement extends HTMLElement {}
const reflect = (C, strs, bools = [], nums = [], urls = []) => { for (const k of strs) { const [p, a = p.toLowerCase()] = k.split(':'); getters(C.prototype, { [p]: [function () { return N.attr(this, a) || ''; }, function (v) { this.setAttribute(a, v); }] }); }
  for (const p of bools) getters(C.prototype, { [p]: [function () { return N.attr(this, p.toLowerCase()) !== null; }, function (v) { this.toggleAttribute(p.toLowerCase(), !!v); }] });
  for (const p of nums) getters(C.prototype, { [p]: [function () { return parseInt(N.attr(this, p.toLowerCase())) || 0; }, function (v) { this.setAttribute(p.toLowerCase(), v); }] });
  for (const p of urls) getters(C.prototype, { [p]: [function () { const v = N.attr(this, p); return v === null ? '' : N.resolve(document.baseURI, v) || v; }, function (v) { this.setAttribute(p, v); }] }); return C; };
reflect(HTMLElement, ['title', 'lang', 'dir', 'accessKey', 'nonce']);
const T = {}; // tag name -> class
const tag = (cname, names, C) => { Object.defineProperty(C, 'name', { value: cname }); G[cname] = C; for (const n of split(names)) T[n] = C; return C; };
const urlParts = { protocol: 1, host: 1, hostname: 1, port: 1, pathname: 1, search: 1, hash: 1, origin: 1 };
const HTMLAnchorElement = tag('HTMLAnchorElement', 'a area', reflect(class extends HTMLElement { get text() { return this.textContent; } toString() { return this.href; } get relList() { return new DOMTokenList(this, 'rel'); } }, ['target', 'rel', 'download', 'hreflang', 'type'], [], [], ['href']));
for (const k in urlParts) getters(HTMLAnchorElement.prototype, { [k]: [function () { try { return new URL(this.href)[k]; } catch (_) { return ''; } }, function (v) { try { const u = new URL(this.href); u[k] = v; this.href = u.href; } catch (_) {} }] });
const formOf = e => { const id = N.attr(e, 'form'); return id ? document.getElementById(id) : e.closest('form'); };
const control = C => { reflect(C, ['name', 'placeholder', 'autocomplete', 'pattern', 'min', 'max', 'step', 'accept'], ['disabled', 'required', 'readOnly', 'multiple', 'autofocus']); getters(C.prototype, { form() { return formOf(this); }, labels() { return list(this.id ? [...document.querySelectorAll('label')].filter(l => l.htmlFor === this.id || l.contains(this)) : []); }, willValidate() { return !this.disabled; },
  validity() { const v = this.value, m = this.required && !v, t = !!v && this.type === 'email' && !/^\S+@\S+$/.test(v), p = !!v && !!this.pattern && !new RegExp('^(?:' + this.pattern + ')$').test(v), c = !!this._cv; return { valueMissing: m, typeMismatch: t, patternMismatch: p, customError: c, valid: !m && !t && !p && !c, tooShort: false, tooLong: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false }; }, validationMessage() { return this._cv || (this.validity.valid ? '' : 'Bitte dieses Feld prüfen.'); } });
  def(C.prototype, { setCustomValidity(m) { def(this, { _cv: str(m) }); }, checkValidity() { if (this.disabled || this.validity.valid) return true; this.dispatchEvent(new Event('invalid', { cancelable: true })); return false; }, reportValidity() { const r = this.checkValidity(); if (!r) act(7, this.validationMessage); return r; }, select() { act(5, this); }, setSelectionRange() {}, setRangeText(t) { this.value += t; }, showPicker() {} });
  getters(C.prototype, { selectionStart: [function () { return str(this.value).length; }, noop], selectionEnd: [function () { return str(this.value).length; }, noop] }); return C; };
const HTMLInputElement = tag('HTMLInputElement', 'input', control(class extends HTMLElement {
  get type() { return (N.attr(this, 'type') || 'text').toLowerCase(); } set type(v) { this.setAttribute('type', v); }
  get value() { const v = N.state(this, 0); return v === '' && /^(checkbox|radio)$/.test(this.type) && N.attr(this, 'value') === null ? 'on' : v; } set value(v) { def(this, { _dirty: true }); N.state(this, 0, v === null ? '' : str(v)); }
  get defaultValue() { return N.attr(this, 'value') || ''; } set defaultValue(v) { this.setAttribute('value', v); } get valueAsNumber() { return this.value === '' ? NaN : +this.value; } set valueAsNumber(v) { this.value = v; }
  get checked() { return N.state(this, 1); } set checked(v) { if (v && this.type === 'radio' && this.name) for (const r of (this.form || document).querySelectorAll('input')) if (r !== this && r.type === 'radio' && r.name === this.name) N.state(r, 1, false); N.state(this, 1, !!v); }
  get defaultChecked() { return this.hasAttribute('checked'); } set defaultChecked(v) { this.toggleAttribute('checked', v); } get files() { return list([]); } get indeterminate() { return !!this._ind; } set indeterminate(v) { def(this, { _ind: !!v }); }
}));
reflect(HTMLInputElement, ['alt'], [], ['maxLength', 'size', 'width', 'height'], ['src']);
const HTMLTextAreaElement = tag('HTMLTextAreaElement', 'textarea', control(class extends HTMLElement { get type() { return 'textarea'; } get value() { return N.state(this, 0); } set value(v) { N.state(this, 0, v === null ? '' : str(v)); } get defaultValue() { return this.textContent; } get textLength() { return this.value.length; } }));
reflect(HTMLTextAreaElement, ['wrap'], [], ['rows', 'cols', 'maxLength']);
tag('HTMLButtonElement', 'button', control(class extends HTMLElement { get type() { const t = (N.attr(this, 'type') || 'submit').toLowerCase(); return t; } set type(v) { this.setAttribute('type', v); } get value() { return N.attr(this, 'value') || ''; } set value(v) { this.setAttribute('value', v); } }));
const HTMLOptionElement = tag('HTMLOptionElement', 'option', reflect(class extends HTMLElement {
  get value() { const v = N.attr(this, 'value'); return v === null ? this.text : v; } set value(v) { this.setAttribute('value', v); } get text() { return this.innerText; } set text(v) { this.textContent = v; } get label() { return N.attr(this, 'label') || this.text; }
  get selected() { const s = this.closest('select'); return !!s && N.state(s, 2) === this; } set selected(v) { const s = this.closest('select'); if (s && v) N.state(s, 2, this); } get index() { const s = this.closest('select'); return s ? s.options.indexOf(this) : 0; } get defaultSelected() { return this.hasAttribute('selected'); } get form() { return formOf(this); }
}, [], ['disabled']));
G.Option = function (t = '', v, d, s) { const o = document.createElement('option'); o.text = t; if (v !== undefined) o.value = v; if (s) o._sel = true; return o; };
const HTMLSelectElement = tag('HTMLSelectElement', 'select', control(class extends HTMLElement {
  get type() { return this.multiple ? 'select-multiple' : 'select-one'; } get options() { const l = this.getElementsByTagName('option'); def(l, { add: o => this.add(o), selectedIndex: this.selectedIndex }); return l; } get length() { return this.options.length; } set length(n) { const o = this.options; for (let i = o.length - 1; i >= n; --i) o[i].remove(); }
  _cur() { let c = N.state(this, 2); if (c && this.contains(c)) return c; c = this.querySelector('option[selected]') || this.querySelector('option'); if (c) N.state(this, 2, c); return c; }
  get value() { const c = this._cur(); return c ? c.value : ''; } set value(v) { const o = this.options.find(x => x.value === str(v)); if (o) N.state(this, 2, o); } get selectedIndex() { const c = this._cur(); return c ? [...this.getElementsByTagName('option')].indexOf(c) : -1; } set selectedIndex(i) { N.state(this, 2, this.options[i] || null); }
  get selectedOptions() { const c = this._cur(); return list(c ? [c] : []); } add(o, b) { put(this, o, typeof b === 'number' ? this.options[b] : b); } item(i) { return this.options[i] || null; } remove(i) { if (i === undefined) super.remove(); else if (this.options[i]) this.options[i].remove(); }
}));
const HTMLFormElement = tag('HTMLFormElement', 'form', reflect(class extends HTMLElement {
  get elements() { const l = list(N.query(this, 'input,select,textarea,button,fieldset', 1, false)); for (const e of l) { const n = e.name || e.id; if (n && !(n in l)) l[n] = e; } return l; } get length() { return this.elements.length; }
  get method() { return (N.attr(this, 'method') || 'get').toLowerCase(); } set method(v) { this.setAttribute('method', v); } get action() { const a = N.attr(this, 'action'); return N.resolve(document.baseURI, a || '') || location.href; } set action(v) { this.setAttribute('action', v); }
  submit() { act(6, this); } requestSubmit(b) { if (!this.noValidate && !this.checkValidity()) return; if (this.dispatchEvent(new G.SubmitEvent('submit', { bubbles: true, cancelable: true, submitter: b || null }))) act(6, this, b || null); }
  reset() { for (const e of this.elements) { if (e instanceof HTMLInputElement) { if (/^(checkbox|radio)$/.test(e.type)) e.checked = e.defaultChecked; else e.value = e.defaultValue; } else if (e instanceof HTMLTextAreaElement) e.value = e.defaultValue; } this.dispatchEvent(new Event('reset', { bubbles: true })); }
  checkValidity() { return [...this.elements].every(e => !e.checkValidity || e.checkValidity()); } reportValidity() { return this.checkValidity(); }
}, ['name', 'target', 'enctype', 'autocomplete'], ['noValidate']));
tag('HTMLLabelElement', 'label', reflect(class extends HTMLElement { get control() { return this.htmlFor ? document.getElementById(this.htmlFor) : this.querySelector('input,select,textarea,button'); } }, ['htmlFor:for']));
const HTMLImageElement = tag('HTMLImageElement', 'img', reflect(class extends HTMLElement { get complete() { return true; } get naturalWidth() { return this.width; } get naturalHeight() { return this.height; } get width() { return Math.round(N.rect(this)[2]) || parseInt(N.attr(this, 'width')) || 0; } set width(v) { this.setAttribute('width', v); } get height() { return Math.round(N.rect(this)[3]) || parseInt(N.attr(this, 'height')) || 0; } set height(v) { this.setAttribute('height', v); }
  get currentSrc() { return this.src; } decode() { return Promise.resolve(); } get src() { const v = N.attr(this, 'src'); return v === null ? '' : N.resolve(document.baseURI, v) || v; } set src(v) { this.setAttribute('src', v); setTimeout(() => this.dispatchEvent(new Event('load')), 0); } }, ['alt', 'srcset', 'sizes', 'loading', 'crossOrigin', 'decoding', 'useMap', 'referrerPolicy', 'fetchPriority']));
G.Image = function (w, h) { const i = document.createElement('img'); if (w) i.width = w; if (h) i.height = h; return i; };
tag('HTMLScriptElement', 'script', reflect(class extends HTMLElement { get text() { return this.textContent; } set text(v) { this.textContent = v; } static supports(t) { return t === 'classic' || t === 'module'; } }, ['type', 'charset', 'crossOrigin', 'integrity', 'referrerPolicy'], ['async', 'defer', 'noModule'], [], ['src']));
tag('HTMLLinkElement', 'link', reflect(class extends HTMLElement { get relList() { return new DOMTokenList(this, 'rel'); } get sheet() { return sheetOf(this); } }, ['rel', 'media', 'type', 'as', 'crossOrigin', 'integrity', 'hreflang'], ['disabled'], [], ['href']));
const sheetOf = el => { if (!el._sh) def(el, { _sh: { ownerNode: el, disabled: false, href: el.href || null, media: { mediaText: el.media || '' }, _r: [], get cssRules() { return this._r; }, get rules() { return this._r; }, insertRule(r, i = 0) { this._r.splice(i, 0, { cssText: r, selectorText: r.split('{')[0].trim() }); if (el.localName === 'style') put(el, document.createTextNode('\n' + r), null); return i; }, deleteRule(i) { this._r.splice(i, 1); }, addRule(s, r) { return this.insertRule(s + '{' + r + '}', 0); }, replaceSync(t) { el.textContent = t; }, replace(t) { el.textContent = t; return Promise.resolve(this); } } }); return el._sh; };
tag('HTMLStyleElement', 'style', reflect(class extends HTMLElement { get sheet() { return sheetOf(this); } }, ['media', 'type'], ['disabled']));
G.CSSStyleSheet = class { constructor() { const e = document.createElement('style'); def(this, { _el: e }); } get cssRules() { return []; } insertRule(r) { this._el.append(r); return 0; } replaceSync(t) { this._el.textContent = t; } replace(t) { this._el.textContent = t; return Promise.resolve(this); } };
tag('HTMLTemplateElement', 'template', class extends HTMLElement { get content() { if (!this._ct) { const f = N.create('', 2); while (this.firstChild) N.insert(f, this.firstChild, null); def(this, { _ct: f }); } return this._ct; } get innerHTML() { return N.html(this.content, false); } set innerHTML(v) { const f = this.content; while (f.firstChild) N.remove(f.firstChild); N.insert(f, N.parse(str(v), false), null); } cloneNode(d) { const c = N.clone(this, false); if (d) N.insert(c, N.clone(this.content, true), null); return c; } });
tag('HTMLIFrameElement', 'iframe frame', reflect(class extends HTMLElement { get contentWindow() { return null; } get contentDocument() { return null; } }, ['name', 'width', 'height', 'allow', 'srcdoc', 'loading', 'referrerPolicy'], ['allowFullscreen'], [], ['src']));
tag('HTMLCanvasElement', 'canvas', class extends HTMLElement {
  constructor() { super(); def(this, { _ctx: null }); }
  get width() { return parseInt(N.attr(this, 'width')) || 300; } set width(v) { this.setAttribute('width', v); }
  get height() { return parseInt(N.attr(this, 'height')) || 150; } set height(v) { this.setAttribute('height', v); }
  getContext(t) { if (t !== '2d') return null; if (!this._ctx) { const e = this; this._ctx = { fillStyle: '#000000', strokeStyle: '#000000', clearRect(x,y,w,h) { N.canvas(e, 0, x,y,w,h,''); }, fillRect(x,y,w,h) { N.canvas(e, 1, x,y,w,h,this.fillStyle); }, strokeRect(x,y,w,h) { N.canvas(e, 2, x,y,w,h,this.strokeStyle); } }; } return this._ctx; }
  toDataURL() { return 'data:,'; } toBlob(f) { setTimeout(() => f(null), 0); }
});
class HTMLMediaElement extends HTMLElement { play() { return Promise.reject(new DOMException('not supported', 'NotSupportedError')); } pause() {} load() {} canPlayType() { return ''; } get paused() { return true; } get ended() { return false; } get duration() { return NaN; } get currentTime() { return 0; } set currentTime(v) {} get readyState() { return 0; } get networkState() { return 3; } get buffered() { return { length: 0 }; } addTextTrack() { return {}; } get textTracks() { return list([]); } }
reflect(HTMLMediaElement, ['preload', 'poster', 'crossOrigin'], ['controls', 'autoplay', 'loop', 'muted', 'playsInline'], [], ['src']); G.HTMLMediaElement = HTMLMediaElement;
tag('HTMLVideoElement', 'video', class extends HTMLMediaElement {}); tag('HTMLAudioElement', 'audio', class extends HTMLMediaElement {}); G.Audio = function (s) { const a = document.createElement('audio'); if (s) a.src = s; return a; };
tag('HTMLTableElement', 'table', class extends HTMLElement { get rows() { return this.getElementsByTagName('tr'); } get tBodies() { return this.getElementsByTagName('tbody'); } get tHead() { return this.querySelector('thead'); } insertRow(i = -1) { const r = document.createElement('tr'), b = this.tBodies[0] || this.appendChild(document.createElement('tbody')); put(b, r, i < 0 ? null : this.rows[i]); return r; } deleteRow(i) { const r = this.rows; r[i < 0 ? r.length - 1 : i].remove(); } });
tag('HTMLTableRowElement', 'tr', class extends HTMLElement { get cells() { return this.children; } get rowIndex() { const t = this.closest('table'); return t ? t.rows.indexOf(this) : -1; } insertCell(i = -1) { const c = document.createElement('td'); put(this, c, i < 0 ? null : this.children[i]); return c; } deleteCell(i) { this.children[i].remove(); } });
tag('HTMLDetailsElement', 'details', reflect(class extends HTMLElement {}, ['name'], ['open']));
tag('HTMLDialogElement', 'dialog', reflect(class extends HTMLElement { show() { this.open = true; } showModal() { this.open = true; } close(v) { if (!this.open) return; if (v !== undefined) this.returnValue = str(v); this.open = false; this.dispatchEvent(new Event('close')); } }, [], ['open']));
tag('HTMLMetaElement', 'meta', reflect(class extends HTMLElement {}, ['name', 'content', 'httpEquiv:http-equiv', 'charset', 'property']));
tag('HTMLProgressElement', 'progress', reflect(class extends HTMLElement {}, [], [], ['value', 'max'])); tag('HTMLSourceElement', 'source', reflect(class extends HTMLElement {}, ['srcset', 'media', 'sizes', 'type'], [], [], ['src']));
for (const [c, n] of Object.entries({ Div: 'div', Span: 'span', Paragraph: 'p', Heading: 'h1 h2 h3 h4 h5 h6', UList: 'ul', OList: 'ol', LI: 'li', Body: 'body', Head: 'head', Html: 'html', BR: 'br', HR: 'hr', Pre: 'pre', TableCell: 'td th', TableSection: 'thead tbody tfoot', FieldSet: 'fieldset', Legend: 'legend', Picture: 'picture', Title: 'title', Base: 'base', Object: 'object', Embed: 'embed', Quote: 'blockquote q', DList: 'dl', DataList: 'datalist', Slot: 'slot', Time: 'time', Data: 'data', Output: 'output', OptGroup: 'optgroup' })) tag('HTML' + c + 'Element', n, class extends HTMLElement {});
G.HTMLSlotElement.prototype.assignedNodes = G.HTMLSlotElement.prototype.assignedElements = () => [];
N.proto = (name, type) => type === 3 ? Text.prototype : type === 8 ? Comment.prototype : type === 11 ? DocumentFragment.prototype : type === 12 ? SVGElement.prototype : (T[name] || (name.includes('-') ? HTMLElement : HTMLUnknownElement)).prototype;
for (const n of split('section article aside nav header footer main figure figcaption small strong em b i u s code abbr cite sub sup center font label address noscript summary dd dt mark kbd samp var wbr search hgroup del ins')) if (!T[n]) T[n] = HTMLElement;

// --- document ---
class Document extends Node {
  get nodeType() { return 9; } get nodeName() { return '#document'; } get parentNode() { return null; } get parentElement() { return null; } get isConnected() { return true; } get ownerDocument() { return null; } get textContent() { return null; }
  get firstChild() { return this.documentElement; } get lastChild() { return this.documentElement; } get childNodes() { return list([this.documentElement]); } get children() { return list([this.documentElement]); } get firstElementChild() { return this.documentElement; } get nextSibling() { return null; } get previousSibling() { return null; }
  get documentElement() { return N.doc(0); } get scrollingElement() { return N.doc(0); } get head() { return N.doc(1); } get body() { return N.doc(2); } set body(v) {} get currentScript() { return N.doc(3); } get activeElement() { return N.doc(4) || (this._active && this._active.isConnected ? this._active : null) || this.body; }
  get doctype() { return { name: 'html', publicId: '', systemId: '', nodeType: 10 }; } get compatMode() { return 'CSS1Compat'; } get contentType() { return 'text/html'; } get characterSet() { return 'UTF-8'; } get charset() { return 'UTF-8'; } get inputEncoding() { return 'UTF-8'; }
  get URL() { return act(16); } get documentURI() { return act(16); } get baseURI() { return act(13, '') || act(16); } get domain() { return location.hostname; } set domain(v) {} get referrer() { return ''; } get location() { return location; } set location(v) { location.href = v; } get defaultView() { return G; } get lastModified() { return new Date().toLocaleString(); }
  get title() { const t = this.querySelector('title'); return t ? t.textContent.trim() : ''; } set title(v) { let t = this.querySelector('title'); if (!t) t = this.head.appendChild(this.createElement('title')); t.textContent = v; act(4, str(v)); } get cookie() { return act(9); } set cookie(v) { act(10, str(v)); }
  get hidden() { return false; } get visibilityState() { return 'visible'; } hasFocus() { return true; } get dir() { return this.documentElement.dir; } get designMode() { return 'off'; } get fullscreenElement() { return null; } get fullscreenEnabled() { return false; } get pointerLockElement() { return null; }
  get forms() { return this.getElementsByTagName('form'); } get images() { return this.getElementsByTagName('img'); } get scripts() { return this.getElementsByTagName('script'); } get links() { return this.querySelectorAll('a[href],area[href]'); } get anchors() { return this.querySelectorAll('a[name]'); } get embeds() { return list([]); } get all() { return this.getElementsByTagName('*'); }
  get styleSheets() { return list([...this.querySelectorAll('style,link[rel~=stylesheet]')].map(sheetOf)); } get adoptedStyleSheets() { return this._ad || []; } set adoptedStyleSheets(v) { for (const s of v) if (s._el && !s._el.isConnected) this.head.appendChild(s._el); def(this, { _ad: v }); } get fonts() { return { ready: Promise.resolve(), load: () => Promise.resolve([]), check: () => true, add: noop, addEventListener: noop, removeEventListener: noop, forEach: noop, status: 'loaded' }; }
  getElementById(i) { const h = N.doc(0); return h.id === i && i ? h : N.by(h, str(i), 0); } getElementsByName(n) { return this.querySelectorAll('[name="' + str(n).replace(/["\\]/g, '\\$&') + '"]'); } getElementsByClassName(c) { return list(N.by(N.doc(0), str(c), 1)); } getElementsByTagName(t) { const h = N.doc(0), l = N.by(h, str(t), 2); if (t === '*' || str(t).toLowerCase() === 'html') l.unshift(h); return list(l); }
  querySelector(s) { return N.query(N.doc(0), str(s), 0, true); } querySelectorAll(s) { return list(N.query(N.doc(0), str(s), 1, true)); }
  createElement(t) { t = str(t); if (!/^[a-z][^\s\/>]*$/i.test(t)) throw new DOMException("'" + t + "' is not a valid tag name", 'InvalidCharacterError'); const e = N.create(t.toLowerCase(), 0); if (registry.has(e.localName)) upgrade(e); return e; }
  createElementNS(ns, t) { return ns === SVGNS ? N.create(str(t).toLowerCase(), 4) : this.createElement(t); } createTextNode(s) { return N.create(str(s), 1); } createComment(s) { const c = N.create('', 3); if (s) c.data = s; return c; } createDocumentFragment() { return N.create('', 2); } createCDATASection(s) { return this.createTextNode(s); }
  createEvent(t) { const C = G[t] || G[str(t).replace(/s$/, '')] || Event; return new C(''); } createAttribute(n) { return { name: n, value: '' }; } createRange() { return new Range(); } createTreeWalker(r, w = -1, f) { return new TreeWalker(r, w, f); } createNodeIterator(r, w = -1, f) { return new TreeWalker(r, w, f); }
  importNode(n, d) { return n.cloneNode(d); } adoptNode(n) { n.remove(); return n; } contains(n) { return !!n && (n === this || n.isConnected); } getSelection() { return G.getSelection(); } elementFromPoint() { return this.body; } elementsFromPoint() { return [this.body]; } execCommand() { return false; } queryCommandSupported() { return false; } exitFullscreen() { return Promise.resolve(); } exitPointerLock() {}
  write(...a) { const f = N.parse(a.join(''), false), s = this.currentScript; each(f, e => 0); if (s && s.parentNode) put(s.parentNode, f, s.nextSibling); else if (this.readyState === 'loading') put(this.body, f, null); } writeln(...a) { this.write(a.join('') + '\n'); } open() { return this; } close() {}
  get implementation() { return { createHTMLDocument: t => ({ body: this.createElement('div'), head: this.createElement('div'), title: t || '', documentElement: this.createElement('div'), createElement: x => this.createElement(x), createDocumentFragment: () => this.createDocumentFragment(), implementation: this.implementation }), hasFeature: () => true, createDocument: () => this.createDocumentFragment() }; }
  get cloneNode() { return () => this; } append(...a) {} startViewTransition(f) { const p = Promise.resolve(f && f()); return { finished: p, ready: p, updateCallbackDone: p, skipTransition: noop }; }
}
const document = Object.create(Document.prototype); def(document, { _active: null, readyState: 'loading' }); Object.defineProperty(document, 'readyState', { writable: true, value: 'loading', enumerable: true });
class Range { constructor() { this.startContainer = this.endContainer = document; this.startOffset = this.endOffset = 0; this.collapsed = true; } setStart(n, o) { this.startContainer = n; this.startOffset = o; } setEnd(n, o) { this.endContainer = n; this.endOffset = o; } setStartBefore(n) { this.startContainer = n.parentNode; } setEndAfter(n) { this.endContainer = n.parentNode; } selectNode(n) { this.startContainer = this.endContainer = n; } selectNodeContents(n) { this.startContainer = this.endContainer = n; } collapse() {} createContextualFragment(h) { return N.parse(str(h), false); } getBoundingClientRect() { const n = this.startContainer; return n.getBoundingClientRect ? n.getBoundingClientRect() : new DOMRect(); } getClientRects() { return list([]); } cloneRange() { return this; } cloneContents() { return document.createDocumentFragment(); } deleteContents() {} insertNode() {} detach() {} get commonAncestorContainer() { return this.startContainer; } toString() { return ''; } }
class TreeWalker { constructor(root, w, f) { this.root = this.currentNode = root; this.whatToShow = w >>> 0; this.filter = f; } _ok(n) { if (!(this.whatToShow & (1 << (n.nodeType - 1)))) return 3; const f = this.filter; return f ? (typeof f === 'function' ? f(n) : f.acceptNode(n)) : 1; } nextNode() { let n = this.currentNode, r = 1; for (;;) { let x = r !== 2 ? n.firstChild : null; while (!x) { if (n === this.root) return null; x = n.nextSibling; if (!x) { n = n.parentNode; if (!n) return null; } } n = x; r = this._ok(n); if (r === 1) return this.currentNode = n; } } previousNode() { let n = this.currentNode; while (n !== this.root) { let x = n.previousSibling; if (x) { while (x.lastChild) x = x.lastChild; n = x; } else n = n.parentNode; if (!n) return null; if (this._ok(n) === 1) return this.currentNode = n; } return null; } parentNode() { let n = this.currentNode; while (n !== this.root && (n = n.parentNode)) if (this._ok(n) === 1) return this.currentNode = n; return null; } _kid(a, b) { for (let x = this.currentNode[a]; x; x = x[b]) if (this._ok(x) === 1) return this.currentNode = x; return null; } firstChild() { return this._kid('firstChild', 'nextSibling'); } lastChild() { return this._kid('lastChild', 'previousSibling'); } nextSibling() { return this._kid('nextSibling', 'nextSibling'); } previousSibling() { return this._kid('previousSibling', 'previousSibling'); } detach() {} }
G.NodeFilter = { SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_TEXT: 4, SHOW_COMMENT: 128, FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3 };

// --- Observers ---
class MutationObserver {
  constructor(f) { def(this, { _f: f, _t: [], _q: [], _p: false }); }
  observe(t, o = {}) { this._t = this._t.filter(x => x.t !== t); this._t.push({ t, o }); observers.add(this); } disconnect() { this._t = []; this._q = []; observers.delete(this); } takeRecords() { const q = this._q; this._q = []; return q; }
  _note(type, target, x) { for (const { t, o } of this._t) { if (!(type === 'childList' ? o.childList : type === 'attributes' ? (o.attributes || o.attributeFilter || o.attributeOldValue) && (!o.attributeFilter || o.attributeFilter.includes(x.attributeName)) : o.characterData)) continue; if (t !== target && !(o.subtree && t.contains(target))) continue;
    this._q.push({ type, target, addedNodes: list(x.addedNodes || []), removedNodes: list(x.removedNodes || []), attributeName: x.attributeName || null, oldValue: x.oldValue === undefined ? null : x.oldValue, nextSibling: x.nextSibling || null, previousSibling: null }); if (!this._p) { this._p = true; Promise.resolve().then(() => { this._p = false; const q = this.takeRecords(); if (q.length) try { this._f(q, this); } catch (e) { report(e); } }); } return; } }
}
class IntersectionObserver { // everything counts as visible, so that lazy content appears
  constructor(f, o = {}) { def(this, { _f: f }); this.root = o.root || null; this.rootMargin = '0px'; this.thresholds = [0]; } observe(t) { setTimeout(() => { const r = t.getBoundingClientRect(); try { this._f([{ target: t, isIntersecting: true, intersectionRatio: 1, boundingClientRect: r, intersectionRect: r, rootBounds: null, time: performance.now() }], this); } catch (e) { report(e); } }, 20); } unobserve() {} disconnect() {} takeRecords() { return []; } }
class ResizeObserver { constructor(f) { def(this, { _f: f }); } observe(t) { setTimeout(() => { if (!t.getBoundingClientRect) return; const r = t.getBoundingClientRect(), s = [{ inlineSize: r.width, blockSize: r.height }]; try { this._f([{ target: t, contentRect: new DOMRect(0, 0, r.width, r.height), borderBoxSize: s, contentBoxSize: s }], this); } catch (e) { report(e); } }, 20); } unobserve() {} disconnect() {} }
class PerformanceObserver { constructor() {} observe() {} disconnect() {} takeRecords() { return []; } static get supportedEntryTypes() { return []; } }

// --- Timers ---
let timers = new Map(), nextId = 1; const t0 = act(15);
const now = () => act(15) - t0, arm = () => { let m = Infinity; for (const t of timers.values()) if (t.at < m) m = t.at; act(14, m === Infinity ? -1 : Math.max(0, m - now())); };
const timer = (f, ms, rep, args) => { const id = nextId++; ms = Math.max(+ms || 0, rep ? 10 : 0); timers.set(id, { f, at: now() + ms, ms, rep, args }); arm(); return id; };
N.tick = () => {
  const n = now(), due = [...timers].filter(([, t]) => t.at <= n).sort((a, b) => a[1].at - b[1].at || a[0] - b[0]).slice(0, 100);
  for (const [id, t] of due) { if (!timers.has(id)) continue; if (t.rep) t.at = n + t.ms; else timers.delete(id); try { if (typeof t.f === 'function') t.f.apply(G, t.args); else (0, eval)(str(t.f)); } catch (e) { report(e); } }
  arm();
};
const clear = id => { if (timers.delete(id)) arm(); };

// --- URL ---
const pct = (s, re) => s.replace(re, c => encodeURIComponent(c));
class URLSearchParams {
  constructor(i = '') { def(this, { _l: [], _u: null }); if (typeof i === 'string') { if (i[0] === '?') i = i.slice(1); for (const p of i.split('&')) { if (!p) continue; const e = p.indexOf('='), d = s => { s = s.replace(/\+/g, ' '); try { return decodeURIComponent(s); } catch (_) { return s; } }; this._l.push(e < 0 ? [d(p), ''] : [d(p.slice(0, e)), d(p.slice(e + 1))]); } } else if (i && i[Symbol.iterator]) for (const [k, v] of i) this._l.push([str(k), str(v)]); else for (const k in i) this._l.push([k, str(i[k])]); }
  _s() { if (this._u) this._u._setq(this.toString()); } append(k, v) { this._l.push([str(k), str(v)]); this._s(); } delete(k) { this._l = this._l.filter(x => x[0] !== k); this._s(); } get(k) { const x = this._l.find(x => x[0] === str(k)); return x ? x[1] : null; } getAll(k) { return this._l.filter(x => x[0] === k).map(x => x[1]); } has(k) { return this._l.some(x => x[0] === k); }
  set(k, v) { const x = this._l.find(x => x[0] === k); if (x) { this._l = this._l.filter(y => y[0] !== k || y === x); x[1] = str(v); } else this._l.push([str(k), str(v)]); this._s(); } sort() { this._l.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0); this._s(); } forEach(f, t) { for (const [k, v] of this._l) f.call(t, v, k, this); }
  toString() { const e = s => encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase()); return this._l.map(([k, v]) => e(k) + '=' + e(v)).join('&'); } get size() { return this._l.length; } keys() { return this._l.map(x => x[0])[Symbol.iterator](); } values() { return this._l.map(x => x[1])[Symbol.iterator](); } entries() { return this._l.map(x => [...x])[Symbol.iterator](); } [Symbol.iterator]() { return this.entries(); }
}
class URL {
  constructor(u, b) { u = str(u); if (b !== undefined) b = new URL(b).href; let h = N.resolve(b === undefined ? null : b, u); if (h === null) { if (/^[a-z][a-z0-9+.-]*:/i.test(u)) h = u; else throw new TypeError('Invalid URL: ' + u); } if (/^https?:\/\/[^\/?#]+$/.test(h)) h += '/'; h = h.replace(/^(https?:\/\/[^\/?#]+)([?#])/, '$1/$2'); def(this, { _p: null, _sp: null }); this._set(h); }
  _set(h) { const m = /^([a-z][a-z0-9+.-]*:)(?:\/\/(?:([^\/?#@]*)@)?([^\/?#:]*)(?::(\d+))?)?([^?#]*)(\?[^#]*)?(#.*)?$/i.exec(h); if (!m) throw new TypeError('Invalid URL'); const p = { protocol: m[1].toLowerCase(), user: m[2] || '', hostname: m[3] || '', port: m[4] || '', pathname: m[5] || '', search: m[6] === '?' ? '' : m[6] || '', hash: m[7] === '#' ? '' : m[7] || '', auth: m[3] !== undefined }; if ((p.protocol === 'https:' && p.port === '443') || (p.protocol === 'http:' && p.port === '80')) p.port = ''; this._p = p; }
  get href() { const p = this._p; return p.protocol + (p.auth ? '//' + (p.user ? p.user + '@' : '') + this.host : '') + p.pathname + p.search + p.hash; } set href(v) { this._set(new URL(v).href); this._sp = null; } get host() { return this._p.hostname + (this._p.port ? ':' + this._p.port : ''); } set host(v) { const [h, p = ''] = str(v).split(':'); this._p.hostname = h; this._p.port = p; } get origin() { return /^https?:$/.test(this._p.protocol) ? this._p.protocol + '//' + this.host : 'null'; }
  get searchParams() { if (!this._sp) { this._sp = new URLSearchParams(this._p.search); this._sp._u = this; } return this._sp; } _setq(s) { this._p.search = s ? '?' + s : ''; } get username() { return this._p.user.split(':')[0]; } get password() { return this._p.user.split(':')[1] || ''; } toString() { return this.href; } toJSON() { return this.href; }
  static canParse(u, b) { try { new URL(u, b); return true; } catch (_) { return false; } } static parse(u, b) { try { return new URL(u, b); } catch (_) { return null; } } static createObjectURL(b) { return 'blob:marini/' + nextId++; } static revokeObjectURL() {}
}
for (const [k, f] of Object.entries({ protocol: v => str(v).replace(/:?$/, ':'), hostname: str, port: str, pathname: v => { v = pct(str(v), /[\s"<>`?#{}]/g); return v[0] === '/' ? v : '/' + v; }, search: v => { v = str(v); return !v || v === '?' ? '' : (v[0] === '?' ? '' : '?') + pct(v, /[\s"<>#]/g); }, hash: v => { v = str(v); return !v || v === '#' ? '' : (v[0] === '#' ? '' : '#') + pct(v, /[\s"<>`]/g); } })) getters(URL.prototype, { [k]: [function () { return this._p[k]; }, function (v) { this._p[k] = f(v); if (k === 'search') this._sp = null; }] });

// --- location, history ---
const here = () => new URL(act(16)), location = {};
getters(location, { href: [() => act(16), v => act(0, str(v), document.readyState === 'loading' ? 1 : 0)] }); for (const k in urlParts) getters(location, { [k]: [() => here()[k], v => { const u = here(); u[k] = v; act(0, u.href, 0); }] });
def(location, { assign: v => act(0, str(v), 0), replace: v => act(0, str(v), 1), reload: () => act(0, act(16), 2), toString: () => act(16), ancestorOrigins: list([]) });
let state = null; const history = { scrollRestoration: 'auto', back() { act(1, -1); }, forward() { act(1, 1); }, go(n) { n ? act(1, n) : location.reload(); }, pushState(s, _, u) { act(2, u === undefined || u === null ? act(16) : str(u), 0); state = s; }, replaceState(s, _, u) { act(2, u === undefined || u === null ? act(16) : str(u), 1); state = s; } }; getters(history, { length: () => act(8), state: () => state });

// --- Network ---
const te = s => N.encode(str(s)), td = b => { let s = N.decode(b); return s.charCodeAt(0) === 0xFEFF ? s.slice(1) : s; };
class Headers { constructor(i) { def(this, { _m: new Map() }); if (i instanceof Headers) i.forEach((v, k) => this.append(k, v)); else if (Array.isArray(i)) for (const [k, v] of i) this.append(k, v); else for (const k in i) this.append(k, i[k]); } append(k, v) { k = str(k).toLowerCase(); if (/[^!#$%&'*+.^_`|~0-9a-z-]/.test(k) || !k) throw new TypeError('Invalid header name'); v = str(v).trim().replace(/[\r\n]+/g, ' '); this._m.set(k, this._m.has(k) ? this._m.get(k) + ', ' + v : v); } set(k, v) { this._m.delete(str(k).toLowerCase()); this.append(k, v); } get(k) { const v = this._m.get(str(k).toLowerCase()); return v === undefined ? null : v; } has(k) { return this._m.has(str(k).toLowerCase()); } delete(k) { this._m.delete(str(k).toLowerCase()); } forEach(f, t) { for (const [k, v] of this._m) f.call(t, v, k, this); } keys() { return this._m.keys(); } values() { return this._m.values(); } entries() { return this._m.entries(); } [Symbol.iterator]() { return this._m.entries(); } }
class Blob { constructor(p = [], o = {}) { let n = 0; const b = p.map(x => x instanceof Blob ? new Uint8Array(x._b) : x instanceof ArrayBuffer ? new Uint8Array(x) : ArrayBuffer.isView(x) ? new Uint8Array(x.buffer, x.byteOffset, x.byteLength) : new Uint8Array(te(x))); for (const x of b) n += x.length; const u = new Uint8Array(n); n = 0; for (const x of b) { u.set(x, n); n += x.length; } def(this, { _b: u.buffer }); this.type = o.type || ''; } get size() { return this._b.byteLength; } text() { return Promise.resolve(td(this._b)); } arrayBuffer() { return Promise.resolve(this._b.slice(0)); } slice(a, b, t) { return new Blob([this._b.slice(a, b)], { type: t || this.type }); } }
class File extends Blob { constructor(p, n, o = {}) { super(p, o); this.name = n; this.lastModified = Date.now(); } }
class FormData { constructor(f, b) { def(this, { _l: [] }); if (f) for (const e of f.elements) { if (!e.name || e.disabled || (e.type === 'submit' || e.type === 'button' || e.type === 'reset') && e !== b || e.type === 'file' || /^(checkbox|radio)$/.test(e.type) && !e.checked) continue; this.append(e.name, e.value); } } append(k, v) { this._l.push([str(k), v instanceof Blob ? v : str(v)]); } set(k, v) { this.delete(k); this.append(k, v); } get(k) { const x = this._l.find(x => x[0] === k); return x ? x[1] : null; } getAll(k) { return this._l.filter(x => x[0] === k).map(x => x[1]); } has(k) { return this._l.some(x => x[0] === k); } delete(k) { this._l = this._l.filter(x => x[0] !== k); } forEach(f, t) { for (const [k, v] of this._l) f.call(t, v, k, this); } entries() { return this._l.map(x => [...x])[Symbol.iterator](); } keys() { return this._l.map(x => x[0])[Symbol.iterator](); } values() { return this._l.map(x => x[1])[Symbol.iterator](); } [Symbol.iterator]() { return this.entries(); } }
const bodyOf = (b, h) => { // -> string or ArrayBuffer, fills in the content type
  const ct = t => { if (!h.has('content-type')) h.set('content-type', t); };
  if (b === undefined || b === null) return null; if (typeof b === 'string') { ct('text/plain;charset=UTF-8'); return b; } if (b instanceof URLSearchParams) { ct('application/x-www-form-urlencoded;charset=UTF-8'); return b.toString(); } if (b instanceof Blob) { if (b.type) ct(b.type); return b._b; } if (b instanceof ArrayBuffer) return b; if (ArrayBuffer.isView(b)) return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength);
  if (b instanceof FormData) { const s = '----marini' + Math.random().toString(36).slice(2), q = x => x.replace(/[\r\n"]/g, c => encodeURIComponent(c)), p = []; for (const [k, v] of b._l) p.push('--' + s + '\r\nContent-Disposition: form-data; name="' + q(k) + '"' + (v instanceof Blob ? '; filename="' + q(v.name || 'blob') + '"\r\nContent-Type: ' + (v.type || 'application/octet-stream') : '') + '\r\n\r\n', v, '\r\n'); p.push('--' + s + '--\r\n'); ct('multipart/form-data; boundary=' + s); return new Blob(p)._b; } ct('text/plain;charset=UTF-8'); return str(b); };
const FORBID = /^(accept-encoding|access-control-.*|connection|content-length|cookie2?|date|dnt|expect|host|keep-alive|origin|referer|te|trailer|transfer-encoding|upgrade|via|proxy-.*|sec-.*|user-agent)$/, pending = new Map(); let netId = 1;
const send = (method, url, h, body, done) => { const id = netId++; let t = '', simple = /^(GET|HEAD|POST)$/.test(method); for (const [k, v] of h) { if (FORBID.test(k)) continue; t += k + ': ' + v + '\r\n'; if (!/^(accept|accept-language|content-language)$/.test(k) && !(k === 'content-type' && /^(text\/plain|application\/x-www-form-urlencoded|multipart\/form-data)/i.test(v))) simple = false; } pending.set(id, done); N.net(id, method, url, t, body, simple); return id; };
N.netdone = (id, status, url, head, buf) => { const f = pending.get(id); pending.delete(id); if (!f) return; const h = new Headers(); for (const l of head.split('\n')) { const c = l.indexOf(':'); if (c > 0) try { h.append(l.slice(0, c), l.slice(c + 1)); } catch (_) {} } f(status, url, h, buf); };
class Body { _init(b) { def(this, { _b: b, bodyUsed: false }); } _use() { if (this.bodyUsed) return Promise.reject(new TypeError('body used already')); this.bodyUsed = true; return Promise.resolve(this._b); } arrayBuffer() { return this._use(); } text() { return this._use().then(td); } json() { return this.text().then(JSON.parse); } blob() { return this._use().then(b => new Blob([b], { type: this.headers.get('content-type') || '' })); } formData() { return this.text().then(t => { const f = new FormData(); new URLSearchParams(t).forEach((v, k) => f.append(k, v)); return f; }); } get body() { const b = this._b; if (!b) return null; const me = this; return { getReader() { let d = false; return { read() { if (d) return Promise.resolve({ done: true, value: undefined }); d = me.bodyUsed = true; return Promise.resolve({ done: false, value: new Uint8Array(b) }); }, cancel: () => Promise.resolve(), releaseLock: noop, closed: Promise.resolve() }; }, cancel: () => Promise.resolve() }; } }
class Response extends Body { constructor(b, o = {}) { super(); this.headers = new Headers(o.headers); const d = bodyOf(b, this.headers); this._init(typeof d === 'string' ? te(d) : d || new ArrayBuffer(0)); this.status = o.status === undefined ? 200 : o.status; this.statusText = o.statusText || ''; this.ok = this.status >= 200 && this.status < 300; this.url = o.url || ''; this.type = 'basic'; this.redirected = !!o.redirected; } clone() { const r = new Response(this._b.slice(0), this); r.url = this.url; return r; } static json(d, o) { return new Response(JSON.stringify(d), o); } static error() { return new Response(null, { status: 0 }); } }
class Request extends Body { constructor(i, o = {}) { super(); const b = i instanceof Request ? i : null; this.url = b ? b.url : new URL(str(i), document.baseURI).href; this.method = (o.method || (b ? b.method : 'GET')).toUpperCase(); this.headers = new Headers(o.headers || (b ? b.headers : undefined)); this.credentials = o.credentials || 'same-origin'; this.mode = o.mode || 'cors'; this.signal = o.signal || (b ? b.signal : null) || new AbortController().signal; this.cache = 'default'; this.redirect = 'follow'; const d = bodyOf(o.body === undefined && b ? b._b : o.body, this.headers); this._init(d); } clone() { return new Request(this); } }
const fetch = (i, o) => new Promise((ok, no) => { const r = new Request(i, o), s = r.signal; if (s.aborted) return no(s.reason); s.addEventListener('abort', () => no(s.reason)); if (!r.headers.has('accept')) r.headers.set('accept', '*/*'); send(r.method, r.url, r.headers, r._b, (st, url, h, buf) => st ? ok(new Response(buf, { status: st, headers: h, url, redirected: url !== r.url })) : no(new TypeError('Failed to fetch'))); });
class XMLHttpRequest extends EventTarget {
  constructor() { super(); def(this, { _h: new Headers(), _rh: null, _buf: null, _id: 0, upload: new EventTarget() }); Object.assign(this, { readyState: 0, status: 0, statusText: '', responseType: '', responseURL: '', timeout: 0, withCredentials: false }); }
  open(m, u) { this._m = str(m).toUpperCase(); this._u = new URL(str(u), document.baseURI).href; this._h = new Headers(); this._buf = null; this.status = 0; this._st(1); } setRequestHeader(k, v) { this._h.append(k, v); } getResponseHeader(k) { return this._rh ? this._rh.get(k) : null; } getAllResponseHeaders() { let s = ''; if (this._rh) this._rh.forEach((v, k) => { s += k + ': ' + v + '\r\n'; }); return s; } overrideMimeType() {}
  _st(n) { this.readyState = n; this.dispatchEvent(new Event('readystatechange')); } _ev(t) { const n = this._buf ? this._buf.byteLength : 0; this.dispatchEvent(new G.ProgressEvent(t, { loaded: n, total: n, lengthComputable: true })); }
  send(b) { if (this.readyState !== 1) throw new DOMException('not opened', 'InvalidStateError'); const h = this._h, d = bodyOf(b, h); if (!h.has('accept')) h.set('accept', '*/*'); this._ev('loadstart'); const id = this._id = send(this._m, this._u, h, d, (st, url, rh, buf) => { if (this._id !== id) return; if (!st) { this._st(4); this._ev('error'); this._ev('loadend'); return; } this.status = st; this.statusText = st === 200 ? 'OK' : ''; this.responseURL = url; this._rh = rh; this._st(2); this._buf = buf; this._st(3); this._ev('progress'); this._st(4); this._ev('load'); this._ev('loadend'); }); }
  abort() { if (this.readyState > 1 || this._id) { this._id = 0; this.readyState = 0; this._ev('abort'); } } get responseText() { return this._buf ? td(this._buf) : ''; } get response() { if (this.readyState !== 4 && this.responseType) return null; switch (this.responseType) { case 'json': try { return JSON.parse(this.responseText); } catch (_) { return null; } case 'arraybuffer': return this._buf; case 'blob': return new Blob([this._buf || '']); case 'document': return this.responseXML; default: return this.responseText; } } get responseXML() { return new DOMParser().parseFromString(this.responseText, 'text/html'); }
}
Object.assign(XMLHttpRequest, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 }); def(XMLHttpRequest.prototype, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 });
class DOMParser { parseFromString(s, t) { const f = N.parse(str(s), /svg/.test(t)), d = document.createElement('html'), b = document.createElement('body'); N.insert(b, f, null); N.insert(d, b, null); return Object.assign(Object.create({ querySelector: q => d.querySelector(q), querySelectorAll: q => d.querySelectorAll(q), getElementById: i => N.by(d, str(i), 0), getElementsByTagName: q => d.getElementsByTagName(q), getElementsByClassName: q => d.getElementsByClassName(q), createElement: q => document.createElement(q) }), { documentElement: /svg|xml/.test(t) ? b.firstElementChild : d, body: b, head: d, nodeType: 9, get title() { const x = d.querySelector('title'); return x ? x.textContent : ''; }, get childNodes() { return b.childNodes; }, get firstChild() { return b.firstChild; }, get children() { return b.children; } }); } }
class XMLSerializer { serializeToString(n) { return N.html(n === document ? document.documentElement : n, true); } }
class AbortSignal extends EventTarget { constructor() { super(); this.aborted = false; this.reason = undefined; } throwIfAborted() { if (this.aborted) throw this.reason; } static abort(r) { const c = new AbortController(); c.abort(r); return c.signal; } static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException('timeout', 'TimeoutError')), ms); return c.signal; } static any(l) { const c = new AbortController(); for (const s of l) { if (s.aborted) c.abort(s.reason); s.addEventListener('abort', () => c.abort(s.reason)); } return c.signal; } }
class AbortController { constructor() { this.signal = new AbortSignal(); } abort(r) { const s = this.signal; if (s.aborted) return; s.aborted = true; s.reason = r === undefined ? new DOMException('The operation was aborted.', 'AbortError') : r; s.dispatchEvent(new Event('abort')); } }

// --- Storage and odds and ends ---
const storage = mem => {
  const base = mem === 'session';
  const native = (op, k, v) => N.store(base ? op + 5 : op, k, v);
  return new Proxy(def({}, {
    getItem: k => mem ? mem.has(str(k)) ? mem.get(str(k)) : null : native(0, str(k)),
    setItem: (k, v) => mem ? void mem.set(str(k), str(v)) : void native(1, str(k), str(v)),
    removeItem: k => mem ? void mem.delete(str(k)) : void native(2, str(k)),
    clear: () => mem ? mem.clear() : base ? native(4) : native(4),
    key: i => mem ? [...mem.keys()][i] ?? null : base ? native(3)[i] ?? null : native(3)[i] ?? null
  }), {
    get: (t, k) => k === 'length' ? (mem ? mem.size : native(3).length) : typeof k !== 'string' || k in t ? t[k] : t.getItem(k) ?? undefined,
    set: (t, k, v) => { t.setItem(k, v); return true; },
    deleteProperty: (t, k) => { t.removeItem(k); return true; },
    has: (t, k) => k in t || t.getItem(k) !== null,
    ownKeys: () => mem ? [...mem.keys()] : native(3),
    getOwnPropertyDescriptor: (t, k) => t.getItem(k) === null ? undefined : { value: t.getItem(k), enumerable: true, configurable: true, writable: true }
  });
};
const mql = q => { const m = new EventTarget(); getters(m, { matches: () => act(11, str(q)) }); m.media = str(q); m.onchange = null; m.addListener = m.removeListener = noop; return m; };
class TextEncoder { get encoding() { return 'utf-8'; } encode(s = '') { return new Uint8Array(te(s)); } encodeInto(s, u) { const b = this.encode(s).subarray(0, u.length); u.set(b); return { read: s.length, written: b.length }; } }
class TextDecoder { constructor(l = 'utf-8') { this.encoding = str(l).toLowerCase(); this.fatal = false; } decode(b) { if (!b) return ''; return td(b instanceof ArrayBuffer ? b : b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength)); } }
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const btoa = s => { s = str(s); let r = ''; for (let i = 0; i < s.length; i += 3) { const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2); if (a > 255 || b > 255 || c > 255) throw new DOMException('character out of range', 'InvalidCharacterError'); r += B64[a >> 2] + B64[(a & 3) << 4 | b >> 4] + (i + 1 < s.length ? B64[(b & 15) << 2 | c >> 6] : '=') + (i + 2 < s.length ? B64[c & 63] : '='); } return r; };
const atob = s => { s = str(s).replace(/[\s=]/g, ''); let r = '', a = 0, n = 0; for (const c of s) { const v = B64.indexOf(c); if (v < 0) throw new DOMException('bad base64', 'InvalidCharacterError'); a = (a << 6 | v) & 0xFFFFFF; if ((n += 6) >= 8) { n -= 8; r += String.fromCharCode(a >> n & 255); } } return r; };
const rnd = () => act(18), crypto = { getRandomValues(a) { const u = new Uint8Array(a.buffer, a.byteOffset, a.byteLength); for (let i = 0; i < u.length; ++i) u[i] = rnd() & 255; return a; }, randomUUID() { const h = [...this.getRandomValues(new Uint8Array(16))].map((x, i) => (i === 6 ? x & 15 | 64 : i === 8 ? x & 63 | 128 : x).toString(16).padStart(2, '0')).join(''); return h.replace(/^(.{8})(.{4})(.{4})(.{4})/, '$1-$2-$3-$4-'); }, subtle: undefined };
const show = v => typeof v === 'string' ? v : v instanceof Error ? str(v) + (v.stack ? '\n' + v.stack : '') : typeof v === 'object' && v !== null ? (() => { try { return v instanceof Node ? N.name(v) : JSON.stringify(v); } catch (_) { return str(v); } })() : str(v), log = (...a) => act(19, a.map(show).join(' '));
const console = { log, info: log, warn: log, error: log, debug: noop, trace: noop, dir: log, table: log, group: log, groupCollapsed: log, groupEnd: noop, time: noop, timeEnd: noop, timeLog: noop, count: noop, assert: (c, ...a) => { if (!c) log('Assertion failed', ...a); }, clear: noop };
const performance = { now, timeOrigin: Date.now(), mark: n => ({ name: n, startTime: now() }), measure: n => ({ name: n, duration: 0 }), clearMarks: noop, clearMeasures: noop, getEntries: () => [], getEntriesByType: () => [], getEntriesByName: () => [], setResourceTimingBufferSize: noop, timing: { navigationStart: Date.now(), domContentLoadedEventEnd: 0, loadEventEnd: 0 }, navigation: { type: 0 }, addEventListener: noop, toJSON: () => ({}) };
const UA = 'Mozilla/5.0 (X11; MariniOS x86_64) MariniWeb/1.0';
const navigator = { userAgent: UA, appName: 'Netscape', appVersion: '5.0 (X11)', appCodeName: 'Mozilla', product: 'Gecko', platform: 'MariniOS x86_64', vendor: '', language: 'de', languages: ['de', 'en'], onLine: true, cookieEnabled: true, doNotTrack: null, hardwareConcurrency: 1, maxTouchPoints: 0, webdriver: false, plugins: list([]), mimeTypes: list([]), pdfViewerEnabled: false, sendBeacon: () => true, javaEnabled: () => false, vibrate: () => false, clipboard: { writeText: t => { act(17, str(t)); return Promise.resolve(); }, readText: () => Promise.reject(new DOMException('not allowed', 'NotAllowedError')) }, permissions: { query: () => Promise.resolve({ state: 'denied', addEventListener: noop }) }, geolocation: { getCurrentPosition: (_, e) => e && setTimeout(() => e({ code: 1, message: 'denied' }), 0), watchPosition: () => 0, clearWatch: noop }, mediaDevices: undefined, storage: { estimate: () => Promise.resolve({ usage: 0, quota: 4e6 }), persist: () => Promise.resolve(false) } };
const fmtDate = (d, o = {}) => { d = d === undefined ? new Date() : new Date(d); if (isNaN(d)) return 'Invalid Date'; const p = n => str(n).padStart(2, '0'), M = ['Januar', 'Februar', 'März', 'April', 'Mai', 'Juni', 'Juli', 'August', 'September', 'Oktober', 'November', 'Dezember'], D = ['Sonntag', 'Montag', 'Dienstag', 'Mittwoch', 'Donnerstag', 'Freitag', 'Samstag']; let s = '';
  const any = o.year || o.month || o.day || o.weekday || o.dateStyle, time = o.hour || o.minute || o.second || o.timeStyle; if (o.weekday) s += o.weekday === 'long' ? D[d.getDay()] : D[d.getDay()].slice(0, 2);
  if (any && (o.year || o.month || o.day || o.dateStyle) || !any && !time) { const l = o.month === 'long' || o.month === 'short' || o.dateStyle === 'long' || o.dateStyle === 'full' || o.dateStyle === 'medium', f = !any && !time || o.dateStyle; if (s) s += ', '; const dd = o.day || f ? (o.day === '2-digit' ? p(d.getDate()) : d.getDate()) + '.' : ''; s += l ? (dd ? dd + ' ' : '') + (o.month === 'short' ? M[d.getMonth()].slice(0, 3) : M[d.getMonth()]) + (o.year || f ? ' ' + d.getFullYear() : '') : dd + (o.month || f ? (o.month === '2-digit' ? p(d.getMonth() + 1) : d.getMonth() + 1) + '.' : '') + (o.year || f ? d.getFullYear() : ''); }
  if (time) s += (s ? ', ' : '') + p(d.getHours()) + ':' + p(d.getMinutes()) + (o.second || o.timeStyle && o.timeStyle !== 'short' ? ':' + p(d.getSeconds()) : ''); return s; };
const fmtNum = (v, o = {}) => { v = +v; if (!isFinite(v)) return isNaN(v) ? 'NaN' : v < 0 ? '-∞' : '∞'; const c = o.style === 'currency', p = o.style === 'percent', lo = o.minimumFractionDigits ?? (c ? 2 : 0), hi = Math.max(lo, o.maximumFractionDigits ?? (c ? 2 : p ? 0 : 3)); let [i, f = ''] = Math.abs(p ? v * 100 : v).toFixed(hi).split('.'); while (f.length > lo && f.endsWith('0')) f = f.slice(0, -1); if (o.useGrouping !== false) i = i.replace(/\B(?=(\d{3})+$)/g, '.'); return (v < 0 ? '-' : '') + i + (f ? ',' + f : '') + (c ? ' ' + ({ EUR: '€', USD: '$', GBP: '£' }[o.currency] || o.currency) : p ? ' %' : o.unit ? ' ' + o.unit : ''); };
const intl = f => class { constructor(l, o) { def(this, { o: o || {} }); this.format = v => f(v, this.o); } formatToParts(v) { return [{ type: 'literal', value: this.format(v) }]; } resolvedOptions() { return { locale: 'de', timeZone: 'Europe/Berlin', ...this.o }; } static supportedLocalesOf() { return ['de']; } };
const Intl = { DateTimeFormat: intl(fmtDate), NumberFormat: intl(fmtNum), Collator: class { constructor() { this.compare = (a, b) => str(a).localeCompare(str(b)); } resolvedOptions() { return { locale: 'de' }; } }, PluralRules: class { select(n) { return n === 1 ? 'one' : 'other'; } resolvedOptions() { return { locale: 'de' }; } }, ListFormat: intl(l => [...l].join(', ')), RelativeTimeFormat: class { format(v, u) { const n = Math.abs(v), d = { second: 'Sekunde', minute: 'Minute', hour: 'Stunde', day: 'Tag', week: 'Woche', month: 'Monat', year: 'Jahr' }[str(u).replace(/s$/, '')] || u; return (v < 0 ? 'vor ' : 'in ') + n + ' ' + d + (n === 1 ? '' : /e$/.test(d) ? 'n' : 'en'); } }, getCanonicalLocales: l => [].concat(l || []) };
def(Date.prototype, { toLocaleDateString(l, o) { return fmtDate(this, o); }, toLocaleTimeString(l, o) { return fmtDate(this, o && (o.hour || o.minute || o.timeStyle) ? o : { hour: '2-digit', minute: '2-digit', second: '2-digit' }); }, toLocaleString(l, o) { return fmtDate(this, o || { dateStyle: 'short', timeStyle: 'medium' }); } }); def(Number.prototype, { toLocaleString(l, o) { return fmtNum(this, o); } });
const customElements = { define(n, C) { if (registry.has(n)) throw new DOMException(n + ' is defined already', 'NotSupportedError'); registry.set(n, C); for (const e of document.getElementsByTagName(n)) { upgrade(e); if (e.connectedCallback) try { e.connectedCallback(); } catch (x) { report(x); } } const w = waiting.get(n); if (w) w.forEach(f => f(C)); }, get: n => registry.get(n), whenDefined: n => registry.has(n) ? Promise.resolve(registry.get(n)) : new Promise(f => waiting.set(n, (waiting.get(n) || []).concat(f))), upgrade: noop };
class MessageChannel { constructor() { const mk = () => { const p = new EventTarget(); p.onmessage = null; p.start = p.close = noop; return p; }, a = mk(), b = mk(); a.postMessage = d => { W.message = 1; setTimeout(() => b.dispatchEvent(new G.MessageEvent('message', { data: d })), 0); }; b.postMessage = d => setTimeout(() => a.dispatchEvent(new G.MessageEvent('message', { data: d })), 0); this.port1 = a; this.port2 = b; } }
const noNodes = () => ({ iterateNext: () => null, snapshotItem: () => null, snapshotLength: 0, singleNodeValue: null, numberValue: 0, stringValue: '', booleanValue: false }); // XPath finds nothing
class XPathEvaluator { createExpression() { return { evaluate: noNodes }; } evaluate() { return noNodes(); } createNSResolver() { return null; } }
def(Document.prototype, { evaluate: noNodes });
const selection = { rangeCount: 0, isCollapsed: true, anchorNode: null, focusNode: null, anchorOffset: 0, focusOffset: 0, type: 'None', removeAllRanges: noop, addRange: noop, getRangeAt: () => new Range(), toString: () => '', collapse: noop, selectAllChildren: noop, empty: noop, containsNode: () => false, extend: noop };

// --- window ---
class Window extends EventTarget {}
Object.setPrototypeOf(G, Window.prototype);
def(G, { Window, EventTarget, Event, Node, NodeList, HTMLCollection, CharacterData, Text, Comment, DocumentFragment, ShadowRoot: DocumentFragment, Document, HTMLDocument: Document, Element, HTMLElement, SVGElement, HTMLUnknownElement, Attr, DOMRect, DOMRectReadOnly: DOMRect, DOMTokenList, CSSStyleDeclaration, DOMException, MutationObserver, IntersectionObserver, ResizeObserver, PerformanceObserver, URL, URLSearchParams, Headers, Request, Response, Blob, File, FormData, XMLHttpRequest, DOMParser, XMLSerializer, AbortController, AbortSignal, TextEncoder, TextDecoder, Range, TreeWalker, MessageChannel, XPathEvaluator, XPathResult: { FIRST_ORDERED_NODE_TYPE: 9, ORDERED_NODE_SNAPSHOT_TYPE: 7 }, SVGSVGElement: SVGElement, Intl,
  setTimeout: (f, ms, ...a) => timer(f, ms, false, a), setInterval: (f, ms, ...a) => timer(f, ms, true, a), clearTimeout: clear, clearInterval: clear, requestAnimationFrame: f => timer(() => f(now()), 33, false, []), cancelAnimationFrame: clear, requestIdleCallback: f => timer(() => f({ didTimeout: false, timeRemaining: () => 10 }), 30, false, []), cancelIdleCallback: clear, queueMicrotask: f => { Promise.resolve().then(f).catch(report); }, setImmediate: undefined,
  fetch, btoa, atob, matchMedia: mql, getComputedStyle: e => new Proxy({ el: e }, computedProxy), getSelection: () => selection, reportError: report, structuredClone: v => { const c = x => { if (typeof x !== 'object' || x === null) return x; if (x instanceof Date) return new Date(+x); if (x instanceof Map) return new Map([...x].map(([k, y]) => [c(k), c(y)])); if (x instanceof Set) return new Set([...x].map(c)); if (Array.isArray(x)) return x.map(c); const o = {}; for (const k in x) o[k] = c(x[k]); return o; }; return c(v); },
  alert: m => { act(7, str(m)); }, confirm: m => { act(7, str(m)); return false; }, prompt: m => { act(7, str(m)); return null; }, open: u => { if (u) act(0, str(u), 3); return null; }, close: noop, print: noop, stop: noop, focus: noop, blur: noop, moveTo: noop, resizeTo: noop, postMessage: (d, o) => { setTimeout(() => G.dispatchEvent(new G.MessageEvent('message', { data: d, origin: location.origin, source: G })), 0); },
  scrollTo: (x, y) => act(3, typeof x === 'object' && x ? +x.top || 0 : +y || 0), scrollBy: (x, y) => act(3, N.view()[2] + (typeof x === 'object' && x ? +x.top || 0 : +y || 0)), CSS: { supports: (a, b) => act(12, b === undefined ? str(a) : '(' + a + ':' + b + ')'), escape: s => str(s).replace(/[^\w-]|^(?=\d)/g, c => c ? '\\' + c : '\\3') } });
for (const k of ['addEventListener', 'removeEventListener', 'dispatchEvent']) def(G, { [k]: EventTarget.prototype[k].bind(G) }); // also called without window.
G.scroll = G.scrollTo; Object.assign(G, { console, performance, navigator, history, crypto, customElements, document, onerror: null, onload: null, isSecureContext: location.protocol === 'https:', origin: location.origin, name: '', closed: false, opener: null, status: '', length: 0, devicePixelRatio: 1, screen: { width: 1280, height: 800, availWidth: 1280, availHeight: 800, colorDepth: 24, pixelDepth: 24, orientation: { type: 'landscape-primary', angle: 0, addEventListener: noop } }, visualViewport: Object.assign(new EventTarget(), { scale: 1, offsetTop: 0, offsetLeft: 0 }) });
G.localStorage = storage(null); G.sessionStorage = storage('session');
for (const k of ['window', 'self', 'top', 'parent', 'frames']) Object.defineProperty(G, k, { value: G, writable: k !== 'window', configurable: k !== 'window', enumerable: true });
Object.defineProperty(G, 'location', { get: () => location, set: v => { location.href = v; }, enumerable: true, configurable: false });
getters(G, { innerWidth: () => N.view()[0], innerHeight: () => N.view()[1], outerWidth: () => N.view()[0], outerHeight: () => N.view()[1] + 90, scrollX: () => 0, scrollY: () => N.view()[2], pageXOffset: () => 0, pageYOffset: () => N.view()[2], screenX: () => 0, screenY: () => 0, screenLeft: () => 0, screenTop: () => 0, frameElement: () => null });
getters(G.visualViewport, { width: () => N.view()[0], height: () => N.view()[1] });
getters(document, { onreadystatechange: [function () { return this._ors || null; }, function (f) { def(this, { _ors: f }); this.addEventListener('readystatechange', e => f.call(this, e)); }] });
// Elements with an id are reachable as global variables, as old pages expect
Object.setPrototypeOf(Window.prototype, new Proxy(EventTarget.prototype, { get: (t, k, r) => { if (typeof k !== 'string' || k in t) return Reflect.get(t, k, r); return N.by(N.doc(0), k, 0) || undefined; }, has: (t, k) => k in t || (typeof k === 'string' && k.length < 100 && !/^(__|webkit|moz|ms|on)/.test(k) && N.by(N.doc(0), k, 0) !== null) }));
for (const e of N.query(N.doc(0), '*', 1, true)) for (const a of N.attrs(e)) if (a.startsWith('on')) W[a.slice(2)] = true;
})
