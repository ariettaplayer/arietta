// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The phone's page (src/app/web/remote.js, as it is) run without a browser: in Qt's own script
// engine, on a stand-in for as much of a browser's page as it uses, against answers of the test's
// own in the form remote.cpp gives them. No layout, no network: what is tried is what the page asks
// for and what stands on it then.
#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QJSEngine>
#include <QJSValue>
#include <QString>

namespace {

// Qt's engine knows generators and promises, not "async": `async function f(...) {...}` and
// `async () => {...}` become functions that hand a generator to `run_async`, `await` its yield.
QString without_async(QString script) {
	const auto end_of = [&](qsizetype open) {        // the brace that closes the one at `open` (none stands alone in a text of the page)
		int depth = 0;
		for (qsizetype i = open; i < script.size(); ++i) {
			if (script[i] == u'{') ++depth;
			else if (script[i] == u'}' && --depth == 0) return i;
		}
		return qsizetype(-1);
	};
	for (;;) {
		const qsizetype at = script.indexOf(QStringLiteral("async "));
		if (at < 0) break;
		const bool named = script.mid(at + 6, 9) == QStringLiteral("function ");
		// The body: behind the arrow, or behind the names of what a function takes.
		const qsizetype open = script.indexOf(u'{', script.indexOf(named ? QStringLiteral(")") : QStringLiteral("=>"), at));
		const qsizetype close = end_of(open);
		if (open < 0 || close < 0) return {};
		script.replace(close, 1, QStringLiteral("}); }"));
		script.replace(open, 1, QStringLiteral("{ return run_async(function* () {"));
		script.remove(at, 6);
	}
	return script.replace(QStringLiteral("await "), QStringLiteral("yield "));
}

const char* const kBrowser = R"JS(
"use strict";
function run_async(generator) {
  return new Promise((resolve, reject) => {
    const g = generator();
    const on = (how, value) => {
      let step;
      try { step = g[how](value); } catch (e) { reject(e); return; }
      if (step.done) resolve(step.value);
      else Promise.resolve(step.value).then(v => on("next", v), e => on("throw", e));
    };
    on("next");
  });
}
class Classes {
  constructor(of) { this.of = of; }
  list() { return this.of.className.split(" ").filter(c => c); }
  contains(c) { return this.list().includes(c); }
  toggle(c, on) {
    const others = this.list().filter(x => x !== c);
    if (on === undefined ? !this.contains(c) : on) others.push(c);
    this.of.className = others.join(" ");
  }
  add(c) { this.toggle(c, true); }
  remove(c) { this.toggle(c, false); }
}
class Item {
  constructor(kind) {
    this.kind = kind; this.className = ""; this.children = []; this.dataset = {}; this.hidden = false; this.said = ""; this.does = {};
    this.style = { setProperty() {} };
    this.classList = new Classes(this);
    this.scrollTop = this.offsetTop = this.clientHeight = 0;
  }
  get firstChild() { return this.children[0] || null; }
  get textContent() { return this.said + this.children.map(c => c.textContent).join(""); }
  set textContent(t) { this.children = []; this.said = String(t); }
  appendChild(c) { this.children.push(c); return c; }
  replaceChildren(...all) { this.said = ""; this.children = all; }
  setAttribute(name, value) { this[name] = value; }
  addEventListener(what, act) { (this.does[what] = this.does[what] || []).push(act); }
  happens(what) { for (const act of this.does[what] || []) act(); }
  querySelector(selector) { return this.all().find(c => c.classList.contains(selector.slice(1))) || null; }
  scrollIntoView() {}
  click() { for (const act of this.does.click || []) act(); }
  focus() {}
  select() {}
  all() { return this.children.reduce((found, c) => found.concat([c], c.all()), []); }
  contains(c) { return c === this || this.all().includes(c); }
  querySelectorAll(kind) { return this.all().filter(c => c.kind === kind); }
}
const by_id = { main: new Item("main"), tabs: new Item("nav"), said: new Item("div"), where: new Item("span") };
for (const name of ["now", "queue", "library", "search"]) {
  const b = by_id.tabs.appendChild(new Item("button"));
  b.dataset.view = name;
}
var document = {
  visibilityState: "visible",
  getElementById: id => by_id[id],
  createElement: kind => new Item(kind),
  createElementNS: (space, kind) => new Item(kind),
  addEventListener() {},
};
const kept = { "arietta-key": "k", "arietta-words": "1" };
var localStorage = { getItem: k => (k in kept ? kept[k] : null), setItem: (k, v) => { kept[k] = String(v); }, removeItem: k => { delete kept[k]; } };
var location = { hash: "" }, history = { replaceState() {} };

// Time goes on when the test says so: what the page does every second or quarter of one.
const often = [];
var setInterval = act => often.push(act), clearInterval = n => { if (n) often[n - 1] = () => {}; }, setTimeout = () => 0;
function a_second() { for (const act of often.slice()) act(); }

// Arietta: what plays, and the words of it. The next `lose` answers with words never come; the next
// `late` wait until come() (each request has a connection of its own, so one can overtake another).
const song = { playing: true, paused: false, title: "First", artist: "A", album: "B", albumId: 0, rating: -1, lyrics: 2, position: 1, duration: 300, live: false, rate: 1,
  volumeDb: 0, repeat: 0, shuffle: 0, path: "", exact: false, message: "", queueChanges: 1, index: 0, output: { kind: "none", id: "", name: "Nowhere" } };
// `meanwhile` happens once, between a look at what plays and the question for its words.
var queue_asked = 0, words_asked = 0, lose = 0, late = 0, meanwhile = null;   // (var: the test asks and sets them)
const waiting = [];
function come(n = waiting.length) { for (const go of waiting.splice(0, n)) go(); }
function fetch(path) {
  const answer = o => Promise.resolve({ status: 200, ok: true, json: () => Promise.resolve(JSON.parse(JSON.stringify(o))) });
  if (path === "/api/state") return answer(song);
  if (path === "/api/queue") {
    ++queue_asked;
    return answer({ from: 0, total: 3, entries: [0, 1, 2].map(i => ({ id: i + 1, title: "Entry " + i, artist: "A", seconds: 300, current: i === song.index })) });
  }
  if (path === "/api/do") return answer({});
  if (path === "/api/lyrics") {
    ++words_asked;
    if (meanwhile) { meanwhile(); meanwhile = null; }
    if (lose > 0) { --lose; return Promise.reject(new Error("lost")); }
    const words = { timed: false, from: "", version: song.lyrics, lines: [{ at: -1, text: "Words of " + song.title }] };
    if (late > 0) { --late; return new Promise(resolve => waiting.push(() => resolve(answer(words)))); }
    return answer(words);
  }
  return Promise.reject(new Error("not known: " + path));
}
function set_song(more) { Object.assign(song, more); }
function sliders() { return by_id.main.all().filter(x => x.type === "range"); }
function marked() { return by_id.main.all().filter(x => x.classList.contains("current")).length; }
function next_song(title, lyrics) { song.title = title; song.lyrics = lyrics; }
function tab(name) { by_id.tabs.children.find(b => b.dataset.view === name).click(); }
function shown(c) { return by_id.main.all().find(x => x.classList.contains(c)); }
function key(text) { by_id.main.querySelectorAll("button").find(b => b.textContent === text).click(); }
// "title: words" as they stand on the page, "(hidden)" where its picture is shown instead.
function page() {
  const title = shown("title"), words = shown("words");
  if (!title && shown("current")) return "queue: " + shown("current").textContent;
  return !title ? "(another page)" : title.textContent + ": " + (words.hidden ? "(hidden)" : words.textContent);
}
)JS";

}  // namespace

