// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arietta from a phone. This page asks the Arietta that serves it what plays and what is in
// the library, and tells it what to do; the music is played there. Nothing is fetched from
// anywhere else, and nothing that comes back is put into the page as markup: names of music
// are text.
"use strict";

const main = document.getElementById("main");
const tabs = document.getElementById("tabs");
const said = document.getElementById("said");
const where = document.getElementById("where");

let key = localStorage.getItem("arietta-key") || "";
let view = "now";            // which page is shown
let viewOf = null;           // what that page is about (an album's number ...)
let state = null;            // what Arietta last said plays
let stateAt = 0;             // when it said so, by this phone's clock
let holding = false;         // a slider is being moved: what Arietta says does not move it
let timer = 0;

// --- Small things -----------------------------------------------------------------------------

// An element: its kind, its classes, its text, what it holds.
function el(kind, classes, text, holds) {
  const e = document.createElement(kind);
  if (classes) e.className = classes;
  if (text !== undefined && text !== null) e.textContent = text;
  for (const child of holds || []) if (child) e.appendChild(child);
  return e;
}
function word(text, act, classes) {
  const b = el("button", "word" + (classes ? " " + classes : ""), text);
  b.addEventListener("click", act);
  return b;
}
function time(seconds) {
  if (!(seconds >= 0)) return "0:00";
  const s = Math.floor(seconds);
  const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, r = s % 60;
  return (h ? h + ":" + String(m).padStart(2, "0") : m) + ":" + String(r).padStart(2, "0");
}
function letters(name) {
  return (name || "").split(/\s+/).filter(w => w.length).slice(0, 2).map(w => w[0]).join("").toUpperCase();
}
// An album's picture, or its first letters where it has none.
function cover(album, title, has) {
  const box = el("div", "cover", has ? "" : letters(title));
  if (has && album) {
    const img = el("img");
    img.loading = "lazy";
    img.alt = "";
    img.src = "/cover/" + album + "?k=" + encodeURIComponent(key);
    img.addEventListener("error", () => { box.textContent = letters(title); });
    box.appendChild(img);
  }
  return box;
}
// The keys are drawn, not written: the signs for them among the letters come out as coloured
// pictures on phones.
const kShapes = {
  play: "M7 4 L21 12 L7 20 Z",
  pause: "M6 4 H10.5 V20 H6 Z M13.5 4 H18 V20 H13.5 Z",
  previous: "M5 5 H7.5 V19 H5 Z M20 5 L9 12 L20 19 Z",
  next: "M16.5 5 H19 V19 H16.5 Z M4 5 L15 12 L4 19 Z",
};
function shape(name) {
  const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
  svg.setAttribute("viewBox", "0 0 24 24");
  svg.setAttribute("class", "shape");
  const path = document.createElementNS("http://www.w3.org/2000/svg", "path");
  path.setAttribute("d", kShapes[name]);
  svg.appendChild(path);
  svg.dataset.shape = name;
  return svg;
}
function fill(range) {
  const span = range.max - range.min;
  range.style.setProperty("--done", (span > 0 ? (range.value - range.min) / span * 100 : 0) + "%");
}

// --- Talking to Arietta -----------------------------------------------------------------------

async function ask(path, body) {
  const options = { headers: { "X-Arietta-Key": key }, cache: "no-store" };
  if (body !== undefined) {
    options.method = "POST";
    options.body = JSON.stringify(body);
    options.headers["Content-Type"] = "application/json";
  }
  const answer = await fetch(path, options);
  if (answer.status === 401 && path !== "/api/pair") {
    // Not let in (any more): the key is of no use.
    key = "";
    localStorage.removeItem("arietta-key");
    show("pair");
    throw new Error("not let in");
  }
  const data = await answer.json().catch(() => ({}));
  if (!answer.ok && path !== "/api/pair") throw new Error(data.error || "Arietta said no");
  data.status = answer.status;
  return data;
}
function tell(what, more) {
  return ask("/api/do", Object.assign({ do: what }, more || {})).then(() => look()).catch(() => {});
}

