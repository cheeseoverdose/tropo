// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The contour map loader's page (page.html, built into one file by build.py): the height map, the radio over Web
// Serial, the write and its progress. loader.js does the work; this file only shows it.

import { checkFile, blocksOf, TopoRadio, TopoError, FastError, BLOCK } from "./loader.js";
import { SerialStream, CableError, LinkError, RFOUNDRY_USB, CABLES, serialApi, serialSupported, browserErrorKey } from "../../site/static/js/flasher/link.js";
import { note, error as logError, trail } from "../../site/static/js/diag.js";
import { sleep } from "../../site/static/js/flasher/bytes.js";

const $ = (id) => document.getElementById(id);
const fmt = (n) => n.toLocaleString("en-NZ");
const mb = (n) => `${(n / 1e6).toFixed(2)} MB`;
// Seconds a block takes on a programming cable at 115200 baud (its 4 KB and the framing, the round trips, the flash
// write), and over a radio's own USB port
const SECONDS_PER_BLOCK = { cable: 0.8, usb: 0.2 };
// Automatic tries after a write that failed on the way (a lost answer, a session the radio ended): each goes on from
// the blocks already written
const RETRIES = 3;

const S = {
	map: null,		// {data, info, name, label, embedded}
	port: null,
	cable: true,
	radio: null,		// TopoRadio
	info: null,		// what open() said
	blocks: null,		// the map's blocks at this radio's place
	differ: null,		// addresses of the blocks the radio doesn't hold
	db: undefined,		// the radio's DMR ID database (null: none; undefined: not known)
	busy: false,
	stop: null,		// AbortController of a write
	wake: null,		// the screen wake lock while writing
};

// --- What the page says

function say(id, html, kind = "") {
	const el = $(id);
	el.className = `msg ${kind}`.trim();
	el.innerHTML = html;
	el.hidden = !html;
}

const esc = (s) => String(s).replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`);

function minutes(seconds) {
	if (seconds < 90) return "about a minute";
	return `about ${Math.round(seconds / 60)} minutes`;
}

function clock(seconds) {
	const s = Math.max(0, Math.round(seconds));
	return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`;
}

// What to do about an error, in words, then the browser's or radio's own after it
function explain(e) {
	if (e instanceof TopoError) {
		const p = e.params || {};
		switch (e.code) {
		case "no_answer": return S.cable
			? "The radio did not answer through the programming cable. Push the plug fully into the radio's jack, turn the radio on, and check that the cable's port was chosen."
			: "The radio did not answer. Check that it is on and that the right port was chosen.";
		case "not_rfoundry": return "Something answered on this port, but not the radio's firmware. Check that the radio runs Tropo and that the cable's port was chosen.";
		case "no_fast": return `This radio's firmware (${esc(p.board || "?")}) can't take a height map: install the Tropo firmware with contour lines first.`;
		case "no_room": return "This radio's firmware has no room for a height map.";
		case "stopped": return "Stopped.";
		default: return esc(e.message);
		}
	}
	if (e instanceof CableError) return "The cable took no data. Unplug it from the computer and plug it in again, then connect again.";
	if (e instanceof FastError) {
		if (e.status === "no answer") return "The radio stopped answering. Check the cable and that the radio is on, then press the button again: the write goes on from where it stopped.";
		if (e.reason === 2) return "The radio isn't prepared to store data yet. Write a codeplug to it once with the RadioFoundry codeplug editor (it offers to prepare the radio), then try again.";
		return `The radio refused the write (${esc(e.message)}). Press the button again to go on from where it stopped.`;
	}
	if (e instanceof LinkError) return "The radio stopped answering. Check the cable and that the radio is on, then connect again.";
	const key = browserErrorKey(e);
	const words = {
		"flash.err.no_device": "No port was chosen. Try again and choose the programming cable's port. If it isn't listed, check the cable is plugged into the computer, or use \"My cable isn't listed\".",
		"flash.err.disconnected": "The cable was disconnected. Plug it in again, then connect again.",
		"flash.err.connection_lost": "The connection to the radio was lost. Check the cable and that the radio is on, then connect again.",
		"flash.err.port_open": "The cable's port is already open, in another tab or another program. Close it and try again.",
		"flash.err.port_busy": "The cable's port is in use. Close any other program that uses it (the radio's programming software, qdmr, the web installer), then try again.",
		"flash.err.gesture": "The browser shows its list of ports only right after a click. Click the button again.",
		"flash.err.not_allowed": "The browser did not allow access to the port. Click the button again.",
		"flash.err.usb_busy": "The cable is in use or not permitted. Close any other program that uses it, then try again.",
	}[key];
	return `${words || "Something went wrong."} <span class="raw">(${esc(e?.message || e)})</span>`;
}