// The song's words on the phone's page: there again after a look at another page, and once they come
// where an answer was lost; never another song's under a title. They were asked for once a song and
// never again, so a look at the queue emptied them for good, and where the answer was lost (a phone's
// Wi-Fi) the words of the song before stood under the next one's name to its end.
TEST(RemotePage, TheWordsAreThoseOfTheSongThatPlays) {
	QFile file(QStringLiteral(ARIETTA_SOURCE_DIR "/src/app/web/remote.js"));
	if (!file.open(QIODevice::ReadOnly)) GTEST_SKIP() << "the sources are not here";
	QJSEngine engine;
	const auto run = [&](const QString& script, const QString& name = {}) {
		const QJSValue v = engine.evaluate(script, name);
		EXPECT_FALSE(v.isError()) << v.toString().toStdString() << " (" << name.toStdString() << ", line " << v.property(QStringLiteral("lineNumber")).toInt() << ")";
		// Everything that was promised is kept: no answer here takes any time.
		for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
		return v.toString().toStdString();
	};
	run(QString::fromUtf8(kBrowser), QStringLiteral("browser"));
	const QString page = without_async(QString::fromUtf8(file.readAll()));
	ASSERT_FALSE(page.isEmpty());
	run(page, QStringLiteral("remote.js"));
	ASSERT_FALSE(testing::Test::HasFailure());
	const auto shown = [&] { return run(QStringLiteral("page()")); };

	EXPECT_EQ(shown(), "First: Words of First");
	run(QStringLiteral("tab('queue')"));
	EXPECT_EQ(shown(), "queue: 1Entry 0A5:00");
	run(QStringLiteral("tab('now')"));
	run(QStringLiteral("a_second()"));
	EXPECT_EQ(shown(), "First: Words of First") << "after a look at the queue";
	run(QStringLiteral("key('words')"));
	EXPECT_EQ(shown(), "First: (hidden)");
	run(QStringLiteral("key('words')"));
	run(QStringLiteral("a_second()"));
	EXPECT_EQ(shown(), "First: Words of First") << "switched off and on again";

	run(QStringLiteral("next_song('Second', 3); a_second()"));
	EXPECT_EQ(shown(), "Second: Words of Second");
	run(QStringLiteral("lose = 1; next_song('Third', 4); a_second()"));
	EXPECT_EQ(shown(), "Third: ") << "their answer was lost: nothing, not another song's";
	run(QStringLiteral("a_second()"));
	EXPECT_EQ(shown(), "Third: Words of Third");
	run(QStringLiteral("next_song('Fourth', 5); a_second()"));
	EXPECT_EQ(shown(), "Fourth: Words of Fourth");

	// Asked for only where they are not there yet: once each here, and again after the queue and the loss.
	run(QStringLiteral("a_second(); a_second(); a_second()"));
	EXPECT_EQ(run(QStringLiteral("words_asked")), "6");

	// "Next" twice, and the first song's words come behind the second's title, before its own or after.
	run(QStringLiteral("late = 2; next_song('Fifth', 6); a_second()"));
	run(QStringLiteral("next_song('Sixth', 7); a_second()"));
	EXPECT_EQ(shown(), "Sixth: ");
	run(QStringLiteral("come(1)"));
	EXPECT_EQ(shown(), "Sixth: ") << "the words of the song before have come";
	run(QStringLiteral("come()"));
	EXPECT_EQ(shown(), "Sixth: Words of Sixth");
	run(QStringLiteral("late = 1; next_song('Seventh', 8); a_second()"));
	run(QStringLiteral("next_song('Eighth', 9); a_second()"));
	EXPECT_EQ(shown(), "Eighth: Words of Eighth");
	run(QStringLiteral("come()"));
	EXPECT_EQ(shown(), "Eighth: Words of Eighth") << "the words of the song before have come after its own";
	// The song changed between the look and the question: its words are not the title's that still stands there.
	run(QStringLiteral("next_song('Ninth', 10); meanwhile = () => next_song('Tenth', 11); a_second()"));
	EXPECT_EQ(shown(), "Ninth: ");
	run(QStringLiteral("a_second()"));
	EXPECT_EQ(shown(), "Tenth: Words of Tenth");
}

