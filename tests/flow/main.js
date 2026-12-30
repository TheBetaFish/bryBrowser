// SPDX-License-Identifier: 0BSD
// Answers that come bit by bit, and streams. tests/net.sh looks at the end.
'use strict';
let tried = 0, bad = 0;
const say = s => o.append(s + '\n');
function is(what, got, want) {
	tried++;
	got = JSON.stringify(got);
	want = JSON.stringify(want);
	if (got !== want) {
		bad++;
		say(`not ok: ${what}: ${got}, wanted ${want}`);
	}
}
const wait = ms => new Promise(f => setTimeout(f, ms));
const fails = async p => {
	try {
		await p;
		return 'no';
	} catch (e) {
		return e?.name ?? e;
	}
};
const far = `http://localhost:${location.port}/flow/say`;
const all = async s => {
	const out = [];
	for await (const v of s)
		out.push(v);
	return out;
};

const tests = {
	async fetch() {
		for (const how of ['', '?gzip']) {
			const r = await fetch('say' + how), begun = performance
				.now(), read = r.body.getReader(), parts = [];
			const d = new TextDecoder();
			is('status', [r.status, r.url.endsWith('say' + how),
				r.bodyUsed], [200, true, false]);
			for (;;) {
				const { value, done } = await read.read();
				if (done)
					break;
				parts.push(d.decode(value, { stream: true }));
			}
			is('parts' + how, parts, ['one ', '', '€ two ',
				'three']);
			is('it took its time', performance.now() - begun > 350,
				true);
		}
		is('text()', await (await fetch('say')).text(), 'one € two three');
		const r = await fetch('say?gzip'), c = r.clone();
		is('clone', await Promise.all([r.text(), c.text()]), [
			'one € two three', 'one € two three']);
		is('twice', await fails(r.text()), 'TypeError');
		is('through', (await all((await fetch('say')).body.pipeThrough(
			new TextDecoderStream()))).join('|'),
			'one |€ two |three');
	},
	async ends() {
		is('broken', await fails((await fetch('say?broken')).text()),
			'TypeError');
		is('broken', await fails((await fetch('say?broken-gzip'))
			.text()), 'TypeError');
		is('not allowed', await fails(fetch(far)), 'TypeError');
		is('allowed', await (await fetch(far + '?far')).text(),
			'one € two three');
		const a = new AbortController(), r = await fetch('say?long', {
			signal: a.signal }), read = r.body.getReader();
		await read.read();
		setTimeout(() => a.abort(), 50);
		is('abort', await fails(read.read()), 'AbortError');
		const x = await fetch('say?long');
		await x.body.cancel();
		is('cancel', (await x.body.getReader().read()).done, true);
	},
	// More than what's kept for somebody who doesn't read
	async much() {
		const r = await fetch('say?much-gzip');
		await wait(300);
		let n = 0, right = true;
		for await (const v of r.body)
			n += v.length;
		is('much', n, 300 * 65536);
		const s = await (await fetch('say?much')).text();
		for (let i = 0; i < 300; i++)
			right &&= s.startsWith(`${i}`.padStart(7, 0), i * 65536);
		is('in order', [right, s.length], [true, 300 * 65536]);
	},
	// More at once than there are threads
	async many() {
		const a = new AbortController(), long = await Promise.all(Array(
			20).fill().map((x, i) => fetch('say?long' + i, {
			signal: a.signal })));
		const begun = performance.now();
		is('others', await (await fetch('say')).text(),
			'one € two three');
		is('in time', performance.now() - begun < 2000, true);
		is('all', long.every(r => r.ok), true);
		a.abort();
	},
	async xhr() {
		const x = new XMLHttpRequest(), seen = [];
		x.open('GET', 'say');
		x.onreadystatechange = () => seen.push(x.readyState);
		x.onprogress = e => seen.push(x.responseText);
		x.send();
		await new Promise(f => x.onloadend = f);
		is('xhr', [x.responseText, x.status], ['one € two three', 200]);
		is('xhr', [seen[0], seen.includes('one '), seen.at(-1)], [2, true,
			4]);
		x.open('GET', 'say?broken');
		x.send();
		is('xhr broken', await new Promise(f => {
			x.onerror = () => f('error');
			x.onload = () => f('load');
		}), 'error');
	},
	async events() {
		const e = new EventSource('say?events'), seen = [];
		e.onopen = () => seen.push('open ' + e.readyState);
		e.onmessage = m => {
			seen.push(m.data, m.lastEventId);
			if (m.data === 'last 8')
				e.close();
		};
		e.addEventListener('other', m => seen.push('other', m.data,
			m.origin === origin));
		e.onerror = () => seen.push('error ' + e.readyState);
		for (let i = 0; i < 100 && e.readyState !== 2; i++)
			await wait(50);
		is('events', seen, ['open 1', 'last none', '', 'other', 'a\nb',
			true, '€', '8', 'error 0', 'open 1', 'last 8', '8']);
		is('closed', e.readyState, EventSource.CLOSED);
		const n = new EventSource('say');
		await new Promise(f => n.onerror = f);
		is('not events', n.readyState, 2);
	},
	async streams() {
		let n = 0, gone;
		const s = new ReadableStream({ pull(c) { c.enqueue(n++); },
			cancel(why) { gone = why; } }, { highWaterMark: 3 });
		await wait(10);
		is('only what is wanted', n, 3);
		const r = s.getReader();
		is('locked', [s.locked, await fails(s.cancel())], [true,
			'TypeError']);
		is('read', await r.read(), { value: 0, done: false });
		r.cancel('enough');
		is('cancel', [gone, (await r.read()).done], ['enough', true]);
		const [a, b] = ReadableStream.from([1, 2, 3]).tee();
		is('tee', await Promise.all([all(a), all(b)]), [[1, 2, 3], [1, 2,
			3]]);
		const seen = [], t = new TransformStream({
			start(c) { c.enqueue('begin'); },
			async transform(v, c) { await wait(1); c.enqueue(v * 2); },
			flush(c) { c.enqueue('end'); } });
		await ReadableStream.from([1, 2, 3]).pipeThrough(t).pipeTo(
			new WritableStream({ write(v) { seen.push(v); },
			close() { seen.push('closed'); } }));
		is('pipe', seen, ['begin', 2, 4, 6, 'end', 'closed']);
		is('a mistake goes on', await fails(all(ReadableStream.from([1])
			.pipeThrough(new TransformStream({ transform() {
			throw new RangeError('no'); } })))), 'RangeError');
		is('and back', await fails(ReadableStream.from([1, 2]).pipeTo(
			new WritableStream({ write() { throw new RangeError('no');
			} }))), 'RangeError');
		const w = new WritableStream({ write: () => wait(5) }, {
			highWaterMark: 2 }).getWriter();
		is('room', w.desiredSize, 2);
		w.write(1);
		w.write(2);
		is('full', w.desiredSize, 0);
		await w.ready;
		is('room again', w.desiredSize, 1);
		await w.close();
		is('after the end', await fails(w.write(3)), 'TypeError');
		const y = new ReadableStream({ type: 'bytes', start(c) {
			c.enqueue(new Uint8Array([1, 2, 3])); c.close(); } })
			.getReader({ mode: 'byob' });
		is('byob', [[...(await y.read(new Uint8Array(2))).value],
			[...(await y.read(new Uint8Array(2))).value],
			(await y.read(new Uint8Array(2))).done], [[1, 2], [3],
			true]);
		const e = new ReadableStream({ start() { return Promise.reject(
			new RangeError('no')); } });
		is('start', await fails(e.getReader().closed), 'RangeError');
	},
};
(async () => {
	const some = decodeURIComponent(location.search.slice(1)).split(' ');
	await Promise.all(Object.keys(tests).filter(k => !some[0] || some
		.includes(k)).map(async k => {
		try {
			await tests[k]();
		} catch (e) {
			bad++;
			say(`not ok: ${k}: ${e?.stack ?? e}`);
		}
	}));
	say(`${tried} tried, ${bad} bad`);
})();