// What plays, asked once a second while the page is looked at.
async function look() {
  if (!key) return;
  try {
    state = await ask("/api/state");
    stateAt = Date.now();
    where.textContent = state.output ? state.output.name : "";
    said.hidden = !state.message;
    said.textContent = state.message || "";
    if (view === "now") drawNow();
    else if (view === "queue" && state.queueChanges !== queueSeen) show("queue");
  } catch (e) {
    if (key) where.textContent = "Arietta does not answer";
  }
}
function watch() {
  clearInterval(timer);
  timer = setInterval(() => { if (document.visibilityState === "visible") look(); }, 1000);
}
document.addEventListener("visibilitychange", () => { if (document.visibilityState === "visible") look(); });
said.addEventListener("click", () => tell("dismiss"));

// --- The pages --------------------------------------------------------------------------------

function show(name, about) {
  view = name;
  viewOf = about === undefined ? null : about;
  tabs.hidden = name === "pair";
  for (const b of tabs.querySelectorAll("button")) b.classList.toggle("here", b.dataset.view === name || (name === "album" && b.dataset.view === "albums") || (name === "artist" && b.dataset.view === "artists") || (name === "outputs" && b.dataset.view === "now"));
  main.scrollTop = 0;
  main.replaceChildren();
  ({ pair: drawPair, now: drawNow, queue: drawQueue, albums: drawAlbums, album: drawAlbum, artists: drawArtists, artist: drawArtist, radio: drawRadio, search: drawSearch, outputs: drawOutputs })[name]();
}
for (const b of tabs.querySelectorAll("button")) b.addEventListener("click", () => show(b.dataset.view));

// Letting this phone in: the figures Arietta shows under Settings.
function drawPair() {
  const field = el("input", "field code");
  field.inputMode = "numeric";
  field.autocomplete = "one-time-code";
  field.maxLength = 7;
  field.placeholder = "000 000";
  const wrong = el("div", "wrong small");
  const go = async () => {
    wrong.textContent = "";
    const answer = await ask("/api/pair", { code: field.value }).catch(() => ({ error: "Arietta does not answer." }));
    if (answer.key) {
      key = answer.key;
      localStorage.setItem("arietta-key", key);
      show("now");
      look();
    } else {
      wrong.textContent = answer.error || "That did not work.";
      field.select();
    }
  };
  field.addEventListener("keydown", e => { if (e.key === "Enter") go(); });
  main.appendChild(el("div", "pair", null, [
    el("h1", "", "This phone, as Arietta's remote"),
    el("p", "", "In Arietta on the computer, open Settings and look under “From a phone”. Type the six figures shown there."),
    field, wrong, el("p"), word("Let me in", go, "strong")]));
  field.focus();
}