function fail(stage, e, where = "radio-msg") {
	logError(stage, e);
	if (e?.name === "NotFoundError" && /no port selected/i.test(e.message)) {
		say(where, "No port was chosen.", "warn");
		return;
	}
	say(where, explain(e), "bad");
}

// --- The map file

function base64(s) {
	const bin = atob(s.replace(/\s+/g, ""));
	const out = new Uint8Array(bin.length);
	for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
	return out;
}

function useMap(data, name, label, embedded) {
	let info;
	try {
		info = checkFile(data);
	} catch (e) {
		const why = {
			not_topo: "isn't a height map file",
			version: `is a height map of another version (${e.params?.version}) than this page loads`,
			short: "was cut short: download it again",
			damaged: "is damaged: download it again",
			mark: "is damaged: download it again",
		}[e.code] || esc(e.message);
		say("map-msg", `${esc(name)} ${why}.`, "bad");
		return false;
	}
	S.map = { data, info, name, label, embedded };
	note("map", { name, bytes: data.length, blocks: info.blocks });
	$("map-name").textContent = label || name;
	$("map-size").textContent = `${mb(data.length)} · ${fmt(info.blocks)} blocks of 4 KB · checked`;
	say("map-msg", "");
	S.blocks = null;
	S.differ = null;
	if (S.radio) inspect();
	render();
	return true;
}

async function pickMap(file) {
	const data = new Uint8Array(await file.arrayBuffer());
	useMap(data, file.name, "", false);
}

// --- The radio

async function connect(all) {
	if (S.busy) return;
	if (!serialSupported()) {
		say("radio-msg", "This browser can't reach serial ports. Open this page in Chrome or Edge on a computer.", "bad");
		return;
	}
	let port;
	try {
		port = await serialApi().requestPort(all ? {} : { filters: [RFOUNDRY_USB, ...CABLES] });
	} catch (e) {
		if (e?.name === "NotFoundError") {
			say("radio-msg", all ? "No port was chosen." : "No port was chosen. If the cable isn't listed, use \"My cable isn't listed\" to see every serial port.", "warn");
			return;
		}
		fail("choose port", e);
		return;
	}
	await disconnect();
	const info = port.getInfo?.() || {};
	S.cable = !(info.usbVendorId === RFOUNDRY_USB.usbVendorId && info.usbProductId === RFOUNDRY_USB.usbProductId);
	note("port chosen", { cable: S.cable, ...info });
	S.busy = true;
	render();
	say("radio-msg", "Connecting…");
	try {
		const stream = await SerialStream.open(port);
		S.port = port;
		S.radio = new TopoRadio(stream, { timeout: S.cable ? 8000 : 2000 });
		S.info = await S.radio.open();
		note("radio", { board: S.info.board, git: S.info.git, start: S.info.start, room: S.info.room });
	} catch (e) {
		await disconnect();
		S.busy = false;
		render();
		fail("connect", e);
		return;
	}
	S.busy = false;
	await inspect();
}

async function disconnect() {
	const r = S.radio;
	S.radio = null;
	S.info = null;
	S.blocks = null;
	S.differ = null;
	S.db = undefined;
	if (r) await r.close();
}

// What the radio holds: the map's blocks against the file, and its ID database
async function inspect() {
	if (!S.radio || !S.map) {
		say("radio-msg", S.radio ? "Connected. Choose the map file above." : "");
		render();
		return;
	}
	S.busy = true;
	render();
	say("radio-msg", "Looking at what the radio holds…");
	try {
		if (S.map.data.length > S.info.room) {
			S.blocks = null;
			say("radio-msg", `The map is ${mb(S.map.data.length)}, and this radio has room for ${mb(S.info.room)}.`, "bad");
			return;
		}
		S.blocks = blocksOf(S.map.data, S.info.start);
		S.differ = await S.radio.differ(S.blocks);
		S.db = await S.radio.database().catch(() => undefined);
		note("radio holds", { differ: S.differ.length, db: S.db });
		say("radio-msg", "");
	} catch (e) {
		fail("inspect", e);
		if (S.radio?.stream?.lost) await disconnect();
	} finally {
		S.busy = false;
		render();
	}
}

