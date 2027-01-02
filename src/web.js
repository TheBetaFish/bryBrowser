// SPDX-License-Identifier: 0BSD
// What pages expect of a browser, as far as it's easier to say in JavaScript.
// $ has what world.c and jsdom.c do; what's returned are the functions that
// they call.
(function ($, window) {
'use strict';
const { defineProperty, defineProperties, getOwnPropertyNames, setPrototypeOf,
	getPrototypeOf, getOwnPropertyDescriptor, assign, create, freeze }
	= Object;
const { isArray, from: list } = Array;
const AP = Array.prototype;
const own = Function.prototype.call.bind(Object.prototype.hasOwnProperty);
const text = v => `${v}`;
// What JavaScript itself has, and what this page or worker is
const plainNames = new Set(getOwnPropertyNames(window));
const kin = $.kin(), working = kin.kind > 1;
const nothing = () => {};

const ON = Symbol('on'), LISTEN = Symbol('listen'), WATCH = Symbol('watch'),
	KEEP = Symbol('keep'), CUSTOM = Symbol('custom'), TRUSTED = Symbol('own'),
	FRAMES = Symbol('frames'), RANGES = Symbol('ranges'), STOP = Symbol('stop'),
	IDLE = Symbol('idle'), PLACE = Symbol('place'), STEP = Symbol('step'),
	ALONE = Symbol('alone'), DB = Symbol('database');

// ---- Defining things ----

function get(o, name, f, set) {
	defineProperty(o, name, { get: f, set, enumerable: true,
		configurable: true });
}
function hidden(o, name, value) {
	defineProperty(o, name, { value, writable: true, configurable: true });
}
// Classes are properties of the window; what's in them can be listed.
function give(...classes) {
	for (const c of classes) {
		hidden(window, c.name, c);
		const p = c.prototype;
		for (const k of getOwnPropertyNames(p)) {
			if (k === 'constructor')
				continue;
			const d = Object.getOwnPropertyDescriptor(p, k);
			if (d.configurable) {
				d.enumerable = true;
				defineProperty(p, k, d);
			}
		}
		if (!own(p, Symbol.toStringTag))
			defineProperty(p, Symbol.toStringTag, { value: c.name,
				configurable: true });
	}
}
function numbers(c, all) {
	for (const k in all) {
		const d = { value: all[k], enumerable: true };
		defineProperty(c, k, d);
		defineProperty(c.prototype, k, d);
	}
}
// Only the browser makes these.
function closed(key) {
	if (key !== TRUSTED)
		throw new TypeError('Illegal constructor');
}
// Something that's made when it's needed for the first time
const onceMade = make => {
	let v;
	return () => v ??= make();
};
const giveAll = (o, all) => {
	for (const k in all)
		hidden(o, k, all[k]);
};
function lazy(o, name, make) {
	get(o, name, function () {
		const v = make.call(this);
		defineProperty(o, name, { value: v, writable: true,
			enumerable: true, configurable: true });
		return v;
	}, function (v) {
		defineProperty(o, name, { value: v, writable: true,
			enumerable: true, configurable: true });
	});
}

// ---- Errors and the console ----

const codes = { IndexSizeError: 1, HierarchyRequestError: 3,
	WrongDocumentError: 4, InvalidCharacterError: 5,
	NoModificationAllowedError: 7, NotFoundError: 8, NotSupportedError: 9,
	InUseAttributeError: 10, InvalidStateError: 11, SyntaxError: 12,
	InvalidModificationError: 13, NamespaceError: 14,
	InvalidAccessError: 15, TypeMismatchError: 17, SecurityError: 18,
	NetworkError: 19, AbortError: 20, URLMismatchError: 21,
	QuotaExceededError: 22, TimeoutError: 23, InvalidNodeTypeError: 24,
	DataCloneError: 25 };
class DOMException {
	#message; #name;
	constructor(message = '', name = 'Error') {
		this.#message = text(message);
		this.#name = typeof name === 'object' && name !== null ?
			text(name.name ?? 'Error') : text(name);
		hidden(this, 'stack', `${this.#name}: ${this.#message}\n` +
			new Error().stack.split('\n').slice(2).join('\n'));
	}
	get message() { return this.#message; }
	get name() { return this.#name; }
	get code() { return codes[this.#name] ?? 0; }
}
setPrototypeOf(DOMException.prototype, Error.prototype);
give(DOMException);
numbers(DOMException, Object.fromEntries(Object.entries(codes).map(([k, v]) =>
	[k.replace(/Error$/, '').replace(/[A-Z]/g, '_$&').slice(1)
		.replace('U_R_L', 'URL').toUpperCase() + '_ERR', v])));
const fail = (name, why) => { throw new DOMException(why, name); };

function show(v, deep = 0, seen = []) {
	switch (typeof v) {
	case 'string':
		return deep ? JSON.stringify(v) : v;
	case 'function':
		return `[Function ${v.name || '(anonymous)'}]`;
	case 'bigint':
		return `${v}n`;
	case 'symbol':
		return v.toString();
	case 'object':
		break;
	default:
		return Object.is(v, -0) ? '-0' : String(v);
	}
	if (v === null)
		return 'null';
	if (seen.includes(v))
		return '[Circular]';
	try {
		if (v instanceof Error || v instanceof DOMException)
			return v.stack ?? String(v);
		if (v instanceof Node)
			return v.nodeType === 1 ? v.outerHTML.replace(
				/>[^]*/, '>') : v.nodeName;
		if (v instanceof Date || v instanceof RegExp)
			return String(v);
		if (deep > 3)
			return isArray(v) ? '[Array]' : '[Object]';
		seen = [...seen, v];
		const all = v instanceof Map ? [...v].map(([k, x]) =>
			`${show(k, deep + 1, seen)} => ${show(x, deep + 1,
				seen)}`) : v instanceof Set ? [...v].map(x =>
			show(x, deep + 1, seen)) : isArray(v) ? v.slice(0,
			100).map(x => show(x, deep + 1, seen)) :
			Object.keys(v).slice(0, 100).map(k =>
				`${k}: ${show(v[k], deep + 1, seen)}`);
		if (isArray(v))
			return `[${all.join(', ')}]`;
		const name = getPrototypeOf(v)?.constructor?.name;
		return (name && name !== 'Object' ? name + ' ' : '') +
			(all.length ? `{ ${all.join(', ')} }` : '{}');
	} catch {
		return '[object]';
	}
}
function shown(args) {
	if (typeof args[0] === 'string' && args[0].includes('%') &&
		args.length > 1) {
		let i = 1;
		const s = args[0].replace(/%[sdifoOc%]/g, m => {
			if (m === '%%')
				return '%';
			if (i >= args.length)
				return m;
			const v = args[i++];
			return m === '%c' ? '' : m === '%d' || m === '%i' ?
				String(parseInt(v)) : m === '%f' ?
				String(parseFloat(v)) : m === '%s' ?
				String(v) : show(v, 1);
		});
		args = [s, ...args.slice(i)];
	}
	return args.map(v => show(v)).join(' ');
}
const counts = new Map(), clocks = new Map();
let indent = '';
const say = (level, args) => $.log(level, indent + shown(args));
const console = setPrototypeOf({
	log(...a) { say(0, a); }, info(...a) { say(0, a); },
	debug(...a) { say(0, a); }, warn(...a) { say(1, a); },
	error(...a) { say(2, a); },
	assert(ok, ...a) { if (!ok) say(2, ['Assertion failed:', ...a]); },
	dir(v) { say(0, [v]); }, dirxml(v) { say(0, [v]); },
	table(v) { say(0, [v]); },
	trace(...a) { say(0, ['Trace:', ...a, new Error().stack]); },
	group(...a) { if (a.length) say(0, a); indent += '  '; },
	groupCollapsed(...a) { console.group(...a); },
	groupEnd() { indent = indent.slice(2); }, clear() {},
	count(k = 'default') {
		counts.set(k, (counts.get(k) ?? 0) + 1);
		say(0, [`${k}: ${counts.get(k)}`]);
	},
	countReset(k = 'default') { counts.delete(k); },
	time(k = 'default') { clocks.set(k, $.now()); },
	timeLog(k = 'default', ...a) {
		say(0, [`${k}: ${$.now() - clocks.get(k)} ms`, ...a]);
	},
	timeEnd(k = 'default') { console.timeLog(k); clocks.delete(k); },
	timeStamp() {}, profile() {}, profileEnd() {},
}, {});
hidden(window, 'console', console);

let telling = false;
function report(e) {
	const stack = String(e?.stack ?? '');
	const at = /(\S+?):(\d+):(\d+)\)?$/m.exec(stack);
	const message = 'Uncaught ' + (e instanceof Error || e instanceof
		DOMException ? `${e.name}: ${e.message}` : show(e));
	let said = false;
	if (!telling) {
		telling = true;
		try {
			said = !dispatch(window, new ErrorEvent('error', {
				message, filename: at?.[1] ?? '',
				lineno: +(at?.[2] ?? 0), colno: +(at?.[3] ?? 0),
				error: e, cancelable: true }), true);
		} finally {
			telling = false;
		}
	}
	if (said)
		return;
	if (working)
		$.failed(message);
	else
		$.log(2, 'Uncaught ' + show(e));
}

// ---- Events ----

let begun = $.now();
class Event {
	#type; #bubbles; #cancelable; #composed; #time = $.now() - begun;
	#prevented = false;
	constructor(type, how) {
		if (!arguments.length)
			throw new TypeError("Failed to construct 'Event': 1 " +
				'argument required, but only 0 present.');
		this.#type = text(type);
		this.#bubbles = !!how?.bubbles;
		this.#cancelable = !!how?.cancelable;
		this.#composed = !!how?.composed;
		hidden(this, '_', { target: null, now: null, phase: 0,
			stop: 0, path: [], passive: false, trusted: false });
	}
	get type() { return this.#type; }
	get target() { return this._.target; }
	get srcElement() { return this._.target; }
	get currentTarget() { return this._.now; }
	get eventPhase() { return this._.phase; }
	get bubbles() { return this.#bubbles; }
	get cancelable() { return this.#cancelable; }
	get composed() { return this.#composed; }
	get defaultPrevented() { return this.#prevented; }
	get timeStamp() { return this.#time; }
	get isTrusted() { return this._.trusted; }
	get returnValue() { return !this.#prevented; }
	set returnValue(v) { if (!v) this.preventDefault(); }
	get cancelBubble() { return this._.stop > 0; }
	set cancelBubble(v) { if (v) this.stopPropagation(); }
	composedPath() {
		// Nobody sees closed trees from outside.
		const from = new Set();
		for (let n = this._.now; n instanceof Node; n = n.host) {
			n = rootOf(n);
			from.add(n);
		}
		return this._.path.map(p => p.at).filter(at => {
			for (let n = at; n instanceof Node; n = n.host) {
				n = rootOf(n);
				if (n[CUSTOM]?.mode === 'closed' &&
					!from.has(n))
					return false;
			}
			return true;
		});
	}
	preventDefault() {
		if (this.#cancelable && !this._.passive)
			this.#prevented = true;
	}
	stopPropagation() { this._.stop ||= 1; }
	stopImmediatePropagation() { this._.stop = 2; }
	initEvent(type, bubbles, cancelable) {
		this.#type = text(type);
		this.#bubbles = !!bubbles;
		this.#cancelable = !!cancelable;
		this.#prevented = false;
		this._.stop = 0;
	}
}
numbers(Event, { NONE: 0, CAPTURING_PHASE: 1, AT_TARGET: 2,
	BUBBLING_PHASE: 3 });

// Events that only have some more to read
function kind(name, base, fields, more) {
	const c = { [name]: class extends base {
		constructor(type, how) {
			super(type, how);
			const all = {};
			for (const k in fields) {
				const v = how?.[k];
				all[k] = v === undefined ? fields[k] :
					typeof fields[k] === 'number' ? +v || 0 :
					typeof fields[k] === 'string' ?
						text(v) : typeof fields[k] ===
						'boolean' ? !!v : v;
			}
			hidden(this, '_' + name, all);
		}
	} }[name];
	for (const k in fields)
		get(c.prototype, k, function () { return this['_' + name][k]; });
	if (more)
		defineProperties(c.prototype,
			Object.getOwnPropertyDescriptors(more));
	give(c);
	return c;
}
give(Event);
const CustomEvent = kind('CustomEvent', Event, { detail: null }, {
	initCustomEvent(type, b, c, detail) {
		this.initEvent(type, b, c);
		this._CustomEvent.detail = detail;
	} });
const UIEvent = kind('UIEvent', Event, { view: null, detail: 0, which: 0 }, {
	initUIEvent(type, b, c) { this.initEvent(type, b, c); } });
const keys = { ctrlKey: false, shiftKey: false, altKey: false,
	metaKey: false };
const mods = {
	getModifierState(k) {
		return k === 'Control' ? this.ctrlKey : k === 'Shift' ?
			this.shiftKey : k === 'Alt' ? this.altKey : k ===
			'Meta' ? this.metaKey : false;
	} };
const MouseEvent = kind('MouseEvent', UIEvent, { screenX: 0, screenY: 0,
	clientX: 0, clientY: 0, ...keys, button: 0, buttons: 0,
	relatedTarget: null, movementX: 0, movementY: 0 }, {
	...mods,
	get x() { return this.clientX; }, get y() { return this.clientY; },
	get pageX() { return this.clientX + $.window(false)[2]; },
	get pageY() { return this.clientY + $.window(false)[3]; },
	get offsetX() {
		const e = this.target, box = e?.nodeType === 1 && $.box(e);
		return box ? this.clientX - box[0] - e.clientLeft : this.pageX;
	},
	get offsetY() {
		const e = this.target, box = e?.nodeType === 1 && $.box(e);
		return box ? this.clientY - box[1] - e.clientTop : this.pageY;
	},
	get layerX() { return this.offsetX; },
	get layerY() { return this.offsetY; },
	get which() { return this.button + 1; },
	initMouseEvent(type, b, c, view, detail, sx, sy, cx, cy) {
		this.initEvent(type, b, c);
		assign(this._MouseEvent, { screenX: sx, screenY: sy,
			clientX: cx, clientY: cy });
	},
});
for (const k of ['x', 'y', 'pageX', 'pageY', 'offsetX', 'offsetY', 'layerX',
	'layerY', 'which'])
	defineProperty(MouseEvent.prototype, k, { enumerable: true });
const PointerEvent = kind('PointerEvent', MouseEvent, { pointerId: 0, width: 1,
	height: 1, pressure: 0, tangentialPressure: 0, tiltX: 0, tiltY: 0,
	twist: 0, pointerType: '', isPrimary: false }, {
	getCoalescedEvents() {
		return this.isTrusted && this.type === 'pointermove' ? [this] :
			[];
	}, getPredictedEvents() { return []; }
});
const WheelEvent = kind('WheelEvent', MouseEvent, { deltaX: 0, deltaY: 0,
	deltaZ: 0, deltaMode: 0 }, {
	get wheelDelta() { return -this.deltaY; },
	get wheelDeltaY() { return -this.deltaY; },
	get wheelDeltaX() { return -this.deltaX; } });
numbers(WheelEvent, { DOM_DELTA_PIXEL: 0, DOM_DELTA_LINE: 1,
	DOM_DELTA_PAGE: 2 });
const KeyboardEvent = kind('KeyboardEvent', UIEvent, { key: '', code: '',
	location: 0, ...keys, repeat: false, isComposing: false, charCode: 0,
	keyCode: 0 }, { ...mods,
	get which() { return this.keyCode || this.charCode; } });
numbers(KeyboardEvent, { DOM_KEY_LOCATION_STANDARD: 0,
	DOM_KEY_LOCATION_LEFT: 1, DOM_KEY_LOCATION_RIGHT: 2,
	DOM_KEY_LOCATION_NUMPAD: 3 });
const FocusEvent = kind('FocusEvent', UIEvent, { relatedTarget: null });
const InputEvent = kind('InputEvent', UIEvent, { data: null,
	isComposing: false, inputType: '', dataTransfer: null }, {
	getTargetRanges() { return this[RANGES] ?? []; } });
kind('CompositionEvent', UIEvent, { data: '' });
const TouchEvent = kind('TouchEvent', UIEvent, { touches: [],
	targetTouches: [], changedTouches: [], ...keys });
delete window.TouchEvent;
const SecurityPolicyViolationEvent = kind('SecurityPolicyViolationEvent', Event,
	{ documentURI: '', referrer: '', blockedURI: '', violatedDirective: '',
	effectiveDirective: '', originalPolicy: '', sourceFile: '', sample: '',
	disposition: 'enforce', statusCode: 0, lineNumber: 0,
	columnNumber: 0 });
const ErrorEvent = kind('ErrorEvent', Event, { message: '', filename: '',
	lineno: 0, colno: 0, error: undefined });
const PromiseRejectionEvent = kind('PromiseRejectionEvent', Event, {
	promise: null, reason: undefined });
const PopStateEvent = kind('PopStateEvent', Event, { state: null,
	hasUAVisualTransition: false });
const HashChangeEvent = kind('HashChangeEvent', Event, { oldURL: '',
	newURL: '' });
const PageTransitionEvent = kind('PageTransitionEvent', Event, {
	persisted: false });
const MessageEvent = kind('MessageEvent', Event, { data: null, origin: '',
	lastEventId: '', source: null, ports: freeze([]) });
const ProgressEvent = kind('ProgressEvent', Event, { lengthComputable: false,
	loaded: 0, total: 0 });
const SubmitEvent = kind('SubmitEvent', Event, { submitter: null });
const CloseEvent = kind('CloseEvent', Event, { wasClean: false, code: 0,
	reason: '' });
const StorageEvent = kind('StorageEvent', Event, { key: null, oldValue: null, newValue: null,
	url: '', storageArea: null });
const AnimationEvent = kind('AnimationEvent', Event, { animationName: '',
	elapsedTime: 0, pseudoElement: '' });
const TransitionEvent = kind('TransitionEvent', Event, { propertyName: '',
	elapsedTime: 0, pseudoElement: '' });
const MediaQueryListEvent = kind('MediaQueryListEvent', Event, { media: '',
	matches: false });
const ToggleEvent = kind('ToggleEvent', Event, { oldState: '', newState: '',
	source: null });
const CommandEvent = kind('CommandEvent', Event, { command: '', source: null });
const ClipboardEvent = kind('ClipboardEvent', Event, { clipboardData: null });
kind('DragEvent', MouseEvent, { dataTransfer: null });
kind('BeforeUnloadEvent', Event, {});
const FormDataEvent = kind('FormDataEvent', Event, { formData: null });

// The window is a target, too: functions are often called without anything.
const at = o => o ?? window;
const scrolling = new Set(['wheel', 'mousewheel', 'touchstart', 'touchmove']);
class EventTarget {
	addEventListener(type, f, how) {
		if (f === null || f === undefined)
			return;
		const me = at(this), all = me[LISTEN] ?? (hidden(me, LISTEN,
			new Map()), me[LISTEN]);
		const capture = typeof how === 'object' ? !!how?.capture :
			!!how, signal = how?.signal;
		type = text(type);
		let some = all.get(type);
		if (signal?.aborted)
			return;
		if (!some)
			all.set(type, some = []);
		if (some.some(l => l.f === f && l.capture === capture))
			return;
		// A copy, so that those that are being called stay the same
		// Nobody should have to wait for these before the page moves.
		const root = scrolling.has(type) && (me === window || me ===
			document || me === document.body || me ===
			document.documentElement);
		const passive = !!(how?.passive ?? root);
		all.set(type, [...some, { f, capture, once: !!how?.once,
			passive, gone: false }]);
		if (!passive && type.endsWith('wheel'))
			$.wheels(root ? null : me);
		signal?.addEventListener('abort', () =>
			me.removeEventListener(type, f, capture), {
			once: true });
	}
	removeEventListener(type, f, how) {
		const all = at(this)[LISTEN], capture = typeof how ===
			'object' ? !!how?.capture : !!how;
		const some = all?.get(type = text(type));
		if (!some)
			return;
		all.set(type, some.filter(l => {
			if (l.f !== f || l.capture !== capture || l.handler)
				return true;
			l.gone = true;
			return false;
		}));
	}
	dispatchEvent(e) {
		if (!(e instanceof Event))
			throw new TypeError("parameter 1 is not of type " +
				"'Event'.");
		if (e._.phase)
			fail('InvalidStateError', 'The event is already ' +
				'being dispatched.');
		return dispatch(at(this), e);
	}
}
give(EventTarget);

// onclick and the like: el.onclick = f, or onclick="..."
const toWindow = ['blur', 'error', 'focus', 'load', 'resize', 'scroll',
	'hashchange', 'popstate', 'message', 'beforeunload', 'unload',
	'pagehide', 'pageshow', 'online', 'offline', 'storage'];
function setHandler(o, type, f) {
	const all = o[ON] ?? (hidden(o, ON, new Map()), o[ON]);
	if (typeof f !== 'function' && (typeof f !== 'object' || f === null))
		f = null;
	const was = all.get(type);
	if (was) {
		was.f = f;
		was.text = undefined;
		return;
	}
	const l = { f, capture: false, handler: true, gone: false };
	all.set(type, l);
	const some = o[LISTEN] ?? (hidden(o, LISTEN, new Map()), o[LISTEN]);
	some.set(type, [...some.get(type) ?? [], l]);
	if (f && type.endsWith('wheel') && o !== window && o !== document)
		$.wheels(o);
}
const make = $.make;
function handler(o, type) {
	const isWindow = o === window, el = isWindow ? toWindow.includes(type) ?
		document.body : null : o;
	const l = o[ON]?.get(type);
	if (l && l.text === undefined)
		return l.f;
	if (!el || el.nodeType !== 1 || (!isWindow && el === document.body &&
		toWindow.includes(type)))
		return null;
	const said = el.getAttribute('on' + type);
	if (said === null)
		return null;
	if (l?.text === said)
		return l.f;
	let f = null;
	if ($.mayRun(el, said)) try {
		f = make(...type === 'error' && isWindow ? ['event', 'source',
			'lineno', 'colno', 'error'] : ['event'],
			'with(document)with(this.form||{})with(this){' + said +
			'\n}');
		hidden(f, 'name', 'on' + type);
	} catch (e) {
		report(e);
	}
	setHandler(o, type, f);
	o[ON].get(type).text = said;
	return f;
}
function handlers(p, names) {
	for (const type of names)
		get(p, 'on' + type, function () {
			const o = at(this);
			return handler(o instanceof Element && o ===
				document.body && toWindow.includes(type) ?
				window : o, type);
		}, function (f) {
			const o = at(this);
			setHandler(o instanceof Element && o ===
				document.body && toWindow.includes(type) ?
				window : o, type, f);
		});
}
const usualEvents = ['abort', 'animationcancel', 'animationend',
	'animationiteration', 'animationstart', 'auxclick', 'beforeinput',
	'beforetoggle', 'blur', 'cancel', 'canplay', 'canplaythrough',
	'change', 'click', 'close', 'contextmenu', 'copy', 'cuechange', 'cut',
	'dblclick', 'drag', 'dragend', 'dragenter', 'dragleave', 'dragover',
	'dragstart', 'drop', 'durationchange', 'emptied', 'ended', 'error',
	'focus', 'formdata', 'gotpointercapture', 'input', 'invalid',
	'keydown', 'keypress', 'keyup', 'load', 'loadeddata', 'loadedmetadata',
	'loadstart', 'lostpointercapture', 'mousedown', 'mouseenter',
	'mouseleave', 'mousemove', 'mouseout', 'mouseover', 'mouseup',
	'paste', 'pause', 'play', 'playing', 'pointercancel', 'pointerdown',
	'pointerenter', 'pointerleave', 'pointermove', 'pointerout',
	'pointerover', 'pointerup', 'progress', 'ratechange', 'reset',
	'resize', 'scroll', 'scrollend', 'securitypolicyviolation', 'seeked',
	'seeking', 'select', 'selectionchange', 'selectstart', 'slotchange',
	'stalled', 'submit', 'suspend', 'timeupdate', 'toggle',
	'transitioncancel', 'transitionend', 'transitionrun',
	'transitionstart', 'volumechange', 'waiting', 'wheel'];

function call(o, e, l) {
	let f = l.f;
	if (l.handler) {
		f = handler(o, e.type);
		if (f === null)
			return;
	}
	if (l.once)
		at(o).removeEventListener(e.type, l.f, l.capture);
	const was = windowEvent;
	windowEvent = e;
	e._.passive = l.passive;
	try {
		if (l.handler) {
			if (typeof f !== 'function')
				f.handleEvent?.(e);
			else if (e.type === 'error' && o === window && e
				instanceof ErrorEvent) {
				if (f.call(o, e.message, e.filename, e.lineno,
					e.colno, e.error) === true)
					e.preventDefault();
			} else {
				const v = f.call(o, e);
				if (v === false)
					e.preventDefault();
			}
		} else if (typeof f === 'function')
			f.call(o, e);
		else
			f.handleEvent(e);
	} catch (x) {
		report(x);
	}
	windowEvent = was;
	e._.passive = false;
	if (e._.checked)
		$.jobs();
}
let windowEvent;
function dispatch(target, e, trusted, checked) {
	const s = e._, type = e.type, path = [];
	let o = target, to = target;
	s.trusted = !!trusted;
	s.checked = !!checked;
	while (o) {
		path.push({ at: o, target: to });
		if (!(o instanceof Node)) {
			o = o[DB]?.tx ?? o[DB]?.db;	// of IndexedDB
			continue;
		}
		let up = o.parentNode;
		if (up?.nodeType === 1 && shadowOf(up)) {
			// What's in a shadow's host goes through its slot.
			const slot = slotFor(o);
			if (slot)
				up = slot;
		}
		if (!up) {
			if (o instanceof ShadowRoot) {
				if (!e.composed && o === rootOf(target))
					break;
				// What was in its slots isn't of this tree.
				if (rootOf(to) === o)
					to = o.host;
				up = o.host;
			} else if (o === document && type !== 'load')
				up = window;
		}
		o = up;
	}
	s.path = path;
	for (const p of path) {
		// onclick="..." that nobody has asked for yet
		const el = p.at;
		if (el === window ? toWindow.includes(type) : el.nodeType === 1)
			if (!el[ON]?.has(type) && (el === window ?
				document.body : el)?.hasAttribute('on' + type))
				handler(el, type);
	}
	for (let i = path.length - 1; i >= 0 && !s.stop; i--)
		step(path[i], e, true);
	for (let i = 0; i < path.length && !s.stop; i++) {
		if (path[i].at !== path[i].target && !e.bubbles)
			continue;
		step(path[i], e, false);
	}
	s.phase = 0;
	s.now = null;
	s.target = path[path.length - 1].target;
	s.stop = 0;
	s.path = [];
	return !e.defaultPrevented;
}
function step(p, e, capture) {
	const some = p.at[LISTEN]?.get(e.type);
	if (!some)
		return;
	const s = e._;
	s.target = p.target;
	s.now = p.at;
	s.phase = p.at === p.target ? 2 : capture ? 1 : 3;
	for (const l of some) {
		if (l.capture !== capture || l.gone)
			continue;
		call(p.at, e, l);
		if (s.stop > 1)
			break;
	}
}

class AbortSignal extends EventTarget {
	#aborted = false; #reason;
	constructor(key) { closed(key); super(); }
	get aborted() { return this.#aborted; }
	get reason() { return this.#reason; }
	throwIfAborted() { if (this.#aborted) throw this.#reason; }
	static stop(s, reason) {
		if (s.#aborted)
			return;
		s.#aborted = true;
		s.#reason = reason === undefined ? new DOMException(
			'signal is aborted without reason', 'AbortError') :
			reason;
		dispatch(s, new Event('abort'), true);
	}
	static abort(reason) {
		const s = new AbortSignal(TRUSTED);
		stopSignal(s, reason);
		return s;
	}
	static timeout(ms) {
		const s = new AbortSignal(TRUSTED);
		window.setTimeout(() => stopSignal(s, new DOMException(
			'signal timed out', 'TimeoutError')), ms);
		return s;
	}
	static any(all) {
		const s = new AbortSignal(TRUSTED);
		for (const x of all) {
			if (x.aborted) {
				stopSignal(s, x.reason);
				break;
			}
			x.addEventListener('abort', () => stopSignal(s,
				x.reason));
		}
		return s;
	}
}
const stopSignal = AbortSignal.stop;
delete AbortSignal.stop;
handlers(AbortSignal.prototype, ['abort']);
class AbortController {
	#signal = new AbortSignal(TRUSTED);
	get signal() { return this.#signal; }
	abort(reason) { stopSignal(this.#signal, reason); }
}
give(AbortSignal, AbortController);

// ---- Timers ----

let lastTimer = 0, nested = 0;
const timers = new Map();	// by number
let queue = [];			// in the order that they're due
let frames = new Map(), idle = [];
function wake() {
	if (frames.size)
		$.wake(Math.max(0, nextFrame - $.now()));
	else if (queue.length)
		$.wake(Math.max(0, queue[0].when - $.now()));
	else if (idle.length)
		$.wake(1);
	else
		$.wake(-1);
}
function enqueue(t) {
	let a = 0, b = queue.length;
	while (a < b) {
		const m = a + b >> 1;
		if (queue[m].when <= t.when)
			a = m + 1;
		else
			b = m;
	}
	queue.splice(a, 0, t);
	if (a === 0)
		wake();
}
function timer(f, ms, args, every) {
	if (typeof f !== 'function') {
		const code = text(f);
		f = () => (0, eval)(code);
	}
	ms = Math.min(Math.max(+ms || 0, 0), 2 ** 31 - 1);
	const deep = nested + 1;
	if (deep > 5 || every)
		ms = Math.max(ms, 4);
	const t = { id: ++lastTimer, f, ms, args, every, deep, when: $.now() +
		ms };
	timers.set(t.id, t);
	enqueue(t);
	return t.id;
}
function clear(id) {
	const t = timers.get(+id);
	if (!t)
		return;
	timers.delete(t.id);
	const i = queue.indexOf(t);
	if (i >= 0)
		queue.splice(i, 1);
}
let nextFrame = 0, lastFrame = 0;
function tick() {
	const now = $.now();
	for (let i = 0; i < 1000 && queue.length && queue[0].when <= now + 0.5;
		i++) {
		const t = queue.shift();
		nested = t.deep;
		if (!t.every)
			timers.delete(t.id);
		try {
			t.f.apply(window, t.args);
		} catch (e) {
			report(e);
		}
		$.jobs();
		if (t.every && timers.has(t.id)) {
			t.when = Math.max(t.when + t.ms, now + 1);
			enqueue(t);
		}
		if ($.now() - now > 60)
			break;
	}
	nested = 0;
	if (now + 0.5 >= nextFrame)
		frame(now);
	if (!queue.length || queue[0].when > now + 5) {
		const some = idle;
		idle = [];
		for (const [id, f] of some) {
			const till = $.now() + 10;
			try {
				f({ didTimeout: false, timeRemaining: () =>
					Math.max(0, till - $.now()) });
			} catch (e) {
				report(e);
			}
			$.jobs();
		}
	}
	wake();
}
function frame(now) {
	if (!frames.size && !moving.size)
		return;
	const some = frames;
	frames = new Map();
	lastFrame = now;
	nextFrame = now + 16;
	for (const [id, f] of some) {
		if (some.get(id) !== f)
			continue;
		running = some;
		try {
			f.call(window, now - begun);
		} catch (e) {
			report(e);
		}
		$.jobs();
	}
	running = null;
	for (const m of moving)
		m(now);
}
let running = null;
const moving = new Set();

assign(window, {
	setTimeout(f, ms, ...args) { return timer(f, ms, args, false); },
	setInterval(f, ms, ...args) { return timer(f, ms, args, true); },
	clearTimeout(id) { clear(id); },
	clearInterval(id) { clear(id); },
	requestAnimationFrame(f) {
		if (typeof f !== 'function')
			throw new TypeError('The callback provided is not a ' +
				'function.');
		const id = ++lastTimer;
		frames.set(id, f);
		if (frames.size === 1) {
			nextFrame = Math.max(nextFrame, $.now());
			wake();
		}
		return id;
	},
	cancelAnimationFrame(id) {
		frames.delete(+id);
		running?.delete(+id);
	},
	requestIdleCallback(f) {
		const id = ++lastTimer;
		idle.push([id, f]);
		wake();
		return id;
	},
	cancelIdleCallback(id) { idle = idle.filter(i => i[0] !== id); },
	queueMicrotask(f) {
		if (typeof f !== 'function')
			throw new TypeError('The callback provided is not a ' +
				'function.');
		soon(f);
	},
	reportError(e) { report(e); },
});
const done = Promise.resolve(), then = Promise.prototype.then;
function soon(f) {
	then.call(done, () => {
		try {
			f();
		} catch (e) {
			report(e);
		}
	});
}

// ---- Nodes ----

class Node extends EventTarget {
	constructor(key) { closed(key); super(); }
	get ownerDocument() {
		if (this.nodeType === 9)
			return null;
		return this[KEEP]?.document ?? (this.isConnected ? document :
			(r => r.nodeType === 9 ? r : document)(rootOf(this)));
	}
	get baseURI() { return $.url(true); }
	getRootNode(how) {
		let r = rootOf(this);
		while (how?.composed && r instanceof ShadowRoot)
			r = rootOf(r.host);
		return r;
	}
	isSameNode(n) { return this === n; }
	isEqualNode(n) {
		if (!n || n.nodeType !== this.nodeType)
			return false;
		return this === n || $.write(this) === $.write(n);
	}
	lookupNamespaceURI(prefix) {
		return prefix ? null : this.namespaceURI ??
			'http://www.w3.org/1999/xhtml';
	}
	lookupPrefix() { return null; }
	isDefaultNamespace(ns) { return ns === this.lookupNamespaceURI(null); }
}
const rootOf = n => {
	for (let p; (p = n.parentNode);)
		n = p;
	return n;
};
class CharacterData extends Node {
	get length() { return this.data.length; }
	appendData(s) { this.data += s; }
	substringData(at, n) { return this.data.substr(at, n); }
	insertData(at, s) { this.replaceData(at, 0, s); }
	deleteData(at, n) { this.replaceData(at, n, ''); }
	replaceData(at, n, s) {
		const d = this.data;
		if (at > d.length || at < 0)
			fail('IndexSizeError', 'The offset is larger than ' +
				"the node's length.");
		this.data = d.slice(0, at) + s + d.slice(at + n);
	}
}
class Text extends CharacterData {
	constructor(data = '') {
		super(TRUSTED);
		const t = document.createTextNode(data);
		return new.target === Text ? t : setPrototypeOf(t,
			new.target.prototype);
	}
	splitText(at) {
		const d = this.data, t = document.createTextNode(d.slice(at));
		if (at > d.length)
			fail('IndexSizeError', 'The offset is too large.');
		this.data = d.slice(0, at);
		this.parentNode?.insertBefore(t, this.nextSibling);
		return t;
	}
	get wholeText() {
		let n = this, s = '';
		while (n.previousSibling?.nodeType === 3)
			n = n.previousSibling;
		for (; n?.nodeType === 3; n = n.nextSibling)
			s += n.data;
		return s;
	}
	get assignedSlot() { return slotFor(this); }
}
class CDATASection extends Text {}
class ProcessingInstruction extends CharacterData {
	get target() { return this.nodeName; }
}
class Comment extends CharacterData {
	constructor(data = '') {
		super(TRUSTED);
		return document.createComment(data);
	}
}
numbers(Node, { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3,
	CDATA_SECTION_NODE: 4, ENTITY_REFERENCE_NODE: 5, ENTITY_NODE: 6,
	PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9,
	DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11, NOTATION_NODE: 12,
	DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2,
	DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8,
	DOCUMENT_POSITION_CONTAINED_BY: 16,
	DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32 });

// Nodes and text as one node
function gather(all) {
	if (all.length === 1)
		return all[0] instanceof Node ? all[0] :
			document.createTextNode(all[0]);
	const f = document.createDocumentFragment();
	for (const n of all)
		f.appendChild(n instanceof Node ? n :
			document.createTextNode(n));
	return f;
}
const parents = {
	append(...all) { if (all.length) this.appendChild(gather(all)); },
	prepend(...all) {
		if (all.length)
			this.insertBefore(gather(all), this.firstChild);
	},
	replaceChildren(...all) {
		const n = gather(all);
		this.textContent = '';
		this.nodeType === 9 && list(this.childNodes).forEach(c =>
			c.remove());
		this.appendChild(n);
	},
	get childElementCount() { return this.children.length; },
};
const kids = {
	before(...all) {
		const p = this.parentNode;
		if (!p)
			return;
		let prev = this.previousSibling;
		while (all.includes(prev))
			prev = prev.previousSibling;
		const n = gather(all);
		p.insertBefore(n, prev ? prev.nextSibling : p.firstChild);
	},
	after(...all) {
		const p = this.parentNode;
		if (!p)
			return;
		let next = this.nextSibling;
		while (all.includes(next))
			next = next.nextSibling;
		p.insertBefore(gather(all), next);
	},
	replaceWith(...all) {
		const p = this.parentNode;
		if (!p)
			return;
		let next = this.nextSibling;
		while (all.includes(next))
			next = next.nextSibling;
		const n = gather(all);
		if (this.parentNode === p)
			p.replaceChild(n, this);
		else
			p.insertBefore(n, next);
	},
};
const mix = (c, ...all) => {
	for (const o of all)
		defineProperties(c.prototype,
			Object.getOwnPropertyDescriptors(o));
};

class Attr {
	#el; #name; #value;
	constructor(key, el, name, value) {
		closed(key);
		this.#el = el;
		this.#name = name;
		this.#value = value;
	}
	static own(a, el) { a.#el = el; }
	get name() { return this.#name; }
	get nodeName() { return this.#name; }
	get localName() { return this.#name.replace(/^.*:/, ''); }
	get prefix() {
		return this.#name.includes(':') ? this.#name.split(':')[0] :
			null;
	}
	get namespaceURI() { return null; }
	get nodeType() { return 2; }
	get specified() { return true; }
	get ownerElement() { return this.#el; }
	get value() {
		return this.#el?.getAttribute(this.#name) ?? this.#value;
	}
	set value(v) {
		this.#value = text(v);
		this.#el?.setAttribute(this.#name, v);
	}
	get nodeValue() { return this.value; }
	set nodeValue(v) { this.value = v; }
	get textContent() { return this.value; }
	set textContent(v) { this.value = v; }
}
const setOwner = Attr.own;
delete Attr.own;
class NamedNodeMap {
	#el;
	constructor(key, el) {
		closed(key);
		this.#el = el;
		el.getAttributeNames().forEach((k, i) => {
			const a = new Attr(TRUSTED, el, k, el.getAttribute(k));
			this[i] = a;
			if (!(k in this))
				hidden(this, k, a);
		});
	}
	get length() { return this.#el.getAttributeNames().length; }
	item(i) { return this[i] ?? null; }
	getNamedItem(k) { return this.#el.getAttributeNode(k); }
	setNamedItem(a) { return this.#el.setAttributeNode(a); }
	removeNamedItem(k) {
		const a = this.#el.getAttributeNode(k);
		if (!a)
			fail('NotFoundError', 'There is no such attribute.');
		this.#el.removeAttribute(k);
		return a;
	}
	[Symbol.iterator]() { return AP.values.call(this); }
}

class DOMTokenList {
	#el; #name;
	constructor(key, el, name) {
		closed(key);
		this.#el = el;
		this.#name = name;
	}
	#all() {
		const v = this.#el.getAttribute(this.#name);
		return v ? [...new Set(v.split(/[ \t\n\r\f]+/))].filter(s =>
			s) : [];
	}
	#put(all) {
		if (all.length || this.#el.hasAttribute(this.#name))
			this.#el.setAttribute(this.#name, all.join(' '));
	}
	static #check(all) {
		return all.map(s => {
			s = text(s);
			if (s === '')
				fail('SyntaxError', 'The token provided must ' +
					'not be empty.');
			if (/[ \t\n\r\f]/.test(s))
				fail('InvalidCharacterError', `The token ` +
					`provided ('${s}') contains HTML ` +
					'space characters, which are not ' +
					'valid in tokens.');
			return s;
		});
	}
	get length() { return this.#all().length; }
	get value() { return this.#el.getAttribute(this.#name) ?? ''; }
	set value(v) { this.#el.setAttribute(this.#name, v); }
	item(i) { return this.#all()[i] ?? null; }
	contains(s) { return this.#all().includes(text(s)); }
	add(...more) {
		const all = this.#all();
		for (const s of DOMTokenList.#check(more))
			if (!all.includes(s))
				all.push(s);
		this.#put(all);
	}
	remove(...less) {
		less = DOMTokenList.#check(less);
		const all = this.#all(), left = all.filter(s =>
			!less.includes(s));
		if (left.length !== all.length)
			this.#put(left);
	}
	toggle(s, force) {
		const [t] = DOMTokenList.#check([s]), there = this.contains(t);
		if (there && force !== true)
			this.remove(t);
		else if (!there && force !== false)
			this.add(t);
		else
			return there;
		return !there;
	}
	replace(a, b) {
		[a, b] = DOMTokenList.#check([a, b]);
		const all = this.#all(), i = all.indexOf(a);
		if (i < 0)
			return false;
		all[i] = b;
		this.#put([...new Set(all)]);
		return true;
	}
	supports() { return true; }
	forEach(f, self) {
		this.#all().forEach((s, i) => f.call(self, s, i, this));
	}
	keys() { return this.#all().keys(); }
	values() { return this.#all().values(); }
	entries() { return this.#all().entries(); }
	[Symbol.iterator]() { return this.values(); }
	toString() { return this.value; }
}
for (let i = 0; i < 32; i++)
	defineProperty(DOMTokenList.prototype, i, { get() {
		return this.item(i) ?? undefined; }, configurable: true });

// Things that belong to an element and stay the same: el.style === el.style
function kept(el, name, make) {
	const all = el[KEEP] ?? (hidden(el, KEEP, {}), el[KEEP]);
	return all[name] ??= make();
}
const tokens = (el, name) => kept(el, name + 's', () =>
	new DOMTokenList(TRUSTED, el, name));

class DOMRectReadOnly {
	constructor(x = 0, y = 0, width = 0, height = 0) {
		assign(this, { x, y, width, height });
	}
	get left() { return Math.min(this.x, this.x + this.width); }
	get top() { return Math.min(this.y, this.y + this.height); }
	get right() { return Math.max(this.x, this.x + this.width); }
	get bottom() { return Math.max(this.y, this.y + this.height); }
	toJSON() {
		const { x, y, width, height, top, right, bottom, left } = this;
		return { x, y, width, height, top, right, bottom, left };
	}
	static fromRect(r) {
		return new this(r?.x, r?.y, r?.width, r?.height);
	}
}
class DOMRect extends DOMRectReadOnly {}
class DOMPointReadOnly {
	constructor(x = 0, y = 0, z = 0, w = 1) { assign(this, { x, y, z, w }); }
	static fromPoint(p = {}) { return new this(p.x, p.y, p.z, p.w); }
	matrixTransform(m) {
		return DOMMatrix.fromMatrix(m).transformPoint(this);
	}
	toJSON() { return { x: this.x, y: this.y, z: this.z, w: this.w }; }
}
class DOMPoint extends DOMPointReadOnly {}
class DOMQuad {
	constructor(...p) {
		p = [0, 1, 2, 3].map(i => DOMPoint.fromPoint(p[i]));
		assign(this, { p1: p[0], p2: p[1], p3: p[2], p4: p[3] });
	}
	static fromRect({ x = 0, y = 0, width: w = 0, height: h = 0 } = {}) {
		return new DOMQuad({ x, y }, { x: x + w, y }, { x: x + w, y: y +
			h }, { x, y: y + h });
	}
	static fromQuad(q) { return new DOMQuad(q.p1, q.p2, q.p3, q.p4); }
	getBounds() {
		const all = [this.p1, this.p2, this.p3, this.p4], xs = all.map(
			p => p.x), ys = all.map(p => p.y), x = Math.min(...xs),
			y = Math.min(...ys);
		return new DOMRect(x, y, Math.max(...xs) - x, Math.max(...ys) -
			y);
	}
	toJSON() { return { ...this }; }
}

class Element extends Node {
	get prefix() {
		const at = this.tagName.indexOf(':');
		return at > 0 ? this.tagName.slice(0, at) : null;
	}
	get attributes() { return new NamedNodeMap(TRUSTED, this); }
	get classList() { return tokens(this, 'class'); }
	set classList(v) { this.className = v; }
	get part() { return tokens(this, 'part'); }
	set part(v) { this.setAttribute('part', v); }
	get slot() { return this.getAttribute('slot') ?? ''; }
	set slot(v) { this.setAttribute('slot', v); }
	hasAttributes() { return this.getAttributeNames().length > 0; }
	toggleAttribute(k, force) {
		const there = this.hasAttribute(k);
		if (there && force !== true)
			this.removeAttribute(k);
		else if (!there && force !== false)
			this.setAttribute(k, '');
		else
			return there;
		return !there;
	}
	getAttributeNS(ns, k) {
		return this.getAttribute(k) ?? (ns ? this.getAttribute(
			'xlink:' + k) : null);
	}
	setAttributeNS(ns, k, v) { this.setAttribute(k, v); }
	removeAttributeNS(ns, k) { this.removeAttribute(k); }
	hasAttributeNS(ns, k) { return this.hasAttribute(k); }
	getAttributeNode(k) {
		const v = this.getAttribute(k);
		return v === null ? null : new Attr(TRUSTED, this, text(k)
			.toLowerCase(), v);
	}
	setAttributeNode(a) {
		const was = this.getAttributeNode(a.name);
		this.setAttribute(a.name, a.value);
		setOwner(a, this);
		return was;
	}
	removeAttributeNode(a) {
		this.removeAttribute(a.name);
		return a;
	}
	getElementsByTagNameNS(ns, k) { return bySpace(this, ns, k); }
	insertAdjacentElement(where, el) {
		where = text(where).toLowerCase();
		if (where === 'beforebegin')
			this.parentNode?.insertBefore(el, this);
		else if (where === 'afterbegin')
			this.insertBefore(el, this.firstChild);
		else if (where === 'beforeend')
			this.appendChild(el);
		else if (where === 'afterend')
			this.parentNode?.insertBefore(el, this.nextSibling);
		else
			fail('SyntaxError', `The value provided ('${where}') ` +
				"is not one of 'beforeBegin', 'afterBegin', " +
				"'beforeEnd', or 'afterEnd'.");
		return el;
	}
	insertAdjacentHTML(where, html) {
		const w = text(where).toLowerCase(), outside = w ===
			'beforebegin' || w === 'afterend';
		if (outside && !this.parentNode)
			fail('NoModificationAllowedError', 'The element has ' +
				'no parent.');
		this.insertAdjacentElement(where, $.part(outside ?
			this.parentElement : this, html, false));
	}
	insertAdjacentText(where, s) {
		this.insertAdjacentElement(where, document.createTextNode(s));
	}
	setHTMLUnsafe(html) { this.innerHTML = html; }
	getHTML() { return this.innerHTML; }
	getBoundingClientRect() { return new DOMRect(...$.box(this) ?? []); }
	getClientRects() {
		const b = $.box(this), r = b ? [new DOMRect(...b)] : [];
		r.item = i => r[i] ?? null;
		return r;
	}
	checkVisibility(how) {
		if (!$.box(this))
			return false;
		const s = $.style(this, true);
		return !((how?.checkOpacity || how?.opacityProperty) &&
			+s.opacity === 0) && !((how?.checkVisibilityCSS ||
			how?.visibilityProperty) && s.visibility !== 'visible');
	}
	get clientLeft() { return $.size(this, 0); }
	get clientTop() { return $.size(this, 1); }
	get clientWidth() { return $.size(this, 2); }
	get clientHeight() { return $.size(this, 3); }
	get scrollWidth() { return $.size(this, 4); }
	get scrollHeight() { return $.size(this, 5); }
	get scrollLeft() { return $.size(this, 6); }
	set scrollLeft(v) { $.scroll(this, v, $.size(this, 7)); }
	get scrollTop() { return $.size(this, 7); }
	set scrollTop(v) { $.scroll(this, $.size(this, 6), v); }
	scrollTo(x, y) {
		if (typeof x === 'object')
			$.scroll(this, x?.left ?? this.scrollLeft, x?.top ??
				this.scrollTop, text(x?.behavior ?? 'auto'));
		else
			$.scroll(this, x, y);
	}
	scrollBy(x, y) {
		let how = 'auto';

		if (typeof x === 'object')
			[x, y, how] = [x?.left ?? 0, x?.top ?? 0, text(
				x?.behavior ?? 'auto')];
		$.scroll(this, this.scrollLeft + +x, this.scrollTop + +y, how);
	}
	scrollIntoView(how) {
		const o = typeof how === 'object' && how !== null ? how : {};
		const block = how === false ? 'end' : o.block ?? 'start';

		if (this.isConnected)
			$.show(this, text(block), text(o.inline ?? 'nearest'),
				text(o.behavior ?? 'auto'));
	}
	scrollIntoViewIfNeeded() {
		if (this.isConnected)
			$.show(this, 'if', 'nearest', 'auto');
	}
	attachShadow(how) {
		if (how === null || typeof how !== 'object' || (how.mode !==
			'open' && how.mode !== 'closed'))
			throw new TypeError("Failed to read the 'mode' " +
				'property.');
		const old = shadowOf(this);
		if (old?.[CUSTOM].declared && old.mode === how.mode) {
			// It came with the page, and now it's the script's.
			old[CUSTOM].declared = false;
			old.replaceChildren();
			return old;
		}
		if (old)
			fail('NotSupportedError', 'There is a shadow root ' +
				'already.');
		const r = $.shadow(this, true);
		hidden(r, CUSTOM, { mode: how.mode, focus:
			!!how.delegatesFocus, slots: how.slotAssignment ??
			'named' });
		return r;
	}
	get shadowRoot() {
		const r = shadowOf(this);
		return r?.mode === 'open' ? r : null;
	}
	get assignedSlot() { return slotFor(this); }
	setPointerCapture() {}
	releasePointerCapture() {}
	hasPointerCapture() { return false; }
	requestFullscreen() { return fullSet(this); }
	webkitRequestFullscreen() { return fullSet(this); }
	requestPointerLock() {}
	animate(frames, how) {
		const a = new Animation(new KeyframeEffect(this, frames, how));
		a.id = how?.id ?? '';
		a.play();
		return a;
	}
	getAnimations() {
		return [...playing.values()].filter(a => a.effect.target ===
			this);
	}
}
for (const k of ['role', ...['Atomic', 'AutoComplete', 'Busy', 'Checked',
	'ColCount', 'ColIndex', 'ColSpan', 'Current', 'Description',
	'Disabled', 'Expanded', 'HasPopup', 'Hidden', 'KeyShortcuts', 'Label',
	'Level', 'Live', 'Modal', 'MultiLine', 'MultiSelectable',
	'Orientation', 'Placeholder', 'PosInSet', 'Pressed', 'ReadOnly',
	'Required', 'RoleDescription', 'RowCount', 'RowIndex', 'RowSpan',
	'Selected', 'SetSize', 'Sort', 'ValueMax', 'ValueMin', 'ValueNow',
	'ValueText'].map(s => 'aria' + s)]) {
	const name = k === 'role' ? k : 'aria-' + k.slice(4).toLowerCase();
	get(Element.prototype, k, function () {
		return this.getAttribute(name);
	}, function (v) {
		if (v === null || v === undefined)
			this.removeAttribute(name);
		else
			this.setAttribute(name, v);
	});
}
mix(Element, parents, kids);
mix(CharacterData, kids);

// Animations by scripts: they're made into the inside of @keyframes.
const playing = new Map();
const dashed = k => k === 'cssFloat' ? 'float' : k === 'cssOffset' ? 'offset' :
	k.startsWith('--') ? k : k.replace(/[A-Z]/g, '-$&').toLowerCase();
class KeyframeEffect {
	constructor(el, frames, how) {
		this.target = el;
		this.pseudoElement = null;
		this.composite = 'replace';
		this.setKeyframes(frames);
		hidden(this, KEEP, { delay: 0, endDelay: 0, fill: 'auto',
			iterationStart: 0, iterations: 1, duration: 'auto',
			direction: 'normal', easing: 'linear', ...typeof how ===
			'number' ? { duration: how } : how });
	}
	setKeyframes(frames) {
		let all = [];
		if (frames && typeof frames[Symbol.iterator] === 'function')
			all = list(frames, f => ({ ...f }));
		else if (frames)
			for (const k of Object.keys(frames)) {
				if (['offset', 'easing', 'composite'].includes(
					k))
					continue;
				const v = [frames[k]].flat();
				v.forEach((x, i) => {
					const at = v.length > 1 ? i / (v.length
						- 1) : 1;
					let f = all.find(f => f.offset === at);
					if (!f)
						all.push(f = { offset: at });
					f[k] = x;
				});
			}
		if (frames?.easing && !all.some(f => f.easing))
			all.forEach(f => { f.easing = [frames.easing].flat()[
				0]; });
		const n = all.length;
		all.forEach((f, i) => {
			f.offset ??= n === 1 ? 1 : i === 0 ? 0 : i === n - 1 ?
				1 : null;
		});
		for (let i = 1; i < n; i++)
			if (all[i].offset === null) {
				let k = i;
				while (all[k].offset === null)
					k++;
				all[i].offset = all[i - 1].offset + (+all[k]
					.offset - all[i - 1].offset) / (k - i +
					1);
			}
		all.sort((a, b) => a.offset - b.offset);
		hidden(this, FRAMES, all);
	}
	getKeyframes() {
		return this[FRAMES].map(f => ({ easing: 'linear', composite:
			'auto', computedOffset: f.offset, ...f }));
	}
	getTiming() { return { ...this[KEEP] }; }
	getComputedTiming() {
		const w = this[KEEP], d = +w.duration || 0;
		return { ...w, duration: d, fill: w.fill === 'auto' ? 'none' :
			w.fill, activeDuration: d * w.iterations, endTime:
			w.delay + d * w.iterations + w.endDelay };
	}
	updateTiming(w) { assign(this[KEEP], w); }
	get _text() {
		return this[FRAMES].map(f => `${f.offset * 100}% {` +
			Object.keys(f).filter(k => k !== 'offset' && k !== 'composite' && f[
			k] !== null && f[k] !== undefined).map(k => k ===
			'easing' ? `animation-timing-function: ${f[k]}` :
			`${dashed(k)}: ${f[k]}`).join('; ') + '}').join('\n');
	}
}
class Animation extends EventTarget {
	#id = 0;
	#state = 'idle';
	#rate = 1;
	#done;
	#at = null;
	#began = 0;
	constructor(effect = null) {
		super();
		this.effect = effect;
		this.id = '';
		this.timeline = document.timeline;
		this.#wait();
	}
	#wait() {
		const p = this.finished = new Promise((ok, no) => {
			this.#done = [ok, no];
		});
		p.catch(nothing);
		this.ready = Promise.resolve(this);
	}
	get playState() { return this.#state; }
	get pending() { return false; }
	get replaceState() { return 'active'; }
	get playbackRate() { return this.#rate; }
	set playbackRate(v) {
		this.#rate = +v;
		if (this.#id && v > 0)
			$.moving(this.#id, 'r', +v);
	}
	updatePlaybackRate(v) { this.playbackRate = v; }
	get startTime() { return this.#state === 'running' ? this.#began :
		null; }
	get currentTime() {
		if (this.#state === 'idle')
			return this.#at;
		const t = this.#id ? $.moving(this.#id, 'g') : -1;
		return this.#state === 'finished' || t < 0 ? this.#at ??
			this.effect?.getComputedTiming().endTime ?? 0 : t;
	}
	set currentTime(v) {
		this.#at = v;
		if (this.#state === 'idle')
			return;
		$.moving(this.#id, 't', +v);
		if (this.#state === 'finished' && v < this.effect
			.getComputedTiming().endTime)
			this.#state = 'running';
	}
	play() {
		if (this.#state === 'running')
			return;
		if (this.#state === 'finished')
			this.#wait();
		const paused = this.#state === 'paused';
		this.#state = 'running';
		if (paused) {
			$.moving(this.#id, 'p');
			return;
		}
		if (this.#id)
			$.moving(this.#id, 'c');
		this.#at = null;
		this.#began = performance.now();
		const e = this.effect, w = e?.getComputedTiming();
		if (!e?.target)
			return;
		const back = this.#rate < 0;
		let way = w.direction;
		if (back)
			way = { normal: 'reverse', reverse: 'normal', alternate:
				'alternate-reverse' }[way] ?? 'alternate';
		let frames = e._text;
		if (w.easing !== 'linear')
			// One curve for all of it is close to one for each.
			frames = frames.replace(/% \{(?!animation-timing)/g,
				`% {animation-timing-function: ${w.easing}; `);
		this.#id = $.animate(e.target, frames, `${w.duration} ${w.delay
			} ${w.iterations === Infinity ? 'infinite' :
			w.iterations} ${way} ${w.fill}`);
		if (Math.abs(this.#rate) !== 1)
			$.moving(this.#id, 'r', Math.abs(this.#rate));
		playing.set(this.#id, this);
	}
	pause() {
		if (this.#state === 'idle')
			this.play();
		if (this.#state === 'finished')
			return;
		this.#state = 'paused';
		$.moving(this.#id, 's');
	}
	reverse() {
		this.#rate = -this.#rate;
		const was = this.#state;
		if (was === 'running' || was === 'paused') {
			const all = this.effect.getComputedTiming().endTime,
				at = this.currentTime;
			this.#state = 'idle';
			this.play();
			$.moving(this.#id, 't', Math.max(all - at, 0));
		} else
			this.play();
	}
	finish() {
		if (this.#state === 'finished' || this.#state === 'idle')
			return;
		$.moving(this.#id, 'e');
		this._end();
	}
	_end() {
		if (this.#state === 'finished' || this.#state === 'idle')
			return;
		this.#state = 'finished';
		const fill = this.effect.getComputedTiming().fill;
		if (fill !== 'forwards' && fill !== 'both')
			playing.delete(this.#id);
		this.#done[0](this);
		soon(() => dispatch(this, new Event('finish'), true));
	}
	cancel() {
		if (this.#state === 'idle')
			return;
		const was = this.#state;
		this.#state = 'idle';
		$.moving(this.#id, 'c');
		playing.delete(this.#id);
		this.#id = 0;
		if (was !== 'finished')
			this.#done[1](new DOMException('It was canceled.',
				'AbortError'));
		this.#wait();
		soon(() => dispatch(this, new Event('cancel'), true));
	}
	commitStyles() {
		const el = this.effect.target, now = window.getComputedStyle(el);
		for (const f of this.effect[FRAMES])
			for (const k in f)
				if (!['offset', 'easing', 'composite']
					.includes(k))
					el.style.setProperty(dashed(k), now
						.getPropertyValue(dashed(k)));
	}
	persist() {}
}
handlers(Animation.prototype, ['finish', 'cancel']);

// ---- Shadow trees and elements of the page's own ----

const shadowOf = el => $.shadow(el, false);
// What's in a shadow tree is its host for those outside.
function seenFrom(root, el) {
	for (let r; el && (r = rootOf(el)) !== root && r instanceof ShadowRoot;)
		el = r.host;
	return el;
}
function slotFor(n) {
	const p = n.parentElement, r = p && shadowOf(p);
	if (!r)
		return null;
	const name = n.nodeType === 1 ? n.getAttribute('slot') ?? '' : '';
	for (const s of r.querySelectorAll('slot'))
		if ((s.getAttribute('name') ?? '') === name)
			return s;
	return null;
}
class DocumentFragment extends Node {
	constructor() {
		super(TRUSTED);
		return document.createDocumentFragment();
	}
}
mix(DocumentFragment, parents);
class ShadowRoot extends DocumentFragment {
	get host() { return $.host(this); }
	get mode() { return this[CUSTOM]?.mode ?? 'open'; }
	get delegatesFocus() { return !!this[CUSTOM]?.focus; }
	get slotAssignment() { return this[CUSTOM]?.slots ?? 'named'; }
	get activeElement() {
		const f = $.focus();
		return f && this.contains(f) ? f : null;
	}
	get styleSheets() {
		return sheetList(this.querySelectorAll('style'));
	}
	get adoptedStyleSheets() { return kept(this, 'adopted', () => []); }
	set adoptedStyleSheets(all) { adopt(this, all); }
	elementFromPoint(x, y) { return seenFrom(this, $.at(x, y)); }
	getSelection() { return window.getSelection(); }
	setHTMLUnsafe(html) { this.innerHTML = html; }
}
handlers(ShadowRoot.prototype, ['slotchange']);

const registry = new Map(), classes = new Map(), wanted = new Map();
let building = null;
const reactions = ['connectedCallback', 'disconnectedCallback',
	'attributeChangedCallback', 'adoptedCallback'];
function react(el, name, ...args) {
	const f = el[CUSTOM]?.def?.[name];
	if (typeof f !== 'function')
		return;
	try {
		f.apply(el, args);
	} catch (e) {
		report(e);
	}
}
function upgrade(el, def) {
	if (el[CUSTOM])
		return;
	hidden(el, CUSTOM, { def: {} });
	$.custom(el);
	const was = building;
	building = el;
	try {
		setPrototypeOf(el, def.ctor.prototype);
		new def.ctor();
	} catch (e) {
		report(e);
	} finally {
		building = was;
	}
	el[CUSTOM].def = def;
	for (const k of def.observed) {
		const v = el.getAttribute(k);
		if (v !== null)
			react(el, 'attributeChangedCallback', k, null, v, null);
	}
}
class CustomElementRegistry {
	constructor(key) { closed(key); }
	define(name, ctor) {
		name = text(name);
		if (typeof ctor !== 'function')
			throw new TypeError("parameter 2 is not of type " +
				"'Function'.");
		if (!/^[a-z][^\sA-Z]*-[^\sA-Z]*$/.test(name))
			fail('SyntaxError', `"${name}" is not a valid custom ` +
				'element name');
		if (registry.has(name))
			fail('NotSupportedError', `the name "${name}" has ` +
				'already been used with this registry');
		if (classes.has(ctor))
			fail('NotSupportedError', 'this constructor has ' +
				'already been used with this registry');
		const def = { name, ctor, observed: [] };
		for (const k of reactions)
			def[k] = ctor.prototype[k];
		if (def.attributeChangedCallback)
			def.observed = list(ctor.observedAttributes ?? [], text);
		registry.set(name, def);
		classes.set(ctor, def);
		$.custom();
		for (const el of inShadows(document, name)) {
			upgrade(el, def);
			if (el.isConnected)
				react(el, 'connectedCallback');
		}
		wanted.get(name)?.done(ctor);
		wanted.delete(name);
	}
	get(name) { return registry.get(text(name))?.ctor; }
	getName(ctor) { return classes.get(ctor)?.name ?? null; }
	whenDefined(name) {
		name = text(name);
		if (registry.has(name))
			return Promise.resolve(registry.get(name).ctor);
		let w = wanted.get(name);
		if (!w) {
			w = {};
			w.promise = new Promise(r => { w.done = r; });
			wanted.set(name, w);
		}
		return w.promise;
	}
	upgrade(root) {
		for (const el of [root, ...root.querySelectorAll('*')])
			if (registry.has(el.localName))
				upgrade(el, registry.get(el.localName));
	}
}
const shadows = new Set();
function inShadows(root, name) {
	const all = list(root.querySelectorAll(name));
	for (const r of shadows)
		if (r.isConnected)
			all.push(...r.querySelectorAll(name));
	return all;
}
const attach = Element.prototype.attachShadow;
Element.prototype.attachShadow = { attachShadow(how) {
	const r = attach.call(this, how);
	shadows.add(r);
	return r;
} }.attachShadow;

// ---- HTML ----

class HTMLElement extends Element {
	constructor() {
		const def = classes.get(new.target);
		if (!def)
			throw new TypeError('Illegal constructor');
		super(TRUSTED);
		if (building) {
			const el = building;
			building = null;
			return el;
		}
		const el = $.element(def.name);
		setPrototypeOf(el, new.target.prototype);
		hidden(el, CUSTOM, { def });
		$.custom(el);
		return el;
	}
	get style() { return kept(this, 'style', () => $.style(this, false)); }
	set style(v) { this.style.cssText = v; }
	get dataset() { return kept(this, 'dataset', () => dataset(this)); }
	get innerText() {
		if (!this.isConnected || !$.box(this))
			return this.textContent;
		const s = [];
		innerText(this, s);
		return s.join('').replace(/^\n+|\n+$/g, '');
	}
	set innerText(v) {
		const f = document.createDocumentFragment();
		text(v ?? '').split(/\r\n?|\n/).forEach((s, i) => {
			if (i)
				f.appendChild(document.createElement('br'));
			if (s)
				f.appendChild(document.createTextNode(s));
		});
		this.textContent = '';
		this.appendChild(f);
	}
	get outerText() { return this.innerText; }
	set outerText(v) { this.replaceWith(text(v)); }
	get tabIndex() {
		const v = parseInt(this.getAttribute('tabindex'));
		return isNaN(v) ? this.matches('a[href],area[href],button,' +
			'input,select,textarea,iframe,summary') ? 0 : -1 : v;
	}
	set tabIndex(v) { this.setAttribute('tabindex', +v | 0); }
	get contentEditable() {
		return this.getAttribute('contenteditable') ?? 'inherit';
	}
	set contentEditable(v) { this.setAttribute('contenteditable', v); }
	get isContentEditable() {
		return !!hostOf(this);
	}
	get draggable() { return this.getAttribute('draggable') === 'true'; }
	set draggable(v) { this.setAttribute('draggable', !!v); }
	get spellcheck() {
		return this.getAttribute('spellcheck') !== 'false';
	}
	set spellcheck(v) { this.setAttribute('spellcheck', !!v); }
	get translate() { return this.getAttribute('translate') !== 'no'; }
	set translate(v) { this.setAttribute('translate', v ? 'yes' : 'no'); }
	get hidden() { return this.hasAttribute('hidden'); }
	set hidden(v) { this.toggleAttribute('hidden', !!v); }
	get offsetParent() {
		if (!$.box(this) || this === document.body)
			return null;
		for (let p = this.parentElement; p; p = p.parentElement)
			if (p === document.body || $.style(p, true).position !==
				'static' || /^(td|th|table)$/.test(p.localName))
				return p;
		return null;
	}
	get offsetWidth() { return Math.round($.box(this)?.[6] ?? 0); }
	get offsetHeight() { return Math.round($.box(this)?.[7] ?? 0); }
	get offsetLeft() { return offset(this, 0); }
	get offsetTop() { return offset(this, 1); }
	click() {
		if (this.disabled)
			return;
		press(this, new PointerEvent('click', { bubbles: true,
			cancelable: true, composed: true, view: window }));
	}
	focus() {
		if (this.isConnected && focusable(this))
			$.focus(this);
	}
	blur() { if ($.focus() === this) $.focus(null); }
	attachInternals() {
		return { shadowRoot: shadowOf(this), setFormValue: nothing,
			setValidity: nothing, states: new Set(),
			form: this.closest('form'), checkValidity: () => true,
			reportValidity: () => true, labels: [] };
	}
	get popover() { return popKind(this); }
	set popover(v) {
		if (v === null || v === undefined)
			this.removeAttribute('popover');
		else
			this.setAttribute('popover', text(v));
	}
	showPopover(how) {
		popCan(this);
		if (!popIs(this))
			popShow(this, how?.source ?? null);
	}
	hidePopover() {
		popCan(this);
		popHide(this, true);
	}
	togglePopover(how) {
		const on = typeof how === 'object' ? how?.force : how;
		popCan(this);
		if (popIs(this) ? on !== true : on === false)
			popHide(this, true);
		else if (!popIs(this))
			popShow(this, how?.source ?? null);
		return popIs(this);
	}
}
handlers(HTMLElement.prototype, usualEvents);
const focusable = el => el.matches('a[href],area[href],button,input,select,' +
	'textarea,iframe,summary,[tabindex],[contenteditable],' +
	'video[controls],audio[controls]') &&
	!el.matches(':disabled') && !!$.box(el);
function offset(el, i) {
	const b = $.box(el);
	if (!b)
		return 0;
	const p = el.offsetParent, q = p && $.box(p);
	if (!q || (p === document.body && $.style(p, true).position ===
		'static'))
		return Math.round(b[4 + i] + $.window(false)[2 + i]);
	return Math.round(b[4 + i] - q[4 + i] - $.size(p, i) + $.size(p, 6 +
		i));
}
function innerText(n, out) {
	for (const k of n.childNodes) {
		if (k.nodeType === 3) {
			const w = $.style(n, true).whiteSpace;
			let s = k.data;
			if (!w.startsWith('pre') && w !== 'break-spaces') {
				s = s.replace(/[ \t\n\r]+/g, ' ');
				const last = out[out.length - 1];
				if (!last || /\s$/.test(last))
					s = s.replace(/^ /, '');
			}
			if (s)
				out.push(s);
		} else if (k.nodeType === 1) {
			if (k.localName === 'br') {
				out.push('\n');
				continue;
			}
			const s = $.style(k, true);
			if (s.display === 'none' || s.visibility === 'hidden')
				continue;
			const block = /^(block|flex|grid|list-item|table|table-row)$/
				.test(s.display), last = () => out[out.length -
				1] ?? '\n';
			const gap = k.localName === 'p' ? '\n\n' : '\n';
			if (block && !last().endsWith('\n'))
				out.push(gap);
			innerText(k, out);
			if (s.display === 'table-cell' && k.nextElementSibling)
				out.push('\t');
			if (block && !last().endsWith('\n'))
				out.push(gap);
		}
	}
}
function dataset(el) {
	const to = k => 'data-' + k.replace(/[A-Z]/g, c => '-' +
		c.toLowerCase());
	const names = () => el.getAttributeNames().filter(k =>
		k.startsWith('data-')).map(k => k.slice(5).replace(/-([a-z])/g,
		(m, c) => c.toUpperCase()));
	return new Proxy(create(DOMStringMap.prototype), {
		get(o, k) {
			if (typeof k === 'symbol')
				return o[k];
			return el.getAttribute(to(k)) ?? o[k];
		},
		set(o, k, v) {
			if (/-[a-z]/.test(k))
				fail('SyntaxError', `'${k}' is not a valid ` +
					'property name.');
			el.setAttribute(to(k), v);
			return true;
		},
		has(o, k) {
			return typeof k === 'string' && el.hasAttribute(to(
				k)) || k in o;
		},
		deleteProperty(o, k) {
			el.removeAttribute(to(k));
			return true;
		},
		ownKeys: names,
		getOwnPropertyDescriptor(o, k) {
			const v = typeof k === 'string' ? el.getAttribute(to(
				k)) : null;
			return v === null ? undefined : { value: v,
				writable: true, enumerable: true,
				configurable: true };
		},
	});
}
class DOMStringMap {}

// ---- What fills the window ----

// The desktop has no full screen for windows, so this is all of the page's place.
let full = null, fullBack = null;
function fullTell(el) {
	if (el[PLAYS])
		barShow(el[PLAYS]);
	later(() => {
		for (const k of ['fullscreenchange', 'webkitfullscreenchange'])
			dispatch(el.isConnected ? el : document, new Event(k, {
				bubbles: true, composed: true }), true);
	});
}
function fullMarks(el, on) {
	el.toggleAttribute('full-screen', on);
	for (let n = el.parentNode ?? el.host; n; n = n.parentNode ?? n.host)
		n.toggleAttribute?.('full-around', on);
}
function fullSet(el) {
	if (kin.kind !== 0 || !el.isConnected || performance.now() - lastDone >
		5000) {
		later(() => dispatch(el, new Event('fullscreenerror', { bubbles:
			true, composed: true }), true));
		return Promise.reject(new TypeError('Only when the user has ' +
			'just done something, and not in a frame.'));
	}
	if (full !== el) {
		full ? fullClear() : fullBack = [scrollX, scrollY];
		fullMarks(full = el, true);
		fullTell(el);
	}
	return Promise.resolve();
}
function fullClear() {
	const el = full;
	full = null;
	fullMarks(el, false);
	for (const n of document.querySelectorAll('[full-around]'))
		n.removeAttribute('full-around');
	return el;
}
function fullEnd() {
	if (!full)
		return Promise.reject(new TypeError('Nothing fills the window.'));
	fullTell(fullClear());
	scrollTo(...fullBack);
	return Promise.resolve();
}

// Properties that say what an attribute does
const boolean = (c, all) => {
	for (const k of all.split(' ')) {
		const name = k.toLowerCase();
		get(c.prototype, k, function () {
			return this.hasAttribute(name);
		}, function (v) { this.toggleAttribute(name, !!v); });
	}
};
const different = { htmlFor: 'for', httpEquiv: 'http-equiv',
	acceptCharset: 'accept-charset', className: 'class', defaultValue:
	'value' };
const string = (c, all) => {
	for (const k of all.split(' ')) {
		const name = different[k] ?? k.toLowerCase();
		get(c.prototype, k, function () {
			return this.getAttribute(name) ?? '';
		}, function (v) { this.setAttribute(name, v); });
	}
};
const address = (c, all) => {
	for (const k of all.split(' ')) {
		const name = k.toLowerCase();
		get(c.prototype, k, function () {
			const v = this.getAttribute(name);
			return v === null ? '' : absolute(v) ?? v;
		}, function (v) { this.setAttribute(name, v); });
	}
};
const absolute = v => /^(blob|data|javascript|mailto):/i.test(v = v.trim()) ?
	v : $.join($.url(true), v);
const number = (c, all, other = 0) => {
	for (const k of all.split(' ')) {
		const name = k.toLowerCase();
		get(c.prototype, k, function () {
			const v = parseInt(this.getAttribute(name));
			return isNaN(v) ? other : v;
		}, function (v) { this.setAttribute(name, Math.trunc(+v) || 0); });
	}
};
// One of these words, or the first
const word = (c, k, words, none = words[0]) => {
	const name = k.toLowerCase();
	get(c.prototype, k, function () {
		const v = this.getAttribute(name)?.toLowerCase();
		return v === undefined ? none : words.includes(v) ? v :
			words[0];
	}, function (v) { this.setAttribute(name, v); });
};
string(HTMLElement, 'title lang dir accessKey inputMode ' +
	'enterKeyHint autocapitalize');
boolean(HTMLElement, 'inert autofocus');
get(HTMLElement.prototype, 'nonce', function () { return $.nonce(this); },
	function (v) { $.nonce(this, text(v)); });

const html = {};
function element(name, tags, base = HTMLElement, more) {
	const c = { [name]: class extends base {} }[name];
	if (more)
		mix(c, more);
	html[name] = c;
	for (const t of tags ? tags.split(' ') : [])
		$.proto(t, c.prototype);
	return c;
}
element('HTMLUnknownElement');
element('HTMLHtmlElement', 'html');
element('HTMLHeadElement', 'head');
const Body = element('HTMLBodyElement', 'body');
handlers(Body.prototype, ['hashchange', 'popstate', 'message', 'beforeunload',
	'unload', 'pagehide', 'pageshow', 'online', 'offline', 'storage']);
element('HTMLDivElement', 'div');
element('HTMLSpanElement', 'span');
element('HTMLParagraphElement', 'p');
element('HTMLHeadingElement', 'h1 h2 h3 h4 h5 h6');
element('HTMLBRElement', 'br');
element('HTMLHRElement', 'hr');
element('HTMLPreElement', 'pre listing xmp');
element('HTMLUListElement', 'ul');
element('HTMLDListElement', 'dl');
element('HTMLMenuElement', 'menu');
const Ol = element('HTMLOListElement', 'ol');
number(Ol, 'start', 1); boolean(Ol, 'reversed'); string(Ol, 'type');
number(element('HTMLLIElement', 'li'), 'value');
address(element('HTMLQuoteElement', 'q blockquote'), 'cite');
string(element('HTMLModElement', 'ins del'), 'dateTime');
string(element('HTMLTimeElement', 'time'), 'dateTime');
string(element('HTMLDataElement', 'data'), 'value');
element('HTMLDataListElement', 'datalist', HTMLElement, {
	get options() { return $.list(this, 'options'); } });
element('HTMLPictureElement', 'picture');
string(element('HTMLMapElement', 'map'), 'name');
string(element('HTMLParamElement', 'param'), 'name value');
const Meta = element('HTMLMetaElement', 'meta');
string(Meta, 'name content httpEquiv media');
const Base = element('HTMLBaseElement', 'base');
address(Base, 'href'); string(Base, 'target');
element('HTMLTitleElement', 'title', HTMLElement, {
	get text() { return this.textContent; },
	set text(v) { this.textContent = v; } });

const links = {
	toString() { return this.href; },
	get relList() { return tokens(this, 'rel'); },
	set relList(v) { this.setAttribute('rel', v); },
};
for (const k of ['protocol', 'username', 'password', 'host', 'hostname',
	'port', 'pathname', 'search', 'hash', 'origin'])
	get(links, k, function () {
		const u = split(this.href);
		return u ? u[k] : k === 'protocol' ? ':' : '';
	}, k === 'origin' ? undefined : function (v) {
		try {
			const u = new URL(this.href);
			u[k] = v;
			this.href = u.href;
		} catch { /* It had none. */ }
	});
const A = element('HTMLAnchorElement', 'a', HTMLElement, links),
	Area = element('HTMLAreaElement', 'area', HTMLElement, links);
get(A.prototype, 'text', function () { return this.textContent; },
	function (v) { this.textContent = v; });
for (const c of [A, Area]) {
	address(c, 'href');
	string(c, 'target rel download ping referrerPolicy');
}
string(A, 'hreflang type name');
string(Area, 'alt coords shape');

const Img = element('HTMLImageElement', 'img', HTMLElement, {
	get naturalWidth() { return $.picture(this)[0]; },
	get naturalHeight() { return $.picture(this)[1]; },
	get complete() { return $.picture(this)[2]; },
	get currentSrc() { return $.picture(this)[3] ?? this.src; },
	get width() {
		const b = $.box(this);
		return b ? Math.round(b[6]) : parseInt(this.getAttribute(
			'width')) || $.picture(this)[0];
	},
	set width(v) { this.setAttribute('width', Math.trunc(+v) || 0); },
	get height() {
		const b = $.box(this);
		return b ? Math.round(b[7]) : parseInt(this.getAttribute(
			'height')) || $.picture(this)[1];
	},
	set height(v) { this.setAttribute('height', Math.trunc(+v) || 0); },
	decode() {
		return new Promise((ok, no) => {
			const err = () => no(new DOMException('The source ' +
				'image cannot be decoded.', 'EncodingError'));
			if (this.complete)
				return this.naturalWidth ? ok() : err();
			this.addEventListener('load', () => ok(), { once:
				true });
			this.addEventListener('error', err, { once: true });
		});
	},
});
address(Img, 'src');
string(Img, 'alt srcset sizes useMap referrerPolicy name fetchPriority');
boolean(Img, 'isMap');
word(Img, 'loading', ['eager', 'lazy']);
word(Img, 'decoding', ['auto', 'sync', 'async']);
nullable(Img, 'crossOrigin');
function nullable(c, k) {
	const name = k.toLowerCase();
	get(c.prototype, k, function () { return this.getAttribute(name); },
		function (v) {
			if (v === null || v === undefined)
				this.removeAttribute(name);
			else
				this.setAttribute(name, v);
		});
}
function Image(w, h) {
	const i = document.createElement('img');
	if (w !== undefined)
		i.setAttribute('width', w);
	if (h !== undefined)
		i.setAttribute('height', h);
	return i;
}
Image.prototype = Img.prototype;
hidden(window, 'Image', Image);

const Script = element('HTMLScriptElement', 'script', HTMLElement, {
	get text() { return this.textContent; },
	set text(v) { this.textContent = v; },
	get async() {
		return this.hasAttribute('async') || (!!this[KEEP]?.made &&
			!this[KEEP].ordered);
	},
	set async(v) {
		kept(this, 'made', () => true);
		this[KEEP].ordered = !v;
		$.inOrder(this, !v);
		this.toggleAttribute('async', !!v);
	},
});
Script.supports = t => ['classic', 'module', 'importmap'].includes(t);
address(Script, 'src');
string(Script, 'type charset integrity referrerPolicy event fetchPriority');
boolean(Script, 'defer noModule');
nullable(Script, 'crossOrigin');

const Link = element('HTMLLinkElement', 'link', HTMLElement, {
	get relList() { return tokens(this, 'rel'); },
	set relList(v) { this.setAttribute('rel', v); },
	get sheet() { return /\bstylesheet\b/i.test(this.rel) ? sheetOf(this) :
		null; },
});
address(Link, 'href');
string(Link, 'rel media type hreflang as integrity referrerPolicy sizes ' +
	'imageSrcset imageSizes fetchPriority');
boolean(Link, 'disabled');
nullable(Link, 'crossOrigin');
const Style = element('HTMLStyleElement', 'style', HTMLElement, {
	get sheet() { return this.isConnected ? sheetOf(this) : null; } });
string(Style, 'media type');
boolean(Style, 'disabled');

const Template = element('HTMLTemplateElement', 'template', HTMLElement, {
	get content() { return $.inside(this); } });
element('HTMLSlotElement', 'slot', HTMLElement, {
	assignedNodes(how) {
		const r = rootOf(this);
		if (!(r instanceof ShadowRoot))
			return [];
		const all = list(r.host.childNodes).filter(n => (n.nodeType ===
			1 || n.nodeType === 3) && slotFor(n) === this);
		return !all.length && how?.flatten ? list(this.childNodes) :
			all;
	},
	assignedElements(how) {
		return this.assignedNodes(how).filter(n => n.nodeType === 1);
	},
	assign() {},
	get name() { return this.getAttribute('name') ?? ''; },
	set name(v) { this.setAttribute('name', v); },
});
const Details = element('HTMLDetailsElement', 'details', HTMLElement, {
	get open() { return this.hasAttribute('open'); },
	set open(v) {
		v = !!v;
		if (v === this.open)
			return;
		/* Of those with the same name, only one is open. */
		const all = v && this.name ? [...this.getRootNode()
			.querySelectorAll('details[open]')].filter(d => d !==
			this && d.name === this.name) : [];
		this.toggleAttribute('open', v);
		for (const d of [...all, this])
			later(() => dispatch(d, new ToggleEvent('toggle', {
				oldState: d.open ? 'closed' : 'open',
				newState: d.open ? 'open' : 'closed' }), true));
	},
});
string(Details, 'name');
const Dialog = element('HTMLDialogElement', 'dialog', HTMLElement, {
	get returnValue() { return this[KEEP]?.value ?? ''; },
	set returnValue(v) { kept(this, 'value', () => ''); this[KEEP].value =
		text(v); },
	show() {
		if (!this.open && tellToggle(this, true)) {
			this.open = true;
			focusIn(this, true);
		}
	},
	showModal() {
		if (this.open && modals.some(m => m.el === this))
			return;
		if (this.open || !this.isConnected || popIs(this))
			fail('InvalidStateError', this.isConnected ?
				'The dialog is open already.' :
				"The dialog isn't in the page.");
		if (!tellToggle(this, true))
			return;
		popHideTo(null);
		this.open = true;
		modals.push({ el: this, back: document.activeElement });
		$.over(this, 2);
		focusIn(this, true);
	},
	close(v) {
		if (!this.open)
			return;
		tellToggle(this, false);
		this.open = false;
		$.over(this, 0);
		const i = modals.findIndex(m => m.el === this);
		if (i >= 0)
			modals.splice(i, 1)[0].back?.focus?.();
		if (v !== undefined)
			this.returnValue = v;
		later(() => dispatch(this, new Event('close'), true));
	},
	requestClose(v) {
		if (dispatch(this, new Event('cancel', { cancelable: true })))
			this.close(v);
	},
});
boolean(Dialog, 'open');
string(Dialog, 'closedBy');
const later = f => window.setTimeout(f, 0);

// ---- What's shown over the page ----

const modals = [];		// dialogs, the last one is the highest
// The open popovers; those of the kind 'auto' close when the user does
// something elsewhere.
const popped = [];
const popIs = el => popped.some(p => p.el === el && el.isConnected);
function popKind(el) {
	const v = el.getAttribute('popover')?.toLowerCase();
	return v === undefined ? null : v === '' || v === 'auto' ? 'auto' :
		v === 'hint' ? v : 'manual';
}
function popCan(el) {
	if (!popKind(el))
		fail('NotSupportedError', 'The element has no popover ' +
			'attribute.');
	if (!el.isConnected || (el.localName === 'dialog' && el.open && !popIs(
		el)))
		fail('InvalidStateError', "The element can't be shown over " +
			'the page now.');
}
// False if a script doesn't want it
function tellToggle(el, on) {
	const how = { oldState: on ? 'closed' : 'open', newState: on ? 'open' :
		'closed' };
	if (!dispatch(el, new ToggleEvent('beforetoggle', { ...how, cancelable:
		on }), true) && on)
		return false;
	// Some of them in a row are told as one.
	const s = kept(el, 'toggled', () => ({ from: null }));
	if (s.from === null)
		later(() => {
			const oldState = s.from;
			s.from = null;
			dispatch(el, new ToggleEvent('toggle', { oldState,
				newState: s.to }), true);
		});
	s.from ??= how.oldState;
	s.to = how.newState;
	return true;
}
function focusIn(el, first) {
	(el.hasAttribute('autofocus') ? el : el.querySelector('[autofocus]') ??
		(first ? el.querySelector('button,input,select,textarea,' +
		'a[href],[tabindex]') : null))?.focus();
}
const aboveOf = n => slotFor(n) ?? n.parentNode ?? n.host ?? null;
// The button's popover, and what it does with it
function popOf(b) {
	const id = b.getAttribute?.('popovertarget');
	return kept(b, 'pops', () => ({})).el ?? (id ? rootOf(b)
		.getElementById?.(id) ?? null : null);
}
// The highest open one of the kind 'auto' that this is in, or is for
function popAround(n) {
	for (; n; n = aboveOf(n)) {
		const i = popped.findLastIndex(p => p.kind !== 'manual' && (p.el
			=== n || p.from === n || (/^(button|input)$/.test(
			n.localName) && popOf(n) === p.el)));
		if (i >= 0)
			return popped[i];
	}
	return null;
}
// Close those that are over this one; all if it's null
function popHideTo(p) {
	for (let i = popped.length; i-- > 0;) {
		if (popped[i] === p)
			break;
		if (popped[i]?.kind !== 'manual' && popped[i])
			popHide(popped[i].el, false);
	}
}
function popShow(el, from) {
	const kind = popKind(el);
	if (!tellToggle(el, true) || !el.isConnected || popIs(el))
		return;
	if (kind !== 'manual')
		popHideTo(popAround(from ?? aboveOf(el)) ?? popAround(aboveOf(
			el)));
	popped.push({ el, from, kind, back: document.activeElement });
	$.over(el, 1);
	focusIn(el, false);
}
function popHide(el, back) {
	const p = popped.find(k => k.el === el);
	if (!p)
		return;
	if (p.kind !== 'manual')
		popHideTo(p);
	if (el.isConnected)
		tellToggle(el, false);
	const i = popped.indexOf(p);
	if (i < 0)
		return;
	popped.splice(i, 1);
	$.over(el, 0);
	if (back && (el.contains(document.activeElement) || p.from ===
		document.activeElement))
		p.back?.focus?.();
}
// Of a button that says what it's for. True if there was something to do.
function popButton(b) {
	const el = popOf(b), what = b.popoverTargetAction;
	if (el && popKind(el) && el.isConnected) {
		if (popIs(el) ? what !== 'show' : what !== 'hide')
			popIs(el) ? popHide(el, true) : popShow(el, b);
		return true;
	}
	const to = b.commandForElement, command = b.command;
	if (!to || !command)
		return false;
	if (!dispatch(to, new CommandEvent('command', { source: b, command,
		cancelable: true }), true))
		return true;
	if (/^(show|hide|toggle)-popover$/.test(command) && popKind(to)) {
		if (popIs(to) ? command !== 'show-popover' : command !==
			'hide-popover')
			popIs(to) ? popHide(to, true) : popShow(to, b);
	} else if (to.localName === 'dialog') {
		if (command === 'show-modal' && !to.open)
			to.showModal();
		else if (command === 'close' && to.open)
			to.close(b.hasAttribute('value') ? b.value : undefined);
		else if (command === 'request-close' && to.open)
			to.requestClose(b.hasAttribute('value') ? b.value :
				undefined);
	}
	return true;
}
// The Escape key. True if it closed something.
function overEscape() {
	const p = popped.findLast(k => k.kind !== 'manual' && k.el.isConnected);
	if (p) {
		popHide(p.el, true);
		return true;
	}
	const m = modals.findLast(k => k.el.isConnected && k.el.open);
	if (m && m.el.closedBy !== 'none')
		m.el.requestClose();
	return !!m;
}
let popDown = null, modalDown = null;
const outside = (el, x, y) => {
	const r = el.getBoundingClientRect();
	return x < r.left || x >= r.right || y < r.top || y >= r.bottom;
};
function overMouse(down, el, x, y) {
	const p = popAround(el), m = modals.at(-1)?.el, out = m && el === m &&
		outside(m, x, y) ? m : null;
	if (down) {
		popDown = p;
		modalDown = out;
		return;
	}
	if (popDown === p && popped.length)
		popHideTo(p);
	if (out && out === modalDown && out.closedBy === 'any')
		out.requestClose();
}

const Frame = element('HTMLIFrameElement', 'iframe', HTMLElement, {
	get contentWindow() {
		const id = $.frame(this);
		return id ? otherWindow(INNER, id, this) : null;
	},
	get contentDocument() {
		return $.frame(this) && isBlank(this) ? blankPage(this) : null;
	},
	getSVGDocument() { return null; },
	get sandbox() { return tokens(this, 'sandbox'); },
	set sandbox(v) { this.setAttribute('sandbox', v); },
});
address(Frame, 'src');
string(Frame, 'srcdoc name width height allow referrerPolicy loading ' +
	'scrolling frameBorder align longDesc marginWidth marginHeight');
boolean(Frame, 'allowFullscreen');
const Embed = element('HTMLEmbedElement', 'embed');
address(Embed, 'src'); string(Embed, 'type width height');
const Obj = element('HTMLObjectElement', 'object', HTMLElement, {
	get contentDocument() { return null; },
	get form() { return $.form(this); } });
address(Obj, 'data'); string(Obj, 'type name width height useMap');
const Source = element('HTMLSourceElement', 'source');
address(Source, 'src'); string(Source, 'type srcset sizes media');
const Track = element('HTMLTrackElement', 'track');
address(Track, 'src'); string(Track, 'kind srclang label');
boolean(Track, 'default');

// ---- Films and sound ----

const PLAYS = Symbol('plays');
class TimeRanges {
	#v;
	constructor(key, v) { closed(key); this.#v = v; }
	get length() { return this.#v.length / 2; }
	#at(i, k) {
		if (!(i >= 0 && i < this.length))
			fail('IndexSizeError', 'There is no such range.');
		return this.#v[Math.trunc(i) * 2 + k];
	}
	start(i) { return this.#at(i, 0); }
	end(i) { return this.#at(i, 1); }
}
const rangesOf = v => new TimeRanges(TRUSTED, v);
class MediaError {
	#code; #message;
	constructor(key, code, message) {
		closed(key);
		this.#code = code;
		this.#message = message;
	}
	get code() { return this.#code; }
	get message() { return this.#message; }
}
numbers(MediaError, { MEDIA_ERR_ABORTED: 1, MEDIA_ERR_NETWORK: 2,
	MEDIA_ERR_DECODE: 3, MEDIA_ERR_SRC_NOT_SUPPORTED: 4 });

const inWebM = /^(vp8(\.0)?|vp9(\.0)?|vp09\.0[01]\.\d\d\.08.*|av01\.[012]\.\d\d[mh]\.(08|10|12)(?!\.\d\.\d{3}\.\d\d\.1[68]).*|opus|vorbis)$/i,
	inMp4 = /^(vp09\.0[01]\.\d\d\.08.*|av01\.[012]\.\d\d[mh]\.(08|10|12)(?!\.\d\.\d{3}\.\d\d\.1[68]).*|opus|flac|mp3|mp4a\.(6b|69|34|67|40\.(0?2|0?5|29)))$/i,
	inOgg = /^(opus|vorbis|flac)$/i, inAac = /^(aac|mp4a\.(67|40\.(0?2|0?5|29)))$/i;
const FILES = { 'video/webm': inWebM, 'audio/webm': inWebM, 'video/mp4': inMp4,
	'audio/mp4': inMp4, 'audio/x-m4a': inMp4, 'audio/aac': inAac,
	'audio/aacp': inAac, 'audio/x-aac': inAac, 'audio/ogg': inOgg,
	'application/ogg': inOgg, 'video/ogg': inOgg, 'audio/mpeg': /^mp3$/i,
	'audio/mp3': /^mp3$/i, 'audio/flac': /^flac$/i, 'audio/x-flac':
	/^flac$/i, 'audio/wav': /^1$/, 'audio/x-wav': /^1$/, 'audio/wave':
	/^1$/, 'audio/vnd.wave': /^1$/ };
// 'probably', 'maybe' or ''
function canPlay(type) {
	const [, kind, more] = text(type).match(/^\s*([^;\s]*)\s*;?(.*)$/s);
	const f = FILES[kind.toLowerCase()];
	if (!f)
		return '';
	const c = more.match(/codecs\s*=\s*("([^"]*)"|'([^']*)'|([^;\s]*))/i);
	if (!c)
		return 'maybe';
	const all = (c[2] ?? c[3] ?? c[4] ?? '').split(',').map(s => s.trim())
		.filter(s => s);
	return !all.length ? 'maybe' : all.every(s => f.test(s)) ? 'probably' :
		'';
}

const sourceUrls = new Map();		// blob: addresses of a MediaSource
const allMedia = new Set();		// those that are doing something
function stateOf(el) {
	let s = el[PLAYS];
	if (!s) {
		s = { el, turn: 0, network: 0, ready: 0, error: null, url: '',
			paused: true, ended: false, seeking: false, rate: 1,
			usual: 1, volume: 1, muted: el.hasAttribute('muted'),
			pitch: true, auto: true, wants: [], length: NaN, start:
			0, look: null, part: -1, file: null, script: null,
			hint: 0, tried: null, told: {} };
		hidden(el, PLAYS, s);
	}
	return s;
}
const mediaEvent = (s, type) => {
	const turn = s.turn;
	later(() => {
		if (turn === s.turn)
			dispatch(s.el, new Event(type), true);
	});
};
function refuse(s, name, why) {
	const all = s.wants;
	s.wants = [];
	if (all.length)
		later(() => {
			for (const [, no] of all)
				no(new DOMException(why, name));
		});
}
function gainOf(s) {
	if (s.part >= 0)
		$.mediaDo(s.el, 'gain', s.volume, s.muted);
}

// ---- Its file ----

function mediaStop(s) {
	if (s.file?.id)
		unask(s.file.id);
	if (s.file)
		s.file.id = 0;
	clearInterval(s.clock);
	s.clock = 0;
	allMedia.delete(s);
	if (s.script) {
		s.script[STREAM].leave();
		s.script = null;
	}
	$.mediaEnd(s.el);
	s.part = -1;
	s.file = s.look = null;
}
// Games make a new one for every noise. Those that are done and in no page can
// be loaded again, if they're ever played again.
function mediaRoom() {
	if (allMedia.size < 60)
		return;
	for (const s of [...allMedia].slice(0, 30))
		if (s.paused && !s.script && !s.el.isConnected && !s.seeking &&
			s.ready > 1) {
			s.turn++;
			mediaStop(s);
			assign(s, { network: 0, ready: 0 });
		}
}
function mediaLoad(s, on) {
	const el = s.el;
	mediaStop(s);
	s.turn++;
	refuse(s, 'AbortError', 'Something else is loaded now.');
	if (s.network !== 0) {
		if (s.network !== 3)
			mediaEvent(s, 'abort');
		mediaEvent(s, 'emptied');
	}
	const again = on && !s.paused;
	assign(s, { network: 0, ready: 0, error: null, ended: false, seeking:
		false, length: NaN, start: 0, told: {}, url: '', auto: true,
		paused: s.paused && !again });
	s.rate = s.usual;
	mediaChoose(s, null);
}
const sourcesAfter = (s, after) => {
	const all = [...s.el.children].filter(c => c.localName === 'source');
	return all.slice(all.indexOf(after) + 1);
};
const sourceFits = c => {
	const t = c.getAttribute('type');
	return !!c.getAttribute('src') && (!t || canPlay(t) !== '') && (!c.media
		|| matchMedia(c.media).matches);
};
// The next one that could be played, after this <source>
function mediaChoose(s, after) {
	const el = s.el, turn = s.turn;
	let url = el.getAttribute('src'), from = null;
	if (s.object) {
		url = s.object;
	} else if (url === null) {
		for (const c of sourcesAfter(s, after)) {
			if (sourceFits(c)) {
				url = c.getAttribute('src');
				from = c;
				break;
			}
			mediaSay(c, 'error');
		}
		if (!from) {
			const any = sourcesAfter(s, null).length;
			s.network = any ? 3 : 0;
			if (any)
				refuse(s, 'NotSupportedError', NO_SOURCE);
			return;
		}
	}
	s.from = from;
	s.network = 2;
	s.tried = null;
	if (!after)
		mediaEvent(s, 'loadstart');
	if (url === '')
		return later(() => turn === s.turn && mediaFail(s, 4,
			NO_SOURCE));
	s.url = typeof url === 'string' ? absolute(url) ?? '' : '';
	const lazy = s.paused && el.getAttribute('preload') === 'none' &&
		!el.hasAttribute('autoplay');
	s.network = lazy ? 1 : 2;
	s.lazy = lazy;
	if (!lazy)
		later(() => turn === s.turn && mediaBegin(s));
}
const NO_SOURCE = 'No supported source was found.';
const mediaSay = (el, type) => later(() => dispatch(el, new Event(type), true));

function mediaBegin(s) {
	const el = s.el;
	s.lazy = false;
	s.network = 2;
	const script = s.object ?? sourceUrls.get(s.url);
	if (script) {
		if (script.readyState !== 'closed')
			return mediaFail(s, 4, 'It belongs to another one.');
		s.script = script;
		allMedia.add(s);
		script[STREAM].enter(s);
		return;
	}
	mediaRoom();
	s.part = $.mediaNew(el, false);
	if (s.part < 0)
		return mediaFail(s, 4, 'There are too many films here.');
	allMedia.add(s);
	soundEar(el);
	gainOf(s);
	$.mediaDo(el, 'rate', s.rate, s.pitch);
	if (!s.paused)
		$.mediaDo(el, 'play', 1);
	s.file = { id: 0, at: 0, time: 0, total: 0, hold: [], owed: 0, over:
		false, came: false, bad: 0, goal: 0, tries: 0 };
	const b = blobs.get(s.url);
	if (b instanceof Blob) {
		// It's all there.
		s.file.all = bytesOf(b);
		s.file.total = s.file.all.length;
		$.mediaTail(el, s.part, s.file.total, null);
	}
	mediaPull(s, 0, 0);
}
// Read from here on, where it's about that time.
function mediaPull(s, at, time) {
	const f = s.file, el = s.el;
	if (f.id)
		unask(f.id);
	assign(f, { id: 0, at, time, hold: [], owed: 0, over: false });
	if (f.all) {
		f.hold = [f.all.subarray(at)];
		f.over = true;
		return mediaMore(s);
	}
	const how = el.crossOrigin, part = s.part, turn = s.turn;
	const id = ask('GET', s.url, [['range', `bytes=${at}-`]], null, how ===
		null ? 'media' : 'cors', how === 'use-credentials' || how ===
		null ? 'include' : 'same-origin', a => {
		if (f.id !== id || s.file !== f)
			return null;
		if (a.why || (a.status !== 200 && a.status !== 206)) {
			f.id = 0;
			if (a.status === 416) {
				f.over = true;
				return mediaMore(s);
			}
			return mediaTorn(s, a.why ?? `The answer was ${
				a.status}.`);
		}
		if (a.status === 200)
			f.at = 0;
		if (how === null && a.url && split(a.url)?.origin !== origin)
			$.mediaDo(el, 'foreign');
		f.total = +(/\/(\d+)\s*$/.exec(a.headers.get('content-range') ??
			'')?.[1] ?? (a.status === 200 && !a.headers.get(
			'content-encoding') && a.headers.get('content-length')) ??
			0) || f.total;
		$.mediaTail(el, part, f.total, null);
		const more = (b, end, why) => {
			if (f.id !== id || s.file !== f || turn !== s.turn)
				return;
			f.owed += b.length;
			if (b.length) {
				f.hold.push(b);
				f.bad = 0;
			}
			if (end) {
				f.id = 0;
				f.over = !why;
				f.torn = why;
			}
			mediaMore(s);
		};
		more(a.bytes, !a.more);
		return more;
	}, true);
	f.id = id;
}
// It broke off. Later it may go on.
function mediaTorn(s, why) {
	const f = s.file, turn = s.turn;
	if (!f.came || ++f.bad > 4)
		return mediaFail(s, f.came ? 2 : 4, why);
	window.setTimeout(() => {
		if (turn === s.turn && s.file === f && !f.id && !f.over)
			mediaPull(s, f.at, f.time);
	}, 300 * f.bad ** 2);
}
// Is there enough for now?
function mediaFull(s) {
	const l = s.look, f = s.file;
	if (!l || l[0] < 2 || s.seeking)
		return false;
	return l[3] > (s.paused && !s.told.played && s.el.getAttribute(
		'preload') !== 'auto' ? 3 : f.all ? 60 : 40) || (l[4] > 6e7 &&
		l[3] > 6);
}
// Give what came to the player, unless that has enough.
function mediaMore(s) {
	const f = s.file, el = s.el, k = s.part;
	const turn = s.turn;
	while (f.hold.length && !mediaFull(s)) {
		const b = f.hold[0], n = Math.min(b.length, 262144);
		if (n === b.length)
			f.hold.shift();
		else
			f.hold[0] = b.subarray(n);
		const ok = $.mediaFeed(el, k, f.at, f.time, b.buffer, b
			.byteOffset, b.byteOffset + n);
		f.at += n;
		f.came = true;
		if (f.id && f.owed) {
			$.taken(f.id, n);
			f.owed -= n;
		}
		if (!s.told.progress) {
			s.told.progress = true;
			mediaEvent(s, 'progress');
		}
		if (!ok)
			break;
		if ($.mediaAsk(el, 'back', k))
			return mediaPull(s, $.mediaAsk(el, 'where', k, 0), 0);
		mediaTail(s);
		// Was it the right place?
		if (f.goal > 0 && !$.mediaAsk(el, 'has', f.goal)) {
			const first = $.mediaAsk(el, 'first');
			if (first > f.goal + 0.3) {
				const least = $.mediaAsk(el, 'where', k, 0);
				const at = Math.max(least, $.mediaAsk(el,
					'where', k, f.goal) - 262144 * 4 **
					f.tries++);
				$.mediaDo(el, 'clear', k);
				$.mediaDo(el, 'seek', f.goal);
				if (at <= least)
					f.goal = 0;
				return mediaPull(s, at, 0);
			}
		} else
			f.goal = 0;
		played(el);
		if (turn !== s.turn || s.file !== f)
			return;
	}
	if (!f.hold.length && !f.id) {
		if (f.torn && !f.over && !mediaFull(s))
			return mediaTorn(s, f.torn);
		if (f.over && !f.ended) {
			if (f.total && f.at < f.total && f.came && !f.all) {
				f.over = false;
				return mediaPull(s, f.at, f.time);
			}
			f.ended = true;
			$.mediaDo(el, 'end', k);
			if (s.network === 2) {
				s.network = 1;
				mediaEvent(s, 'progress');
				mediaEvent(s, 'suspend');
			}
		}
	}
	const busy = !!f.id && !mediaFull(s);
	if (s.network !== 3 && s.network !== (busy ? 2 : 1)) {
		s.network = busy ? 2 : 1;
		if (!busy)
			mediaEvent(s, 'suspend');
	}
	played(el);
}
// At the end stands how long an Ogg file is, or where what is in a WebM one.
function mediaTail(s) {
	const f = s.file, el = s.el, k = s.part;
	if (f.tail)
		return;
	let from = $.mediaAsk(el, 'tail', k);
	if (!from || from >= (f.total || Infinity))
		return;
	f.tail = true;
	if (from === 1)
		from = 0;
	const to = Math.min(from + 4e6, f.total || Infinity);
	if (f.all) {
		$.mediaTail(el, k, f.total, f.all.slice(from, to).buffer);
		return;
	}
	const got = [];
	ask('GET', s.url, [['range', `bytes=${from}-${to - 1}`]], null,
		el.crossOrigin === null ? 'media' : 'cors', 'include', a => {
		if (a.why || a.status !== 206 || s.file !== f)
			return null;
		const more = (b, end) => {
			got.push(b);
			if (a.more)
				$.taken(a.id, b.length);
			if (!end || s.file !== f)
				return;
			const all = new Uint8Array(got.reduce((n, x) => n +
				x.length, 0));
			let at = 0;
			for (const x of got) {
				all.set(x, at);
				at += x.length;
			}
			$.mediaTail(el, k, f.total, all.buffer);
			played(el);
		};
		more(a.bytes, !a.more);
		return more;
	}, true);
}
function mediaFail(s, code, why) {
	const from = s.from, turn = s.turn;
	if (code === 4 && from) {
		mediaStop(s);
		mediaSay(from, 'error');
		return later(() => turn === s.turn && mediaChoose(s, from));
	}
	if (s.file?.id)
		unask(s.file.id);
	if (s.file)
		s.file.id = 0;
	s.error = new MediaError(TRUSTED, code, why ?? '');
	s.network = code === 4 ? 3 : 1;
	$.log(1, `${s.url}: ${why}`);
	mediaEvent(s, 'error');
	refuse(s, 'NotSupportedError', why || NO_SOURCE);
	if (code === 4)
		mediaStop(s);
}

// ---- What the player says ----

function lengthIs(s, v) {
	if (s.length === v || (v !== v && s.length !== s.length))
		return;
	s.length = v;
	mediaEvent(s, 'durationchange');
}
function played(el) {
	const s = el[PLAYS];
	if (!s || s.part < 0)
		return;
	const l = s.look = $.mediaLook(el), t = s.told;
	if (!l || s.error)
		return;
	const [ready, time, length, , , w, h, film, , there, runs, ended, bad, ,
		, dark] = l;
	if (bad && !s.script)
		return mediaFail(s, t.meta ? 3 : 4, bad);
	// It's only sound here, but another one may show the film, too.
	if (dark && !film && !t.meta && s.from && el.localName === 'video' &&
		sourcesAfter(s, s.from).some(sourceFits))
		return mediaFail(s, 4, 'Its film can\'t be shown here.');
	const known = ready > 0 && (!film || w > 0) && (!s.script ||
		s.script.readyState !== 'closed');
	if (known && !s.script)
		lengthIs(s, length > 0 ? Math.round(length * 1e6) / 1e6 :
			Infinity);
	if (known && !t.meta) {
		t.meta = true;
		s.ready = 1;
		mediaEvent(s, 'loadedmetadata');
		if (film)
			mediaEvent(s, 'resize');
		t.size = w + 'x' + h;
		if (s.start > 0) {
			const x = s.start;
			s.start = 0;
			mediaSeek(s, x);
			return played(el);
		}
	} else if (known && film && t.size !== w + 'x' + h) {
		t.size = w + 'x' + h;
		mediaEvent(s, 'resize');
	}
	if (!t.meta)
		return;
	if (s.seeking && there) {
		s.seeking = false;
		mediaEvent(s, 'timeupdate');
		mediaEvent(s, 'seeked');
	}
	const was = s.ready;
	// It takes a moment to have a voice, but that's no reason to wait.
	s.ready = there || (!s.seeking && ready > 1) ? Math.max(ready, 2) : 1;
	if (s.ready >= 2 && !t.data) {
		t.data = true;
		mediaEvent(s, 'loadeddata');
	}
	if (s.ready >= 3 && was < 3)
		mediaEvent(s, 'canplay');
	if (s.ready === 4 && was < 4)
		mediaEvent(s, 'canplaythrough');
	if (was >= 3 && s.ready < 3 && !s.paused && !ended && !s.seeking) {
		mediaEvent(s, 'timeupdate');
		mediaEvent(s, 'waiting');
	}
	if (s.ready >= 3 && s.auto && s.paused && el.hasAttribute('autoplay') &&
		mayPlay(s)) {
		s.paused = false;
		mediaEvent(s, 'play');
		$.mediaDo(el, 'play', 1);
	}
	if (runs !== t.runs) {
		t.runs = runs;
		if (runs) {
			t.played = true;
			mediaEvent(s, 'playing');
			const all = s.wants;
			s.wants = [];
			for (const [ok] of all)
				ok();
			s.clock ||= setInterval(() => {
				t.progress = false;
				dispatch(el, new Event('timeupdate'), true);
				if (s.file)
					mediaMore(s);
			}, 250);
		} else {
			clearInterval(s.clock);
			s.clock = 0;
		}
		barShow(s);
	}
	if (ended && !s.ended && !s.seeking) {
		if (el.loop && !s.script) {
			mediaSeek(s, 0);
			return;
		}
		s.ended = true;
		mediaEvent(s, 'timeupdate');
		if (!s.paused) {
			s.paused = true;
			$.mediaDo(el, 'play', 0);
			mediaEvent(s, 'pause');
		}
		mediaEvent(s, 'ended');
		barShow(s);
	} else if (!ended)
		s.ended = false;
}
// Nothing should be loud before the user has done something here, unless they
// have opened just that.
function mayPlay(s) {
	return s.muted || s.volume === 0 || lastDone > 0 || s.url === location
		.href || (s.look && s.look[
		0] > 0 && !s.look[8]);
}
function mediaSeek(s, t) {
	const f = s.file, el = s.el;
	t = Math.max(0, Math.min(t, s.length === s.length ? s.length : t));
	if (s.part < 0 || s.ready < 1) {
		s.start = t;
		return;
	}
	s.seeking = true;
	s.ended = false;
	mediaEvent(s, 'seeking');
	if (f && !$.mediaAsk(el, 'has', t)) {
		const at = $.mediaAsk(el, 'where', s.part, t);
		$.mediaDo(el, 'clear', s.part);
		$.mediaDo(el, 'seek', t);
		f.goal = t;
		f.tries = 0;
		f.ended = false;
		mediaPull(s, at, t);
	} else
		$.mediaDo(el, 'seek', t);
	if (s.part >= 0)
		played(el);
}

const Media = element('HTMLMediaElement', '', HTMLElement, {
	canPlayType(type) { return canPlay(type); },
	load() { mediaLoad(stateOf(this)); },
	play() {
		const s = stateOf(this);
		return new Promise((ok, no) => {
			if (s.error?.code === 4)
				return no(new DOMException(NO_SOURCE,
					'NotSupportedError'));
			if (s.look && !mayPlay(s))
				return no(new DOMException('The user has to do ' +
					'something here first.',
					'NotAllowedError'));
			s.wants.push([ok, no]);
			s.auto = false;
			if (s.network === 0 || s.network === 3)
				mediaLoad(s, true);
			if (s.ended || (s.look?.[11] && s.ready))
				mediaSeek(s, 0);
			if (s.paused) {
				s.paused = false;
				mediaEvent(s, 'play');
				if (s.ready < 3)
					mediaEvent(s, 'waiting');
			}
			if (s.lazy)
				mediaBegin(s);
			if (s.part >= 0) {
				$.mediaDo(this, 'play', 1);
				if (s.file)
					mediaMore(s);
				if (s.look?.[10]) {
					s.wants = s.wants.filter(w => w[0] !==
						ok);
					ok();
				}
			}
			barShow(s);
		});
	},
	pause() {
		const s = stateOf(this);
		s.auto = false;
		if (s.paused)
			return;
		s.paused = true;
		if (s.part >= 0)
			$.mediaDo(this, 'play', 0);
		mediaEvent(s, 'timeupdate');
		mediaEvent(s, 'pause');
		refuse(s, 'AbortError', 'It was stopped by pause().');
		barShow(s);
	},
	fastSeek(t) { this.currentTime = t; },
	get paused() { return stateOf(this).paused; },
	get ended() { return stateOf(this).ended; },
	get duration() { return stateOf(this).length; },
	get readyState() { return stateOf(this).ready; },
	get networkState() { return stateOf(this).network; },
	get error() { return stateOf(this).error; },
	get currentSrc() { return stateOf(this).url; },
	get seeking() { return stateOf(this).seeking; },
	get buffered() { return rangesOf($.mediaRanges(this, -1)); },
	get played() {
		const t = this.currentTime;
		return rangesOf(t > 0 ? [0, t] : []);
	},
	get seekable() {
		const s = stateOf(this);
		return rangesOf(s.ready < 1 ? [] : s.length < Infinity ? [0,
			s.length] : s.script ? $.mediaRanges(this, -1).slice(
			-2) : []);
	},
	get textTracks() {
		return kept(this, 'texts', () => new TextTrackList(TRUSTED));
	},
	get audioTracks() { return kept(this, 'sounds', () => []); },
	get videoTracks() { return kept(this, 'films', () => []); },
	addTextTrack(kind, label = '', language = '') {
		return this.textTracks[KEEP].add(kind, label, language);
	},
	get currentTime() {
		const s = stateOf(this);
		return s.part < 0 || !s.look ? s.start : s.seeking || s.ready <
			1 ? $.mediaLook(this)[1] : Math.min($.mediaLook(this)[
			1], s.length === s.length ? s.length : Infinity);
	},
	set currentTime(t) {
		t = +t;
		if (!isFinite(t))
			throw new TypeError('That is no time.');
		mediaSeek(stateOf(this), t);
	},
	get volume() { return stateOf(this).volume; },
	set volume(v) {
		v = +v;
		if (!(v >= 0 && v <= 1))
			fail('IndexSizeError', 'It has to be from 0 to 1.');
		const s = stateOf(this);
		if (s.volume === v)
			return;
		s.volume = v;
		gainOf(s);
		mediaEvent(s, 'volumechange');
	},
	get muted() { return stateOf(this).muted; },
	set muted(v) {
		const s = stateOf(this);
		if (s.muted === !!v)
			return;
		s.muted = !!v;
		gainOf(s);
		mediaEvent(s, 'volumechange');
	},
	get playbackRate() { return stateOf(this).rate; },
	set playbackRate(v) {
		const s = stateOf(this);
		v = +v;
		if (v < 0 || (v !== 0 && (v < 0.0625 || v > 16)) || v !== v)
			fail('NotSupportedError', 'That speed is impossible.');
		if (s.rate === v)
			return;
		s.rate = v;
		if (s.part >= 0)
			$.mediaDo(this, 'rate', v, s.pitch);
		mediaEvent(s, 'ratechange');
	},
	get defaultPlaybackRate() { return stateOf(this).usual; },
	set defaultPlaybackRate(v) { stateOf(this).usual = +v; },
	get preservesPitch() { return stateOf(this).pitch; },
	set preservesPitch(v) {
		const s = stateOf(this);
		s.pitch = !!v;
		if (s.part >= 0)
			$.mediaDo(this, 'rate', s.rate, s.pitch);
	},
	get srcObject() { return stateOf(this).object ?? null; },
	set srcObject(o) {
		const s = stateOf(this);
		if (o !== null && !(o instanceof MediaSource))
			throw new TypeError('That can not be played.');
		s.object = o;
		mediaLoad(s);
	},
	setMediaKeys() {
		return Promise.reject(new DOMException('There are no such keys.',
			'NotSupportedError'));
	},
	get mediaKeys() { return null; }, get sinkId() { return ''; },
	setSinkId() { return Promise.resolve(); },
});
numbers(Media, { HAVE_NOTHING: 0, HAVE_METADATA: 1, HAVE_CURRENT_DATA: 2,
	HAVE_FUTURE_DATA: 3, HAVE_ENOUGH_DATA: 4, NETWORK_EMPTY: 0,
	NETWORK_IDLE: 1, NETWORK_LOADING: 2, NETWORK_NO_SOURCE: 3 });
address(Media, 'src'); string(Media, 'controlsList');
boolean(Media, 'autoplay loop controls disableRemotePlayback');
nullable(Media, 'crossOrigin');
get(Media.prototype, 'preload', function () {
	const v = this.getAttribute('preload');
	return v === '' ? 'auto' : ['none', 'auto'].includes(v) ? v : 'metadata';
}, function (v) { this.setAttribute('preload', v); });
get(Media.prototype, 'defaultMuted', function () {
	return this.hasAttribute('muted'); }, function (v) {
	this.toggleAttribute('muted', !!v); });
const sized = el => {
	const l = stateOf(el).look;
	return l && stateOf(el).ready > 0 ? l : [];
};
const frameWaits = new Map();
let frameTurn = 0;
const Video = element('HTMLVideoElement', 'video', Media, {
	get videoWidth() { return sized(this)[5] ?? 0; },
	get videoHeight() { return sized(this)[6] ?? 0; },
	getVideoPlaybackQuality() {
		const l = $.mediaLook(this) ?? [];
		return { creationTime: performance.now(), totalVideoFrames:
			l[13] ?? 0, droppedVideoFrames: l[14] ?? 0,
			corruptedVideoFrames: 0 };
	},
	get webkitDecodedFrameCount() { return $.mediaLook(this)?.[13] ?? 0; },
	get webkitDroppedFrameCount() { return $.mediaLook(this)?.[14] ?? 0; },
	// With the next picture, or when there would be one
	requestVideoFrameCallback(f) {
		const id = ++frameTurn, last = $.mediaLook(this)?.[1];
		const go = now => {
			const l = $.mediaLook(this);
			if (!l || (l[1] === last && !l[10]) || l[0] < 2)
				return void frameWaits.set(id,
					requestAnimationFrame(go));
			frameWaits.delete(id);
			f(now, { presentationTime: now, expectedDisplayTime:
				now, width: l[5], height: l[6], mediaTime: l[1],
				presentedFrames: l[13] });
		};
		frameWaits.set(id, requestAnimationFrame(go));
		return id;
	},
	cancelVideoFrameCallback(id) {
		cancelAnimationFrame(frameWaits.get(id));
		frameWaits.delete(id);
	},
	webkitEnterFullscreen() { fullSet(this).catch(nothing); },
	webkitExitFullscreen() { fullEnd().catch(nothing); },
	get webkitDisplayingFullscreen() { return full === this; },
	get webkitSupportsFullscreen() { return kin.kind === 0; },
	requestPictureInPicture() {
		return Promise.reject(new DOMException('Not possible.',
			'NotSupportedError'));
	},
});
address(Video, 'poster'); number(Video, 'width height');
boolean(Video, 'playsInline disablePictureInPicture');
const Audio = element('HTMLAudioElement', 'audio', Media);
function NewAudio(src) {
	const a = document.createElement('audio');
	a.setAttribute('preload', 'auto');
	if (src !== undefined)
		a.setAttribute('src', src);
	return a;
}
NewAudio.prototype = Audio.prototype;
hidden(window, 'Audio', NewAudio);
hidden(NewAudio, 'name', 'Audio');

// Words for films: they're kept, but not shown.
class TextTrack extends EventTarget {
	constructor(key, kind, label, language) {
		closed(key);
		super();
		hidden(this, KEEP, { kind, label, language, mode: 'disabled',
			cues: [] });
	}
	get kind() { return this[KEEP].kind; }
	get label() { return this[KEEP].label; }
	get language() { return this[KEEP].language; }
	get id() { return ''; }
	get mode() { return this[KEEP].mode; }
	set mode(v) { this[KEEP].mode = v; }
	get cues() { return this[KEEP].cues; }
	get activeCues() { return []; }
	addCue(c) { this[KEEP].cues.push(c); }
	removeCue(c) {
		this[KEEP].cues = this[KEEP].cues.filter(x => x !== c);
	}
}
class TextTrackList extends EventTarget {
	constructor(key) {
		closed(key);
		super();
		hidden(this, KEEP, { n: 0, add: (...a) => {
			const t = new TextTrack(TRUSTED, ...a);
			hidden(this, this[KEEP].n++, t);
			return t;
		} });
	}
	get length() { return this[KEEP].n; }
	getTrackById() { return null; }
	*[Symbol.iterator]() {
		for (let i = 0; i < this.length; i++)
			yield this[i];
	}
}
handlers(TextTrackList.prototype, ['change', 'addtrack', 'removetrack']);
handlers(TextTrack.prototype, ['cuechange']);
class TextTrackCue extends EventTarget {
	constructor(key) {
		closed(key);
		super();
	}
}
handlers(TextTrackCue.prototype, ['enter', 'exit']);
class VTTCue extends TextTrackCue {
	constructor(from, to, words) {
		super(TRUSTED);
		assign(this, { startTime: from, endTime: to, text: text(words),
			id: '', pauseOnExit: false, line: 'auto', position:
			'auto', size: 100, align: 'center', vertical: '',
			snapToLines: true });
	}
	getCueAsHTML() {
		const f = document.createDocumentFragment();
		f.textContent = this.text.replace(/<[^>]*>/g, '');
		return f;
	}
}

// ---- Films that scripts put together ----

class SourceBufferList extends EventTarget {
	constructor(key) {
		closed(key);
		super();
		hidden(this, KEEP, []);
	}
	get length() { return this[KEEP].length; }
	*[Symbol.iterator]() { yield* this[KEEP]; }
}
handlers(SourceBufferList.prototype, ['addsourcebuffer', 'removesourcebuffer']);
function listSet(l, all, type) {
	const n = Math.max(l[KEEP].length, all.length);
	l[KEEP] = all;
	for (let i = 0; i < n; i++)
		if (i < all.length)
			defineProperty(l, i, { value: all[i], configurable:
				true, enumerable: true });
		else
			delete l[i];
	later(() => dispatch(l, new Event(type), true));
}
class SourceBuffer extends EventTarget {
	#of; #part; #busy = 0; #shift = 0; #from = 0; #to = Infinity;
	#mode = 'segments'; #type;
	constructor(key, of, part, type) {
		closed(key);
		super();
		this.#of = of;
		this.#part = part;
		this.#type = type;
		if (/^audio\/(mpeg|aac)/.test(type)) {
			this.#mode = 'sequence';
			this.#tell();
		}
		hidden(this, STREAM, () => { this.#of = null; });
	}
	#el() {
		const s = this.#of?.[STREAM].at;
		if (!s)
			fail('InvalidStateError', 'It was removed.');
		return s.el;
	}
	#free() {
		const el = this.#el();
		if (this.#busy)
			fail('InvalidStateError', 'It is still busy.');
		return el;
	}
	#tell() {
		$.mediaDo(this.#el(), 'shift', this.#part, this.#shift,
			this.#from, this.#to === Infinity ? 1e30 : this.#to,
			this.#mode === 'sequence');
	}
	get mode() { return this.#mode; }
	set mode(v) {
		this.#free();
		if (v !== 'segments' && v !== 'sequence')
			return;
		this.#mode = v;
		this.#tell();
	}
	get updating() { return this.#busy > 0; }
	get buffered() {
		return rangesOf($.mediaRanges(this.#el(), this.#part));
	}
	get timestampOffset() {
		return this.#mode === 'sequence' ? $.mediaAsk(this.#el(),
			'shift', this.#part) : this.#shift;
	}
	set timestampOffset(v) {
		this.#free();
		this.#of[STREAM].open();
		this.#shift = +v;
		this.#tell();
	}
	get appendWindowStart() { return this.#from; }
	set appendWindowStart(v) {
		this.#free();
		this.#from = +v;
		this.#tell();
	}
	get appendWindowEnd() { return this.#to; }
	set appendWindowEnd(v) {
		this.#free();
		this.#to = +v;
		this.#tell();
	}
	get audioTracks() { return []; }
	get videoTracks() { return []; }
	get textTracks() { return []; }
	#begin(f) {
		const turn = this.#busy = ++frameTurn, of = this.#of;
		later(() => {
			if (this.#busy !== turn || !this.#of?.[STREAM].at)
				return;
			dispatch(this, new Event('updatestart'), true);
			if (this.#busy !== turn || !this.#of?.[STREAM].at)
				return;
			const ok = f();
			this.#busy = 0;
			dispatch(this, new Event(ok ? 'update' : 'error'), true);
			dispatch(this, new Event('updateend'), true);
			if (!ok && of.readyState !== 'closed')
				of.endOfStream('decode');
			const s = of[STREAM].at;
			if (s)
				played(s.el);
		});
	}
	appendBuffer(data) {
		const b = ArrayBuffer.isView(data) ? new Uint8Array(data.buffer,
			data.byteOffset, data.byteLength) : new Uint8Array(data);
		const el = this.#free(), copy = b.slice(), of = this.#of;
		of[STREAM].open();
		const l = $.mediaLook(el);
		if (l && l[4] > 15e7 && l[3] > 60)
			fail('QuotaExceededError', 'There is too much already.');
		this.#begin(() => $.mediaFeed(el, this.#part, 0, 0, copy.buffer,
			0, copy.length));
	}
	appendBufferAsync(data) {
		return new Promise((ok, no) => {
			this.appendBuffer(data);
			this.addEventListener('update', ok, { once: true });
			this.addEventListener('error', no, { once: true });
		});
	}
	abort() {
		const el = this.#el();
		if (this.#of.readyState !== 'open')
			fail('InvalidStateError', 'It is not open.');
		if (this.#busy) {
			this.#busy = 0;
			later(() => {
				dispatch(this, new Event('abort'), true);
				dispatch(this, new Event('updateend'), true);
			});
		}
		$.mediaDo(el, 'cut', this.#part);
		this.#from = 0;
		this.#to = Infinity;
		this.#tell();
	}
	remove(from, to) {
		const el = this.#free();
		if (!(from >= 0) || !(to > from))
			throw new TypeError('That is not a part of it.');
		this.#of[STREAM].open();
		this.#begin(() => {
			$.mediaDo(el, 'remove', this.#part, from, to === Infinity
				? 1e30 : to);
			return true;
		});
	}
	changeType(type) {
		this.#free();
		if (!MediaSource.isTypeSupported(type))
			fail('NotSupportedError', 'That can not be played.');
		this.#type = type;
		$.mediaDo(this.#el(), 'cut', this.#part);
	}
}
handlers(SourceBuffer.prototype, ['updatestart', 'update', 'updateend', 'error',
	'abort']);
class MediaSource extends EventTarget {
	#state = 'closed'; #length = NaN;
	#all = new SourceBufferList(TRUSTED); #active = new SourceBufferList(
		TRUSTED);
	constructor() {
		super();
		const own = this;
		hidden(this, STREAM, { at: null,
			enter(s) {
				this.at = s;
				own.#state = 'open';
				later(() => dispatch(own, new Event(
					'sourceopen'), true));
			},
			leave() {
				this.at = null;
				own.#state = 'closed';
				own.#length = NaN;
				for (const b of own.#all)
					b[STREAM]();
				listSet(own.#all, [], 'removesourcebuffer');
				listSet(own.#active, [], 'removesourcebuffer');
				later(() => dispatch(own, new Event(
					'sourceclose'), true));
			},
			open() {
				if (own.#state !== 'ended')
					return;
				own.#state = 'open';
				if (this.at.part >= 0)
					$.mediaDo(this.at.el, 'over', 0);
				later(() => dispatch(own, new Event(
					'sourceopen'), true));
			},
		});
	}
	static isTypeSupported(type) {
		return /codecs|webm|^audio\/(mpeg|aac)/i.test(type) ?
			canPlay(type) !== '' && !/ogg|wav|flac;|flac$/i.test(text(
			type).split(';')[0]) : false;
	}
	static get canConstructInDedicatedWorker() { return false; }
	get sourceBuffers() { return this.#all; }
	get activeSourceBuffers() { return this.#active; }
	get readyState() { return this.#state; }
	get duration() { return this.#length; }
	set duration(v) {
		v = +v;
		if (!(v >= 0))
			throw new TypeError('That is no length.');
		if (this.#state !== 'open' || list(this.#all).some(b =>
			b.updating))
			fail('InvalidStateError', 'It is not open, or busy.');
		this.#set(v);
	}
	#set(v) {
		const s = this[STREAM].at;
		this.#length = v;
		if (s.part >= 0)
			$.mediaDo(s.el, 'length', v === Infinity ? 0 : v);
		lengthIs(s, v);
	}
	addSourceBuffer(type) {
		type = text(type);
		if (!type)
			throw new TypeError('It needs a type.');
		if (!MediaSource.isTypeSupported(type))
			fail('NotSupportedError', 'That can not be played.');
		if (this.#state !== 'open')
			fail('InvalidStateError', 'It is not open.');
		const s = this[STREAM].at, first = s.part < 0;
		const k = $.mediaNew(s.el, true);
		if (k < 0)
			fail('QuotaExceededError', 'There are too many.');
		if (first) {
			s.part = k;
			soundEar(s.el);
			gainOf(s);
			$.mediaDo(s.el, 'rate', s.rate, s.pitch);
			if (this.#length === this.#length)
				$.mediaDo(s.el, 'length', this.#length ===
					Infinity ? 0 : this.#length);
			if (!s.paused)
				$.mediaDo(s.el, 'play', 1);
		}
		const b = new SourceBuffer(TRUSTED, this, k, type);
		listSet(this.#all, [...this.#all, b], 'addsourcebuffer');
		listSet(this.#active, [...this.#active, b], 'addsourcebuffer');
		return b;
	}
	removeSourceBuffer(b) {
		const all = list(this.#all);
		if (!all.includes(b))
			fail('NotFoundError', 'It is not in there.');
		b[STREAM]();
		listSet(this.#all, all.filter(x => x !== b),
			'removesourcebuffer');
		listSet(this.#active, all.filter(x => x !== b),
			'removesourcebuffer');
	}
	endOfStream(error) {
		if (this.#state !== 'open')
			fail('InvalidStateError', 'It is not open.');
		const s = this[STREAM].at;
		this.#state = 'ended';
		later(() => dispatch(this, new Event('sourceended'), true));
		if (error)
			return mediaFail(s, s.ready < 1 ? 4 : error ===
				'network' ? 2 : 3, 'The page says so.');
		if (s.part >= 0) {
			$.mediaDo(s.el, 'over', 1);
			const v = $.mediaRanges(s.el, -1);
			if (v.length)
				this.#set(v.at(-1));
			played(s.el);
		}
	}
	setLiveSeekableRange() {}
	clearLiveSeekableRange() {}
}
handlers(MediaSource.prototype, ['sourceopen', 'sourceended', 'sourceclose']);

// ---- The bar with things to press ----

// Around the mouse: which one has it, and since when nothing moved there
let barAt = null, barTimer = 0, barDrag = null;
function barShow(s) {
	const el = s.el;
	if (s.part < 0 || !el.controls)
		return;
	const audio = el.localName === 'audio', on = audio || s.paused ||
		barAt?.el === el;
	$.mediaDo(el, 'bar', on, barAt?.el === el ? barAt.part : -1,
		document.fullscreenElement === el);
}
function barRest() {
	clearTimeout(barTimer);
	barTimer = setTimeout(() => {
		const was = barAt;
		if (barDrag)
			return barRest();
		barAt = null;
		if (was)
			barShow(stateOf(was.el));
	}, 2500);
}
const barHas = el => el instanceof Media && el.hasAttribute('controls');
function barFind(el, x, y) {
	const b = $.box(el);
	if (!b)
		return [-1, 0];
	return $.mediaAt(el, x - b[0], y - b[1], b[2], b[3]);
}
// The mouse did something there. True if the bar has taken it.
function barMouse(type, el, x, y, button) {
	if (barDrag) {
		const s = stateOf(barDrag), at = barFind(barDrag, x, y)[1];
		if (type === 'mousemove')
			mediaSeek(s, at * s.length);
		else if (type === 'mouseup')
			barDrag = null;
		return true;
	}
	if (!barHas(el)) {
		if (barAt && type === 'mousemove') {
			const was = barAt;
			barAt = null;
			barShow(stateOf(was.el));
		}
		return false;
	}
	const s = stateOf(el), [part, at] = barFind(el, x, y);
	if (type === 'mousemove') {
		if (barAt?.el !== el || barAt.part !== part) {
			barAt = { el, part };
			barShow(s);
		}
		barRest();
	} else if (type === 'mousedown' && button === 0) {
		el.focus({ preventScroll: true });
		if (part === 1 && s.length < Infinity) {
			barDrag = el;
			mediaSeek(s, at * s.length);
		} else if (part === 0 || (part < 0 && el.localName === 'video'))
			s.paused ? el.play().catch(nothing) : el.pause();
		else if (part === 2)
			el.muted = !el.muted;
		else if (part === 3)
			document.fullscreenElement ? document.exitFullscreen() :
				el.requestFullscreen().catch(nothing);
		barAt = { el, part };
		barShow(s);
		barRest();
	}
	return part >= 0;
}
// Space and the arrows, on the one that has the focus
function barKey(el, key) {
	if (!barHas(el))
		return false;
	const s = stateOf(el), t = el.currentTime;
	switch (key) {
	case ' ': s.paused ? el.play().catch(nothing) : el.pause(); break;
	case 'ArrowLeft': el.currentTime = t - 5; break;
	case 'ArrowRight': el.currentTime = t + 5; break;
	case 'ArrowUp': el.volume = Math.min(1, el.volume + 0.1); break;
	case 'ArrowDown': el.volume = Math.max(0, el.volume - 0.1); break;
	case 'm': el.muted = !el.muted; break;
	default: return false;
	}
	return true;
}

give(TimeRanges, MediaError, TextTrack, TextTrackList, TextTrackCue, VTTCue,
	SourceBuffer, SourceBufferList, MediaSource);

function mediaIn(el) {
	if (el.localName === 'source')
		el = el.parentNode;
	if (el instanceof Media && !stateOf(el).network && (el.hasAttribute(
		'src') || el.querySelector('source')) && $.mediaLook(el) ===
		null)
		mediaLoad(stateOf(el));
}
function mediaAttr(el, k, v) {
	if (el.localName === 'source')
		return k === 'src' && mediaIn(el);
	const s = stateOf(el);
	if (k === 'src' && v !== null) {
		s.object = null;
		mediaLoad(s);
	} else if (k === 'autoplay' && s.look)
		played(el);
	else if (k === 'controls')
		barShow(s);
}
function mediaOut(el) {
	if (el instanceof Media)
		later(() => el.isConnected || el.pause());
}

// ---- Canvas ----

const C2 = Symbol('canvas');
const MIXES = ['source-over', 'source-in', 'source-out', 'source-atop',
	'destination-over', 'destination-in', 'destination-out',
	'destination-atop', 'xor', 'lighter', 'copy', 'multiply', 'screen',
	'overlay', 'darken', 'lighten', 'color-dodge', 'color-burn',
	'hard-light', 'soft-light', 'difference', 'exclusion', 'hue',
	'saturation', 'color', 'luminosity'];
const CAPS = ['butt', 'round', 'square'], JOINS = ['miter', 'round', 'bevel'],
	ALIGNS = ['start', 'end', 'center', 'left', 'right'],
	BASES = ['alphabetic', 'top', 'hanging', 'middle', 'ideographic',
		'bottom'];
// 16 numbers by columns; a to f are those that matter if nothing is deep.
const FLAT = [0, 1, 4, 5, 12, 13], NOT_TURNED = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0,
	1, 0, 0, 0, 0, 1];
const times = (p, q) => {
	const r = [];
	for (let i = 0; i < 16; i += 4)
		for (let k = 0; k < 4; k++)
			r.push(p[k] * q[i] + p[4 + k] * q[i + 1] + p[8 + k] *
				q[i + 2] + p[12 + k] * q[i + 3]);
	return r;
};
const RAD = Math.PI / 180;
class DOMMatrix {
	#m;
	#flat = true;
	constructor(v) {
		if (typeof v === 'string') {
			const m = $.turned(v.trim() || 'none');
			if (!m)
				throw new DOMException(`"${v}" is no transform.`,
					'SyntaxError');
			v = m.split(',').map(Number);
			if (v.every((k, i) => FLAT.includes(i) || k ===
				NOT_TURNED[i]))
				v = FLAT.map(k => v[k]);
		}
		v = v === undefined ? NOT_TURNED : list(v, Number);
		if (v.length !== 6 && v.length !== 16)
			throw new TypeError('It needs 6 or 16 numbers.');
		this.#flat = v.length === 6 || v === NOT_TURNED;
		this.#m = [...NOT_TURNED];
		if (v.length === 6)
			FLAT.forEach((k, i) => { this.#m[k] = v[i]; });
		else
			this.#m = [...v];
	}
	static #of(m, flat) {
		const r = new this();
		r.#m = m;
		r.#flat = flat;
		return r;
	}
	static fromMatrix(o = {}) {
		if (#m in o)
			return DOMMatrix.#of([...o.#m], o.#flat);
		const m = [...NOT_TURNED];
		let flat = o.is2D ?? true;
		for (let i = 0; i < 16; i++) {
			const k = 'm' + ((i >> 2) + 1) + (i % 4 + 1);
			m[i] = +(o[k] ?? m[i]);
			if (!FLAT.includes(i) && m[i] !== NOT_TURNED[i])
				flat = false;
		}
		FLAT.forEach((k, i) => { m[k] = +(o['abcdef'[i]] ?? m[k]); });
		return DOMMatrix.#of(m, flat);
	}
	static fromFloat32Array(v) { return new this(v); }
	static fromFloat64Array(v) { return new this(v); }
	get is2D() { return this.#flat; }
	get isIdentity() { return this.#m.every((v, i) => v === NOT_TURNED[i]); }
	get _all() { return FLAT.map(k => this.#m[k]); }
	_at(i) { return this.#m[i]; }
	_put(i, v) {
		this.#m[i] = +v;
		if (!FLAT.includes(i) && +v !== NOT_TURNED[i])
			this.#flat = false;
	}
	_same(o) {
		this.#m = o.#m;
		this.#flat = o.#flat;
		return this;
	}
	multiply(o) {
		o = DOMMatrix.fromMatrix(o);
		return DOMMatrix.#of(times(this.#m, o.#m), this.#flat &&
			o.#flat);
	}
	#by(m, flat) {
		return DOMMatrix.#of(times(this.#m, m), this.#flat && flat);
	}
	translate(x = 0, y = 0, z = 0) {
		return this.#by([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, +x, +y, +z,
			1], !z);
	}
	scale(x = 1, y = x, z = 1, ox = 0, oy = 0, oz = 0) {
		return this.translate(ox, oy, oz).#by([+x, 0, 0, 0, 0, +y, 0, 0,
			0, 0, +z, 0, 0, 0, 0, 1], z === 1 && !oz).translate(
			-ox, -oy, -oz);
	}
	scale3d(v = 1, ox = 0, oy = 0, oz = 0) {
		return this.scale(v, v, v, ox, oy, oz);
	}
	scaleNonUniform(x = 1, y = 1) { return this.scale(x, y); }
	rotate(x = 0, y, z) {
		if (y === undefined && z === undefined)
			[x, y, z] = [0, 0, x];
		let r = this;
		if (z)
			r = r.rotateAxisAngle(0, 0, 1, z);
		if (y)
			r = r.rotateAxisAngle(0, 1, 0, y);
		return x || r === this ? r.rotateAxisAngle(1, 0, 0, x ?? 0) : r;
	}
	rotateFromVector(x = 0, y = 0) {
		return this.rotate(Math.atan2(y, x) / RAD);
	}
	rotateAxisAngle(x = 0, y = 0, z = 0, by = 0) {
		const n = Math.hypot(x, y, z), s = Math.sin(by * RAD), c =
			Math.cos(by * RAD), u = 1 - c;
		if (!n)
			return DOMMatrix.fromMatrix(this);
		x /= n;
		y /= n;
		z /= n;
		return this.#by([x * x * u + c, y * x * u + z * s, z * x * u - y
			* s, 0, x * y * u - z * s, y * y * u + c, z * y * u + x
			* s, 0, x * z * u + y * s, y * z * u - x * s, z * z * u
			+ c, 0, 0, 0, 0, 1], (!x && !y) || !by);
	}
	skewX(x = 0) {
		return this.multiply({ c: Math.tan(x * RAD) });
	}
	skewY(x = 0) {
		return this.multiply({ b: Math.tan(x * RAD) });
	}
	flipX() { return this.multiply({ a: -1 }); }
	flipY() { return this.multiply({ d: -1 }); }
	inverse() {
		// Make it into one that does nothing, and do the same to that.
		const m = [...this.#m], r = [...NOT_TURNED];
		for (let c = 0; c < 4; c++) {
			let best = c;
			for (let k = c + 1; k < 4; k++)
				if (Math.abs(m[k * 4 + c]) > Math.abs(m[best * 4
					+ c]))
					best = k;
			const by = m[best * 4 + c];
			if (!by || by !== by)
				return DOMMatrix.#of(Array(16).fill(NaN), false);
			for (let i = 0; i < 4; i++) {
				for (const a of [m, r]) {
					const had = a[c * 4 + i];
					a[c * 4 + i] = a[best * 4 + i] / by;
					if (best !== c)
						a[best * 4 + i] = had;
				}
			}
			for (let k = 0; k < 4; k++) {
				const f = m[k * 4 + c];
				if (k === c || !f)
					continue;
				for (let i = 0; i < 4; i++) {
					m[k * 4 + i] -= f * m[c * 4 + i];
					r[k * 4 + i] -= f * r[c * 4 + i];
				}
			}
		}
		return DOMMatrix.#of(r.map(v => v + 0), this.#flat);
	}
	transformPoint({ x = 0, y = 0, z = 0, w = 1 } = {}) {
		const m = this.#m;
		return new DOMPoint(...[0, 1, 2, 3].map(k => m[k] * x + m[4 + k]
			* y + m[8 + k] * z + m[12 + k] * w));
	}
	setMatrixValue(v) { return this._same(new DOMMatrix(`${v}`)); }
	toFloat32Array() { return new Float32Array(this.#m); }
	toFloat64Array() { return new Float64Array(this.#m); }
	toString() {
		return this.#flat ? `matrix(${this._all.join(', ')})` :
			`matrix3d(${this.#m.join(', ')})`;
	}
	toJSON() {
		const o = {};
		for (const k of [...'abcdef'])
			o[k] = this[k];
		for (let i = 0; i < 16; i++)
			o['m' + ((i >> 2) + 1) + (i % 4 + 1)] = this.#m[i];
		o.is2D = this.is2D;
		o.isIdentity = this.isIdentity;
		return o;
	}
}
for (const k of ['multiply', 'translate', 'scale', 'scale3d', 'rotate',
	'rotateFromVector', 'rotateAxisAngle', 'skewX', 'skewY'])
	hidden(DOMMatrix.prototype, k + 'Self', function (...a) {
		return this._same(this[k](...a));
	});
hidden(DOMMatrix.prototype, 'preMultiplySelf', function (o) {
	return this._same(DOMMatrix.fromMatrix(o).multiply(this));
});
hidden(DOMMatrix.prototype, 'invertSelf', function () {
	return this._same(this.inverse());
});
const matrixPart = (name, i) => get(DOMMatrix.prototype, name, function () {
	return this._at(i);
}, function (v) { this._put(i, v); });
FLAT.forEach((k, i) => matrixPart('abcdef'[i], k));
for (let i = 0; i < 16; i++)
	matrixPart('m' + ((i >> 2) + 1) + (i % 4 + 1), i);

// What makes a path is the same for a Path2D, which keeps it for later.
const PATHS = {
	closePath() { this[C2](6); },
	moveTo(x, y) { this[C2](7, x, y); },
	lineTo(x, y) { this[C2](8, x, y); },
	quadraticCurveTo(a, b, x, y) { this[C2](9, a, b, x, y); },
	bezierCurveTo(a, b, c, d, x, y) { this[C2](10, a, b, c, d, x, y); },
	arc(x, y, r, from, to, back = false) {
		if (r < 0)
			throw new DOMException('The radius provided is negative.',
				'IndexSizeError');
		this[C2](11, x, y, r, from, to, !!back);
	},
	arcTo(a, b, c, d, r) {
		if (r < 0)
			throw new DOMException('The radius provided is negative.',
				'IndexSizeError');
		this[C2](12, a, b, c, d, r);
	},
	ellipse(x, y, rx, ry, turn, from, to, back = false) {
		if (rx < 0 || ry < 0)
			throw new DOMException('The radius provided is negative.',
				'IndexSizeError');
		this[C2](13, x, y, rx, ry, turn, from, to, !!back);
	},
	rect(x, y, w, h) { this[C2](14, x, y, w, h); },
	roundRect(x, y, w, h, r = 0) {
		const v = (isArray(r) ? r : [r]).map(k => typeof k === 'object' ?
			k.x : +k);
		if (v.some(k => k < 0))
			throw new RangeError('A radius is negative.');
		this[C2](15, x, y, w, h, v[0], v[1] ?? v[0], v[2] ?? v[0], v[
			3] ?? v[1] ?? v[0]);
	},
};
// The d of an SVG path
function pathSteps(d, to) {
	const word = /([a-z])|[-+]?(?:\d+\.?\d*|\.\d+)(?:e[-+]?\d+)?/gi;
	const all = d.match(word) ?? [];
	let i = 0, k = '', x = 0, y = 0, sx = 0, sy = 0, cx = 0, cy = 0, was = '';
	const LONG = { m: 2, l: 2, h: 1, v: 1, c: 6, s: 4, q: 4, t: 2, a: 7,
		z: 0 };
	while (i < all.length) {
		if (/^[a-z]$/i.test(all[i]))
			k = all[i++];
		else if (!k || k === 'z' || k === 'Z')
			return;
		const low = k.toLowerCase(), n = LONG[low];
		if (n === undefined)
			return;
		const v = [];
		while (v.length < n) {
			let s = all[i++];
			if (s === undefined || /^[a-z]$/i.test(s))
				return;
			// The flags of an arc can stick together: "01.5"
			if (low === 'a' && (v.length === 3 || v.length === 4) &&
				s.length > 1) {
				all[--i] = s.slice(1);
				s = s[0];
			}
			v.push(+s);
		}
		if (k === low && low !== 'z')
			for (let j = 0; j < n; j++)
				if (low === 'v' || (low === 'a' ? j === 6 : j %
					2 === 1))
					v[j] += y;
				else if (low !== 'a' || j === 5)
					v[j] += x;
		const [ox, oy] = [x, y];
		switch (low) {
		case 'm':
			to.moveTo(x = sx = v[0], y = sy = v[1]);
			k = k === 'm' ? 'l' : 'L';
			break;
		case 'l': to.lineTo(x = v[0], y = v[1]); break;
		case 'h': to.lineTo(x = v[0], y); break;
		case 'v': to.lineTo(x, y = v[0]); break;
		case 's':
			v.unshift(...'cs'.includes(was || '-') ? [2 * x - cx, 2 *
				y - cy] : [x, y]);
			// fall through
		case 'c':
			[cx, cy, x, y] = v.slice(2);
			to.bezierCurveTo(...v);
			break;
		case 't':
			v.unshift(...'qt'.includes(was || '-') ? [2 * x - cx, 2 *
				y - cy] : [x, y]);
			// fall through
		case 'q':
			[cx, cy, x, y] = v;
			to.quadraticCurveTo(...v);
			break;
		case 'a': {
			let [rx, ry, turn, large, sweep] = v;
			[x, y] = v.slice(5);
			rx = Math.abs(rx);
			ry = Math.abs(ry);
			if (ox === x && oy === y)
				break;
			if (!rx || !ry) {
				to.lineTo(x, y);
				break;
			}
			turn *= Math.PI / 180;
			const c = Math.cos(turn), s = Math.sin(turn);
			const px = c * (ox - x) / 2 + s * (oy - y) / 2, py = -s *
				(ox - x) / 2 + c * (oy - y) / 2;
			const by = Math.sqrt(Math.max(px * px / rx / rx + py *
				py / ry / ry, 1));
			rx *= by;
			ry *= by;
			const f = (large === sweep ? -1 : 1) * Math.sqrt(Math
				.max(0, (rx * rx * ry * ry - rx * rx * py * py -
				ry * ry * px * px) / (rx * rx * py * py + ry *
				ry * px * px)));
			const mx = f * rx * py / ry, my = -f * ry * px / rx;
			const a = Math.atan2((py - my) / ry, (px - mx) / rx),
				b = Math.atan2((-py - my) / ry, (-px - mx) / rx);
			to.ellipse(c * mx - s * my + (ox + x) / 2, s * mx + c *
				my + (oy + y) / 2, rx, ry, turn, a, b, !sweep);
			break;
		}
		case 'z':
			to.closePath();
			x = sx;
			y = sy;
		}
		was = low;
	}
}
class Path2D {
	#all = [];
	constructor(from) {
		if (from instanceof Path2D)
			this.#all = [...from.#all];
		else if (from !== undefined)
			pathSteps(text(from), this);
	}
	[C2](...a) { this.#all.push(a); }
	addPath(p, m) {
		if (!m) {
			this.#all.push(...p.#all);
			return;
		}
		const all = DOMMatrix.fromMatrix(m)._all;
		this.#all.push([0], [3, ...all], ...p.#all, [-1]);
	}
	_do(f) { this.#all.forEach(a => f(a)); }
}
class CanvasGradient {
	constructor(key, kind, at) {
		closed(key);
		hidden(this, KEEP, { kind, at, stops: [], turn: 0 });
	}
	addColorStop(at, color) {
		at = +at;
		if (!(at >= 0 && at <= 1))
			throw new DOMException('The offset has to be from 0 to 1.',
				'IndexSizeError');
		if (!CSS.supports('color', text(color)))
			throw new DOMException(`'${color}' isn't a color.`,
				'SyntaxError');
		const s = this[KEEP].stops;
		let i = s.length;
		while (i > 0 && s[i - 2] > at)
			i -= 2;
		s.splice(i, 0, at, text(color));
		this[KEEP].turn++;
	}
}
class CanvasPattern {
	constructor(key, from, how) {
		closed(key);
		hidden(this, KEEP, { from, how, m: [], turn: 0 });
	}
	setTransform(m) {
		this[KEEP].m = DOMMatrix.fromMatrix(m)._all;
		this[KEEP].turn++;
	}
}
class TextMetrics { constructor(key, v) { closed(key); assign(this, v); } }
class ImageData {
	constructor(a, b, c) {
		const own = typeof a === 'object';
		const w = (own ? b : a) >>> 0;
		const h = own ? (c ?? a.length / 4 / w) >>> 0 : b >>> 0;
		if (!w || !h)
			throw new DOMException('It has no size.',
				'IndexSizeError');
		if (own && a.length !== w * h * 4)
			throw new DOMException(
				"The size doesn't fit what's in it.",
				'InvalidStateError');
		defineProperties(this, { width: { value: w, enumerable: true },
			height: { value: h, enumerable: true }, colorSpace: {
			value: 'srgb' }, data: { value: own ? a : new
			Uint8ClampedArray(w * h * 4), enumerable: true } });
	}
}
const canvasSource = o => o?.[C2]?.el ?? o;
const NUMBERS = { globalAlpha: [0, 1, v => v >= 0 && v <= 1], lineWidth: [1, 1,
	v => v > 0 && v < Infinity], miterLimit: [2, 10, v => v > 0 && v <
	Infinity], lineDashOffset: [3, 0, isFinite], shadowBlur: [4, 0, v => v
	>= 0 && v < Infinity], shadowOffsetX: [5, 0, isFinite], shadowOffsetY: [
	6, 0, isFinite], imageSmoothingEnabled: [10, true, () => true] };
const WORDS = { lineCap: [7, CAPS], lineJoin: [8, JOINS],
	globalCompositeOperation: [9, MIXES], textAlign: [11, ALIGNS],
	textBaseline: [12, BASES] };
class CanvasRenderingContext2D {
	#at;
	#now;
	#all = [];
	#m;
	constructor(key, el, face) {
		closed(key);
		this.#at = $.canvas(el);
		defineProperty(this, 'canvas', { value: face, enumerable: true });
		this._first();
	}
	_first() {
		const s = this.#now = { fillStyle: '#000000', strokeStyle:
			'#000000', shadowColor: 'rgba(0, 0, 0, 0)', font:
			'10px sans-serif', dash: [], filter: 'none', direction:
			'inherit', letterSpacing: '0px', wordSpacing: '0px',
			fontKerning: 'auto', imageSmoothingQuality: 'low',
			textRendering: 'auto', fillTurn: 0, strokeTurn: 0 };
		for (const k in NUMBERS)
			s[k] = NUMBERS[k][1];
		for (const k in WORDS)
			s[k] = WORDS[k][1][0];
		this.#all = [];
		this.#m = new DOMMatrix();
	}
	[C2](...a) { return $.draw(this.#at, ...a); }
	get _get() { return this.#now; }
	_set(k, v) {
		const n = NUMBERS[k], w = WORDS[k];
		if (n) {
			v = typeof n[1] === 'boolean' ? !!v : +v;
			if (!n[2](v))
				return;
			this[C2](24, n[0], v);
		} else {
			v = w[1].indexOf(text(v));
			if (v < 0)
				return;
			this[C2](24, w[0], v);
			v = w[1][v];
		}
		this.#now[k] = v;
	}
	// A gradient or pattern can still change after it was chosen.
	#fresh(k) {
		const p = this.#now[k + 'Style'];
		if (typeof p === 'string' || this.#now[k + 'Turn'] ===
			p[KEEP].turn + 1)
			return;
		const w = p[KEEP];
		this.#now[k + 'Turn'] = w.turn + 1;
		if (p instanceof CanvasGradient)
			$.blend(this.#at, k[0], w.kind, w.at, w.stops);
		else
			$.pattern(this.#at, k[0], w.from, w.how === 'repeat' ||
				w.how === 'repeat-x', w.how === 'repeat' ||
				w.how === 'repeat-y', w.m);
	}
	#style(k, v) {
		if (v instanceof CanvasGradient || v instanceof CanvasPattern) {
			this.#now[k + 'Style'] = v;
			this.#now[k + 'Turn'] = 0;
			return;
		}
		v = $.paint(this.#at, k[0], text(v));
		if (v !== null)
			this.#now[k + 'Style'] = v;
	}
	get fillStyle() { return this.#now.fillStyle; }
	set fillStyle(v) { if (v !== this.#now.fillStyle || typeof v !== 'string')
		this.#style('fill', v); }
	get strokeStyle() { return this.#now.strokeStyle; }
	set strokeStyle(v) { this.#style('stroke', v); }
	get shadowColor() { return this.#now.shadowColor; }
	set shadowColor(v) {
		v = $.paint(this.#at, 'h', text(v));
		if (v !== null)
			this.#now.shadowColor = v;
	}
	get font() { return this.#now.font; }
	set font(v) {
		if (v !== this.#now.font && $.font(this.#at, text(v)))
			this.#now.font = text(v).trim();
	}
	save() { this[C2](0); this.#all.push([{ ...this.#now }, this.#m]); }
	restore() {
		if (!this.#all.length)
			return;
		this[C2](1);
		[this.#now, this.#m] = this.#all.pop();
	}
	reset() { this._first(); this[C2](4); }
	isContextLost() { return false; }
	getContextAttributes() { return { alpha: true, colorSpace: 'srgb',
		desynchronized: false, willReadFrequently: false }; }
	#turn(m) {
		if (m._all.every(isFinite)) {
			this.#m = m;
			this[C2](2, ...m._all);
		}
	}
	setTransform(a, b, c, d, e, f) {
		this.#turn(a === undefined || typeof a === 'object' ? DOMMatrix
			.fromMatrix(a ?? {}) : new DOMMatrix([a, b, c, d, e, f]));
	}
	getTransform() { return new DOMMatrix(this.#m._all); }
	resetTransform() { this.#turn(new DOMMatrix()); }
	transform(a, b, c, d, e, f) { this.#turn(this.#m.multiply({ a, b, c, d,
		e, f })); }
	translate(x, y) { this.#turn(this.#m.multiply({ e: +x, f: +y })); }
	scale(x, y) { this.#turn(this.#m.multiply({ a: +x, d: +y })); }
	rotate(r) {
		const c = Math.cos(r), s = Math.sin(r);
		this.#turn(this.#m.multiply({ a: c, b: s, c: -s, d: c }));
	}
	beginPath() { this[C2](5); }
	// With a Path2D: the path that's there is put away for a moment.
	#path(p) {
		const was = this.#m, all = [];
		this[C2](26);
		p._do(a => {
			if (a[0] === 0)
				all.push(this.#m);
			else if (a[0] === -1)
				this.#turn(all.pop());
			else if (a[0] === 3)
				this.#turn(this.#m.multiply(new DOMMatrix(a
					.slice(1))));
			else
				$.draw(this.#at, ...a);
		});
		this.#m = was;
	}
	#shape(a, b) {
		if (!(a instanceof Path2D))
			return [a === 'evenodd', false];
		this.#path(a);
		return [b === 'evenodd', true];
	}
	fill(a, b) {
		const [odd, own] = this.#shape(a, b);
		this.#fresh('fill');
		this[C2](16, odd);
		if (own)
			this.#back();
	}
	stroke(a) {
		const [, own] = this.#shape(a);
		this.#fresh('stroke');
		this[C2](17);
		if (own)
			this.#back();
	}
	clip(a, b) {
		const [odd, own] = this.#shape(a, b);
		this[C2](18, odd);
		if (own)
			this.#back();
	}
	isPointInPath(a, b, c, d) {
		if (!(a instanceof Path2D))
			return this[C2](22, a, b, c === 'evenodd');
		this.#path(a);
		const r = this[C2](22, b, c, d === 'evenodd');
		this.#back();
		return r;
	}
	isPointInStroke(a, b, c) {
		if (!(a instanceof Path2D))
			return this[C2](23, a, b);
		this.#path(a);
		const r = this[C2](23, b, c);
		this.#back();
		return r;
	}
	#back() { this[C2](27); }
	fillRect(x, y, w, h) { this.#fresh('fill'); this[C2](19, x, y, w, h); }
	strokeRect(x, y, w, h) { this.#fresh('stroke'); this[C2](20, x, y, w,
		h); }
	clearRect(x, y, w, h) { this[C2](21, x, y, w, h); }
	setLineDash(v) {
		v = list(v, Number);
		if (v.some(x => !(x >= 0 && x < Infinity)))
			return;
		this.#now.dash = v.length % 2 ? [...v, ...v] : v;
		this[C2](25, ...this.#now.dash);
	}
	getLineDash() { return [...this.#now.dash]; }
	createLinearGradient(...v) { return new CanvasGradient(TRUSTED, 0, v
		.slice(0, 4).map(finite)); }
	createRadialGradient(...v) {
		v = v.slice(0, 6).map(finite);
		if (v[2] < 0 || v[5] < 0)
			throw new DOMException('The radius provided is negative.',
				'IndexSizeError');
		return new CanvasGradient(TRUSTED, 1, v);
	}
	createConicGradient(...v) { return new CanvasGradient(TRUSTED, 2, v
		.slice(0, 3).map(finite)); }
	createPattern(from, how) {
		how = text(how || 'repeat');
		if (!['repeat', 'repeat-x', 'repeat-y', 'no-repeat'].includes(
			how))
			throw new DOMException(`'${how}' isn't a way to repeat.`,
				'SyntaxError');
		return new CanvasPattern(TRUSTED, canvasSource(from), how);
	}
	#text(k, s, x, y, most) {
		s = text(s).replace(/[\t\n\f\r]/g, ' ');
		this.#fresh(k);
		$.text(this.#at, s, x, y, most === undefined ? -1 : most > 0 ?
			most : 0, k === 'stroke');
	}
	fillText(s, x, y, most) { this.#text('fill', s, x, y, most); }
	strokeText(s, x, y, most) { this.#text('stroke', s, x, y, most); }
	measureText(s) {
		const [w, size, x, y] = $.measure(this.#at, text(s));
		return new TextMetrics(TRUSTED, { width: w,
			actualBoundingBoxLeft: -x, actualBoundingBoxRight: w +
			x, fontBoundingBoxAscent: size * .9 - y,
			fontBoundingBoxDescent: size * .21 + y,
			actualBoundingBoxAscent: size * .75 - y,
			actualBoundingBoxDescent: y, emHeightAscent: size * .8 -
			y, emHeightDescent: size * .2 + y, hangingBaseline: size
			* .75 - y, alphabeticBaseline: -y, ideographicBaseline:
			-size * .21 - y });
	}
	drawImage(from, ...v) {
		from = canvasSource(from);
		if (from?.localName === 'img' && !$.picture(from)[2])
			return;
		if (from?.localName === 'video' && from.readyState < 2)
			return;
		if (![2, 4, 8].includes(v.length))
			throw new TypeError(
				'It needs 3, 5 or 9 arguments.');
		if (v.length === 8) {
			$.image(this.#at, from, ...v);
			return;
		}
		const size = from?.localName === 'canvas' ? [from.width, from
			.height] : from?.localName === 'video' ? [from
			.videoWidth, from.videoHeight] : from?.nodeType === 1 ? $.picture(from) : [0,
			0];
		$.image(this.#at, from, 0, 0, -1, -1, v[0], v[1], v[2] ?? size[
			0], v[3] ?? size[1]);
	}
	createImageData(a, b) {
		return typeof a === 'object' ? new ImageData(a.width, a.height) :
			new ImageData(Math.abs(a), Math.abs(b));
	}
	getImageData(x, y, w, h) {
		[x, y, w, h] = [x, y, w, h].map(Math.trunc);
		if (!w || !h)
			throw new DOMException('It has no size.',
				'IndexSizeError');
		if (w < 0)
			[x, w] = [x + w, -w];
		if (h < 0)
			[y, h] = [y + h, -h];
		const all = $.see(this.#at, x, y, w, h);
		if (!all)
			foreign();
		return new ImageData(all, w, h);
	}
	putImageData(d, x, y, dx = 0, dy = 0, dw = d.width, dh = d.height) {
		if (dw < 0)
			[dx, dw] = [dx + dw, -dw];
		if (dh < 0)
			[dy, dh] = [dy + dh, -dh];
		$.pixels(this.#at, d.data, d.width, d.height, Math.trunc(x),
			Math.trunc(y), dx, dy, dw, dh);
	}
	drawFocusIfNeeded() {}
}
class OffscreenCanvasRenderingContext2D extends CanvasRenderingContext2D {}
const finite = v => {
	v = +v;
	if (!isFinite(v))
		throw new TypeError("The value provided isn't finite.");
	return v;
};
function foreign() {
	throw new DOMException("There's something from another site in this " +
		'canvas.', 'SecurityError');
}
for (const k of [...Object.keys(NUMBERS), ...Object.keys(WORDS)])
	get(CanvasRenderingContext2D.prototype, k, function () {
		return this._get[k];
	}, function (v) { this._set(k, v); });
for (const k of ['filter', 'direction', 'letterSpacing', 'wordSpacing',
	'fontKerning', 'imageSmoothingQuality', 'textRendering'])
	get(CanvasRenderingContext2D.prototype, k, function () {
		return this._get[k];
	}, function (v) { this._get[k] = text(v); });
for (const k in PATHS)
	for (const c of [CanvasRenderingContext2D, Path2D])
		hidden(c.prototype, k, PATHS[k]);

function canvasContext(el, kind, face) {
	const keep = el[C2] ??= { el, ctx: null };
	if (kind !== '2d')
		return null;
	return keep.ctx ??= new (face === el ? CanvasRenderingContext2D :
		OffscreenCanvasRenderingContext2D)(TRUSTED, el, face);
}
function canvasFile(el) {
	const b = $.png($.canvas(el));
	if (b === null)
		foreign();
	return b;
}
const Canvas = element('HTMLCanvasElement', 'canvas', HTMLElement, {
	getContext(kind) { return canvasContext(this, text(kind), this); },
	toDataURL() {
		const b = canvasFile(this);
		if (!b)
			return 'data:,';
		let s = '';
		for (let i = 0; i < b.length; i += 6000)
			s += btoa(String.fromCharCode(...b.subarray(i, i +
				6000)));
		return 'data:image/png;base64,' + s;
	},
	toBlob(f) {
		const b = canvasFile(this);
		later(() => f(b ? new Blob([b], { type: 'image/png' }) : null));
	},
	transferControlToOffscreen() { return new OffscreenCanvas(this); },
	captureStream() { throw new DOMException('It has no streams.',
		'NotSupportedError'); },
});
for (const [k, usual] of [['width', 300], ['height', 150]])
	get(Canvas.prototype, k, function () {
		const v = this.getAttribute(k);
		return /^\s*\+?\d/.test(v ?? '') ? parseInt(v) : usual;
	}, function (v) {
		this.setAttribute(k, v >>> 0);
		this[C2]?.ctx?.reset();
	});
class OffscreenCanvas extends EventTarget {
	constructor(w, h) {
		super();
		let el = w;
		if (typeof w !== 'object') {
			el = document.createElement('canvas');
			el.width = w;
			el.height = h;
		}
		hidden(this, C2, el[C2] ??= { el, ctx: null });
	}
	get width() { return this[C2].el.width; }
	set width(v) { this[C2].el.width = v; }
	get height() { return this[C2].el.height; }
	set height(v) { this[C2].el.height = v; }
	getContext(kind) { return canvasContext(this[C2].el, text(kind), this); }
	convertToBlob() {
		return new Promise(ok => this[C2].el.toBlob(ok));
	}
	transferToImageBitmap() {
		const b = bitmap(this[C2].el, this.width, this.height);
		this[C2].el.width = this.width;
		return b;
	}
}
class ImageBitmap {
	constructor(key, el) { closed(key); hidden(this, C2, { el }); }
	get width() { return this[C2].el?.width ?? 0; }
	get height() { return this[C2].el?.height ?? 0; }
	close() { this[C2].el = null; }
}
function bitmap(from, w, h, ...cut) {
	const el = document.createElement('canvas');
	[el.width, el.height] = cut.length ? cut.slice(2).map(Math.abs) : [w, h];
	const c = el.getContext('2d');
	if (from instanceof ImageData)
		c.putImageData(from, -(cut[0] ?? 0), -(cut[1] ?? 0));
	else
		c.drawImage(from, -(cut[0] ?? 0), -(cut[1] ?? 0));
	return new ImageBitmap(TRUSTED, el);
}
hidden(window, 'createImageBitmap', async (from, ...cut) => {
	cut = typeof cut[0] === 'number' ? cut.slice(0, 4) : [];
	if (from instanceof Blob) {
		const i = new Image(), url = URL.createObjectURL(from);
		await new Promise((ok, no) => {
			i.onload = ok;
			i.onerror = () => no(new DOMException(
				'The source image could not be decoded.',
				'InvalidStateError'));
			i.src = url;
		});
		URL.revokeObjectURL(url);
		from = i;
	}
	return bitmap(from, from.naturalWidth ?? from.videoWidth ?? from.width, from
		.naturalHeight ?? from.videoHeight ?? from.height, ...cut);
});

give(DOMMatrix, Path2D, CanvasGradient, CanvasPattern, TextMetrics, ImageData,
	CanvasRenderingContext2D, OffscreenCanvasRenderingContext2D,
	OffscreenCanvas, ImageBitmap);

// ---- Forms ----

class ValidityState {
	constructor(key, all) { closed(key); assign(this, all); }
}
function validity(el) {
	const v = {}, value = text(el.value ?? ''), type = el.type;
	const own = el[KEEP]?.wrong ?? '';
	v.customError = own !== '';
	v.valueMissing = el.hasAttribute('required') && (type === 'checkbox' ?
		!el.checked : type === 'radio' ? !radios(el).some(r =>
		r.checked) : value === '');
	v.typeMismatch = value !== '' && (type === 'email' ?
		!/^[^\s@]+@[^\s@]+$/.test(value) : type === 'url' ? !split(
		value) : false);
	const p = el.getAttribute('pattern');
	v.patternMismatch = false;
	if (p !== null && value !== '' && el.localName === 'input')
		try {
			v.patternMismatch = !new RegExp(`^(?:${p})$`, 'v')
				.test(value);
		} catch { /* It's not a pattern then. */ }
	const most = parseInt(el.getAttribute('maxlength')), least =
		parseInt(el.getAttribute('minlength'));
	v.tooLong = most >= 0 && !!el[KEEP]?.typed && value.length > most;
	v.tooShort = least >= 0 && value !== '' && value.length < least;
	const n = parseFloat(value), min = parseFloat(el.getAttribute('min')),
		max = parseFloat(el.getAttribute('max')), isN = type ===
		'number' || type === 'range';
	v.badInput = type === 'number' && value !== '' && isNaN(+value);
	v.rangeUnderflow = isN && n < min;
	v.rangeOverflow = isN && n > max;
	const by = parseFloat(el.getAttribute('step') ?? 1);
	v.stepMismatch = type === 'number' && by > 0 && el.getAttribute(
		'step') !== 'any' && value !== '' && !v.badInput && (q =>
		Math.abs(q - Math.round(q)) > 1e-6)((n - (min || 0)) / by);
	v.valid = !Object.values(v).includes(true);
	return new ValidityState(TRUSTED, v);
}
const radios = el => {
	const f = el.form ?? document;
	return list(f.querySelectorAll('input[type=radio]')).filter(r =>
		r.name === el.name && r.form === el.form);
};
const why = v => v.valid ? '' : v.valueMissing ? 'Please fill out this ' +
	'field.' : v.typeMismatch ? 'Please enter a valid address.' :
	v.patternMismatch ? 'Please match the requested format.' : v.tooShort ?
	'Please use more characters.' : v.tooLong ? 'Please use fewer ' +
	'characters.' : v.rangeUnderflow ? 'The value is too small.' :
	v.rangeOverflow ? 'The value is too large.' : v.badInput ?
	'Please enter a number.' : 'Please enter a valid value.';
const fields = {
	get form() { return $.form(this); },
	get labels() {
		const all = this.id ? list(document.querySelectorAll('label'))
			.filter(l => l.htmlFor === this.id) : [];
		const l = this.closest('label');
		if (l && !all.includes(l) && !l.hasAttribute('for'))
			all.push(l);
		return all;
	},
	get willValidate() {
		return !this.matches(':disabled') && !['hidden', 'button',
			'reset'].includes(this.type) &&
			!this.hasAttribute('readonly');
	},
	get validity() { return validity(this); },
	get validationMessage() {
		return this[KEEP]?.wrong || (this.willValidate ? why(validity(
			this)) : '');
	},
	setCustomValidity(s) {
		kept(this, 'wrong', () => '');
		this[KEEP].wrong = text(s);
	},
	checkValidity() {
		if (!this.willValidate || validity(this).valid)
			return true;
		dispatch(this, new Event('invalid', { cancelable: true }), true);
		return false;
	},
	reportValidity() {
		if (this.checkValidity())
			return true;
		this.focus();
		return false;
	},
};
const Input = element('HTMLInputElement', 'input', HTMLElement, {
	...{}, // so that fields' getters aren't called here
	get value() {
		const t = this.type;
		if (t === 'file')
			return '';
		if (/^(submit|button|reset|image|hidden)$/.test(t))
			return this.getAttribute('value') ?? '';
		return $.field(this, 0);
	},
	set value(v) {
		v = v === null ? '' : text(v);
		if (/^(submit|button|reset|image|hidden|checkbox|radio)$/.test(
			this.type))
			this.setAttribute('value', v);
		else if (this.type !== 'file')
			$.setField(this, 0, this.type === 'number' && v !== ''
				&& isNaN(+v) ? '' : v.replace(/[\r\n]/g, ''));
	},
	get checked() { return $.field(this, 1); },
	set checked(v) { $.setField(this, 1, !!v); },
	get type() {
		const t = this.getAttribute('type')?.toLowerCase();
		return types.has(t) ? t : 'text';
	},
	set type(v) { this.setAttribute('type', v); },
	get valueAsNumber() {
		const t = this.type;
		return t === 'number' || t === 'range' ? parseFloat(this
			.value) : t === 'date' ? Date.parse(this.value) : NaN;
	},
	set valueAsNumber(v) { this.value = isNaN(v) ? '' : v; },
	get valueAsDate() {
		const t = Date.parse(this.value);
		return isNaN(t) ? null : new Date(t);
	},
	set valueAsDate(d) { this.value = d ? d.toISOString().slice(0, 10) :
		''; },
	get files() {
		return this.type === 'file' ? kept(this, 'files', () =>
			new FileList(TRUSTED)) : null;
	},
	set files(v) {},
	get list() {
		return document.getElementById(this.getAttribute('list') ?? '');
	},
	get indeterminate() { return !!this[KEEP]?.mixed; },
	set indeterminate(v) { kept(this, 'mixed', () => false);
		this[KEEP].mixed = !!v; },
	stepUp(n = 1) {
		const by = parseFloat(this.getAttribute('step')) || 1;
		this.value = +((parseFloat(this.value) || 0) + n * by)
			.toFixed(10);
	},
	stepDown(n = 1) { this.stepUp(-n); },
	showPicker() { this.focus(); },
});
const types = new Set(['text', 'button', 'checkbox', 'color', 'date',
	'datetime-local', 'email', 'file', 'hidden', 'image', 'month',
	'number', 'password', 'radio', 'range', 'reset', 'search', 'submit',
	'tel', 'time', 'url', 'week']);
mix(Input, fields);
string(Input, 'name placeholder autocomplete accept alt min max step ' +
	'pattern defaultValue dirName formTarget formMethod formEnctype');
address(Input, 'src formAction');
boolean(Input, 'disabled readOnly required multiple formNoValidate');
number(Input, 'width height'); number(Input, 'size', 20);
number(Input, 'maxLength minLength', -1);
get(Input.prototype, 'defaultChecked', function () {
	return this.hasAttribute('checked'); }, function (v) {
	this.toggleAttribute('checked', !!v); });
const Area2 = element('HTMLTextAreaElement', 'textarea', HTMLElement, {
	get value() { return $.field(this, 0); },
	set value(v) { $.setField(this, 0, v === null ? '' : text(v)
		.replace(/\r\n?/g, '\n')); },
	get defaultValue() { return this.textContent; },
	set defaultValue(v) { this.textContent = v; },
	get type() { return 'textarea'; },
	get textLength() { return this.value.length; },
});
mix(Area2, fields);
string(Area2, 'name placeholder autocomplete wrap dirName');
boolean(Area2, 'disabled readOnly required');
number(Area2, 'rows', 2); number(Area2, 'cols', 20);
number(Area2, 'maxLength minLength', -1);
const selecting = {
	get selectionStart() { return $.field(this, 3); },
	set selectionStart(v) { $.setField(this, 3, v, Math.max(v,
		this.selectionEnd)); },
	get selectionEnd() { return $.field(this, 4); },
	set selectionEnd(v) { $.setField(this, 3, Math.min(v,
		this.selectionStart), v); },
	get selectionDirection() { return 'none'; },
	set selectionDirection(v) {},
	setSelectionRange(a, b) { $.setField(this, 3, a, b); },
	select() {
		$.setField(this, 3, 0, this.value.length);
		dispatch(this, new Event('select', { bubbles: true }), true);
	},
	setRangeText(s, a = this.selectionStart, b = this.selectionEnd) {
		const v = this.value;
		this.value = v.slice(0, a) + s + v.slice(b);
		$.setField(this, 3, a + text(s).length, a + text(s).length);
	},
};
mix(Input, selecting);
mix(Area2, selecting);

class HTMLOptionsCollection {
	get selectedIndex() { return this[KEEP].selectedIndex; }
	set selectedIndex(v) { this[KEEP].selectedIndex = v; }
	add(o, before) { this[KEEP].add(o, before); }
	remove(i) { this[i]?.remove(); }
}
const Select = element('HTMLSelectElement', 'select', HTMLElement, {
	get options() {
		return kept(this, 'options', () => {
			const l = $.list(this, 'options');
			setPrototypeOf(l, HTMLOptionsCollection.prototype);
			hidden(l, KEEP, this);
			return l;
		});
	},
	get selectedOptions() { return $.list(this, 'picked'); },
	get selectedIndex() { return $.field(this, 2); },
	set selectedIndex(v) { $.setField(this, 2, +v); },
	get value() { return this.selectedOptions[0]?.value ?? ''; },
	set value(v) {
		v = text(v);
		this.selectedIndex = list(this.options).findIndex(o =>
			o.value === v);
	},
	get type() { return this.multiple ? 'select-multiple' : 'select-one'; },
	get length() { return this.options.length; },
	set length(n) {
		while (this.options.length > n)
			this.options[this.options.length - 1].remove();
	},
	item(i) { return this.options[i] ?? null; },
	namedItem(k) { return this.options.namedItem(k); },
	add(o, before) {
		if (typeof before === 'number')
			before = this.options[before];
		(before?.parentNode ?? this).insertBefore(o, before ?? null);
	},
	remove(i) {
		if (arguments.length)
			this.options[i]?.remove();
		else
			Element.prototype.remove.call(this);
	},
	[Symbol.iterator]() { return AP.values.call(this.options); },
	showPicker() { this.focus(); },
});
mix(Select, fields);
string(Select, 'name autocomplete');
boolean(Select, 'disabled required multiple');
number(Select, 'size');
for (let i = 0; i < 64; i++)
	defineProperty(Select.prototype, i, { get() { return this.options[i]; },
		configurable: true });
const Option = element('HTMLOptionElement', 'option', HTMLElement, {
	get text() { return this.textContent.trim().replace(/\s+/g, ' '); },
	set text(v) { this.textContent = v; },
	get value() { return this.getAttribute('value') ?? this.text; },
	set value(v) { this.setAttribute('value', v); },
	get label() { return this.getAttribute('label') ?? this.text; },
	set label(v) { this.setAttribute('label', v); },
	get index() {
		const s = this.closest('select');
		return s ? list(s.options).indexOf(this) : 0;
	},
	get selected() { return $.field(this, 1); },
	set selected(v) { $.setField(this, 1, !!v); },
	get form() { return this.closest('select')?.form ?? null; },
	get defaultSelected() { return this.hasAttribute('selected'); },
	set defaultSelected(v) { this.toggleAttribute('selected', !!v); },
});
boolean(Option, 'disabled');
function NewOption(s = '', value, defaultSelected, selected) {
	const o = document.createElement('option');
	o.textContent = s;
	if (value !== undefined)
		o.setAttribute('value', value);
	o.defaultSelected = !!defaultSelected;
	o.selected = !!selected;
	return o;
}
NewOption.prototype = Option.prototype;
hidden(window, 'Option', NewOption);
hidden(NewOption, 'name', 'Option');
const Group = element('HTMLOptGroupElement', 'optgroup');
string(Group, 'label'); boolean(Group, 'disabled');
const Button = element('HTMLButtonElement', 'button');
mix(Button, fields);
string(Button, 'name value formTarget formMethod formEnctype');
const popTargets = {
	get popoverTargetElement() { return popOf(this); },
	set popoverTargetElement(el) {
		kept(this, 'pops', () => ({})).el = el;
		this.setAttribute('popovertarget', '');
	},
	get popoverTargetAction() {
		const v = this.getAttribute('popovertargetaction')
			?.toLowerCase();
		return v === 'show' || v === 'hide' ? v : 'toggle';
	},
	set popoverTargetAction(v) {
		this.setAttribute('popovertargetaction', v);
	},
};
mix(Button, popTargets, {
	get commandForElement() {
		const id = this.getAttribute('commandfor');
		return kept(this, 'pops', () => ({})).to ?? (id ? rootOf(this)
			.getElementById?.(id) ?? null : null);
	},
	set commandForElement(el) {
		kept(this, 'pops', () => ({})).to = el;
		this.setAttribute('commandfor', '');
	},
	get command() { return this.getAttribute('command') ?? ''; },
	set command(v) { this.setAttribute('command', v); },
});
mix(Input, popTargets);
address(Button, 'formAction');
boolean(Button, 'disabled formNoValidate');
word(Button, 'type', ['submit', 'button', 'reset']);
const Label = element('HTMLLabelElement', 'label', HTMLElement, {
	get control() {
		return this.htmlFor ? document.getElementById(this.htmlFor) :
			this.querySelector('button,input:not([type=hidden]),' +
				'select,textarea,meter,output,progress');
	},
	get form() { return this.control?.form ?? null; },
});
string(Label, 'htmlFor');
const Fieldset = element('HTMLFieldSetElement', 'fieldset', HTMLElement, {
	get elements() { return $.list(this, 'fields'); },
	get type() { return 'fieldset'; } });
mix(Fieldset, fields);
string(Fieldset, 'name'); boolean(Fieldset, 'disabled');
element('HTMLLegendElement', 'legend', HTMLElement, {
	get form() { return $.form(this); } });
const Output = element('HTMLOutputElement', 'output', HTMLElement, {
	get value() { return this.textContent; },
	set value(v) { this.textContent = v; },
	get type() { return 'output'; } });
mix(Output, fields);
string(Output, 'name');
const Progress = element('HTMLProgressElement', 'progress', HTMLElement, {
	get value() { return parseFloat(this.getAttribute('value')) || 0; },
	set value(v) { this.setAttribute('value', +v); },
	get max() { return parseFloat(this.getAttribute('max')) || 1; },
	set max(v) { this.setAttribute('max', +v); },
	get position() {
		return this.hasAttribute('value') ? this.value / this.max : -1;
	} });
const Meter = element('HTMLMeterElement', 'meter');
for (const [k, v] of [['value', 0], ['min', 0], ['max', 1], ['low', 0],
	['high', 1], ['optimum', 0.5]])
	get(Meter.prototype, k, function () {
		const x = parseFloat(this.getAttribute(k));
		return isNaN(x) ? v : x;
	}, function (x) { this.setAttribute(k, +x); });

const Form = element('HTMLFormElement', 'form', HTMLElement, {
	get elements() {
		return kept(this, 'elements', () => {
			const l = $.list(this, 'fields');
			return setPrototypeOf(l,
				HTMLFormControlsCollection.prototype);
		});
	},
	get length() { return this.elements.length; },
	submit() { $.submit(this, null); },
	requestSubmit(button) { submit(this, button ?? null); },
	reset() {
		if (dispatch(this, new Event('reset', { bubbles: true,
			cancelable: true }), true))
			$.reset(this);
	},
	checkValidity() {
		return list(this.elements).map(e => e.checkValidity?.() ??
			true).every(v => v);
	},
	reportValidity() {
		return this.checkValidity() || (list(this.elements).find(e =>
			e.willValidate && !e.validity.valid)?.focus(), false);
	},
	[Symbol.iterator]() { return AP.values.call(this.elements); },
});
string(Form, 'name target acceptCharset autocomplete rel');
boolean(Form, 'noValidate');
word(Form, 'method', ['get', 'post', 'dialog']);
word(Form, 'enctype', ['application/x-www-form-urlencoded',
	'multipart/form-data', 'text/plain']);
get(Form.prototype, 'action', function () {
	const v = this.getAttribute('action');
	return v ? absolute(v) ?? v : $.url(false);
}, function (v) { this.setAttribute('action', v); });
class HTMLFormControlsCollection {}
hidden(window, 'HTMLFormElement', Form);
function submit(form, button) {
	if (!form.noValidate && !button?.formNoValidate &&
		!form.reportValidity())
		return;
	if (!dispatch(form, new SubmitEvent('submit', { bubbles: true,
		cancelable: true, submitter: button }), true))
		return;
	if ((button?.getAttribute('formmethod') ?? form.method) === 'dialog') {
		form.closest('dialog')?.close(button?.value);
		return;
	}
	$.submit(form, button);
}

// A click, and what usually comes with it
function press(el, e, trusted, checked) {
	let f = el;
	while (f && !f.matches?.('input,button,a[href],area[href],label,' +
		'summary,option'))
		f = aboveOf(f);
	const t = f?.localName === 'input' ? f.type : '';
	let undo = null;
	if ((t === 'checkbox' || t === 'radio') && !f.disabled) {
		// It's different already when scripts hear of it.
		const was = f.checked, other = t === 'radio' ? radios(f).find(
			r => r.checked) : null;
		f.checked = t === 'radio' ? true : !was;
		undo = () => {
			if (other)
				other.checked = true;
			else
				f.checked = was;
		};
		if (was === f.checked)
			undo.same = true;
	}
	const ok = dispatch(el, e, trusted, checked);
	if (!f)
		return ok;
	if (!ok) {
		undo?.();
		return false;
	}
	if (f.disabled)
		return false;
	if (undo) {
		if (!undo.same && f.isConnected) {
			dispatch(f, new Event('input', { bubbles: true,
				composed: true }), true);
			dispatch(f, new Event('change', { bubbles: true }),
				true);
		}
		return false;
	}
	const button = f.localName === 'button';
	if (t === 'submit' || t === 'image' || (button && f.type ===
		'submit')) {
		const form = $.form(f);
		if (form)
			submit(form, f);
		else
			popButton(f);
		return false;
	}
	if ((button || t === 'button') && popButton(f))
		return false;
	if (t === 'reset' || (f.localName === 'button' && f.type === 'reset')) {
		$.form(f)?.reset();
		return false;
	}
	if (f.localName === 'label') {
		const c = f.control;
		if (c && !c.contains(el) && !el.closest?.('a[href],button')) {
			if (c.localName === 'input' && /^(checkbox|radio)$/
				.test(c.type))
				c.click();
			else
				c.focus();
		}
		return false;
	}
	if (f.localName === 'summary') {
		const d = f.parentElement;
		if (d?.localName === 'details')
			d.open = !d.open;
		return false;
	}
	if (/^(a|area)$/.test(f.localName) && !trusted)
		$.use(f);
	return true;
}

// ---- Tables ----

const section = {
	get rows() { return $.list(this, 'rows'); },
	insertRow(i = -1) {
		const r = document.createElement('tr'), all = this.rows;
		if (i < -1 || i > all.length)
			fail('IndexSizeError', 'There is no such row.');
		const next = i < 0 ? null : all[i] ?? null;
		(next?.parentNode ?? this).insertBefore(r, next);
		return r;
	},
	deleteRow(i) {
		const all = this.rows;
		all[i < 0 ? all.length - 1 : i]?.remove();
	},
};
element('HTMLTableSectionElement', 'tbody thead tfoot', HTMLElement, section);
const Table = element('HTMLTableElement', 'table', HTMLElement, {
	get tBodies() { return $.list(this, 'bodies'); },
	insertRow(i = -1) {
		if (!this.rows.length && !this.tBodies.length)
			this.createTBody();
		if (i === -1 || i === this.rows.length) {
			const r = document.createElement('tr');
			const last = this.rows[this.rows.length - 1];
			(last?.parentNode ?? this.tBodies[0] ?? this)
				.appendChild(r);
			return r;
		}
		return section.insertRow.call(this, i);
	},
	createTBody() {
		return this.appendChild(document.createElement('tbody'));
	},
});
get(Table.prototype, 'rows', function () { return $.list(this, 'rows'); });
Table.prototype.deleteRow = section.deleteRow;
for (const [k, tag, make2, del] of [['caption', 'caption', 'createCaption',
	'deleteCaption'], ['tHead', 'thead', 'createTHead', 'deleteTHead'],
	['tFoot', 'tfoot', 'createTFoot', 'deleteTFoot']]) {
	const find = t => list(t.children).find(c => c.localName === tag) ??
		null;
	get(Table.prototype, k, function () { return find(this); },
		function (v) {
			find(this)?.remove();
			if (v)
				this.insertBefore(v, tag === 'tfoot' ? null :
					this.firstChild);
		});
	Table.prototype[make2] = function () {
		const c = find(this) ?? document.createElement(tag);
		if (!c.parentNode)
			this.insertBefore(c, tag === 'tfoot' ? null : tag ===
				'caption' ? this.firstChild : this.caption
				?.nextSibling ?? this.firstChild);
		return c;
	};
	Table.prototype[del] = function () { find(this)?.remove(); };
}
string(Table, 'border cellPadding cellSpacing width align');
element('HTMLTableRowElement', 'tr', HTMLElement, {
	get cells() { return $.list(this, 'cells'); },
	get rowIndex() {
		const t = this.closest('table');
		return t ? list(t.rows).indexOf(this) : -1;
	},
	get sectionRowIndex() {
		return list(this.parentNode?.children ?? []).filter(e =>
			e.localName === 'tr').indexOf(this);
	},
	insertCell(i = -1) {
		const c = document.createElement('td');
		this.insertBefore(c, i < 0 ? null : this.cells[i] ?? null);
		return c;
	},
	deleteCell(i) {
		const all = this.cells;
		all[i < 0 ? all.length - 1 : i]?.remove();
	},
});
const Cell = element('HTMLTableCellElement', 'td th', HTMLElement, {
	get cellIndex() {
		return list(this.parentNode?.cells ?? []).indexOf(this);
	} });
number(Cell, 'colSpan rowSpan', 1);
string(Cell, 'headers scope abbr align vAlign');
number(element('HTMLTableColElement', 'col colgroup'), 'span', 1);
element('HTMLTableCaptionElement', 'caption');

// ---- SVG ----

class SVGElement extends Element {
	get style() { return kept(this, 'style', () => $.style(this, false)); }
	set style(v) { this.style.cssText = v; }
	get dataset() { return kept(this, 'dataset', () => dataset(this)); }
	get className() {
		const el = this;
		return { get baseVal() { return el.getAttribute('class') ?? '';
			}, set baseVal(v) { el.setAttribute('class', v); },
			get animVal() { return this.baseVal; } };
	}
	set className(v) { this.setAttribute('class', v); }
	get ownerSVGElement() {
		return this.parentElement?.closest('svg') ?? null;
	}
	get viewportElement() { return this.ownerSVGElement; }
	get tabIndex() { return parseInt(this.getAttribute('tabindex')) || 0; }
	set tabIndex(v) { this.setAttribute('tabindex', v); }
	focus() { $.focus(this); }
	blur() { if ($.focus() === this) $.focus(null); }
}
handlers(SVGElement.prototype, usualEvents);
const svgNumber = (el, k) => {
	const v = el.getAttribute(k) ?? '', n = parseFloat(v) || 0;
	const box = v.endsWith('%') && el.ownerSVGElement?.viewBox.baseVal;
	return box ? n / 100 * (/^(y|cy|y1|y2|height)$/.test(k) ? box.height :
		box.width) : n;
};
const svgLength = (el, k) => ({ get baseVal() {
	return { get value() { return svgNumber(el, k); }, set value(v) {
		el.setAttribute(k, v); }, unitType: 1, get valueInSpecifiedUnits() {
		return this.value; }, get valueAsString() {
		return el.getAttribute(k) ?? '0'; } };
}, get animVal() { return this.baseVal; } });
// Attributes that are lengths, as el.cx.baseVal.value
const lengths = (c, names) => {
	for (const k of names.split(' '))
		Object.defineProperty(c.prototype, k, { configurable: true,
			enumerable: true, get() { return svgLength(this, k); } });
};
const measured = (el, at = 0) => {
	const k = el.cloneNode(true);
	k.removeAttribute('transform');
	return $.svgMeasure('<svg viewBox="0 0 1 1">' + k.outerHTML + '</svg>',
		at);
};
// transform="translate(1 2) rotate(3)"
const turned = el => {
	let m = new DOMMatrix();
	for (const [, how, args] of (el.getAttribute('transform') ?? '')
		.matchAll(/(\w+)\s*\(([^)]*)\)/g)) {
		const v = args.trim().split(/[\s,]+/).map(Number);
		if (how === 'matrix' && v.length === 6)
			m = m.multiply(new DOMMatrix(v));
		else if (how === 'translate')
			m = m.translate(v[0], v[1] ?? 0);
		else if (how === 'scale')
			m = m.scale(v[0], v[1] ?? v[0]);
		else if (how === 'rotate')
			m = m.translate(v[1] ?? 0, v[2] ?? 0).rotate(v[0])
				.translate(-(v[1] ?? 0), -(v[2] ?? 0));
		else if (how === 'skewX' || how === 'skewY')
			m = m[how](v[0]);
	}
	return m;
};
class SVGGraphicsElement extends SVGElement {
	getBBox() {
		if (this.localName === 'svg' && !this.firstElementChild)
			return new DOMRect();
		const b = measured(this);
		return b ? new DOMRect(b[0], b[1], b[2], b[3]) : new DOMRect();
	}
	getCTM() {
		const up = this.parentElement;
		const m = up instanceof SVGGraphicsElement ? up.getCTM() :
			new DOMMatrix();
		return m.multiply(turned(this));
	}
	getScreenCTM() {
		const top = this.localName === 'svg' ? this :
			this.ownerSVGElement;
		if (!top)
			return null;
		const r = top.getBoundingClientRect();
		return new DOMMatrix([1, 0, 0, 1, r.left, r.top]).multiply(
			this.getCTM());
	}
	get transform() {
		const el = this;
		return { get baseVal() {
			const one = { get matrix() { return turned(el); },
				setMatrix(m) { el.setAttribute('transform',
				String(DOMMatrix.fromMatrix(m))); }, type: 1 };
			const n = el.hasAttribute('transform') ? 1 : 0;
			return { numberOfItems: n, length: n, getItem: () =>
				one, consolidate: () => n ? one : null, clear() {
				el.removeAttribute('transform'); } };
		}, get animVal() { return this.baseVal; } };
	}
}
class SVGGeometryElement extends SVGGraphicsElement {
	get pathLength() { return { baseVal: svgNumber(this, 'pathLength') }; }
	getTotalLength() { return measured(this)?.[4] ?? 0; }
	getPointAtLength(at) {
		const v = measured(this, Math.max(Number(at) || 0, 0));
		return new DOMPoint(v?.[5] ?? 0, v?.[6] ?? 0);
	}
}
class SVGSVGElement extends SVGGraphicsElement {
	get width() { return svgSide(this, 2); }
	get height() { return svgSide(this, 3); }
	get viewBox() {
		const [x, y, width, height] = (this.getAttribute('viewBox') ??
			'').split(/[\s,]+/).map(Number);
		return { baseVal: new DOMRect(x || 0, y || 0, width || 0,
			height || 0) };
	}
	// From what's in it to its box on the page
	getCTM() {
		const b = this.viewBox.baseVal, r = $.box(this);
		if (this.ownerSVGElement)
			return super.getCTM();
		if (!b.width || !b.height || !r)
			return new DOMMatrix();
		let x = r[2] / b.width, y = r[3] / b.height;
		if (this.getAttribute('preserveAspectRatio') !== 'none')
			x = y = Math.min(x, y);
		return new DOMMatrix([x, 0, 0, y, (r[2] - b.width * x) / 2 -
			b.x * x, (r[3] - b.height * y) / 2 - b.y * y]);
	}
	createSVGPoint() { return new DOMPoint(); }
	createSVGRect() { return new DOMRect(); }
	createSVGMatrix() { return new DOMMatrix(); }
	createSVGNumber() { return { value: 0 }; }
	createSVGTransform() { return { matrix: new DOMMatrix(), type: 1,
		setMatrix(m) { this.matrix = m; } }; }
	getElementById(id) { return this.querySelector('#' + escape(id)); }
	pauseAnimations() {} unpauseAnimations() {}
	animationsPaused() { return false; }
	getCurrentTime() { return performance.now() / 1000; }
	setCurrentTime() {}
}
const svgSide = (el, i) => ({ baseVal: { get value() {
	return $.box(el)?.[i] ?? 0; } } });
class SVGTextContentElement extends SVGGraphicsElement {
	getComputedTextLength() { return measured(this)?.[4] ?? 0; }
	getNumberOfChars() { return this.textContent.length; }
	getSubStringLength(from, n) {
		return this.getComputedTextLength() * n / (this.textContent
			.length || 1);
	}
}
class SVGTextPositioningElement extends SVGTextContentElement {}
class SVGGradientElement extends SVGElement {}
class SVGAnimationElement extends SVGElement {
	beginElement() {} endElement() {} beginElementAt() {} endElementAt() {}
}
const svg = {}, svgKinds = {};
for (const [up, names] of [
	[SVGGraphicsElement, 'A G Defs Symbol Use Image Switch ForeignObject'],
	[SVGGeometryElement, 'Path Rect Circle Ellipse Line Polyline Polygon'],
	[SVGTextPositioningElement, 'Text TSpan'],
	[SVGTextContentElement, 'TextPath'],
	[SVGGradientElement, 'LinearGradient RadialGradient'],
	[SVGAnimationElement, 'Animate AnimateTransform AnimateMotion Set'],
	[SVGElement, 'Stop ClipPath Mask Marker Pattern Filter Title Desc ' +
		'Metadata Style Script View MPath FEBlend FEColorMatrix ' +
		'FEComposite FEFlood FEGaussianBlur FEMerge FEMergeNode ' +
		'FEOffset FEDropShadow FETurbulence FEDisplacementMap FEImage']])
	for (const k of names.split(' ')) {
		const name = `SVG${k}Element`;
		const tag = /^FE/.test(k) ? 'fe' + k.slice(2) : k === 'TSpan' ?
			'tspan' : k === 'MPath' ? 'mpath' : k[0].toLowerCase() +
			k.slice(1);
		svg[k] = { [name]: class extends up {} }[name];
		svgKinds[tag] = svg[k].prototype;
	}
lengths(svg.Circle, 'cx cy r');
lengths(svg.Ellipse, 'cx cy rx ry');
lengths(svg.Rect, 'x y width height rx ry');
lengths(svg.Line, 'x1 y1 x2 y2');
lengths(svg.Image, 'x y width height');
lengths(svg.Use, 'x y width height');
lengths(svg.ForeignObject, 'x y width height');
for (const c of [svg.A, svg.Use, svg.Image, svg.LinearGradient,
	svg.RadialGradient, svg.Pattern, svg.TextPath, svg.Script])
	Object.defineProperty(c.prototype, 'href', { configurable: true,
		enumerable: true, get() {
		const el = this, has = () => el.hasAttribute('href') ? 'href' :
			'xlink:href';
		return { get baseVal() { return el.getAttribute(has()) ?? ''; },
			set baseVal(v) { el.setAttribute(has(), v); },
			get animVal() { return this.baseVal; } };
	} });

// ---- Lists ----

class NodeList {
	constructor(key) { closed(key); }
	item(i) { return this[i] ?? null; }
}
class RadioNodeList extends NodeList {
	get value() {
		return list(this).find(e => e.type === 'radio' && e.checked)
			?.value ?? '';
	}
	set value(v) {
		const e = list(this).find(e => e.type === 'radio' && e.value ===
			text(v));
		if (e)
			e.checked = true;
	}
}
class HTMLCollection {
	constructor(key) { closed(key); }
	item(i) { return this[i] ?? null; }
	namedItem(k) {
		return list(this).find(e => e.id === k || e.getAttribute(
			'name') === k) ?? null;
	}
}
HTMLFormControlsCollection.prototype.namedItem = function (k) {
	const v = getOwnPropertyDescriptor(this, text(k))?.value;
	return typeof k === 'number' || /^\d+$/.test(k) ? null : v ?? null;
};
for (const k of ['forEach', 'keys', 'values', 'entries'])
	NodeList.prototype[k] = AP[k];
hidden(NodeList.prototype, Symbol.iterator, AP.values);
hidden(HTMLCollection.prototype, Symbol.iterator, AP.values);
setPrototypeOf(HTMLOptionsCollection.prototype, HTMLCollection.prototype);
setPrototypeOf(HTMLFormControlsCollection.prototype, HTMLCollection.prototype);

// ---- Style sheets ----

class CSSStyleDeclaration {
	constructor(key) { closed(key); }
	item(i) { return this[i] ?? ''; }
	get parentRule() { return null; }
	*[Symbol.iterator]() {
		for (let i = 0; i < this.length; i++)
			yield this[i];
	}
}
// The rules' texts: what's outside of { } and what's in them
function rules(css) {
	const all = [], clean = css.replace(/\/\*[^]*?\*\//g, ' ');
	let from = 0, deep = 0, quote = '';
	for (let i = 0; i < clean.length; i++) {
		const c = clean[i];
		if (quote) {
			if (c === '\\')
				i++;
			else if (c === quote)
				quote = '';
		} else if (c === '"' || c === "'")
			quote = c;
		else if (c === '{')
			deep++;
		else if ((c === '}' && --deep <= 0) || (c === ';' && !deep)) {
			const s = clean.slice(from, i + 1).trim();
			if (s && s !== ';' && s !== '}')
				all.push(s);
			from = i + 1;
			deep = 0;
		}
	}
	return all;
}
class CSSRule {
	constructor(css, sheet) {
		hidden(this, '_', css);
		hidden(this, 'parentStyleSheet', sheet);
	}
	get cssText() { return this._; }
	get parentRule() { return null; }
}
numbers(CSSRule, { STYLE_RULE: 1, CHARSET_RULE: 2, IMPORT_RULE: 3,
	MEDIA_RULE: 4, FONT_FACE_RULE: 5, PAGE_RULE: 6, KEYFRAMES_RULE: 7,
	KEYFRAME_RULE: 8, NAMESPACE_RULE: 10, SUPPORTS_RULE: 12 });
const head = r => r._.slice(0, r._.indexOf('{')).trim();
const inside = r => r._.slice(r._.indexOf('{') + 1, r._.lastIndexOf('}'));
class CSSStyleRule extends CSSRule {
	get type() { return 1; }
	get selectorText() { return head(this); }
	set selectorText(s) {
		this._ = `${s} {${inside(this)}}`;
		changed(this.parentStyleSheet);
	}
	get style() {
		const el = document.createElement('i'), me = this;
		$.style(el, false).cssText = inside(this);
		return new Proxy($.style(el, false), {
			get(o, k) {
				const v = o[k];
				return typeof v !== 'function' ? v : (...a) => {
					const r = v.apply(o, a);
					if (k !== 'getPropertyValue')
						put();
					return r;
				};
			},
			set(o, k, v) { o[k] = v; put(); return true; },
		});
		function put() {
			me._ = `${head(me)} { ${el.getAttribute('style')} }`;
			changed(me.parentStyleSheet);
		}
	}
}
class CSSGroupingRule extends CSSRule {
	get cssRules() {
		return ruleList(rules(inside(this)), this.parentStyleSheet);
	}
	insertRule(css, i = 0) {
		const all = rules(inside(this));
		all.splice(i, 0, text(css));
		this._ = `${head(this)} { ${all.join(' ')} }`;
		changed(this.parentStyleSheet);
		return i;
	}
	deleteRule(i) {
		const all = rules(inside(this));
		all.splice(i, 1);
		this._ = `${head(this)} { ${all.join(' ')} }`;
		changed(this.parentStyleSheet);
	}
}
class CSSConditionRule extends CSSGroupingRule {
	get conditionText() { return head(this).replace(/^@[-\w]+\s*/, ''); }
}
class CSSMediaRule extends CSSConditionRule {
	get type() { return 4; }
	get media() { return { mediaText: this.conditionText, length: 1 }; }
}
class CSSSupportsRule extends CSSConditionRule {
	get type() { return 12; }
}
class CSSKeyframesRule extends CSSGroupingRule {
	get type() { return 7; }
	get name() { return head(this).replace(/^@[-\w]+\s*/, ''); }
	appendRule(css) { this.insertRule(css, rules(inside(this)).length); }
}
class CSSFontFaceRule extends CSSRule { get type() { return 5; } }
class CSSImportRule extends CSSRule { get type() { return 3; } }
function ruleList(all, sheet) {
	const l = all.map(s => {
		const at = /^@(-[a-z]+-)?([a-z-]+)/i.exec(s)?.[2].toLowerCase();
		const c = !at ? CSSStyleRule : at === 'media' ? CSSMediaRule :
			at === 'supports' ? CSSSupportsRule : at ===
			'keyframes' ? CSSKeyframesRule : at === 'font-face' ?
			CSSFontFaceRule : at === 'import' ? CSSImportRule :
			at === 'layer' || at === 'container' ?
			CSSGroupingRule : CSSRule;
		return new c(s, sheet);
	});
	l.item = i => l[i] ?? null;
	return l;
}
class StyleSheet {}
class CSSStyleSheet extends StyleSheet {
	#rules = null; #from; #users = new Set();
	constructor(how) {
		super();
		const el = how instanceof Element ? how : null;
		hidden(this, 'ownerNode', el);
		this.#from = el ? $.sheetText(el) : '';
	}
	get type() { return 'text/css'; }
	get href() {
		return this.ownerNode?.localName === 'link' ?
			this.ownerNode.href : null;
	}
	get parentStyleSheet() { return null; }
	get ownerRule() { return null; }
	get title() { return this.ownerNode?.title || null; }
	get media() { return { mediaText: this.ownerNode?.media ?? '', length:
		0 }; }
	get disabled() { return !!this.ownerNode?.disabled; }
	set disabled(v) {
		if (this.ownerNode)
			this.ownerNode.disabled = v;
	}
	#list() {
		const now = this.ownerNode ? $.sheetText(this.ownerNode) ??
			this.ownerNode.textContent : this.#from;
		if (!this.#rules || now !== this.#from) {
			this.#from = now;
			this.#rules = ruleList(rules(now ?? ''), this);
		}
		return this.#rules;
	}
	get cssRules() {
		const h = this.href;
		if (h && split(h)?.origin !== location.origin)
			fail('SecurityError', 'Cannot access rules');
		return this.#list();
	}
	get rules() { return this.cssRules; }
	insertRule(css, i = 0) {
		const all = this.#list();
		if (i > all.length)
			fail('IndexSizeError', 'There is no such rule.');
		const [r] = ruleList(rules(text(css)), this);
		if (!r)
			fail('SyntaxError', 'Failed to parse the rule');
		all.splice(i, 0, r);
		this._put();
		return i;
	}
	addRule(a, b, i = this.#list().length) {
		this.insertRule(`${a} { ${b} }`, i);
		return -1;
	}
	deleteRule(i) {
		if (i >= this.#list().length)
			fail('IndexSizeError', 'There is no such rule.');
		this.#rules.splice(i, 1);
		this._put();
	}
	removeRule(i = 0) { this.deleteRule(i); }
	replaceSync(css) {
		this.#rules = ruleList(rules(text(css)), this);
		this._put();
	}
	replace(css) {
		this.replaceSync(css);
		return Promise.resolve(this);
	}
	static use(s, el) { s.#users.add(el); el.textContent = s.#from; }
	static drop(s, el) { s.#users.delete(el); }
	static change(s) { s._put(); }
	_put() {
		this.#from = this.#rules.map(r => r.cssText).join('\n');
		if (this.ownerNode)
			$.sheet(this.ownerNode, this.#from);
		for (const el of this.#users)
			el.textContent = this.#from;
	}
}
const useSheet = CSSStyleSheet.use, dropSheet = CSSStyleSheet.drop, changed =
	s => s && change(s), change = CSSStyleSheet.change;
delete CSSStyleSheet.use;
delete CSSStyleSheet.drop;
delete CSSStyleSheet.change;
defineProperty(CSSStyleSheet.prototype, '_put', { enumerable: false });
const sheetOf = el => kept(el, 'sheet', () => new CSSStyleSheet(el));
class StyleSheetList {}
function sheetList(all) {
	const l = list(all).map(el => el.sheet).filter(s => s);
	l.item = i => l[i] ?? null;
	return l;
}
// Sheets of scripts are shown as <style> elements that aren't seen.
function adopt(root, all) {
	all = list(all);
	const was = kept(root, 'adopting', () => new Map());
	for (const [s, el] of was)
		if (!all.includes(s)) {
			dropSheet(s, el);
			el.remove();
			was.delete(s);
		}
	const to = $.holder(root);
	for (const s of all) {
		if (!(s instanceof CSSStyleSheet))
			throw new TypeError("Failed to convert value to " +
				"'CSSStyleSheet'.");
		let el = was.get(s);
		if (!el) {
			el = document.createElement('style');
			was.set(s, el);
		}
		useSheet(s, el);
		to.appendChild(el);
	}
	kept(root, 'adopted', () => []);
	root[KEEP].adopted = all;
}
const escape = s => text(s).replace(/[\0-\x1f\x7f]|^-?\d|^-$|[^-\w\x80-\uffff]/g,
	c => c === '\0' ? '\ufffd' : /^-?\d$/.test(c) ? (c.length > 1 ? '-' :
	'') + `\\${c.charCodeAt(c.length - 1).toString(16)} ` : c < ' ' || c ===
	'\x7f' ? `\\${c.charCodeAt(0).toString(16)} ` : '\\' + c);
const CSS = {
	escape,
	supports(a, b) {
		if (b !== undefined)
			return $.supports(a, b);
		return $.supports(text(a));
	},
	px: v => `${v}px`, rem: v => `${v}rem`, percent: v => `${v}%`,
};

// ---- The document ----

const endsParagraph = /^(address|article|aside|blockquote|center|details|dialog|dir|div|dl|fieldset|figcaption|figure|footer|form|h[1-6]|header|hgroup|hr|main|menu|nav|ol|p|pre|search|section|table|ul)$/;
const headOnly = /^(script|style|link|meta|title|base|noscript|template)$/;
class Document extends Node {
	constructor() {
		super(TRUSTED);
		return $.page('');
	}
	get title() {
		return (this.querySelector('title')?.textContent ?? '').trim()
			.replace(/\s+/g, ' ');
	}
	set title(v) {
		let t = this.querySelector('title');
		if (!t) {
			t = this.createElement('title');
			this.head?.appendChild(t);
		}
		t.textContent = v;
	}
	get URL() { return $.url(false); }
	get documentURI() { return $.url(false); }
	get location() { return this === document ? location : null; }
	set location(v) { location.href = v; }
	get defaultView() { return this === document ? window : null; }
	get compatMode() { return doctype ? 'CSS1Compat' : 'BackCompat'; }
	get characterSet() { return 'UTF-8'; }
	get charset() { return 'UTF-8'; }
	get inputEncoding() { return 'UTF-8'; }
	get contentType() { return this[KEEP]?.type ?? 'text/html'; }
	get doctype() { return this === document ? doctype : null; }
	get domain() { return split(origin)?.hostname ?? location.hostname; }
	set domain(v) {}
	get referrer() { return kin.parent ? kin.parent + '/' : ''; }
	get lastModified() {
		return new Date().toLocaleString('en-US').replace(',', '');
	}
	get cookie() { return this === document ? $.cookie() : ''; }
	set cookie(v) { if (this === document) $.cookie(v); }
	get readyState() {
		return this !== document ? 'complete' : ['loading',
			'interactive', 'complete'][$.ready()];
	}
	get hidden() { return false; }
	get visibilityState() { return 'visible'; }
	get activeElement() {
		let f = $.focus();
		while (f && rootOf(f) instanceof ShadowRoot)
			f = rootOf(f).host;
		return f ?? this.body;
	}
	hasFocus() { return true; }
	get scrollingElement() {
		return doctype ? this.documentElement : this.body;
	}
	get styleSheets() {
		return sheetList(this.querySelectorAll(
			'style,link[rel~=stylesheet]'));
	}
	get adoptedStyleSheets() { return kept(this, 'adopted', () => []); }
	set adoptedStyleSheets(all) { adopt(this, all); }
	get all() { return this.getElementsByTagName('*'); }
	get implementation() { return implementation; }
	get fonts() { return fonts; }
	get timeline() { return { currentTime: $.now() - begun }; }
	get fullscreenElement() { return full?.isConnected ? full : null; }
	get fullscreenEnabled() { return kin.kind === 0; }
	get webkitFullscreenElement() { return this.fullscreenElement; }
	get webkitFullscreenEnabled() { return kin.kind === 0; }
	get fullscreen() { return this.fullscreenElement !== null; }
	get pointerLockElement() { return null; }
	get designMode() { return 'off'; }
	set designMode(v) {}
	get dir() { return this.documentElement?.dir ?? ''; }
	set dir(v) { this.documentElement.dir = v; }
	get rootElement() { return null; }
	getElementsByTagNameNS(ns, k) { return bySpace(this, ns, k); }
	elementFromPoint(x, y) { return seenFrom(document, $.at(x, y)); }
	elementsFromPoint(x, y) {
		const all = [];
		for (let e = this.elementFromPoint(x, y); e; e = e
			.parentElement)
			all.push(e);
		return all;
	}
	createEvent(name) {
		const c = { event: Event, events: Event, htmlevents: Event,
			customevent: CustomEvent, mouseevent: MouseEvent,
			mouseevents: MouseEvent, uievent: UIEvent, uievents:
			UIEvent, keyboardevent: KeyboardEvent, messageevent:
			MessageEvent, focusevent: FocusEvent }[text(name)
			.toLowerCase()];
		if (!c)
			fail('NotSupportedError', `The provided event type ` +
				`('${name}') is invalid.`);
		return new c('');
	}
	createAttribute(k) {
		return new Attr(TRUSTED, null, text(k).toLowerCase(), '');
	}
	createAttributeNS(ns, k) { return new Attr(TRUSTED, null, text(k),
		''); }
	createCDATASection(s) { return this.createTextNode(s); }
	createProcessingInstruction(a, b) { return this.createComment(b); }
	createRange() { return new Range(); }
	createTreeWalker(root, what, filter) {
		return new TreeWalker(TRUSTED, root, what, filter);
	}
	createNodeIterator(root, what, filter) {
		return new NodeIterator(TRUSTED, root, what, filter);
	}
	createExpression() { fail('NotSupportedError', 'There is no XPath.'); }
	evaluate() { fail('NotSupportedError', 'There is no XPath.'); }
	importNode(n, all) { return n.cloneNode(!!all); }
	adoptNode(n) {
		n.parentNode?.removeChild(n);
		return n;
	}
	getSelection() { return window.getSelection(); }
	exitFullscreen() { return fullEnd(); }
	webkitExitFullscreen() { return fullEnd(); }
	exitPointerLock() {}
	execCommand(name, show, v) { return doCommand(name, v); }
	queryCommandSupported(name) {
		return COMMANDS.includes(text(name).toLowerCase());
	}
	queryCommandEnabled(name) { return this.queryCommandSupported(name); }
	queryCommandState() { return false; }
	queryCommandValue() { return ''; }
	caretPositionFromPoint(x, y) {
		const p = this.elementFromPoint(x, y) && $.spot(+x, +y);
		return p ? { offsetNode: p[0], offset: p[1], getClientRect: () =>
			rangeOf(p, p).getBoundingClientRect() } : null;
	}
	caretRangeFromPoint(x, y) {
		const p = this.elementFromPoint(x, y) && $.spot(+x, +y);
		return p ? rangeOf(p, p) : null;
	}
	open(...a) { return a.length > 2 ? openWindow(...a) : this; }
	close() {}
	write(...all) {
		const html = all.join('');
		if (this !== document) {
			this.body.insertAdjacentHTML('beforeend', html);
			return;
		}
		const s = this.currentScript;
		if ($.ready() > 0 && !s) {
			// The page is done: what's written is a new one.
			this.documentElement.innerHTML = html;
			return;
		}
		const inHead = this.body && s?.parentNode === this.head;
		const f = $.part((inHead ? null : s?.parentElement) ?? this.body,
			html, true);
		if (inHead) {
			// Whatever can't be in the head begins the page itself.
			const at2 = kept(this, 'begun', () => ({ last: null }));
			let n = f.firstChild;
			while (n && !at2.last && (n.nodeType === 8 || (n.nodeType
				=== 3 ? !n.data.trim() : headOnly.test(
				n.localName))))
				n = n.nextSibling;
			if (n) {
				const page = this.createDocumentFragment();
				while (n) {
					const next = n.nextSibling;
					page.appendChild(n);
					n = next;
				}
				const last = page.lastChild;
				this.body.insertBefore(page, at2.last ?
					at2.last.nextSibling : this.body
					.firstChild);
				at2.last = last;
			}
		}
		const p = s?.closest('p');
		if (p) {
			// A paragraph ends where another one or a box begins.
			const at = kept(s, 'broke', () => ({ last: null }));
			let n = f.firstChild;
			while (n && !(n.nodeType === 1 && endsParagraph.test(
				n.localName)))
				n = n.nextSibling;
			if (n) {
				const rest = this.createDocumentFragment();
				while (n) {
					const next = n.nextSibling;
					rest.appendChild(n);
					n = next;
				}
				const last = rest.lastChild;
				(at.last ?? p).after(rest);
				if (at.last)
					at.last.append(f);
				at.last = last;
			} else if (at.last)
				at.last.append(f);
		}
		if (s?.parentNode) {
			const after = kept(s, 'written', () => ({ last: s }));
			const last = f.lastChild, next = after.last.parentNode
				=== s.parentNode ? after.last.nextSibling :
				s.nextSibling;
			s.parentNode.insertBefore(f, next);
			after.last = last ?? after.last;
		} else
			this.body?.appendChild(f);
	}
	writeln(...all) { this.write(...all, '\n'); }
	hasStorageAccess() { return Promise.resolve(window.top === window); }
	requestStorageAccess() {
		return window.top === window ? Promise.resolve() : refused();
	}
	startViewTransition(f) {
		const r = Promise.resolve(typeof f === 'function' ? f() :
			f?.update?.());
		return { finished: r, ready: r, updateCallbackDone: r,
			skipTransition: nothing };
	}
}
mix(Document, parents);
handlers(Document.prototype, [...usualEvents, 'readystatechange',
	'visibilitychange', 'fullscreenchange', 'fullscreenerror',
	'webkitfullscreenchange', 'pointerlockchange']);
class XMLDocument extends Document {
	createElement(name) { return this.createElementNS(null, name); }
}
class HTMLDocument extends Document {
	constructor() { closed(); super(); }
	get embeds() { return this.getElementsByTagName('embed'); }
}
class DocumentType extends Node {
	constructor(name) {
		super(TRUSTED);
		defineProperties(this, { name: { value: name }, publicId: {
			value: '' }, systemId: { value: '' }, nodeName: {
			value: name }, nodeType: { value: 10 }, parentNode: {
			get: () => document } });
	}
}
class DOMImplementation {
	constructor(key) { closed(key); }
	hasFeature() { return true; }
	createHTMLDocument(title) {
		const d = $.page('<!DOCTYPE html><html><head></head><body>' +
			'</body></html>');
		if (title !== undefined)
			d.title = title;
		return d;
	}
	createDocument(ns, name) {
		const d = xmlEmpty(ns === XHTML ? 'application/xhtml+xml' :
			ns === SVG ? 'image/svg+xml' : 'application/xml');
		if (name)
			d.appendChild(document.createElementNS(ns, name));
		return d;
	}
	createDocumentType(name) { return new DocumentType(name); }
}
const implementation = new DOMImplementation(TRUSTED);

// ---- XML ----

function bySpace(top, ns, k) {
	ns = ns === null || ns === '' ? null : text(ns);
	k = text(k);
	const all = list(top.getElementsByTagName('*')).filter(el => (k ===
		'*' || el.localName === k) && (ns === '*' || el.namespaceURI === ns));
	all.item = i => all[i] ?? null;
	return all;
}

const XHTML = 'http://www.w3.org/1999/xhtml', SVG =
	'http://www.w3.org/2000/svg';
function xmlEmpty(type) {
	const d = $.page('');
	list(d.childNodes).forEach(c => c.remove());
	setPrototypeOf(d, XMLDocument.prototype);
	kept(d, 'type', () => type);
	return d;
}
class XmlWrong {
	constructor(why) { this.why = why; }
}
const XML_LETTERS = { lt: '<', gt: '>', amp: '&', quot: '"', apos: "'" };
function xmlRead(s, type) {
	let d = xmlEmpty(type);
	try {
		xmlInto(s.replace(/^\ufeff/, '').replace(/\r\n?/g, '\n'), d);
	} catch (e) {
		if (!(e instanceof XmlWrong))
			throw e;
		d = xmlEmpty(type);
		const el = d.createElementNS('http://www.mozilla.org/' +
			'newlayout/xml/parsererror.xml', 'parsererror');
		el.textContent = 'XML Parsing Error: ' + e.why;
		d.appendChild(el);
	}
	return d;
}
function xmlInto(s, d) {
	const open = [], letters = { __proto__: null, ...XML_LETTERS };
	const name = /[:A-Z_a-z\xb7-\uffff][-.:\w\xb7-\uffff]*/y;
	const attr =
		/\s+([^\s=/>"'<]+)\s*=\s*(?:"([^"<]*)"|'([^'<]*)')/y;
	const ends = /\s*(\/?)>/y;
	const entity = /<!ENTITY\s+([^\s%]+)\s+(?:"([^"]*)"|'([^']*)')/g;
	let at = 0, now = d, made = 0;
	// What each name before a colon stands for; '' is for those without
	let known = { __proto__: null, '': null, xml:
		'http://www.w3.org/XML/1998/namespace' };
	const wrong = why => {
		const lines = s.slice(0, at).split('\n');
		throw new XmlWrong(`${why}\nLine Number ${lines.length}, ` +
			`Column ${lines.at(-1).length + 1}:`);
	};
	const plain = t => !t.includes('&') ? t : t.replace(
		/&(?:#(\d+);|#x([\da-fA-F]+);|([^;\s&<]+);)?/g, (all, n, x,
		k) => {
		const c = n ? +n : x ? parseInt(x, 16) : -1;
		if (c > 0 && c < 0x110000)
			return String.fromCodePoint(c);
		if (k === undefined || letters[k] === undefined)
			wrong(k === undefined ? 'not well-formed' :
				'undefined entity');
		made += letters[k].length;
		if (made > 1e7)
			wrong('too many entities');
		return letters[k];
	});
	// Until after this
	const upTo = (what, from) => {
		const i = s.indexOf(what, from);
		if (i < 0)
			wrong('unclosed token');
		const t = s.slice(from, i);
		at = i + what.length;
		return t;
	};
	const said = s.match(/^<\?xml\s[^]*?\?>/);
	if (said)
		at = said[0].length;
	while (at < s.length) {
		if (s[at] !== '<') {
			let i = s.indexOf('<', at);
			if (i < 0)
				i = s.length;
			const t = s.slice(at, i);
			if (now !== d)
				now.appendChild(document.createTextNode(plain(
					t)));
			else if (t.trim())
				wrong(d.documentElement ?
					'junk after document element' :
					'syntax error');
			at = i;
		} else if (s.startsWith('<!--', at))
			now.appendChild(document.createComment(upTo('-->', at +
				4)));
		else if (s.startsWith('<![CDATA[', at) && now !== d)
			now.appendChild(document.createTextNode(upTo(']]>', at +
				9)));
		else if (s.startsWith('<?', at))
			upTo('?>', at + 2);
		else if (s.startsWith('<!DOCTYPE', at) && !d.documentElement) {
			const how = /<!DOCTYPE(?:"[^"]*"|'[^']*'|[^[>"'])*/y;
			how.lastIndex = at;
			at += how.exec(s)[0].length;
			if (s[at] === '[')
				for (const m of upTo(']', at + 1).matchAll(entity))
					letters[m[1]] ??= (m[2] ?? m[3])
						.replace(/&#(\d+);/g, (all, n) =>
						String.fromCodePoint(Math.min(n,
						0x10ffff)));
			upTo('>', at);
		} else if (s[at + 1] === '/') {
			const t = upTo('>', at + 2).trimEnd();
			if (!open.length || open.at(-1).name !== t)
				wrong('mismatched tag');
			known = open.pop().known;
			now = now.parentNode;
		} else {
			name.lastIndex = at + 1;
			const tag = name.exec(s)?.[0], all = new Map();
			if (!tag || now === d && d.documentElement)
				wrong(tag ? 'junk after document element' :
					'not well-formed');
			const was = known;
			let m;
			attr.lastIndex = at + 1 + tag.length;
			while ((m = attr.exec(s))) {
				const k = m[1], v = plain((m[2] ?? m[3])
					.replace(/[\n\t]/g, ' '));
				ends.lastIndex = attr.lastIndex;
				if (all.has(k))
					wrong('duplicate attribute');
				all.set(k, v);
				if (k === 'xmlns' || k.startsWith('xmlns:'))
					known = { __proto__: null, ...known,
						[k.slice(6)]: v || null };
			}
			if (!all.size)
				ends.lastIndex = at + 1 + tag.length;
			const end = ends.exec(s);
			if (!end)
				wrong('not well-formed');
			const i = tag.indexOf(':'), before = i < 0 ? '' : tag
				.slice(0, i);
			if (known[before] === undefined)
				wrong('prefix not bound to a namespace');
			const el = document.createElementNS(known[before], tag);
			for (const [k, v] of all) {
				const c = k.indexOf(':');
				if (c > 0 && known[k.slice(0, c)] ===
					undefined && !k.startsWith('xmlns:'))
					wrong('prefix not bound to a ' +
						'namespace');
				el.setAttribute(k, v);
			}
			if (el.localName === 'script')
				$.spent(el);
			now.appendChild(el);
			at = ends.lastIndex;
			if (end[1])
				known = was;
			else {
				open.push({ name: tag, known: was });
				now = el;
			}
		}
	}
	if (open.length || !d.documentElement)
		wrong(open.length ? 'no element closed' :
			'no root element found');
}
const xmlSafe = (s, value) => s.replace(value ? /[&<>"\n\t\r]/g :
	/[&<>\xa0]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"':
	'&quot;' })[c] ?? `&#${c.charCodeAt(0)};`);
const XML_ALONE = ('area base br col embed hr img input link meta param ' +
	'source track wbr').split(' ');
// What's around it is of this kind.
function xmlWrite(n, around, out) {
	const type = n.nodeType;
	if (type === 3)
		out.push(xmlSafe(n.data));
	else if (type === 8)
		out.push('<!--', n.data, '-->');
	else if (type === 10)
		out.push('<!DOCTYPE ', n.name, '>');
	else if (type === 9 || type === 11) {
		if (type === 9 && n.doctype)
			xmlWrite(n.doctype, null, out);
		for (const k of n.childNodes)
			if (k.nodeType !== 10)
				xmlWrite(k, around, out);
	} else if (type === 1) {
		const ns = n.namespaceURI, at = n.prefix, html = ns === XHTML;
		const name = html ? n.localName : n.tagName;
		out.push('<', name);
		if (!at && ns !== around && !n.hasAttribute('xmlns'))
			out.push(' xmlns="', xmlSafe(ns ?? '', true), '"');
		if (at && !n.closest(`[xmlns\\:${at}]`))
			out.push(` xmlns:${at}="`, xmlSafe(ns ?? '', true),
				'"');
		for (const a of n.attributes)
			out.push(' ', a.name, '="', xmlSafe(a.value, true),
				'"');
		const inside = n.localName === 'template' && html ? n.content :
			n;
		if (inside.firstChild) {
			out.push('>');
			for (const k of inside.childNodes)
				xmlWrite(k, at ? around : ns, out);
			out.push('</', name, '>');
		} else
			out.push(!html ? '/>' : XML_ALONE.includes(name) ?
				' />' : `></${name}>`);
	}
}
class DOMParser {
	parseFromString(s, type) {
		type = text(type);
		if (type === 'text/html')
			return $.page(text(s));
		if (!['text/xml', 'application/xml', 'application/xhtml+xml',
			'image/svg+xml'].includes(type))
			throw new TypeError(`'${type}' is not a valid value ` +
				'for enumeration SupportedType.');
		return xmlRead(text(s), type);
	}
}
class XMLSerializer {
	serializeToString(n) {
		if (!(n instanceof Node))
			throw new TypeError('Argument 1 is not a Node.');
		const out = [];
		xmlWrite(n, null, out);
		return out.join('');
	}
}

// Fonts. They come when some text needs them.
const FACE = { style: 'normal', weight: 'normal', stretch: 'normal',
	unicodeRange: 'U+0-10FFFF', featureSettings: 'normal', display: 'auto',
	variationSettings: 'normal', ascentOverride: 'normal', descentOverride:
	'normal', lineGapOverride: 'normal', sizeAdjust: '100%' };
const lettersCame = () => new Promise(done => {
	let tries = 0;
	const look = () => $.letters() && tries++ < 200 ? window.setTimeout(
		look, 25) : done();
	look();
});
class FontFace {
	#src; #status = 'unloaded'; #loaded; #done;
	constructor(family, source, more = {}) {
		this.family = text(family);
		for (const k in FACE)
			this[k] = more[k] === undefined ? FACE[k] : text(more[k]);
		this.#loaded = new Promise(f => { this.#done = f; });
		if (typeof source === 'string')
			this.#src = source;
		else {
			this.#src = `url("data:font/ttf;base64,${window.btoa(
				binary(source instanceof ArrayBuffer ? new
				Uint8Array(source) : new Uint8Array(source.buffer,
				source.byteOffset, source.byteLength)))}")`;
			this.load();
		}
	}
	get status() { return this.#status; }
	get loaded() { return this.#loaded; }
	load() {
		if (this.#status === 'unloaded') {
			this.#status = 'loaded';
			this.#done(this);
		}
		return this.#loaded;
	}
	static css(f) {
		return `@font-face { font-family: "${f.family.replace(/^["']|["']$/g,
			'').replace(/["\\\n]/g, '\\$&')}"; src: ${f.#src
			}; font-style: ${f.style}; font-weight: ${f.weight
			}; unicode-range: ${f.unicodeRange}; }\n`;
	}
}
const faceCss = FontFace.css;
delete FontFace.css;
class FontFaceSet extends EventTarget {
	#all = new Set(); #ready = null;
	constructor(key) {
		closed(key);
		super();
	}
	#tell() { $.faces([...this.#all].map(faceCss).join('')); }
	get status() { return $.letters() ? 'loading' : 'loaded'; }
	get ready() {
		if (this.#ready === null) {
			this.#ready = lettersCame().then(() => {
				later(() => { this.#ready = null; });
				return this;
			});
		}
		return this.#ready;
	}
	get size() { return this.#all.size; }
	add(f) {
		if (!(f instanceof FontFace))
			throw new TypeError("That isn't a FontFace");
		if (!this.#all.has(f)) {
			this.#all.add(f);
			this.#tell();
		}
		return this;
	}
	delete(f) {
		const had = this.#all.delete(f);
		if (had)
			this.#tell();
		return had;
	}
	clear() {
		this.#all.clear();
		this.#tell();
	}
	has(f) { return this.#all.has(f); }
	check() { return !$.letters(); }
	load() { return lettersCame().then(() => [...this.#all]); }
	forEach(f, self) { this.#all.forEach(v => f.call(self, v, v, this)); }
	keys() { return this.#all.keys(); }
	values() { return this.#all.values(); }
	entries() { return this.#all.entries(); }
	[Symbol.iterator]() { return this.#all.values(); }
}
handlers(FontFaceSet.prototype, ['loading', 'loadingdone', 'loadingerror']);
const fonts = new FontFaceSet(TRUSTED);

// ---- Walking ----

const NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3,
	SHOW_ALL: 0xffffffff, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4,
	SHOW_CDATA_SECTION: 8, SHOW_PROCESSING_INSTRUCTION: 64, SHOW_COMMENT:
	128, SHOW_DOCUMENT: 256, SHOW_DOCUMENT_TYPE: 512,
	SHOW_DOCUMENT_FRAGMENT: 1024 };
class Walk {
	constructor(key, root, what = 0xffffffff, filter = null) {
		closed(key);
		defineProperties(this, { root: { value: root }, whatToShow: {
			value: what === null ? 0xffffffff : what >>> 0 },
			filter: { value: filter } });
	}
	_ok(n) {
		if (!(this.whatToShow >>> n.nodeType - 1 & 1))
			return 3;
		const f = this.filter;
		return f === null ? 1 : +(typeof f === 'function' ? f(n) :
			f.acceptNode(n));
	}
}
class TreeWalker extends Walk {
	constructor(key, root, ...a) {
		super(key, root, ...a);
		this.currentNode = root;
	}
	parentNode() {
		for (let n = this.currentNode; n && n !== this.root;) {
			n = n.parentNode;
			if (n && this._ok(n) === 1)
				return this.currentNode = n;
		}
		return null;
	}
	#down(first) {
		let n = first ? this.currentNode.firstChild :
			this.currentNode.lastChild;
		while (n) {
			const v = this._ok(n);
			if (v === 1)
				return this.currentNode = n;
			const in_ = v === 3 && (first ? n.firstChild :
				n.lastChild);
			if (in_) {
				n = in_;
				continue;
			}
			for (;;) {
				const next = first ? n.nextSibling :
					n.previousSibling;
				if (next) {
					n = next;
					break;
				}
				n = n.parentNode;
				if (!n || n === this.root || n ===
					this.currentNode)
					return null;
			}
		}
		return null;
	}
	#side(next) {
		let n = this.currentNode;
		if (n === this.root)
			return null;
		for (;;) {
			let s = next ? n.nextSibling : n.previousSibling;
			while (s) {
				n = s;
				const v = this._ok(n);
				if (v === 1)
					return this.currentNode = n;
				s = next ? n.firstChild : n.lastChild;
				if (v === 2 || !s)
					s = next ? n.nextSibling :
						n.previousSibling;
			}
			n = n.parentNode;
			if (!n || n === this.root || this._ok(n) === 1)
				return null;
		}
	}
	firstChild() { return this.#down(true); }
	lastChild() { return this.#down(false); }
	nextSibling() { return this.#side(true); }
	previousSibling() { return this.#side(false); }
	nextNode() {
		let n = this.currentNode, v = 1;
		for (;;) {
			while (v !== 2 && n.firstChild) {
				n = n.firstChild;
				v = this._ok(n);
				if (v === 1)
					return this.currentNode = n;
			}
			while (n && n !== this.root && !n.nextSibling)
				n = n.parentNode;
			if (!n || n === this.root)
				return null;
			n = n.nextSibling;
			v = this._ok(n);
			if (v === 1)
				return this.currentNode = n;
		}
	}
	previousNode() {
		let n = this.currentNode;
		while (n !== this.root) {
			let s = n.previousSibling;
			while (s) {
				n = s;
				let v = this._ok(n);
				while (v !== 2 && n.lastChild) {
					n = n.lastChild;
					v = this._ok(n);
				}
				if (v === 1)
					return this.currentNode = n;
				s = n.previousSibling;
			}
			if (n === this.root || !n.parentNode)
				return null;
			n = n.parentNode;
			if (this._ok(n) === 1)
				return this.currentNode = n;
		}
		return null;
	}
}
class NodeIterator extends Walk {
	#at; #before = true;
	constructor(key, root, ...a) {
		super(key, root, ...a);
		this.#at = root;
	}
	get referenceNode() { return this.#at; }
	get pointerBeforeReferenceNode() { return this.#before; }
	nextNode() {
		let n = this.#at;
		for (;;) {
			if (this.#before)
				this.#before = false;
			else {
				if (n.firstChild)
					n = n.firstChild;
				else {
					while (n && n !== this.root &&
						!n.nextSibling)
						n = n.parentNode;
					if (!n || n === this.root)
						return null;
					n = n.nextSibling;
				}
			}
			if (this._ok(n) === 1)
				return this.#at = n;
		}
	}
	previousNode() {
		let n = this.#at;
		for (;;) {
			if (!this.#before)
				this.#before = true;
			else {
				if (n === this.root)
					return null;
				if (n.previousSibling) {
					n = n.previousSibling;
					while (n.lastChild)
						n = n.lastChild;
				} else
					n = n.parentNode;
			}
			if (this._ok(n) === 1)
				return this.#at = n;
		}
	}
	detach() {}
}

const size = n => n.nodeType === 3 || n.nodeType === 8 ? n.length :
	n.childNodes.length;
const place = n => {
	let i = 0;
	while ((n = n.previousSibling))
		i++;
	return i;
};
// -1 if a point is in front of the other one
function compare(a, i, b, j) {
	if (a === b)
		return Math.sign(i - j);
	const p = a.compareDocumentPosition(b);
	if (p & 16) {
		while (b.parentNode !== a)
			b = b.parentNode;
		return place(b) < i ? 1 : -1;
	}
	if (p & 8)
		return -compare(b, j, a, i);
	return p & 4 ? -1 : 1;
}
class AbstractRange {}
// The one that getRangeAt() gave
let chosenRange = null;
class Range extends AbstractRange {
	#a = document; #i = 0; #b = document; #j = 0;
	get startContainer() { return this.#a; }
	get startOffset() { return this.#i; }
	get endContainer() { return this.#b; }
	get endOffset() { return this.#j; }
	get collapsed() { return this.#a === this.#b && this.#i === this.#j; }
	get commonAncestorContainer() {
		let n = this.#a;
		while (!n.contains(this.#b))
			n = n.parentNode;
		return n;
	}
	setStart(n, i) {
		if (i > size(n))
			fail('IndexSizeError', `There is no child at offset ` +
				`${i}.`);
		this.#a = n;
		this.#i = +i;
		if (rootOf(n) !== rootOf(this.#b) || compare(n, i, this.#b,
			this.#j) > 0)
			this.collapse(true);
		else
			this.#moved();
	}
	setEnd(n, i) {
		if (i > size(n))
			fail('IndexSizeError', `There is no child at offset ` +
				`${i}.`);
		this.#b = n;
		this.#j = +i;
		if (rootOf(n) !== rootOf(this.#a) || compare(this.#a, this.#i,
			n, i) > 0)
			this.collapse(false);
		else
			this.#moved();
	}
	// If it's what is selected, that changes along with it.
	#moved() {
		if (this === chosenRange && this.#a.isConnected)
			$.choose(this.#a, this.#i, this.#b, this.#j);
	}
	[RANGES](a, i, b, j) {
		if (compare(a, i, b, j) > 0)
			[a, i, b, j] = [b, j, a, i];
		[this.#a, this.#i, this.#b, this.#j] = [a, i, b, j];
	}
	setStartBefore(n) { this.setStart(n.parentNode, place(n)); }
	setStartAfter(n) { this.setStart(n.parentNode, place(n) + 1); }
	setEndBefore(n) { this.setEnd(n.parentNode, place(n)); }
	setEndAfter(n) { this.setEnd(n.parentNode, place(n) + 1); }
	collapse(start) {
		if (start)
			[this.#b, this.#j] = [this.#a, this.#i];
		else
			[this.#a, this.#i] = [this.#b, this.#j];
		this.#moved();
	}
	selectNode(n) {
		this.setStartBefore(n);
		this.setEndAfter(n);
	}
	selectNodeContents(n) {
		this.setStart(n, 0);
		this.setEnd(n, size(n));
	}
	cloneRange() {
		const r = new Range();
		r.setStart(this.#a, this.#i);
		r.setEnd(this.#b, this.#j);
		return r;
	}
	compareBoundaryPoints(how, r) {
		const [n, i] = how === 0 || how === 3 ? [r.startContainer,
			r.startOffset] : [r.endContainer, r.endOffset];
		return how === 0 || how === 1 ? compare(how ? this.#a : this.#a,
			this.#i, n, i) : compare(this.#b, this.#j, n, i);
	}
	comparePoint(n, i) {
		return compare(n, i, this.#a, this.#i) < 0 ? -1 : compare(n, i,
			this.#b, this.#j) > 0 ? 1 : 0;
	}
	isPointInRange(n, i) {
		return rootOf(n) === rootOf(this.#a) && !this.comparePoint(n,
			i);
	}
	intersectsNode(n) {
		const p = n.parentNode;
		if (!p)
			return true;
		const i = place(n);
		return compare(p, i, this.#b, this.#j) < 0 && compare(p, i + 1,
			this.#a, this.#i) > 0;
	}
	// Take what's in it, or a copy: what's only partly in it is split.
	#take(cut, keep) {
		const f = document.createDocumentFragment();
		if (this.collapsed)
			return f;
		const top = this.commonAncestorContainer, a = this.#a, i =
			this.#i, b = this.#b, j = this.#j;
		const part = (n, from, to) => {
			if (n.nodeType === 3 || n.nodeType === 8) {
				const c = keep && n.cloneNode(false);
				if (c)
					c.data = n.data.slice(from, to);
				if (cut)
					n.data = n.data.slice(0, from) +
						n.data.slice(to);
				return c;
			}
			return null;
		};
		if (top.nodeType === 3 || top.nodeType === 8) {
			const c = part(top, i, j);
			if (c)
				f.appendChild(c);
			if (cut)
				this.collapse(true);
			return f;
		}
		// Decide it all before anything is cut: that changes positions.
		const todo = [];
		const look = (n, to) => {
			list(n.childNodes).forEach((k, p) => {
				if (compare(n, p + 1, a, i) <= 0 && !k.contains(
					a) || compare(n, p, b, j) >= 0 &&
					!k.contains(b))
					return;
				if (!k.contains(a) && !k.contains(b))
					todo.push(() => {
						if (!cut)
							to.appendChild(k
								.cloneNode(
								true));
						else if (keep)
							to.appendChild(k);
						else
							k.remove();
					});
				else if (k.nodeType !== 1) {
					const from = k === a ? i : 0, end = k ===
						b ? j : k.length;
					todo.push(() => {
						const c = part(k, from, end);
						if (c)
							to.appendChild(c);
					});
				} else {
					const c = k.cloneNode(false);
					look(k, c);
					todo.push(() => to.appendChild(c));
				}
			});
		};
		const start = [a, i];
		look(top, f);
		todo.forEach(g => g());
		if (cut) {
			this.#a = start[0];
			this.#i = Math.min(start[1], size(start[0]));
			this.collapse(true);
		}
		return f;
	}
	cloneContents() { return this.#take(false, true); }
	extractContents() { return this.#take(true, true); }
	deleteContents() { this.#take(true, false); }
	insertNode(n) {
		let at = this.#a, before;
		if (at.nodeType === 3) {
			before = this.#i ? at.splitText(this.#i) : at;
			at = at.parentNode;
		} else
			before = at.childNodes[this.#i] ?? null;
		const was = this.collapsed;
		at.insertBefore(n, before);
		if (was)
			this.setEnd(at, before ? place(before) : size(at));
	}
	surroundContents(n) {
		const f = this.extractContents();
		n.textContent = '';
		this.insertNode(n);
		n.appendChild(f);
		this.selectNode(n);
	}
	createContextualFragment(html) {
		let n = this.#a;
		if (n.nodeType !== 1)
			n = n.parentElement;
		return $.part(n?.localName === 'html' ? document.body : n,
			html, true);
	}
	getClientRects() {
		const out = [], a = this.#a, b = this.#b;
		const some = v => {
			for (let k = 0; k < v.length; k += 4)
				out.push(new DOMRect(...v.slice(k, k + 4)));
		};
		if (this.collapsed) {
			if (a.nodeType === 3)
				some($.caret(a, this.#i) ?? []);
			return out;
		}
		const look = n => {
			if (n.nodeType === 3)
				some($.rects(n, n === a ? this.#i : 0, n === b ?
					this.#j : n.length));
			else if (n.nodeType === 1 && n !== a && n !== b && !n
				.contains(a) && !n.contains(b) && !(n.nodeType
				=== 1 && n.localName === 'br')) {
				out.push(...n.getClientRects());
				if ($.style(n, true).display === 'inline')
					return;
				for (const k of n.childNodes)
					look(k);
			} else
				for (const k of n.childNodes)
					if (this.intersectsNode(k))
						look(k);
		};
		look(this.commonAncestorContainer);
		return out;
	}
	getBoundingClientRect() {
		const all = this.getClientRects(), some = all.filter(r =>
			r.width || r.height);
		if (!some.length)
			return all[0] ?? new DOMRect();
		const x = Math.min(...some.map(r => r.left)), y = Math.min(
			...some.map(r => r.top));
		return new DOMRect(x, y, Math.max(...some.map(r => r.right)) - x,
			Math.max(...some.map(r => r.bottom)) - y);
	}
	detach() {}
	toString() {
		const f = this.cloneContents();
		return f.textContent;
	}
}
numbers(Range, { START_TO_START: 0, START_TO_END: 1, END_TO_END: 2,
	END_TO_START: 3 });
class StaticRange extends AbstractRange {
	#v;
	constructor(v) {
		super();
		this.#v = v;
	}
	get startContainer() { return this.#v.startContainer; }
	get startOffset() { return this.#v.startOffset; }
	get endContainer() { return this.#v.endContainer; }
	get endOffset() { return this.#v.endOffset; }
	get collapsed() {
		return this.startContainer === this.endContainer &&
			this.startOffset === this.endOffset;
	}
}
const rangeOf = (a, b) => {
	const r = new Range();
	if (compare(...a, ...b) > 0)
		[a, b] = [b, a];
	r.setStart(...a);
	r.setEnd(...b);
	return r;
};
// Where it is and what it's about: the browser knows, and draws it.
class Selection {
	constructor(key) { closed(key); }
	get rangeCount() { return $.chosen().length ? 1 : 0; }
	get anchorNode() { return $.chosen()[0] ?? null; }
	get anchorOffset() { return $.chosen()[1] ?? 0; }
	get focusNode() { return $.chosen()[2] ?? null; }
	get focusOffset() { return $.chosen()[3] ?? 0; }
	get baseNode() { return this.anchorNode; }
	get baseOffset() { return this.anchorOffset; }
	get extentNode() { return this.focusNode; }
	get extentOffset() { return this.focusOffset; }
	get isCollapsed() {
		const [a, i, b, j] = $.chosen();
		return a === b && i === j;
	}
	get type() {
		return !this.rangeCount ? 'None' : this.isCollapsed ? 'Caret' :
			'Range';
	}
	get direction() {
		const v = $.chosen(), k = v.length ? compare(...v) : 0;
		return !k ? 'none' : k < 0 ? 'forward' : 'backward';
	}
	getRangeAt(n) {
		const [a, i, b, j] = $.chosen();
		if (+n || !a)
			fail('IndexSizeError', `${n} is not a valid index.`);
		if (!chosenRange)
			chosenRange = rangeOf([a, i], [b, j]);
		else
			chosenRange[RANGES](a, i, b, j);
		return chosenRange;
	}
	getComposedRanges() {
		return this.rangeCount ? [new StaticRange(this.getRangeAt(0)
			.cloneRange())] : [];
	}
	addRange(r) {
		if (this.rangeCount || !r.startContainer.isConnected)
			return;
		$.choose(r.startContainer, r.startOffset, r.endContainer,
			r.endOffset);
		chosenRange = r;
	}
	removeRange(r) {
		if (r !== chosenRange)
			fail('NotFoundError', 'The given range is not selected.');
		this.removeAllRanges();
	}
	removeAllRanges() {
		chosenRange = null;
		$.choose();
	}
	empty() { this.removeAllRanges(); }
	collapse(n, i = 0) {
		if (n)
			this.setBaseAndExtent(n, i, n, i);
		else
			this.removeAllRanges();
	}
	setPosition(n, i) { this.collapse(n, i); }
	#edge(end) {
		const [a, i, b, j] = $.chosen();
		if (!a)
			fail('InvalidStateError', 'There is no selection.');
		const back = compare(a, i, b, j) > 0;
		back === end ? this.collapse(a, i) : this.collapse(b, j);
	}
	collapseToStart() { this.#edge(false); }
	collapseToEnd() { this.#edge(true); }
	extend(n, i = 0) {
		const [a, k] = $.chosen();
		if (!a)
			fail('InvalidStateError', 'There is no selection.');
		this.setBaseAndExtent(a, k, n, i);
	}
	setBaseAndExtent(a, i, b, j) {
		if (i > size(a) || j > size(b) || i < 0 || j < 0)
			fail('IndexSizeError', 'There is no child at offset ' +
				`${i > size(a) ? i : j}.`);
		chosenRange = null;
		if (a.isConnected && b.isConnected)
			$.choose(a, +i, b, +j);
	}
	selectAllChildren(n) { this.setBaseAndExtent(n, 0, n, size(n)); }
	containsNode(n, partly) {
		if (!this.rangeCount)
			return false;
		const r = this.getRangeAt(0);
		if (partly)
			return r.intersectsNode(n);
		const p = n.parentNode;
		return !!p && r.comparePoint(p, place(n)) >= 0 &&
			r.comparePoint(p, place(n) + 1) <= 0 &&
			r.isPointInRange(p, place(n)) && r.isPointInRange(p,
			place(n) + 1);
	}
	deleteFromDocument() {
		if (this.rangeCount)
			this.getRangeAt(0).deleteContents();
	}
	modify(how, way, by) {
		const v = $.chosen();
		if (!v.length)
			return;
		const back = /^(backward|left)$/i.test(way), to = goTo(hostOf(v[
			2]) ?? document.body, [v[2], v[3]], back, text(by)
			.toLowerCase());
		if (!to)
			return;
		if (/^extend$/i.test(how))
			this.extend(...to);
		else
			this.collapse(...to);
	}
	toString() { return this.rangeCount ? String(this.getRangeAt(0)) : ''; }
}

// ---- Editing ----

// What the clipboard has for a page, and what it has for the clipboard
class DataTransferItemList {
	constructor(all) { hidden(this, KEEP, all); }
	get length() { return this[KEEP].size; }
	add(v, type) {
		this[KEEP].set(v instanceof File ? v : text(type), v);
		return null;
	}
	clear() { this[KEEP].clear(); }
	*[Symbol.iterator]() {
		for (const [k, v] of this[KEEP])
			yield v instanceof File ? { kind: 'file', type: v.type,
				getAsFile: () => v, getAsString: nothing } : {
				kind: 'string', type: k, getAsFile: () => null,
				getAsString: f => later(() => f(v)) };
	}
}
class DataTransfer {
	constructor() {
		const all = new Map();
		hidden(this, KEEP, all);
		assign(this, { dropEffect: 'none', effectAllowed: 'none' });
		const items = [];
		defineProperty(this, 'items', { value: new Proxy(new
			DataTransferItemList(all), { get(o, k) {
			const v = typeof k === 'string' && /^\d+$/.test(k) ? [
				...o][k] : Reflect.get(o, k, o);
			return typeof v === 'function' ? v.bind(o) : v;
		} }), enumerable: true });
	}
	static #type(k) {
		k = text(k).toLowerCase();
		return k === 'text' ? 'text/plain' : k === 'url' ?
			'text/uri-list' : k;
	}
	get types() {
		const k = [...this[KEEP].keys()], t = k.filter(x => typeof x ===
			'string');
		return freeze(t.length < k.length ? [...t, 'Files'] : t);
	}
	get files() {
		return new FileList(TRUSTED, [...this[KEEP].values()].filter(v =>
			v instanceof File));
	}
	getData(k) { return this[KEEP].get(DataTransfer.#type(k)) ?? ''; }
	setData(k, v) { this[KEEP].set(DataTransfer.#type(k), text(v)); }
	clearData(k) {
		if (k === undefined)
			this[KEEP].clear();
		else
			this[KEEP].delete(DataTransfer.#type(k));
	}
	setDragImage() {}
}

// What's edited with n in it, or null
function hostOf(n) {
	let host = null;
	for (let e = n?.nodeType === 1 ? n : n?.parentElement; e; e =
		e.parentElement) {
		const v = e.getAttribute('contenteditable')?.toLowerCase();
		if (v === 'false')
			break;
		if (v === '' || v === 'true' || v === 'plaintext-only')
			host = e;
	}
	return host;
}
const ATOMS = new Set(['img', 'input', 'button', 'svg', 'video', 'audio',
	'canvas', 'hr', 'select', 'textarea', 'iframe', 'object', 'math']);
const isBlock = el => !/^(inline|contents|none|ruby)/.test($.style(el, true)
	.display);
const spaces = n => /^pre|^break/.test($.style(n.parentElement, true)
	.whiteSpace);
// All that a cursor can stand at: texts, <br>, things that are only there as a
// whole, and blocks with nothing in them. Each with its block and how long it
// is.
function partsOf(host) {
	const out = [];
	const walk = (el, block) => {
		const from = out.length, all = list(el.childNodes);
		let blocks;
		for (const n of all) {
			if (n.nodeType === 3) {
				if (!n.length)
					continue;
				if (!/[^ \t\r\n]/.test(n.data) && !spaces(n)) {
					// Only what's between blocks?
					blocks ??= all.some(k => k.nodeType === 1
						&& isBlock(k));
					if (blocks)
						continue;
				}
				out.push({ n, block, len: n.length, kind: 3 });
			} else if (n.nodeType !== 1)
				continue;
			else if (n.localName === 'br')
				out.push({ n, block, len: 1, kind: 1 });
			else if (ATOMS.has(n.localName) || n.getAttribute(
				'contenteditable')?.toLowerCase() === 'false')
				out.push({ n, block: isBlock(n) ? n : block,
					len: 1, kind: 2 });
			else if (isBlock(n)) {
				const was = out.length;
				walk(n, n);
				if (out.length === was)
					out.push({ n, block: n, len: 0, kind: 0
						});
			} else
				walk(n, block);
		}
		// A <br> at the end only keeps the line open.
		const last = out.at(-1);
		if (el === block && out.length > from && last.kind === 1 &&
			last.block === block)
			last.len = 0;
	};
	walk(host, host);
	if (!out.length)
		out.push({ n: host, block: host, len: 0, kind: 0 });
	return out;
}
// A place in the document as [which part, how far in it], and back
function partAt(all, n, i) {
	if (n.nodeType !== 1) {
		const k = all.findIndex(p => p.n === n);
		if (k >= 0)
			return [k, Math.min(i, all[k].len)];
		i = place(n);
		n = n.parentNode;
	}
	let k = all.findIndex(p => p.n === n);
	if (k >= 0)
		return [k, i ? all[k].len : 0];
	k = all.findIndex(p => compare(p.n.parentNode, place(p.n), n, i) >= 0);
	if (k < 0)
		return [all.length - 1, all.at(-1).len];
	// At the end of a block, not in the next one
	if (k && !n.contains(all[k].n) && n.contains(all[k - 1].n))
		return [k - 1, all[k - 1].len];
	return [k, 0];
}
function placeAt(all, [k, i]) {
	const p = all[k], was = all[k - 1], next = all[k + 1];
	if (p.kind === 3 || !p.kind)
		return [p.n, i];
	if (!i)
		return was?.kind === 3 && was.block === p.block ? [was.n,
			was.len] : [p.n.parentNode, place(p.n)];
	return next?.kind === 3 && next.block === p.block ? [next.n, 0] : [
		p.n.parentNode, place(p.n) + 1];
}
// What belongs to the letter before it
const GLUED = /^(?:[\u0300-\u036f\u200d\ufe00-\ufe0f\u20d0-\u20ff]|\ud83c[\udffb-\udfff])/;
function letterEnd(s, i) {
	const one = j => j + (s.codePointAt(j) > 0xffff ? 2 : 1);
	i = one(i);
	while (i < s.length && (GLUED.test(s.slice(i, i + 2)) || s[i - 1] ===
		'\u200d'))
		i = one(i);
	return i;
}
function letterStart(s, i) {
	let from = Math.max(0, i - 32), at = 0;
	const t = s.slice(from, i);
	if (/^[\udc00-\udfff]/.test(t))
		at = 1;
	for (let next; at < t.length && (next = letterEnd(t, at)) < t.length;)
		at = next;
	return from + at;
}
function forth(all, [k, i]) {
	for (;;) {
		const p = all[k];
		if (i < p.len)
			return [k, p.kind === 3 ? letterEnd(p.n.data, i) :
				p.len];
		if (++k >= all.length)
			return null;
		i = 0;
		if (all[k].block !== p.block)
			return [k, 0];
	}
}
function back(all, [k, i]) {
	for (;;) {
		const p = all[k];
		if (i)
			return [k, p.kind === 3 ? letterStart(p.n.data, i) : 0];
		if (--k < 0)
			return null;
		i = all[k].len;
		if (all[k].block !== p.block)
			return [k, i];
	}
}
// The letter that was passed between two places; '\n' for a new line
const passed = (all, a, b) => all[a[0]].block !== all[b[0]].block ? '\n' :
	all[b[0]].kind === 3 && b[1] ? all[b[0]].n.data[b[1] - 1] : all[b[0]]
	.kind === 1 ? '\n' : '\ufffc';
const inWord = c => /[\p{L}\p{N}\p{M}_']/u.test(c);
function goTo(host, at, left, by) {
	const all = partsOf(host), step = left ? back : forth;
	let p = partAt(all, ...at);
	const seen = q => left ? passed(all, q, p) : passed(all, p, q);
	if (by === 'character')
		p = step(all, p);
	else if (by === 'word') {
		let q = step(all, p), some = false;
		if (!q)
			return null;
		while (q) {
			const c = seen(q);
			if (c === '\n' && p !== q && some)
				break;
			const word = inWord(c) || c > '\u2e80';
			if (some && !word)
				break;
			some ||= word;
			p = q;
			q = step(all, p);
			if (c === '\n')
				some = false;
		}
	} else if (by === 'documentboundary')
		p = left ? [0, 0] : [all.length - 1, all.at(-1).len];
	else if (/^(paragraph|sentence)/.test(by)) {
		for (let q; (q = step(all, p)) && seen(q) !== '\n';)
			p = q;
	} else {
		const r = $.caret(...at);
		if (!r)
			return null;
		const mid = r[1] + r[3] / 2;
		if (by === 'lineboundary')
			return $.spot(left ? -1e6 : 1e6, mid, host);
		// Up or down, as far to the right as it was in the beginning
		const x = aim?.at === at[0] && aim.i === at[1] ? aim.x :
			r[0];
		for (let d = r[3] * .75; d < 3000; d += r[3] / 2) {
			const q = $.spot(x, mid + (left ? -d : d), host), s = q &&
				$.caret(...q);
			if (!s)
				return null;
			if (left ? s[1] < r[1] - 2 : s[1] > r[1] + 2) {
				aim = { at: q[0], i: q[1], x };
				return q;
			}
			if (d > r[3] * 4 && left === mid - d < host
				.getBoundingClientRect().top)
				break;
		}
		return $.spot(left ? -1e6 : 1e6, mid, host);
	}
	return p && placeAt(all, p);
}
let aim = null;

const blockOf = (n, host) => {
	let e = n.nodeType === 1 ? n : n.parentElement;
	while (e !== host && !isBlock(e))
		e = e.parentElement;
	return e;
};
const isEmpty = el => !partsOf(el).some(p => p.len);
// Take out what's between two places. Blocks that this brings together become
// one.
function cutOut(host, r) {
	let at = [r.startContainer, r.startOffset], a = blockOf(at[0], host),
		b = blockOf(r.endContainer, host);
	r.deleteContents();
	if (a !== b && a.isConnected && b.isConnected && b !== host) {
		const has = !isEmpty(b), last = a.lastChild;
		if (has && last?.localName === 'br' && at[0] === a && at[1] >=
			size(a) - 1) {
			last.remove();
			at = [a, size(a)];
		}
		// What comes after what's inside of the first one stays there.
		let before = b;
		while (before && before.parentNode !== a)
			before = before.parentNode;
		while (has && b.firstChild)
			a.insertBefore(b.firstChild, before);
		while (b !== host && b !== a && !b.contains(a) && isEmpty(b)) {
			const up = b.parentElement;
			b.remove();
			b = up;
		}
	}
	const [n, i] = at;
	if (n.nodeType === 3 && !n.length) {
		at = [n.parentNode, place(n)];
		n.remove();
	}
	// Formatting that has nothing in it any more
	while (at[0] !== host && !at[0].firstChild && at[0].nodeType === 1 &&
		!isBlock(at[0])) {
		const e = at[0];
		at = [e.parentNode, place(e)];
		e.remove();
	}
	a = blockOf(at[0], host);
	if (a !== host && isEmpty(a) && !a.querySelector('br')) {
		a.append(document.createElement('br'));
		at = [a, 0];
	}
	return at;
}
function putText(host, [n, i], s) {
	if (n.nodeType === 1) {
		const next = n.childNodes[i], was = n.childNodes[i - 1];
		if (was?.nodeType === 3)
			[n, i] = [was, was.length];
		else if (next?.nodeType === 3)
			[n, i] = [next, 0];
		else {
			const t = document.createTextNode('');
			n.insertBefore(t, next ?? null);
			if (next?.localName === 'br' && !next.nextSibling &&
				was?.localName !== 'br')
				next.remove();
			[n, i] = [t, 0];
		}
	}
	const d = n.data;
	let from = d.slice(0, i), to = d.slice(i);
	if (!d && !n.previousSibling && n.nextSibling?.localName === 'br' && !n
		.nextSibling.nextSibling)
		n.nextSibling.remove();
	if (!spaces(n)) {
		// A space that wouldn't be seen has to be one that is.
		if (/[^ \n\u00a0]\u00a0$/.test(from) && s[0] !== ' ')
			from = from.slice(0, -1) + ' ';
		s = s.replace(/ {2}/g, ' \u00a0');
		if (s[0] === ' ' && (!from || /[ \n]$/.test(from)))
			s = '\u00a0' + s.slice(1);
		if (s.at(-1) === ' ' && (!to || /^[ \n]/.test(to)))
			s = s.slice(0, -1) + '\u00a0';
	}
	if (from.length === i)
		n.insertData(i, s);
	else
		n.data = from + s + to;
	return [n, i + s.length];
}
function putBreak(host, [n, i]) {
	const plain = spaces(n.nodeType === 3 ? n : n.firstChild ?? { parentElement:
		n }) && host.getAttribute('contenteditable') === 'plaintext-only';
	if (plain)
		return putText(host, [n, i], n.nodeType === 3 && i === n.length &&
			!n.nextSibling && n.data.at(-1) !== '\n' ? '\n\n' :
			'\n').map((v, k) => k && n.data?.endsWith('\n\n') ? v -
			1 : v);
	const br = document.createElement('br'), r = new Range();
	r.setStart(n, i);
	r.insertNode(br);
	for (const k of [br.previousSibling, br.nextSibling])
		if (k?.nodeType === 3 && !k.length)
			k.remove();
	// At the end of a block, a line has to be kept open.
	const all = partsOf(blockOf(br, host)), at = all.findIndex(p => p.n ===
		br);
	if (at === all.length - 1 || all[at + 1].block !== all[at].block)
		br.after(document.createElement('br'));
	return [br.parentNode, place(br) + 1];
}
function putParagraph(host, [n, i]) {
	let b = blockOf(n, host);
	const r = new Range();
	if (b === host || /^t[dh]$/.test(b.localName)) {
		// Lines that aren't in a block: this one and the next get one.
		const all = partsOf(host), [k] = partAt(all, n, i);
		let from = k, to = k;
		while (from && all[from - 1].block === b && all[from - 1].kind
			!== 1)
			from--;
		while (to + 1 < all.length && all[to + 1].block === b && (all[to]
			.kind !== 1))
			to++;
		const top = x => {
			while (x.parentNode !== b)
				x = x.parentNode;
			return x;
		};
		const div = document.createElement('div');
		if (all[k].n === host)
			host.append(div);
		else {
			const first = top(all[from].n);
			const mark = document.createTextNode('');
			let last = top(all[to].n);
			r.setStart(n, i);
			r.insertNode(mark);
			if (last === n && mark.nextSibling?.nodeType === 3)
				last = mark.nextSibling;	// the rest of it
			let x = mark.parentNode === b && from === k && first !==
				mark && compare(b, place(mark), b, place(first)) <
				0 ? mark : first;
			b.insertBefore(div, x);
			for (let next; x; x = next) {
				next = x === last || x === mark && last.contains(
					mark) ? null : x.nextSibling;
				div.append(x);
				if (x === last && div.nextSibling === mark)
					div.append(mark);
			}
			n = mark.parentNode;
			i = place(mark);
			mark.remove();
		}
		b = div;
		if (!div.firstChild) {
			div.append(document.createElement('br'));
			[n, i] = [div, 0];
		}
	}
	if (b.localName === 'li' && isEmpty(b)) {
		// Twice, and the list is over.
		const l = b.parentElement, p = document.createElement('div');
		p.append(document.createElement('br'));
		if (b.nextElementSibling) {
			const rest = l.cloneNode(false);
			while (b.nextSibling)
				rest.append(b.nextSibling);
			l.after(rest);
		}
		l.after(p);
		b.remove();
		if (!l.firstElementChild)
			l.remove();
		return [p, 0];
	}
	r.setStart(n, i);
	r.setEnd(b, size(b));
	const rest = r.extractContents();
	const next = /^h\d$/.test(b.localName) && !rest.textContent ?
		document.createElement('div') : b.cloneNode(false);
	next.removeAttribute('id');
	next.append(rest);
	b.after(next);
	for (const x of [b, next]) {
		const all = document.createTreeWalker(x, 4), none = [];
		while (all.nextNode())
			if (!all.currentNode.length)
				none.push(all.currentNode);
		for (const t of none)
			t.remove();
		if (isEmpty(x) && !x.querySelector('br'))
			x.append(document.createElement('br'));
	}
	let at = next;
	while (at.firstChild?.nodeType === 1 && !ATOMS.has(at.firstChild
		.localName) && at.firstChild.localName !== 'br')
		at = at.firstChild;
	return at.firstChild?.nodeType === 3 ? [at.firstChild, 0] : [at, 0];
}
function putLines(host, at, s) {
	const lines = s.replace(/\r\n?/g, '\n').split('\n'), plain = host
		.getAttribute('contenteditable') === 'plaintext-only';
	lines.forEach((l, k) => {
		if (k)
			at = (plain ? putBreak : putParagraph)(host, at);
		if (l)
			at = putText(host, at, l);
	});
	return at;
}

// So that a mistake can be taken back: what was there before
function remember(host, type) {
	const h = kept(host, 'undo', () => ({ was: [], next: [], type: '', at: 0
		}));
	const now = performance.now();
	if (type !== h.type || now - h.at > 1500 || !/^insertText|^delete/.test(
		type))
		h.was.push(snapshot(host));
	if (h.was.length > 100)
		h.was.shift();
	h.next = [];
	h.type = type;
	h.at = now;
}
const wayTo = (host, n, i) => {
	const way = [i];
	for (; n !== host; n = n.parentNode)
		way.unshift(place(n));
	return way;
};
const snapshot = host => {
	const [,, n, i] = $.chosen();
	return { html: host.innerHTML, way: n && host.contains(n) ? wayTo(host, n,
		i) : [0] };
};
function takeBack(host, from, to) {
	const h = kept(host, 'undo', () => ({ was: [], next: [] })), v = h[from]
		.pop();
	if (!v)
		return;
	h[to].push(snapshot(host));
	h.type = '';
	host.innerHTML = v.html;
	let n = host;
	for (const i of v.way.slice(0, -1))
		n = n.childNodes[i] ?? n;
	const i = Math.min(v.way.at(-1), size(n));
	$.choose(n, i, n, i);
}

// Scroll so that the cursor can be seen.
function reveal(host) {
	const [,, n, i] = $.chosen();
	const r = n && $.caret(n, i);
	if (!r)
		return;
	let [, y,, h] = r;
	for (let e = host; e && e !== document.body && e !== document
		.documentElement; e = e.parentElement) {
		if (e.scrollHeight <= e.clientHeight || !/auto|scroll/.test(
			$.style(e, true).overflowY))
			continue;
		const b = e.getBoundingClientRect(), by = y < b.top ? y - b.top -
			4 : y + h > b.bottom ? y + h - b.bottom + 4 : 0;
		if (by) {
			e.scrollTop += by;
			y -= by;
		}
	}
	if (y < 0 || y + h > window.innerHeight)
		window.scrollBy(0, y < 0 ? y - 20 : y + h - window.innerHeight +
			20);
}

// Tell scripts what will be done to what's between two places, and if they
// have nothing against it, do it: f gives the place where the cursor is then.
function alter(host, type, r, data, f, more) {
	const e = new InputEvent('beforeinput', { bubbles: true, cancelable:
		true, composed: true, inputType: type, data, ...more });
	hidden(e, RANGES, [new StaticRange(r)]);
	if (!dispatch(host, e, true) || !host.isConnected || !f)
		return;
	if (!/^history/.test(type))
		remember(host, type);
	const at = f(r);
	if (at)
		$.choose(...at, ...at);
	reveal(host);
	dispatch(host, new InputEvent('input', { bubbles: true, composed: true,
		inputType: type, data, ...more }), true);
}
const cutAll = (host, r) => r.collapsed ? [r.startContainer, r.startOffset] :
	cutOut(host, r);
const insertion = {
	insertText: putText, insertLineBreak: putBreak, insertParagraph:
	putParagraph, insertFromPaste: putLines,
};
function insert(host, type, data = null, more) {
	const [a, i, b, j] = $.chosen();
	if (a)
		alter(host, type, rangeOf([a, i], [b, j]), data, r => insertion[
			type](host, cutAll(host, r), data ?? more?.dataTransfer
			?.getData('text/plain')), more);
}
function erase(host, left, by) {
	const [a, i, b, j] = $.chosen();
	if (!a)
		return;
	const to = a === b && i === j ? goTo(host, [a, i], left, by) : [b, j];
	const type = { character: 'Content', word: 'Word', lineboundary:
		'SoftLine' }[by] ?? 'Content';
	alter(host, `delete${type}${left ? 'Backward' : 'Forward'}`, rangeOf([a,
		i], to ?? [a, i]), null, to && (r => cutOut(host, r)));
}
function edits(host, key, m) {
	const shift = !!(m & 1), ctrl = !!(m & 2), alt = !!(m & 12);
	let v = $.chosen();
	if (!v.length || !host.contains(v[2])) {
		const p = placeAt(partsOf(host), [0, 0]);
		$.choose(...p, ...p);
		v = $.chosen();
	}
	const [a, i, b, j] = v, one = a === b && i === j;
	const move = (left, by) => {
		// From a selection, the arrows first go to where it ends.
		const to = !one && !shift && by === 'character' ? left ===
			compare(a, i, b, j) < 0 ? [a, i] : [b, j] : goTo(host, [b,
			j], left, by);
		if (to)
			shift ? $.choose(a, i, ...to) : $.choose(...to, ...to);
		reveal(host);
		return false;
	};
	switch (key) {
	case 'Enter':
		insert(host, shift || host.getAttribute('contenteditable') ===
			'plaintext-only' ? 'insertLineBreak' : 'insertParagraph');
		return false;
	case 'Backspace': case 'Delete':
		erase(host, key === 'Backspace', ctrl ? 'word' : 'character');
		return false;
	case 'ArrowLeft': case 'ArrowRight':
		return alt || move(key === 'ArrowLeft', ctrl ? 'word' :
			'character');
	case 'ArrowUp': case 'ArrowDown':
		return alt || move(key === 'ArrowUp', ctrl ? 'paragraph' :
			'line');
	case 'Home': case 'End':
		return move(key === 'Home', ctrl ? 'documentboundary' :
			'lineboundary');
	case 'Cut':
		if (!one)
			alter(host, 'deleteByCut', rangeOf([a, i], [b, j]), null,
				r => cutOut(host, r));
		return false;
	case 'All':
		selection.selectAllChildren(host);
		return false;
	}
	if ([...key].length !== 1 || alt)
		return true;
	if (!ctrl) {
		insert(host, 'insertText', key);
		return false;
	}
	key = key.toLowerCase();
	if (key === 'a')
		return edits(host, 'All', 0);
	if (key !== 'z' && key !== 'y')
		return true;
	const redo = key === 'y' || shift;
	alter(host, redo ? 'historyRedo' : 'historyUndo', rangeOf([a, i], [b, j]),
		null, () => takeBack(host, ...redo ? ['next', 'was'] : ['was',
		'next']));
	return false;
}
// The mouse puts the cursor somewhere, or selects.
function places(host, x, y, m, clicks) {
	const to = $.spot(x, y, host);
	if (!to)
		return;
	if (clicks < 2) {
		const [a, i] = $.chosen();
		m & 1 && a && host.contains(a) ? $.choose(a, i, ...to) :
			$.choose(...to, ...to);
		return;
	}
	const all = partsOf(host), p = partAt(all, ...to);
	let a = p, b = p;
	const inside = c => clicks > 2 ? c !== '\n' : inWord(c);
	for (let q; (q = back(all, a)) && inside(passed(all, q, a));)
		a = q;
	for (let q; (q = forth(all, b)) && inside(passed(all, b, q));)
		b = q;
	$.choose(...placeAt(all, a), ...placeAt(all, b));
}
// For execCommand(), what a user could do
function doCommand(name, v) {
	const f = $.focus(), field = f && 'selectionStart' in f && !f.disabled &&
		!f.readOnly ? f : null;
	const [,, n] = $.chosen(), host = hostOf(n);
	name = text(name).toLowerCase();
	if (name === 'copy' || name === 'cut') {
		const d = new DataTransfer(), e = new ClipboardEvent(name, {
			bubbles: true, cancelable: true, composed: true,
			clipboardData: d });
		const go2 = dispatch(f ?? document.body, e, true);
		const s = !go2 ? d.getData('text/plain') : field ? f.value.slice(
			f.selectionStart, f.selectionEnd) : text(selection);
		if (!s)
			return !go2;
		$.copy(s);
		if (go2 && name === 'cut')
			doCommand('delete');
		return true;
	}
	if (field && ['inserttext', 'delete'].includes(name)) {
		const a = f.selectionStart, b = f.selectionEnd;
		if (name === 'delete' && a === b && !a)
			return true;
		f.setRangeText(name === 'delete' ? '' : text(v ?? ''), name ===
			'delete' && a === b ? a - 1 : a, b, 'end');
		dispatch(f, new InputEvent('input', { bubbles: true, composed:
			true, data: name === 'delete' ? null : text(v), inputType:
			name === 'delete' ? 'deleteContentBackward' :
			'insertText' }), true);
		return true;
	}
	if (name === 'selectall') {
		field ? f.select() : selection.selectAllChildren(host ??
			document.body);
		return true;
	}
	if (!host)
		return false;
	switch (name) {
	case 'inserttext':
		insert(host, 'insertText', text(v));
		return true;
	case 'insertparagraph':
		insert(host, 'insertParagraph');
		return true;
	case 'insertlinebreak':
		insert(host, 'insertLineBreak');
		return true;
	case 'inserthtml': {
		const [a, i, b, j] = $.chosen();
		alter(host, 'insertHTML', rangeOf([a, i], [b, j]), null, r => {
			const at = cutAll(host, r), q = new Range();
			q.setStart(...at);
			const part = q.createContextualFragment(text(v)), last =
				part.lastChild;
			if (!last)
				return at;
			q.insertNode(part);
			return last.nodeType === 3 ? [last, last.length] : [last
				.parentNode, place(last) + 1];
		});
		return true;
	}
	case 'delete': case 'forwarddelete':
		erase(host, name === 'delete', 'character');
		return true;
	case 'undo': case 'redo':
		edits(host, name === 'undo' ? 'z' : 'y', 2);
		return true;
	}
	return false;
}
const COMMANDS = ['copy', 'cut', 'inserttext', 'insertparagraph',
	'insertlinebreak', 'inserthtml', 'delete', 'forwarddelete', 'selectall',
	'undo', 'redo'];

// ---- XPath 1.0 ----

const XP_AXES = {
	child: n => list(n.childNodes),
	parent: n => n.nodeType === 2 ? [n.ownerElement] : n.parentNode ? [
		n.parentNode] : [],
	self: n => [n],
	attribute: n => n.nodeType === 1 ? list(n.attributes) : [],
	descendant(n) {
		const out = [], w = document.createTreeWalker(n);
		while (w.nextNode())
			out.push(w.currentNode);
		return out;
	},
	'descendant-or-self': n => [n, ...XP_AXES.descendant(n)],
	ancestor(n) {
		const out = [];
		while ((n = XP_AXES.parent(n)[0]))
			out.push(n);
		return out;
	},
	'ancestor-or-self': n => [n, ...XP_AXES.ancestor(n)],
	'following-sibling'(n) {
		const out = [];
		while (n.nodeType !== 2 && (n = n.nextSibling))
			out.push(n);
		return out;
	},
	'preceding-sibling'(n) {
		const out = [];
		while (n.nodeType !== 2 && (n = n.previousSibling))
			out.push(n);
		return out;
	},
	following: n => XP_AXES['ancestor-or-self'](n).reverse().flatMap(a =>
		XP_AXES['following-sibling'](a).flatMap(
		XP_AXES['descendant-or-self'])),
	preceding: n => XP_AXES['ancestor-or-self'](n).flatMap(a =>
		XP_AXES['preceding-sibling'](a).flatMap(b =>
		XP_AXES['descendant-or-self'](b).reverse())),
	namespace: () => [],
};
const xpText = n => n.nodeType === 2 ? n.value : n.nodeType === 9 ?
	n.documentElement?.textContent ?? '' : n.textContent;
const xpString = v => isArray(v) ? v.length ? xpText(v[0]) : '' : `${v}`;
const xpNumber = v => {
	if (typeof v === 'number' || typeof v === 'boolean')
		return +v;
	const s = xpString(v).trim();
	return /^-?(\d+\.?\d*|\.\d+)$/.test(s) ? +s : NaN;
};
const xpBool = v => isArray(v) ? v.length > 0 : !!v;
function xpOrder(all) {
	const own = [...new Set(all)];
	return own.length < 2 ? own : own.sort((a, b) => {
		const k = (a.ownerElement ?? a).compareDocumentPosition(
			b.ownerElement ?? b);
		return a === b ? 0 : k === 0 ? (a.nodeType === 2) -
			(b.nodeType === 2) : k & 4 ? -1 : 1;
	});
}
function xpSame(op, a, b) {
	const test = (x, y) => op === '=' ? x === y : op === '!=' ? x !== y :
		op === '<' ? x < y : op === '>' ? x > y : op === '<=' ? x <= y :
		x >= y;
	const equal = op === '=' || op === '!=';
	if (isArray(a) && isArray(b))
		return a.some(x => b.some(y => equal ? test(xpText(x), xpText(
			y)) : test(xpNumber([x]), xpNumber([y]))));
	if (isArray(a) || isArray(b)) {
		const [set, v] = isArray(a) ? [a, b] : [b, a];
		if (typeof v === 'boolean')
			return test(isArray(a) ? xpBool(a) : v, isArray(a) ? v :
				xpBool(b));
		return set.some(n => {
			const x = equal && typeof v === 'string' ? xpText(n) :
				xpNumber([n]), y = equal ? v : xpNumber(v);
			return isArray(a) ? test(x, y) : test(y, x);
		});
	}
	if (equal && (typeof a === 'boolean' || typeof b === 'boolean'))
		return test(xpBool(a), xpBool(b));
	if (equal && typeof a === 'string' && typeof b === 'string')
		return test(a, b);
	return test(xpNumber(a), xpNumber(b));
}
const xpFirst = (c, a) => a.length ? a[0](c) : [c.n];
const XP_CALLS = {
	last: c => c.size,
	position: c => c.at,
	count: (c, a) => a[0](c).length,
	id: (c, a) => {
		const v = a[0](c);
		return xpOrder((isArray(v) ? v.map(xpText).join(' ') :
			xpString(v)).split(/\s+/).map(i => document
			.getElementById(i)).filter(n => n));
	},
	name: (c, a) => {
		const n = xpFirst(c, a)[0];
		return !n || n.nodeType > 2 && n.nodeType !== 7 ? '' :
			n.nodeType === 1 && n instanceof HTMLElement ?
			n.localName : n.nodeName;
	},
	'local-name': (c, a) => xpFirst(c, a)[0]?.localName ?? '',
	'namespace-uri': (c, a) => xpFirst(c, a)[0]?.namespaceURI ?? '',
	string: (c, a) => xpString(xpFirst(c, a)),
	concat: (c, a) => a.map(f => xpString(f(c))).join(''),
	'starts-with': (c, a) => xpString(a[0](c)).startsWith(xpString(a[1](
		c))),
	contains: (c, a) => xpString(a[0](c)).includes(xpString(a[1](c))),
	'substring-before': (c, a) => {
		const s = xpString(a[0](c)), i = s.indexOf(xpString(a[1](c)));
		return i < 0 ? '' : s.slice(0, i);
	},
	'substring-after': (c, a) => {
		const s = xpString(a[0](c)), t = xpString(a[1](c)),
			i = s.indexOf(t);
		return i < 0 ? '' : s.slice(i + t.length);
	},
	substring: (c, a) => {
		const from = Math.round(xpNumber(a[1](c))), to = a.length > 2 ?
			from + Math.round(xpNumber(a[2](c))) : Infinity;
		return list(xpString(a[0](c))).filter((x, i) => i + 1 >= from &&
			i + 1 < to).join('');
	},
	'string-length': (c, a) => list(xpString(xpFirst(c, a))).length,
	'normalize-space': (c, a) => xpString(xpFirst(c, a)).trim().replace(
		/[ \t\r\n]+/g, ' '),
	translate: (c, a) => {
		const from = list(xpString(a[1](c))), to = list(xpString(a[2](
			c)));
		return list(xpString(a[0](c))).map(x => from.includes(x) ? to[
			from.indexOf(x)] ?? '' : x).join('');
	},
	boolean: (c, a) => xpBool(a[0](c)),
	not: (c, a) => !xpBool(a[0](c)),
	true: () => true,
	false: () => false,
	lang: (c, a) => {
		const n = c.n.nodeType === 1 ? c.n : c.n.parentNode, l = n
			?.closest?.('[lang]')?.getAttribute('lang')
			.toLowerCase(), w = xpString(a[0](c)).toLowerCase();
		return l === w || !!l?.startsWith(w + '-');
	},
	number: (c, a) => xpNumber(xpFirst(c, a)),
	sum: (c, a) => a[0](c).reduce((s, n) => s + xpNumber([n]), 0),
	floor: (c, a) => Math.floor(xpNumber(a[0](c))),
	ceiling: (c, a) => Math.ceil(xpNumber(a[0](c))),
	round: (c, a) => Math.round(xpNumber(a[0](c))),
};
// Makes a function of an expression.
function xpRead(s) {
	const wrong = () => {
		throw new DOMException(`'${s}' is not a valid XPath expression.`,
			'SyntaxError');
	};
	const word = /\s*(?:(\d+\.?\d*|\.\d+)|("[^"]*"|'[^']*')|(\/\/|::|\.\.|!=|<=|>=|[()[\].@,/|+\-=<>*$])|((?:[\p{L}_][\p{L}\p{N}._-]*:)?(?:[\p{L}_][\p{L}\p{N}._-]*|\*)))/uy;
	const all = [];
	let at = 0;
	for (;;) {
		word.lastIndex = at;
		const m = word.exec(s);
		if (!m)
			break;
		at = word.lastIndex;
		const was = all[all.length - 1];
		const t = m[1] ? ['n', +m[1]] : m[2] ? ['s', m[2].slice(1, -1)]
			: m[3] ? ['o', m[3]] : ['w', m[4]];
		// * and "and" are operators if something's before them.
		if (was && !(was[0] === 'o' && !['.', '..', ')', ']', '*'].includes(
			was[1])) && was[0] !== 'x') {
			if (t[0] === 'w' && ['and', 'or', 'div', 'mod'].includes(
				t[1]) || t[1] === '*' && t[0] === 'o')
				t[0] = 'x';
		}
		all.push(t);
	}
	if (s.slice(at).trim())
		wrong();
	let i = 0;
	const is = (v, kind = 'o') => all[i]?.[0] === kind && all[i][1] === v;
	const take = (v, kind) => is(v, kind) && !!++i;
	const want = v => { if (!take(v)) wrong(); };
	const both = (ops, next, make) => () => {
		let a = next();
		for (;;) {
			const op = ops.find(([v, k]) => is(v, k));
			if (!op)
				return a;
			i++;
			const x = a, y = next();
			a = make(op[0], x, y);
		}
	};
	const TYPES = { node: 0, text: 3, comment: 8,
		'processing-instruction': 7 };
	function step() {
		if (take('.'))
			return n => [n];
		if (take('..'))
			return XP_AXES.parent;
		let axis = 'child', test;
		if (take('@'))
			axis = 'attribute';
		else if (all[i + 1]?.[1] === '::') {
			axis = all[i][1];
			i += 2;
		}
		const go = own(XP_AXES, axis) ? XP_AXES[axis] : wrong();
		const main = axis === 'attribute' ? 2 : 1;
		const t = all[i++] ?? wrong();
		if (t[1] === '*' && t[0] !== 's')
			test = n => n.nodeType === main;
		else if (t[0] !== 'w')
			wrong();
		else if (is('(') && own(TYPES, t[1])) {
			i++;
			const name = all[i]?.[0] === 's' ? all[i++][1] : null;
			want(')');
			const type = TYPES[t[1]];
			test = n => (!type || n.nodeType === type || type === 3
				&& n.nodeType === 4) && (name === null ||
				n.nodeName === name);
		} else {
			const [pre, name] = t[1].includes(':') ? t[1].split(':')
				: [null, t[1]], low = name.toLowerCase();
			test = n => n.nodeType === main && (pre === null ?
				n.nodeName === name || n instanceof HTMLElement
				&& n.localName === low || main === 2 && n.name
				=== low : n.prefix === pre || pre === 'svg' && n
				.namespaceURI?.endsWith('svg')) && (pre === null
				|| name === '*' || n.localName === name);
		}
		const tests = some();
		return n => tests.reduce(sift, go(n).filter(test));
	}
	const sift = (l, f) => l.filter((n, k) => {
		const v = f({ n, at: k + 1, size: l.length });
		return typeof v === 'number' ? v === k + 1 : xpBool(v);
	});
	function some() {
		const l = [];
		while (take('[')) {
			l.push(or());
			want(']');
		}
		return l;
	}
	const starts = () => all[i] && (all[i][0] === 'w' || all[i][0] === 'o'
		&& ['.', '..', '@', '*'].includes(all[i][1]));
	function steps(from) {
		const l = [];
		for (;;) {
			const f = step();
			l.push(f);
			if (take('//'))
				l.push(XP_AXES['descendant-or-self']);
			else if (!take('/'))
				break;
		}
		return c => l.reduce((set, f) => xpOrder(set.flatMap(f)),
			from(c));
	}
	function path() {
		const top = c => {
			let n = c.n.ownerElement ?? c.n;
			while (n.parentNode)
				n = n.parentNode;
			return [n];
		};
		if (take('//'))
			return steps(c => XP_AXES['descendant-or-self'](top(c)[
				0]));
		if (take('/'))
			return starts() ? steps(top) : top;
		const t = all[i] ?? wrong();
		let f = null;
		if (t[0] === 'n' || t[0] === 's') {
			i++;
			f = () => t[1];
		} else if (take('(')) {
			f = or();
			want(')');
		} else if (t[0] === 'w' && all[i + 1]?.[1] === '(' && all[i +
			1][0] === 'o' && !own(TYPES, t[1])) {
			if (!own(XP_CALLS, t[1]))
				wrong();
			i += 2;
			const a = [];
			while (!is(')')) {
				a.push(or());
				if (!take(','))
					break;
			}
			want(')');
			f = c => XP_CALLS[t[1]](c, a);
		}
		if (!f)
			return starts() ? steps(c => [c.n]) : wrong();
		const tests = some(), base = f;
		if (tests.length)
			f = c => tests.reduce(sift, base(c));
		if (take('//')) {
			const g = f;
			return steps(c => g(c).flatMap(XP_AXES[
				'descendant-or-self']));
		}
		return take('/') ? steps(f) : f;
	}
	const union = both([['|', 'o']], path, (o, a, b) => c => xpOrder([...a(
		c), ...b(c)]));
	const minus = () => {
		if (!take('-'))
			return union();
		const f = minus();
		return c => -xpNumber(f(c));
	};
	const times = both([['*', 'x'], ['div', 'x'], ['mod', 'x']], minus,
		(o, a, b) => c => {
			const x = xpNumber(a(c)), y = xpNumber(b(c));
			return o === '*' ? x * y : o === 'div' ? x / y : x % y;
		});
	const plus = both([['+', 'o'], ['-', 'o']], times, (o, a, b) => c => o
		=== '+' ? xpNumber(a(c)) + xpNumber(b(c)) : xpNumber(a(c)) -
		xpNumber(b(c)));
	const than = both([['<', 'o'], ['>', 'o'], ['<=', 'o'], ['>=', 'o']],
		plus, (o, a, b) => c => xpSame(o, a(c), b(c)));
	const equals = both([['=', 'o'], ['!=', 'o']], than, (o, a, b) => c =>
		xpSame(o, a(c), b(c)));
	const and = both([['and', 'x']], equals, (o, a, b) => c => xpBool(a(c))
		&& xpBool(b(c)));
	const or = both([['or', 'x']], and, (o, a, b) => c => xpBool(a(c)) ||
		xpBool(b(c)));
	const f = or();
	if (i < all.length)
		wrong();
	return f;
}
class XPathResult {
	#v; #i = 0;
	constructor(v, type) {
		if (type === undefined)
			throw new TypeError('Illegal constructor');
		const natural = isArray(v) ? 4 : typeof v === 'number' ? 1 :
			typeof v === 'string' ? 2 : 3;
		this.resultType = type || natural;
		if (this.resultType > 3 && !isArray(v))
			throw new TypeError(
				"The result can't be made into nodes.");
		this.#v = v;
	}
	#only(ok) {
		if (!ok)
			throw new TypeError('The result is of another type.');
		return this.#v;
	}
	get numberValue() { return xpNumber(this.#only(this.resultType === 1)); }
	get stringValue() { return xpString(this.#only(this.resultType === 2)); }
	get booleanValue() { return xpBool(this.#only(this.resultType === 3)); }
	get singleNodeValue() { return this.#only(this.resultType > 7)[0] ??
		null; }
	get snapshotLength() { return this.#only(this.resultType === 6 || this
		.resultType === 7).length; }
	get invalidIteratorState() { return false; }
	snapshotItem(i) { return this.#only(this.resultType === 6 || this
		.resultType === 7)[i] ?? null; }
	iterateNext() { return this.#only(this.resultType === 4 || this
		.resultType === 5)[this.#i++] ?? null; }
}
['ANY', 'NUMBER', 'STRING', 'BOOLEAN', 'UNORDERED_NODE_ITERATOR',
	'ORDERED_NODE_ITERATOR', 'UNORDERED_NODE_SNAPSHOT',
	'ORDERED_NODE_SNAPSHOT', 'ANY_UNORDERED_NODE', 'FIRST_ORDERED_NODE']
	.forEach((k, i) => {
		for (const o of [XPathResult, XPathResult.prototype])
			defineProperty(o, k + '_TYPE', { value: i, enumerable:
				true });
	});
class XPathExpression {
	#f;
	constructor(f) { this.#f = f; }
	evaluate(n, type = 0) {
		return new XPathResult(this.#f({ n, at: 1, size: 1 }), type);
	}
}
class XPathEvaluator {
	createExpression(s) { return new XPathExpression(xpRead(text(s))); }
	createNSResolver(n) { return n; }
	evaluate(s, n, names, type) {
		return this.createExpression(s).evaluate(n, type);
	}
}
give(XPathResult, XPathExpression, XPathEvaluator);
for (const k of ['createExpression', 'createNSResolver', 'evaluate'])
	Document.prototype[k] = XPathEvaluator.prototype[k];

// ---- Watching for changes ----

const waiting = new Set();
let watchers = 0;
class MutationRecord {}
class MutationObserver {
	#f; #at = new Set(); #records = [];
	constructor(f) {
		if (typeof f !== 'function')
			throw new TypeError("parameter 1 is not of type " +
				"'Function'.");
		this.#f = f;
	}
	observe(n, how) {
		how = { ...how };
		if (how.attributeOldValue || how.attributeFilter)
			how.attributes ??= true;
		if (how.characterDataOldValue)
			how.characterData ??= true;
		if (!how.childList && !how.attributes && !how.characterData)
			throw new TypeError('The options object must set at ' +
				"least one of 'attributes', 'characterData', " +
				"or 'childList' to true.");
		const all = n[WATCH] ?? (hidden(n, WATCH, new Map()), n[WATCH]);
		all.set(this, how);
		this.#at.add(n);
		if (!watchers++)
			$.watch(true);
	}
	disconnect() {
		for (const n of this.#at)
			n[WATCH].delete(this);
		this.#at.clear();
		this.#records = [];
	}
	takeRecords() {
		const r = this.#records;
		this.#records = [];
		return r;
	}
	static add(o, r) {
		o.#records.push(r);
		if (!waiting.size)
			soon(() => {
				const all = [...waiting];
				waiting.clear();
				for (const x of all)
					tellAll(x);
			});
		waiting.add(o);
	}
	static tell(o) {
		const r = o.takeRecords();
		if (!r.length)
			return;
		try {
			o.#f.call(o, r, o);
		} catch (e) {
			report(e);
		}
	}
}
const addRecord = MutationObserver.add, tellAll = MutationObserver.tell;
delete MutationObserver.add;
delete MutationObserver.tell;
function nodes(all = []) {
	const l = list(all);
	l.item = i => l[i] ?? null;
	return l;
}
function mutated(type, target, added, removed, prev, next, old) {
	const who = new Map();
	for (let n = target; n; n = n.parentNode)
		n[WATCH]?.forEach((how, o) => {
			if (!how[type] || (n !== target && !how.subtree))
				return;
			if (type === 'attributes' && how.attributeFilter &&
				!list(how.attributeFilter).includes(prev))
				return;
			who.set(o, who.get(o) || !!how[type === 'attributes' ?
				'attributeOldValue' :
				'characterDataOldValue']);
		});
	for (const [o, wants] of who) {
		const r = new MutationRecord(), isAttr = type === 'attributes';
		assign(r, { type, target, addedNodes: nodes(added),
			removedNodes: nodes(removed),
			previousSibling: isAttr ? null : prev,
			nextSibling: next, attributeName: isAttr ? prev : null,
			attributeNamespace: null, oldValue: wants ? old ?? null
			: null });
		addRecord(o, r);
	}
}

const looking = new Set();	// observers of where things are
class IntersectionObserver {
	#f; #at = new Map(); #margin; #steps; #how;
	constructor(f, how) {
		if (typeof f !== 'function')
			throw new TypeError("parameter 1 is not of type " +
				"'Function'.");
		this.#f = f;
		this.#how = how ?? {};
		const t = how?.threshold ?? 0;
		this.#steps = (isArray(t) ? t.map(Number) : [+t]).sort((a, b) =>
			a - b);
		const m = text(how?.rootMargin ?? '0px').trim().split(/\s+/)
			.map(s => s.endsWith('%') ? { p: parseFloat(s) / 100 }
			: parseFloat(s) || 0);
		this.#margin = [m[0], m[1] ?? m[0], m[2] ?? m[0], m[3] ?? m[1]
			?? m[0]];
	}
	get root() { return this.#how.root ?? null; }
	get rootMargin() { return this.#how.rootMargin ?? '0px 0px 0px 0px'; }
	get thresholds() { return this.#steps; }
	observe(el) {
		if (!(el instanceof Element))
			throw new TypeError("parameter 1 is not of type " +
				"'Element'.");
		if (!this.#at.has(el))
			this.#at.set(el, -1);
		looking.add(this);
		look();
	}
	unobserve(el) {
		this.#at.delete(el);
		if (!this.#at.size)
			looking.delete(this);
	}
	disconnect() { this.#at.clear(); looking.delete(this); }
	takeRecords() { return []; }
	_look() {
		const root = this.root, all = [], now = $.now() - begun;
		const [w, h] = $.window(false);
		const r = root instanceof Element ? $.box(root) ?? [0, 0, 0, 0]
			: [0, 0, w, h];
		const m = this.#margin.map((v, i) => typeof v === 'number' ? v :
			v.p * r[i % 2 ? 2 : 3]);
		const x0 = r[0] - m[3], y0 = r[1] - m[0], x1 = r[0] + r[2] +
			m[1], y1 = r[1] + r[3] + m[2];
		for (const [el, was] of this.#at) {
			const b = el.isConnected ? $.box(el) : null;
			let part = 0, on = false, cut = [0, 0, 0, 0];
			if (b) {
				const cx0 = Math.max(b[0], x0), cy0 = Math.max(
					b[1], y0), cx1 = Math.min(b[0] + b[2],
					x1), cy1 = Math.min(b[1] + b[3], y1);
				on = cx1 >= cx0 && cy1 >= cy0;
				if (on) {
					cut = [cx0, cy0, cx1 - cx0, cy1 - cy0];
					const area = b[2] * b[3];
					part = area ? cut[2] * cut[3] / area :
						1;
				}
			}
			const at = on ? 1 + this.#steps.filter(s => part >= s)
				.length : 0;
			if (at === was)
				continue;
			this.#at.set(el, at);
			if (was === -1 || at > 1 || was > 1)
				all.push({ target: el, isIntersecting: at > 1,
					intersectionRatio: part, time: now,
					boundingClientRect: new DOMRect(...b ??
						[]),
					intersectionRect: new DOMRect(...cut),
					rootBounds: new DOMRect(x0, y0, x1 -
						x0, y1 - y0),
					__proto__: IntersectionObserverEntry
						.prototype });
		}
		if (all.length)
			safely(() => this.#f.call(this, all, this));
	}
}
class IntersectionObserverEntry {}
get(IntersectionObserverEntry.prototype, 'intersectionRatio', () => 0);
get(IntersectionObserverEntry.prototype, 'isIntersecting', () => false);
delete IntersectionObserverEntry.prototype.intersectionRatio;
class ResizeObserverEntry {}
class ResizeObserver {
	#f; #at = new Map();
	constructor(f) { this.#f = f; }
	observe(el) {
		this.#at.set(el, null);
		looking.add(this);
		look();
	}
	unobserve(el) {
		this.#at.delete(el);
		if (!this.#at.size)
			looking.delete(this);
	}
	disconnect() { this.#at.clear(); looking.delete(this); }
	_look() {
		const all = [];
		for (const [el, was] of this.#at) {
			const b = el.isConnected ? $.box(el) : null;
			const w = b?.[6] ?? 0, h = b?.[7] ?? 0;
			if (was ? was[0] === w && was[1] === h : !b)
				continue;
			this.#at.set(el, [w, h]);
			const s = b ? $.style(el, true) : null, n = k =>
				parseFloat(s?.[k]) || 0;
			const pl = n('paddingLeft'), pt = n('paddingTop');
			const cw = Math.max(0, w - pl - n('paddingRight') -
				n('borderLeftWidth') - n('borderRightWidth')),
				ch = Math.max(0, h - pt - n('paddingBottom') -
				n('borderTopWidth') - n('borderBottomWidth'));
			const e = new ResizeObserverEntry();
			assign(e, { target: el, contentRect: new DOMRect(pl, pt,
				cw, ch), contentBoxSize: [{ inlineSize: cw,
				blockSize: ch }], borderBoxSize: [{ inlineSize:
				w, blockSize: h }],
				devicePixelContentBoxSize: [{ inlineSize: cw,
				blockSize: ch }] });
			all.push(e);
		}
		if (all.length)
			safely(() => this.#f.call(this, all, this));
	}
}
for (const c of [IntersectionObserver, ResizeObserver])
	defineProperty(c.prototype, '_look', { enumerable: false,
		configurable: false });
function safely(f) {
	try {
		return f();
	} catch (e) {
		report(e);
	}
}
let lookAsked = false;
function look() {
	$.look(looking.size > 0);
	if (lookAsked)
		return;
	lookAsked = true;
	window.requestAnimationFrame(laid);
}
// Things may be elsewhere now.
function laid() {
	lookAsked = false;
	for (const o of looking)
		o._look();
	$.look(looking.size > 0);
}
// Who waits for marks and the like
const timing = new Set();
let timed = false;
class PerformanceObserverEntryList {
	#all;
	constructor(key, all) { closed(key); this.#all = all; }
	getEntries() { return [...this.#all]; }
	getEntriesByType(t) { return this.#all.filter(m => m.entryType === t); }
	getEntriesByName(k, t) {
		return this.#all.filter(m => m.name === k && (t === undefined ||
			m.entryType === t));
	}
}
class PerformanceObserver {
	static supportedEntryTypes = freeze(['mark', 'measure', 'navigation']);
	#f; #kinds = new Set(); #new = [];
	constructor(f) {
		if (typeof f !== 'function')
			throw new TypeError('parameter 1 is not of type ' +
				"'Function'.");
		this.#f = f;
	}
	observe(how) {
		if (!how?.type && !how?.entryTypes)
			throw new TypeError("An observe() call must include " +
				"either entryTypes or type arguments.");
		for (const k of how.type ? [how.type] : how.entryTypes) {
			this.#kinds.add(text(k));
			if (how.buffered || k === 'navigation')
				for (const e of performance.getEntriesByType(k))
					this._add(e);
		}
		timing.add(this);
	}
	disconnect() { timing.delete(this); this.#new = []; }
	takeRecords() { return this.#new.splice(0); }
	_add(e) {
		if (!this.#kinds.has(e.entryType))
			return;
		this.#new.push(e);
		if (timed)
			return;
		timed = true;
		window.setTimeout(() => {
			timed = false;
			for (const o of timing)
				o._tell();
		}, 0);
	}
	_tell() {
		const all = this.takeRecords();
		if (all.length)
			this.#f.call(this, new PerformanceObserverEntryList(
				TRUSTED, all), this);
	}
}

// ---- Addresses ----

const usual = { 'http:': '80', 'https:': '443', 'ftp:': '21', 'ws:': '80',
	'wss:': '443' };
function split(s) {
	const m = /^([a-z][a-z0-9+.-]*:)(?:\/\/(?:([^\/?#:@]*)(?::([^\/?#@]*))?@)?(\[[^\]]*\]|[^\/?#:]*)(?::(\d*))?)?([^?#]*)(\?[^#]*)?(#[^]*)?$/i
		.exec(s);
	if (!m)
		return null;
	const protocol = m[1].toLowerCase(), known = protocol in usual;
	if (known && !m[4])
		return null;
	const port = m[5] && m[5] !== usual[protocol] ? String(+m[5]) : '';
	if (+port > 65535)
		return null;
	const hostname = known ? (m[4] ?? '').toLowerCase() : m[4] ?? '';
	const host = hostname + (port && ':' + port);
	return { protocol, username: m[2] ?? '', password: m[3] ?? '',
		hostname, port, host, pathname: m[6] || (known ? '/' : ''),
		search: m[7] && m[7] !== '?' ? m[7] : '',
		hash: m[8] && m[8] !== '#' ? m[8] : '',
		slashes: known || m[4] !== undefined,
		origin: known ? `${protocol}//${host}` : 'null' };
}
const fix = (s, set) => s.replace(set, c => encodeURIComponent(c).replace(
	/'/g, '%27')).replace(/[\ud800-\udfff]/g, '%EF%BF%BD');
const encodePath = s => fix(s, /[\0-\x20"<>`{}\x7f]|[^\0-\x7f]+/g),
	encodeQuery = s => fix(s, /[\0-\x20"'<>\x7f]|[^\0-\x7f]+/g),
	encodeHash = s => fix(s, /[\0-\x20"<>`\x7f]|[^\0-\x7f]+/g);
class URL {
	#u; #params = null;
	constructor(s, base) {
		s = text(s).trim().replace(/[\t\n\r]/g, '');
		let u = null;
		if (/^[a-z][a-z0-9+.-]*:/i.test(s) && (base === undefined ||
			!/^(https?|ftp):(?!\/\/)/i.test(s)))
			u = split(/^(https?|ftp|wss?):/i.test(s) ? s.replace(
				/^([a-z]+:)[\/\\]*([^\/\\?#]*)([^?#]*)/i,
				(m, a, b, c) => `${a}//${b}${c.replace(/\\/g,
				'/')}`) : s);
		else if (base !== undefined) {
			const b = new URL(base);
			const j = $.join(b.href, s);
			u = j === null ? null : split(j);
		}
		if (!u)
			throw new TypeError(`Failed to construct 'URL': ` +
				`Invalid URL`);
		if (u.protocol in usual) {
			u.pathname = tidy(encodePath(u.pathname));
			if (/[^\0-\x7f]/.test(u.hostname)) {
				const j = $.join(`${u.protocol}//${u
					.hostname}/`, '/');
				u.hostname = split(j ?? '')?.hostname ??
					u.hostname;
				u.host = u.hostname + (u.port && ':' + u.port);
				u.origin = `${u.protocol}//${u.host}`;
			}
			if (/[\s<>\\^|%]/.test(u.hostname))
				throw new TypeError("Failed to construct " +
					"'URL': Invalid URL");
		}
		u.search = encodeQuery(u.search);
		u.hash = encodeHash(u.hash);
		this.#u = u;
	}
	static canParse(s, base) { return URL.parse(s, base) !== null; }
	static parse(s, base) {
		try {
			return new URL(s, base);
		} catch {
			return null;
		}
	}
	static createObjectURL(b) {
		const url = `blob:${origin}/${uuid()}`;
		if (b instanceof MediaSource) {
			sourceUrls.set(url, b);
			return url;
		}
		$.blob(url, b.type || 'application/octet-stream',
			bytesOf(b).slice().buffer);
		blobs.set(url, b);
		return url;
	}
	static revokeObjectURL(url) {
		if (sourceUrls.delete(text(url)))
			return;
		$.blob(text(url), '');
		blobs.delete(url);
	}
	get href() {
		const u = this.#u;
		return u.protocol + (u.slashes ? '//' + (u.username ||
			u.password ? u.username + (u.password && ':' +
			u.password) + '@' : '') + u.host : '') + u.pathname +
			u.search + u.hash;
	}
	set href(v) {
		this.#u = new URL(v).#u;
		this.#sync();
	}
	get origin() {
		return this.#u.protocol === 'blob:' ? split(this.#u.pathname)
			?.origin ?? 'null' : this.#u.origin;
	}
	get protocol() { return this.#u.protocol; }
	set protocol(v) {
		const p = text(v).replace(/:.*/s, '').toLowerCase() + ':';
		if (p in usual === this.#u.protocol in usual)
			this.#u.protocol = p;
		this.#host(this.#u.hostname, this.#u.port);
	}
	#host(name, port) {
		const u = this.#u;
		u.hostname = name;
		u.port = port === usual[u.protocol] ? '' : port;
		u.host = u.hostname + (u.port && ':' + u.port);
		u.origin = u.protocol in usual ? `${u.protocol}//${u.host}` :
			'null';
	}
	get username() { return this.#u.username; }
	set username(v) { this.#u.username = encodeURIComponent(v); }
	get password() { return this.#u.password; }
	set password(v) { this.#u.password = encodeURIComponent(v); }
	get host() { return this.#u.host; }
	set host(v) {
		const m = /^([^:\/?#]+)(?::(\d+))?/.exec(v);
		if (m)
			this.#host(m[1].toLowerCase(), m[2] ?? this.#u.port);
	}
	get hostname() { return this.#u.hostname; }
	set hostname(v) {
		if (/^[^:\/?#\s]+$/.test(v))
			this.#host(text(v).toLowerCase(), this.#u.port);
	}
	get port() { return this.#u.port; }
	set port(v) {
		this.#host(this.#u.hostname, /^\d+/.exec(v)?.[0] ?? '');
	}
	get pathname() { return this.#u.pathname; }
	set pathname(v) {
		v = encodePath(text(v)).replace(/[?#]/g, encodeURIComponent);
		this.#u.pathname = this.#u.slashes ? tidy(v[0] === '/' ? v :
			'/' + v) : v;
	}
	get search() { return this.#u.search; }
	set search(v) {
		v = encodeQuery(text(v).replace(/^\?/, '')).replace(/#/g,
			'%23');
		this.#u.search = v && '?' + v;
		this.#sync();
	}
	get hash() { return this.#u.hash; }
	set hash(v) {
		v = encodeHash(text(v).replace(/^#/, ''));
		this.#u.hash = v && '#' + v;
	}
	#sync() {
		if (this.#params)
			setParams(this.#params, this.#u.search);
	}
	get searchParams() {
		return this.#params ??= makeParams(this.#u.search, s => {
			this.#u.search = s && '?' + s;
		});
	}
	toString() { return this.href; }
	toJSON() { return this.href; }
}
const blobs = new Map();
function tidy(p) {
	if (!/\/\.|%2e/i.test(p))
		return p;
	const out = [], all = p.split('/').slice(1);
	all.forEach((s, i) => {
		const t = s.replace(/%2e/gi, '.'), last = i === all.length - 1;
		if (t === '..') {
			out.pop();
			if (last)
				out.push('');
		} else if (t === '.') {
			if (last)
				out.push('');
		} else
			out.push(s);
	});
	return '/' + out.join('/');
}
const plus = s => {
	s = s.replace(/\+/g, ' ');
	if (!s.includes('%'))
		return s;
	try {
		return decodeURIComponent(s);
	} catch {
		return s.replace(/(?:%[0-9a-f]{2})+/gi, m => {
			const b = Uint8Array.from(m.slice(1).split('%'), h =>
				parseInt(h, 16));
			return $.decode(b.buffer, 0, b.length, 'utf-8');
		});
	}
};
const formEncode = s => encodeURIComponent(s.replace(/[\ud800-\udbff](?![\udc00-\udfff])|(?<![\ud800-\udbff])[\udc00-\udfff]/g,
	'\ufffd')).replace(/%20/g, '+').replace(/[!'()~]/g, c => '%' +
	c.charCodeAt(0).toString(16).toUpperCase());
class URLSearchParams {
	#all = []; #tell = null;
	constructor(from = '') {
		if (from !== null && typeof from === 'object') {
			if (typeof from[Symbol.iterator] === 'function')
				for (const p of from) {
					const [k, v, ...more] = p;
					if (v === undefined || more.length)
						throw new TypeError('Each ' +
							'query pair must be ' +
							'an iterable [name, ' +
							'value] tuple');
					this.#all.push([text(k), text(v)]);
				}
			else
				for (const k of Object.keys(from))
					this.#all.push([k, text(from[k])]);
		} else
			this.#read(text(from));
	}
	#read(s) {
		this.#all = s.replace(/^\?/, '').split('&').filter(p => p).map(
			p => {
				const i = p.indexOf('=');
				return i < 0 ? [plus(p), ''] : [plus(p.slice(0,
					i)), plus(p.slice(i + 1))];
			});
	}
	static make(s, tell) {
		const p = new URLSearchParams(s);
		p.#tell = tell;
		return p;
	}
	static put(p, s) { p.#read(s); }
	#changed() { this.#tell?.(this.toString()); }
	get size() { return this.#all.length; }
	append(k, v) { this.#all.push([text(k), text(v)]); this.#changed(); }
	delete(k, v) {
		k = text(k);
		this.#all = this.#all.filter(p => p[0] !== k || (v !== undefined
			&& p[1] !== text(v)));
		this.#changed();
	}
	get(k) { return this.#all.find(p => p[0] === text(k))?.[1] ?? null; }
	getAll(k) {
		return this.#all.filter(p => p[0] === text(k)).map(p => p[1]);
	}
	has(k, v) {
		return this.#all.some(p => p[0] === text(k) && (v === undefined
			|| p[1] === text(v)));
	}
	set(k, v) {
		const p = this.#all.find(q => q[0] === text(k));
		if (p) {
			p[1] = text(v);
			this.#all = this.#all.filter(q => q === p || q[0] !==
				p[0]);
		} else
			this.#all.push([text(k), text(v)]);
		this.#changed();
	}
	sort() {
		this.#all.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 :
			0);
		this.#changed();
	}
	forEach(f, self) {
		for (const [k, v] of [...this.#all])
			f.call(self, v, k, this);
	}
	*entries() {
		for (let i = 0; i < this.#all.length; i++)
			yield [...this.#all[i]];
	}
	*keys() { for (const p of this.entries()) yield p[0]; }
	*values() { for (const p of this.entries()) yield p[1]; }
	[Symbol.iterator]() { return this.entries(); }
	toString() {
		return this.#all.map(([k, v]) => `${formEncode(k)}=${formEncode(
			v)}`).join('&');
	}
}
const makeParams = URLSearchParams.make, setParams = URLSearchParams.put;
delete URLSearchParams.make;
delete URLSearchParams.put;

class Location {
	constructor(key) { closed(key); }
	get href() { return $.url(false); }
	set href(v) { go(v); }
	assign(v) { go(v); }
	replace(v) { go(v, true); }
	reload() { $.step(0); }
	toString() { return this.href; }
	get ancestorOrigins() { return kin.parent ? [kin.parent] : []; }
	get origin() { return split($.url(false))?.origin ?? 'null'; }
}
for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search',
	'hash'])
	get(Location.prototype, k, function () {
		return split($.url(false))?.[k] ?? '';
	}, function (v) {
		const u = new URL($.url(false));
		u[k] = v;
		if (k === 'hash' && u.hash === this.hash)
			return;
		go(u.href);
	});
function go(v, replace = false) {
	v = text(v).trim();
	if (/^javascript:/i.test(v)) {
		(0, eval)(decodeURIComponent(v.slice(11)));
		return;
	}
	const u = v.startsWith('blob:') ? v : $.join($.url(true), v);
	if (u === null)
		fail('SyntaxError', `'${v}' is not a valid URL.`);
	$.go(u, replace || $.ready() < 2, false);
}
const location = new Location(TRUSTED);
// Whose rights the page has: it's not always at its address.
const origin = kin.own ? location.origin : kin.origin ?? 'null';

class History {
	#state = null; #said = null;
	constructor(key) { closed(key); }
	get length() { return $.past()[0]; }
	get state() {
		const s = $.past()[1];
		if (s !== this.#said) {
			this.#said = s;
			this.#state = s ? JSON.parse(s) : null;
		}
		return this.#state;
	}
	get scrollRestoration() { return this[KEEP] ?? 'auto'; }
	set scrollRestoration(v) { hidden(this, KEEP, v); }
	back() { $.step(-1); }
	forward() { $.step(1); }
	go(n = 0) { $.step(+n || 0); }
	#put(state, url, replace) {
		const s = JSON.stringify(state ?? null) ?? 'null';
		const u = url === undefined || url === null ? $.url(false) :
			$.join($.url(true), text(url));
		if (u === null)
			fail('SecurityError', 'That is not a valid URL.');
		$.push(u, s, replace);
		this.#said = s;
		this.#state = structuredClone(state ?? null);
	}
	pushState(state, title, url) { this.#put(state, url, false); }
	replaceState(state, title, url) { this.#put(state, url, true); }
}
const history = new History(TRUSTED);

// ---- Bytes ----

function bytes(v) {
	if (v instanceof ArrayBuffer)
		return new Uint8Array(v);
	if (ArrayBuffer.isView(v))
		return new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
	return null;
}
const utf8 = s => new Uint8Array($.encode(s));
const fromUtf8 = b => $.decode(b.buffer, b.byteOffset, b.byteLength, 'utf-8');
const BYTES = Symbol('bytes');
class Blob {
	constructor(parts = [], how) {
		if (typeof parts !== 'object' || parts === null)
			throw new TypeError('The provided value cannot be ' +
				'converted to a sequence.');
		const all = [];
		let n = 0;
		for (const p of parts) {
			const b = bytes(p) ?? p?.[BYTES] ?? utf8(text(p));
			all.push(b);
			n += b.length;
		}
		const whole = new Uint8Array(n);
		n = 0;
		for (const b of all) {
			whole.set(b, n);
			n += b.length;
		}
		hidden(this, BYTES, whole);
		hidden(this, '_type', /^[\x20-\x7e]*$/.test(how?.type ?? '') ?
			text(how?.type ?? '').toLowerCase() : '');
	}
	get size() { return this[BYTES].length; }
	get type() { return this._type; }
	slice(a, b, type = '') {
		return new Blob([this[BYTES].slice(a, b)], { type });
	}
	arrayBuffer() { return Promise.resolve(this[BYTES].slice().buffer); }
	bytes() { return Promise.resolve(this[BYTES].slice()); }
	text() { return Promise.resolve(fromUtf8(this[BYTES])); }
	stream() { return streamOf(this[BYTES]); }
}
const bytesOf = b => b[BYTES];
class File extends Blob {
	constructor(parts, name, how) {
		super(parts, how);
		hidden(this, '_name', text(name));
		hidden(this, '_when', how?.lastModified ?? Date.now());
	}
	get name() { return this._name; }
	get lastModified() { return this._when; }
	get webkitRelativePath() { return ''; }
}
class FileList {
	constructor(key, all = []) {
		closed(key);
		hidden(this, KEEP, all);
		assign(this, all);
	}
	get length() { return this[KEEP].length; }
	item(i) { return this[KEEP][i] ?? null; }
	[Symbol.iterator]() { return this[KEEP][Symbol.iterator](); }
}
class FileReader extends EventTarget {
	constructor() {
		super();
		hidden(this, '_', { state: 0, result: null });
	}
	get readyState() { return this._.state; }
	get result() { return this._.result; }
	get error() { return null; }
	#read(b, make2) {
		if (!(b instanceof Blob))
			throw new TypeError("parameter 1 is not of type " +
				"'Blob'.");
		if (this._.state === 1)
			fail('InvalidStateError', 'It is busy reading.');
		const s = this._ = { state: 1, result: null };
		later(() => {
			if (this._ !== s)
				return;
			const how = { loaded: b.size, total: b.size,
				lengthComputable: true };
			dispatch(this, new ProgressEvent('loadstart', how));
			s.state = 2;
			s.result = make2(b[BYTES]);
			for (const t of ['progress', 'load', 'loadend'])
				dispatch(this, new ProgressEvent(t, how), true);
		});
	}
	readAsText(b, how = 'utf-8') {
		this.#read(b, x => $.decode(x.buffer, x.byteOffset, x.length,
			how));
	}
	readAsArrayBuffer(b) { this.#read(b, x => x.slice().buffer); }
	readAsBinaryString(b) { this.#read(b, binary); }
	readAsDataURL(b) {
		this.#read(b, x => `data:${b.type ||
			'application/octet-stream'};base64,${window.btoa(binary(
			x))}`);
	}
	abort() { hidden(this, '_', { state: 2, result: null }); }
}
handlers(FileReader.prototype, ['loadstart', 'progress', 'load', 'abort',
	'error', 'loadend']);
numbers(FileReader, { EMPTY: 0, LOADING: 1, DONE: 2 });
function binary(b) {
	let s = '';
	for (let i = 0; i < b.length; i += 4096)
		s += String.fromCharCode(...b.subarray(i, i + 4096));
	return s;
}
class TextEncoder {
	get encoding() { return 'utf-8'; }
	encode(s = '') { return utf8(text(s)); }
	encodeInto(s, to) {
		const b = utf8(s);
		let n = Math.min(b.length, to.length);
		while (n > 0 && n < b.length && (b[n] & 0xc0) === 0x80)
			n--;
		to.set(b.subarray(0, n));
		return { read: fromUtf8(b.subarray(0, n)).length, written: n };
	}
}
class TextDecoder {
	#left = null; #name; #fatal; #bom;
	constructor(name = 'utf-8', how) {
		this.#name = text(name).trim().toLowerCase().replace(/^utf8$/,
			'utf-8');
		if (!/^[-\w:]+$/.test(this.#name))
			throw new RangeError(`The encoding label provided ` +
				`('${name}') is invalid.`);
		this.#fatal = !!how?.fatal;
		this.#bom = !!how?.ignoreBOM;
	}
	get encoding() { return this.#name; }
	get fatal() { return this.#fatal; }
	get ignoreBOM() { return this.#bom; }
	decode(v, how) {
		let b = v === undefined ? new Uint8Array(0) : bytes(v);
		if (!b)
			throw new TypeError('The provided value is not of ' +
				'type ArrayBuffer or ArrayBufferView.');
		if (this.#left) {
			const all = new Uint8Array(this.#left.length +
				b.length);
			all.set(this.#left);
			all.set(b, this.#left.length);
			b = all;
			this.#left = null;
		}
		if (how?.stream && this.#name === 'utf-8') {
			// Don't cut a letter in half.
			let n = b.length;
			for (let i = 1; i <= 3 && i <= b.length; i++) {
				const c = b[b.length - i];
				if ((c & 0xc0) === 0x80)
					continue;
				if (i < (c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >=
					0xc0 ? 2 : 1))
					n = b.length - i;
				break;
			}
			this.#left = n < b.length ? b.slice(n) : null;
			b = b.subarray(0, n);
		}
		const s = $.decode(b.buffer, b.byteOffset, b.length,
			this.#name);
		if (this.#fatal && s.includes('\ufffd') && fromUtf8(utf8(s))
			=== s && utf8(s).length !== b.length)
			throw new TypeError('The encoded data was not valid.');
		return s;
	}
}
const digits = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz' +
	'0123456789+/';
const base64 = {
	btoa(s) {
		s = text(s);
		const out = [];
		for (let i = 0; i < s.length; i += 3) {
			const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c =
				s.charCodeAt(i + 2);
			if (a > 255 || b > 255 || c > 255)
				fail('InvalidCharacterError', 'The string to ' +
					'be encoded contains characters ' +
					'outside of the Latin1 range.');
			const v = a << 16 | (b || 0) << 8 | (c || 0);
			out.push(digits[v >> 18], digits[v >> 12 & 63], i + 1 <
				s.length ? digits[v >> 6 & 63] : '=', i + 2 <
				s.length ? digits[v & 63] : '=');
		}
		return out.join('');
	},
	atob(s) {
		s = text(s).replace(/[\t\n\f\r ]/g, '');
		if (s.length % 4 === 0)
			s = s.replace(/==?$/, '');
		if (s.length % 4 === 1 || /[^A-Za-z0-9+/]/.test(s))
			fail('InvalidCharacterError', 'The string to be ' +
				'decoded is not correctly encoded.');
		const out = [];
		for (let i = 0; i < s.length; i += 4) {
			let v = 0;
			for (let k = 0; k < 4; k++)
				v = v << 6 | (i + k < s.length ? digits.indexOf(
					s[i + k]) : 0);
			out.push(String.fromCharCode(v >> 16));
			if (i + 2 < s.length)
				out.push(String.fromCharCode(v >> 8 & 255));
			if (i + 3 < s.length)
				out.push(String.fromCharCode(v & 255));
		}
		return out.join('');
	},
};
defineProperties(window, Object.getOwnPropertyDescriptors(base64));

// ---- Streams ----

const STREAM = Symbol('stream');
// A promise that others keep, without a complaint if nobody listens
function promised() {
	let ok, no;
	const p = new Promise((a, b) => { ok = a; no = b; });
	p.catch(nothing);
	return { p, ok, no };
}
const typeFail = why => Promise.reject(new TypeError(why));
// How much there may be before it's enough
function strategy(how, most) {
	const h = how?.highWaterMark === undefined ? most :
		+how.highWaterMark;
	if (h !== h || h < 0)
		throw new RangeError('Invalid highWaterMark');
	const size = how?.size;
	if (size !== undefined && typeof size !== 'function')
		throw new TypeError('size is not a function');
	return { most: h, size: v => size === undefined ? 1 : +size(v) };
}

const room = s => s.state === 'open' ? s.most - s.total : s.state ===
	'failed' ? null : 0;
// Ask the source for more, unless there's enough or it's at it.
function streamPull(s) {
	if (s.state !== 'open' || s.closing || !s.started || !(s.waits.length ||
		room(s) > 0))
		return;
	if (s.pulling) {
		s.again = true;
		return;
	}
	s.pulling = true;
	new Promise(ok => ok(s.source.pull?.(s.control))).then(() => {
		s.pulling = false;
		if (s.again) {
			s.again = false;
			streamPull(s);
		}
	}, e => streamFail(s, e));
}
function streamPut(s, v) {
	if (s.state !== 'open' || s.closing)
		throw new TypeError('The stream is closed.');
	const w = s.waits.shift();
	if (w)
		w(v, false);
	else {
		let n;
		try {
			n = s.bytes ? v.byteLength : s.size(v);
			if (n !== n || n < 0 || n === Infinity)
				throw new RangeError('Invalid size');
		} catch (e) {
			streamFail(s, e);
			throw e;
		}
		s.queue.push({ v, n });
		s.total += n;
	}
	streamPull(s);
}
function streamClose(s) {
	if (s.state !== 'open' || s.closing)
		throw new TypeError('The stream is closed.');
	s.closing = true;
	if (!s.queue.length)
		streamEnd(s);
}
function streamEnd(s) {
	s.state = 'closed';
	for (const w of s.waits.splice(0))
		w(undefined, true);
	s.reader?.closed.ok();
}
function streamFail(s, e) {
	if (s.state !== 'open')
		return;
	s.state = 'failed';
	s.why = e;
	s.queue = [];
	s.total = 0;
	for (const w of s.waits.splice(0))
		w(undefined, true, e, true);
	s.reader?.closed.no(e);
}
// The next one, for f(value, done, why, failed)
function streamTake(s, f) {
	s.used = true;
	if (s.state === 'closed')
		f(undefined, true);
	else if (s.state === 'failed')
		f(undefined, true, s.why, true);
	else if (s.queue.length) {
		const { v, n } = s.queue.shift();
		s.total -= n;
		if (s.closing && !s.queue.length)
			streamEnd(s);
		else
			streamPull(s);
		f(v, false);
	} else {
		s.waits.push(f);
		streamPull(s);
	}
}
function streamCancel(s, why) {
	s.used = true;
	if (s.state === 'failed')
		return Promise.reject(s.why);
	if (s.state === 'closed')
		return Promise.resolve();
	s.queue = [];
	s.total = 0;
	streamEnd(s);
	return new Promise(ok => ok(s.source.cancel?.(why))).then(nothing);
}

class ReadableStreamDefaultController {
	get desiredSize() { return room(this[STREAM]); }
	enqueue(v) { streamPut(this[STREAM], v); }
	close() { streamClose(this[STREAM]); }
	error(e) { streamFail(this[STREAM], e); }
}
class ReadableByteStreamController {
	get byobRequest() { return null; }
	get desiredSize() { return room(this[STREAM]); }
	enqueue(v) {
		const b = bytes(v);
		if (!b || !b.length)
			throw new TypeError('It has to be a view of some bytes.');
		streamPut(this[STREAM], b);
	}
	close() { streamClose(this[STREAM]); }
	error(e) { streamFail(this[STREAM], e); }
}
class ReadableStream {
	constructor(source, how) {
		source ??= {};
		if (source.type !== undefined && text(source.type) !== 'bytes')
			throw new TypeError('Invalid type is specified.');
		const all = source.type !== undefined;
		const s = { source, ...strategy(how, all ? 0 : 1), bytes: all,
			queue: [], total: 0, waits: [], state: 'open', reader:
			null, control: create((all ? ReadableByteStreamController
			: ReadableStreamDefaultController).prototype) };
		hidden(this, STREAM, s);
		hidden(s.control, STREAM, s);
		Promise.resolve(source.start?.(s.control)).then(() => {
			s.started = true;
			streamPull(s);
		}, e => streamFail(s, e));
	}
	get locked() { return !!this[STREAM].reader; }
	getReader(how) {
		return how?.mode === 'byob' ? new ReadableStreamBYOBReader(this) :
			new ReadableStreamDefaultReader(this);
	}
	cancel(why) {
		return this.locked ? typeFail('Cannot cancel a locked stream') :
			streamCancel(this[STREAM], why);
	}
	tee() {
		const r = this.getReader(), to = [], gone = [], whys = [], all =
			promised();
		let busy = false, again = false;
		const pull = () => {
			if (busy) {
				again = true;
				return;
			}
			busy = true;
			r.read().then(({ value, done }) => {
				busy = false;
				to.forEach((c, i) => {
					if (!gone[i])
						done ? c.close() : c.enqueue(
							value);
				});
				if (done)
					all.ok();
				else if (again) {
					again = false;
					pull();
				}
			}, nothing);
		};
		r.closed.catch(e => {
			to.forEach(c => c.error(e));
			all.ok();
		});
		return [0, 1].map(i => new ReadableStream({
			start(c) { to[i] = c; }, pull,
			cancel(why) {
				gone[i] = true;
				whys[i] = why;
				if (gone[1 - i])
					all.ok(r.cancel(whys));
				return all.p;
			},
		}));
	}
	pipeTo(to, how = {}) {
		if (!(to instanceof WritableStream))
			return typeFail('It has to be a WritableStream.');
		if (this.locked || to.locked)
			return typeFail('The stream is locked.');
		const r = this.getReader(), w = to.getWriter(), { signal } = how,
			end = promised();
		let over = false, last = Promise.resolve();
		const stop = (f, failed, e) => {
			if (over)
				return;
			over = true;
			signal?.removeEventListener('abort', quit);
			last.catch(nothing).then(f).then(() => {
				w.releaseLock();
				r.releaseLock();
				failed ? end.no(e) : end.ok();
			}, x => {
				w.releaseLock();
				r.releaseLock();
				end.no(x);
			});
		};
		const quit = () => stop(() => Promise.all([
			how.preventAbort || w.abort(signal.reason),
			how.preventCancel || r.cancel(signal.reason)]), true,
			signal.reason);
		if (signal?.aborted) {
			quit();
			return end.p;
		}
		signal?.addEventListener('abort', quit);
		w.closed.then(() => stop(() => how.preventCancel || r.cancel(
			new TypeError('It is closed.')), true, new TypeError(
			'It is closed.')), e => stop(() => how.preventCancel ||
			r.cancel(e), true, e));
		const next = () => over || w.ready.then(() => over || r.read()
			.then(({ value, done }) => {
				if (done)
					return stop(() => how.preventClose ||
						w.close());
				if (over)
					return;
				last = w.write(value);
				last.catch(nothing);
				next();
			}, e => stop(() => how.preventAbort || w.abort(e), true,
				e)), nothing);
		next();
		return end.p;
	}
	pipeThrough(t, how) {
		if (this.locked)
			throw new TypeError('The stream is locked.');
		this.pipeTo(t.writable, how).catch(nothing);
		return t.readable;
	}
	values(how) {
		const r = this.getReader();
		return {
			async next() {
				let x;
				try {
					x = await r.read();
				} catch (e) {
					r.releaseLock();
					throw e;
				}
				if (x.done)
					r.releaseLock();
				return x;
			},
			async return(value) {
				if (r[STREAM]) {
					const p = how?.preventCancel ||
						r.cancel(value);
					r.releaseLock();
					await p;
				}
				return { value, done: true };
			},
			[Symbol.asyncIterator]() { return this; },
		};
	}
	[Symbol.asyncIterator](how) { return this.values(how); }
	static from(all) {
		const i = all[Symbol.asyncIterator]?.() ??
			all[Symbol.iterator]();
		return new ReadableStream({
			async pull(c) {
				const { value, done } = await i.next();
				done ? c.close() : c.enqueue(await value);
			},
			async cancel(why) { await i.return?.(why); },
		}, { highWaterMark: 0 });
	}
}
class ReadableStreamDefaultReader {
	constructor(from) {
		const s = from?.[STREAM];
		if (!s || !(from instanceof ReadableStream))
			throw new TypeError('It has to be a ReadableStream.');
		if (s.reader)
			throw new TypeError('ReadableStream is locked');
		hidden(this, STREAM, s);
		const c = promised();
		if (s.state === 'closed')
			c.ok();
		else if (s.state === 'failed')
			c.no(s.why);
		hidden(this, '_', c);
		s.reader = { closed: c };
	}
	get closed() { return this._.p; }
	read() {
		const s = this[STREAM];
		if (!s)
			return typeFail('The reader was released.');
		return new Promise((ok, no) => streamTake(s, (value, done, why,
			failed) => failed ? no(why) : ok({ value, done })));
	}
	cancel(why) {
		const s = this[STREAM];
		return s ? streamCancel(s, why) : typeFail(
			'The reader was released.');
	}
	releaseLock() {
		const s = this[STREAM];
		if (!s)
			return;
		const e = new TypeError('The reader was released.');
		for (const w of s.waits.splice(0))
			w(undefined, true, e, true);
		if (s.state === 'open')
			this._.no(e);
		else {
			const c = promised();
			c.no(e);
			this._ = c;
		}
		s.reader = null;
		this[STREAM] = null;
	}
}
// Reads into what it's given.
class ReadableStreamBYOBReader extends ReadableStreamDefaultReader {
	constructor(from) {
		if (from?.[STREAM] && !from[STREAM].bytes)
			throw new TypeError('It is not a stream of bytes.');
		super(from);
	}
	async read(view) {
		const s = this[STREAM], to = bytes(view);
		if (!to || !to.length)
			throw new TypeError('It has to be a view of some bytes.');
		const { value, done } = await super.read();
		if (done)
			return { value: new view.constructor(view.buffer,
				view.byteOffset, 0), done };
		const n = Math.min(value.length, to.length);
		to.set(value.subarray(0, n));
		if (n < value.length) {
			const v = value.subarray(n);
			s.queue.unshift({ v, n: v.length });
			s.total += v.length;
			if (s.state === 'closed') {	// but not quite
				s.state = 'open';
				s.closing = true;
			}
		}
		return { value: new view.constructor(view.buffer,
			view.byteOffset, Math.floor(n / (view.BYTES_PER_ELEMENT ??
			1))), done };
	}
}

function writeRoom(s) {
	if (s.state !== 'open')
		return;
	const free = !s.closing && s.most - s.total > 0;
	if (free)
		s.ready.ok();
	else if (s.free)
		s.ready = promised();
	s.free = free;
}
function writeNext(s) {
	const q = s.queue[0];
	if (!q || s.busy || !s.started || s.state !== 'open')
		return;
	s.busy = true;
	new Promise(ok => ok(q.end ? s.sink.close?.() : s.sink.write?.(q.v,
		s.control))).then(() => {
		s.busy = false;
		q.ok();
		if (s.state !== 'open')
			return;
		s.queue.shift();
		s.total -= q.n;
		if (q.end) {
			s.state = 'closed';
			s.ready.ok();
			s.closed.ok();
			return;
		}
		writeRoom(s);
		writeNext(s);
	}, e => {
		s.busy = false;
		q.no(e);
		writeFail(s, e);
	});
}
function writeFail(s, e) {
	if (s.state !== 'open')
		return;
	s.state = 'failed';
	s.why = e;
	for (const q of s.queue.splice(s.busy ? 1 : 0))
		q.no(e);
	if (s.free)
		s.ready = promised();
	s.ready.no(e);
	s.closed.no(e);
}
function writePut(s, q) {
	if (s.state === 'failed')
		return Promise.reject(s.why);
	if (s.state === 'closed' || s.closing)
		return typeFail('The stream is closed.');
	const p = promised();
	s.queue.push(assign(q, { ok: p.ok, no: p.no }));
	s.total += q.n;
	s.closing = !!q.end;
	writeRoom(s);
	writeNext(s);
	return p.p;
}
function writeAbort(s, why) {
	if (s.state !== 'open')
		return Promise.resolve();
	writeFail(s, why);
	s.quit.abort(why);
	return new Promise(ok => ok(s.sink.abort?.(why))).then(nothing);
}
class WritableStreamDefaultController {
	get signal() { return this[STREAM].quit.signal; }
	error(e) { writeFail(this[STREAM], e); }
}
class WritableStream {
	constructor(sink, how) {
		const s = { sink: sink ?? {}, ...strategy(how, 1), queue: [],
			total: 0, state: 'open', ready: promised(), closed:
			promised(), quit: new AbortController(), control: create(
			WritableStreamDefaultController.prototype) };
		hidden(this, STREAM, s);
		hidden(s.control, STREAM, s);
		writeRoom(s);
		Promise.resolve(s.sink.start?.(s.control)).then(() => {
			s.started = true;
			writeNext(s);
		}, e => writeFail(s, e));
	}
	get locked() { return !!this[STREAM].writer; }
	getWriter() { return new WritableStreamDefaultWriter(this); }
	close() {
		return this.locked ? typeFail('The stream is locked.') :
			writePut(this[STREAM], { end: true, n: 0 });
	}
	abort(why) {
		return this.locked ? typeFail('The stream is locked.') :
			writeAbort(this[STREAM], why);
	}
}
class WritableStreamDefaultWriter {
	constructor(to) {
		const s = to?.[STREAM];
		if (!s || !(to instanceof WritableStream))
			throw new TypeError('It has to be a WritableStream.');
		if (s.writer)
			throw new TypeError('WritableStream is locked');
		s.writer = this;
		hidden(this, STREAM, s);
	}
	#mine() {
		if (!this[STREAM])
			throw new TypeError('The writer was released.');
		return this[STREAM];
	}
	get ready() { return this[STREAM]?.ready.p ?? typeFail(
		'The writer was released.'); }
	get closed() { return this[STREAM]?.closed.p ?? typeFail(
		'The writer was released.'); }
	get desiredSize() {
		const s = this.#mine();
		return s.closing && s.state === 'open' ? s.most - s.total :
			room(s);
	}
	async write(v) {
		const s = this.#mine();
		let n;
		try {
			n = s.size(v);
		} catch (e) {
			writeFail(s, e);
			throw e;
		}
		return writePut(s, { v, n });
	}
	async close() { return writePut(this.#mine(), { end: true, n: 0 }); }
	async abort(why) { return writeAbort(this.#mine(), why); }
	releaseLock() {
		if (this[STREAM])
			this[STREAM].writer = null;
		this[STREAM] = null;
	}
}

class TransformStreamDefaultController {
	get desiredSize() { return room(this[STREAM].out[STREAM]); }
	enqueue(v) { streamPut(this[STREAM].out[STREAM], v); }
	error(e) { this[STREAM].fail(e); }
	terminate() {
		const t = this[STREAM];
		streamClose(t.out[STREAM]);
		writeFail(t.into[STREAM], new TypeError('It was terminated.'));
		t.wake();
	}
}
class TransformStream {
	constructor(how = {}, writes, reads) {
		how ??= {};
		const control = create(TransformStreamDefaultController
			.prototype), begun = promised();
		let wanted = promised();
		const t = { wake: () => wanted.ok(), fail(e) {
			streamFail(t.out[STREAM], e);
			writeFail(t.into[STREAM], e);
			t.wake();
		} };
		hidden(control, STREAM, t);
		const tried = async f => {
			try {
				return await f();
			} catch (e) {
				t.fail(e);
				throw e;
			}
		};
		t.out = new ReadableStream({
			start: () => begun.p, pull: t.wake,
			async cancel(why) {
				writeFail(t.into[STREAM], why);
				t.wake();
				await how.cancel?.(why);
			},
		}, { highWaterMark: 0, ...reads });
		t.into = new WritableStream({
			start: () => begun.p,
			async write(v) {
				const s = t.out[STREAM];
				while (s.state === 'open' && !s.waits.length &&
					room(s) <= 0) {
					wanted = promised();
					await wanted.p;
				}
				await tried(() => how.transform ? how.transform(v,
					control) : control.enqueue(v));
			},
			async close() {
				await tried(() => how.flush?.(control));
				const s = t.out[STREAM];
				if (s.state === 'open' && !s.closing)
					streamClose(s);
			},
			async abort(why) {
				streamFail(t.out[STREAM], why);
				await how.cancel?.(why);
			},
		}, writes);
		begun.ok(how.start?.(control));
		hidden(this, STREAM, t);
	}
	get readable() { return this[STREAM].out; }
	get writable() { return this[STREAM].into; }
}
class CountQueuingStrategy {
	constructor({ highWaterMark }) { this.highWaterMark = highWaterMark; }
	get size() { return () => 1; }
}
class ByteLengthQueuingStrategy {
	constructor({ highWaterMark }) { this.highWaterMark = highWaterMark; }
	get size() { return v => v.byteLength; }
}
class TextDecoderStream extends TransformStream {
	#d;
	constructor(name, how) {
		const d = new TextDecoder(name, how);
		super({ transform(v, c) {
			const s = d.decode(v, { stream: true });
			if (s)
				c.enqueue(s);
		}, flush(c) {
			const s = d.decode();
			if (s)
				c.enqueue(s);
		} });
		this.#d = d;
	}
	get encoding() { return this.#d.encoding; }
	get fatal() { return this.#d.fatal; }
	get ignoreBOM() { return this.#d.ignoreBOM; }
}
// Packing is allowed to not make anything smaller, and here it doesn't.
const packs = { 'deflate-raw': 0, deflate: 1, gzip: 2 };
const packKind = k => own(packs, k) ? packs[k] : (() => { throw new TypeError(
	`Unsupported compression format: '${k}'`); })();
const crcs = onceMade(() => Uint32Array.from({ length: 256 }, (v, i) => {
	for (let k = 0; k < 8; k++)
		i = i & 1 ? i >>> 1 ^ 0xedb88320 : i >>> 1;
	return i;
}));
class CompressionStream extends TransformStream {
	constructor(name) {
		const how = packKind(text(name)), all = crcs();
		let crc = -1, a = 1, b = 0, size = 0;
		super({ start(c) {
			if (how)
				c.enqueue(Uint8Array.from(how === 1 ? [0x78, 1] : [31,
					139, 8, 0, 0, 0, 0, 0, 0, 255]));
		}, transform(v, c) {
			v = bytes(v);
			if (!v)
				throw new TypeError('That is no BufferSource.');
			size += v.length;
			for (const x of how === 2 ? v : [])
				crc = crc >>> 8 ^ all[(crc ^ x) & 255];
			for (const x of how === 1 ? v : []) {
				a = (a + x) % 65521;
				b = (b + a) % 65521;
			}
			for (let i = 0; i < v.length; i += 65535) {
				const part = v.slice(i, i + 65535), n = part.length;
				c.enqueue(Uint8Array.of(0, n & 255, n >> 8, ~n & 255,
					~n >> 8 & 255));
				c.enqueue(part);
			}
		}, flush(c) {
			const low = n => [n & 255, n >> 8 & 255, n >> 16 & 255, n >>>
				24];
			c.enqueue(Uint8Array.from([1, 0, 0, 255, 255, ...how === 2 ?
				[...low(~crc), ...low(size)] : how ? [b >> 8, b &
				255, a >> 8, a & 255] : []]));
		} });
	}
}
class DecompressionStream extends TransformStream {
	constructor(name) {
		const how = packKind(text(name)), all = [];
		super({ transform(v) {
			v = bytes(v);
			if (!v)
				throw new TypeError('That is no BufferSource.');
			all.push(v.slice());
		}, flush(c) {
			const b = $.inflate(new Uint8Array(bytesOf(new Blob(all))),
				how);
			if (!b)
				throw new TypeError('The compressed data was not ' +
					'valid.');
			if (b.byteLength)
				c.enqueue(new Uint8Array(b));
		} });
	}
}
class TextEncoderStream extends TransformStream {
	constructor() {
		let half = '';		// of a pair that was cut in two
		super({ transform(v, c) {
			v = half + text(v);
			half = /[\ud800-\udbff]$/.test(v) ? v.at(-1) : '';
			v = half ? v.slice(0, -1) : v;
			if (v)
				c.enqueue(utf8(v));
		}, flush(c) {
			if (half)
				c.enqueue(utf8('\ufffd'));
		} });
	}
	get encoding() { return 'utf-8'; }
}
const streamOf = b => new ReadableStream({ type: 'bytes', start(c) {
	if (b.length)
		c.enqueue(b.slice());
	c.close();
} });

// ---- fetch ----

const CRLF = '\r\n';
class FormData {
	#all = [];
	constructor(form, button = null) {
		if (form === undefined)
			return;
		if (!(form instanceof Form))
			throw new TypeError("parameter 1 is not of type " +
				"'HTMLFormElement'.");
		const v = $.formData(form, button);
		for (let i = 0; i < v.length; i += 2)
			this.#all.push([v[i], v[i + 1]]);
		dispatch(form, new FormDataEvent('formdata', { bubbles: true,
			formData: this }), true);
	}
	#value(v, name) {
		return !(v instanceof Blob) ? text(v) : v instanceof File &&
			name === undefined ? v : new File([v], name ?? v.name ??
			'blob', { type: v.type });
	}
	append(k, v, name) { this.#all.push([text(k), this.#value(v, name)]); }
	set(k, v, name) {
		const i = this.#all.findIndex(p => p[0] === text(k)), p =
			[text(k), this.#value(v, name)];
		if (i < 0)
			this.#all.push(p);
		else {
			this.#all[i] = p;
			this.#all = this.#all.filter((q, j) => j <= i || q[0]
				!== p[0]);
		}
	}
	delete(k) { this.#all = this.#all.filter(p => p[0] !== text(k)); }
	get(k) { return this.#all.find(p => p[0] === text(k))?.[1] ?? null; }
	getAll(k) {
		return this.#all.filter(p => p[0] === text(k)).map(p => p[1]);
	}
	has(k) { return this.#all.some(p => p[0] === text(k)); }
	forEach(f, self) {
		for (const [k, v] of this.#all)
			f.call(self, v, k, this);
	}
	*entries() { for (const p of this.#all) yield [...p]; }
	*keys() { for (const p of this.#all) yield p[0]; }
	*values() { for (const p of this.#all) yield p[1]; }
	[Symbol.iterator]() { return this.entries(); }
}
function multipart(d, mark) {
	const q = s => s.replace(/\r\n|\r|\n/g, '%0D%0A').replace(/"/g, '%22');
	const parts = [];
	for (const [k, v] of d)
		if (v instanceof Blob)
			parts.push(`--${mark}\r\nContent-Disposition: ` +
				`form-data; name="${q(k)}"; filename="${q(v
				.name)}"\r\nContent-Type: ${v.type ||
				'application/octet-stream'}\r\n\r\n`, v, CRLF);
		else
			parts.push(`--${mark}\r\nContent-Disposition: ` +
				`form-data; name="${q(k)}"\r\n\r\n${v.replace(
				/\r\n|\r|\n/g, CRLF)}\r\n`);
	parts.push(`--${mark}--\r\n`);
	return new Blob(parts)[BYTES];
}
class Headers {
	#all = new Map();
	constructor(from) {
		if (from === undefined || from === null)
			return;
		if (typeof from[Symbol.iterator] === 'function')
			for (const [k, v] of from)
				this.append(k, v);
		else
			for (const k of Object.keys(from))
				this.append(k, from[k]);
	}
	static #name(k) {
		k = text(k);
		if (!/^[!#$%&'*+.^_`|~\w-]+$/.test(k))
			throw new TypeError('Invalid name');
		return k.toLowerCase();
	}
	static #value(v) {
		v = text(v).replace(/^[ \t\r\n]+|[ \t\r\n]+$/g, '');
		if (/[\0\r\n]/.test(v))
			throw new TypeError('Invalid value');
		return v;
	}
	append(k, v) {
		k = Headers.#name(k);
		v = Headers.#value(v);
		this.#all.set(k, this.#all.has(k) ? `${this.#all.get(k)}, ${v}`
			: v);
	}
	set(k, v) { this.#all.set(Headers.#name(k), Headers.#value(v)); }
	get(k) { return this.#all.get(Headers.#name(k)) ?? null; }
	has(k) { return this.#all.has(Headers.#name(k)); }
	delete(k) { this.#all.delete(Headers.#name(k)); }
	getSetCookie() { return []; }
	forEach(f, self) {
		for (const [k, v] of this)
			f.call(self, v, k, this);
	}
	*entries() {
		for (const k of [...this.#all.keys()].sort())
			yield [k, this.#all.get(k)];
	}
	*keys() { for (const p of this.entries()) yield p[0]; }
	*values() { for (const p of this.entries()) yield p[1]; }
	[Symbol.iterator]() { return this.entries(); }
}
// A body as [bytes, its type or null, a stream or null]
function body(v) {
	if (v === null || v === undefined)
		return [null, null, null];
	if (v instanceof ReadableStream)
		return [null, null, v];
	if (v instanceof Blob)
		return [v[BYTES], v.type || null, null];
	const b = bytes(v);
	if (b)
		return [b.slice(), null, null];
	if (v instanceof FormData) {
		const mark = '----bryBrowser' + uuid().replace(/-/g, '')
			.slice(0, 20);
		return [multipart(v, mark), `multipart/form-data; boundary=${
			mark}`, null];
	}
	if (v instanceof URLSearchParams)
		return [utf8(text(v)), 'application/x-www-form-urlencoded;' +
			'charset=UTF-8', null];
	return [utf8(text(v)), 'text/plain;charset=UTF-8', null];
}
const BODY = Symbol('body');
const bodies = {
	get body() {
		const b = this[BODY];
		if (b.stream || b.bytes === null)
			return b.stream;
		b.stream = streamOf(b.bytes);
		return b.stream;
	},
	get bodyUsed() { return this[BODY].used; },
	async bytes() {
		const b = this[BODY];
		if (b.used || b.stream?.locked)
			throw new TypeError('body stream already read');
		b.used = b.bytes !== null || !!b.stream;
		if (b.bytes !== null || !b.stream)
			return b.bytes ?? new Uint8Array(0);
		const all = [];
		for await (const v of b.stream)
			all.push(typeof v === 'string' ? utf8(v) : v);
		return new Blob(all)[BYTES];
	},
	async arrayBuffer() { return (await this.bytes()).slice().buffer; },
	async text() { return fromUtf8(await this.bytes()).replace(/^\ufeff/,
		''); },
	async json() { return JSON.parse(await this.text()); },
	async blob() {
		return new Blob([await this.bytes()], { type: this.headers.get(
			'content-type') ?? '' });
	},
	async formData() {
		const type = this.headers.get('content-type') ?? '', d = new
			FormData();
		if (type.startsWith('application/x-www-form-urlencoded')) {
			for (const [k, v] of new URLSearchParams(await this
				.text()))
				d.append(k, v);
			return d;
		}
		const mark = /boundary="?([^";]+)/.exec(type)?.[1];
		if (!mark)
			throw new TypeError('It is not form data.');
		for (const p of binary(await this.bytes()).split('--' + mark)
			.slice(1, -1)) {
			const i = p.indexOf('\r\n\r\n'), h = p.slice(0, i);
			const raw = Uint8Array.from(p.slice(i + 4, -2), c =>
				c.charCodeAt(0));
			const k = /name="([^"]*)"/.exec(h)?.[1] ?? '', f =
				/filename="([^"]*)"/.exec(h)?.[1];
			d.append(k, f === undefined ? fromUtf8(raw) : new File([
				raw], f, { type: /content-type: *(.*)/i.exec(h)
				?.[1] }));
		}
		return d;
	},
};
class Request {
	constructor(what, how) {
		how ??= {};
		const from = what instanceof Request ? what : null;
		const url = from ? from.url : $.join($.url(true), text(what));
		const u = url === null ? null : text(what).startsWith('blob:') ?
			text(what) : url;
		if (u === null)
			throw new TypeError(`Failed to parse URL from ${what}`);
		let method = text(how.method ?? from?.method ?? 'GET');
		if (/^(get|post|put|head|delete|options)$/i.test(method))
			method = method.toUpperCase();
		const h = new Headers(how.headers ?? from?.headers);
		if (how.body !== undefined && how.body !== null && (method ===
			'GET' || method === 'HEAD'))
			throw new TypeError('Request with GET/HEAD method ' +
				'cannot have body.');
		let b = { bytes: null, stream: null, used: false };
		if (how.body !== undefined && how.body !== null) {
			const [x, type, stream] = body(how.body);
			b = { bytes: x, stream, used: false };
			if (type && !h.has('content-type'))
				h.set('content-type', type);
		} else if (from) {
			if (from.bodyUsed)
				throw new TypeError('The body was used ' +
					'already.');
			b = { ...from[BODY] };
		}
		hidden(this, BODY, b);
		const all = { url: u, method, headers: h, signal: how.signal ??
			from?.signal ?? new AbortController().signal,
			destination: '', referrer: 'about:client' };
		for (const [k, v] of [['mode', 'cors'], ['credentials',
			'same-origin'], ['cache', 'default'], ['redirect',
			'follow'], ['referrerPolicy', ''], ['integrity', ''],
			['keepalive', false]])
			all[k] = how[k] ?? from?.[k] ?? v;
		for (const k in all)
			defineProperty(this, k, { value: all[k], enumerable:
				true });
	}
	clone() { return new Request(this); }
}
mix(Request, bodies);
class Response {
	constructor(b = null, how) {
		const status = how?.status ?? 200;
		if (status < 200 || status > 599)
			throw new RangeError(`The status provided (${status}) ` +
				'is outside the range [200, 599].');
		const [x, type, stream] = body(b);
		const h = new Headers(how?.headers);
		if (type && !h.has('content-type'))
			h.set('content-type', type);
		hidden(this, BODY, { bytes: x, stream, used: false });
		hidden(this, '_', { status, statusText: text(how?.statusText ??
			''), headers: h, url: '', type: 'default', redirected:
			false });
	}
	get status() { return this._.status; }
	get ok() { return this._.status >= 200 && this._.status < 300; }
	get statusText() { return this._.statusText; }
	get headers() { return this._.headers; }
	get url() { return this._.url; }
	get type() { return this._.type; }
	get redirected() { return this._.redirected; }
	clone() {
		if (this.bodyUsed)
			throw new TypeError('Response body is already used');
		const r = new Response();
		const b = this[BODY];
		if (b.stream && b.bytes === null) {
			const [x, y] = b.stream.tee();
			b.stream = x;
			r[BODY].stream = y;
		} else
			r[BODY].bytes = b.bytes;
		hidden(r, '_', { ...this._, headers: new Headers(
			this.headers) });
		return r;
	}
	static error() {
		const r = new Response();
		assign(r._, { status: 0, type: 'error' });
		return r;
	}
	static json(v, how) {
		return new Response(JSON.stringify(v), { ...how, headers: {
			'content-type': 'application/json', ...how?.headers } });
	}
	static redirect(url, status = 302) {
		return new Response(null, { status, headers: { location: url }
			});
	}
}
mix(Response, bodies);
const reasons = { 200: 'OK', 201: 'Created', 202: 'Accepted', 204:
	'No Content', 206: 'Partial Content', 304: 'Not Modified', 400:
	'Bad Request', 401: 'Unauthorized', 403: 'Forbidden', 404: 'Not Found',
	405: 'Method Not Allowed', 409: 'Conflict', 410: 'Gone', 422:
	'Unprocessable Content', 429: 'Too Many Requests', 500:
	'Internal Server Error', 502: 'Bad Gateway', 503:
	'Service Unavailable', 504: 'Gateway Timeout' };
const asked = new Map(), flowing = new Map();
function unask(id) {
	$.unfetch(id);
	asked.delete(id);
	flowing.delete(id);
}
// When the answer begins, f gets it. If there's more to come, it gives what
// that is for: (bytes, the end, what went wrong).
function ask(method, url, headers, b, mode, cred, f, film = false) {
	const h = [];
	for (const [k, v] of headers)
		h.push(k, v);
	let id;
	try {
		id = $.fetch(method, url, h, !b ? null : b.byteLength ===
			b.buffer.byteLength ? b.buffer : b.slice().buffer, mode,
			cred, film);
	} catch (e) {
		if (!film)
			throw e;
		later(() => f({ why: e.message }));
		return 0;
	}
	asked.set(id, f);
	return id;
}
function fetched(id, status, heads, final, buffer, type, cors, more) {
	const f = asked.get(id);
	asked.delete(id);
	const h = new Headers();
	if (status >= 0)
		for (const l of heads.split('\n')) {
			const i = l.indexOf(':');
			if (i > 0)
				try {
					h.append(l.slice(0, i), l.slice(i + 1));
				} catch { /* Not a good one */ }
		}
	if (cors) {
		// Only these, unless the site says more.
		const all = (h.get('access-control-expose-headers') ?? '')
			.toLowerCase().split(/\s*,\s*/);
		if (!all.includes('*'))
			for (const k of [...h.keys()])
				if (!['cache-control', 'content-language',
					'content-length', 'content-type',
					'expires', 'last-modified', 'pragma']
					.includes(k) && !all.includes(k))
					h.delete(k);
	}
	const g = f?.(status < 0 ? { why: heads } : { status, headers: h, url:
		final.replace(/#.*/s, ''), bytes: new Uint8Array(buffer), type,
		cors, more, id });
	if (more)
		g ? flowing.set(id, g) : $.unfetch(id);
}
function flowed(id, end, why, buffer) {
	const f = flowing.get(id);
	if (end)
		flowing.delete(id);
	f?.(new Uint8Array(buffer), end, why);
}
// A body that's still coming. What isn't read yet isn't taken, so that there
// can't be too much of it.
function streamFrom(a, over) {
	let c, owed = a.bytes.length;
	const stream = new ReadableStream({
		type: 'bytes', start(x) { c = x; },
		pull() {
			if (owed)
				$.taken(a.id, owed);
			owed = 0;
		},
		cancel() {
			unask(a.id);
			over();
		},
	}, { highWaterMark: 1 });
	if (owed)
		c.enqueue(a.bytes);
	return { stream, fail: e => c.error(e), more(b, end, why) {
		if (stream[STREAM].state !== 'open')
			return;
		owed += b.length;
		if (b.length)
			c.enqueue(b);
		if (end) {
			over();
			why ? c.error(new TypeError('network error: ' + why)) :
				c.close();
		}
	} };
}
hidden(window, 'fetch', { fetch(what, how) {
	return new Promise((ok, no) => {
		const r = new Request(what, how), signal = r.signal;
		if (signal.aborted)
			return no(signal.reason);
		const begin = b => {
			let flow = null;
			const over = () => signal.removeEventListener('abort',
				quit);
			const id = ask(r.method, r.url, r.headers, b, r.mode,
				r.credentials, a => {
				if (!a.more)
					over();
				if (a.why)
					return no(new TypeError('Failed to ' +
						'fetch: ' + a.why));
				const x = new Response();
				const empty = [204, 205, 304].includes(
					a.status);
				if (a.more)
					flow = streamFrom(a, over);
				hidden(x, BODY, { bytes: empty || flow ? null :
					a.bytes, stream: flow?.stream ?? null,
					used: false });
				hidden(x, '_', { status: a.status, statusText:
					reasons[a.status] ?? '', headers:
					a.headers, url: a.status ? a.url : '',
					type: !a.status ? 'opaque' : a.cors ?
					'cors' : 'basic', redirected: a.url !==
					r.url.replace(/#.*/s, '') });
				ok(x);
				return flow?.more;
			});
			const quit = () => {
				over();
				unask(id);
				no(signal.reason);
				flow?.fail(signal.reason);
			};
			signal.addEventListener('abort', quit);
		};
		if (r[BODY].stream && r[BODY].bytes === null)
			r.bytes().then(begin).catch(no);
		else
			begin(r[BODY].bytes);
	});
} }.fetch);

class XMLHttpRequestEventTarget extends EventTarget {}
handlers(XMLHttpRequestEventTarget.prototype, ['loadstart', 'progress',
	'abort', 'error', 'load', 'timeout', 'loadend']);
class XMLHttpRequestUpload extends XMLHttpRequestEventTarget {}
class XMLHttpRequest extends XMLHttpRequestEventTarget {
	#s = { state: 0 }; #type = ''; #upload = new XMLHttpRequestUpload();
	constructor() {
		super();
		this.timeout = 0;
		this.withCredentials = false;
	}
	#go(state) {
		this.#s.state = state;
		dispatch(this, new Event('readystatechange'), true);
	}
	// All that came so far
	get #bytes() {
		const s = this.#s;
		if (!s.parts || (s.parts.length === 1 && s.parts[0].length ===
			s.parts[0].buffer.byteLength))
			return s.parts?.[0];
		const all = new Uint8Array(s.size);
		let at = 0;
		for (const p of s.parts) {
			all.set(p, at);
			at += p.length;
		}
		s.parts = [all];
		return all;
	}
	#tell(type) {
		const s = this.#s, n = s.parts ? s.size : 0;
		const h = s.answer?.headers, all = h && !h.has(
			'content-encoding') ? +h.get('content-length') : 0;
		dispatch(this, new ProgressEvent(type, { loaded: n, total: all ||
			(s.state === 4 ? n : 0), lengthComputable: all > 0 ||
			(s.state === 4 && n > 0) }), true);
	}
	open(method, url, async = true, user, password) {
		if (this.#s.id)
			unask(this.#s.id);
		url = text(url);
		const u = url.startsWith('blob:') ? url : $.join($.url(true),
			url);
		if (u === null)
			fail('SyntaxError', 'Invalid URL');
		method = text(method);
		this.#s = { state: 0, method: /^(get|post|put|head|delete|options)$/i
			.test(method) ? method.toUpperCase() : method, url: u,
			headers: new Headers(), wait: async !== false };
		this.#go(1);
	}
	setRequestHeader(k, v) {
		if (this.#s.state !== 1 || this.#s.sent)
			fail('InvalidStateError', "The object's state must be " +
				'OPENED.');
		this.#s.headers.append(k, v);
	}
	overrideMimeType(t) { this.#s.mime = text(t); }
	send(b = null) {
		const s = this.#s;
		if (s.state !== 1 || s.sent)
			fail('InvalidStateError', "The object's state must be " +
				'OPENED.');
		if (!s.wait)
			fail('InvalidAccessError', 'Requests that everything ' +
				'waits for are not supported.');
		if (b instanceof Document)
			b = $.write(b);
		const [x, type] = s.method === 'GET' || s.method === 'HEAD' ?
			[null, null] : body(b);
		if (type && !s.headers.has('content-type'))
			s.headers.set('content-type', type);
		s.sent = true;
		const over = (what) => {
			if (this.#s !== s)
				return;
			window.clearTimeout(s.timer);
			s.sent = false;
			s.failed = true;
			this.#go(4);
			this.#tell(what);
			this.#tell('loadend');
		};
		this.#tell('loadstart');
		if (this.timeout > 0)
			s.timer = window.setTimeout(() => {
				unask(s.id);
				over('timeout');
			}, this.timeout);
		try {
			s.id = ask(s.method, s.url, s.headers, x, 'cors',
				this.withCredentials ? 'include' :
				'same-origin', a => {
				const end = () => {
					if (this.#s !== s)
						return;
					s.id = 0;
					s.sent = false;
					window.clearTimeout(s.timer);
					this.#go(4);
					this.#tell('load');
					this.#tell('loadend');
				};
				const some = b => {
					if (s.first || b.length) {
						s.first = false;
						s.text = undefined;
						s.parts.push(b);
						s.size += b.length;
						this.#go(3);
						this.#tell('progress');
					}
				};
				if (this.#s !== s)
					return;
				if (a.why) {
					s.id = 0;
					return over('error');
				}
				s.answer = a;
				assign(s, { parts: [], size: 0, first: true });
				this.#go(2);
				if (this.#s !== s)
					return;
				if (a.more)
					$.taken(a.id, a.bytes.length);
				if (!a.more || a.bytes.length)
					some(a.bytes);
				if (!a.more)
					return end();
				return (b, last, why) => {
					if (this.#s !== s)
						return;
					$.taken(a.id, b.length);
					if (why) {
						s.id = 0;
						s.parts = null;
						return over('error');
					}
					if (b.length || last)
						some(b);
					if (last)
						end();
				};
			});
		} catch (e) {
			later(() => over('error'));
		}
	}
	abort() {
		const s = this.#s;
		if (s.id) {
			unask(s.id);
			s.id = 0;
			s.sent = false;
			s.failed = true;
			window.clearTimeout(s.timer);
			this.#go(4);
			this.#tell('abort');
			this.#tell('loadend');
		}
		s.state = 0;
	}
	get upload() { return this.#upload; }
	get readyState() { return this.#s.state; }
	get status() { return this.#s.answer?.status ?? 0; }
	get statusText() { return reasons[this.status] ?? ''; }
	get responseURL() { return this.#s.answer?.url ?? ''; }
	getResponseHeader(k) { return this.#s.answer?.headers.get(k) ?? null; }
	getAllResponseHeaders() {
		return this.#s.answer ? [...this.#s.answer.headers].map(([k,
			v]) => `${k}: ${v}\r\n`).join('') : '';
	}
	get responseType() { return this.#type; }
	set responseType(v) {
		if (['', 'text', 'json', 'arraybuffer', 'blob', 'document']
			.includes(v))
			this.#type = v;
	}
	get responseText() {
		if (this.#type && this.#type !== 'text')
			fail('InvalidStateError', "The value is only " +
				"accessible if the object's 'responseType' " +
				"is '' or 'text'.");
		const s = this.#s, b = s.state >= 3 && this.#bytes;
		if (!b)
			return '';
		return s.text ??= $.decode(b.buffer, 0, b.length,
			/charset=["']?([-\w]+)/i.exec(s.mime ?? s.answer.type)
			?.[1] ?? 'utf-8').replace(/^\ufeff/, '');
	}
	get response() {
		const s = this.#s, t = this.#type;
		if (!t || t === 'text')
			return this.responseText;
		if (s.state !== 4 || !s.parts)
			return null;
		if (s.made !== undefined)
			return s.made;
		const b = this.#bytes;
		if (t === 'json')
			try {
				return s.made = JSON.parse(fromUtf8(b));
			} catch {
				return s.made = null;
			}
		return s.made = t === 'arraybuffer' ? b.buffer : t ===
			'blob' ? new Blob([b], { type: s.answer.type }) :
			this.responseXML;
	}
	get responseXML() {
		const s = this.#s;
		if (s.state !== 4 || !s.parts)
			return null;
		if (s.page !== undefined)
			return s.page;
		const type = (s.mime ?? s.answer.type).split(';')[0].trim()
			.toLowerCase() || 'text/xml', b = this.#bytes;
		if (/^(text|application)\/xml$|\+xml$/.test(type)) {
			const d = xmlRead(fromUtf8(b), type);
			return s.page = d.documentElement.localName ===
				'parsererror' ? null : d;
		}
		return s.page = type === 'text/html' && this.#type ===
			'document' ? $.page(fromUtf8(b)) : null;
	}
}
handlers(XMLHttpRequest.prototype, ['readystatechange']);
numbers(XMLHttpRequest, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2,
	LOADING: 3, DONE: 4 });

// ---- EventSource ----

// Lines that a server says whenever it has something to say
class EventSource extends EventTarget {
	#url; #with; #state = 0; #id; #last = ''; #wait = 3000; #timer;
	constructor(url, how) {
		super();
		this.#url = $.join($.url(true), text(url));
		if (this.#url === null)
			fail('SyntaxError', `Cannot open an EventSource to '${url
				}'.`);
		this.#with = !!how?.withCredentials;
		this.#open();
	}
	#open() {
		const h = new Headers({ accept: 'text/event-stream' });
		if (this.#last)
			h.set('last-event-id', this.#last);
		try {
			this.#id = ask('GET', this.#url, h, null, 'cors',
				this.#with ? 'include' : 'same-origin', a =>
				this.#begins(a));
		} catch {
			later(() => this.#over(true));
		}
	}
	#over(good) {
		if (this.#state === 2)
			return;
		this.#state = good ? 0 : 2;
		dispatch(this, new Event('error'), true);
		if (this.#state === 0)
			this.#timer = window.setTimeout(() => this.#open(),
				this.#wait);
	}
	#begins(a) {
		if (a.why)
			return this.#over(true);
		if (a.status !== 200 || a.type !== 'text/event-stream')
			return this.#over(false);
		const d = new TextDecoder();
		let left = '', data = '', type = '', id = this.#last, cr = false;
		const from = new URL(a.url).origin;
		const line = l => {
			if (!l) {
				this.#last = id;
				if (data && this.#state === 1)
					dispatch(this, new MessageEvent(type ||
						'message', { data: data.slice(0,
						-1), origin: from, lastEventId:
						id }), true);
				data = type = '';
				return;
			}
			const [, k, v = ''] = /^([^:]*)(?:: ?(.*))?$/s.exec(l);
			if (k === 'data')
				data += v + '\n';
			else if (k === 'event')
				type = v;
			else if (k === 'id' && !v.includes('\0'))
				id = v;
			else if (k === 'retry' && /^\d+$/.test(v))
				this.#wait = Math.min(+v, 864e5);
		};
		const some = b => {
			let s = d.decode(b, { stream: true });
			if (cr && s[0] === '\n')
				s = s.slice(1);
			if (s)
				cr = s.at(-1) === '\r';
			const all = (left + s).split(/\r\n|\r|\n/);
			left = all.pop();
			for (const l of all)
				line(l);
		};
		this.#state = 1;
		dispatch(this, new Event('open'), true);
		if (this.#state !== 1)
			return;
		some(a.bytes);
		if (!a.more)
			return this.#over(true);
		$.taken(a.id, a.bytes.length);
		return (b, end) => {
			$.taken(a.id, b.length);
			some(b);
			if (end)
				this.#over(true);
		};
	}
	get url() { return this.#url; }
	get readyState() { return this.#state; }
	get withCredentials() { return this.#with; }
	close() {
		window.clearTimeout(this.#timer);
		if (this.#state !== 2 && this.#id)
			unask(this.#id);
		this.#state = 2;
	}
}
handlers(EventSource.prototype, ['open', 'message', 'error']);
numbers(EventSource, { CONNECTING: 0, OPEN: 1, CLOSED: 2 });

// ---- Messages ----

// ---- WebAssembly ----
const WebAssembly = {};
{
	const KINDS = ['function', 'table', 'memory', 'global'],
		TYPES = { i32: 0x7f, i64: 0x7e, f32: 0x7d, f64: 0x7c,
			externref: 0x6f, anyfunc: 0x70, funcref: 0x70 },
		of = $.wasm, HANDLE = Symbol('handle'),
		known = new WeakMap();
	const errors = ['CompileError', 'LinkError', 'RuntimeError'].map(k => {
		const F = { [k]: function (why, how) {
			const e = new Error(...why === undefined ? [] : [why],
				...how === undefined ? [] : [how]);
			setPrototypeOf(e, new.target?.prototype ?? F.prototype);
			return e;
		} }[k];
		setPrototypeOf(F, Error);
		setPrototypeOf(F.prototype, Error.prototype);
		hidden(F.prototype, 'name', k);
		hidden(F.prototype, 'message', '');
		defineProperty(F, 'prototype', { writable: false });
		return F;
	});
	of.errors(...errors.map(k => k.prototype));
	const index = (v, what, most = 0xffffffff) => {
		const k = +v;
		if (!isFinite(k) || Math.trunc(k) < 0 || Math.trunc(k) > most)
			throw new TypeError(`${what} must be convertible to a ` +
				'valid number');
		return Math.trunc(k);
	};
	const limits = (how, name, most) => {
		if (how === null || typeof how !== 'object')
			throw new TypeError(`WebAssembly.${name}(): Argument 0 ` +
				`must be a ${name.toLowerCase()} descriptor`);
		const min = how.minimum ?? how.initial;
		if (min === undefined)
			throw new TypeError(`WebAssembly.${name}(): Property ` +
				"'initial' is required");
		const least = index(min, `WebAssembly.${name}(): Property ` +
			"'initial'", most);
		const max = how.maximum === undefined ? undefined : index(
			how.maximum, `WebAssembly.${name}(): Property ` +
			"'maximum'");
		if (max < least)
			throw new RangeError(`WebAssembly.${name}(): Property ` +
				`'maximum': value ${max} is below the lower ` +
				'bound');
		return [least, max];
	};
	const typeOf = (v, all, where) => {
		if (!own(TYPES, v) || !all.includes(TYPES[v]))
			throw new TypeError(`${where} must be a WebAssembly type`);
		return TYPES[v];
	};
	// The same thing is always the same object.
	const wrap = (C, handle) => {
		let o = known.get(handle)?.deref();
		if (!o) {
			o = Object.create(C.prototype);
			hidden(o, HANDLE, handle);
			known.set(handle, new WeakRef(o));
		}
		return o;
	};
	const adopt = (o, handle) => {
		hidden(o, HANDLE, handle);
		known.set(handle, new WeakRef(o));
	};
	const handleOf = (o, C) => {
		if (!(o instanceof C) || !o[HANDLE])
			throw new TypeError(`Receiver is not a WebAssembly.${
				C.name}`);
		return o[HANDLE];
	};
	const bytes = (v, where) => {
		if (v instanceof ArrayBuffer)
			return [v, 0, v.byteLength];
		if (ArrayBuffer.isView(v))
			return [v.buffer, v.byteOffset, v.byteLength];
		throw new TypeError(`WebAssembly.${where}(): Argument 0 must be ` +
			'a buffer source');
	};
	const compile = (v, where) => wrap(Module, of.module(...bytes(v, where),
		`WebAssembly.${where}(): `));
	class Module {
		constructor(v) {
			adopt(this, of.module(...bytes(v, 'Module'),
				'WebAssembly.Module(): '));
		}
		static exports(m) {
			const v = of.about(handleOf(m, Module))[1], r = [];
			for (let i = 0; i < v.length; i += 2)
				r.push({ name: v[i], kind: KINDS[v[i + 1]] });
			return r;
		}
		static imports(m) {
			const v = of.about(handleOf(m, Module))[0], r = [];
			for (let i = 0; i < v.length; i += 4)
				r.push({ module: v[i], name: v[i + 1], kind:
					KINDS[v[i + 2]] });
			return r;
		}
		static customSections(m, name2) {
			if (name2 === undefined)
				throw new TypeError('WebAssembly.Module.' +
					'customSections(): Argument 1 is ' +
					'required');
			return of.custom(handleOf(m, Module), text(name2));
		}
	}
	class Memory {
		constructor(how) {
			adopt(this, of.memory(...limits(how, 'Memory', 65536)));
		}
		get buffer() { return of.buffer(handleOf(this, Memory)); }
		grow(by) {
			const r = of.grow(handleOf(this, Memory), index(by,
				'WebAssembly.Memory.grow(): Argument 0'));
			if (r < 0)
				throw new RangeError('WebAssembly.Memory.grow():' +
					' Maximum memory size exceeded');
			return r;
		}
	}
	class Table {
		constructor(how, first) {
			const size = limits(how, 'Table', 10000000);
			const type = typeOf(how.element, [0x6f, 0x70],
				"WebAssembly.Table(): Property 'element'");
			adopt(this, of.table(type, ...size, first === undefined &&
				type === 0x70 ? null : first));
		}
		get length() { return of.growTable(handleOf(this, Table), 0); }
		get(i) {
			return of.item(handleOf(this, Table), index(i,
				'WebAssembly.Table.get(): Argument 0'));
		}
		set(i, v) {
			const h = handleOf(this, Table);
			i = index(i, 'WebAssembly.Table.set(): Argument 0');
			of.item(h, i, arguments.length < 2 && of.isFuncs(h) ?
				null : v);
		}
		grow(by, v) {
			const h = handleOf(this, Table), was = this.length;
			by = index(by, 'WebAssembly.Table.grow(): Argument 0');
			if (by && of.growTable(h, by, v === undefined &&
				of.isFuncs(h) ? null : v) < 0)
				throw new RangeError('WebAssembly.Table.grow(): ' +
					'failed to grow table');
			return was;
		}
	}
	class Global {
		constructor(how, v) {
			if (how === null || typeof how !== 'object')
				throw new TypeError('WebAssembly.Global(): ' +
					'Argument 0 must be a global descriptor');
			const mut = !!how.mutable, type = typeOf(how.value,
				Object.values(TYPES),
				"WebAssembly.Global(): Property 'value'");
			adopt(this, of.global(type, mut, v === undefined ? type
				=== 0x7e ? 0n : type === 0x70 ? null : type ===
				0x6f ? v : 0 : v));
		}
		get value() { return of.value(handleOf(this, Global)); }
		set value(v) { of.value(handleOf(this, Global), v); }
		valueOf() { return this.value; }
	}
	const CLASS = [null, Table, Memory, Global];
	const begin = (o, m, given, where) => {
		const need = of.about(m), v = [], all = Object.create(null);
		if (given !== undefined && (given === null || typeof given !==
			'object' && typeof given !== 'function'))
			throw new TypeError(`WebAssembly.${where}(): Argument 1 ` +
				'must be an object');
		if (need[0].length && given === undefined)
			throw new TypeError(`WebAssembly.${where}(): Imports ` +
				'argument must be present and must be an object');
		for (let i = 0; i < need[0].length; i += 4) {
			const [mod, name2, kind] = need[0].slice(i, i + 3),
				from = given[mod];
			if (from === null || typeof from !== 'object' && typeof
				from !== 'function')
				throw new TypeError(`WebAssembly.${where}(): ` +
					`Import #${i / 4} "${mod}": module is ` +
					'not an object or function');
			const x = from[name2];
			v.push(CLASS[kind] && x instanceof CLASS[kind] ?
				x[HANDLE] : x);
		}
		const h = of.instance(m, v);
		of.exports(h).forEach((x, i) => {
			const kind = need[1][i * 2 + 1];
			defineProperty(all, need[1][i * 2], { value: kind ?
				wrap(CLASS[kind], x) : x, enumerable: true });
		});
		adopt(o, h);
		defineProperty(o, 'exports', { value: freeze(all), enumerable:
			true, configurable: true });
		of.start(h);
		return o;
	};
	class Instance {
		constructor(m, given) {
			begin(this, handleOf(m, Module), given, 'Instance');
		}
	}
	const both = async (v, given, where) => {
		if (v instanceof Module)
			return begin(Object.create(Instance.prototype),
				v[HANDLE], given, where);
		const module2 = compile(v, where);
		return { module: module2, instance: begin(Object.create(
			Instance.prototype), module2[HANDLE], given, where) };
	};
	const read = async (r, where) => {
		r = await r;
		if (!(r instanceof Response))
			throw new TypeError(`WebAssembly.${where}(): Argument 0 ` +
				'must be a Response');
		if (!r.ok)
			throw new TypeError(`WebAssembly.${where}(): HTTP status` +
				' code is not ok');
		const type = r.headers.get('content-type') ?? '';
		if (type.split(';')[0].trim().toLowerCase() !==
			'application/wasm')
			throw new TypeError(`WebAssembly.${where}(): Incorrect ` +
				`response MIME type. Expected 'application/wasm'.`);
		return r.arrayBuffer();
	};
	const functions2 = {
		validate(v) {
			bytes(v, 'validate');
			try {
				compile(v, 'validate');
				return true;
			} catch {
				return false;
			}
		},
		async compile(v) {
			const [b, at2, len] = bytes(v, 'compile');
			return compile(b.slice(at2, at2 + len), 'compile');
		},
		async instantiate(v, given) {
			if (!(v instanceof Module)) {
				const [b, at2, len] = bytes(v, 'instantiate');
				v = b.slice(at2, at2 + len);
				await null;
			}
			return both(v, given, 'instantiate');
		},
		async compileStreaming(r) {
			return compile(await read(r, 'compileStreaming'),
				'compileStreaming');
		},
		async instantiateStreaming(r, given) {
			return both(await read(r, 'instantiateStreaming'), given,
				'instantiateStreaming');
		},
	};
	for (const k in functions2)
		defineProperty(WebAssembly, k, { value: functions2[k],
			writable: true, configurable: true, enumerable: true });
	for (const C of [Module, Instance, Memory, Table, Global]) {
		defineProperty(C.prototype, Symbol.toStringTag, { value:
			`WebAssembly.${C.name}`, configurable: true });
		hidden(WebAssembly, C.name, C);
	}
	errors.forEach(C => hidden(WebAssembly, C.name, C));
	defineProperty(WebAssembly, Symbol.toStringTag, { value: 'WebAssembly',
		configurable: true });
	// For sending one to others
	hidden(functions2, 'pack', m => of.custom(m[HANDLE]));
	WebAssembly[KEEP] = functions2.pack;
}

// A value as others can have it: a tree of what JSON has, and arrays that
// begin with what they stand for. What's in buffers goes beside it.
const VIEWS = { Int8Array, Uint8Array, Uint8ClampedArray, Int16Array,
	Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array,
	BigInt64Array, BigUint64Array, DataView };
const ERRORS = { Error, EvalError, RangeError, ReferenceError, SyntaxError,
	TypeError, URIError };
const PORT = Symbol('port');
function pack(v, moved = []) {
	const bufs = [], ports = [], seen = new Map(), blobs = new Map();
	if (!isArray(moved))
		moved = [...(typeof moved === 'object' ? moved?.transfer ?? [] :
			[])];
	if (new Set(moved).size !== moved.length)
		fail('DataCloneError', 'Something is to be moved twice.');
	for (const x of moved)
		if (x instanceof MessagePort) {
			if (!x[PORT])
				fail('DataCloneError', 'That port is moved ' +
					'already.');
			ports.push(x);
		} else if (!(x instanceof ArrayBuffer) || x.detached)
			fail('DataCloneError', `${show(x)} could not be moved.`);
	const list2 = all => all.map(tree);
	const tree = x => {
		switch (typeof x) {
		case 'undefined':
			return ['u'];
		case 'number':
			return isFinite(x) && !Object.is(x, -0) ? x : ['n',
				Object.is(x, -0) ? '-0' : text(x)];
		case 'bigint':
			return ['i', text(x)];
		case 'symbol': case 'function':
			fail('DataCloneError', `${typeof x === 'symbol' ?
				'Symbol' : 'A function'} could not be cloned.`);
		case 'object':
			break;
		default:
			return x;
		}
		if (x === null)
			return x;
		if (seen.has(x))
			return ['r', seen.get(x)];
		if (ArrayBuffer.isView(x)) {
			const kind2 = x instanceof DataView ? 'DataView' :
				x[Symbol.toStringTag], b = tree(x.buffer);
			seen.set(x, seen.size);
			return ['v', kind2, b, x.byteOffset, x.length ??
				x.byteLength];
		}
		seen.set(x, seen.size);
		if (isArray(x)) {
			const keys = Object.keys(x);
			if (keys.length === x.length && (!x.length || keys.at(-1)
				=== text(x.length - 1))) {
				const t = ['A'];
				for (let i = 0; i < x.length; i++)
					t.push(tree(x[i]));
				return t;
			}
			return ['a', x.length, ...keys.flatMap(k => [k, tree(
				x[k])])];
		}
		if (x instanceof Date)
			return ['d', x.getTime()];
		if (x instanceof RegExp)
			return ['x', x.source, x.flags];
		if (x instanceof Map)
			return ['m', ...list2([...x].flat())];
		if (x instanceof Set)
			return ['s', ...list2([...x])];
		if (x instanceof ArrayBuffer) {
			if (x.detached)
				fail('DataCloneError', 'An ArrayBuffer is ' +
					'detached and could not be cloned.');
			return ['b', bufs.push(x) - 1];
		}
		if (x instanceof Error)
			return ['e', text(x.name), text(x.message), text(x.stack
				?? ''), own(x, 'cause') ? [tree(x.cause)] : []];
		if (x instanceof DOMException)
			return ['D', x.message, x.name];
		if (x instanceof Boolean || x instanceof Number || x instanceof
			String)
			return ['o', tree(x.valueOf())];
		if (x instanceof Blob) {
			const b = bytesOf(x), k = blobs.get(b) ?? bufs.push(
				b.buffer) - 1;
			blobs.set(b, k);
			return ['f', k, x.type, ...x instanceof File ? [x.name,
				x.lastModified] : []];
		}
		if (x instanceof WebAssembly.Module)
			return ['W', bufs.push(WebAssembly[KEEP](x)) - 1];
		if (x instanceof ImageData)
			return ['I', tree(x.data), x.width, x.height];
		if (x instanceof MessagePort) {
			const i = ports.indexOf(x);
			if (i < 0)
				fail('DataCloneError', 'A MessagePort has to ' +
					'be moved.');
			return ['p', i];
		}
		if (x instanceof EventTarget || x instanceof Promise || x
			instanceof WeakMap || x instanceof WeakSet || x
			instanceof WeakRef || x[OTHER])
			fail('DataCloneError', `${show(x)} could not be ` +
				'cloned.');
		const t = ['{'];
		for (const k of Object.keys(x))
			t.push(k, tree(x[k]));
		return t;
	};
	const m = { v: tree(v), bufs, ports };
	m.bufs = bufs.map(b => moved.includes(b) ? b.transfer() : b.slice(0));
	for (const x of moved)
		if (x instanceof ArrayBuffer && !x.detached)
			x.transfer();
	m.ports = ports.map(p => {
		const q = new MessagePort(TRUSTED), at2 = q[PORT] = p[PORT];
		p[PORT] = null;
		at2.on = false;
		at2.me = q;
		return q;
	});
	return m;
}
function unpack(m) {
	const all = [], keep = x => { all.push(x); return x; };
	const pairs = (t, i, f) => {
		for (; i < t.length; i += 2)
			f(t[i], tree(t[i + 1]));
	};
	const put = (o, k, value) => k === '__proto__' ? defineProperty(o, k, {
		value, writable: true, enumerable: true, configurable: true }) :
		o[k] = value;
	const tree = t => {
		if (typeof t !== 'object' || t === null)
			return t;
		let x, b;
		switch (t[0]) {
		case 'u': return undefined;
		case 'n': return Number(t[1]);
		case 'i': return BigInt(t[1]);
		case 'r': return all[t[1]];
		case 'v':
			b = tree(t[2]);
			return keep(new VIEWS[t[1]](b, t[3], t[4]));
		case 'A':
			x = keep([]);
			for (let i = 1; i < t.length; i++)
				x.push(tree(t[i]));
			return x;
		case 'a':
			x = keep(new Array(t[1]));
			pairs(t, 2, (k, y) => put(x, k, y));
			return x;
		case '{':
			x = keep({});
			pairs(t, 1, (k, y) => put(x, k, y));
			return x;
		case 'd': return keep(new Date(t[1] ?? NaN));
		case 'x': return keep(new RegExp(t[1], t[2]));
		case 'm':
			x = keep(new Map());
			for (let i = 1; i < t.length; i += 2) {
				b = tree(t[i]);
				x.set(b, tree(t[i + 1]));
			}
			return x;
		case 's':
			x = keep(new Set());
			for (let i = 1; i < t.length; i++)
				x.add(tree(t[i]));
			return x;
		case 'b': return keep(m.bufs[t[1]]);
		case 'e':
			x = keep(new (own(ERRORS, t[1]) ? ERRORS[t[1]] : Error)(
				t[2]));
			hidden(x, 'stack', t[3]);
			if (t[4].length)
				hidden(x, 'cause', tree(t[4][0]));
			return x;
		case 'D': return keep(new DOMException(t[1], t[2]));
		case 'o': return keep(Object(tree(t[1])));
		case 'f':
			return keep(t.length > 3 ? new File([m.bufs[t[1]]], t[3],
				{ type: t[2], lastModified: t[4] }) : new Blob([
				m.bufs[t[1]]], { type: t[2] }));
		case 'W':
			return keep(new WebAssembly.Module(m.bufs[t[1]]));
		case 'I': {
			const at2 = all.length;
			all.push(null);
			b = tree(t[1]);
			return all[at2] = new ImageData(b, t[2], t[3]);
		}
		case 'p': return keep(m.ports[t[1]]);
		}
		throw new TypeError('That is no message.');
	};
	return tree(m.v);
}
function structuredClone(v, how) {
	return typeof v === 'object' && v !== null || how ? unpack(pack(v,
		how)) : typeof v === 'symbol' || typeof v === 'function' ?
		pack(v) : v;
}

// Ends of channels. As long as both are here, they know each other (other).
// If not, each one has a name of its own, and knows that of the other (far):
// the window knows which page has it.
const here = new Map(), away = new Set();
const newName = () => hex(new Uint8Array($.random(16)));
// To another process: f(names of ports, text, buffers)
function send(m, f) {
	const names = m.ports.map(p => {
		const s = p[PORT], o = s.other;
		p[PORT] = null;
		if (o) {
			s.name = newName();
			o.name = newName();
			s.far = o.name;
			o.far = s.name;
			s.other = o.other = null;
			here.set(o.name, o);
			$.port(o.name);
		}
		s.name ??= newName();
		here.delete(s.name);
		away.add(s.name);
		return [s.name, s.far ?? '', s.queue];
	});
	f(names.map(k => k[0]), JSON.stringify([m.v, names.map(k => k[1])]),
		m.bufs);
	for (const [k, , queue] of names)
		for (const m2 of queue)
			send(m2, (...a) => $.port(k, ...a));
}
// And from there
function receive(names, s, bufs) {
	const [v, far] = JSON.parse(s);
	return { v, bufs, ports: names.map((name2, i) => {
		const p = new MessagePort(TRUSTED), s2 = p[PORT];
		s2.name = name2;
		s2.far = far[i] || null;
		away.delete(name2);
		here.set(name2, s2);
		return p;
	}) };
}
function hearMessage(o, m, more) {
	let data;
	try {
		data = unpack(m);
	} catch {
		dispatch(o, new MessageEvent('messageerror', more), true);
		return;
	}
	dispatch(o, new MessageEvent('message', { ...more, data, ports: freeze([
		...m.ports]) }), true);
}
function runPort(s) {
	window.setTimeout(() => {
		if (s.on && s.queue.length)
			hearMessage(s.me, s.queue.shift());
	}, 0);
}
function takePort(s, m) {
	s.queue.push(m);
	if (s.on)
		runPort(s);
}
class MessagePort extends EventTarget {
	constructor(key) {
		closed(key);
		super();
		hidden(this, PORT, { me: this, other: null, name: null, far:
			null, on: false, queue: [] });
	}
	postMessage(v, how) {
		const s = this[PORT];
		if (!s || [...(isArray(how) ? how : how?.transfer ?? [])]
			.includes(this)) {
			if (s)
				fail('DataCloneError', 'A port can not be ' +
					'sent through itself.');
			return;
		}
		const m = pack(v, how);
		if (s.other)
			takePort(s.other, m);
		else if (s.far)
			send(m, (...a) => $.port(s.far, ...a));
	}
	start() {
		const s = this[PORT];
		if (!s || s.on)
			return;
		s.on = true;
		for (const m of s.queue)
			runPort(s);
	}
	close() {
		const s = this[PORT];
		if (!s)
			return;
		if (s.other)
			s.other.other = null;
		here.delete(s.name);
		s.other = s.far = null;
		s.on = false;
	}
	get onmessage() { return handler(this, 'message'); }
	set onmessage(f) { setHandler(this, 'message', f); this.start(); }
}
handlers(MessagePort.prototype, ['messageerror']);
class MessageChannel {
	constructor() {
		const a = new MessagePort(TRUSTED), b = new MessagePort(TRUSTED);
		a[PORT].other = b[PORT];
		b[PORT].other = a[PORT];
		defineProperties(this, { port1: { value: a, enumerable: true },
			port2: { value: b, enumerable: true } });
	}
}
const channels = new Set();
class BroadcastChannel extends EventTarget {
	constructor(name) {
		super();
		defineProperty(this, 'name', { value: text(name) });
		channels.add(this);
	}
	postMessage(v) {
		if (!channels.has(this))
			fail('InvalidStateError', 'The channel is closed.');
		for (const c of channels)
			if (c !== this && c.name === this.name) {
				const m = pack(v);
				later(() => channels.has(c) && hearMessage(c, m,
					{ origin }));
			}
		send(pack(v), (names, s, bufs) => $.cast(this.name, s, bufs));
	}
	close() { channels.delete(this); }
}
handlers(BroadcastChannel.prototype, ['message', 'messageerror']);

// ---- Other windows ----

// The numbers of these are those of wire.h.
const INNER = 0, UP = 1, TOP = 2, OPENED = 3, OPENER = 4;
const GO_UP = 2, GO_TOP = 3, GO_INNER = 4, GO_OPENED = 5, GO_OPEN = 6;
const OTHER = Symbol('other');
const others = new Map(), shut = new Set();
function targetOf(to) {
	const want = typeof to === 'object' ? to?.targetOrigin ?? '/' : text(
		to ?? '/');
	if (want === '*')
		return want;
	if (want === '/')
		return origin;
	return split(want)?.origin ?? fail('SyntaxError', `Invalid target ` +
		`origin '${want}'.`);
}
// They are in another process, always: there are only messages, and where they
// are can be changed.
function otherWindow(who, id, el) {
	const key = `${who} ${id}`, known = others.get(key);
	if (known)
		return known;
	const where = { [UP]: GO_UP, [TOP]: GO_TOP, [INNER]: GO_INNER, [OPENED]:
		GO_OPENED }[who];
	const goes = (v, replace = false) => {
		const u = $.join($.url(true), text(v));
		if (u === null)
			fail('SyntaxError', `'${v}' is not a valid URL.`);
		if (where)
			$.goTo(where, id, u, replace);
	};
	const place = { __proto__: null, assign: v => goes(v), replace: v =>
		goes(v, true) };
	const denied = k => fail('SecurityError', `Blocked a frame with origin` +
		` "${origin}" from accessing "${text(k)}" of another window.`);
	const quiet = k => typeof k === 'symbol' || k === 'then';
	const its = new Proxy(place, {
		get: (o, k) => k in o ? o[k] : quiet(k) ? undefined : denied(k),
		set(o, k, v) {
			if (k !== 'href')
				denied(k);
			goes(v);
			return true;
		},
	});
	const isShut = () => shut.has(key) || (who === INNER && $.frame(el) !==
		id);
	const all = {
		__proto__: null,
		postMessage(v, to, moved) {
			const want = targetOf(to);
			send(pack(v, moved ?? (typeof to === 'object' ? to :
				undefined)), (...a) => $.post(who, id, want,
				...a));
		},
		focus() {}, blur() {},
		close() { who === OPENED && $.shutOther(id); },
		opener: null,
	};
	// A frame in there
	const inside = k => {
		const s = typeof k === 'string' && k !== '' ? $.lookIn(who, id,
			k) : null;
		if (s === null)
			return;
		const [who2, id2] = s.split(' ').map(Number);
		return who2 < 0 ? window : otherWindow(who2, id2, who2 ===
			INNER ? $.frames().find(f => $.frame(f) === id2) :
			undefined);
	};
	const w = new Proxy(all, {
		get(o, k) {
			switch (k) {
			case OTHER: return true;
			case 'window': case 'self': case 'frames': return w;
			case 'parent':
				return who === INNER ? window : who === UP &&
					!kin.upIsTop ? otherWindow(TOP, 0) : w;
			case 'top':
				return who === INNER ? window.top : who === UP ?
					w.parent : w;
			case 'opener':
				return who === OPENED ? window : null;
			case 'location': return its;
			case 'closed': return isShut();
			case 'length': return Number($.lookIn(who, id, ''));
			}
			if (k in o)
				return o[k];
			// Nothing is in it, so what's here is as good.
			if (who === INNER && isBlank(el))
				return k === 'document' ? blankPage(el) : k ===
					'frameElement' ? el : typeof k ===
					'string' ? window[k] : undefined;
			return quiet(k) ? undefined : inside(k) ?? (/^\d+$/
				.test(k) ? undefined : denied(k));
		},
		set(o, k, v) {
			if (k === 'location')
				goes(v);
			else if (who !== INNER || !isBlank(el))
				denied(k);
			return true;
		},
		has: (o, k) => k in o || ['window', 'self', 'frames', 'parent',
			'top', 'location', 'closed', 'length'].includes(k),
		getPrototypeOf: () => null,
		setPrototypeOf: () => false,
		deleteProperty: (o, k) => denied(k),
		defineProperty: (o, k) => denied(k),
		ownKeys: () => [],
		getOwnPropertyDescriptor: () => undefined,
	});
	others.set(key, w);
	return w;
}
const isBlank = el => !el.hasAttribute('srcdoc') && /^\s*($|about:|javascript:)/i
	.test(el.getAttribute('src') ?? '');
// Scripts write into frames that have no page. What they make of this one
// becomes the frame's page as a whole.
const blankPage = el => kept(el, 'blank', () => {
	let d = $.page('<!DOCTYPE html><html><head></head><body></body></html>'),
		written = null, due = false;
	const give2 = () => {
		if (due)
			return;
		due = true;
		later(() => {
			due = false;
			const id = $.frame(el);
			if (id && isBlank(el))
				$.frameText(id, written ?? '<!DOCTYPE html>' +
					d.documentElement?.outerHTML);
		});
	};
	const more = {
		open() { written = ''; return d; },
		write(...a) {
			written = (written ?? '') + a.join('');
			d.documentElement.innerHTML = written;
			give2();
		},
		writeln(...a) { more.write(...a, '\n'); },
		close() { give2(); },
	};
	for (const k in more)
		hidden(d, k, more[k]);
	get(d, 'defaultView', () => el.contentWindow);
	get(d, 'readyState', () => 'complete');
	new MutationObserver(give2).observe(d, { childList: true, subtree: true,
		attributes: true, characterData: true });
	return d;
});

let lastOpened = 0;
const openedNames = new Map();
function openWindow(url, target = '', how = '') {
	const u = url === undefined || url === '' ? 'about:blank' : $.join($.url(
		true), text(url));
	if (u === null)
		fail('SyntaxError', `'${url}' is not a valid URL.`);
	target = text(target);
	if (/^_(self|top|parent)$/i.test(target)) {
		const w = /self/i.test(target) ? window : /top/i.test(target) ?
			window.top : window.parent;
		if (w === window)
			$.go(u, false, false);
		else
			w.location = u;
		return w;
	}
	const own2 = target && $.frames().find(f => f.name === target);
	if (own2) {
		own2.contentWindow.location = u;
		return own2.contentWindow;
	}
	if (/\bno(opener|referrer)\b(?!\s*=\s*(0|no|false))/i.test(how)) {
		$.go(u, false, true);
		return null;
	}
	const was = openedNames.get(target);
	if (was && !shut.has(`${OPENED} ${was}`)) {
		if (url !== undefined && url !== '')
			$.goTo(GO_OPENED, was, u, false);
		return otherWindow(OPENED, was);
	}
	const id = ++lastOpened;
	if (target && !/^_blank$/i.test(target))
		openedNames.set(target, id);
	$.goTo(GO_OPEN, id, u, false);
	return otherWindow(OPENED, id);
}

// ---- Sound that scripts make ----

// Nodes and what's between them are in graph.c; these only tell it. All of it is
// made when a page first asks for one of the names.
const soundNames = ['AudioContext', 'OfflineAudioContext', 'BaseAudioContext',
	'AudioNode', 'AudioParam', 'AudioParamMap', 'AudioBuffer',
	'AudioListener', 'AudioDestinationNode', 'AudioScheduledSourceNode',
	'AudioBufferSourceNode', 'OscillatorNode', 'ConstantSourceNode',
	'GainNode', 'BiquadFilterNode', 'IIRFilterNode', 'DelayNode',
	'DynamicsCompressorNode', 'WaveShaperNode', 'StereoPannerNode',
	'PannerNode', 'ConvolverNode', 'AnalyserNode', 'ChannelSplitterNode',
	'ChannelMergerNode', 'MediaElementAudioSourceNode',
	'ScriptProcessorNode', 'AudioWorkletNode', 'AudioWorklet', 'Worklet',
	'PeriodicWave', 'AudioProcessingEvent', 'OfflineAudioCompletionEvent'];
let soundGesture = nothing, soundEar = nothing, soundNews = nothing;
const sounds = onceMade(() => {
	const A = Symbol('audio'), BIG = 3.4028234663852886e38, MODES = ['max',
		'clamped-max', 'explicit'];
	// As in graph.h
	const OUT = 0, GAIN = 1, TONE = 2, CLIP = 3, STEADY = 4, FILTER = 5, IIR =
		6, DELAY = 7, PRESS = 8, SHAPE = 9, PAN = 10, PLACE = 11, ECHO =
		12, LOOK = 13, SPLIT = 14, MERGE = 15, MEDIA = 16, SCRIPT = 17,
		WORKLET = 18;
	const COUNT = 0, MODE = 1, SPEAKERS = 2, KIND = 3, LOOP = 4,
		LOOP_START = 5, LOOP_END = 6, LONGEST = 7, NORMAL = 8, MODEL =
		9, NEAR = 10, FAR = 11, FALL = 12, INNER_CONE = 13, OUTER_CONE =
		14, OUTER_GAIN = 15, SIZE = 16, OUTPUTS = 17, DONE = 18;
	const SET = 0, AT = 1, LINE = 2, UP = 3, TOWARD = 4, CURVE = 5, CANCEL =
		6, HOLD = 7, EACH = 8;
	const ENDED = 0, WORK = 1, RENDERED = 2, WAITS = 3, DECODED = 10;

	const number = (v, what = 'The provided value') => {
		v = +v;
		if (!Number.isFinite(v))
			throw new TypeError(`${what} is non-finite.`);
		return v;
	};
	const whole = v => Math.trunc(+v) || 0;
	const time = v => {
		v = number(v);
		if (v < 0)
			throw new RangeError(`The time (${v}) must not be ` +
				'negative.');
		return v;
	};
	const floatsOf = v => {
		if (v instanceof Float32Array)
			return v;
		if (v === null || typeof v !== 'object')
			throw new TypeError('The provided value is not of ' +
				"type 'Float32Array'.");
		return Float32Array.from(v, x => number(x));
	};
	const range = (v, least, most, name = 'NotSupportedError') => {
		if (!(v >= least && v <= most))
			fail(name, `The value provided (${v}) is outside the ` +
				`range [${least}, ${most}].`);
		return v;
	};
	const rateOf = v => range(number(v), 3000, 768000);

	// Those that run, or are about to be done: they stay.
	const live = new Map(), jobs = new Map();
	const clipsGone = new FinalizationRegistry(id => $.audioClipEnd(id));
	const nodesGone = new FinalizationRegistry(({ c, id }) => {
		if (!c.over)
			$.audioDrop(c.id, id);
	});
	const contextsGone = new FinalizationRegistry(c => {
		if (!c.over)
			$.audioEnd(c.id);
		c.over = true;
	});

	class AudioBuffer {
		constructor(how) {
			if (how === null || typeof how !== 'object')
				throw new TypeError("The provided value is not " +
					"of type 'AudioBufferOptions'.");
			const many = whole(how.numberOfChannels ?? 1), length =
				whole(how.length), rate = number(how.sampleRate);
			range(many, 1, 32);
			range(length, 1, 1e9);
			rateOf(rate);
			hidden(this, A, { rate, length, clip: 0, all:
				Array.from({ length: many }, () =>
				new Float32Array(length)) });
		}
		get sampleRate() { return this[A].rate; }
		get length() { return this[A].length; }
		get duration() { return this[A].length / this[A].rate; }
		get numberOfChannels() { return this[A].all.length; }
		getChannelData(k) {
			k = k >>> 0;
			if (k >= this[A].all.length)
				fail('IndexSizeError', `The channel index (${k}) ` +
					'exceeds the number of channels.');
			return this[A].all[k];
		}
		copyFromChannel(to, k, from = 0) {
			const s = this.getChannelData(k);
			from = from >>> 0;
			if (from < s.length)
				to.set(s.subarray(from, from + to.length));
		}
		copyToChannel(s, k, from = 0) {
			const to = this.getChannelData(k);
			from = from >>> 0;
			if (from < to.length)
				to.set(s.subarray(0, to.length - from), from);
		}
	}
	// One of what's already there, without a copy
	const bufferOf = (all, rate) => {
		const b = Object.create(AudioBuffer.prototype);
		hidden(b, A, { rate, length: all[0].length, clip: 0, all });
		return b;
	};
	const clip = (c, id, b) => {
		if (!b)
			return $.audioClip(c.id, id, 0, null, 0);
		const s = b[A], was = s.clip;
		s.clip = $.audioClip(c.id, id, was, s.all, s.rate) || was;
		if (!was && s.clip)
			clipsGone.register(b, s.clip);
	};

	class AudioParam {
		constructor(key) { closed(key); }
		get value() {
			const p = this[A];
			return $.audioValue(p.c.id, p.id, p.at);
		}
		set value(v) { change(this, SET, Math.fround(number(v)), 0); }
		get defaultValue() { return this[A].usual; }
		get minValue() { return this[A].least; }
		get maxValue() { return this[A].most; }
		get automationRate() { return this[A].each ? 'k-rate' : 'a-rate'; }
		set automationRate(v) {
			const p = this[A];
			if (v !== 'a-rate' && v !== 'k-rate')
				return;
			if (p.fixed && (v === 'k-rate') !== p.each)
				fail('InvalidStateError', 'The automation rate ' +
					'of this param cannot be changed.');
			p.each = v === 'k-rate';
			change(this, EACH, p.each ? 1 : 0, 0);
		}
		setValueAtTime(v, t) {
			return change(this, AT, number(v), time(t));
		}
		linearRampToValueAtTime(v, t) {
			return change(this, LINE, number(v), time(t));
		}
		exponentialRampToValueAtTime(v, t) {
			v = number(v);
			if (Math.fround(v) === 0)
				throw new RangeError('The float target value ' +
					`provided (${v}) should not be 0.`);
			return change(this, UP, v, time(t));
		}
		setTargetAtTime(v, t, slow) {
			return change(this, TOWARD, number(v), time(t),
				time(slow));
		}
		setValueCurveAtTime(v, t, lasts) {
			v = floatsOf(v);
			if (v.length < 2)
				fail('InvalidStateError', 'The curve length ' +
					`provided (${v.length}) is less than 2.`);
			t = time(t);
			if (!(number(lasts) > 0))
				throw new RangeError('The duration must be ' +
					'positive.');
			return change(this, CURVE, 0, t, +lasts, v);
		}
		cancelScheduledValues(t) { return change(this, CANCEL, 0, time(t)); }
		cancelAndHoldAtTime(t) { return change(this, HOLD, 0, time(t)); }
	}
	const change = (o, what, v, t, more = 0, curve) => {
		const p = o[A];
		if (!$.audioChange(p.c.id, p.id, p.at, what, v, t, more, curve))
			fail('NotSupportedError', 'It overlaps with a value ' +
				'curve, or with something else within one.');
		return o;
	};
	// about: its first value, the least, the most, k-rate, and that that stays
	const param = (node, c, id, at, [usual = 0, least = -BIG, most = BIG,
		each = false, fixed = each] = []) => {
		const p = new AudioParam(TRUSTED);
		hidden(p, A, { node, c, id, at, usual: Math.fround(usual), least,
			most, each, fixed });
		$.audioParam(c.id, id, at, usual, least, most);
		return p;
	};

	class AudioNode extends EventTarget {
		constructor(key) {
			closed(key);
			super();
		}
		get context() { return this[A].context; }
		get numberOfInputs() { return this[A].ins; }
		get numberOfOutputs() { return this[A].outs; }
		get channelCount() { return this[A].count; }
		set channelCount(v) {
			const n = this[A];
			v = whole(v);
			if (v === n.count)
				return;
			if (v < 1 || v > 32)
				fail('NotSupportedError', `The channel count ` +
					`provided (${v}) is outside the range ` +
					'[1, 32].');
			n.may?.(v, n.mode);
			n.count = v;
			say(this, COUNT, v);
		}
		get channelCountMode() { return this[A].mode; }
		set channelCountMode(v) {
			const n = this[A];
			if (!MODES.includes(v) || v === n.mode)
				return;
			n.may?.(n.count, v);
			n.mode = v;
			say(this, MODE, MODES.indexOf(v));
		}
		get channelInterpretation() { return this[A].means; }
		set channelInterpretation(v) {
			const n = this[A];
			if ((v !== 'speakers' && v !== 'discrete') || v ===
				n.means)
				return;
			if (n.kind === SPLIT)
				fail('InvalidStateError', 'The channel ' +
					'interpretation cannot be changed.');
			n.means = v;
			say(this, SPEAKERS, v === 'speakers' ? 1 : 0);
		}
		connect(to, out = 0, into = 0) {
			const n = this[A];
			const isParam = to instanceof AudioParam;
			if (!isParam && !(to instanceof AudioNode))
				throw new TypeError("parameter 1 is not of type " +
					"'AudioNode'.");
			out = out >>> 0;
			into = into >>> 0;
			if (to[A].c !== n.c)
				fail('InvalidAccessError', 'cannot connect to an ' +
					'AudioNode belonging to a different ' +
					'audio context.');
			if (out >= n.outs)
				fail('IndexSizeError', `output index (${out}) ` +
					'exceeds number of outputs.');
			if (isParam)
				return void $.audioLink(n.c.id, n.id, out, to[A]
					.id, 0, to[A].at);
			if (into >= to[A].ins)
				fail('IndexSizeError', `input index (${into}) ` +
					'exceeds number of inputs.');
			$.audioLink(n.c.id, n.id, out, to[A].id, into, -1);
			return to;
		}
		disconnect(to, out, into) {
			const n = this[A];
			let any;
			if (typeof to === 'number')
				[to, out] = [undefined, to];
			if (out !== undefined && (out = out >>> 0) >= n.outs)
				fail('IndexSizeError', `output index (${out}) ` +
					'exceeds number of outputs.');
			if (to === undefined) {
				$.audioUnlink(n.c.id, n.id, out ?? -1, -1, -1, -1);
				return;
			}
			if (to instanceof AudioParam)
				any = $.audioUnlink(n.c.id, n.id, out ?? -1,
					to[A].id, -1, to[A].at);
			else if (to instanceof AudioNode) {
				if (into !== undefined && (into = into >>> 0) >=
					to[A].ins)
					fail('IndexSizeError', 'input index (' +
						`${into}) exceeds number of ` +
						'inputs.');
				any = $.audioUnlink(n.c.id, n.id, out ?? -1,
					to[A].id, into ?? -1, -1);
			} else
				throw new TypeError("parameter 1 is not of type " +
					"'AudioNode'.");
			if (!any || to[A].c !== n.c)
				fail('InvalidAccessError', 'the given ' +
					'destination is not connected.');
		}
	}
	const say = (o, what, v) => $.audioSay(o[A].c.id, o[A].id, what, v);

	// about: inputs, outputs, and for each param what param() takes; count,
	// mode, means: for channels; may: what's allowed there
	const begin = (o, context, kind, how, { ins = 1, outs = 1, params = {},
		count = 2, mode = 'max', means = 'speakers', may = null, extra =
		0 } = {}) => {
		if (!(context instanceof BaseAudioContext))
			throw new TypeError("parameter 1 is not of type " +
				"'BaseAudioContext'.");
		const c = context[A].c, id = $.audioNode(c.id, kind, ins, outs,
			extra);
		if (id < 0)
			fail('NotSupportedError', 'There are too many nodes.');
		hidden(o, A, { context, c, id, kind, ins, outs, count, mode,
			means, may: null });
		nodesGone.register(o, { c, id });
		if (count !== 2)
			say(o, COUNT, count);
		if (mode !== 'max')
			say(o, MODE, MODES.indexOf(mode));
		if (means !== 'speakers')
			say(o, SPEAKERS, 0);
		let at = 0;
		for (const k in params) {
			const p = param(o, c, id, at++, params[k]);
			o[A][k] = p;
			if (how?.[k] !== undefined)
				p.value = how[k];
		}
		o[A].may = may;
		for (const k of ['channelCount', 'channelCountMode',
			'channelInterpretation'])
			if (how?.[k] !== undefined)
				o[k] = how[k];
		return o[A];
	};
	// Getters for the params, which are in there under their names
	const withParams = (c, ...names) => {
		for (const k of names)
			get(c.prototype, k, function () { return this[A][k]; });
	};
	// A property that the graph is told of: what it is, and what's allowed
	const told = (c, name, what, check) => get(c.prototype, name, function () {
		return this[A][name];
	}, function (v) {
		v = check(v, this);
		if (v === undefined)
			return;
		this[A][name] = v;
		say(this, what, typeof v === 'boolean' ? v ? 1 : 0 : v);
	});
	const choice = (c, name, what, all) => get(c.prototype, name, function () {
		return this[A][name];
	}, function (v) {
		v = text(v);
		if (!all.includes(v))
			return;
		this[A][name] = v;
		say(this, what, all.indexOf(v));
	});
	const options = (o, how, ...names) => {
		for (const k of names)
			if (how?.[k] !== undefined)
				o[k] = how[k];
	};
	const few = (count, mode) => {
		if (count > 2 || mode === 'max')
			fail('NotSupportedError', 'This node has two channels ' +
				'at most.');
	};
	const never = () => fail('InvalidStateError', 'The channels of this ' +
		'node cannot be changed.');

	class AudioDestinationNode extends AudioNode {
		get maxChannelCount() {
			return this[A].context instanceof OfflineAudioContext ?
				this[A].count : 2;
		}
	}
	class AudioListener {
		constructor(key) { closed(key); }
		setPosition(x, y, z) {
			this.positionX.value = x;
			this.positionY.value = y;
			this.positionZ.value = z;
		}
		setOrientation(x, y, z, a, b, c) {
			this.forwardX.value = x;
			this.forwardY.value = y;
			this.forwardZ.value = z;
			this.upX.value = a;
			this.upY.value = b;
			this.upZ.value = c;
		}
	}
	const earParams = { positionX: 0, positionY: 0, positionZ: 0, forwardX: 0,
		forwardY: 0, forwardZ: -1, upX: 0, upY: 1, upZ: 0 };
	withParams(AudioListener, ...Object.keys(earParams));

	class PeriodicWave {
		constructor(context, how) {
			if (!(context instanceof BaseAudioContext))
				throw new TypeError("parameter 1 is not of type " +
					"'BaseAudioContext'.");
			let re = how?.real, im = how?.imag;
			re &&= floatsOf(re);
			im &&= floatsOf(im);
			if (re && im && re.length !== im.length)
				fail('IndexSizeError', 'length of real array (' +
					`${re.length}) and length of imaginary ` +
					`array (${im.length}) must match.`);
			if ((re ?? im)?.length < 2)
				fail('IndexSizeError', 'The length must be at ' +
					'least 2.');
			if (!re && !im)
				im = new Float32Array([0, 1]);
			re ??= new Float32Array(im.length);
			im ??= new Float32Array(re.length);
			hidden(this, A, { re: re.slice(), im: im.slice(), asIs:
				!!how?.disableNormalization });
		}
	}

	// ---- Those that play ----

	class AudioScheduledSourceNode extends AudioNode {
		start(when = 0) { begins(this, time(when), 0, -1); }
		stop(when = 0) {
			when = time(when);
			if (!this[A].started)
				fail('InvalidStateError', 'cannot call stop ' +
					'without calling start first.');
			$.audioStop(this[A].c.id, this[A].id, when);
		}
	}
	handlers(AudioScheduledSourceNode.prototype, ['ended']);
	const begins = (o, when, from, lasts) => {
		const n = o[A], x = n.context[A];
		if (n.started)
			fail('InvalidStateError', 'cannot call start more than ' +
				'once.');
		n.started = true;
		x.playing.set(n.id, o);
		$.audioStart(n.c.id, n.id, when, from, lasts);
		x.wanted = true;
		wake(n.context);
	};
	class OscillatorNode extends AudioScheduledSourceNode {
		constructor(c, how) {
			super(TRUSTED);
			const most = c?.sampleRate / 2;
			begin(this, c, TONE, how, { ins: 0, params: { frequency:
				[440, -most, most], detune: [0, -153600,
				153600] } });
			this[A].type = 'sine';
			if (how?.periodicWave)
				this.setPeriodicWave(how.periodicWave);
			else if (how?.type !== undefined)
				this.type = how.type;
		}
		get type() { return this[A].type; }
		set type(v) {
			const k = ['sine', 'square', 'sawtooth', 'triangle',
				'custom'].indexOf(text(v));
			if (k === 4)
				fail('InvalidStateError', "'type' cannot be set " +
					"directly to 'custom'.  Use " +
					'setPeriodicWave() to create a custom ' +
					'Oscillator type.');
			if (k < 0)
				return;
			this[A].type = text(v);
			$.audioWave(this[A].c.id, this[A].id, null, null);
			say(this, KIND, k);
		}
		setPeriodicWave(w) {
			if (!(w instanceof PeriodicWave))
				throw new TypeError("parameter 1 is not of type " +
					"'PeriodicWave'.");
			this[A].type = 'custom';
			$.audioWave(this[A].c.id, this[A].id, w[A].re, w[A].im,
				w[A].asIs);
		}
	}
	withParams(OscillatorNode, 'frequency', 'detune');
	class ConstantSourceNode extends AudioScheduledSourceNode {
		constructor(c, how) {
			super(TRUSTED);
			begin(this, c, STEADY, how, { ins: 0, params: { offset:
				[1] } });
		}
	}
	withParams(ConstantSourceNode, 'offset');
	class AudioBufferSourceNode extends AudioScheduledSourceNode {
		constructor(c, how) {
			super(TRUSTED);
			assign(begin(this, c, CLIP, how, { ins: 0, params: {
				playbackRate: [1, -BIG, BIG, true], detune: [0,
				-BIG, BIG, true] } }), { buffer: null, loop:
				false, loopStart: 0, loopEnd: 0 });
			options(this, how, 'buffer', 'loop', 'loopStart',
				'loopEnd');
		}
		get buffer() { return this[A].buffer; }
		set buffer(b) {
			const n = this[A];
			if (b !== null && !(b instanceof AudioBuffer))
				throw new TypeError("Failed to convert value to " +
					"'AudioBuffer'.");
			if (b && n.had)
				fail('InvalidStateError', 'Cannot set buffer to ' +
					'non-null after it has been already ' +
					'been set to a non-null buffer');
			n.had ||= !!b;
			n.buffer = b;
			if (n.started || !b)
				clip(n.c, n.id, b);
		}
		start(when = 0, from, lasts) {
			const n = this[A];
			when = time(when);
			from = from === undefined ? 0 : time(from);
			lasts = lasts === undefined ? -1 : time(lasts);
			if (!n.started && n.buffer) {
				// What's in there now is what counts.
				clip(n.c, n.id, n.buffer);
				from = Math.min(from, n.buffer.duration);
			}
			begins(this, when, from, lasts);
		}
	}
	withParams(AudioBufferSourceNode, 'playbackRate', 'detune');
	told(AudioBufferSourceNode, 'loop', LOOP, v => !!v);
	told(AudioBufferSourceNode, 'loopStart', LOOP_START, v => number(v));
	told(AudioBufferSourceNode, 'loopEnd', LOOP_END, v => number(v));

	// ---- Those that change it ----

	class GainNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			begin(this, c, GAIN, how, { params: { gain: [1] } });
		}
	}
	withParams(GainNode, 'gain');
	const answer = (o, hz, much, turned) => {
		if (hz.length !== much.length || hz.length !== turned.length)
			fail('InvalidAccessError', 'The arrays must be as long ' +
				'as each other.');
		$.audioAnswer(o[A].c.id, o[A].id, hz, much, turned);
	};
	class BiquadFilterNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			begin(this, c, FILTER, how, { params: { frequency: [350,
				0, c?.sampleRate / 2], detune: [0, -153600,
				153600], Q: [1], gain: [0, -BIG, 1541.273681640625]
				} }).type = 'lowpass';
			options(this, how, 'type');
		}
		getFrequencyResponse(hz, much, turned) {
			answer(this, hz, much, turned);
		}
	}
	withParams(BiquadFilterNode, 'frequency', 'detune', 'Q', 'gain');
	choice(BiquadFilterNode, 'type', KIND, ['lowpass', 'highpass',
		'bandpass', 'lowshelf', 'highshelf', 'peaking', 'notch',
		'allpass']);
	class IIRFilterNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			const f = [...how.feedforward].map(x => number(x)), b =
				[...how.feedback].map(x => number(x));
			for (const v of [f, b])
				if (v.length < 1 || v.length > 20)
					fail('NotSupportedError', 'There must be ' +
						'from 1 to 20 coefficients.');
			if (b[0] === 0 || f.every(x => x === 0))
				fail('InvalidStateError', 'The first feedback ' +
					'coefficient and all of the feedforward ' +
					'ones cannot be zero.');
			begin(this, c, IIR, how);
			$.audioIir(this[A].c.id, this[A].id, f, b);
		}
		getFrequencyResponse(hz, much, turned) {
			answer(this, hz, much, turned);
		}
	}
	class DelayNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			const most = number(how?.maxDelayTime ?? 1);
			if (!(most > 0 && most < 180))
				fail('NotSupportedError', `The max delay (${most
					}) must be between 0 and 180.`);
			begin(this, c, DELAY, how, { params: { delayTime: [0, 0,
				most] } });
			say(this, LONGEST, most);
		}
	}
	withParams(DelayNode, 'delayTime');
	class DynamicsCompressorNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			begin(this, c, PRESS, how, { params: {
				threshold: [-24, -100, 0, true], knee: [30, 0,
				40, true], ratio: [12, 1, 20, true], attack:
				[Math.fround(0.003), 0, 1, true], release: [0.25,
				0, 1, true] }, mode: 'clamped-max', may: few });
		}
		get reduction() {
			return $.audioPressed(this[A].c.id, this[A].id);
		}
	}
	withParams(DynamicsCompressorNode, 'threshold', 'knee', 'ratio',
		'attack', 'release');
	class WaveShaperNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			assign(begin(this, c, SHAPE, how), { curve: null, more:
				'none' });
			options(this, how, 'curve', 'oversample');
		}
		get curve() { return this[A].curve; }
		set curve(v) {
			if (v !== null) {
				v = floatsOf(v);
				if (v.length < 2)
					fail('InvalidStateError', 'The curve ' +
						'must have a length of at least ' +
						'2.');
				v = v.slice();
			}
			this[A].curve = v;
			$.audioCurve(this[A].c.id, this[A].id, v);
		}
		get oversample() { return this[A].more; }
		set oversample(v) {
			if (['none', '2x', '4x'].includes(v))
				this[A].more = v;
		}
	}
	class StereoPannerNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			begin(this, c, PAN, how, { params: { pan: [0, -1, 1] },
				mode: 'clamped-max', may: few });
		}
	}
	withParams(StereoPannerNode, 'pan');
	class PannerNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			assign(begin(this, c, PLACE, how, { params: { positionX:
				[0], positionY: [0], positionZ: [0],
				orientationX: [1], orientationY: [0],
				orientationZ: [0] }, mode: 'clamped-max', may:
				few }), { panningModel: 'equalpower',
				distanceModel: 'inverse', refDistance: 1,
				maxDistance: 10000, rolloffFactor: 1,
				coneInnerAngle: 360, coneOuterAngle: 360,
				coneOuterGain: 0 });
			options(this, how, 'panningModel', 'distanceModel',
				'refDistance', 'maxDistance', 'rolloffFactor',
				'coneInnerAngle', 'coneOuterAngle',
				'coneOuterGain');
		}
		get panningModel() { return this[A].panningModel; }
		set panningModel(v) {
			if (v === 'equalpower' || v === 'HRTF')
				this[A].panningModel = v;
		}
		setPosition(x, y, z) {
			this.positionX.value = x;
			this.positionY.value = y;
			this.positionZ.value = z;
		}
		setOrientation(x, y, z) {
			this.orientationX.value = x;
			this.orientationY.value = y;
			this.orientationZ.value = z;
		}
	}
	withParams(PannerNode, 'positionX', 'positionY', 'positionZ',
		'orientationX', 'orientationY', 'orientationZ');
	choice(PannerNode, 'distanceModel', MODEL, ['linear', 'inverse',
		'exponential']);
	const noLess = least => v => {
		if (!(number(v) >= least) || (least === 1e-30 && v <= 0))
			throw new RangeError(`The value (${v}) is too small.`);
		return +v;
	};
	told(PannerNode, 'refDistance', NEAR, noLess(0));
	told(PannerNode, 'maxDistance', FAR, noLess(1e-30));
	told(PannerNode, 'rolloffFactor', FALL, noLess(0));
	told(PannerNode, 'coneInnerAngle', INNER_CONE, v => number(v));
	told(PannerNode, 'coneOuterAngle', OUTER_CONE, v => number(v));
	told(PannerNode, 'coneOuterGain', OUTER_GAIN, v => range(number(v), 0, 1,
		'InvalidStateError'));
	class ConvolverNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			assign(begin(this, c, ECHO, how, { mode: 'clamped-max',
				may: few }), { buffer: null, normalize: true });
			if (how?.disableNormalization)
				this.normalize = false;
			options(this, how, 'buffer');
		}
		get buffer() { return this[A].buffer; }
		set buffer(b) {
			const n = this[A];
			if (b !== null && !(b instanceof AudioBuffer))
				throw new TypeError("Failed to convert value to " +
					"'AudioBuffer'.");
			if (b && (![1, 2, 4].includes(b.numberOfChannels) ||
				b.sampleRate !== n.context.sampleRate))
				fail('NotSupportedError', 'The buffer must have ' +
					"1, 2, or 4 channels, and the context's " +
					'sample-rate.');
			n.buffer = b;
			clip(n.c, n.id, b);
		}
	}
	told(ConvolverNode, 'normalize', NORMAL, v => !!v);
	class AnalyserNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			assign(begin(this, c, LOOK, how), { fftSize: 2048, least:
				-100, most: -30, smooth: 0.8 });
			options(this, how, 'fftSize', 'smoothingTimeConstant');
			const least = number(how?.minDecibels ?? -100), most =
				number(how?.maxDecibels ?? -30);
			if (!(least < most))
				fail('IndexSizeError', 'minDecibels must be less ' +
					'than maxDecibels.');
			assign(this[A], { least, most });
		}
		get frequencyBinCount() { return this[A].fftSize / 2; }
		get minDecibels() { return this[A].least; }
		set minDecibels(v) {
			if (!(number(v) < this[A].most))
				fail('IndexSizeError', 'The minDecibels must be ' +
					'less than maxDecibels.');
			this[A].least = +v;
		}
		get maxDecibels() { return this[A].most; }
		set maxDecibels(v) {
			if (!(number(v) > this[A].least))
				fail('IndexSizeError', 'The maxDecibels must be ' +
					'greater than minDecibels.');
			this[A].most = +v;
		}
		get smoothingTimeConstant() { return this[A].smooth; }
		set smoothingTimeConstant(v) {
			this[A].smooth = range(number(v), 0, 1, 'IndexSizeError');
		}
		getFloatTimeDomainData(to) { look(this, to, false); }
		getByteTimeDomainData(to) { look(this, to, false); }
		getFloatFrequencyData(to) { look(this, to, true); }
		getByteFrequencyData(to) { look(this, to, true); }
	}
	const look = (o, to, waves) => {
		const n = o[A], most = waves ? n.fftSize / 2 : n.fftSize;
		if (to.length > most)
			to = to.subarray(0, most);
		// All of the sound that's looked at, of which this is the start
		if (!waves && to.length < most) {
			const all = new to.constructor(most);
			look(o, all, false);
			to.set(all.subarray(0, to.length));
			return;
		}
		$.audioLook(n.c.id, n.id, to, waves, n.smooth, n.least, n.most);
	};
	told(AnalyserNode, 'fftSize', SIZE, v => {
		v = v >>> 0;
		if (v < 32 || v > 32768 || (v & (v - 1)) !== 0)
			fail('IndexSizeError', `The value provided (${v}) is ` +
				'not a power of two in the range [32, 32768].');
		return v;
	});
	class ChannelSplitterNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			const n = range(whole(how?.numberOfOutputs ?? 6), 1, 32,
				'IndexSizeError');
			begin(this, c, SPLIT, how, { outs: n, count: n, mode:
				'explicit', means: 'discrete', may: never });
		}
	}
	class ChannelMergerNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			const n = range(whole(how?.numberOfInputs ?? 6), 1, 32,
				'IndexSizeError');
			begin(this, c, MERGE, how, { ins: n, count: 1, mode:
				'explicit', may: never });
		}
	}
	class MediaElementAudioSourceNode extends AudioNode {
		constructor(c, how) {
			super(TRUSTED);
			const el = how?.mediaElement;
			if (!(el instanceof window.HTMLMediaElement))
				throw new TypeError("parameter 2 is not of type " +
					"'HTMLMediaElement'.");
			if (el[A])
				fail('InvalidStateError', 'HTMLMediaElement ' +
					'already connected previously to a ' +
					'different MediaElementSourceNode.');
			begin(this, c, MEDIA, null, { ins: 0 }).el = el;
			hidden(el, A, this);
			soundEar(el);
		}
		get mediaElement() { return this[A].el; }
	}
	// Each time it's loaded, there's another player that has to know.
	soundEar = el => {
		const n = el[A]?.[A];
		if (n && !n.c.over)
			$.audioEar(n.c.id, n.id, el);
	};

	// ---- Scripts that make sound ----

	const parts = (flat, many, n) => {
		let at = 0;
		return many.map(k => Array.from({ length: k }, () =>
			flat.subarray(at, at += n)));
	};
	class AudioProcessingEvent extends Event {
		constructor(type, how) {
			super(type, how);
			hidden(this, A, how ?? {});
		}
		get playbackTime() { return this[A].playbackTime; }
		get inputBuffer() { return this[A].inputBuffer; }
		get outputBuffer() { return this[A].outputBuffer; }
	}
	class ScriptProcessorNode extends AudioNode {
		constructor(key, c, size = 0, ins = 2, outs = 2) {
			super(key);
			size = whole(size) || 2048;
			if (![256, 512, 1024, 2048, 4096, 8192, 16384].includes(
				size))
				fail('IndexSizeError', `buffer size (${size}) ` +
					'must be 0 or a power of two between 256 ' +
					'and 16384.');
			range(ins = whole(ins), 0, 32, 'IndexSizeError');
			range(outs = whole(outs), 0, 32, 'IndexSizeError');
			if (ins + outs === 0)
				fail('IndexSizeError', 'number of input channels ' +
					'and output channels cannot both be ' +
					'zero.');
			const n = begin(this, c, SCRIPT, null, { ins: 1, outs:
				1, count: ins || 1, mode: 'explicit', may:
				never });
			assign(n, { size, heard: ins, made: outs });
			say(this, SIZE, size);
			say(this, OUTPUTS, outs || 1);
			c[A].scripts.set(n.id, this);
		}
		get bufferSize() { return this[A].size; }
	}
	handlers(ScriptProcessorNode.prototype, ['audioprocess']);
	const scriptDo = (o, t) => {
		const n = o[A], [at, many, , outs, flat] = t, rate = n.context
			.sampleRate, out = new Float32Array(outs[0] * many);
		dispatch(o, new AudioProcessingEvent('audioprocess', {
			playbackTime: at + 2 * many / rate, inputBuffer: bufferOf(
			n.heard ? parts(flat, [n.heard], many)[0] : [new
			Float32Array(many)], rate), outputBuffer: bufferOf(parts(
			out, outs, many)[0], rate) }), true);
		return out;
	};

	class AudioParamMap {
		#all;
		constructor(key, all) {
			closed(key);
			this.#all = all;
		}
		get size() { return this.#all.size; }
		get(k) { return this.#all.get(text(k)); }
		has(k) { return this.#all.has(text(k)); }
		keys() { return this.#all.keys(); }
		values() { return this.#all.values(); }
		entries() { return this.#all.entries(); }
		forEach(f, self) {
			this.#all.forEach((v, k) => f.call(self, v, k, this));
		}
		[Symbol.iterator]() { return this.#all.entries(); }
	}
	// Their scripts run here, too, but see other things than the page's.
	let port2 = null;
	class AudioWorkletProcessor {
		#port;
		constructor() {
			if (!port2)
				throw new TypeError('Illegal constructor');
			this.#port = port2;
			port2 = null;
		}
		get port() { return this.#port; }
	}
	const scopeOf = x => x.scope ??= (() => {
		const s = Object.create(window), fixed = { AudioWorkletProcessor,
			sampleRate: x.rate, globalThis: s, self: undefined,
			window: undefined, document: undefined, registerProcessor:
			(name, c) => {
				name = text(name);
				if (!name || x.processors.has(name))
					fail('NotSupportedError', 'There is one ' +
						`with the name '${name}', or it ` +
						'is empty.');
				if (typeof c !== 'function' || typeof c.prototype
					?.process !== 'function' && !c.prototype)
					throw new TypeError('It is not a ' +
						'constructor.');
				x.processors.set(name, { c, params: [...c
					.parameterDescriptors ?? []].map(p => ({
					name: text(p.name), usual: +(p
					.defaultValue ?? 0), least: +(p.minValue
					?? -BIG), most: +(p.maxValue ?? BIG),
					each: p.automationRate === 'k-rate' }))
				});
			} };
		for (const k in fixed)
			defineProperty(s, k, { value: fixed[k], writable: true,
				configurable: true, enumerable: true });
		x.frame = 0;
		get(s, 'currentFrame', () => x.frame);
		get(s, 'currentTime', () => x.frame / x.rate);
		return s;
	})();
	class Worklet {
		constructor(key) { closed(key); }
		async addModule(url) {
			const u = $.join($.url(true), text(url)), x = this[A];
			if (u === null)
				fail('SyntaxError', `'${url}' is not a valid URL.`);
			if (x.modules.has(u))
				return x.modules.get(u);
			const done = (async () => {
				let t;
				try {
					const r = await fetch(u);
					if (!r.ok)
						throw 0;
					t = await r.text();
				} catch {
					fail('AbortError', "Unable to load a " +
						"worklet's module.");
				}
				moduleRun(x, t, u);
			})();
			x.modules.set(u, done);
			return done;
		}
	}
	const moduleRun = (x, t, u) => {
		let f;
		try {
			f = make('_scope_', `with(_scope_){(()=>{${t}\n})()}\n` +
				`//# sourceURL=${u}`);
		} catch (e) {
			// Only what has no use here is left out.
			const plain = t.replace(/^\s*export\s+default\s+/gm, '')
				.replace(/^\s*export\s*\{[^}]*\}\s*;?/gm, '')
				.replace(/^\s*export\s+(?=class|function|const|let)/gm,
				'');
			if (plain === t)
				throw e;
			f = make('_scope_', `with(_scope_){(()=>{${plain}\n})()}`);
		}
		f(scopeOf(x));
	};
	class AudioWorklet extends Worklet {}
	class AudioWorkletNode extends AudioNode {
		constructor(c, name, how = {}) {
			super(TRUSTED);
			const x = c[A], kind = x.processors.get(name = text(name));
			if (!kind)
				fail('InvalidStateError', 'AudioWorkletNode ' +
					'cannot be created: The node name ' +
					`'${name}' is not defined in ` +
					'AudioWorkletGlobalScope.');
			const ins = whole(how.numberOfInputs ?? 1), outs = whole(
				how.numberOfOutputs ?? 1), most = how
				.outputChannelCount && [...how
				.outputChannelCount].map(whole);
			if (ins === 0 && outs === 0)
				fail('NotSupportedError', 'number of inputs and ' +
					'number of outputs cannot both be zero.');
			range(ins, 0, 16);
			range(outs, 0, 16);
			if (most) {
				if (most.length !== outs)
					fail('IndexSizeError', 'The length of ' +
						'outputChannelCount must be that ' +
						'of the outputs.');
				most.forEach(k => range(k, 1, 32));
			}
			const params = {};
			for (const p of kind.params)
				params[' ' + p.name] = [p.usual, p.least, p.most,
					p.each, false];
			const n = begin(this, c, WORKLET, how, { ins, outs, extra:
				kind.params.length, params });
			for (const p of kind.params)
				if (how.parameterData?.[p.name] !== undefined)
					n[' ' + p.name].value = how.parameterData[
						p.name];
			n.parameters = new AudioParamMap(TRUSTED, new Map(kind
				.params.map(p => [p.name, n[' ' + p.name]])));
			n.names = kind.params.map(p => p.name);
			most?.forEach((k, i) => say(this, OUTPUTS, i * 256 + k));
			const both = new MessageChannel();
			n.port = both.port1;
			port2 = both.port2;
			x.scripts.set(n.id, this);
			// It's made later, like one somewhere else would be.
			const port = port2, its = structuredClone({ numberOfInputs:
				ins, numberOfOutputs: outs, outputChannelCount:
				most, parameterData: how.parameterData ?? {},
				processorOptions: how.processorOptions });
			port2 = null;
			n.make = () => {
				n.make = null;
				port2 = port;
				try {
					n.does = new kind.c(its);
				} catch (e) {
					broken(this, e);
				}
				port2 = null;
			};
			soon(() => n.make?.());
		}
		get parameters() { return this[A].parameters; }
		get port() { return this[A].port; }
	}
	handlers(AudioWorkletNode.prototype, ['processorerror']);
	const broken = (o, e) => {
		say(o, DONE, 1);
		o[A].context[A].scripts.delete(o[A].id);
		console.error(e);
		dispatch(o, new ErrorEvent('processorerror', { message: text(
			e?.message ?? e), error: e }), true);
	};
	const PART = 128;
	const workletDo = (o, t) => {
		const n = o[A], x = n.context[A], [at, many, ins, outs, flat,
			values] = t, out = new Float32Array(outs.reduce((a, b) =>
			a + b, 0) * many), from = parts(flat, ins, many), to =
			parts(out, outs, many);
		n.make?.();
		if (!n.does)
			return out;
		const first = Math.round(at * x.rate);
		for (let i = 0; i < many; i += PART) {
			const params = {}, cut = all => all.map(v => v.map(s =>
				s.subarray(i, i + PART)));
			n.names.forEach((k, p) => {
				const v = values.subarray(p * many + i, p * many +
					i + PART);
				let same = true;
				for (let j = 1; j < PART && same; j++)
					same = v[j] === v[0];
				params[k] = same ? v.subarray(0, 1) : v;
			});
			x.frame = first + i;
			scopeOf(x);
			let on;
			try {
				on = n.does.process(cut(from), cut(to), params);
			} catch (e) {
				broken(o, e);
				return out;
			}
			if (!on && ins.every(k => k === 0)) {
				n.last = true;
				break;
			}
		}
		return out;
	};

	// ---- Contexts ----

	class BaseAudioContext extends EventTarget {
		constructor(key) {
			closed(key);
			super();
		}
		get destination() { return this[A].destination; }
		get listener() {
			const x = this[A];
			if (!x.listener) {
				x.listener = new AudioListener(TRUSTED);
				hidden(x.listener, A, {});
				let at = 0;
				for (const k in earParams)
					x.listener[A][k] = param(this, x.c, 1,
						at++, [earParams[k]]);
			}
			return x.listener;
		}
		get sampleRate() { return this[A].rate; }
		get currentTime() {
			const x = this[A];
			return x.c.over ? x.ended : $.audioTime(x.c.id);
		}
		get state() { return this[A].state; }
		get audioWorklet() {
			const x = this[A];
			if (!x.worklet)
				hidden(x.worklet = new AudioWorklet(TRUSTED), A, x);
			return x.worklet;
		}
		createBuffer(numberOfChannels, length, sampleRate) {
			return new AudioBuffer({ numberOfChannels, length,
				sampleRate });
		}
		decodeAudioData(data, ok, bad) {
			const p = new Promise((done, no) => {
				if (!(data instanceof ArrayBuffer))
					throw new TypeError("parameter 1 is not " +
						"of type 'ArrayBuffer'.");
				if (data.detached)
					fail('DataCloneError', 'Cannot decode ' +
						'detached ArrayBuffer');
				const own = structuredClone(data, { transfer:
					[data] });
				const id = $.audioDecode(own, this[A].rate), rate =
					this[A].rate;
				const end = all => all ? done(bufferOf(all,
					rate)) : no(new DOMException('Unable to ' +
					'decode audio data', 'EncodingError'));
				if (id < 0)
					end(null);
				else
					jobs.set(id, end);
			});
			if (ok || bad)
				p.then(ok ?? nothing, bad ?? nothing);
			return p;
		}
		createGain() { return new GainNode(this); }
		createOscillator() { return new OscillatorNode(this); }
		createBufferSource() { return new AudioBufferSourceNode(this); }
		createConstantSource() { return new ConstantSourceNode(this); }
		createBiquadFilter() { return new BiquadFilterNode(this); }
		createIIRFilter(feedforward, feedback) {
			return new IIRFilterNode(this, { feedforward, feedback });
		}
		createDelay(maxDelayTime = 1) {
			return new DelayNode(this, { maxDelayTime });
		}
		createDynamicsCompressor() {
			return new DynamicsCompressorNode(this);
		}
		createWaveShaper() { return new WaveShaperNode(this); }
		createStereoPanner() { return new StereoPannerNode(this); }
		createPanner() { return new PannerNode(this); }
		createConvolver() { return new ConvolverNode(this); }
		createAnalyser() { return new AnalyserNode(this); }
		createChannelSplitter(numberOfOutputs = 6) {
			return new ChannelSplitterNode(this, { numberOfOutputs });
		}
		createChannelMerger(numberOfInputs = 6) {
			return new ChannelMergerNode(this, { numberOfInputs });
		}
		createScriptProcessor(size, ins, outs) {
			return new ScriptProcessorNode(TRUSTED, this, size, ins,
				outs);
		}
		createPeriodicWave(real, imag, how) {
			return new PeriodicWave(this, { real, imag,
				disableNormalization: how?.disableNormalization });
		}
	}
	handlers(BaseAudioContext.prototype, ['statechange']);
	const open = (o, id, rate, count, still) => {
		if (id < 0)
			fail('NotSupportedError', 'There are too many audio ' +
				'contexts, or this one is too large.');
		const c = { id, over: false }, destination =
			new AudioDestinationNode(TRUSTED);
		hidden(o, A, { c, rate, state: 'suspended', destination,
			playing: new Map(), scripts: new Map(), processors: new
			Map(), modules: new Map(), wanted: false, waits: [] });
		hidden(destination, A, { context: o, c, id: OUT, kind: OUT, ins:
			1, outs: 0, count, mode: 'explicit', means: 'speakers',
			may: still ? count2 => count2 !== count && never() :
			count2 => range(count2, 1, 2, 'IndexSizeError') });
		contextsGone.register(o, c);
		return o[A];
	};
	const state = (o, v) => {
		const x = o[A];
		if (x.state === v)
			return;
		x.state = v;
		dispatch(o, new Event('statechange'), true);
	};
	// It's only heard once the user has done something here.
	const wake = o => {
		const x = o[A];
		if (!(o instanceof AudioContext) || !x.wanted || x.runs ||
			x.c.over || x.held || lastDone <= 0)
			return;
		x.runs = true;
		live.set(x.c.id, o);
		$.audioRun(x.c.id, true);
		soon(() => {
			if (!x.runs)
				return;
			state(o, 'running');
			x.waits.splice(0).forEach(f => f());
		});
	};
	const sleepers = new Set();
	soundGesture = () => {
		for (const r of sleepers) {
			const o = r.deref();
			if (o && !o[A].c.over)
				wake(o);
			if (!o || o[A].c.over || o[A].runs)
				sleepers.delete(r);
		}
	};
	const shutNow = () => new DOMException('The AudioContext is closed.',
		'InvalidStateError');
	class AudioContext extends BaseAudioContext {
		constructor(how) {
			super(TRUSTED);
			const rate = how?.sampleRate === undefined ? 48000 :
				rateOf(how.sampleRate), hint = how?.latencyHint ??
				'interactive', late = typeof hint === 'number' ?
				hint : { playback: 0.12, balanced: 0.05 }[hint] ??
				0.03;
			const x = open(this, $.audioNew(rate, Math.round(
				Math.min(Math.max(late, 0.02), 0.16) * 48000)),
				rate, 2, false);
			x.late = PART / rate;
			if (lastDone > 0) {
				x.wanted = true;
				wake(this);
			} else
				sleepers.add(new WeakRef(this));
		}
		get baseLatency() { return this[A].late; }
		get outputLatency() {
			const x = this[A];
			return x.runs ? $.audioHeard(x.c.id)[1] : 0;
		}
		get sinkId() { return ''; }
		async setSinkId() {}
		getOutputTimestamp() {
			const x = this[A];
			return x.runs ? { contextTime: $.audioHeard(x.c.id)[0],
				performanceTime: performance.now() } : {
				contextTime: 0, performanceTime: 0 };
		}
		resume() {
			const x = this[A];
			if (x.c.over)
				return Promise.reject(shutNow());
			x.held = false;
			x.wanted = true;
			if (x.runs && x.state === 'running')
				return Promise.resolve();
			const p = new Promise(ok => x.waits.push(ok));
			wake(this);
			return p;
		}
		async suspend() {
			const x = this[A];
			if (x.c.over)
				throw shutNow();
			x.held = true;
			if (x.runs) {
				x.runs = false;
				$.audioRun(x.c.id, false);
			}
			await null;
			state(this, 'suspended');
		}
		async close() {
			const x = this[A];
			if (x.c.over)
				throw shutNow();
			x.ended = this.currentTime;
			x.runs = false;
			$.audioRun(x.c.id, false);
			x.c.over = true;
			$.audioEnd(x.c.id);
			live.delete(x.c.id);
			x.playing.clear();
			x.scripts.clear();
			await null;
			state(this, 'closed');
		}
		createMediaElementSource(mediaElement) {
			return new MediaElementAudioSourceNode(this, {
				mediaElement });
		}
	}
	class OfflineAudioCompletionEvent extends Event {
		constructor(type, how) {
			super(type, how);
			hidden(this, A, how?.renderedBuffer);
		}
		get renderedBuffer() { return this[A]; }
	}
	class OfflineAudioContext extends BaseAudioContext {
		constructor(how, length, rate) {
			super(TRUSTED);
			if (how === null || typeof how !== 'object')
				how = { numberOfChannels: how, length, sampleRate:
					rate };
			const many = range(whole(how.numberOfChannels ?? 1), 1,
				32), all = range(whole(how.length), 1, 1e9);
			assign(open(this, $.audioStill(rateOf(how.sampleRate),
				many, all), +how.sampleRate, many, true), {
				length: all, many, stops: new Map() });
		}
		get length() { return this[A].length; }
		startRendering() {
			const x = this[A];
			if (x.begun)
				return Promise.reject(new DOMException('cannot ' +
					'call startRendering more than once',
					'InvalidStateError'));
			x.begun = true;
			live.set(x.c.id, this);
			state(this, 'running');
			$.audioRun(x.c.id, true);
			return new Promise(ok => x.done = ok);
		}
		suspend(t) {
			const x = this[A], at = Math.ceil(time(t) * x.rate / PART);
			if (at * PART >= x.length || x.stops.has(at) || at * PART <
				this.currentTime * x.rate)
				return Promise.reject(new DOMException('cannot ' +
					`suspend at ${t} seconds.`,
					'InvalidStateError'));
			return new Promise(ok => {
				x.stops.set(at, ok);
				$.audioPause(x.c.id, at * PART / x.rate);
			});
		}
		async resume() {
			const x = this[A];
			if (!x.begun || x.state === 'closed')
				fail('InvalidStateError', 'cannot resume an ' +
					'offline context that has not started');
			state(this, 'running');
			$.audioRun(x.c.id, true);
		}
	}
	handlers(OfflineAudioContext.prototype, ['complete']);

	// What the graph says: of which context, what, and which node
	soundNews = (who, what, id, list) => {
		if (what === DECODED) {
			const end = jobs.get(id);
			jobs.delete(id);
			return end?.(list);
		}
		const o = live.get(who), x = o?.[A];
		if (!x)
			return;
		if (what === ENDED) {
			const n = x.playing.get(id);
			x.playing.delete(id);
			if (n)
				dispatch(n, new Event('ended'), true);
		} else if (what === WORK) {
			const n = x.scripts.get(id), t = $.audioTake(who, id);
			if (!t)
				return;
			const out = !n ? null : n instanceof
				ScriptProcessorNode ? scriptDo(n, t) :
				workletDo(n, t);
			if (x.c.over)
				return;
			$.audioGive(who, id, out);
			if (n?.[A].last) {
				say(n, DONE, 1);
				x.scripts.delete(id);
			}
		} else if (what === WAITS) {
			const at = Math.round(o.currentTime * x.rate / PART),
				ok = x.stops.get(at);
			x.stops.delete(at);
			x.state = 'suspended';
			ok?.();
			soon(() => dispatch(o, new Event('statechange'), true));
		} else if (what === RENDERED) {
			const b = bufferOf(Array.from({ length: x.many }, (_, k) =>
				$.audioResult(who, k)), x.rate);
			live.delete(who);
			x.state = 'closed';
			x.done(b);
			soon(() => dispatch(o, new Event('statechange'), true));
			dispatch(o, new OfflineAudioCompletionEvent('complete', {
				renderedBuffer: b }), true);
		}
	};
	const all = { AudioContext, OfflineAudioContext, BaseAudioContext,
		AudioNode, AudioParam, AudioParamMap, AudioBuffer, AudioListener,
		AudioDestinationNode, AudioScheduledSourceNode,
		AudioBufferSourceNode, OscillatorNode, ConstantSourceNode,
		GainNode, BiquadFilterNode, IIRFilterNode, DelayNode,
		DynamicsCompressorNode, WaveShaperNode, StereoPannerNode,
		PannerNode, ConvolverNode, AnalyserNode, ChannelSplitterNode,
		ChannelMergerNode, MediaElementAudioSourceNode,
		ScriptProcessorNode, AudioWorkletNode, AudioWorklet, Worklet,
		PeriodicWave, AudioProcessingEvent, OfflineAudioCompletionEvent };
	return all;
});
const soundGets = new Set();
if (!working)
	for (const k of soundNames) {
		// All of them, now that one's wanted; but not those that the
		// page has put there itself
		const first = () => {
			const all = sounds();
			for (const c of soundNames)
				if (soundGets.has(getOwnPropertyDescriptor(
					window, c)?.get))
					give(all[c]);
			return all[k];
		};
		soundGets.add(first);
		defineProperty(window, k, { configurable: true, get: first,
			set(v) { hidden(window, k, v); } });
	}

// ---- Workers ----

const workers = new Map();
class Worker extends EventTarget {
	#id;
	constructor(url, how) {
		super();
		const u = $.join($.url(true), text(url));
		if (u === null)
			fail('SyntaxError', `'${url}' is not a valid URL.`);
		if (!/^(blob|data):/.test(u) && split(u)?.origin !== origin)
			fail('SecurityError', `Script at '${u}' cannot be ` +
				`accessed from origin '${origin}'.`);
		this.#id = $.worker(u, how?.type === 'module', text(how?.name ??
			''));
		if (this.#id)
			workers.set(this.#id, this);
		else
			later(() => dispatch(this, new Event('error'), true));
	}
	postMessage(v, how) {
		const m = pack(v, how);
		if (workers.has(this.#id))
			send(m, (...a) => $.post(INNER, this.#id, '*', ...a));
	}
	terminate() {
		if (workers.delete(this.#id))
			$.drop(this.#id);
	}
}
handlers(Worker.prototype, ['message', 'messageerror', 'error']);

// ---- Connections that stay ----

const socks = new Map();
let lastSock = 0;
const token = /^[!#$%&'*+\-.^`|~\w]+$/;
class WebSocket extends EventTarget {
	#url; #state = 0; #id; #waits = 0; #kind = 'blob'; #protocol = '';
	constructor(url, kinds = []) {
		super();
		const u = URL.parse(url, $.url(true));
		if (u)
			u.protocol = u.protocol.replace('http', 'ws');
		if (!u || !/^wss?:$/.test(u.protocol))
			fail('SyntaxError', `The URL '${url}' is invalid.`);
		u.hash = '';
		if (u.protocol === 'ws:' && origin.startsWith('https:'))
			fail('SecurityError', 'An insecure WebSocket connection' +
				' may not be initiated from a page loaded over' +
				' HTTPS.');
		kinds = typeof kinds === 'string' ? [kinds] : list(kinds, text);
		if (!kinds.every(k => token.test(k)) || new Set(kinds).size !==
			kinds.length)
			fail('SyntaxError', 'The subprotocol is invalid.');
		this.#url = u.href;
		this.#id = ++lastSock;
		socks.set(this.#id, (...a) => this.#told(...a));
		if ($.mayAsk(this.#url))
			$.sock(this.#id, 0, this.#url, kinds.join(', '));
		else
			later(() => this.#told(4, '', 1006, false));
	}
	get url() { return this.#url; }
	get readyState() { return this.#state; }
	get bufferedAmount() { return this.#waits; }
	get extensions() { return ''; }
	get protocol() { return this.#protocol; }
	get binaryType() { return this.#kind; }
	set binaryType(v) {
		if (v === 'blob' || v === 'arraybuffer')
			this.#kind = v;
	}
	send(v) {
		if (!this.#state)
			fail('InvalidStateError', 'Still in CONNECTING state.');
		const b = v instanceof Blob ? bytesOf(v) : bytes(v);
		if (!b)
			v = text(v);
		this.#waits += b ? b.length : utf8(v).length;
		if (this.#state > 1)
			return;
		if (b)
			$.sock(this.#id, 2, b.buffer, b.byteOffset, b.length);
		else
			$.sock(this.#id, 1, v);
	}
	close(code, why = '') {
		if (code !== undefined && +code !== 1000 && !(code >= 3000 &&
			code < 5000))
			fail('InvalidAccessError', `The close code must be ` +
				`either 1000, or between 3000 and 4999. ${code
				} is neither.`);
		why = text(why);
		if (utf8(why).length > 123)
			fail('SyntaxError', 'The close reason must not be ' +
				'greater than 123 UTF-8 bytes.');
		if (this.#state > 1)
			return;
		if (this.#state)
			$.sock(this.#id, 3, code === undefined ? 0 : +code, why);
		else {
			$.sock(this.#id, 4);
			later(() => this.#told(4, '', 1006, false));
		}
		this.#state = 2;
	}
	#told(what, data, code, clean) {
		switch (what) {
		case 0:
			if (this.#state)
				break;
			this.#state = 1;
			this.#protocol = data;
			dispatch(this, new Event('open'), true);
			break;
		case 1: case 2:
			if (this.#state !== 1)
				break;
			if (what === 2 && this.#kind === 'blob')
				data = new Blob([data]);
			dispatch(this, new MessageEvent('message', { data,
				origin: split(this.#url).protocol + '//' + split(
				this.#url).host }), true);
			break;
		case 3:
			this.#waits = Math.max(0, this.#waits - code);
			break;
		case 4:
			if (this.#state === 3)
				break;
			this.#state = 3;
			socks.delete(this.#id);
			if (!clean)
				dispatch(this, new Event('error'), true);
			dispatch(this, new CloseEvent('close', { code, reason:
				data, wasClean: clean }), true);
		}
	}
}
handlers(WebSocket.prototype, ['open', 'message', 'error', 'close']);
numbers(WebSocket, { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 });

// ---- IndexedDB ----

// The browser keeps bytes in the order of their names, and gives out locks:
// see vault.h. Names are, with [] for a key as encode() makes it:
//   m [database]				what's in it, as JSON
//   d id store 0 [key]				a value
//   d id store index [its key] [the value's key]	where to find one
//   n id store					the next number for a key
const kept2 = new Map();		// who waits for which answer
let asks = 0;
const KEEP_LOCK = 0, KEEP_GET = 1, KEEP_FETCH = 2, KEEP_COUNT = 3, KEEP_PUT = 4,
	KEEP_CLEAR = 5, KEEP_END = 6;
const askVault = (what, lock, a, b, list2) => new Promise(ok => {
	kept2.set(++asks, ok);
	$.keep(what, asks, lock, a, b, list2);
});

// Keys as bytes that have the same order: a letter for the type, and then what
// is less comes first. 0 is only at the end of something.
const swap = new DataView(new ArrayBuffer(8));
function encode(v, out, inside = []) {
	const num = (type, n) => {
		swap.setFloat64(0, n === 0 ? 0 : n);
		const minus = swap.getUint8(0) & 128;
		out.push(type);
		for (let i = 0; i < 8; i++)
			out.push(minus ? 255 - swap.getUint8(i) : i ?
				swap.getUint8(i) : swap.getUint8(i) | 128);
	};
	const units = (type, n, at) => {
		out.push(type);
		for (let i = 0; i < n; i++) {
			const c = at(i) + 1;
			if (c < 0x80)
				out.push(c);
			else if (c < 0x4000)
				out.push(0x80 | c >> 8, c & 255);
			else
				out.push(0xc0 | c >> 16, c >> 8 & 255, c & 255);
		}
		out.push(0);
	};
	if (typeof v === 'number' && v === v)
		num(0x10, v);
	else if (v instanceof Date && !isNaN(v))
		num(0x20, +v);
	else if (typeof v === 'string')
		units(0x30, v.length, i => v.charCodeAt(i));
	else if (v instanceof ArrayBuffer || ArrayBuffer.isView(v)) {
		const b = bytes(v);
		units(0x40, b.length, i => b[i]);
	} else if (isArray(v) && !inside.includes(v)) {
		out.push(0x50);
		for (let i = 0; i < v.length; i++)
			if (!(i in v) || !encode(v[i], out, [...inside, v]))
				return false;
		out.push(0);
	} else
		return false;
	return true;
}
function keyBytes(v) {
	const out = [];
	return encode(v, out) ? Uint8Array.from(out) : null;
}
const goodKey = v => keyBytes(v) ?? fail('DataError',
	'The parameter is not a valid key.');
// From b, starting at at.i
function decode(b, at) {
	const type = b[at.i++];
	if (type < 0x30) {
		const minus = !(b[at.i] & 128);
		for (let i = 0; i < 8; i++) {
			const c = b[at.i++];
			swap.setUint8(i, minus ? 255 - c : i ? c : c & 127);
		}
		const n = swap.getFloat64(0);
		return type === 0x10 ? n : new Date(n);
	}
	const out = [];
	if (type === 0x50) {
		while (b[at.i])
			out.push(decode(b, at));
		at.i++;
		return out;
	}
	for (let c; c = b[at.i++];)
		out.push((c < 0x80 ? c : c < 0xc0 ? (c & 63) << 8 | b[at.i++] :
			(c & 63) << 16 | b[at.i++] << 8 | b[at.i++]) - 1);
	if (type === 0x40)
		return Uint8Array.from(out).buffer;
	let s = '';
	for (let i = 0; i < out.length; i += 1000)
		s += String.fromCharCode(...out.slice(i, i + 1000));
	return s;
}
const joined = (...all) => {
	const out = new Uint8Array(all.reduce((n, b) => n + b.length, 0));
	let at = 0;
	for (const b of all) {
		out.set(b, at);
		at += b.length;
	}
	return out;
};
const LAST = Uint8Array.of(255);
const four = n => [n >>> 24, n >> 16 & 255, n >> 8 & 255, n & 255];
const same2 = (a, b) => a.length === b.length && a.every((c, i) => c === b[i]);

// Values: how long the tree of pack() is, that, and each buffer
function valueBytes(v) {
	const m = pack(v), t = utf8(JSON.stringify([m.v])), all = [Uint8Array.from(
		four(t.length)), t];
	for (const b of m.bufs)
		all.push(Uint8Array.from(four(b.byteLength)), new Uint8Array(b));
	return joined(...all);
}
function valueOf2(b) {
	const n = at => (b[at] << 24 | b[at + 1] << 16 | b[at + 2] << 8 | b[at +
		3]) >>> 0;
	const end = 4 + n(0), bufs = [];
	for (let at = end; at < b.length; at += 4 + n(at))
		bufs.push(b.slice(at + 4, at + 4 + n(at)).buffer);
	return unpack({ v: JSON.parse(new TextDecoder().decode(b.subarray(4, end)))[0],
		bufs, ports: [] });
}

const goodPath = p => typeof p === 'string' && (p === '' || p.split('.')
	.every(s => /^[\p{L}\p{Nl}$_][\p{L}\p{Nl}\p{Mn}\p{Mc}\p{Nd}\p{Pc}$\u200c\u200d]*$/u
		.test(s)));
function pathOf(p) {
	if (p === null || p === undefined)
		return null;
	if (isArray(p)) {
		p = p.map(text);
		if (p.length && p.every(goodPath))
			return p;
	} else if (goodPath(p = text(p)))
		return p;
	fail('SyntaxError', 'The keyPath argument contains an invalid key path.');
}
// What's there in a value; undefined if there's nothing
function reach(v, path) {
	if (isArray(path)) {
		const all = path.map(p => reach(v, p));
		return all.includes(undefined) ? undefined : all;
	}
	if (path === '')
		return v;
	for (const k of path.split('.')) {
		if (typeof v === 'string' && k === 'length')
			v = v.length;
		else if (v instanceof Blob && ['size', 'type', 'name',
			'lastModified'].includes(k))
			v = v[k];
		else if (typeof v === 'object' && v !== null && own(v, k))
			v = v[k];
		else
			return undefined;
	}
	return v;
}
function putAt(v, path, key) {
	const all = path.split('.'), last = all.pop();
	for (const k of all) {
		if (!own(v, k))
			v[k] = {};
		v = v[k];
		if (typeof v !== 'object' || v === null)
			return false;
	}
	if (typeof v !== 'object' || v === null)
		return false;
	v[last] = key;
	return true;
}

class IDBKeyRange {
	constructor(key, lower, upper, lowerOpen, upperOpen) {
		closed(key);
		freeze(assign(this, { lower, upper, lowerOpen: !!lowerOpen,
			upperOpen: !!upperOpen }));
	}
	static only(v) {
		goodKey(v);
		return new IDBKeyRange(TRUSTED, v, v);
	}
	static lowerBound(v, open) {
		goodKey(v);
		return new IDBKeyRange(TRUSTED, v, undefined, open, true);
	}
	static upperBound(v, open) {
		goodKey(v);
		return new IDBKeyRange(TRUSTED, undefined, v, true, open);
	}
	static bound(a, b, openA, openB) {
		const c = $.order(goodKey(a), goodKey(b));
		if (c > 0 || !c && (openA || openB))
			fail('DataError', 'The lower key is greater than the ' +
				'upper key.');
		return new IDBKeyRange(TRUSTED, a, b, openA, openB);
	}
	includes(v) {
		const k = goodKey(v), a = this.lower === undefined ? 1 : $.order(k,
			goodKey(this.lower)), b = this.upper === undefined ? -1 :
			$.order(k, goodKey(this.upper));
		return (this.lowerOpen ? a > 0 : a >= 0) && (this.upperOpen ? b <
			0 : b <= 0);
	}
}
// The names from where to where: not that one any more
function span(before, q, must) {
	if (q === undefined || q === null) {
		if (must)
			goodKey(q);
		return [before, joined(before, LAST)];
	}
	if (!(q instanceof IDBKeyRange)) {
		const k = joined(before, goodKey(q));
		return [k, joined(k, LAST)];
	}
	const a = q.lower === undefined ? [] : goodKey(q.lower), b = q.upper ===
		undefined ? null : goodKey(q.upper);
	return [q.lowerOpen && a.length ? joined(before, a, LAST) : joined(before,
		a), !b ? joined(before, LAST) : q.upperOpen ? joined(before, b) :
		joined(before, b, LAST)];
}

class IDBRequest extends EventTarget {
	constructor(key, source, tx) {
		super();
		closed(key);
		hidden(this, DB, { source, tx, state: 'pending' });
	}
	#ready() {
		if (this[DB].state === 'pending')
			fail('InvalidStateError', 'The request has not finished.');
	}
	get source() { return this[DB].source ?? null; }
	get transaction() { return this[DB].tx ?? null; }
	get readyState() { return this[DB].state; }
	get result() {
		this.#ready();
		return this[DB].result;
	}
	get error() {
		this.#ready();
		return this[DB].error ?? null;
	}
}
handlers(IDBRequest.prototype, ['success', 'error']);
class IDBOpenDBRequest extends IDBRequest {}
handlers(IDBOpenDBRequest.prototype, ['blocked', 'upgradeneeded']);
const IDBVersionChangeEvent = kind('IDBVersionChangeEvent', Event, {
	oldVersion: 0, newVersion: null });
// An answer: scripts hear of it.
function answered(q, result, error) {
	const s = q[DB];
	s.state = 'done';
	s.result = result;
	s.error = error;
	if (!error)
		return dispatch(q, new Event('success'), true);
	return dispatch(q, new Event('error', { bubbles: true, cancelable: true }),
		true);
}

const names2 = all => {
	const v = all.sort((a, b) => a < b ? -1 : a > b ? 1 : 0);
	return new DOMStringList(TRUSTED, v);
};
class DOMStringList {
	constructor(key, all) {
		closed(key);
		hidden(this, KEEP, all);
		assign(this, all);
	}
	get length() { return this[KEEP].length; }
	item(i) { return this[KEEP][i] ?? null; }
	contains(s) { return this[KEEP].includes(text(s)); }
	[Symbol.iterator]() { return this[KEEP][Symbol.iterator](); }
}

// Its requests are done one after the other. When there's none any more, it's
// over, and all of it counts.
class IDBTransaction extends EventTarget {
	constructor(key, db, names, mode, durability, lock) {
		super();
		closed(key);
		const d = db[DB], t = { db, names, mode, durability, queue: [],
			state: 0, error: null, stores: new Map(), next: new Map(),
			turn: 0, runs: true };
		hidden(this, DB, t);
		d.open.add(this);
		if (lock)
			t.lock = lock;
		else {
			t.begun = askVault(KEEP_LOCK, 0, mode === 'readonly' ? 0 :
				1, 0, names.map(n => joined(utf8('s'), d.prefix,
				Uint8Array.from(four(d.meta.stores[n].id)))));
			t.lock = asks;
		}
		this.#run();
	}
	get db() { return this[DB].db; }
	get mode() { return this[DB].mode; }
	get durability() { return this[DB].durability; }
	get error() { return this[DB].error; }
	get objectStoreNames() {
		return names2(this[DB].mode === 'versionchange' ? Object.keys(
			this[DB].db[DB].meta.stores) : [...this[DB].names]);
	}
	objectStore(name) {
		const t = this[DB], d = t.db[DB];
		name = text(name);
		if (t.state)
			fail('InvalidStateError', 'The transaction has finished.');
		if (!own(d.meta.stores, name) || !(t.mode === 'versionchange' ||
			t.names.includes(name)))
			fail('NotFoundError', 'The specified object store was ' +
				'not found.');
		let s = t.stores.get(name);
		if (!s) {
			s = new IDBObjectStore(TRUSTED, this, name);
			t.stores.set(name, s);
		}
		return s;
	}
	async #run() {
		const t = this[DB];
		await t.begun;
		await null;
		while (t.queue.length) {
			const [q, work] = t.queue.shift();
			let v, e = null;
			if (t.state > 1)
				return;
			try {
				v = await work();
			} catch (x) {
				e = x;
			}
			if (t.state > 1)
				return;
			if (e && (q[DB].quiet || answered(q, undefined, e))) {
				this[STOP](e);
				return;
			}
			if (!e && !q[DB].quiet)
				answered(q, v);
			await null;
		}
		t.runs = false;
		if (t.state === 1)
			this.#end();
		else
			this[IDLE]();
	}
	// Nothing left to do? Once those who may still want something had time to
	// say so, it's over.
	[IDLE]() {
		const t = this[DB], turn = ++t.turn;
		later(() => {
			if (!t.runs && !t.state && turn === t.turn)
				this.#end();
		});
	}
	async #end() {
		const t = this[DB];
		t.state = 2;
		t.finish?.();
		const m = await askVault(KEEP_END, t.lock, 1, 0, []);
		if (m.code) {
			t.error = new DOMException('There is no more room.',
				'QuotaExceededError');
			this.#over('abort');
		} else
			this.#over('complete');
	}
	#over(type) {
		const t = this[DB], d = t.db[DB];
		t.state = 3;
		d.open.delete(this);
		if (type === 'abort' && t.before)
			d.meta = t.before;
		dispatch(this, new Event(type, { bubbles: type === 'abort' }),
			true);
		t.after?.(type === 'complete');
		quit(t.db);
	}
	[PLACE](source, work, q = new IDBRequest(TRUSTED, source, this)) {
		const t = this[DB];
		if (t.state)
			fail('TransactionInactiveError', 'The transaction has ' +
				'finished.');
		q[DB].state = 'pending';
		t.queue.push([q, work]);
		t.turn++;
		if (!t.runs) {
			t.runs = true;
			this.#run();
		}
		return q;
	}
	[STOP](e) {
		const t = this[DB], all = t.queue;
		t.state = 2;
		t.error = e;
		t.queue = [];
		askVault(KEEP_END, t.lock, 0, 0, []);
		later(() => {
			for (const [q] of all.filter(([q]) => !q[DB].quiet))
				answered(q, undefined, new DOMException(
					'The transaction was aborted.',
					'AbortError'));
			this.#over('abort');
		});
	}
	abort() {
		if (this[DB].state)
			fail('InvalidStateError', 'The transaction has finished.');
		this[STOP](null);
	}
	commit() {
		if (this[DB].state)
			fail('InvalidStateError', 'The transaction has finished.');
		this[DB].state = 1;
		if (!this[DB].runs)
			this.#end();
	}
}
handlers(IDBTransaction.prototype, ['abort', 'complete', 'error']);

// What a transaction asks for, one after the other
const peek = (t, from, to, how, most) => askVault(KEEP_GET, t.lock, how, most, [
	from, to]);
async function lookAll(t, from, to, names, most) {
	const out = [];
	for (;;) {
		const m = await peek(t, from, to, names ? 2 : 0, Math.min(most,
			1 << 20));
		for (const b of m.list)
			out.push(b);
		most -= names ? m.list.length : m.list.length / 2;
		if (!m.code || most <= 0)
			return out;
		from = joined(m.list.at(names ? -1 : -2), Uint8Array.of(0));
	}
}
const limit = n => {
	if (n === undefined)
		return Infinity;
	n = Number(n);
	if (!(n >= 0 && n <= 4294967295))
		throw new TypeError("Value is outside the 'unsigned long' value" +
			' range.');
	return Math.floor(n) || Infinity;
};
// getAll() has got an object with all of it, too.
const wish = (q, n) => q !== null && typeof q === 'object' && !(q instanceof
	IDBKeyRange) && !isArray(q) && !(q instanceof Date) && !(q instanceof
	ArrayBuffer) && !ArrayBuffer.isView(q) ? [q.query, q.count] : [q, n];

// What stores and indexes have in common: this[DB] has tx, meta, prefix (of
// their names) and gone.
class Shelf {
	#some(f) {
		const s = this[DB];
		if (s.gone)
			fail('InvalidStateError', 'It has been deleted.');
		return s.tx[PLACE](this, f);
	}
	#key(b) { return decode(b, { i: this[DB].prefix.length }); }
	// The names of values, from those of what's here
	#owners(all) {
		const s = this[DB];
		if (!s.store)
			return all;
		return all.map(b => {
			const at = { i: s.prefix.length };
			decode(b, at);
			return joined(s.store[DB].prefix, b.subarray(at.i));
		});
	}
	#primary(b) {
		const s = this[DB], at = { i: s.prefix.length }, k = decode(b, at);
		return s.store ? decode(b, at) : k;
	}
	#get(q, f, how) {
		const s = this[DB], [from, to] = span(s.prefix, q, true);
		return this.#some(async () => {
			const m = await peek(s.tx[DB], from, to, how, 1);
			return m.list.length ? f(m.list) : undefined;
		});
	}
	get(q) {
		const s = this[DB];
		return this.#get(q, async ([b, v]) => {
			if (s.store)
				[v] = (await askVault(KEEP_FETCH, s.tx[DB].lock, 0,
					0, this.#owners([b]))).list;
			return v ? valueOf2(v) : undefined;
		}, 0);
	}
	getKey(q) { return this.#get(q, ([b]) => this.#primary(b), 2); }
	getAll(q, n) {
		[q, n] = wish(q, n);
		const s = this[DB], [from, to] = span(s.prefix, q), most = limit(n);
		return this.#some(async () => {
			if (!s.store)
				return (await lookAll(s.tx[DB], from, to, false,
					most)).filter((b, i) => i % 2).map(
					valueOf2);
			const all = this.#owners(await lookAll(s.tx[DB], from, to,
				true, most)), out = [];
			for (let i = 0; i < all.length; i += 1000)
				for (const v of (await askVault(KEEP_FETCH, s.tx[DB]
					.lock, 0, 0, all.slice(i, i + 1000))).list)
					v && out.push(valueOf2(v));
			return out;
		});
	}
	getAllKeys(q, n) {
		[q, n] = wish(q, n);
		const s = this[DB], [from, to] = span(s.prefix, q), most = limit(n);
		return this.#some(async () => (await lookAll(s.tx[DB], from, to,
			true, most)).map(b => this.#primary(b)));
	}
	count(q) {
		const s = this[DB], [from, to] = span(s.prefix, q);
		return this.#some(async () => (await askVault(KEEP_COUNT, s.tx[DB]
			.lock, 0, 0, [from, to])).code);
	}
	#cursor(q, way = 'next', names) {
		const s = this[DB], [from, to] = span(s.prefix, q);
		if (!['next', 'nextunique', 'prev', 'prevunique'].includes(way))
			throw new TypeError(`The provided value '${way}' is not ` +
				'a valid enum value of type IDBCursorDirection.');
		const c = new (names ? IDBCursor : IDBCursorWithValue)(TRUSTED, {
			source: this, way, names, from, to });
		return c[DB].request = this.#some(() => this[STEP](c, 1));
	}
	openCursor(q, way) { return this.#cursor(q, way, false); }
	openKeyCursor(q, way) { return this.#cursor(q, way, true); }
	// To the next one, or that many further; at least to this key.
	async [STEP](c, by, key, primary) {
		const s = this[DB], t = s.tx[DB], o = c[DB], back2 = o.way
			.startsWith('prev'), once = o.way.endsWith('unique');
		if (key) {
			const to = joined(s.prefix, key, primary ?? []);
			if (back2)
				o.to = joined(to, LAST);
			else
				o.from = to;
			o.ahead = null;
		}
		// Those that come next are fetched together, as long as nothing is
		// changed meanwhile.
		if (o.changes !== s.owner.changes || once)
			o.ahead = null;
		while (by > 0) {
			if (!o.ahead?.length) {
				const bare = o.names || s.store, m = await peek(t, o
					.from, o.to, (back2 ? 1 : 0) | (bare ? 2 :
					0), once ? 1 : o.many = Math.max(by,
					Math.min(100, (o.many ?? 0.5) * 2)));
				o.ahead = [];
				for (let i = 0; i < m.list.length; i += bare ? 1 :
					2)
					o.ahead.push([m.list[i], bare ? null :
						m.list[i + 1]]);
				o.changes = s.owner.changes;
				if (s.store && !o.names && m.list.length)
					(await askVault(KEEP_FETCH, t.lock, 0, 0,
						this.#owners(m.list))).list
						.forEach((v, i) => o.ahead[i][1] =
						v);
				if (!m.list.length) {
					o.at = null;
					o.key = o.primary = o.value = undefined;
					return null;
				}
			}
			o.at = o.ahead.shift();
			by--;
			const at = { i: s.prefix.length };
			decode(o.at[0], at);
			const only = o.at[0].subarray(0, at.i);
			if (back2)
				o.to = once ? only : o.at[0];
			else
				o.from = once ? joined(only, LAST) : joined(o.at[0],
					Uint8Array.of(0));
			if (once)
				o.ahead = null;
			// Of those with the same key, it's always the first one.
			if (o.way === 'prevunique' && s.store && !by) {
				const m = await peek(t, only, joined(only, LAST), 2,
					1);
				o.at = [m.list[0], o.names ? null : (await askVault(
					KEEP_FETCH, t.lock, 0, 0, this.#owners(
					m.list))).list[0]];
			}
		}
		o.key = this.#key(o.at[0]);
		o.primary = s.store ? this.#primary(o.at[0]) : o.key;
		if (!o.names)
			o.value = o.at[1] ? valueOf2(o.at[1]) : undefined;
		o.waits = false;
		return c;
	}
}
const goodName = (all, name, was) => {
	name = text(name);
	if (own(all, name) && name !== was)
		fail('ConstraintError', `'${name}' already exists.`);
	return name;
};
const upgrading = tx => {
	if (tx?.[DB].mode !== 'versionchange')
		fail('InvalidStateError', 'The database is not running a version' +
			' change transaction.');
	if (tx[DB].state)
		fail('TransactionInactiveError', 'The transaction has finished.');
	return tx[DB].db[DB].meta;
};
class IDBObjectStore extends Shelf {
	constructor(key, tx, name) {
		super();
		closed(key);
		const d = tx[DB].db[DB], meta = d.meta.stores[name];
		const o = { tx, name, meta, gone: false, changes: 0, indexes:
			new Map(), prefix: joined(d.prefix, Uint8Array.from([
			...four(meta.id), 0, 0, 0, 0])), base: joined(d.prefix,
			Uint8Array.from(four(meta.id))) };
		o.owner = o;
		hidden(this, DB, o);
	}
	get name() { return this[DB].name; }
	set name(v) {
		const s = this[DB], all = upgrading(s.tx).stores;
		v = goodName(all, v, s.name);
		delete all[s.name];
		all[v] = s.meta;
		s.tx[DB].stores.delete(s.name);
		s.tx[DB].stores.set(v, this);
		s.name = v;
	}
	get keyPath() { return this[DB].meta.path; }
	get autoIncrement() { return this[DB].meta.auto; }
	get transaction() { return this[DB].tx; }
	get indexNames() { return names2(Object.keys(this[DB].meta.indexes)); }
	index(name) {
		const s = this[DB];
		name = text(name);
		if (s.gone || s.tx[DB].state)
			fail('InvalidStateError', 'The transaction has finished.');
		if (!own(s.meta.indexes, name))
			fail('NotFoundError', 'The specified index was not found.');
		let x = s.indexes.get(name);
		if (!x)
			s.indexes.set(name, x = new IDBIndex(TRUSTED, this, name));
		return x;
	}
	#write() {
		const s = this[DB];
		if (s.gone)
			fail('InvalidStateError', 'The object store has been ' +
				'deleted.');
		if (s.tx[DB].state)
			fail('TransactionInactiveError', 'The transaction has ' +
				'finished.');
		if (s.tx[DB].mode === 'readonly')
			fail('ReadOnlyError', 'The transaction is read-only.');
		return s;
	}
	// The names that a value has in the indexes: [name, index]
	#places(v, primary) {
		const s = this[DB], out = [];
		for (const x of Object.values(s.meta.indexes)) {
			const k = reach(v, x.path), all = x.multi && isArray(k) ?
				k.map(keyBytes).filter((b, i, l) => b && l
				.findIndex(c => c && same2(b, c)) === i) : [k ===
				undefined ? null : keyBytes(k)];
			for (const b of all)
				if (b)
					out.push([joined(s.base, Uint8Array.from(
						four(x.id)), b, primary), x, b]);
		}
		return out;
	}
	async #next(least) {
		const s = this[DB], t = s.tx[DB], id = s.meta.id, name = joined(
			utf8('n'), s.base.subarray(1));
		if (!t.next.has(id)) {
			const [b] = (await askVault(KEEP_FETCH, t.lock, 0, 0, [name]))
				.list;
			t.next.set(id, b ? decode(b, { i: 0 }) : 1);
		}
		let n = t.next.get(id);
		if (least === undefined) {
			if (n > 2 ** 53)
				fail('ConstraintError', 'There are no more keys.');
			least = n;
		}
		if (least >= n) {
			t.next.set(id, n = Math.min(Math.floor(least) + 1, 2 ** 53 +
				2));
			$.keep(KEEP_PUT, 0, t.lock, 0, 0, [name, keyBytes(n)]);
		}
		return least;
	}
	#put(v, key, over) {
		const s = this.#write(), t = s.tx[DB], { path, auto } = s.meta;
		let b = null;
		if (path !== null && key !== undefined)
			fail('DataError', 'The object store uses in-line keys and ' +
				'the key parameter was provided.');
		if (key !== undefined)
			b = goodKey(key);
		else if (path === null && !auto)
			fail('DataError', 'The object store uses out-of-line keys ' +
				'and has no key generator and the key parameter ' +
				'was not provided.');
		const m = valueBytes(v), some = Object.keys(s.meta.indexes).length;
		if (path !== null || some)
			v = valueOf2(m);
		if (path !== null) {
			key = reach(v, path);
			if (key !== undefined)
				b = goodKey(key);
			else if (!auto || !putAt(v, path, 1))
				fail('DataError', 'Evaluating the object store\'s ' +
					'key path did not yield a value.');
		}
		return s.tx[PLACE](this, async () => {
			let value = m;
			if (!b) {
				b = keyBytes(key = await this.#next());
				if (path !== null) {
					putAt(v, path, key);
					value = valueBytes(v);
				}
			} else if (auto && typeof key === 'number')
				await this.#next(key);
			const name = joined(s.prefix, b), puts = [];
			if (!over || some) {
				const [was] = (await askVault(KEEP_FETCH, t.lock, 0, 0,
					[name])).list;
				if (was && !over)
					fail('ConstraintError', 'Key already exists ' +
						'in the object store.');
				if (was)
					for (const [p] of this.#places(valueOf2(was),
						b))
						puts.push(p, null);
			}
			for (const [p, x, k] of some ? this.#places(v, b) : []) {
				if (x.unique)
					await this[ALONE](x, k, b);
				puts.push(p, utf8(''));
			}
			s.changes++;
			$.keep(KEEP_PUT, 0, t.lock, 0, 0, [...puts, name, value]);
			return key;
		});
	}
	// Only one may have this key in a unique index.
	async [ALONE](x, k, primary) {
		const s = this[DB], from = joined(s.base, Uint8Array.from(four(x.id)),
			k), all = (await peek(s.tx[DB], from, joined(from, LAST), 2,
			2)).list;
		if (all.some(b => !same2(b.subarray(from.length), primary)))
			fail('ConstraintError', 'Unable to add key to index: at ' +
				'least one key does not satisfy the uniqueness ' +
				'requirements.');
	}
	put(v, key) { return this.#put(v, key, true); }
	add(v, key) { return this.#put(v, key, false); }
	delete(q) {
		const s = this.#write(), t = s.tx[DB], [from, to] = span(s.prefix, q,
			true);
		return t && s.tx[PLACE](this, async () => {
			s.changes++;
			if (Object.keys(s.meta.indexes).length) {
				const all = await lookAll(t, from, to, false,
					Infinity), puts = [];
				for (let i = 0; i < all.length; i += 2)
					for (const [p] of this.#places(valueOf2(all[i +
						1]), all[i].subarray(s.prefix.length)))
						puts.push(p, null);
				if (puts.length)
					$.keep(KEEP_PUT, 0, t.lock, 0, 0, puts);
			}
			$.keep(KEEP_CLEAR, 0, t.lock, 0, 0, [from, to]);
		});
	}
	clear() {
		const s = this.#write();
		return s.tx[PLACE](this, async () => {
			s.changes++;
			$.keep(KEEP_CLEAR, 0, s.tx[DB].lock, 0, 0, [s.base, joined(
				s.base, LAST)]);
		});
	}
	createIndex(name, path, how) {
		const s = this[DB], d = upgrading(s.tx);
		if (s.gone)
			fail('InvalidStateError', 'The object store has been ' +
				'deleted.');
		name = goodName(s.meta.indexes, name);
		path = pathOf(path ?? 'undefined');
		if (isArray(path) && how?.multiEntry)
			fail('InvalidAccessError', 'The keyPath argument was an ' +
				'array and the multiEntry option is true.');
		const x = s.meta.indexes[name] = { id: d.next++, path, unique:
			!!how?.unique, multi: !!how?.multiEntry };
		const q = s.tx[PLACE](this, async () => {
			const all = await lookAll(s.tx[DB], s.prefix, joined(s.prefix,
				LAST), false, Infinity);
			for (let i = 0; i < all.length; i += 2) {
				const b = all[i].subarray(s.prefix.length);
				for (const [p, y, k] of this.#places(valueOf2(all[i +
					1]), b)) {
					if (y !== x)
						continue;
					if (x.unique)
						await this[ALONE](x, k, b);
					$.keep(KEEP_PUT, 0, s.tx[DB].lock, 0, 0, [p,
						utf8('')]);
				}
			}
		});
		q[DB].quiet = true;
		return this.index(name);
	}
	deleteIndex(name) {
		const s = this[DB];
		upgrading(s.tx);
		name = text(name);
		if (!own(s.meta.indexes, name))
			fail('NotFoundError', 'The specified index was not found.');
		const from = joined(s.base, Uint8Array.from(four(s.meta.indexes[name]
			.id)));
		delete s.meta.indexes[name];
		if (s.indexes.has(name))
			s.indexes.get(name)[DB].gone = true;
		s.indexes.delete(name);
		s.tx[PLACE](this, async () => $.keep(KEEP_CLEAR, 0, s.tx[DB].lock, 0,
			0, [from, joined(from, LAST)]))[DB].quiet = true;
	}
}
class IDBIndex extends Shelf {
	constructor(key, store, name) {
		super();
		closed(key);
		const s = store[DB], meta = s.meta.indexes[name];
		hidden(this, DB, { tx: s.tx, store, name, meta, gone: false, owner:
			s, prefix: joined(s.base, Uint8Array.from(four(meta.id)))
			});
	}
	get name() { return this[DB].name; }
	set name(v) {
		const x = this[DB], s = x.store[DB], all = s.meta.indexes;
		upgrading(x.tx);
		v = goodName(all, v, x.name);
		delete all[x.name];
		all[v] = x.meta;
		s.indexes.delete(x.name);
		s.indexes.set(v, this);
		x.name = v;
	}
	get objectStore() { return this[DB].store; }
	get keyPath() { return this[DB].meta.path; }
	get multiEntry() { return this[DB].meta.multi; }
	get unique() { return this[DB].meta.unique; }
}
class IDBCursor {
	constructor(key, o) {
		closed(key);
		hidden(this, DB, o);
		o.waits = true;
	}
	get source() { return this[DB].source; }
	get direction() { return this[DB].way; }
	get key() { return this[DB].key; }
	get primaryKey() { return this[DB].primary; }
	get request() { return this[DB].request; }
	#go(...a) {
		const o = this[DB], tx = o.source[DB].tx;
		if (tx[DB].state)
			fail('TransactionInactiveError', 'The transaction has ' +
				'finished.');
		if (o.waits || !o.at)
			fail('InvalidStateError', 'The cursor is being iterated ' +
				'or has iterated past its end.');
		tx[PLACE](o.source, () => o.source[STEP](this, ...a), o.request);
		o.waits = true;
	}
	#after(b, at) {
		const c = $.order(b, at);
		if (this[DB].way.startsWith('prev') ? c >= 0 : c <= 0)
			fail('DataError', 'The parameter is less than or equal to ' +
				'this cursor\'s position.');
		return b;
	}
	advance(n) {
		n = Math.floor(Number(n));
		if (!(n > 0 && n <= 4294967295))
			throw new TypeError('A count argument with value 0 (zero) ' +
				'was supplied, must be greater than 0.');
		this.#go(n);
	}
	continue(key) {
		this.#go(1, key === undefined ? null : this.#after(goodKey(key),
			this[DB].at ? goodKey(this[DB].key) : []));
	}
	continuePrimaryKey(key, primary) {
		if (!this[DB].source[DB].store || this[DB].way.endsWith('unique'))
			fail('InvalidAccessError', 'The cursor\'s source is not ' +
				'an index.');
		const a = goodKey(key), b = goodKey(primary);
		this.#after(joined(a, b), joined(goodKey(this[DB].key), goodKey(
			this[DB].primary)));
		this.#go(1, a, b);
	}
	#store() {
		const o = this[DB], s = o.source[DB].store ?? o.source;
		if (o.waits || !o.at || o.names)
			fail('InvalidStateError', 'The cursor has no value.');
		return s;
	}
	update(v) {
		const s = this.#store(), path = s.keyPath, key = this[DB].primary;
		if (path === null)
			return s.put(v, key);
		const k = keyBytes(reach(v, path));
		if (!k || !same2(k, keyBytes(key)))
			fail('DataError', 'The effective object store of this ' +
				'cursor uses in-line keys and evaluating the key ' +
				'path results in a different value.');
		return s.put(v);
	}
	delete() { return this.#store().delete(this[DB].primary); }
}
class IDBCursorWithValue extends IDBCursor {
	get value() { return this[DB].value; }
}

const holders = new Map();		// by their locks: databases that are open
class IDBDatabase extends EventTarget {
	constructor(key, d) {
		super();
		closed(key);
		hidden(this, DB, d);
	}
	get name() { return this[DB].name; }
	get version() { return this[DB].meta.version; }
	get objectStoreNames() { return names2(Object.keys(this[DB].meta.stores)); }
	transaction(names, mode = 'readonly', how) {
		const d = this[DB];
		names = [...new Set(typeof names === 'string' || !names?.[
			Symbol.iterator] ? [text(names)] : [...names].map(text))];
		if (d.closing || d.upgrade)
			fail('InvalidStateError', d.closing ? 'The database ' +
				'connection is closing.' : 'A version change ' +
				'transaction is running.');
		if (names.some(n => !own(d.meta.stores, n)))
			fail('NotFoundError', 'One of the specified object stores ' +
				'was not found.');
		if (!names.length)
			fail('InvalidAccessError', 'The storeNames parameter was ' +
				'empty.');
		if (mode !== 'readonly' && mode !== 'readwrite')
			throw new TypeError(`The provided value '${text(mode)
				}' is not a valid enum value of type ` +
				'IDBTransactionMode.');
		return new IDBTransaction(TRUSTED, this, names, mode, how
			?.durability ?? 'default');
	}
	createObjectStore(name, how) {
		const d = this[DB], all = upgrading(d.upgrade), path = pathOf(how
			?.keyPath), auto = !!how?.autoIncrement;
		name = goodName(all.stores, name);
		if (auto && (path === '' || isArray(path)))
			fail('InvalidAccessError', 'The autoIncrement option was ' +
				'set but the keyPath option was empty or an array.');
		all.stores[name] = { id: all.next++, path, auto, indexes: {} };
		return d.upgrade.objectStore(name);
	}
	deleteObjectStore(name) {
		const d = this[DB], all = upgrading(d.upgrade).stores;
		name = text(name);
		if (!own(all, name))
			fail('NotFoundError', 'The specified object store was not ' +
				'found.');
		const s = d.upgrade.objectStore(name), b = s[DB].base, n = joined(
			utf8('n'), b.subarray(1));
		delete all[name];
		s[DB].gone = true;
		d.upgrade[DB].stores.delete(name);
		d.upgrade[PLACE](s, async () => {
			const { lock } = d.upgrade[DB];
			$.keep(KEEP_CLEAR, 0, lock, 0, 0, [b, joined(b, LAST)]);
			$.keep(KEEP_PUT, 0, lock, 0, 0, [n, null]);
		})[DB].quiet = true;
	}
	close() {
		this[DB].closing = true;
		quit(this);
	}
}
handlers(IDBDatabase.prototype, ['abort', 'close', 'error', 'versionchange']);
// It's closed for good once the last of its transactions is over.
function quit(db) {
	const d = db[DB];
	if (!d.closing || d.open.size || !d.lock)
		return;
	askVault(KEEP_END, d.lock, 1, 0, []);
	holders.delete(d.lock);
	d.lock = 0;
}

const lockUp = async (what, name, write, note = 0) => {
	const got = askVault(KEEP_LOCK, 0, write ? 1 : 0, note, [joined(utf8(
		what), keyBytes(name))]), lock = asks;
	if ((await got).code)
		fail('SecurityError', 'This page may not keep anything.');
	return lock;
};
// To be alone with a database: others are asked to leave.
async function alone(name, q, from, to) {
	let there = false;
	const got = lockUp('c', name, true, to ?? 0);
	const t = window.setTimeout(() => {
		if (!there)
			dispatch(q, new IDBVersionChangeEvent('blocked', {
				oldVersion: from, newVersion: to }), true);
	}, 200);
	const lock = await got;
	there = true;
	window.clearTimeout(t);
	return lock;
}
const metaName = name => joined(utf8('m'), keyBytes(name));
const mayKeep = () => {
	if (kin.origin === 'null' && !/^(file|blob):/.test($.url(false)))
		fail('SecurityError', 'This page may not keep anything.');
};
async function openIt(q, name, version) {
	const s = q[DB], door = await lockUp('o', name, true);
	const end = () => askVault(KEEP_END, door, 1, 0, []);
	const [b] = (await askVault(KEEP_FETCH, door, 0, 0, [metaName(name)])).list;
	const meta = b ? JSON.parse(new TextDecoder().decode(b)) : { version: 0, id: [
		...new Uint8Array($.random(8))], next: 1, stores: {} };
	const d = { name, meta, open: new Set(), closing: false, lock: 0, upgrade:
		null, prefix: Uint8Array.of(100, ...meta.id) };
	const db = new IDBDatabase(TRUSTED, d), was = meta.version;
	version ??= was || 1;
	if (version < was) {
		end();
		return answered(q, undefined, new DOMException('The requested ' +
			`version (${version}) is less than the existing version (${
			was}).`, 'VersionError'));
	}
	if (version > was) {
		const lock = await alone(name, q, was, version);
		const before = JSON.parse(JSON.stringify(meta));
		meta.version = version;
		const tx = d.upgrade = new IDBTransaction(TRUSTED, db, [],
			'versionchange', 'default', lock), t = tx[DB];
		// What's in it is written down after all that it does.
		t.before = before;
		assign(s, { state: 'done', result: db, tx, error: null });
		const over = new Promise(ok => { t.after = ok; });
		t.finish = () => $.keep(KEEP_PUT, 0, lock, 0, 0, [metaName(name),
			utf8(JSON.stringify(d.meta))]);
		dispatch(q, new IDBVersionChangeEvent('upgradeneeded', { oldVersion:
			was, newVersion: version }), true);
		const fine = await over;
		d.upgrade = null;
		s.tx = null;
		if (!fine || d.closing) {
			d.closing = true;
			end();
			return answered(q, undefined, new DOMException('The ' +
				'connection was closed, or the version change ' +
				'transaction was aborted.', 'AbortError'));
		}
	}
	d.lock = await lockUp('c', name, false);
	holders.set(d.lock, db);
	end();
	answered(q, db);
}
class IDBFactory {
	constructor(key) { closed(key); }
	open(name, version) {
		if (version !== undefined) {
			version = Math.floor(Number(version));
			if (!(version >= 1 && version <= 2 ** 53))
				throw new TypeError('The version provided must not' +
					' be 0.');
		}
		mayKeep();
		const q = new IDBOpenDBRequest(TRUSTED, null, null);
		openIt(q, text(name), version).catch(e => answered(q, undefined,
			e));
		return q;
	}
	deleteDatabase(name) {
		mayKeep();
		const q = new IDBOpenDBRequest(TRUSTED, null, null);
		name = text(name);
		(async () => {
			const door = await lockUp('o', name, true);
			const [b] = (await askVault(KEEP_FETCH, door, 0, 0, [metaName(
				name)])).list;
			const meta = b ? JSON.parse(new TextDecoder().decode(b)) : null;
			const was = meta?.version ?? 0;
			if (meta) {
				const lock = await alone(name, q, was, null);
				for (const c of [100, 110]) {
					const p = Uint8Array.of(c, ...meta.id);
					$.keep(KEEP_CLEAR, 0, lock, 0, 0, [p, joined(p,
						LAST)]);
				}
				$.keep(KEEP_PUT, 0, lock, 0, 0, [metaName(name), null]);
				await askVault(KEEP_END, lock, 1, 0, []);
			}
			askVault(KEEP_END, door, 1, 0, []);
			assign(q[DB], { state: 'done', result: undefined });
			dispatch(q, new IDBVersionChangeEvent('success', { oldVersion:
				was, newVersion: null }), true);
		})().catch(e => answered(q, undefined, e));
		return q;
	}
	async databases() {
		mayKeep();
		const lock = await lockUp('l', '', false), out = [];
		const all = await lookAll({ lock }, utf8('m'), utf8('n'), false,
			Infinity);
		askVault(KEEP_END, lock, 1, 0, []);
		for (let i = 0; i < all.length; i += 2)
			out.push({ name: decode(all[i], { i: 1 }), version: JSON.parse(
				new TextDecoder().decode(all[i + 1])).version });
		return out;
	}
	cmp(a, b) { return $.order(goodKey(a), goodKey(b)); }
}
function vaultSays(what, id, code, all) {
	if (what) {
		// Somebody wants to be alone with it.
		const db = holders.get(id);
		if (db && !db[DB].closing)
			dispatch(db, new IDBVersionChangeEvent('versionchange', {
				oldVersion: db.version, newVersion: code || null }),
				true);
		return;
	}
	const f = kept2.get(id);
	kept2.delete(id);
	f?.({ code, list: all });
}

// Locks for scripts: the same ones, with other names. Each one is open as long as
// what was asked for takes.
class Lock {
	constructor(key, name, mode) {
		closed(key);
		hidden(this, KEEP, { name, mode });
	}
	get name() { return this[KEEP].name; }
	get mode() { return this[KEEP].mode; }
}
const locksHeld = new Set(), locksWanted = new Set();
class LockManager {
	constructor(key) { closed(key); }
	async request(name, how, f) {
		if (f === undefined)
			[how, f] = [{}, how];
		name = text(name);
		if (typeof f !== 'function')
			throw new TypeError('The callback is not a function.');
		const mode = how?.mode ?? 'exclusive', signal = how?.signal;
		if (mode !== 'exclusive' && mode !== 'shared')
			throw new TypeError(`'${mode}' is not a valid LockMode.`);
		if (name[0] === '-' || how?.steal)
			fail('NotSupportedError', 'Such locks are not supported.');
		signal?.throwIfAborted();
		mayKeep();
		const got = askVault(KEEP_LOCK, 0, (mode === 'shared' ? 0 : 1) | (
			how?.ifAvailable ? 2 : 0), 0, [joined(utf8('L'), keyBytes(
			name))]), lock = asks;
		const free = () => { askVault(KEEP_END, lock, 1, 0, []); };
		const me = new Lock(TRUSTED, name, mode);
		locksWanted.add(me);
		try {
			const { code } = await (signal ? Promise.race([got, new
				Promise((ok, no) => signal.addEventListener(
				'abort', () => no(signal.reason), { once: true }))
				]) : got);
			if (code === 1)
				fail('SecurityError', 'This page may not have ' +
					'locks.');
			if (code)
				return await f(null);
		} catch (e) {
			free();
			throw e;
		} finally {
			locksWanted.delete(me);
		}
		locksHeld.add(me);
		try {
			return await f(me);
		} finally {
			locksHeld.delete(me);
			free();
		}
	}
	async query() {
		const all = s => [...s].map(({ name, mode }) => ({ name, mode,
			clientId: '' }));
		return { held: all(locksHeld), pending: all(locksWanted) };
	}
}
class StorageManager {
	constructor(key) { closed(key); }
	estimate() { return Promise.resolve({ quota: 80 * 2 ** 20, usage: 0 }); }
	persist() { return Promise.resolve(false); }
	persisted() { return Promise.resolve(false); }
}

// What the window says of all these
function told(what, who, id, name2, a, b, c) {
	switch (what) {
	case 'kept':
		vaultSays(who, id, b, a);
		break;
	case 'sock':
		socks.get(id)?.(who, a, b, c);
		break;
	case 'failed': {
		const w = workers.get(id);
		if (w && dispatch(w, new ErrorEvent('error', { message: name2,
			cancelable: true }), true))
			$.log(2, name2);
		break;
	}
	case 'gone':
		shut.add(`${who} ${id}`);
		break;
	case 'port': {
		const s = here.get(name2);
		if (s)
			takePort(s, receive(a, b, c));
		else if (away.has(name2))
			$.port(name2, a, b, c);
		break;
	}
	case 'cast':
		for (const x of channels)
			if (x.name === name2)
				hearMessage(x, receive([], b, structuredClone(
					c)), { origin });
		break;
	case 'posted': {
		const w = who === INNER ? workers.get(id) : null;
		const m = receive(a, b, c);
		if (w)
			hearMessage(w, m);
		else if (working)
			hearMessage(window, m);
		else
			hearMessage(window, m, { origin: name2, source:
				otherWindow(who, id, who === INNER ? $.frames()
				.find(f => $.frame(f) === id) : undefined) });
	}
	}
}

// ---- What's kept ----

class Storage {
	constructor(key) { closed(key); }
	get length() { return $.store(this[KEEP], 'keys').length; }
	key(i) { return $.store(this[KEEP], 'keys')[i] ?? null; }
	getItem(k) { return $.store(this[KEEP], 'get', k); }
	setItem(k, v) { $.store(this[KEEP], 'set', k, v); }
	removeItem(k) { $.store(this[KEEP], 'remove', k); }
	clear() { $.store(this[KEEP], 'clear'); }
}
function storage(session) {
	const s = new Storage(TRUSTED);
	hidden(s, KEEP, session);
	return new Proxy(s, {
		get(o, k) {
			if (typeof k === 'symbol' || k in o)
				return typeof o[k] === 'function' ? o[k] :
					Reflect.get(o, k, o);
			return $.store(session, 'get', k) ?? undefined;
		},
		set(o, k, v) {
			if (typeof k === 'string')
				$.store(session, 'set', k, v);
			return true;
		},
		has(o, k) {
			return k in o || (typeof k === 'string' && $.store(
				session, 'get', k) !== null);
		},
		deleteProperty(o, k) {
			$.store(session, 'remove', k);
			return true;
		},
		ownKeys: () => $.store(session, 'keys'),
		getOwnPropertyDescriptor(o, k) {
			const v = typeof k === 'string' ? $.store(session,
				'get', k) : null;
			return v === null ? undefined : { value: v, writable:
				true, enumerable: true, configurable: true };
		},
	});
}

// ---- The window ----

class MediaQueryList extends EventTarget {
	#q; #was;
	constructor(key, q) {
		closed(key);
		super();
		this.#q = q;
		this.#was = $.media(q);
	}
	get media() { return this.#q; }
	get matches() { return $.media(this.#q); }
	addListener(f) { this.addEventListener('change', f); }
	removeListener(f) { this.removeEventListener('change', f); }
	static check(m) {
		const now = m.matches;
		if (now === m.#was)
			return;
		m.#was = now;
		dispatch(m, new MediaQueryListEvent('change', { media: m.#q,
			matches: now }), true);
	}
}
handlers(MediaQueryList.prototype, ['change']);
const checkMedia = MediaQueryList.check;
delete MediaQueryList.check;
const queries = [];

const hex = b => [...b].map(x => x.toString(16).padStart(2, '0')).join('');
function uuid() {
	const b = new Uint8Array($.random(16));
	b[6] = b[6] & 15 | 64;
	b[8] = b[8] & 63 | 128;
	const s = hex(b);
	return `${s.slice(0, 8)}-${s.slice(8, 12)}-${s.slice(12, 16)}-${s
		.slice(16, 20)}-${s.slice(20)}`;
}
class Crypto {
	constructor(key) { closed(key); }
	getRandomValues(a) {
		const b = bytes(a);
		if (!b || a instanceof Float32Array || a instanceof
			Float64Array)
			fail('TypeMismatchError', 'An array of integers is ' +
				'needed.');
		if (b.length > 65536)
			fail('QuotaExceededError', 'That is more than 65536 ' +
				'bytes.');
		b.set(new Uint8Array($.random(b.length)));
		return a;
	}
	randomUUID() { return uuid(); }
}
class SubtleCrypto {
	constructor(key) { closed(key); }
	async digest(how, data) {
		const name = text(how?.name ?? how).toUpperCase();
		const bits = { 'SHA-256': 256, 'SHA-384': 384, 'SHA-512': 512 }[
			name];
		if (!bits)
			fail('NotSupportedError', 'Unrecognized name.');
		return $.digest(bits, bytes(data).slice().buffer);
	}
}
for (const k of ['encrypt', 'decrypt', 'sign', 'verify', 'generateKey',
	'importKey', 'exportKey', 'deriveBits', 'deriveKey', 'wrapKey',
	'unwrapKey'])
	SubtleCrypto.prototype[k] = { async [k]() {
		fail('NotSupportedError', 'This is not supported.');
	} }[k];
// Nobody can have changed what came like this.
const safe = /^(https:|file:|http:\/\/(localhost|127(\.\d+){3}|\[::1\])(:|$))/.test(
	kin.own ? $.url(false).split('/', 3).join('/') : origin);
const crypto = new Crypto(TRUSTED), subtle = new SubtleCrypto(TRUSTED);
if (safe)
	get(Crypto.prototype, 'subtle', () => subtle);
else
	delete Crypto.prototype.randomUUID;

let marks = [];
const zero = Date.now();
class PerformanceEntry {
	toJSON() { return { ...this }; }
}
class PerformanceMark extends PerformanceEntry {
	constructor(name, how) {
		super();
		assign(this, { name: text(name), entryType: 'mark',
			startTime: how?.startTime ?? performance.now(),
			duration: 0, detail: how?.detail ?? null });
	}
}
class PerformanceMeasure extends PerformanceEntry {}
class PerformanceResourceTiming extends PerformanceEntry {}
class PerformanceServerTiming {}
// "cache;desc=hit, db;dur=53": what the server says that it did
function serverTimes() {
	const all = [], one = /([^\s,;=]+)((?:\s*;\s*[^\s,;=]+(?:\s*=\s*(?:"(?:[^"\\]|\\.)*"|[^\s,;"]*))?)*)/g,
		more = /([^\s,;=]+)\s*=\s*(?:"((?:[^"\\]|\\.)*)"|([^\s,;"]*))/g;
	for (const line of $.serverTiming())
		for (const [, name, rest] of line.matchAll(one)) {
			const said = { name, duration: 0, description: '' };
			for (const [, k, long, short] of rest.matchAll(more)) {
				const v = long?.replace(/\\(.)/g, '$1') ?? short;
				if (k.toLowerCase() === 'dur')
					said.duration = parseFloat(v) || 0;
				else if (k.toLowerCase() === 'desc')
					said.description = v;
			}
			all.push(freeze(assign(new PerformanceServerTiming(),
				said)));
		}
	return freeze(all);
}
// How the page itself came: when is known of the end only.
class PerformanceNavigationTiming extends PerformanceResourceTiming {}
const came = assign(new PerformanceNavigationTiming(), {
	name: working ? '' : $.url(false), entryType: 'navigation',
	initiatorType: 'navigation', type: 'navigate', startTime: 0,
	duration: 0, redirectCount: 0, workerStart: 0, redirectStart: 0,
	redirectEnd: 0, fetchStart: 0, domainLookupStart: 0, domainLookupEnd: 0,
	connectStart: 0, connectEnd: 0, secureConnectionStart: 0,
	requestStart: 0, responseStart: 0, responseEnd: 0, transferSize: 0,
	encodedBodySize: 0, decodedBodySize: 0, responseStatus: 200,
	nextHopProtocol: 'http/1.1', deliveryType: '', serverTiming:
	serverTimes(),
	renderBlockingStatus: 'non-blocking', unloadEventStart: 0,
	unloadEventEnd: 0, domInteractive: 0, domContentLoadedEventStart: 0,
	domContentLoadedEventEnd: 0, domComplete: 0, loadEventStart: 0,
	loadEventEnd: 0, activationStart: 0 });
class Performance extends EventTarget {
	constructor(key) { closed(key); super(); }
	now() { return $.now() - begun; }
	get timeOrigin() { return zero; }
	get timing() { return { navigationStart: zero, fetchStart: zero,
		responseStart: zero, responseEnd: zero, domLoading: zero,
		domInteractive: zero, domContentLoadedEventStart: zero,
		domContentLoadedEventEnd: zero, domComplete: zero,
		loadEventStart: zero, loadEventEnd: zero, unloadEventStart: 0,
		requestStart: zero, connectStart: zero, connectEnd: zero,
		domainLookupStart: zero, domainLookupEnd: zero }; }
	get navigation() { return { type: 0, redirectCount: 0 }; }
	#add(e) {
		marks.push(e);
		if (marks.length > 1000)
			marks = marks.slice(500);
		for (const o of timing)
			o._add(e);
		return e;
	}
	mark(name, how) { return this.#add(new PerformanceMark(name, how)); }
	measure(name, a, b) {
		const at2 = v => typeof v === 'number' ? v : marks.findLast(m =>
			m.name === v)?.startTime ?? 0;
		let detail = null, long;
		if (typeof a === 'object' && a !== null)
			({ start: a, end: b, detail = null, duration: long } =
				a);
		const to = b !== undefined ? at2(b) : long !== undefined && a
			!== undefined ? at2(a) + long : this.now();
		const from = a !== undefined ? at2(a) : long !== undefined ? to
			- long : 0;
		return this.#add(assign(new PerformanceMeasure(), { name:
			text(name), entryType: 'measure', startTime: from,
			duration: to - from, detail }));
	}
	clearMarks(k) {
		marks = marks.filter(m => m.entryType !== 'mark' || (k !==
			undefined && m.name !== k));
	}
	clearMeasures(k) {
		marks = marks.filter(m => m.entryType !== 'measure' || (k !==
			undefined && m.name !== k));
	}
	clearResourceTimings() {}
	setResourceTimingBufferSize() {}
	getEntries() { return working ? [...marks] : [came, ...marks]; }
	getEntriesByType(t) {
		return this.getEntries().filter(m => m.entryType === t);
	}
	getEntriesByName(k, t) {
		return this.getEntries().filter(m => m.name === k && (t ===
			undefined || m.entryType === t));
	}
	toJSON() { return { timeOrigin: zero }; }
}
const performance = new Performance(TRUSTED);

class Scheduler {
	postTask(f, how) {
		return new Promise((ok, no) => {
			how?.signal?.throwIfAborted();
			const t = window.setTimeout(() => {
				try {
					ok(f());
				} catch (e) {
					no(e);
				}
			}, +how?.delay || 0);
			how?.signal?.addEventListener('abort', () => {
				window.clearTimeout(t);
				no(how.signal.reason);
			});
		});
	}
	yield() { return new Promise(later); }
}
// Newer parts of the language
giveAll(Array, { async fromAsync(all, f, self) {
	const out = [];
	let i = 0;
	if (all[Symbol.asyncIterator] || all[Symbol.iterator])
		for await (const v of all)
			out.push(f ? await f.call(self, v, i++) : v);
	else
		for (; i < all.length; i++)
			out.push(f ? await f.call(self, await all[i], i) : await
				all[i]);
	return out;
} });
const plain64 = (s, how) => how?.alphabet === 'base64url' ? s.replace(/-/g, '+')
	.replace(/_/g, '/') : s;
giveAll(Uint8Array, {
	fromBase64(s, how) {
		if (typeof s !== 'string')
			throw new TypeError('That is no string.');
		if (how?.alphabet === 'base64url' && /[+/]/.test(s))
			throw new SyntaxError('That is no base64url.');
		try {
			return Uint8Array.from(window.atob(plain64(s, how)), c => c
				.charCodeAt(0));
		} catch {
			throw new SyntaxError('That is no base64.');
		}
	},
	fromHex(s) {
		if (typeof s !== 'string')
			throw new TypeError('That is no string.');
		if (s.length % 2 || /[^\da-f]/i.test(s))
			throw new SyntaxError('That is no hexadecimal string.');
		return Uint8Array.from(s.match(/../g) ?? [], x => parseInt(x, 16));
	},
});
giveAll(Uint8Array.prototype, {
	toBase64(how) {
		let s = '';
		for (let i = 0; i < this.length; i += 999)
			s += window.btoa(String.fromCharCode(...this.subarray(i, i +
				999)));
		if (how?.alphabet === 'base64url')
			s = s.replace(/\+/g, '-').replace(/\//g, '_');
		return how?.omitPadding ? s.replace(/=+$/, '') : s;
	},
	toHex() {
		return AP.map.call(this, c => c.toString(16).padStart(2, '0')).join(
			'');
	},
});
for (const k of ['dispose', 'asyncDispose'])
	defineProperty(Symbol, k, { value: Symbol('Symbol.' + k) });

class Navigator {
	constructor(key) { closed(key); }
	get userAgent() { return $.agent; }
	get appVersion() {
		return $.compat ? '5.0 (X11)' : $.agent.replace(/^Mozilla\//,
			'');
	}
	get appName() { return 'Netscape'; }
	get appCodeName() { return 'Mozilla'; }
	get product() { return 'Gecko'; }
	get productSub() { return $.compat ? '20100101' : '20030107'; }
	get vendor() { return ''; }
	get vendorSub() { return ''; }
	get platform() {
		return $.compat ? 'Linux x86_64' : 'bryairBSD amd64';
	}
	get language() { return 'en-US'; }
	get languages() { return langs; }
	get onLine() { return true; }
	get cookieEnabled() { return true; }
	get doNotTrack() { return null; }
	get hardwareConcurrency() { return 1; }
	get maxTouchPoints() { return 0; }
	get webdriver() { return false; }
	get pdfViewerEnabled() { return false; }
	get plugins() { return noPlugins; }
	get mimeTypes() { return noMimes; }
	get clipboard() { return clipboard; }
	get locks() { return locks; }
	get storage() { return storageOf; }
	get userActivation() { return activation; }
	get permissions() { return permissions; }
	get mediaCapabilities() { return capabilities; }
	get mediaSession() { return session; }
	javaEnabled() { return false; }
	sendBeacon(url, data = null) {
		window.fetch(url, { method: 'POST', body: data, mode: 'no-cors',
			credentials: 'include' }).catch(nothing);
		return true;
	}
	vibrate() { return false; }
	registerProtocolHandler() {}
}
const langs = freeze(['en-US', 'en']);
class MimeTypeArray {
	constructor(key) { closed(key); }
	get length() { return 0; }
	item() { return null; }
	namedItem() { return null; }
	*[Symbol.iterator]() {}
}
class PluginArray {
	constructor(key) { closed(key); }
	get length() { return 0; }
	item() { return null; }
	namedItem() { return null; }
	refresh() {}
	*[Symbol.iterator]() {}
}
give(MimeTypeArray, PluginArray);
const noPlugins = new PluginArray(TRUSTED), noMimes =
	new MimeTypeArray(TRUSTED);
const refused = () => Promise.reject(new DOMException('Not allowed.',
	'NotAllowedError'));
class ClipboardItem {
	constructor(all, how) {
		hidden(this, KEEP, { ...all });
		hidden(this, 'presentationStyle', how?.presentationStyle ??
			'unspecified');
		if (!this.types.length)
			throw new TypeError('Empty dictionary argument');
	}
	get types() { return freeze(Object.keys(this[KEEP])); }
	async getType(k) {
		if (!own(this[KEEP], k))
			fail('NotFoundError', `The type '${k}' was not found`);
		const v = await this[KEEP][k];
		return v instanceof Blob ? v : new Blob([v], { type: k });
	}
	static supports(k) { return k === 'text/plain'; }
}
class Clipboard extends EventTarget {
	constructor(key) {
		super();
		closed(key);
	}
	async writeText(s) { $.copy(text(s)); }
	async write(all) {
		for (const x of all)
			if (x.types.includes('text/plain'))
				return $.copy(await (await x.getType('text/plain'))
					.text());
		fail('NotAllowedError', 'Only text can be copied here.');
	}
	readText() { return refused(); }
	read() { return refused(); }
}
const clipboard = new Clipboard(TRUSTED), locks = new LockManager(TRUSTED),
	storageOf = new StorageManager(TRUSTED);
// When the user did something here the last time
let lastDone = -Infinity;
class UserActivation {
	constructor(key) { closed(key); }
	get hasBeenActive() { return lastDone > 0; }
	get isActive() { return performance.now() - lastDone < 5000; }
}
const activation = new UserActivation(TRUSTED);
class Notification extends EventTarget {
	constructor(title) {
		super();
		assign(this, { title: text(title), body: '' });
		later(() => dispatch(this, new Event('error'), true));
	}
	static get permission() { return 'denied'; }
	static requestPermission(f) {
		f?.('denied');
		return Promise.resolve('denied');
	}
	static get maxActions() { return 0; }
	close() {}
}
handlers(Notification.prototype, ['click', 'close', 'error', 'show']);
const permissions = { query: how => Promise.resolve({ name: how?.name, state:
	'denied', onchange: null, addEventListener: nothing,
	removeEventListener: nothing }) };
// How well a film would play. Larger ones than this may jump.
const SMOOTH = 1920 * 1088 * 60;
class MediaCapabilities {
	constructor(key) { closed(key); }
	async decodingInfo(how) {
		const all = [how?.video, how?.audio].filter(x => x);
		if (!all.length || !['file', 'media-source'].includes(how.type) ||
			!all.every(x => typeof x.contentType === 'string'))
			throw new TypeError('That is no configuration.');
		const v = how.video, supported = !how.keySystemConfiguration &&
			all.every(x => how.type === 'file' ? canPlay(
			x.contentType) !== '' : MediaSource.isTypeSupported(
			x.contentType)), smooth = supported && !(v && v.width *
			v.height * v.framerate > SMOOTH);
		return { supported, smooth, powerEfficient: smooth,
			keySystemAccess: null, configuration: how };
	}
	async encodingInfo(how) {
		return { supported: false, smooth: false, powerEfficient: false,
			configuration: how };
	}
}
class MediaMetadata {
	constructor({ title = '', artist = '', album = '', artwork = [] } = {}) {
		assign(this, { title: text(title), artist: text(artist), album:
			text(album), artwork: freeze([...artwork]) });
	}
}
// Nothing outside of the page shows or controls what's played.
class MediaSession {
	constructor(key) {
		closed(key);
		assign(this, { metadata: null, playbackState: 'none' });
	}
	setActionHandler() {}
	setPositionState() {}
}
const capabilities = new MediaCapabilities(TRUSTED), session =
	new MediaSession(TRUSTED);
give(MediaCapabilities, MediaMetadata, MediaSession);
const navigator = new Navigator(TRUSTED);
class Screen {
	constructor(key) { closed(key); }
	get width() { return $.window(false)[0]; }
	get height() { return $.window(false)[1]; }
	get availWidth() { return this.width; }
	get availHeight() { return this.height; }
	get availLeft() { return 0; } get availTop() { return 0; }
	get colorDepth() { return 24; } get pixelDepth() { return 24; }
	get orientation() {
		return { type: this.width >= this.height ? 'landscape-primary' :
			'portrait-primary', angle: 0, addEventListener: nothing,
			removeEventListener: nothing, lock: refused, unlock:
			nothing };
	}
}
class BarProp { get visible() { return true; } }

class Window extends EventTarget { constructor(key) { closed(key); super(); } }
setPrototypeOf(Window.prototype, $.names(EventTarget.prototype));
handlers(window, [...usualEvents, 'beforeunload', 'hashchange',
	'languagechange', 'message', 'messageerror', 'offline', 'online',
	'pagehide', 'pageshow', 'popstate', 'rejectionhandled', 'storage',
	'unhandledrejection', 'unload', 'afterprint', 'beforeprint']);

const LIB = [Node.prototype, CharacterData.prototype, Element.prototype,
	Document.prototype, DocumentFragment.prototype,
	CSSStyleDeclaration.prototype];
$.lib(...LIB);
$.proto('#text', Text.prototype);
$.proto('#comment', Comment.prototype);
$.proto('#document', HTMLDocument.prototype);
$.proto('#fragment', DocumentFragment.prototype);
$.proto('#shadow', ShadowRoot.prototype);
$.proto('#element', Element.prototype);
$.proto('#unknown', html.HTMLUnknownElement.prototype);
$.proto('#svg', SVGGraphicsElement.prototype);
$.proto('#svgtop', SVGSVGElement.prototype);
$.proto('#svgkinds', svgKinds);
$.proto('#custom', HTMLElement.prototype);
$.proto('#nodes', NodeList.prototype);
$.proto('#elements', HTMLCollection.prototype);
$.proto('#group', RadioNodeList.prototype);
$.proto('#style', CSSStyleDeclaration.prototype);
const document = $.document();
const doctype = $.quirks ? null : new DocumentType('html');

// Scripts that scripts make load in any order, unless they say otherwise.
{
	const p = Document.prototype, was = p.createElement;
	p.createElement = { createElement(name) {
		const el = was.call(this, name);
		if (el.localName === 'script')
			kept(el, 'made', () => true);
		if (this !== document)
			kept(el, 'document', () => this);
		return el;
	} }.createElement;
}

class VisualViewport extends EventTarget {
	constructor(key) {
		closed(key);
		super();
	}
}
give(VisualViewport);
give(Node, CharacterData, Text, CDATASection, ProcessingInstruction, Comment,
	Attr, NamedNodeMap, DOMTokenList, DOMRectReadOnly, DOMRect, DOMPointReadOnly, DOMPoint,
	DOMQuad, Element, Animation,
	KeyframeEffect,
	DocumentFragment, ShadowRoot, CustomElementRegistry, HTMLElement,
	DOMStringMap, ...Object.values(html), ValidityState,
	HTMLOptionsCollection, HTMLFormControlsCollection, SVGElement,
	SVGGraphicsElement, SVGGeometryElement, SVGSVGElement,
	SVGTextContentElement, SVGTextPositioningElement, SVGGradientElement,
	SVGAnimationElement, ...Object.values(svg), NodeList, RadioNodeList,
	HTMLCollection,
	CSSStyleDeclaration, CSSRule, CSSStyleRule, CSSGroupingRule,
	CSSConditionRule, CSSMediaRule, CSSSupportsRule, CSSKeyframesRule,
	CSSFontFaceRule, CSSImportRule, CSSStyleSheet, StyleSheetList,
	FontFace, FontFaceSet,
	Document, HTMLDocument, XMLDocument, DocumentType, DOMImplementation, DOMParser,
	XMLSerializer, TreeWalker, NodeIterator, AbstractRange, Range,
	IDBFactory, IDBKeyRange, IDBRequest, IDBOpenDBRequest, IDBDatabase,
	IDBTransaction, IDBObjectStore, IDBIndex, IDBCursor, IDBCursorWithValue,
	IDBVersionChangeEvent, DOMStringList,
	Selection, StaticRange, DataTransfer, DataTransferItemList, MutationRecord, MutationObserver, IntersectionObserver,
	IntersectionObserverEntry, ResizeObserver, ResizeObserverEntry,
	PerformanceObserver, PerformanceObserverEntryList, URL,
	URLSearchParams, Location, History, Blob,
	File, FileList, FileReader, TextEncoder, TextDecoder, ReadableStream,
	ReadableStreamDefaultReader, ReadableStreamBYOBReader,
	ReadableStreamDefaultController, ReadableByteStreamController,
	WritableStream, WritableStreamDefaultWriter,
	WritableStreamDefaultController, TransformStream,
	TransformStreamDefaultController, CountQueuingStrategy,
	ByteLengthQueuingStrategy, EventSource,
	TextDecoderStream, TextEncoderStream, CompressionStream,
	DecompressionStream, Lock, LockManager, StorageManager, Clipboard,
	ClipboardItem, StyleSheet, UserActivation, Notification, FormData, Headers, Request,
	Response, XMLHttpRequestEventTarget, XMLHttpRequestUpload,
	XMLHttpRequest, WebSocket, MessagePort, MessageChannel,
	BroadcastChannel, Worker, Storage, MediaQueryList, Crypto, SubtleCrypto,
	PerformanceEntry, PerformanceMark, PerformanceMeasure,
	PerformanceResourceTiming, PerformanceNavigationTiming, Performance,
	Navigator, Screen, BarProp, Window);
hidden(window, 'NodeFilter', NodeFilter);
hidden(window, 'CSS', CSS);
hidden(window, 'WebAssembly', WebAssembly);
hidden(window, 'WebKitMutationObserver', MutationObserver);
hidden(window, 'webkitURL', URL);
for (const k of ['DOMMatrixReadOnly', 'WebKitCSSMatrix', 'SVGMatrix'])
	hidden(window, k, DOMMatrix);
hidden(window, 'DOMPointReadOnly', DOMPoint);
hidden(window, 'SVGPoint', DOMPoint);
hidden(window, 'SVGRect', DOMRect);
setPrototypeOf(window, Window.prototype);
defineProperty(window, Symbol.toStringTag, { value: 'Window',
	configurable: true });
defineProperty(Element.prototype, Symbol.unscopables, { value: { __proto__:
	null, slot: true, before: true, after: true, replaceWith: true, remove:
	true, prepend: true, append: true, replaceChildren: true },
	configurable: true });

const selection = new Selection(TRUSTED);
let name = kin.name;
const plainly = { document, navigator, history, customElements: new
	CustomElementRegistry(TRUSTED), performance, crypto, screen: new
	Screen(TRUSTED), locationbar: new BarProp(), menubar: new BarProp(),
	personalbar: new BarProp(), scrollbars: new BarProp(), statusbar: new
	BarProp(), toolbar: new BarProp(), clientInformation: navigator,
	external: {}, scheduler: new Scheduler(), indexedDB: new
	IDBFactory(TRUSTED), isSecureContext: safe, origin,
	crossOriginIsolated: false, originAgentCluster: true,
	frameElement: null, opener: kin.opener ? otherWindow(OPENER, 0) : null, status: '',
	closed: false };
for (const k in plainly)
	defineProperty(window, k, { value: plainly[k], enumerable: true,
		configurable: working || k !== 'document', writable: k !==
		'document' });
const above = kin.kind !== 1 ? {} : { parent: otherWindow(UP, 0), top:
	otherWindow(UP, 0).parent };
for (const k of ['window', 'self', 'frames', 'parent', 'top'])
	defineProperty(window, k, { value: above[k] ?? window, enumerable: true,
		configurable: working || (k !== 'window' && k !== 'top'),
		writable: k !== 'window' && k !== 'top' });
defineProperty(window, 'location', { get: () => location, set: v => { go(v); },
	enumerable: true });
get(window, 'length', () => $.frames().length, v => hidden(window, 'length', v));
for (let i = 0; i < 32; i++)
	defineProperty(Window.prototype, i, { get: () => $.frames()[i]
		?.contentWindow, configurable: true });
const store = (k, session) => {
	let s;
	get(window, k, () => {
		if (origin === 'null' && !location.href.startsWith('file:'))
			fail('SecurityError', 'Access is denied for this ' +
				'document.');
		return s ??= storage(session);
	});
};
store('localStorage', false);
store('sessionStorage', true);
get(window, 'name', () => name, v => { name = text(v); });
get(window, 'event', () => windowEvent, v => { windowEvent = v; });
for (const [k, i] of [['innerWidth', 0], ['innerHeight', 1], ['outerWidth',
	0], ['outerHeight', 1], ['scrollX', 2], ['scrollY', 3], ['pageXOffset',
	2], ['pageYOffset', 3], ['devicePixelRatio', 4]])
	get(window, k, () => $.window(false)[i], v => hidden(window, k, v));
for (const k of ['screenX', 'screenY', 'screenLeft', 'screenTop'])
	get(window, k, () => 0, v => hidden(window, k, v));
const viewport = new VisualViewport(TRUSTED);
for (const [k, i] of [['width', 0], ['height', 1], ['pageLeft', 2],
	['pageTop', 3]])
	get(viewport, k, () => $.window(false)[i]);
assign(viewport, { offsetLeft: 0, offsetTop: 0, scale: 1 });
handlers(viewport, ['resize', 'scroll']);
hidden(window, 'visualViewport', viewport);

const functions = {
	getComputedStyle(el, part) {
		if (!(el instanceof Element))
			throw new TypeError("parameter 1 is not of type " +
				"'Element'.");
		return $.style(el, true, part ? /after/.test(part) ? 'after' :
			/before/.test(part) ? 'before' : /backdrop/.test(part) ?
			'backdrop' : undefined : undefined);
	},
	matchMedia(q) {
		const m = new MediaQueryList(TRUSTED, text(q));
		queries.push(new WeakRef(m));
		return m;
	},
	getSelection() { return selection; },
	scrollTo(x, y) {
		let how = 'auto';

		if (typeof x === 'object')
			[x, y, how] = [x?.left ?? window.scrollX, x?.top ??
				window.scrollY, text(x?.behavior ?? 'auto')];
		$.scroll(null, x, y, how);
	},
	scroll(x, y) { functions.scrollTo(x, y); },
	scrollBy(x, y) {
		let how = 'auto';

		if (typeof x === 'object')
			[x, y, how] = [x?.left ?? 0, x?.top ?? 0, text(
				x?.behavior ?? 'auto')];
		const w = $.window(true);
		$.scroll(null, w[2] + +x, w[3] + +y, how);
	},
	alert(s = '') { $.ask(0, text(s), ''); },
	confirm(s = '') { return $.ask(1, text(s), '') !== null; },
	prompt(s = '', v = '') { return $.ask(2, text(s), text(v)); },
	print() { $.paper(); },
	open: openWindow,
	close() { $.shut(); }, stop() {},
	focus() {}, blur() {}, moveTo() {}, moveBy() {}, resizeTo() {},
	resizeBy() {}, captureEvents() {}, releaseEvents() {},
	postMessage(v, to, moved) {
		if (working) {
			send(pack(v, to), (...a) => $.post(UP, 0, '*', ...a));
			return;
		}
		const want = targetOf(to), m = pack(v, moved ?? (typeof to ===
			'object' ? to : undefined));
		if (want === '*' || want === origin)
			later(() => hearMessage(window, m, { origin, source:
				window }));
	},
	structuredClone,
};
for (const k in functions)
	hidden(window, k, functions[k]);
hidden(functions.open, 'name', 'open');
for (const k of ['addEventListener', 'removeEventListener', 'dispatchEvent'])
	hidden(window, k, EventTarget.prototype[k]);

// ---- Languages ----

// Only English, and not much of it
if (typeof Intl === 'undefined') {
	const { __zone: zoneOf, __when: when, __tongue: tongue } = window;
	for (const k of ['__zone', '__when', '__tongue'])
		delete window[k];
	const languages = l => l === undefined ? [] : [l].flat().map(x => {
		x = text(x);
		if (!/^[a-z]{2,8}(-[a-z0-9]{1,8})*$/i.test(x))
			throw new RangeError(
				`Incorrect locale information provided`);
		return x;
	});
	const base = (more) => class {
		constructor(l, how) {
			languages(l);
			hidden(this, '_', { ...how });
			more?.call(this);
		}
		static supportedLocalesOf(l) { return languages(l); }
		resolvedOptions() {
			return { locale: 'en-US', numberingSystem: 'latn',
				...this._ };
		}
	};
	// These work without new, too.
	const callable = (name, C) => {
		const F = function (...a) {
			return Reflect.construct(C, a, new.target ?? F);
		};
		F.prototype = C.prototype;
		defineProperty(F, 'prototype', { writable: false });
		defineProperty(F, 'name', { value: name });
		defineProperty(F, 'length', { value: 0 });
		hidden(F, 'supportedLocalesOf', C.supportedLocalesOf);
		hidden(F.prototype, 'constructor', F);
		defineProperty(F.prototype, Symbol.toStringTag, { value:
			'Intl.' + name, configurable: true });
		Intl[name] = F;
	};
	const later2 = (o, k, f) => get(o, k, function () { return f.bind(
		this); });
	const Intl = {};
	callable('NumberFormat', class extends base() {
		formatToParts(v) {
			let after = false;
			return [...this.format(v).matchAll(
				/\d+|[,.%+-]|[^\d,.%+-]+/g)].map(([value]) => {
				if (/\d/.test(value))
					return { type: after ? 'fraction' :
						'integer', value };
				after ||= value === '.';
				return { type: { ',': 'group', '.': 'decimal',
					'%': 'percentSign', '-': 'minusSign',
					'+': 'plusSign' }[value] ?? ({ currency:
					'currency', unit: 'unit' }[
					this._.style] ?? (this._.notation ===
					'compact' ? 'compact' : 'literal')),
					value };
			});
		}
	});
	later2(Intl.NumberFormat.prototype, 'format', function (v) {
		const o = this._;
		if (o.notation === 'compact') {
			const n = Number(v), a = Math.abs(n);
			const [d, s] = a >= 1e12 ? [1e12, 'T'] : a >= 1e9 ?
				[1e9, 'B'] : a >= 1e6 ? [1e6, 'M'] : a >= 1e3 ?
				[1e3, 'K'] : [1, ''];
			const x = n / d;
			return (Math.abs(x) < 100 ? Math.round(x * 10) / 10 :
				Math.round(x)) + s;
		}
		const n = Number(v);
		const s = o.style === 'percent' ? n * 100 : n;
		const min = o.minimumFractionDigits ?? (o.style === 'currency' ?
			2 : 0), max = o.maximumFractionDigits ?? Math.max(min,
			o.style === 'currency' ? 2 : o.style === 'percent' ? 0 :
			3);
		let t = Math.abs(s).toLocaleString('en-US', {
			minimumFractionDigits: Math.min(min, max),
			maximumFractionDigits: max });
		if (o.useGrouping === false)
			t = t.replace(/,/g, '');
		if (o.minimumIntegerDigits)
			t = t.padStart(o.minimumIntegerDigits, '0');
		if (o.style === 'currency') {
			const c = { USD: '$', EUR: '€', GBP: '£', JPY: '¥',
				INR: '₹', KRW: '₩', CNY: 'CN¥', CAD: 'CA$', AUD:
				'A$', CHF: 'CHF ' }[o.currency] ??
				`${o.currency} `;
			t = c + t;
		} else if (o.style === 'percent')
			t += '%';
		else if (o.style === 'unit')
			t += ' ' + ({ kilobyte: 'kB', megabyte: 'MB', gigabyte:
				'GB', byte: 'byte', kilometer: 'km', celsius:
				'°C' }[o.unit] ?? o.unit);
		return (s < 0 ? '-' : o.signDisplay === 'always' ||
			(o.signDisplay === 'exceptZero' && s > 0) ? '+' : '') +
			t;
	});
	const wide = '2-digit numeric', name = 'narrow short long';
	const choices = { weekday: name, era: name, year: wide, month: wide +
		' ' + name, day: wide, dayPeriod: name, hour: wide, minute:
		wide, second: wide, timeZoneName: 'short long shortOffset ' +
		'longOffset shortGeneric longGeneric', hourCycle:
		'h11 h12 h23 h24', dateStyle: 'full long medium short',
		timeStyle: 'full long medium short' };
	const fields = ['weekday', 'year', 'month', 'day', 'dayPeriod', 'hour',
		'minute', 'second', 'fractionalSecondDigits'];
	const time = d => d === undefined ? Date.now() : +d;
	callable('DateTimeFormat', class extends base() {
		constructor(l, how) {
			super(l);
			const o = {};
			for (const k in choices) {
				const v = how?.[k];
				if (v === undefined)
					continue;
				if (!choices[k].split(' ').includes(text(v)))
					throw new RangeError(`Value ${v
						} out of range for Intl.` +
						'DateTimeFormat options ' +
						`property ${k}`);
				o[k] = text(v);
			}
			const part = how?.fractionalSecondDigits;
			if (part !== undefined) {
				if (!(part >= 1 && part <= 3))
					throw new RangeError('fractional' +
						'SecondDigits value is out of' +
						' range.');
				o.fractionalSecondDigits = Math.floor(part);
			}
			if (how?.hour12 !== undefined)
				o.hour12 = !!how.hour12;
			const zone = how?.timeZone;
			if (zone !== undefined) {
				o.timeZone = zoneOf(text(zone));
				if (o.timeZone === undefined)
					throw new RangeError('Invalid time ' +
						`zone specified: ${zone}`);
			}
			const own = fields.find(k => o[k] !== undefined);
			if (o.dateStyle || o.timeStyle) {
				if (own)
					throw new TypeError(`Can't set option ${
						own} when ${o.dateStyle ?
						'dateStyle' : 'timeStyle'
						} is used`);
			} else if (!own)
				o.year = o.month = o.day = 'numeric';
			this._ = o;
			hidden(this, 'lang', tongue(languages(l)[0]));
		}
		formatToParts(d) {
			return when(time(d), this.lang, this._, true);
		}
		formatRangeToParts(a, b) {
			const x = this.formatToParts(a), y = this.formatToParts(
				b), of = (all, source) => all.map(q => ({ ...q,
				source }));
			return this.format(a) === this.format(b) ? of(x,
				'shared') : [...of(x, 'startRange'), { type:
				'literal', value: ' \u2013 ', source: 'shared'
				}, ...of(y, 'endRange')];
		}
		formatRange(a, b) {
			return this.formatRangeToParts(a, b).map(q => q.value
				).join('');
		}
		resolvedOptions() {
			const { hourCycle, hour12, timeZone, ...o } = this._;
			const r = { locale: this.lang, calendar: 'gregory',
				numberingSystem: 'latn', timeZone: timeZone ??
				zoneOf() };
			if (o.hour || o.timeStyle) {
				r.hour12 = hour12 ?? (hourCycle ? /1[12]/.test(
					hourCycle) : when(0, this.lang, { hour:
					'numeric' }, true).length > 1);
				r.hourCycle = hour12 === undefined && hourCycle
					|| (r.hour12 ? 'h12' : 'h23');
			}
			return assign(r, o);
		}
	});
	later2(Intl.DateTimeFormat.prototype, 'format', function (d) {
		return when(time(d), this.lang, this._, false);
	});
	callable('Collator', class extends base() {});
	later2(Intl.Collator.prototype, 'compare', function (a, b) {
		a = text(a);
		b = text(b);
		if (this._.sensitivity === 'base' || this._.sensitivity ===
			'accent') {
			a = a.toLowerCase();
			b = b.toLowerCase();
		}
		if (this._.numeric) {
			const x = a.split(/(\d+)/), y = b.split(/(\d+)/);
			for (let i = 0; i < x.length && i < y.length; i++) {
				const c = i % 2 ? x[i] - y[i] :
					x[i].localeCompare(y[i]);
				if (c)
					return Math.sign(c);
			}
			return Math.sign(x.length - y.length);
		}
		return a.localeCompare(b);
	});
	Intl.PluralRules = class PluralRules extends base() {
		select(n) {
			if (this._.type !== 'ordinal')
				return +n === 1 ? 'one' : 'other';
			const d = n % 10, h = n % 100;
			return d === 1 && h !== 11 ? 'one' : d === 2 && h !==
				12 ? 'two' : d === 3 && h !== 13 ? 'few' :
				'other';
		}
	};
	Intl.RelativeTimeFormat = class RelativeTimeFormat extends base() {
		format(n, unit) {
			unit = text(unit).replace(/s$/, '');
			if (this._.numeric === 'auto' && unit === 'day' &&
				Math.abs(n) <= 1)
				return ['yesterday', 'today', 'tomorrow'][n +
					1];
			const a = Math.abs(n), s = `${a.toLocaleString()} ${
				unit}${a === 1 ? '' : 's'}`;
			return n < 0 || Object.is(n, -0) ? `${s} ago` :
				`in ${s}`;
		}
	};
	Intl.ListFormat = class ListFormat extends base() {
		format(all) {
			all = [...all];
			const w = this._.type === 'disjunction' ? 'or' : 'and';
			return all.length < 3 ? all.join(` ${w} `) :
				`${all.slice(0, -1).join(', ')}, ${w} ${all.at(
				-1)}`;
		}
	};
	Intl.Segmenter = class Segmenter extends base() {
		segment(s) {
			const parts = this._.granularity === 'word' ? s.split(
				/(\W+)/) : [...s];
			let index = 0;
			return parts.filter(p => p).map(segment => {
				const r = { segment, index, input: s,
					isWordLike: /\w/.test(segment) };
				index += segment.length;
				return r;
			});
		}
	};
	Intl.DisplayNames = class DisplayNames extends base() {
		of(k) { return k; }
	};
	// What people who speak it most likely write with, and where. Latin
	// letters aren't named here.
	const likely = {}, usual = {};
	for (const x of (`en-US de-DE fr-FR es-ES it-IT pt-BR nl-NL sv-SE da-DK
		nb-NO nn-NO no-NO fi-FI is-IS pl-PL cs-CZ sk-SK hu-HU ro-RO
		hr-HR sl-SI bs-BA sq-AL et-EE lv-LV lt-LT tr-TR az-AZ vi-VN
		id-ID ms-MY fil-PH tl-PH sw-TZ af-ZA zu-ZA xh-ZA ca-ES eu-ES
		gl-ES cy-GB ga-IE gd-GB mt-MT lb-LU eo-001 la-VA uz-UZ tk-TM
		so-SO ha-NG yo-NG ig-NG rw-RW mg-MG mi-NZ sm-WS haw-US jv-ID
		su-ID ht-HT ku-TR ` + `ru-Cyrl-RU uk-Cyrl-UA be-Cyrl-BY
		bg-Cyrl-BG sr-Cyrl-RS mk-Cyrl-MK kk-Cyrl-KZ ky-Cyrl-KG
		tg-Cyrl-TJ mn-Cyrl-MN tt-Cyrl-RU el-Grek-GR ka-Geor-GE
		hy-Armn-AM he-Hebr-IL yi-Hebr-UA ar-Arab-EG fa-Arab-IR
		ur-Arab-PK ps-Arab-AF sd-Arab-PK ug-Arab-CN ckb-Arab-IQ
		dv-Thaa-MV hi-Deva-IN mr-Deva-IN ne-Deva-NP sa-Deva-IN
		bn-Beng-BD as-Beng-IN pa-Guru-IN gu-Gujr-IN or-Orya-IN
		ta-Taml-IN te-Telu-IN kn-Knda-IN ml-Mlym-IN si-Sinh-LK
		th-Thai-TH lo-Laoo-LA my-Mymr-MM km-Khmr-KH bo-Tibt-CN
		am-Ethi-ET ti-Ethi-ET ko-Kore-KR ja-Jpan-JP
		zh-Hans-CN`).split(/\s+/)) {
		const [l, w, r] = x.split('-');
		likely[l] = r ? [l, w, r] : [l, 'Latn', w];
	}
	// Some places aren't like the others.
	for (const x of `zh-TW-Hant zh-HK-Hant zh-MO-Hant pa-PK-Arab uz-AF-Arab
		az-IR-Arab mn-CN-Mong sr-ME-Latn kk-CN-Arab`.split(/\s+/)) {
		const [l, r, w] = x.split('-');
		usual[l + r] = w;
	}
	const placeOf = { zhHant: 'TW', paArab: 'PK', uzArab: 'AF', azArab:
		'IR', mnMong: 'CN' };
	const mostly = { US: 'en', CN: 'zh', TW: 'zh', HK: 'zh', JP: 'ja', KR:
		'ko', DE: 'de', FR: 'fr', IT: 'it', ES: 'es', MX: 'es', BR:
		'pt', PT: 'pt', RU: 'ru', IN: 'hi', EG: 'ar', SA: 'ar', IL:
		'he', IR: 'fa', TR: 'tr', GR: 'el', TH: 'th', UA: 'uk' };
	const wrote = { Hans: 'zh', Hant: 'zh', Jpan: 'ja', Kore: 'ko', Cyrl:
		'ru', Arab: 'ar', Hebr: 'he', Grek: 'el', Deva: 'hi', Thai:
		'th' };
	const right = new Set(['Arab', 'Hebr', 'Thaa', 'Syrc', 'Nkoo', 'Adlm']);
	const keysOf = { ca: 'calendar', co: 'collation', hc: 'hourCycle', kf:
		'caseFirst', kn: 'numeric', nu: 'numberingSystem' };
	const big = x => x[0].toUpperCase() + x.slice(1).toLowerCase();
	const joined = (...a) => a.filter(Boolean).join('-');
	Intl.Locale = class Locale {
		#p = {};
		constructor(l, how) {
			if (typeof l !== 'string' && typeof l !== 'object' ||
			    l === null)
				throw new TypeError('First argument to Intl.' +
					'Locale constructor can\'t be empty ' +
					'or missing');
			languages(l instanceof Intl.Locale ? l.toString() :
				text(l));
			const parts = text(l).split('-'), p = this.#p;
			p.language = parts.shift().toLowerCase();
			if (/^[a-z]{4}$/i.test(parts[0]))
				p.script = big(parts.shift());
			if (/^([a-z]{2}|[0-9]{3})$/i.test(parts[0]))
				p.region = parts.shift().toUpperCase();
			p.variants = [];
			while (parts[0]?.length > 3)
				p.variants.push(parts.shift().toLowerCase());
			p.more = {};
			p.rest = [];
			while (parts.length) {
				const x = parts.shift().toLowerCase();
				let k;
				if (x !== 'u') {
					p.rest.push(x);
					while (parts.length && (x === 'x' ||
					    parts[0].length > 1))
						p.rest.push(parts.shift()
							.toLowerCase());
					continue;
				}
				for (; parts[0]?.length > 1; parts.shift()) {
					const y = parts[0].toLowerCase();
					if (y.length === 2)
						p.more[k = y] = '';
					else if (k)
						p.more[k] = joined(p.more[k],
							y);
				}
			}
			for (const k of ['language', 'script', 'region'])
				if (how?.[k] !== undefined)
					p[k] = k === 'language' ? text(how[k])
						.toLowerCase() : k === 'script'
						? big(text(how[k])) :
						text(how[k]).toUpperCase();
			for (const [k, name] of Object.entries(keysOf))
				if (how?.[name] !== undefined)
					p.more[k] = how[name] === true ? '' :
						text(how[name]);
		}
		get language() { return this.#p.language; }
		get script() { return this.#p.script; }
		get region() { return this.#p.region; }
		get variants() { return joined(...this.#p.variants) ||
			undefined; }
		get baseName() {
			const p = this.#p;
			return joined(p.language, p.script, p.region,
				...p.variants);
		}
		get calendar() { return this.#p.more.ca; }
		get collation() { return this.#p.more.co; }
		get hourCycle() { return this.#p.more.hc; }
		get caseFirst() { return this.#p.more.kf; }
		get numberingSystem() { return this.#p.more.nu; }
		get numeric() {
			const v = this.#p.more.kn;
			return v !== undefined && v !== 'false';
		}
		#with(language, script, region) {
			const l = new Locale(this);
			assign(l.#p, { language, script, region });
			return l;
		}
		#full() {
			let { language: l, script: w, region: r } = this.#p;
			if (l === 'und')
				l = mostly[r] ?? wrote[w] ?? 'en';
			const k = likely[l];
			w ??= usual[l + r] ?? k?.[1];
			r ??= placeOf[l + w] ?? k?.[2];
			return [l, w, r];
		}
		maximize() { return this.#with(...this.#full()); }
		minimize() {
			const [l, w, r] = this.#full(), all = joined(l, w, r);
			for (const [a, b] of [[], [undefined, r], [w]]) {
				const t = this.#with(l, a, b);
				if (joined(...t.#full()) === all)
					return t;
			}
			return this.#with(l, w, r);
		}
		getTextInfo() {
			return { direction: right.has(this.#full()[1]) ? 'rtl' :
				'ltr' };
		}
		get textInfo() { return this.getTextInfo(); }
		getWeekInfo() {
			const r = this.#full()[2];
			return { firstDay: /^(US|CA|MX|BR|JP|KR|TW|HK|IN|IL|ZA|PH)$/
				.test(r) ? 7 : /^(EG|IR|AF)$/.test(r) ? 6 : 1,
				weekend: /^(EG|SA|IL)$/.test(r) ? [5, 6] : [6,
				7], minimalDays: 1 };
		}
		get weekInfo() { return this.getWeekInfo(); }
		getCalendars() { return [this.calendar ?? 'gregory']; }
		getCollations() { return ['emoji', 'eor']; }
		getHourCycles() {
			return [this.hourCycle ?? (/^(US|CA|AU|NZ|IN|EG|PH|KR)$/
				.test(this.#full()[2]) ? 'h12' : 'h23')];
		}
		getNumberingSystems() {
			return [this.numberingSystem ?? 'latn'];
		}
		toString() {
			const more = Object.keys(this.#p.more).sort().map(k =>
				joined(k, this.#p.more[k]));
			return joined(this.baseName, more.length ? 'u' : '',
				...more, ...this.#p.rest);
		}
		get [Symbol.toStringTag]() { return 'Intl.Locale'; }
	};
	Intl.getCanonicalLocales = languages;
	Intl.supportedValuesOf = () => [];
	defineProperty(Intl, Symbol.toStringTag, { value: 'Intl' });
	hidden(window, 'Intl', Intl);
}

// ---- In a worker ----

// Only what isn't about a page is there.
if (working) {
	const some = new Set([...plainNames, ...`Intl DOMException Event
		EventTarget CustomEvent ErrorEvent MessageEvent ProgressEvent
		CloseEvent PromiseRejectionEvent AbortController AbortSignal
		DOMRectReadOnly DOMRect DOMPoint DOMMatrix Path2D CanvasGradient
		CanvasPattern TextMetrics ImageData OffscreenCanvas ImageBitmap
		OffscreenCanvasRenderingContext2D createImageBitmap
		PerformanceObserver PerformanceObserverEntryList
		PerformanceEntry PerformanceMark PerformanceMeasure
		PerformanceResourceTiming Performance URL
		URLSearchParams Blob File FileList FileReader TextEncoder
		TextDecoder ReadableStream ReadableStreamDefaultReader
		ReadableStreamBYOBReader ReadableStreamDefaultController
		ReadableByteStreamController WritableStreamDefaultWriter
		WritableStreamDefaultController EventSource
		TransformStreamDefaultController CountQueuingStrategy
		ByteLengthQueuingStrategy WritableStream TransformStream
		TextDecoderStream
		TextEncoderStream CompressionStream DecompressionStream Lock
		LockManager StorageManager FormData Headers Request Response
		XMLHttpRequestEventTarget XMLHttpRequestUpload XMLHttpRequest
		IDBFactory IDBKeyRange IDBRequest IDBOpenDBRequest IDBDatabase
		IDBTransaction IDBObjectStore IDBIndex IDBCursor
		IDBCursorWithValue IDBVersionChangeEvent DOMStringList indexedDB
		WebSocket MessagePort MessageChannel BroadcastChannel Worker
		Crypto SubtleCrypto navigator performance crypto
		isSecureContext origin crossOriginIsolated self location name
		onmessage onmessageerror onerror onoffline ononline
		onlanguagechange onrejectionhandled onunhandledrejection close
		postMessage structuredClone addEventListener
		removeEventListener dispatchEvent console fetch atob btoa
		setTimeout setInterval clearTimeout clearInterval queueMicrotask
		reportError WebAssembly`.split(/\s+/)]);
	for (const k of getOwnPropertyNames(window))
		if (!some.has(k))
			delete window[k];
	class WorkerGlobalScope extends EventTarget {}
	class DedicatedWorkerGlobalScope extends WorkerGlobalScope {}
	give(WorkerGlobalScope, DedicatedWorkerGlobalScope);
	hidden(window, 'WorkerNavigator', Navigator);
	hidden(window, 'WorkerLocation', Location);
	hidden(window, 'importScripts', function importScripts(...urls) {
		for (const u of urls.map(x => $.join($.url(true), text(x)) ??
			fail('SyntaxError', `The URL '${x}' is invalid.`))) {
			const s = $.load(u);
			if (s === null)
				fail('NetworkError', `The script at '${u
					}' failed to load.`);
			$.run(s, u);
		}
	});
	delete window[Symbol.toStringTag];
	setPrototypeOf(window, DedicatedWorkerGlobalScope.prototype);
}

// ---- What the browser calls ----

const both = (at2, down, up, how) => {
	// To the element that's left, then to the new one
	const [now, was] = at2;
	for (const [el, other, over, enter] of [[was, now, down + 'out', down +
		'leave'], [now, was, down + 'over', down + 'enter']]) {
		if (!el)
			continue;
		const C = down === 'pointer' ? PointerEvent : MouseEvent;
		dispatch(el, new C(over, { ...how, bubbles: true, cancelable:
			true, composed: true, relatedTarget: other }), true,
			true);
		const chain = [];
		for (let n = el; n && !(other && n.contains(other)); n =
			n.parentElement)
			chain.push(n);
		if (el === now)
			chain.reverse();
		for (const n of chain)
			if (n[LISTEN]?.has(enter) || n.hasAttribute('on' +
				enter))
				dispatch(n, new C(enter, { ...how,
					relatedTarget: other }), true, true);
	}
};
// The ways to change what's in a field, as view.c has them
const input_types = ['insertText', 'insertLineBreak', 'deleteContentBackward',
	'deleteContentForward', 'deleteByCut', 'insertFromPaste',
	'deleteWordBackward', 'deleteWordForward'];
const pointer = { pointerId: 1, pointerType: 'mouse', isPrimary: true };
function fire(type, target, other, x, y, button, buttons, detail, m, key, code,
	dx, dy) {
	const held = { ctrlKey: !!(m & 2), shiftKey: !!(m & 1), altKey: !!(m &
		4), metaKey: !!(m & 8), view: window };
	const how = { bubbles: true, cancelable: true, composed: true };
	const mouse = { ...how, ...held, clientX: x, clientY: y, screenX: x,
		screenY: y, button, buttons, detail };
	const send = (e, to = target ?? document) => dispatch(to, e, true,
		true);
	switch (type) {
	case 'hover':
		both([target, other], 'pointer', '', { ...mouse, ...pointer });
		both([target, other], 'mouse', '', mouse);
		return true;
	case 'mousemove':
		send(new PointerEvent('pointermove', { ...mouse, ...pointer }));
		send(new MouseEvent(type, { ...mouse, movementX: dx,
			movementY: dy }));
		return !barMouse(type, target, x, y, button);
	case 'mousedown':
		overMouse(true, target, x, y);
		if (!send(new PointerEvent('pointerdown', { ...mouse,
			...pointer, pressure: 0.5 })))
			return true;
		return send(new MouseEvent(type, mouse)) && !barMouse(type,
			target, x, y, button);
	case 'mouseup':
		send(new PointerEvent('pointerup', { ...mouse, ...pointer }));
		overMouse(false, target, x, y);
		barMouse(type, target, x, y, button);
		return send(new MouseEvent(type, mouse));
	case 'click':
		lastDone = performance.now();
		soundGesture();
		return press(target ?? document.documentElement, new
			PointerEvent(type, { ...mouse, ...pointer }), true,
			true);
	case 'auxclick': case 'contextmenu':
		return send(new PointerEvent(type, { ...mouse, ...pointer }));
	case 'dblclick':
		return send(new MouseEvent(type, mouse));
	case 'wheel':
		return send(new WheelEvent(type, { ...mouse, deltaX: dx, deltaY:
			dy }));
	case 'keydown': case 'keyup': case 'keypress': {
		lastDone = performance.now();
		soundGesture();
		const c = key.length !== 1 ? key : /[a-z]/i.test(key) ? 'Key' +
			key.toUpperCase() : /\d/.test(key) ? 'Digit' + key :
			key === ' ' ? 'Space' : ({ '-': 'Minus', '=': 'Equal',
			',': 'Comma', '.': 'Period', '/': 'Slash', ';':
			'Semicolon', "'": 'Quote', '[': 'BracketLeft', ']':
			'BracketRight', '\\': 'Backslash', '`': 'Backquote' })[
			key] ?? '';
		if (type === 'keydown' && key === 'Escape' && full) {
			fullEnd();
			return false;
		}
		const press2 = type === 'keypress', char = key === 'Enter' ? 13
			: key.codePointAt(0);
		const ok = send(new KeyboardEvent(type, { ...how, ...held, key,
			code: c, keyCode: press2 ? char : code, charCode: press2
			? char : 0, repeat:
			detail > 0 }), target ?? document.body ?? document);
		if (ok && type === 'keydown' && key === 'Escape' &&
			overEscape())
			return false;
		return ok && !(type === 'keydown' && !(m & 14) && target &&
			barKey(target, key));
	}
	case 'beforeinput':
		return send(new InputEvent(type, { ...how, data: key ?? null,
			inputType: input_types[code] }));
	case 'input':
		return send(input_types[code] ? new InputEvent(type, { bubbles:
			true, composed: true, data: key ?? null, inputType:
			input_types[code] }) : new Event(type, { bubbles: true,
			composed: true }));
	case 'change': case 'select':
		return send(new Event(type, { bubbles: true }));
	case 'copy': case 'cut': {
		const d = new DataTransfer();
		if (send(new ClipboardEvent(type, { ...how, clipboardData: d }),
			target ?? document.body ?? document))
			return true;
		const s = d.getData('text/plain');
		if (s)
			$.copy(s);
		return false;
	}
	case 'paste': {
		const d = new DataTransfer(), host = hostOf(target);
		d.setData('text/plain', key);
		if (!send(new ClipboardEvent(type, { ...how, clipboardData: d }),
			target ?? document.body ?? document))
			return false;
		if (host)
			insert(host, 'insertFromPaste', null, { dataTransfer: d });
		return !host;
	}
	case 'edit':
		return edits(target, key, m);
	case 'place':
		places(target, x, y, m, detail);
		return true;
	case 'stretch': {
		const [a, i] = $.chosen(), to = $.spot(x, y, target);
		if (a && to)
			$.choose(a, i, ...to);
		return true;
	}
	case 'selectionchange':
		return dispatch(document, new Event(type), true, true);
	case 'focus': case 'blur': {
		if (type === 'focus' && target && hostOf(target) === target &&
			!target.contains($.chosen()[2] ?? null)) {
			const p = placeAt(partsOf(target), [0, 0]);
			$.choose(...p, ...p);
		}
		const r = { composed: true, relatedTarget: other, view: window };
		send(new FocusEvent(type, r));
		return send(new FocusEvent(type === 'focus' ? 'focusin' :
			'focusout', { ...r, bubbles: true }));
	}
	case 'submit':
		submit(target, other);
		return true;
	case 'scroll':
		if (target)
			send(new Event(type));
		else {
			dispatch(document, new Event(type, { bubbles: true }),
				true, true);
			dispatch(viewport, new Event(type), true);
		}
		return true;
	case 'beforeprint': case 'afterprint':
		return dispatch(window, new Event(type), true, true);
	case 'resize':
		dispatch(viewport, new Event(type), true);
		return dispatch(window, new UIEvent(type, { view: window }),
			true, true);
	case 'DOMContentLoaded':
		came.domInteractive = came.domContentLoadedEventStart =
			performance.now();
		dispatch(document, new Event('readystatechange'), true, true);
		dispatch(document, new Event(type, { bubbles: true }), true,
			true);
		came.domContentLoadedEventEnd = performance.now();
		return;
	case 'load':
		if (target)
			return send(new Event(type));
		came.domComplete = came.loadEventStart = performance.now();
		dispatch(document, new Event('readystatechange'), true, true);
		dispatch(window, new Event(type), true, true);
		came.loadEventEnd = came.duration = performance.now();
		return dispatch(window, new PageTransitionEvent('pageshow'),
			true, true);
	case 'toggle':
		return send(new ToggleEvent(type, { newState: target.open ?
			'open' : 'closed' }));
	case 'transitionend': case 'transitionstart': case 'transitionrun':
	case 'transitioncancel':
		return send(new TransitionEvent(type, { bubbles: true,
			propertyName: key, elapsedTime: detail / 1000 }));
	case 'animationend': case 'animationstart': case 'animationiteration':
	case 'animationcancel':
		if (code) {
			playing.get(code)?._end();
			return true;
		}
		return send(new AnimationEvent(type, { bubbles: true,
			animationName: key, elapsedTime: detail / 1000 }));
	default:
		return send(new Event(type, { cancelable: true }));
	}
}
// Shadow trees that the page came with
if (!working) {
	const all = $.shadows();
	for (let i = 0; i < all.length; i += 2) {
		hidden(all[i], CUSTOM, { mode: all[i + 1], declared: true });
		shadows.add(all[i]);
	}
}

return {
	fire, tick, error: report, laid, told,
	dom_error: (why2, name2) => new DOMException(why2, name2),
	rejected(p) {
		let e;
		then.call(p, nothing, x => { e = x; });
		soon(() => {
			if (dispatch(window, new PromiseRejectionEvent(
				'unhandledrejection', { cancelable: true,
				promise: p, reason: e }), true))
				$.log(2, 'Uncaught (in promise) ' + show(e));
		});
	},
	mutated,
	connected(all) {
		for (const el of all) {
			const def = registry.get(el.localName);
			if (def && !el[CUSTOM])
				upgrade(el, def);
			if (el.isConnected)
				react(el, 'connectedCallback');
		}
	},
	disconnected(all) {
		for (const el of all)
			react(el, 'disconnectedCallback');
	},
	attribute(el, k, was, now) {
		if (el[CUSTOM]?.def?.observed?.includes(k))
			react(el, 'attributeChangedCallback', k, was, now,
				null);
	},
	create(el) {
		const def = registry.get(el.localName);
		if (def && !el[CUSTOM])
			upgrade(el, def);
		return el;
	},
	fetched,
	flowed,
	played,
	// A film's element is new here, has gone (''), or is different.
	filmed(el, k, v) {
		k === undefined ? mediaIn(el) : k === '' ? mediaOut(el) :
			mediaAttr(el, k, v);
	},
	sounded: (...a) => soundNews(...a),
	refused(el, rule, blocked, originalPolicy, only, sample) {
		const e = new SecurityPolicyViolationEvent(
			'securitypolicyviolation', { bubbles: true, composed:
			true, documentURI: $.url(false), referrer: working ? ''
			: document.referrer, blockedURI: blocked,
			violatedDirective: rule, effectiveDirective: rule,
			originalPolicy, disposition: only ? 'report' :
			'enforce', statusCode: 200, sample });
		dispatch(el?.isConnected ? el : working ? window : document, e,
			true);
	},
	popped(state, was) {
		const now = $.url(false);
		let v = null;
		if (state)
			v = history.state;
		dispatch(window, new PopStateEvent('popstate', { state: v }),
			true, true);
		const hash = s => (s ?? '').replace(/^[^#]*/, '');
		if (was === null || (was.replace(/#.*/s, '') === now.replace(
			/#.*/s, '') && hash(was) !== hash(now)))
			dispatch(window, new HashChangeEvent('hashchange', {
				oldURL: was ?? now, newURL: now }), true, true);
	},
	stored(key, oldValue, newValue) {
		dispatch(window, new StorageEvent('storage', { key, oldValue,
			newValue, url: location.href, storageArea:
			window.localStorage }), true);
	},
	media() {
		for (let i = queries.length - 1; i >= 0; i--) {
			const m = queries[i].deref();
			if (m)
				checkMedia(m);
			else
				queries.splice(i, 1);
		}
	},
	handler(el, k) {
		// onclick="..." is another one now.
		const type = k.slice(2), o = el === document.body &&
			toWindow.includes(type) ? window : el;
		const l = o[ON]?.get(type);
		if (l)
			l.text = null;
	},
	slots(n) {
		const r = n instanceof ShadowRoot ? n : shadowOf(n);
		if (r)
			for (const s of r.querySelectorAll('slot'))
				if (s[LISTEN]?.has('slotchange') || s.name ===
					'')
					soon(() => dispatch(s, new Event(
						'slotchange', { bubbles: true
						}), true));
	},
};
})