// What plays, with the keys.
let nowParts = null;
function drawNow() {
  if (view !== "now") return;
  const s = state || {};
  if (!nowParts || !main.contains(nowParts.box)) {
    const p = nowParts = {};
    p.cover = el("div");
    p.title = el("div", "title");
    p.by = el("div", "by");
    p.seek = el("input");
    p.seek.type = "range";
    p.seek.min = 0;
    p.seek.step = "any";
    p.at = el("span");
    p.length = el("span");
    p.seek.addEventListener("input", () => { holding = true; p.at.textContent = time(+p.seek.value); fill(p.seek); });
    p.seek.addEventListener("change", () => { holding = false; tell("seek", { to: +p.seek.value }); });
    p.play = el("button", "play");
    p.play.addEventListener("click", () => tell("toggle"));
    const previous = el("button", "", null, [shape("previous")]), next = el("button", "", null, [shape("next")]);
    previous.setAttribute("aria-label", "Previous");
    next.setAttribute("aria-label", "Next");
    previous.addEventListener("click", () => tell("previous"));
    next.addEventListener("click", () => tell("next"));
    p.shuffle = el("button");
    p.shuffle.addEventListener("click", () => tell("shuffle"));
    p.repeat = el("button");
    p.repeat.addEventListener("click", () => tell("repeat"));
    p.volume = el("input");
    p.volume.type = "range";
    p.volume.min = -40;
    p.volume.max = 0;
    p.volume.step = 0.5;
    p.loud = el("span", "own small dim");
    p.volume.addEventListener("input", () => { holding = true; p.loud.textContent = loudness(+p.volume.value); fill(p.volume); });
    p.volume.addEventListener("change", () => { holding = false; tell("volume", { db: +p.volume.value <= -40 ? -100 : +p.volume.value }); });
    p.output = el("div", "grow");
    p.bars = el("span", "bars", null, [el("i"), el("i")]);
    p.pathText = el("span");
    p.box = el("div", "now", null, [
      p.cover, p.title, p.by,
      el("div", "seek", null, [p.seek, el("div", "times", null, [p.at, p.length])]),
      el("div", "keys", null, [previous, p.play, next]),
      el("div", "ways", null, [p.shuffle, p.repeat]),
      el("div", "label", "Volume"),
      el("div", "row", null, [el("div", "grow", null, [p.volume]), p.loud]),
      el("div", "label section", "Plays on"),
      el("div", "row", null, [p.output, word("Change", () => show("outputs"))]),
      el("div", "path", null, [p.bars, p.pathText])]);
    main.replaceChildren(p.box);
    p.shown = null;
  }
  const p = nowParts;
  const what = s.albumId + "|" + s.title + "|" + s.album;
  if (p.shown !== what) {
    p.shown = what;
    p.cover.replaceChildren(cover(s.albumId, s.album || s.title || "Arietta", s.albumId > 0));
    p.title.textContent = s.title || "Nothing is playing";
    p.by.textContent = [s.artist, s.album].filter(x => x).join(" · ");
  }
  const key = s.playing && !s.paused ? "pause" : "play";
  if (!p.play.firstChild || p.play.firstChild.dataset.shape !== key) {
    p.play.replaceChildren(shape(key));
    p.play.setAttribute("aria-label", key === "pause" ? "Pause" : "Play");
  }
  p.shuffle.textContent = s.shuffle === 2 ? "shuffle albums" : s.shuffle === 1 ? "shuffle tracks" : "shuffle";
  p.shuffle.classList.toggle("lit", s.shuffle > 0);
  p.repeat.textContent = s.repeat === 2 ? "repeat track" : s.repeat === 1 ? "repeat queue" : "repeat";
  p.repeat.classList.toggle("lit", s.repeat > 0);
  p.output.textContent = s.output ? s.output.name : "";
  p.bars.classList.toggle("lit", !!s.exact);
  p.pathText.textContent = s.path || "";
  if (!holding) {
    // A station goes on for as long as one listens, and cannot be jumped in.
    p.seek.disabled = !!s.live;
    p.seek.classList.toggle("live", !!s.live);
    p.seek.max = s.duration > 0 ? s.duration : 1;
    p.seek.value = s.live ? 0 : Math.min(s.position || 0, p.seek.max);
    p.at.textContent = time(s.position);
    p.length.textContent = s.live ? "live" : time(s.duration);
    fill(p.seek);
    p.volume.value = Math.max(-40, s.volumeDb === undefined ? 0 : s.volumeDb);
    p.loud.textContent = loudness(s.volumeDb);
    fill(p.volume);
  }
}
function loudness(db) { return !(db < 0) ? "full" : db <= -40 ? "silent" : db.toFixed(1) + " dB"; }
// Between two answers the place moves on by this phone's clock.
setInterval(() => {
  if (view !== "now" || !nowParts || !state || holding || !state.playing || state.paused) return;
  const later = state.position + (Date.now() - stateAt) / 1000;
  if (state.live) {
    nowParts.at.textContent = time(later);
    return;
  }
  const at = Math.min(state.duration || 0, later);
  nowParts.seek.value = at;
  nowParts.at.textContent = time(at);
  fill(nowParts.seek);
}, 250);

let queueSeen = -1;
async function drawQueue() {
  const q = await ask("/api/queue").catch(() => null);
  if (view !== "queue" || !q) return;
  queueSeen = state ? state.queueChanges : -1;
  const list = el("ul", "list");
  q.entries.forEach((e, i) => {
    const li = el("li", e.current ? "current" : "", null, [
      el("span", "n", String(q.from + i + 1)),
      el("div", "what", null, [el("div", "", e.title), el("div", "dim small", e.artist)]),
      el("span", "t", time(e.seconds))]);
    li.addEventListener("click", () => tell("entry", { id: e.id }).then(() => show("queue")));
    list.appendChild(li);
  });
  main.replaceChildren(el("h1", "", q.total ? "Queue · " + q.total : "The queue is empty"), list);
  const current = list.querySelector(".current");
  if (current) current.scrollIntoView({ block: "center" });
}