// --- Writing

async function holdScreen() {
	if (!S.stop || S.wake || document.visibilityState !== "visible") return;
	try {
		S.wake = await navigator.wakeLock?.request("screen");
		S.wake?.addEventListener("release", () => { S.wake = null; });
	} catch {
		// refused (battery saver): the note on the page still asks for the tab to stay open
	}
}

function transient(e) {
	return e instanceof FastError && (e.status === "no answer" || [6, 7, 8].includes(e.reason));
}

async function load() {
	if (S.busy || !S.radio || !S.blocks) return;
	S.busy = true;
	S.stop = new AbortController();
	holdScreen();
	render();
	say("load-msg", "");
	const bar = $("bar"), line = $("progress-line");
	$("progress").hidden = false;
	const t0 = Date.now();
	let first = 0, firstAt = 0;
	const progress = (done, total) => {
		if (!firstAt) {
			first = done;
			firstAt = Date.now();
		}
		bar.max = total;
		bar.value = done;
		const rate = done > first ? (Date.now() - firstAt) / 1000 / (done - first) : SECONDS_PER_BLOCK[S.cable ? "cable" : "usb"];
		line.textContent = `Block ${fmt(done)} of ${fmt(total)} · ${clock((total - done) * rate)} left`;
	};
	line.textContent = "Starting…";
	bar.removeAttribute("value");
	let written = 0;
	try {
		for (let tries = 0; ; tries++) {
			try {
				written = await S.radio.put(S.blocks, { progress, signal: S.stop.signal });
				break;
			} catch (e) {
				if (!transient(e) || tries >= RETRIES || S.stop.signal.aborted) throw e;
				logError("write (going on)", e);
				line.textContent = "The radio missed a step: going on from where it stopped…";
				await sleep(1500);
				firstAt = 0;
			}
		}
		line.textContent = "Checking every block on the radio…";
		S.differ = await S.radio.differ(S.blocks);
		if (S.differ.length) {
			say("load-msg", `${fmt(S.differ.length)} blocks on the radio aren't the map's after the write. Press the button again to write them.`, "bad");
			return;
		}
		const took = clock((Date.now() - t0) / 1000);
		note("written", { blocks: written, seconds: Math.round((Date.now() - t0) / 1000) });
		const off = S.db && !S.db.fits ? ` The radio's DMR ID database (${fmt(S.db.count)} callsigns) is off while the map is there. One of up to about 17,000 callsigns fits beside the map; a larger one written later takes the map's place.` : "";
		say("load-msg", `${written ? `Done in ${took}: the` : "The"} radio holds the map, checked block by block. Contour lines show on Navigation's Map page at the 5 km scale and closer.${off}`, "good");
	} catch (e) {
		if (e instanceof TopoError && e.code === "stopped") {
			say("load-msg", "Stopped. The radio holds no map until the write finishes: press the button again to go on from where it stopped.", "warn");
		} else {
			fail("write", e, "load-msg");
		}
		S.differ = null;
		if (S.radio?.stream?.lost) await disconnect();
		else if (S.radio) S.differ = await S.radio.differ(S.blocks).catch(() => null);
	} finally {
		$("progress").hidden = true;
		S.stop = null;
		S.wake?.release().catch(() => {});
		S.wake = null;
		S.busy = false;
		render();
	}
}

async function erase() {
	if (S.busy || !S.radio) return;
	$("erase-ask").hidden = true;
	S.busy = true;
	render();
	say("load-msg", "Removing the map…");
	try {
		const had = await S.radio.erase();
		// a database that needed the map's room is used again, but the map wrote over its second part
		const db = had && S.db && !S.db.fits ? " Write the DMR ID database to the radio again: the map took the room of its second part." : "";
		say("load-msg", had ? `The radio holds no height map now. Its contour lines are gone; load the map again to bring them back.${db}` : "The radio held no height map: nothing to remove.", had ? "good" : "");
	} catch (e) {
		fail("erase", e, "load-msg");
	} finally {
		S.busy = false;
	}
	await inspect();
}

// --- The page's state shown

