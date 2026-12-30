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
// The library's parts, one of them shown under "Library": the one looked at last.
const kParts = [["albums", "Albums"], ["artists", "Artists"], ["playlists", "Playlists"], ["radio", "Radio"]];
const kInLibrary = ["albums", "album", "artists", "artist", "playlists", "playlist", "radio"];
let part = localStorage.getItem("arietta-part") || "albums";
let wordsShown = localStorage.getItem("arietta-words") === "1";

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
  mark: "M12 2.8 L14.7 8.9 L21.2 9.5 L16.3 13.9 L17.7 20.4 L12 17 L6.3 20.4 L7.7 13.9 L2.8 9.5 L9.3 8.9 Z",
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
    else if (view === "queue") markQueue();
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
  if (name === "library") name = part;
  if (kParts.some(p => p[0] === name)) {
    part = name;
    localStorage.setItem("arietta-part", name);
  }
  view = name;
  viewOf = about === undefined ? null : about;
  tabs.hidden = name === "pair";
  for (const b of tabs.querySelectorAll("button")) b.classList.toggle("here", b.dataset.view === name || (b.dataset.view === "library" && kInLibrary.includes(name)) || (name === "outputs" && b.dataset.view === "now"));
  main.scrollTop = 0;
  main.replaceChildren();
  ({ pair: drawPair, now: drawNow, queue: drawQueue, albums: drawAlbums, album: drawAlbum, artists: drawArtists, artist: drawArtist, playlists: drawPlaylists, playlist: drawPlaylist, radio: drawRadio, search: drawSearch, outputs: drawOutputs })[name]();
}
for (const b of tabs.querySelectorAll("button")) b.addEventListener("click", () => show(b.dataset.view));

// The row of the library's parts, at the top of each.
function parts(here) {
  return el("div", "parts", null, kParts.map(([name, words]) => {
    const b = el("button", name === here ? "here" : "", words);
    b.addEventListener("click", () => show(name));
    return b;
  }));
}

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
      history.replaceState(null, "", "/");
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
    el("p", "", "In Arietta on the computer, open Settings and look under “Remote control”. Type the six figures shown there, or point the phone's camera at the code beside them."),
    field, wrong, el("p"), word("Let me in", go, "strong")]));
  // Opened from the code on the computer's screen: the figures came with the address.
  const given = /^#pair=(\d{6})$/.exec(location.hash);
  if (given) {
    field.value = given[1];
    go();
  } else field.focus();
}

