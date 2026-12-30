// SPDX-License-Identifier: 0BSD
onmessage = async e => {
	if (e.data.size)
		postMessage(e.data.size.byteLength, [e.data.size]);
	else if (/^throw/.test(e.data.code))
		setTimeout(e.data.code, 0);
	else
		postMessage(await (0, eval)(e.data.code));
};