function render() {
	const m = S.map, r = S.info, total = S.blocks?.size || 0, d = S.differ;
	$("connect").disabled = S.busy;
	$("connect").textContent = r ? "Connect again" : "Connect to the radio";
	$("connect").classList.toggle("go", !r);
	$("connect-any").disabled = S.busy;
	$("map-file").disabled = S.busy;
	$("radio-board").textContent = r ? `${r.board}${r.release ? ` ${r.release}` : ""}${r.git ? ` · firmware ${r.git}` : ""}` : "Not connected";
	$("radio-state").hidden = !r;
	let holds = "—";
	if (r && d) {
		// without the header's block the radio finds no map, however many of the others are there
		holds = !d.length ? "This map, complete" : d.length === total ? "No map, or another one"
			: d.includes(r.start) ? `None it can use yet: ${fmt(total - d.length)} of ${fmt(total)} blocks are there`
			: `This map, but ${fmt(d.length)} of its blocks differ`;
	}
	$("radio-map").textContent = holds;
	let db = "—";
	if (r && S.db === null) db = "None";
	else if (r && S.db) db = S.db.fits ? `${fmt(S.db.count)} callsigns, fits beside the map` : `${fmt(S.db.count)} callsigns: too big to use beside the map`;
	$("radio-db").textContent = db;
	$("db-warn").hidden = !(r && S.db && !S.db.fits && d?.length);
	const n = d?.length || 0;
	const go = $("load");
	go.disabled = S.busy || !r || !S.blocks || !d || !n || !m;
	const secs = n * SECONDS_PER_BLOCK[S.cable ? "cable" : "usb"];
	go.textContent = S.stop ? "Loading…" : !r || !d ? "Load the map" : !n ? "The radio holds the map"
		: n === total ? `Load the map · ${minutes(secs)}` : `Finish loading · ${minutes(secs)}`;
	$("stop").hidden = !S.stop;
	$("erase").disabled = S.busy || !r;
	if (!r) $("erase-ask").hidden = true;
}

// --- Wiring

{
	const el = $("topo-map");
	const b64 = el?.textContent.trim();
	if (b64) {
		try {
			useMap(base64(b64), el.dataset.name || "map.topo", el.dataset.label || "", true);
		} catch (e) {
			logError("embedded map", e);
			say("map-msg", "The map in this page couldn't be read: choose the map file below.", "bad");
		}
	}
	if (!S.map) {
		$("map-name").textContent = "No map chosen";
		$("map-size").textContent = "Choose the height map file (north-island.topo).";
	}
	$("map-file").addEventListener("change", (ev) => {
		const f = ev.target.files?.[0];
		if (f) pickMap(f).catch((e) => fail("read map", e, "map-msg"));
	});
	$("connect").addEventListener("click", () => connect(false).catch((e) => fail("connect", e)));
	$("connect-any").addEventListener("click", () => connect(true).catch((e) => fail("connect", e)));
	$("load").addEventListener("click", () => load());
	$("stop").addEventListener("click", () => S.stop?.abort());
	$("erase").addEventListener("click", () => { $("erase-ask").hidden = false; });
	$("erase-no").addEventListener("click", () => { $("erase-ask").hidden = true; });
	$("erase-yes").addEventListener("click", () => erase());
	$("details").addEventListener("toggle", () => {
		if ($("details").open) $("log").textContent = trail(200).join("\n") || "Nothing yet.";
	});
	$("copy-log").addEventListener("click", async () => {
		try {
			await navigator.clipboard.writeText(trail(200).join("\n"));
			$("copy-log").textContent = "Copied";
		} catch {
			$("copy-log").textContent = "Couldn't copy";
		}
		setTimeout(() => { $("copy-log").textContent = "Copy"; }, 2000);
	});
	document.addEventListener("visibilitychange", holdScreen);
	window.addEventListener("beforeunload", (ev) => {
		if (!S.stop) return;
		ev.preventDefault();
		ev.returnValue = "";
	});
	serialApi()?.addEventListener?.("disconnect", (ev) => {
		if (S.port && ev.target === S.port && !S.stop) {
			note("port disconnected");
			disconnect().catch(() => {});	// the page forgets the radio at once; the port closes after
			S.port = null;
			render();
			say("radio-msg", "The cable was unplugged.", "warn");
		}
	});
	if (!serialSupported()) say("radio-msg", "This browser can't reach serial ports. Open this page in Chrome or Edge on a computer.", "bad");
	render();
	note("page", { blockSize: BLOCK, embedded: !!S.map?.embedded });
}
