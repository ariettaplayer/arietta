#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Linux: python3 tests/release_upgrade.py BUILD_OLD BUILD_CURRENT
Use a 0.4.0 (schema 17), 0.5.0 (19) or 0.6.0 to 0.6.3 (20) build as BUILD_OLD.
Both builds need arietta, arietta-library and arietta-probe. Requires bubblewrap.
Only the bounded tmpfs inside the private namespace is writable.
"""
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import unittest
import wave

SIZE = 32 * 1024 * 1024
DEV_RUN = Path(__file__).resolve().parents[1] / "tools/dev_run.sh"


class Upgrade(unittest.TestCase):
    def command(self, *args, fail=False):
        result = subprocess.run(args, capture_output=True, timeout=30)
        if fail:
            self.assertGreater(result.returncode, 0, (args, result.stderr))
        else:
            self.assertEqual(result.returncode, 0, (args, result.stderr))
        return result

    def window(self, build, *tracks):
        self.command("bash", DEV_RUN, self.home, build / "arietta", "--state", self.state,
                     "--silent", "--no-mpris", "--quit-after", "0.8", *tracks)

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=ROOT)
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.home = self.work / "source ü"
        self.home.mkdir()
        self.db = self.home / "library.db"
        self.state = self.home / "session.json"
        self.saved = self.work / "saved"
        self.restored = self.work / "restored"
        self.upgrade = [NEW / "arietta-library", "--db", self.db, "status"]
        self.create = [NEW / "arietta-library", "--db", self.db, "backup", "create", self.saved, "--state", self.state]
        self.restore = [NEW / "arietta-library", "backup", "restore", self.saved, self.restored]

        music = self.work / "Music" / "Fixture Band - Test Album (2026)"
        music.mkdir(parents=True)
        self.paths = [str(music / name) for name in ("02 - Two.wav", "01 - One.wav")]
        for path in self.paths:
            with wave.open(path, "wb") as track:
                track.setparams((1, 2, 8000, 0, "NONE", ""))
                track.writeframes(bytes(30 * 16000))
        released = [OLD / "arietta-library", "--db", self.db]
        self.command(*released, "add", music.parent)
        playlist = self.work / "order.m3u"
        playlist.write_text("\n".join(self.paths) + "\n")
        self.command(*released, "import", playlist, "Ordered")
        self.window(OLD, *self.paths)
        self.session = json.loads(self.state.read_bytes())
        self.queue = json.loads((self.home / "session.json.queue").read_bytes())
        self.assertEqual([x["path"] for x in self.queue], self.paths)

        # Seed personal data in the released schema. A large picture makes the
        # backup and restore run out of space after staging has already begun.
        picture = self.home / "pictures/front.jpg"
        picture.parent.mkdir()
        self.picture = bytes(range(256)) * 4096
        picture.write_bytes(self.picture)
        with closing(sqlite3.connect(self.db)) as db:
            self.old_schema = db.execute("PRAGMA user_version").fetchone()[0]
            self.assertIn(self.old_schema, (17, 19, 20, 21))
            self.copy = self.home / f"library.db.before-v{self.old_schema}"
            db.execute("UPDATE tracks SET rating=9, play_count=1 WHERE id=1")
            db.execute("INSERT INTO listens(at,track,seconds,counted) VALUES(1,1,30,1)")
            db.execute("INSERT INTO track_edits VALUES(1,'title','Edited')")
            db.execute("INSERT INTO track_edits VALUES(1,'picture',?)", (str(picture),))
            db.execute("UPDATE albums SET cover=?", (str(picture),))
            db.commit()
        self.check_db(self.db, self.old_schema)

    def check_db(self, path, version):
        self.assertTrue(path.is_file())
        with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
            def rows(sql):
                return db.execute(sql).fetchall()
            self.assertEqual(rows("PRAGMA integrity_check"), [("ok",)])
            self.assertEqual(rows("PRAGMA foreign_key_check"), [])
            self.assertEqual(rows("PRAGMA user_version"), [(version,)])
            self.assertEqual(rows("SELECT rating,play_count FROM tracks WHERE id=1"), [(9, 1)])
            self.assertEqual(rows("SELECT track,seconds,counted FROM listens"), [(1, 30, 1)])
            self.assertEqual(rows("SELECT name FROM playlists"), [("Ordered",)])
            self.assertEqual(rows("SELECT path FROM playlist_items ORDER BY position"), [(p,) for p in self.paths])
            cover = path.parent / "pictures/front.jpg"
            self.assertEqual(rows("SELECT DISTINCT cover FROM albums"), [(str(cover),)])
            self.assertEqual(rows("SELECT field,value FROM track_edits ORDER BY field"), [("picture", str(cover)), ("title", "Edited")])
            self.assertEqual(cover.read_bytes(), self.picture)

    def check_profile(self, folder):
        self.check_db(folder / "library.db", 21)
        state = json.loads((folder / "session.json").read_bytes())
        for key in ("index", "repeat", "shuffle"):
            self.assertEqual(state[key], self.session[key])
        self.assertEqual(json.loads((folder / "session.json.queue").read_bytes()), self.queue)

    @contextmanager
    def low_space(self, left):
        filler = self.work / "filler"
        try:
            with filler.open("xb") as out:
                usage = shutil.disk_usage(self.work)
                self.assertEqual(usage.total, SIZE)
                os.posix_fallocate(out.fileno(), 0, usage.free - left)
            yield
        finally:
            filler.unlink(missing_ok=True)

    def test_release_to_current(self):
        self.window(NEW)
        self.check_profile(self.home)
        if self.old_schema < 21:
            self.check_db(self.copy, self.old_schema)
        self.command(*self.create)
        self.command(*self.restore)
        self.check_profile(self.restored)

    def test_full_during_upgrade(self):
        if self.old_schema == 21:
            self.skipTest("that release has the library of now")
        previous = self.home / "library.db.before-v16"
        previous.write_bytes(b"previous")
        with self.low_space(152 * 1024):
            self.command(*self.upgrade, fail=True)
        self.assertEqual(previous.read_bytes(), b"previous")
        self.assertFalse(self.copy.exists())
        self.assertFalse(Path(str(self.copy) + ".part").exists())
        self.check_db(self.db, self.old_schema)
        self.command(*self.upgrade)
        self.check_db(self.copy, self.old_schema)
        self.check_profile(self.home)

    def test_full_after_copy_before_commit(self):
        if self.old_schema == 21:
            self.skipTest("that release has the library of now")
        # Size the snapshot using the host's SQLite page size. Allow 32 KiB
        # for shared memory but too little for the changes in the WAL.
        probe = self.work / "size.db"
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("VACUUM INTO ?", (str(probe),))
        with self.low_space(probe.stat().st_size + 40 * 1024):
            self.command(*self.upgrade, fail=True)
        self.check_db(self.copy, self.old_schema)
        self.check_db(self.db, self.old_schema)
        self.command(*self.upgrade)
        self.check_profile(self.home)

    def test_full_during_backup_and_restore(self):
        self.command(*self.upgrade)
        for action, dest in [(self.create, self.saved), (self.restore, self.restored)]:
            with self.low_space(640 * 1024):
                self.command(*action, fail=True)
            self.assertFalse(dest.exists())
            self.assertEqual(list(self.work.glob(".arietta-*")), [])
            self.check_profile(self.home)
            self.command(*action)
        self.check_profile(self.restored)


if __name__ == "__main__":
    if len(sys.argv) == 3:
        with tempfile.TemporaryDirectory() as mount:
            raise SystemExit(subprocess.call([
                "bwrap", "--ro-bind", "/", "/", "--dev", "/dev", "--unshare-net",
                "--size", str(SIZE), "--tmpfs", mount, "--setenv", "HOME", mount,
                "--setenv", "TMPDIR", mount, "--setenv", "ARIETTA_CD_DRIVES", "",
                sys.executable, "-B", __file__, *sys.argv[1:], mount]))
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    OLD, NEW, ROOT = map(lambda path: Path(path).resolve(), sys.argv[1:])
    unittest.main(argv=sys.argv[:1], verbosity=2)