// The mark on the queue's page goes on with the music; and a slider brought back to where it was holds the
// page up no longer (a browser says nothing of a change then).
TEST(RemotePage, TheQueueFollowsTheMusicAndASliderIsLetGoOf) {
	QFile file(QStringLiteral(ARIETTA_SOURCE_DIR "/src/app/web/remote.js"));
	if (!file.open(QIODevice::ReadOnly)) GTEST_SKIP() << "the sources are not here";
	QJSEngine engine;
	const auto run = [&](const QString& script) {
		const QJSValue v = engine.evaluate(script);
		EXPECT_FALSE(v.isError()) << v.toString().toStdString() << " (line " << v.property(QStringLiteral("lineNumber")).toInt() << ")";
		for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
		return v.toString().toStdString();
	};
	run(QString::fromUtf8(kBrowser));
	run(without_async(QString::fromUtf8(file.readAll())));
	run(QStringLiteral("tab('queue')"));
	EXPECT_EQ(run(QStringLiteral("page()")), "queue: 1Entry 0A5:00");
	run(QStringLiteral("set_song({ index: 1 }); a_second()"));
	EXPECT_EQ(run(QStringLiteral("page()")), "queue: 2Entry 1A5:00");
	EXPECT_EQ(run(QStringLiteral("marked()")), "1");
	EXPECT_EQ(run(QStringLiteral("queue_asked")), "1") << "the list itself stands";

	run(QStringLiteral("tab('now'); a_second()"));
	const auto sliders = QStringLiteral("sliders()");
	EXPECT_EQ(run(sliders + QStringLiteral(".length")), "2");
	for (const char* which : {"0", "1"}) {
		SCOPED_TRACE(which);
		const QString slider = sliders + QStringLiteral("[") + QLatin1String(which) + QStringLiteral("]");
		run(QStringLiteral("set_song({ volumeDb: -20 }); a_second()"));
		run(slider + QStringLiteral(".happens('input'); set_song({ volumeDb: -10 }); a_second()"));
		EXPECT_EQ(run(sliders + QStringLiteral("[1].value")), "-20") << "held";
		run(slider + QStringLiteral(".happens('pointerup'); a_second()"));
		EXPECT_EQ(run(sliders + QStringLiteral("[1].value")), "-10") << "let go of";
	}
}
