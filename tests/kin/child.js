// SPDX-License-Identifier: 0BSD
// Does what the page around it says.
addEventListener('message', async e => {
	const { data, ports, source } = e;
	if (data?.port) {
		ports[0].onmessage = m => ports[0].postMessage(m.data);
		return;
	}
	if (typeof data?.code !== 'string')
		return;
	let v;
	try {
		v = await new Function('data', 'ports', `return ${data.code
			.trim()}`)(data, ports);
	} catch (x) {
		v = String(x);
	}
	source.postMessage({ id: data.id, v }, '*');
});