function tile(a) {
  const t = el("div", "tile", null, [cover(a.id, a.title, a.picture), el("div", "", a.title), el("div", "by", a.artist + (a.year ? " · " + a.year : ""))]);
  t.addEventListener("click", () => show("album", a.id));
  return t;
}
// The albums, a stretch at a time as the page is scrolled down.
async function drawAlbums() {
  const grid = el("div", "grid");
  const more = el("div", "dim small section");
  main.replaceChildren(
    el("div", "", null, [word("Play all", () => tell("all", { how: 0 })), word("Albums at random", () => tell("all", { how: 2 })), word("Tracks at random", () => tell("all", { how: 1 }))]),
    grid, more);
  let from = 0, total = 1, busy = false;
  const fetchMore = async () => {
    if (busy || from >= total || view !== "albums") return;
    busy = true;
    const a = await ask("/api/albums?from=" + from + "&count=60").catch(() => null);
    busy = false;
    if (!a || view !== "albums") return;
    total = a.total;
    from += a.albums.length;
    for (const album of a.albums) grid.appendChild(tile(album));
    more.textContent = total === 0 ? "The library is empty." : from < total ? "…" : "";
    if (a.albums.length === 0) from = total;
  };
  new IntersectionObserver(entries => { if (entries[0].isIntersecting) fetchMore(); }, { root: main, rootMargin: "400px" }).observe(more);
  fetchMore();
}

async function drawAlbum() {
  const id = viewOf;
  const a = await ask("/api/album?id=" + id).catch(() => null);
  if (view !== "album" || viewOf !== id || !a || !a.id) return;
  const list = el("ul", "list");
  (a.list || []).forEach((t, i) => {
    const add = el("button", "more", "+ queue");
    add.addEventListener("click", e => { e.stopPropagation(); tell("queue-track", { id: t.id }); add.textContent = "added"; });
    const li = el("li", "", null, [
      el("span", "n", t.number ? String(t.number) : ""),
      el("div", "what", null, [el("div", "", t.title), t.artist && t.artist !== a.artist ? el("div", "dim small", t.artist) : null]),
      el("span", "t", time(t.seconds)), add]);
    li.addEventListener("click", () => tell("album", { id: a.id, index: i }).then(() => show("now")));
    list.appendChild(li);
  });
  const back = el("button", "back", "← albums");
  back.addEventListener("click", () => show("albums"));
  main.replaceChildren(back,
    el("div", "head", null, [cover(a.id, a.title, a.picture), el("div", "about", null, [
      el("div", "title", a.title), el("div", "dim", a.artist), el("div", "dim small own", [a.year || "", a.format].filter(x => x).join("  ·  "))])]),
    el("div", "", null, [word("Play", () => tell("album", { id: a.id, index: 0 }).then(() => show("now")), "strong"),
      word("Next", () => tell("queue-album", { id: a.id, next: true })), word("+ Queue", () => tell("queue-album", { id: a.id }))]),
    list);
}

async function drawArtists() {
  const a = await ask("/api/artists").catch(() => null);
  if (view !== "artists" || !a) return;
  const list = el("ul", "list");
  for (const person of a.artists) {
    const li = el("li", "", null, [el("div", "what", null, [el("div", "", person.name)]), el("span", "t", person.albums === 1 ? "1 album" : person.albums + " albums")]);
    li.addEventListener("click", () => show("artist", person.id));
    list.appendChild(li);
  }
  main.replaceChildren(el("h1", "", "Artists"), list);
}

// The stations of internet radio kept on the computer; a tap plays one.
async function drawRadio() {
  const r = await ask("/api/stations").catch(() => null);
  if (view !== "radio" || !r) return;
  const list = el("ul", "list");
  for (const station of r.stations) {
    const li = el("li", "", null, [el("div", "what", null, [el("div", "", station.name)]), el("span", "t", station.genre || "")]);
    li.addEventListener("click", () => { tell("station", { id: station.id }); show("now"); });
    list.appendChild(li);
  }
  if (!r.stations.length) list.appendChild(el("li", "", null, [el("div", "what dim", "No stations are kept. They are kept on the computer, on Arietta's page “Radio”.")]));
  main.replaceChildren(el("h1", "", "Radio"), list);
}

