// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 The Tropo Authors
// The editor's link through the page's host (window.RFOUNDRY_HOST_LINK, app.js hostLink): connect() takes the host's
// stream as a programming cable's and asks for no port; without a host link nothing changes.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";

const app = readFileSync(new URL("../static/js/editor/app.js", import.meta.url), "utf8");
const connect = app.slice(app.indexOf("async function connect()"), app.indexOf("// The radio as radios.json has it"));

function run(globals) {
	const made = [];
	class CpsSerial {
		constructor(stream, opts) {
			this.stream = stream;
			this.opts = opts;
			made.push(this);
		}

		async identify() { return { radio: { id: "testradio" }, probe: { board: "Test radio" } }; }

		async close() {}
	}
	const ctx = {
		S: { conn: null, radios: [] }, CpsSerial, made, diag: { note() {} }, sizedRadio: () => ({}),
		serialSupported: () => false, TransportError: class extends Error {}, ...globals,
	};
	runInNewContext(connect + "result = connect();", ctx);
	return ctx;
}

test("a host link is the editor's stream, as a programming cable's, with no port to choose", async () => {
	const stream = { buf: new Uint8Array(0) };
	let opened = 0;
	const ctx = run({ RFOUNDRY_HOST_LINK: { name: "Tropo Pi", open: async () => { opened++; return stream; } } });
	const conn = await ctx.result;
	assert.equal(opened, 1);
	assert.equal(ctx.made.length, 1);
	assert.equal(ctx.made[0].stream, stream);
	assert.equal(ctx.made[0].opts.cable, true);
	assert.equal(conn.cable, true);
	assert.equal(ctx.S.conn, conn);
});

test("without a host link a browser without serial still can't connect", async () => {
	await assert.rejects(run({}).result);
});

test("a host link without open() is no host link", async () => {
	await assert.rejects(run({ RFOUNDRY_HOST_LINK: { name: "not one" } }).result);
});