// A slider brought back to where it was says nothing of a change when it is let go of.
function letGo(slider) {
  for (const over of ["pointerup", "pointercancel", "touchend", "touchcancel", "blur"]) slider.addEventListener(over, () => { holding = false; });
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
    letGo(p.seek);
    p.seek.addEventListener("change", () => { holding = false; tell("seek", { to: +p.seek.value }); });
    p.play = el("button", "play");
    p.play.addEventListener("click", () => tell("toggle"));
    const previous = el("button", "", null, [shape("previous")]), next = el("button", "", null, [shape("next")]);
    previous.setAttribute("aria-label", "Previous");
    next.setAttribute("aria-label", "Next");
    previous.addEventListener("click", () => tell("previous"));
    next.addEventListener("click", () => tell("next"));
    p.marks = el("div", "marks");
    p.markKeys = [1, 2, 3, 4, 5].map(n => {
      const b = el("button", "", null, [shape("mark")]);
      b.setAttribute("aria-label", n === 1 ? "1 mark" : n + " marks");
      // A tap on the mark the track has takes its rating away, as in Arietta's window.
      b.addEventListener("click", () => tell("rate", { track: state ? state.track : 0, marks: state && state.rating === n * 2 ? 0 : n }));
      p.marks.appendChild(b);
      return b;
    });
    p.words = el("div", "words");
    p.wordsKey = el("button", "", "words");
    p.wordsKey.addEventListener("click", () => {
      wordsShown = !wordsShown;
      localStorage.setItem("arietta-words", wordsShown ? "1" : "0");
      drawNow();
    });
    p.lyrics = null;
    p.line = -2;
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
    letGo(p.volume);
    p.volume.addEventListener("change", () => { holding = false; tell("volume", { db: +p.volume.value <= -40 ? -100 : +p.volume.value }); });
    p.output = el("div", "grow");
    p.bars = el("span", "bars", null, [el("i"), el("i")]);
    p.pathText = el("span");
    p.box = el("div", "now", null, [
      p.cover, p.words, p.title, p.by, p.marks,
      el("div", "seek", null, [p.seek, el("div", "times", null, [p.at, p.length])]),
      el("div", "keys", null, [previous, p.play, next]),
      el("div", "ways", null, [p.shuffle, p.wordsKey, p.repeat]),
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
    // The words of the song before do not stand under this one's name until its own come.
    p.lyrics = null;
    p.words.replaceChildren();
  }
  const key = s.playing && !s.paused ? "pause" : "play";
  if (!p.play.firstChild || p.play.firstChild.dataset.shape !== key) {
    p.play.replaceChildren(shape(key));
    p.play.setAttribute("aria-label", key === "pause" ? "Pause" : "Play");
  }
  // Rated where it is a track of the library.
  p.marks.hidden = !(s.rating >= 0);
  p.markKeys.forEach((b, i) => {
    b.classList.toggle("lit", s.rating >= (i + 1) * 2);
    b.classList.toggle("half", s.rating === i * 2 + 1);
  });
  // The words, where it has any and they are asked for.
  const words = s.lyrics > 0;
  p.wordsKey.hidden = !words;
  p.wordsKey.classList.toggle("lit", words && wordsShown);
  p.words.hidden = !(words && wordsShown);
  p.cover.hidden = words && wordsShown;
  if (words && wordsShown && (!p.lyrics || p.lyrics.version !== s.lyrics)) fetchWords(s.lyrics);
  if (!words) p.lyrics = null;
  followWords();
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

// The song's words, asked for when they are another song's.
let wordsAsked = 0;            // the ones on their way; 0: none
async function fetchWords(version) {
  if (wordsAsked === version) return;
  wordsAsked = version;
  const w = await ask("/api/lyrics").catch(() => null);
  // Come or lost: asked for again where they are wanted again (this page drawn anew, no answer).
  if (wordsAsked === version) wordsAsked = 0;
  const p = nowParts;
  // Those of another song than the one that stands there (one answer overtook another, or the song
  // changed meanwhile) are not shown: the next look asks for the right ones.
  if (!w || !p || view !== "now" || !state || w.version !== state.lyrics) return;
  p.lyrics = { version: w.version, timed: !!w.timed, lines: w.lines || [] };
  p.line = -2;
  p.words.classList.toggle("timed", p.lyrics.timed);
  const rows = p.lyrics.lines.map(line => el("p", "", line.text || "\u00a0"));
  if (w.from) rows.push(el("p", "from", "Words from " + w.from));
  p.words.replaceChildren(...rows);
  p.words.scrollTop = 0;
  followWords();
}
// Where the music is now, by the phone's clock since Arietta last said.
function placeNow() {
  if (!state) return 0;
  if (!state.playing || state.paused || holding) return state.position || 0;
  return (state.position || 0) + (Date.now() - stateAt) / 1000 * (state.rate || 1);
}
// The line being sung: the last whose time has come; kept in the middle of the box.
function followWords() {
  const p = nowParts;
  if (!p || !p.lyrics || !p.lyrics.timed || p.words.hidden) return;
  const at = placeNow();
  let line = -1;
  p.lyrics.lines.forEach((l, i) => { if (l.at >= 0 && l.at <= at) line = i; });
  if (line === p.line) return;
  const rows = p.words.children;
  if (p.line >= 0 && rows[p.line]) rows[p.line].classList.remove("here");
  p.line = line;
  if (line >= 0 && rows[line]) {
    rows[line].classList.add("here");
    p.words.scrollTop = rows[line].offsetTop - p.words.offsetTop - p.words.clientHeight / 2 + rows[line].clientHeight / 2;
  }
}
// Between two answers the place moves on by this phone's clock.
setInterval(() => {
  if (view !== "now" || !nowParts || !state || holding || !state.playing || state.paused) return;
  followWords();
  const later = state.position + (Date.now() - stateAt) / 1000 * (state.rate || 1);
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
let queueFrom = 0, queueRows = [];
// The entry heard now, in the list as it is.
function markQueue() {
  queueRows.forEach((li, i) => li.classList.toggle("current", !!state && queueFrom + i === state.index));
}
async function drawQueue() {
  const q = await ask("/api/queue").catch(() => null);
  if (view !== "queue" || !q) return;
  queueSeen = state ? state.queueChanges : -1;
  queueFrom = q.from;
  const list = el("ul", "list");
  queueRows = [];
  q.entries.forEach((e, i) => {
    const li = el("li", e.current ? "current" : "", null, [
      el("span", "n", String(q.from + i + 1)),
      el("div", "what", null, [el("div", "", e.title), el("div", "dim small", e.artist)]),
      el("span", "t", time(e.seconds))]);
    li.addEventListener("click", () => tell("entry", { id: e.id }).then(() => show("queue")));
    queueRows.push(li);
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
  main.replaceChildren(parts("albums"),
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
    // The watcher says so only when the line comes into reach: where a stretch does not push it
    // out (a large screen), the next one is asked for here, or the grid stopped at sixty.
    if (from < total && more.getBoundingClientRect().top < main.getBoundingClientRect().bottom + 400) fetchMore();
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
  main.replaceChildren(parts("artists"), list);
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
  main.replaceChildren(parts("radio"), list);
}

// The playlists of the library, those that keep themselves too.
async function drawPlaylists() {
  const r = await ask("/api/playlists").catch(() => null);
  if (view !== "playlists" || !r) return;
  const list = el("ul", "list");
  for (const pl of r.playlists) {
    const li = el("li", "", null, [
      el("div", "what", null, [el("div", "", pl.name), el("div", "dim small", (pl.entries === 1 ? "1 track" : pl.entries + " tracks") + (pl.smart ? " · keeps itself" : ""))]),
      el("span", "t", time(pl.seconds))]);
    li.addEventListener("click", () => show("playlist", pl.id));
    list.appendChild(li);
  }
  if (!r.playlists.length) list.appendChild(el("li", "", null, [el("div", "what dim", "No playlists yet. They are made on the computer, on Arietta's page “Playlists”.")]));
  main.replaceChildren(parts("playlists"), list);
}

async function drawPlaylist() {
  const id = viewOf;
  const pl = await ask("/api/playlist?id=" + id).catch(() => null);
  if (view !== "playlist" || viewOf !== id || !pl || !pl.id) return;
  const back = el("button", "back", "← playlists");
  back.addEventListener("click", () => show("playlists"));
  const list = el("ul", "list");
  (pl.list || []).forEach((t, i) => {
    const li = el("li", t.there ? "" : "gone", null, [
      el("span", "n", String(i + 1)),
      el("div", "what", null, [el("div", "", t.title), el("div", "dim small", t.there ? [t.artist, t.albumTitle].filter(x => x).join(" · ") : "its file is gone")]),
      el("span", "t", time(t.seconds))]);
    if (t.there) li.addEventListener("click", () => tell("playlist", { id: pl.id, index: i, entry: t.entry }).then(() => show("now")));
    list.appendChild(li);
  });
  const shown = [back, el("h1", "", pl.name),
    el("div", "", null, [word("Play", () => tell("playlist", { id: pl.id, index: 0 }).then(() => show("now")), "strong"),
      word("Next", () => tell("queue-playlist", { id: pl.id, next: true })), word("+ Queue", () => tell("queue-playlist", { id: pl.id }))]),
    list];
  if (pl.total > (pl.list || []).length) shown.push(el("div", "dim small section", "And " + (pl.total - pl.list.length) + " more."));
  main.replaceChildren(...shown);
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

// A phone that has its key already has no use for figures that came with the address.
if (key && location.hash.startsWith("#pair=")) history.replaceState(null, "", "/");
show(key ? "now" : "pair");
watch();
look();