async function drawArtist() {
  const id = viewOf;
  const a = await ask("/api/artist?id=" + id).catch(() => null);
  if (view !== "artist" || viewOf !== id || !a) return;
  const back = el("button", "back", "← artists");
  back.addEventListener("click", () => show("artists"));
  const grid = el("div", "grid");
  for (const album of a.albums || []) grid.appendChild(tile(album));
  main.replaceChildren(back, el("h1", "", a.name || ""), grid);
}

function drawSearch() {
  const field = el("input", "field");
  field.type = "search";
  field.placeholder = "Search the library";
  const found = el("div");
  let waiting = 0, asked = 0;
  field.addEventListener("input", () => {
    clearTimeout(waiting);
    waiting = setTimeout(async () => {
      const mine = ++asked;
      const words = field.value.trim();
      const r = words ? await ask("/api/search?q=" + encodeURIComponent(words)).catch(() => null) : {};
      if (view !== "search" || mine !== asked || !r) return;
      const parts = [];
      if (r.artists && r.artists.length) {
        const list = el("ul", "list");
        for (const person of r.artists) {
          const li = el("li", "", null, [el("div", "what", null, [el("div", "", person.name)])]);
          li.addEventListener("click", () => show("artist", person.id));
          list.appendChild(li);
        }
        parts.push(el("div", "label section", "Artists"), list);
      }
      if (r.albums && r.albums.length) {
        const grid = el("div", "grid");
        for (const album of r.albums) grid.appendChild(tile(album));
        parts.push(el("div", "label section", "Albums"), grid);
      }
      if (r.tracks && r.tracks.length) {
        const list = el("ul", "list");
        for (const t of r.tracks) {
          const add = el("button", "more", "+ queue");
          add.addEventListener("click", e => { e.stopPropagation(); tell("queue-track", { id: t.id }); add.textContent = "added"; });
          const li = el("li", "", null, [el("div", "what", null, [el("div", "", t.title), el("div", "dim small", [t.artist, t.albumTitle].filter(x => x).join(" · "))]), el("span", "t", time(t.seconds)), add]);
          li.addEventListener("click", () => show("album", t.album));
          list.appendChild(li);
        }
        parts.push(el("div", "label section", "Tracks"), list);
      }
      if (words && !parts.length) parts.push(el("div", "dim section", "Nothing found."));
      found.replaceChildren(...parts);
    }, 250);
  });
  main.replaceChildren(field, found);
  field.focus();
}

// Where the music is played: this is what makes the phone a remote for a receiver.
async function drawOutputs() {
  const back = el("button", "back", "← now");
  back.addEventListener("click", () => show("now"));
  const list = el("ul", "list");
  const note = el("div", "dim small section", "A player on the network keeps its own volume: turn it down before the first try.");
  main.replaceChildren(back, el("h1", "", "Where the sound goes"), list, note, word("Look again", () => { tell("outputs"); setTimeout(() => { if (view === "outputs") show("outputs"); }, 3500); }));
  const o = await ask("/api/outputs").catch(() => null);
  if (view !== "outputs" || !o) return;
  for (const output of o.outputs) {
    const li = el("li", output.chosen ? "current" : "", null, [el("div", "what whole", null, [el("div", "", output.name), el("div", "dim small", output.detail)])]);
    li.addEventListener("click", () => tell("output", { kind: output.kind, id: output.id }).then(() => show("now")));
    list.appendChild(li);
  }
  if (!o.outputs.length) list.appendChild(el("li", "", null, [el("div", "what dim", "Looking …")]));
  // Arietta is still asking around (players on the network take a moment to answer): looked at again shortly.
  if (o.listing || !o.outputs.length) setTimeout(() => { if (view === "outputs") show("outputs"); }, 1500);
}

// --- Begin ------------------------------------------------------------------------------------

show(key ? "now" : "pair");
watch();
look();
