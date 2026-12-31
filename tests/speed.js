// SPDX-License-Identifier: 0BSD
// How long things take, in ms: tests/js tests/speed.js
// Each one says what it came to, so that a wrong answer is seen, too.
'use strict';
const now = () => $262.clock();
const all = {
	calls() {
		const fib = n => n < 2 ? n : fib(n - 1) + fib(n - 2);
		return fib(27);
	},
	sieve() {
		let sum = 0;
		for (let k = 0; k < 4; k++) {
			const a = new Array(100001).fill(true);
			for (let i = 2; i * i <= 100000; i++)
				if (a[i])
					for (let j = i * i; j <= 100000; j += i)
						a[j] = false;
			for (let i = 2; i <= 100000; i++)
				if (a[i])
					sum += i;
		}
		return sum;
	},
	mandelbrot() {
		let inside = 0;
		for (let y = 0; y < 120; y++)
			for (let x = 0; x < 120; x++) {
				const cr = x / 60 - 1.5, ci = y / 60 - 1;
				let r = 0, i = 0, n = 0;
				while (n < 100 && r * r + i * i < 4) {
					const t = r * r - i * i + cr;
					i = 2 * r * i + ci;
					r = t;
					n++;
				}
				if (n === 100)
					inside++;
			}
		return inside;
	},
	matrix() {
		const n = 70, a = new Float64Array(n * n), b = new Float64Array(n *
			n), c = new Float64Array(n * n);
		for (let i = 0; i < n * n; i++) {
			a[i] = i % 7;
			b[i] = i % 5;
		}
		for (let i = 0; i < n; i++)
			for (let j = 0; j < n; j++) {
				let s = 0;
				for (let k = 0; k < n; k++)
					s += a[i * n + k] * b[k * n + j];
				c[i * n + j] = s;
			}
		return c.reduce((x, y) => x + y, 0);
	},
	bodies() {
		class Body {
			constructor(x, y, vx, vy, m) {
				this.x = x; this.y = y;
				this.vx = vx; this.vy = vy; this.m = m;
			}
			step(dt) {
				this.x += this.vx * dt;
				this.y += this.vy * dt;
			}
		}
		const l = [];
		for (let i = 0; i < 8; i++)
			l.push(new Body(i * 3 % 7, i * 5 % 11, i % 3 - 1, i % 2,
				1 + i % 4));
		for (let t = 0; t < 1500; t++) {
			for (let i = 0; i < l.length; i++) {
				const a = l[i];
				for (let j = i + 1; j < l.length; j++) {
					const b = l[j], dx = a.x - b.x, dy = a.y -
						b.y, d = dx * dx + dy * dy + 1,
						f = 0.01 / (d * Math.sqrt(d));
					a.vx -= dx * b.m * f;
					a.vy -= dy * b.m * f;
					b.vx += dx * a.m * f;
					b.vy += dy * a.m * f;
				}
			}
			for (const b of l)
				b.step(0.01);
		}
		return Math.round(l.reduce((s, b) => s + b.x + b.y, 0) * 1000);
	},
	objects() {
		let list = null, sum = 0;
		for (let i = 0; i < 60000; i++)
			list = { value: i, next: list, tag: 'n' };
		for (let k = 0; k < 6; k++)
			for (let n = list; n !== null; n = n.next)
				sum += n.value;
		return sum;
	},
	closures() {
		const counter = () => { let n = 0; return () => ++n; };
		let s = 0;
		for (let i = 0; i < 300; i++) {
			const c = counter();
			for (let k = 0; k < 300; k++)
				s += c();
		}
		return s;
	},
	lists() {
		let s = 0;
		const a = Array.from({ length: 2000 }, (_, i) => i);
		for (let k = 0; k < 15; k++)
			s += a.map(x => x * 2).filter(x => x % 3 === 0)
				.reduce((x, y) => x + y, 0);
		return s;
	},
	sorting() {
		let x = 1;
		const a = [];
		for (let i = 0; i < 12000; i++)
			a.push(x = x * 16807 % 2147483647);
		a.sort((p, q) => p - q);
		return a[5000];
	},
	hash() {
		const s = 'the quick brown fox jumps over the lazy dog';
		let h = 0;
		for (let k = 0; k < 2500; k++)
			for (let i = 0; i < s.length; i++)
				h = Math.imul(h ^ s.charCodeAt(i), 16777619) >>> 0;
		return h;
	},
	bits() {
		const t = new Uint32Array(256), d = new Uint8Array(100000);
		for (let i = 0; i < 256; i++) {
			let c = i;
			for (let k = 0; k < 8; k++)
				c = c & 1 ? 0xedb88320 ^ c >>> 1 : c >>> 1;
			t[i] = c;
		}
		for (let i = 0; i < d.length; i++)
			d[i] = i * 7;
		let c = 0xffffffff;
		for (let i = 0; i < d.length; i++)
			c = t[(c ^ d[i]) & 255] ^ c >>> 8;
		return (c ^ 0xffffffff) >>> 0;
	},
	text() {
		let s = '', n = 0;
		for (let i = 0; i < 30000; i++)
			s += String.fromCharCode(97 + i % 26);
		for (const c of s)
			if (c === 'e')
				n++;
		return n + s.split('a').length;
	},
	words() {
		const w = 'a man a plan a canal panama and a cat'.split(' '), m =
			new Map(), o = {};
		for (let i = 0; i < 30000; i++) {
			const k = w[i % w.length];
			m.set(k, (m.get(k) ?? 0) + 1);
			o[k] = (o[k] || 0) + 1;
		}
		return m.get('a') + o.cat;
	},
	tree() {
		const make = d => d === 0 ? { l: null, r: null } : { l: make(d - 1),
			r: make(d - 1) };
		const count = t => t.l === null ? 1 : 1 + count(t.l) + count(t.r);
		return count(make(14));
	},
	switches() {
		let s = 0;
		for (let i = 0; i < 150000; i++)
			switch (i % 5) {
			case 0: s += 1; break;
			case 1: s ^= i; break;
			case 2: s -= 3; break;
			case 3: s = s & 0xffff; break;
			default: s++;
			}
		return s;
	},
};
let total = 0;
for (const [name, f] of Object.entries(all)) {
	let best = Infinity, r;
	for (let i = 0; i < 5; i++) {
		const t = now();
		r = f();
		best = Math.min(best, now() - t);
	}
	total += best;
	print(name.padEnd(12) + best.toFixed(1).padStart(8) + '  ' + r);
}
print('all'.padEnd(12) + total.toFixed(1).padStart(8));
