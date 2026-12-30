#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run with python3 tests/profile_backup.py build/arietta-library (its command "backup")."""
from contextlib import closing
import json
import os
from pathlib import Path
from unittest.mock import patch
import sqlite3
import subprocess
import sys
import tempfile
import unittest
import wave



class Backup(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.home = self.root / "source ü"
        self.backup = self.root / "saved"
        self.dest = self.root / "restored"
        self.music = self.root / "Music"
        self.music.mkdir()
        self.home.mkdir()
        self.db = self.home / "library.db"
        self.state = self.root / "state.json"
        self.create = ["create", self.backup, "--library", self.db, "--state", self.state]
        self.queue = []
        for name in ("01 - One", "02 - Two"):
            path = self.music / "Fixture Band - Test Album (2026)" / (name + ".wav")
            path.parent.mkdir(exist_ok=True)
            with wave.open(str(path), "wb") as track:
                track.setparams((1, 2, 8000, 0, "NONE", ""))
                track.writeframes(bytes(16000))
            self.queue.insert(0, {"path": path.as_posix(), "title": name})
        self.library(self.db, "add", self.music)
        playlist = self.root / "tracks.m3u"
        playlist.write_text("".join(item["path"] + "\n" for item in self.queue), encoding="utf-8")
        self.library(self.db, "import", playlist, "Ordered")
        for name in ("equalisers/bands.txt", "corrections/Room/L.wav", "lyrics/track.lrc", "pictures/front.jpg", "endpoints"):
            path = self.home / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode())
        self.state.write_text(json.dumps({"version": 1, "index": 1, "output": {"dop": True, "cardVolume": True},
                                          "settings": {"theme": "dark", "lyricsShifts": {"track.lrc": 0.25},
                                                       "listenbrainzToken": "secret", "servers": [{"password": "secret"}],
                                                       "remotePhones": ["secret"], "remote": True}}))
        Path(str(self.state) + ".queue").write_text(json.dumps(self.queue))

    def library(self, db, *args):
        return subprocess.run([LIBRARY, "--db", db, *args], capture_output=True, check=True).stdout

    def tool(self, *args, fail=False):
        result = subprocess.run([LIBRARY, "backup", *args], capture_output=True)
        if fail:
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn(b"Traceback", result.stderr)
            return result.stderr.decode()
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_round_trip(self):
        cover = (self.home / "pictures/front.jpg").as_posix()
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("PRAGMA journal_mode=WAL")
            db.execute("UPDATE tracks SET rating=9 WHERE id=1")
            db.execute("INSERT INTO listens(at,track,seconds) VALUES(1,1,1)")
            db.execute("INSERT INTO track_edits VALUES(1,'title','Edited')")
            db.execute("INSERT INTO track_edits VALUES(1,'picture',?)", (cover,))
            db.execute("UPDATE albums SET cover=?", (cover,))
            db.commit()
            summary = self.tool(*self.create)
            db.execute("UPDATE tracks SET rating=2")
            db.commit()
        self.assertEqual(summary, dict(tracks=2, playlists=1, listens=1, track_edits=2, queue=2,
                                       folders=[self.music.as_posix()], assets=4))
        self.assertEqual(self.tool("inspect", self.backup), summary)
        self.assertFalse((self.backup / "endpoints").exists())
        self.assertEqual(json.loads((self.backup / "session.json").read_bytes()),
                         {"version": 1, "index": 1, "settings": {"theme": "dark", "lyricsShifts": {"track.lrc": 0.25}}})
        self.assertEqual(self.tool("restore", self.backup, self.dest), summary)
        restored = self.dest / "library.db"
        self.library(restored, "status")
        with closing(sqlite3.connect(restored)) as db:
            self.assertEqual(db.execute("SELECT rating FROM tracks WHERE id=1").fetchone(), (9,))
            self.assertEqual(db.execute("SELECT value FROM track_edits WHERE field='title'").fetchone(), ("Edited",))
            picture = (self.dest / "pictures/front.jpg").as_posix()
            self.assertEqual(db.execute("SELECT value FROM track_edits WHERE field='picture'").fetchone(), (picture,))
            self.assertEqual(db.execute("SELECT cover FROM albums").fetchone(), (picture,))
            paths = [row[0] for row in db.execute("SELECT path FROM playlist_items ORDER BY position")]
            self.assertEqual(paths, [item["path"] for item in self.queue])
        self.assertEqual(json.loads((self.dest / "session.json.queue").read_bytes()), self.queue)
        for name in ("equalisers/bands.txt", "corrections/Room/L.wav", "lyrics/track.lrc", "pictures/front.jpg"):
            self.assertEqual((self.dest / name).read_bytes(), name.encode())
        self.assertEqual(self.tool("inspect", self.backup), summary)

    def test_never_overwrite_or_publish_incomplete_profile(self):
        self.tool(*self.create)
        self.tool(*self.create, fail=True)
        self.tool("restore", self.backup, self.home, fail=True)
        self.assertTrue(self.db.is_file())
        (self.backup / "lyrics/track.lrc").write_bytes(b"damaged")
        self.assertIn("lyrics/track.lrc", str(self.tool("inspect", self.backup, fail=True)))
        self.tool("restore", self.backup, self.dest, fail=True)
        self.assertFalse(self.dest.exists())

    def test_what_a_file_manager_left_is_not_taken_along(self):
        saved = self.tool(*self.create)
        (self.backup / "lyrics/Thumbs.db").write_bytes(b"small pictures")
        self.assertEqual(self.tool("inspect", self.backup), saved)
        self.assertEqual(self.tool("restore", self.backup, self.dest), saved)
        self.assertFalse((self.dest / "lyrics/Thumbs.db").exists())
        self.assertTrue((self.dest / "lyrics/track.lrc").exists())
        (self.backup / "lyrics/track.lrc").unlink()
        self.assertIn("lyrics/track.lrc", str(self.tool("inspect", self.backup, fail=True)))

    def test_offline_music_and_embedded_queue(self):
        self.state.write_text(json.dumps({"version": 1, "queue": self.queue[:1]}))
        self.music.rename(self.root / "offline")
        saved = self.tool(*self.create)
        self.assertEqual(saved["queue"], 1)
        self.assertEqual(saved["folders"], [self.music.as_posix()])
        self.tool("restore", self.backup, self.backup / "lyrics/nested", fail=True)
        self.assertEqual(self.tool("restore", self.backup, self.dest), saved)
        self.assertEqual(json.loads((self.dest / "session.json.queue").read_bytes()), self.queue[:1])
        self.library(self.dest / "library.db", "scan")
        with closing(sqlite3.connect(self.dest / "library.db")) as db:
            self.assertEqual(db.execute("SELECT count(*) FROM tracks WHERE present").fetchone(), (2,))

    def test_library_without_session(self):
        self.state.unlink()
        Path(str(self.state) + ".queue").unlink()
        self.assertEqual(self.tool(*self.create)["queue"], 0)
        self.tool("restore", self.backup, self.dest)
        self.assertEqual(json.loads((self.dest / "session.json").read_bytes()), {"version": 1, "settings": {}})

    def test_default_backup_follows_desktop_switch(self):
        self.tool(*self.create)
        active = "c50b14d1-92d7-486a-8ec7-58cd34b225cb"
        profile = self.home / "profiles" / active
        profile.parent.mkdir()
        self.tool("restore", self.backup, profile)
        (profile / "session.json.queue").write_text("[]")
        marker = self.root / "state" / "arietta" / "session.json.profile"
        marker.parent.mkdir(parents=True)
        marker.write_text(json.dumps({"active": active, "original": self.db.as_posix()}))
        with patch.dict(os.environ, {"XDG_STATE_HOME": str(self.root / "state"), "ARIETTA_LIBRARY": str(self.db)}):
            self.assertEqual(self.tool("create", self.root / "active")["queue"], 0)
            self.assertEqual(self.tool("create", self.root / "original", *self.create[2:])["queue"], 2)
            # And so does every other command: what is taken in goes to the library the window shows.
            found = subprocess.run([str(LIBRARY), "station-add", "Of the profile", "http://radio.example/live"], capture_output=True, text=True, timeout=30)
            self.assertEqual(found.returncode, 0, found.stderr)
        for file, there in ((self.db, 0), (profile / "library.db", 1)):
            with closing(sqlite3.connect(file)) as db:
                self.assertEqual(db.execute("SELECT count(*) FROM stations WHERE name = 'Of the profile'").fetchone()[0], there, file)

    def test_the_profile_named_through_a_link(self):
        # "empty/hop/../library.db": beside what hop leads to, not beside "empty".
        other = self.root / "empty"
        other.mkdir()
        (self.home / "inner").mkdir()
        try:
            (other / "hop").symlink_to(self.home / "inner", target_is_directory=True)
        except OSError:
            self.skipTest("Links unavailable")
        for wrong in (other / "library.db",):
            self.library(wrong, "status")
        through = f"{other.as_posix()}/hop/../library.db"
        summary = self.tool("create", f"{other.as_posix()}/hop/../saved", "--library", through, "--state", self.state)
        self.assertEqual((summary["tracks"], summary["assets"]), (2, 4))
        self.assertFalse((other / "saved").exists())
        self.assertEqual(self.tool("inspect", self.home / "saved"), summary)
        # A folder of the profile's own that goes by another name: its pictures are found again.
        alias = self.root / "alias"
        alias.symlink_to(self.home, target_is_directory=True)
        cover = (alias / "pictures/front.jpg").as_posix()
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("UPDATE albums SET cover=?", (cover,))
            db.commit()
        self.tool("create", self.backup, "--library", alias / "library.db", "--state", self.state)
        self.tool("restore", self.backup, self.dest)
        with closing(sqlite3.connect(self.dest / "library.db")) as db:
            self.assertEqual(db.execute("SELECT cover FROM albums").fetchone(), ((self.dest / "pictures/front.jpg").as_posix(),))

    def test_incomplete_state(self):
        self.state.write_text("{")
        self.tool(*self.create, fail=True)
        self.assertFalse(self.backup.exists())
        self.assertFalse(list(self.root.glob(".arietta-*")))

    def test_linked_asset(self):
        try:
            (self.home / "lyrics/link").symlink_to(self.state)
        except OSError:
            self.skipTest("Links unavailable")
        self.tool(*self.create, fail=True)
        self.assertFalse(self.backup.exists())


if __name__ == "__main__":
    LIBRARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
