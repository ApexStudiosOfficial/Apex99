/* webnet.js - fetch, XMLHttpRequest and their friends for Apex Thundershock (Milestone 33).
   tools/mkwebnet.py turns this into webnet.h, which webjs.c runs after its own bootstrap.
   The requests themselves are made by ApexOS (__netStart runs one on a thread of its own;
   __netDone comes back with the answer on the desktop's thread); this is the web's side of it. */
(function (g) {
  'use strict';
  const pending = new Map();
  g.__netDone = (id, status, url, head, body, err) => {
    const f = pending.get(id);
    if (!f) return;
    pending.delete(id);
    f(status, url, head, body, err);
  };

  /* ---- Headers */
  const norm = k => String(k).toLowerCase().trim();
  class Headers {
    constructor(init) {
      this._m = new Map();
      if (init == null) return;
      if (init instanceof Headers) init.forEach((v, k) => this.append(k, v));
      else if (Array.isArray(init) || (typeof init === 'object' && Symbol.iterator in init)) for (const [k, v] of init) this.append(k, v);
      else if (typeof init === 'object') for (const k of Object.keys(init)) this.append(k, init[k]);
    }
    append(k, v) { k = norm(k); v = String(v); const o = this._m.get(k); this._m.set(k, o == null ? v : (k === 'set-cookie' ? o + '\n' : o + ', ') + v); }
    set(k, v) { this._m.set(norm(k), String(v)); }
    get(k) { const v = this._m.get(norm(k)); return v == null ? null : v; }
    has(k) { return this._m.has(norm(k)); }
    delete(k) { this._m.delete(norm(k)); }
    forEach(f, t) { for (const [k, v] of [...this._m].sort((a, b) => a[0] < b[0] ? -1 : 1)) f.call(t, v, k, this); }
    keys() { return [...this._m.keys()].sort()[Symbol.iterator](); }
    values() { return [...this.entries()].map(x => x[1])[Symbol.iterator](); }
    entries() { return [...this._m].sort((a, b) => a[0] < b[0] ? -1 : 1)[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    getSetCookie() { const v = this._m.get('set-cookie'); return v ? v.split('\n') : []; }
  }
  g.Headers = Headers;
  /* "HTTP/1.1 200 OK\r\nA: b\r\n..." -> [statusText, Headers] */
  function parseHead(raw) {
    const h = new Headers();
    let text = '';
    if (!raw) return [text, h];
    const lines = String(raw).split('\r\n');
    const m = /^HTTP\/[\d.]+\s+\d+\s*(.*)$/.exec(lines[0] || '');
    if (m) text = m[1];
    for (let i = 1; i < lines.length; i++) {
      const j = lines[i].indexOf(':');
      if (j > 0) h.append(lines[i].slice(0, j), lines[i].slice(j + 1).trim());
    }
    return [text, h];
  }

  /* ---- bodies: strings, ArrayBuffers, typed arrays, Blobs, FormData, URLSearchParams */
  const enc = s => new TextEncoder().encode(String(s));
  class Blob {
    constructor(parts, opt) {
      const bufs = [];
      for (const p of parts || []) {
        if (p instanceof Blob) bufs.push(p._b);
        else if (p instanceof ArrayBuffer) bufs.push(new Uint8Array(p));
        else if (ArrayBuffer.isView(p)) bufs.push(new Uint8Array(p.buffer, p.byteOffset, p.byteLength));
        else bufs.push(enc(p));
      }
      let n = 0;
      for (const b of bufs) n += b.length;
      this._b = new Uint8Array(n);
      let o = 0;
      for (const b of bufs) { this._b.set(b, o); o += b.length; }
      this.type = opt && opt.type ? String(opt.type).toLowerCase() : '';
    }
    get size() { return this._b.length; }
    text() { return Promise.resolve(__utf8(this._b.buffer.slice(this._b.byteOffset, this._b.byteOffset + this._b.length))); }
    arrayBuffer() { return Promise.resolve(this._b.buffer.slice(this._b.byteOffset, this._b.byteOffset + this._b.length)); }
    bytes() { return this.arrayBuffer().then(b => new Uint8Array(b)); }
    slice(a, b, t) { const r = new Blob([], { type: t }); r._b = this._b.slice(a, b); return r; }
    stream() { throw new TypeError('Blob streams are not supported'); }
  }
  g.Blob = Blob;
  g.File = class File extends Blob { constructor(p, name, o) { super(p, o); this.name = String(name); this.lastModified = Date.now(); } };
  class FormData {
    constructor(form) {
      this._p = [];
      if (form && form.querySelectorAll)
        for (const e of form.querySelectorAll('input,select,textarea')) {
          const n = e.getAttribute('name');
          if (!n || e.disabled) continue;
          const t = (e.getAttribute('type') || '').toLowerCase();
          if ((t === 'checkbox' || t === 'radio') && !e.checked) continue;
          if (t === 'submit' || t === 'button' || t === 'file') continue;
          this._p.push([n, String(e.value ?? '')]);
        }
    }
    append(k, v) { this._p.push([String(k), v instanceof Blob ? v : String(v)]); }
    set(k, v) { this.delete(k); this.append(k, v); }
    get(k) { const x = this._p.find(x => x[0] === k); return x ? x[1] : null; }
    getAll(k) { return this._p.filter(x => x[0] === k).map(x => x[1]); }
    has(k) { return this._p.some(x => x[0] === k); }
    delete(k) { this._p = this._p.filter(x => x[0] !== k); }
    forEach(f, t) { for (const [k, v] of this._p) f.call(t, v, k, this); }
    entries() { return this._p.map(x => [...x])[Symbol.iterator](); }
    keys() { return this._p.map(x => x[0])[Symbol.iterator](); }
    values() { return this._p.map(x => x[1])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
  }
  g.FormData = FormData;
  /* what's sent: [bytes or string, content type] */
  function bodyOf(b) {
    if (b == null) return [undefined, null];
    if (typeof b === 'string') return [b, 'text/plain;charset=UTF-8'];
    if (b instanceof g.URLSearchParams) return [b.toString(), 'application/x-www-form-urlencoded;charset=UTF-8'];
    if (b instanceof Blob) return [b._b.buffer.slice(b._b.byteOffset, b._b.byteOffset + b._b.length), b.type || null];
    if (b instanceof ArrayBuffer) return [b, null];
    if (ArrayBuffer.isView(b)) return [b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength), null];
    if (b instanceof FormData) {
      const bd = '----ApexThundershock' + Math.random().toString(16).slice(2);
      const parts = [];
      for (const [k, v] of b._p) {
        if (v instanceof Blob) parts.push('--' + bd + '\r\nContent-Disposition: form-data; name="' + k + '"; filename="' + (v.name || 'blob') + '"\r\nContent-Type: ' + (v.type || 'application/octet-stream') + '\r\n\r\n', v, '\r\n');
        else parts.push('--' + bd + '\r\nContent-Disposition: form-data; name="' + k + '"\r\n\r\n' + v + '\r\n');
      }
      parts.push('--' + bd + '--\r\n');
      const all = new Blob(parts);
      return [all._b.buffer, 'multipart/form-data; boundary=' + bd];
    }
    return [String(b), 'text/plain;charset=UTF-8'];
  }

  /* ---- AbortController */
  class AbortSignal {
    constructor() { this.aborted = false; this.reason = undefined; this._l = []; this.onabort = null; }
    addEventListener(t, f) { if (t === 'abort') this._l.push(f); }
    removeEventListener(t, f) { this._l = this._l.filter(x => x !== f); }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    _fire() { const e = { type: 'abort', target: this }; for (const f of this._l.slice()) try { f.call(this, e); } catch (x) { __err(x); } if (this.onabort) try { this.onabort(e); } catch (x) { __err(x); } }
    static abort(r) { const c = new AbortController(); c.abort(r); return c.signal; }
    static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException('The operation timed out.', 'TimeoutError')), ms); return c.signal; }
    static any(list) { const c = new AbortController(); for (const s of list) { if (s.aborted) { c.abort(s.reason); break; } s.addEventListener('abort', () => c.abort(s.reason)); } return c.signal; }
  }
  g.AbortSignal = AbortSignal;
  g.AbortController = class AbortController {
    constructor() { this.signal = new AbortSignal(); }
    abort(r) { const s = this.signal; if (s.aborted) return; s.aborted = true; s.reason = r === undefined ? new DOMException('This operation was aborted', 'AbortError') : r; s._fire(); }
  };
  if (!g.DOMException) g.DOMException = class DOMException extends Error { constructor(m, n) { super(m); this.name = n || 'Error'; } };

  /* ---- Request and Response */
  class Body {
    _take() { if (this.bodyUsed) return Promise.reject(new TypeError('Body has already been consumed.')); this.bodyUsed = true; return Promise.resolve(this._b); }
    text() { return this._take().then(b => b == null ? '' : typeof b === 'string' ? b : __utf8(b)); }
    json() { return this.text().then(t => JSON.parse(t)); }
    arrayBuffer() { return this._take().then(b => b == null ? new ArrayBuffer(0) : typeof b === 'string' ? enc(b).buffer : b); }
    bytes() { return this.arrayBuffer().then(b => new Uint8Array(b)); }
    blob() { return this.arrayBuffer().then(b => new Blob([b], { type: this.headers.get('content-type') || '' })); }
    formData() { return this.text().then(t => { const f = new FormData(); for (const [k, v] of new g.URLSearchParams(t)) f.append(k, v); return f; }); }
    get body() { return this._b == null ? null : { locked: false, getReader: () => { let done = false; const self = this; return { read() { if (done) return Promise.resolve({ done: true }); done = true; return self.bytes().then(v => ({ done: false, value: v })); }, releaseLock() {}, cancel() { return Promise.resolve(); } }; } }; }
  }
  class Request extends Body {
    constructor(input, init) {
      super();
      init = init || {};
      if (input instanceof Request) {
        this.url = input.url; this.method = input.method; this.headers = new Headers(input.headers); this._b = input._b; this.signal = input.signal;
      } else { this.url = new g.URL(String(input), g.location.href).href; this.method = 'GET'; this.headers = new Headers(); this._b = null; this.signal = null; }
      if (init.method) this.method = String(init.method).toUpperCase();
      if (init.headers) this.headers = new Headers(init.headers);
      if (init.body !== undefined) this._b = init.body;
      if (init.signal) this.signal = init.signal;
      this.credentials = init.credentials || 'same-origin'; this.mode = init.mode || 'cors'; this.cache = init.cache || 'default';
      this.redirect = init.redirect || 'follow'; this.referrer = 'about:client'; this.bodyUsed = false;
    }
    clone() { return new Request(this); }
  }
  g.Request = Request;
  class Response extends Body {
    constructor(body, init) {
      super();
      init = init || {};
      this._b = body == null ? null : body instanceof ArrayBuffer || typeof body === 'string' ? body : bodyOf(body)[0];
      this.status = init.status === undefined ? 200 : init.status;
      this.statusText = init.statusText || '';
      this.headers = new Headers(init.headers);
      this.ok = this.status >= 200 && this.status < 300;
      this.url = init.url || ''; this.redirected = !!init.redirected; this.type = 'basic'; this.bodyUsed = false;
    }
    clone() { const r = new Response(this._b, this); r.url = this.url; return r; }
    static json(v, i) { const r = new Response(JSON.stringify(v), i); if (!r.headers.has('content-type')) r.headers.set('content-type', 'application/json'); return r; }
    static error() { const r = new Response(null, { status: 0 }); r.type = 'error'; return r; }
    static redirect(u, s) { return new Response(null, { status: s || 302, headers: { location: String(u) } }); }
  }
  g.Response = Response;

  /* the headers as lines for ApexOS; the content type apart */
  function headerLines(h) {
    let s = '', ct = null;
    h.forEach((v, k) => {
      if (k === 'content-type') { ct = v; return; }
      if (/^(host|connection|content-length|cookie|user-agent|accept-encoding|transfer-encoding|keep-alive|upgrade|te|trailer|expect)$/.test(k)) return;
      if (/[\r\n]/.test(k + v)) return;
      s += k + ': ' + v + '\r\n';
    });
    return [s, ct];
  }

  g.fetch = function fetch(input, init) {
    return new Promise((resolve, reject) => {
      let req;
      try { req = new Request(input, init); } catch (e) { reject(new TypeError(e.message)); return; }
      const sig = req.signal;
      if (sig && sig.aborted) { reject(sig.reason); return; }
      if (!/^https?:/i.test(req.url)) {
        if (/^data:/i.test(req.url)) {
          const m = /^data:([^,]*?)(;base64)?,(.*)$/s.exec(req.url);
          if (!m) { reject(new TypeError('Failed to fetch')); return; }
          const raw = m[2] ? atob(m[3]) : decodeURIComponent(m[3]);
          const b = new Uint8Array(raw.length);
          for (let i = 0; i < raw.length; i++) b[i] = raw.charCodeAt(i);
          resolve(new Response(b.buffer, { status: 200, headers: { 'content-type': m[1] || 'text/plain' }, url: req.url }));
          return;
        }
        reject(new TypeError('Failed to fetch: ' + req.url.split(':')[0] + ' addresses are not supported'));
        return;
      }
      const [body, bodyType] = bodyOf(req._b);
      const [lines, ct] = headerLines(req.headers);
      const id = __netStart(req.method, req.url, lines, req.method === 'GET' || req.method === 'HEAD' ? undefined : body, ct || bodyType || '');
      if (!id) { reject(new TypeError('Failed to fetch: too many requests at once')); return; }
      let done = false;
      if (sig) sig.addEventListener('abort', () => { if (done) return; done = true; pending.delete(id); __netCancel(id); reject(sig.reason); });
      pending.set(id, (status, url, head, buf, err) => {
        if (done) return;
        done = true;
        if (err) { reject(new TypeError('Failed to fetch: ' + err)); return; }
        const [text, h] = parseHead(head);
        const r = new Response(req.method === 'HEAD' ? null : buf, { status, statusText: text, headers: h, url });
        r.redirected = url !== req.url;
        resolve(r);
      });
    });
  };

  /* ---- XMLHttpRequest */
  const XS = { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 };
  class XHRTarget {
    constructor() { this._l = {}; }
    addEventListener(t, f) { (this._l[t] = this._l[t] || []).push(f); }
    removeEventListener(t, f) { const l = this._l[t]; if (l) this._l[t] = l.filter(x => x !== f); }
    dispatchEvent(e) { e.target = e.currentTarget = this; for (const f of (this._l[e.type] || []).slice()) try { f.call(this, e); } catch (x) { __err(x); } const h = this['on' + e.type]; if (typeof h === 'function') try { h.call(this, e); } catch (x) { __err(x); } return true; }
  }
  class XMLHttpRequest extends XHRTarget {
    constructor() {
      super();
      this.readyState = 0; this.status = 0; this.statusText = ''; this.responseURL = ''; this.responseType = '';
      this.timeout = 0; this.withCredentials = false; this._h = new Headers(); this._rh = new Headers(); this._head = '';
      this._buf = null; this._id = 0; this._text = null; this._json = undefined;
      this.upload = new XHRTarget();
    }
    open(method, url, async, user, pass) {
      this._method = String(method).toUpperCase();
      this._url = new g.URL(String(url), g.location.href).href;
      this._async = async !== false;
      this._h = new Headers(); this._rh = new Headers(); this._buf = null; this._text = null; this._json = undefined;
      this.status = 0; this.statusText = ''; this.responseURL = '';
      this._state(1);
    }
    setRequestHeader(k, v) { if (this.readyState !== 1) throw new DOMException('InvalidStateError', 'InvalidStateError'); this._h.append(k, v); }
    getResponseHeader(k) { return this.readyState >= 2 ? this._rh.get(k) : null; }
    getAllResponseHeaders() { if (this.readyState < 2) return ''; let s = ''; this._rh.forEach((v, k) => { s += k + ': ' + v + '\r\n'; }); return s; }
    overrideMimeType(m) { this._mime = m; }
    _state(n) { this.readyState = n; this.dispatchEvent({ type: 'readystatechange' }); }
    _ev(t, o) { const e = Object.assign({ type: t, lengthComputable: false, loaded: 0, total: 0 }, o || {}); this.dispatchEvent(e); }
    get responseText() {
      if (this.responseType !== '' && this.responseType !== 'text') throw new DOMException('InvalidStateError', 'InvalidStateError');
      if (this.readyState < 3 || this._buf == null) return '';
      if (this._text == null) this._text = __utf8(this._buf);
      return this._text;
    }
    get response() {
      if (this.readyState < 4) return this.responseType === '' || this.responseType === 'text' ? '' : null;
      const b = this._buf || new ArrayBuffer(0);
      switch (this.responseType) {
        case 'arraybuffer': return b;
        case 'blob': return new Blob([b], { type: this._rh.get('content-type') || '' });
        case 'json': try { if (this._json === undefined) this._json = JSON.parse(this._text != null ? this._text : (this._text = __utf8(b))); return this._json; } catch (e) { return null; }
        case 'document': { const t = __utf8(b); const div = g.document.createElement('div'); div.innerHTML = t; return { documentElement: div, body: div, querySelector: s => div.querySelector(s), querySelectorAll: s => div.querySelectorAll(s), getElementById: i => div.querySelector('#' + i), getElementsByTagName: n => div.getElementsByTagName(n) }; }
        default: return this.responseText;
      }
    }
    get responseXML() { return this.responseType === 'document' ? this.response : null; }
    _finish(status, url, head, buf, err) {
      if (this._aborted) return;
      if (this._timer) { clearTimeout(this._timer); this._timer = 0; }
      if (err) {
        this.status = 0; this._state(4);
        this._ev('error'); this._ev('loadend');
        return;
      }
      const [text, h] = parseHead(head);
      this.status = status; this.statusText = text; this._rh = h; this.responseURL = url;
      this._buf = buf;
      this._state(2);
      this._state(3);
      const n = buf ? buf.byteLength : 0;
      this._ev('progress', { lengthComputable: true, loaded: n, total: n });
      this._state(4);
      this._ev('load', { lengthComputable: true, loaded: n, total: n });
      this._ev('loadend', { lengthComputable: true, loaded: n, total: n });
    }
    send(body) {
      if (this.readyState !== 1) throw new DOMException('InvalidStateError', 'InvalidStateError');
      this._aborted = false;
      if (!/^https?:/i.test(this._url)) { setTimeout(() => this._finish(0, '', '', null, 'unsupported address'), 0); return; }
      const hasBody = this._method !== 'GET' && this._method !== 'HEAD';
      const [b, bt] = hasBody ? bodyOf(body) : [undefined, null];
      const [lines, ct] = headerLines(this._h);
      const type = ct || bt || '';
      if (!this._async) {
        const r = __netSync(this._method, this._url, lines, b, type);
        this._finish(r[0], r[1], r[2], r[3], r[4]);
        return;
      }
      this._ev('loadstart');
      this._id = __netStart(this._method, this._url, lines, b, type);
      if (!this._id) { setTimeout(() => this._finish(0, '', '', null, 'too many requests'), 0); return; }
      pending.set(this._id, (s, u, h, buf, err) => this._finish(s, u, h, buf, err));
      if (this.timeout > 0) this._timer = setTimeout(() => {
        if (this.readyState === 4) return;
        pending.delete(this._id); __netCancel(this._id); this._aborted = true;
        this.status = 0; this._state(4); this._ev('timeout'); this._ev('loadend');
      }, this.timeout);
    }
    abort() {
      if (this._id) { pending.delete(this._id); __netCancel(this._id); }
      if (this.readyState === 0 || this.readyState === 4) { this.readyState = 0; return; }
      this._aborted = true;
      this.status = 0;
      this._state(4);
      this._ev('abort'); this._ev('loadend');
      this.readyState = 0;
    }
  }
  Object.assign(XMLHttpRequest, XS);
  Object.assign(XMLHttpRequest.prototype, XS);
  g.XMLHttpRequest = XMLHttpRequest;


  /* ---- more of the platform that frameworks look for (Milestone 33) */
  const d = g.document, EP = g.__ElementProto, TP = g.__TextProto;
  /* the element interfaces, each matching its own tags (instanceof HTMLIFrameElement is only true for an iframe) */
  const ifaces = {
    HTMLIFrameElement: 'IFRAME', HTMLAnchorElement: 'A', HTMLAreaElement: 'AREA', HTMLImageElement: 'IMG', HTMLInputElement: 'INPUT',
    HTMLButtonElement: 'BUTTON', HTMLFormElement: 'FORM', HTMLScriptElement: 'SCRIPT', HTMLTemplateElement: 'TEMPLATE',
    HTMLCanvasElement: 'CANVAS', HTMLVideoElement: 'VIDEO', HTMLAudioElement: 'AUDIO', HTMLMediaElement: 'VIDEO AUDIO',
    HTMLSelectElement: 'SELECT', HTMLOptionElement: 'OPTION', HTMLOptGroupElement: 'OPTGROUP', HTMLTextAreaElement: 'TEXTAREA',
    HTMLLabelElement: 'LABEL', HTMLDivElement: 'DIV', HTMLSpanElement: 'SPAN', HTMLParagraphElement: 'P',
    HTMLHeadingElement: 'H1 H2 H3 H4 H5 H6', HTMLLIElement: 'LI', HTMLUListElement: 'UL', HTMLOListElement: 'OL',
    HTMLDListElement: 'DL', HTMLTableElement: 'TABLE', HTMLTableRowElement: 'TR', HTMLTableCellElement: 'TD TH',
    HTMLTableSectionElement: 'THEAD TBODY TFOOT', HTMLLinkElement: 'LINK', HTMLStyleElement: 'STYLE', HTMLMetaElement: 'META',
    HTMLBodyElement: 'BODY', HTMLHtmlElement: 'HTML', HTMLHeadElement: 'HEAD', HTMLBRElement: 'BR', HTMLHRElement: 'HR',
    HTMLPreElement: 'PRE', HTMLObjectElement: 'OBJECT', HTMLEmbedElement: 'EMBED', HTMLSourceElement: 'SOURCE',
    HTMLFieldSetElement: 'FIELDSET', HTMLLegendElement: 'LEGEND', HTMLDialogElement: 'DIALOG', HTMLDetailsElement: 'DETAILS',
    HTMLSlotElement: 'SLOT', HTMLPictureElement: 'PICTURE', HTMLTitleElement: 'TITLE', HTMLBaseElement: 'BASE',
    HTMLQuoteElement: 'Q BLOCKQUOTE', HTMLModElement: 'INS DEL', HTMLProgressElement: 'PROGRESS', HTMLMeterElement: 'METER',
    HTMLOutputElement: 'OUTPUT', HTMLDataElement: 'DATA', HTMLTimeElement: 'TIME', HTMLMapElement: 'MAP', HTMLTrackElement: 'TRACK',
    SVGSVGElement: 'SVG', SVGElement: 'SVG PATH G CIRCLE RECT LINE POLYLINE POLYGON ELLIPSE TEXT TSPAN DEFS USE SYMBOL LINEARGRADIENT RADIALGRADIENT STOP CLIPPATH MASK PATTERN IMAGE FOREIGNOBJECT TITLE DESC',
  };
  const isEl = o => !!o && typeof o === 'object' && Object.getPrototypeOf(o) === EP;
  const isText = o => !!o && typeof o === 'object' && Object.getPrototypeOf(o) === TP;
  const iface = (name, test) => {
    const F = { [name]: function () { throw new TypeError('Illegal constructor'); } }[name];
    F.prototype = EP;
    Object.defineProperty(F, Symbol.hasInstance, { value: test });
    g[name] = F;
  };
  for (const k of Object.keys(ifaces)) { const tags = ifaces[k].split(' '); iface(k, o => isEl(o) && tags.includes(String(o.tagName).toUpperCase())); }
  for (const k of ['Element', 'HTMLElement']) iface(k, isEl);
  iface('HTMLUnknownElement', o => false);
  iface('Node', o => isEl(o) || isText(o) || o === d || !!(o && o.__frag));
  iface('CharacterData', isText); iface('Text', isText); iface('Comment', o => false);
  g.Text.prototype = TP; g.CharacterData.prototype = TP;
  iface('DocumentFragment', o => !!(o && o.__frag));
  iface('Document', o => o === d || !!(o && o.__doc)); g.HTMLDocument = g.Document;
  iface('EventTarget', o => isEl(o) || isText(o) || o === d || o === g);
  Object.assign(g.Node, { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_FRAGMENT_NODE: 11,
    DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2, DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16 });
  EP.DOCUMENT_POSITION_FOLLOWING = 4; EP.DOCUMENT_POSITION_PRECEDING = 2;

  /* document fragments: appending one moves its children */
  d.createDocumentFragment = () => { const f = d.createElement('div'); Object.defineProperty(f, '__frag', { value: true }); Object.defineProperty(f, 'nodeType', { value: 11 }); Object.defineProperty(f, 'nodeName', { value: '#document-fragment' }); return f; };
  const ap = EP.appendChild, ib = EP.insertBefore, rc = EP.replaceChild;
  EP.appendChild = function (c) { if (c && c.__frag) { for (const k of [...c.childNodes]) ap.call(this, k); return c; } return ap.call(this, c); };
  EP.insertBefore = function (c, r) { if (c && c.__frag) { for (const k of [...c.childNodes]) ib.call(this, k, r || null); return c; } return ib.call(this, c, r || null); };
  EP.replaceChild = function (c, o) { if (c && c.__frag) { for (const k of [...c.childNodes]) ib.call(this, k, o); this.removeChild(o); return o; } return rc.call(this, c, o); };

  /* where two nodes are, one from the other */
  EP.compareDocumentPosition = TP.compareDocumentPosition = function (o) {
    if (o === this) return 0;
    const up = n => { const a = []; for (; n; n = n.parentNode) a.unshift(n); return a; };
    const a = up(this), b = up(o);
    if (a[0] !== b[0]) return 1 | 32;
    let i = 0;
    while (i < a.length && i < b.length && a[i] === b[i]) i++;
    if (i === a.length) return 16 | 4;
    if (i === b.length) return 8 | 2;
    const p = a[i - 1], kids = [...p.childNodes];
    return kids.indexOf(a[i]) < kids.indexOf(b[i]) ? 4 : 2;
  };
  EP.isEqualNode = TP.isEqualNode = function (o) { return !!o && o.nodeType === this.nodeType && (this.nodeType === 3 ? o.textContent === this.textContent : o.outerHTML === this.outerHTML); };
  EP.isSameNode = TP.isSameNode = function (o) { return o === this; };
  EP.getRootNode = TP.getRootNode = function () { let n = this; while (n.parentNode) n = n.parentNode; return n === d.documentElement ? d : n; };
  EP.normalize = function () {};
  EP.lookupNamespaceURI = function () { return null; };
  Object.defineProperty(EP, 'namespaceURI', { get() { return /^(svg|path|g|circle|rect|line|polyline|polygon|ellipse|text|tspan|defs|use|symbol)$/i.test(this.tagName) ? 'http://www.w3.org/2000/svg' : 'http://www.w3.org/1999/xhtml'; } });
  Object.defineProperty(EP, 'content', { get() { if (String(this.tagName).toUpperCase() !== 'TEMPLATE') return undefined; if (!this.__content) { const f = d.createDocumentFragment(); for (const k of [...this.childNodes]) f.appendChild(k); Object.defineProperty(this, '__content', { value: f }); } return this.__content; } });
  if (!('setAttributeNS' in EP)) { EP.setAttributeNS = function (ns, n, v) { this.setAttribute(n, v); }; EP.getAttributeNS = function (ns, n) { return this.getAttribute(n); }; EP.removeAttributeNS = function (ns, n) { this.removeAttribute(n); }; EP.hasAttributeNS = function (ns, n) { return this.hasAttribute(n); }; }
  d.createElementNS = (ns, n) => d.createElement(String(n).replace(/^[a-z]+:/i, ''));
  d.createComment = () => d.createTextNode('');
  d.importNode = d.adoptNode = (n, deep) => n.cloneNode ? n.cloneNode(deep !== false) : n;
  d.createRange = () => ({ setStart() {}, setEnd() {}, setStartBefore() {}, setEndAfter() {}, selectNode() {}, selectNodeContents() {}, collapse() {}, detach() {},
    cloneContents: () => d.createDocumentFragment(), deleteContents() {}, getBoundingClientRect: () => ({ left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0 }), getClientRects: () => [],
    createContextualFragment: h => { const f = d.createDocumentFragment(); f.innerHTML = h; return f; } });
  d.getSelection = g.getSelection = () => ({ rangeCount: 0, addRange() {}, removeAllRanges() {}, getRangeAt: () => d.createRange(), toString: () => '', collapse() {}, empty() {} });
  d.elementFromPoint = () => d.body; d.elementsFromPoint = () => [];
  d.createTreeWalker = d.createNodeIterator = (root, show, filter) => {
    const all = []; const walk = n => { for (const k of n.childNodes || []) { all.push(k); walk(k); } }; walk(root);
    const ok = n => (!show || show === 0xFFFFFFFF || (show & 1 && n.nodeType === 1) || (show & 4 && n.nodeType === 3)) && (!filter || (typeof filter === 'function' ? filter(n) : filter.acceptNode(n)) === 1);
    let i = -1;
    return { root, currentNode: root, nextNode() { while (++i < all.length) if (ok(all[i])) return this.currentNode = all[i]; return null; }, previousNode() { while (--i >= 0) if (ok(all[i])) return this.currentNode = all[i]; return null; } };
  };
  g.NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_TEXT: 4, SHOW_COMMENT: 128 };

  /* another document: what jQuery, DOMParser users and templating libraries make */
  const newDoc = title => {
    const html = d.createElement('html'), head = d.createElement('head'), body = d.createElement('body');
    html.appendChild(head); html.appendChild(body);
    const doc = { __doc: true, nodeType: 9, nodeName: '#document', documentElement: html, head, body, title: title || '',
      createElement: n => d.createElement(n), createElementNS: (ns, n) => d.createElementNS(ns, n), createTextNode: t => d.createTextNode(t),
      createComment: t => d.createComment(t), createDocumentFragment: () => d.createDocumentFragment(),
      querySelector: q => html.querySelector(q), querySelectorAll: q => html.querySelectorAll(q),
      getElementsByTagName: n => html.getElementsByTagName(n), getElementsByClassName: n => html.getElementsByClassName(n),
      getElementById: i => html.querySelector('#' + g.CSS.escape(i)), addEventListener() {}, removeEventListener() {} };
    doc.implementation = d.implementation;
    return doc;
  };
  d.implementation = { hasFeature: () => true, createHTMLDocument: newDoc, createDocument: () => newDoc(''), createDocumentType: () => ({}) };
  g.DOMParser = class DOMParser {
    parseFromString(s, type) {
      const doc = newDoc('');
      s = String(s);
      const head = /<head[^>]*>([\s\S]*?)<\/head>/i.exec(s), body = /<body[^>]*>([\s\S]*)<\/body>/i.exec(s), t = /<title[^>]*>([\s\S]*?)<\/title>/i.exec(s);
      if (head) doc.head.innerHTML = head[1];
      doc.body.innerHTML = body ? body[1] : s.replace(/<!doctype[^>]*>/i, '').replace(/<\/?(html|head)[^>]*>/gi, '');
      if (t) doc.title = t[1];
      return doc;
    }
  };
  g.XMLSerializer = class XMLSerializer { serializeToString(n) { return n.outerHTML ?? n.textContent ?? ''; } };

  /* messages: MessageChannel (React's scheduler uses it), window.postMessage */
  const port = () => ({ onmessage: null, _l: [], _peer: null,
    postMessage(m) { const p = this._peer; setTimeout(() => { const e = { type: 'message', data: m, target: p, ports: [] }; if (p.onmessage) try { p.onmessage(e); } catch (x) { __err(x); } for (const f of p._l.slice()) try { f(e); } catch (x) { __err(x); } }, 0); },
    addEventListener(t, f) { if (t === 'message') this._l.push(f); }, removeEventListener(t, f) { this._l = this._l.filter(x => x !== f); }, start() {}, close() {} });
  g.MessageChannel = class MessageChannel { constructor() { this.port1 = port(); this.port2 = port(); this.port1._peer = this.port2; this.port2._peer = this.port1; } };
  g.MessagePort = function MessagePort() {};
  g.postMessage = (m, origin) => { setTimeout(() => { const e = new g.Event('message'); e.data = m; e.origin = g.location.origin; e.source = g; e.ports = []; g.dispatchEvent(e); }, 0); };
  g.setImmediate = (f, ...a) => setTimeout(f, 0, ...a); g.clearImmediate = clearTimeout;
  g.reportError = e => __err(e);
  g.isSecureContext = /^https:/.test(g.location.href);
  g.origin = g.location.origin;
  g.Notification = class Notification { static requestPermission() { return Promise.resolve('denied'); } }; g.Notification.permission = 'denied';
  g.speechSynthesis = undefined;
  g.matchMedia = g.matchMedia || (() => ({ matches: false, addListener() {}, removeListener() {} }));
  g.FileReader = class FileReader {
    constructor() { this.result = null; this.readyState = 0; }
    _go(b, how) { this.readyState = 1; b.arrayBuffer().then(ab => { this.result = how === 't' ? __utf8(ab) : how === 'u' ? 'data:' + (b.type || 'application/octet-stream') + ';base64,' + btoa(String.fromCharCode(...new Uint8Array(ab))) : ab; this.readyState = 2; const e = { type: 'load', target: this }; if (this.onload) this.onload(e); if (this.onloadend) this.onloadend(e); }); }
    readAsText(b) { this._go(b, 't'); } readAsDataURL(b) { this._go(b, 'u'); } readAsArrayBuffer(b) { this._go(b, 'a'); } abort() {}
    addEventListener(t, f) { this['on' + t] = f; }
  };

  /* NodeList and HTMLCollection are arrays here: give them item() and namedItem() */
  for (const [k, f] of [['item', function (i) { return this[i >>> 0] ?? null; }],
                        ['namedItem', function (n) { return this.find(e => e && e.getAttribute && (e.getAttribute('id') === n || e.getAttribute('name') === n)) ?? null; }]])
    if (!(k in Array.prototype)) Object.defineProperty(Array.prototype, k, { value: f, writable: true, configurable: true });
  /* Workers: not yet - one that reports an error, rather than a constructor that throws */
  g.Worker = g.SharedWorker = class Worker extends XHRTarget {
    constructor(u) { super(); this.onerror = null; this.onmessage = null; setTimeout(() => this.dispatchEvent({ type: 'error', message: 'Workers are not available in Apex Thundershock', preventDefault() {} }), 0); }
    postMessage() {} terminate() {}
  };

  /* links and sources: href and src come back as whole addresses, and a link's parts (a.hash, a.pathname...) */
  const urlTags = /^(A|AREA|LINK|BASE)$/i, srcTags = /^(IMG|SCRIPT|IFRAME|AUDIO|VIDEO|SOURCE|EMBED|INPUT|TRACK|FRAME)$/i;
  const absAttr = (el, a) => { const v = el.getAttribute(a); if (v == null) return ''; try { return new g.URL(v, g.location.href).href; } catch (e) { return v; } };
  Object.defineProperty(EP, 'href', { configurable: true, get() { return urlTags.test(this.tagName) ? absAttr(this, 'href') : (this.getAttribute('href') ?? ''); }, set(v) { this.setAttribute('href', String(v)); } });
  Object.defineProperty(EP, 'src', { configurable: true, get() { return srcTags.test(this.tagName) ? absAttr(this, 'src') : (this.getAttribute('src') ?? ''); }, set(v) { this.setAttribute('src', String(v)); } });
  for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin', 'username', 'password'])
    Object.defineProperty(EP, k, { configurable: true,
      get() { if (!urlTags.test(this.tagName)) return undefined; const h = this.getAttribute('href'); if (h == null) return ''; try { return new g.URL(h, g.location.href)[k]; } catch (e) { return ''; } },
      set(v) { if (!urlTags.test(this.tagName)) return; try { const u = new g.URL(this.getAttribute('href') || '', g.location.href); u[k] = v; this.setAttribute('href', u.href); } catch (e) {} } });

  /* cookies: the same jar as the page's requests */
  Object.defineProperty(d, 'cookie', { configurable: true, get() { return __cookie(); }, set(v) { __cookie(String(v)); } });
  g.navigator.cookieEnabled = true;

  /* TextDecoder: ApexOS does the UTF-8 */
  g.TextDecoder = class TextDecoder {
    constructor(label) { this.encoding = 'utf-8'; this.fatal = false; this.ignoreBOM = false; this._latin = label && /latin1|iso-8859-1|windows-1252|ascii/i.test(label); }
    decode(a) {
      if (a == null) return '';
      const b = a instanceof ArrayBuffer ? a : a.buffer.slice(a.byteOffset, a.byteOffset + a.byteLength);
      if (this._latin) { const u = new Uint8Array(b); let s = ''; for (let i = 0; i < u.length; i++) s += String.fromCharCode(u[i]); return s; }
      return __utf8(b);
    }
  };
  /* EventSource and WebSocket: not yet - but as objects that fail politely, not missing ones */
  const Closed = class extends XHRTarget {
    constructor(u) { super(); this.url = String(u); this.readyState = 3; setTimeout(() => { this.dispatchEvent({ type: 'error' }); this.dispatchEvent({ type: 'close', code: 1006, reason: '', wasClean: false }); }, 0); }
    send() {} close() {}
  };
  g.WebSocket = class WebSocket extends Closed {}; Object.assign(g.WebSocket, { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 });
  g.EventSource = class EventSource extends Closed {};
  g.navigator.sendBeacon = (u, d) => { try { const [b, t] = bodyOf(d); return !!__netStart('POST', new g.URL(String(u), g.location.href).href, '', b ?? '', t || ''); } catch (e) { return false; } };
})(globalThis);
