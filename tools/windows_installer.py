#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes Arietta's installer for Windows from a folder that tools/windows_package.py made:

    tools/windows_installer.py FOLDER OUT.exe [--try BUILD ROOT]

--try installs it under Wine (tools/windows_tests.sh, the prefix of BUILD), silently: every file
of FOLDER must be there as it is and the registry say what the installer writes; installs it
again over itself (an update: the installation before is uninstalled first, a file of the
user's in the folder stays); runs the installed arietta-play.exe; uninstalls it, after which
nothing of it may be left but that file of the user's, and the library is not touched.

The installer is packaging/windows/arietta.nsi (read its head first): for the user who runs it,
no administrator, the folder's files exactly as they are, Arietta in "Open with" for every kind
of file it plays, an uninstaller that takes away exactly those files.

NSIS (makensis) runs in a container of Debian 13 with Debian's nsis package (the podman image
arietta-nsis:debian-13, made the first time; nothing is installed on this computer), without
network. Written beside a copy of arietta.nsi in a scratch folder:
- files.nsh, unfiles.nsh: every file of FOLDER put in place, and taken away again, folder by
  folder (the uninstaller removes nothing else: not what somebody put into the folder);
- kinds.nsh: the kinds of file, read from the program's own lists (is_audio_file in
  src/library/probe.cpp, is_tracker_module in src/engine/ffmpeg_source.cpp, is_game_music in
  src/engine/game_music.cpp), and the playlists and cue sheets it opens.
"""
import getpass
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMAGE = 'arietta-nsis:debian-13'

# What a kind of file is called, where its ending in capitals is not what it is called.
NAMES = {
    'iso': 'Disc image', 'aif': 'AIFF', 'm4a': 'MPEG-4 audio', 'm4b': 'Audiobook', 'oga': 'Ogg',
    'ape': "Monkey's Audio", 'wv': 'WavPack', 'mka': 'Matroska audio', 'mpc': 'Musepack',
    'ac3': 'Dolby Digital', 'w64': 'Wave64', 'shn': 'Shorten', 'spx': 'Speex', 'dff': 'DSDIFF',
    'cue': 'Cue sheet', 'm3u8': 'M3U', 'vgz': 'VGM', 'nsfe': 'NSF', 'sp2': 'SPC',
}
# What the program opens besides music (library/open_paths.cpp, engine/m3u.h).
LISTS = ['cue', 'm3u', 'm3u8', 'pls', 'xspf']


def endings(path, function):
    """The endings listed in the body of `function` in the source file `path`."""
    text = open(os.path.join(HERE, path), encoding='utf-8').read()
    start = text.find(function)
    if start < 0:
        sys.exit(f'{path}: {function} not found: the installer would not know the kinds of file')
    body = text[start:text.index('\n}', start)]
    found = re.findall(r'"\.([a-z0-9]+)"', body)
    if not found:
        sys.exit(f'{path}: no endings in {function}')
    return found


def kinds():
    seen = []
    for path, function in [('src/library/probe.cpp', 'bool is_audio_file('),
                           ('src/engine/ffmpeg_source.cpp', 'bool is_tracker_module('),
                           ('src/engine/game_music.cpp', 'bool is_game_music(')]:
        for e in endings(path, function):
            if e not in seen:
                seen.append(e)
    return seen + [e for e in LISTS if e not in seen]


def nsis_text(s):
    if '"' in s or '\n' in s:
        sys.exit(f'a name NSIS cannot be given: {s!r}')
    return s.replace('$', '$$')


def version():
    text = open(os.path.join(HERE, 'CMakeLists.txt'), encoding='utf-8').read()
    m = re.search(r'project\(arietta VERSION ([0-9]+\.[0-9]+\.[0-9]+)', text)
    if not m:
        sys.exit('CMakeLists.txt: no version')
    return m.group(1)


def lists(folder):
    """files.nsh and unfiles.nsh for everything in `folder`, and its size in KiB."""
    put, take, folders, size = [], [], [], 0
    for root, dirs, files in os.walk(folder):
        dirs.sort()
        rel = os.path.relpath(root, folder)
        inside = '' if rel == '.' else '\\' + rel.replace('/', '\\')
        folders.append(inside)
        if files:
            put.append(f'SetOutPath "$INSTDIR{nsis_text(inside)}"')
        for name in sorted(files):
            source = os.path.join(root, name)
            size += os.path.getsize(source)
            put.append(f'File "/in/{nsis_text(os.path.relpath(source, folder))}"')
            take.append(f'Delete "$INSTDIR{nsis_text(inside)}\\{nsis_text(name)}"')
    for inside in sorted(folders, key=lambda f: -f.count('\\')):
        if inside:
            take.append(f'RMDir "$INSTDIR{nsis_text(inside)}"')
    return '\n'.join(put) + '\n', '\n'.join(take) + '\n', size // 1024


def main(folder, out):
    folder, out = os.path.abspath(folder), os.path.abspath(out)
    if not os.path.isfile(os.path.join(folder, 'arietta.exe')):
        sys.exit(f'{folder}: no arietta.exe (make the folder with tools/windows_package.py)')
    if subprocess.run(['podman', 'image', 'exists', IMAGE]).returncode != 0:
        recipe = 'FROM docker.io/library/debian:13\nRUN apt-get update && apt-get install -y --no-install-recommends nsis && rm -rf /var/lib/apt/lists/*\n'
        subprocess.run(['nice', 'podman', 'build', '-q', '-t', IMAGE, '-f', '-', '/var/empty'], input=recipe.encode(), check=True)
    with tempfile.TemporaryDirectory(prefix='arietta-installer-') as work:
        shutil.copy(os.path.join(HERE, 'packaging/windows/arietta.nsi'), work)
        shutil.copy(os.path.join(HERE, 'branding/icons/windows/arietta.ico'), work)
        files, unfiles, size = lists(folder)
        open(os.path.join(work, 'files.nsh'), 'w', encoding='utf-8').write(files)
        open(os.path.join(work, 'unfiles.nsh'), 'w', encoding='utf-8').write(unfiles)
        kinds_nsh = ''.join(f'!insertmacro ${{KIND}} {e} "{nsis_text(NAMES.get(e, e.upper()))}"\n' for e in kinds())
        open(os.path.join(work, 'kinds.nsh'), 'w', encoding='utf-8').write(kinds_nsh)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        command = ['nice', 'podman', 'run', '--rm', '--network=none',
                   '-v', f'{work}:/work', '-v', f'{folder}:/in:ro', '-v', f'{os.path.dirname(out)}:/out', IMAGE,
                   'makensis', '-V2', '-WX', f'-DVERSION={version()}', '-DSOURCE=/in', f'-DOUT=/out/{os.path.basename(out)}',
                   '-DICON=/work/arietta.ico', f'-DSIZE_KB={size}', '/work/arietta.nsi']
        subprocess.run(command, check=True)
    print(f'{out}: {os.path.getsize(out) / 1048576:.1f} MiB, {len(kinds())} kinds of file, Arietta {version()}')


def wine(build, root, *args, check=True):
    run = subprocess.run([os.path.join(HERE, 'tools/windows_tests.sh'), build, root, *args],
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=600)
    if check and run.returncode != 0:
        sys.exit(f'under Wine: {" ".join(args)} ended with {run.returncode}')
    return run.returncode, run.stdout.decode('utf-8', 'replace')


def try_it(folder, installer, build, root):
    # Wine names the prefix's user after the user of this computer.
    users, user = os.path.join(build, 'wine', 'prefix', 'drive_c', 'users'), getpass.getuser()
    if not os.path.isdir(os.path.join(users, user)):
        wine(build, root, '--builtin', 'reg', 'query', 'HKCU')       # makes the prefix
    local = os.path.join(users, user, 'AppData', 'Local')
    there, windows_there = os.path.join(local, 'Programs', 'Arietta'), f'C:\\users\\{user}\\AppData\\Local\\Programs\\Arietta'
    library = os.path.join(local, 'Arietta', 'library.db')
    os.makedirs(os.path.dirname(library), exist_ok=True)
    if not os.path.exists(library):
        open(library, 'wb').close()
    library_before = open(library, 'rb').read()
    shutil.rmtree(there, ignore_errors=True)

    def files(top, leave=()):
        found = {}
        for r, _, fs in os.walk(top):
            for f in fs:
                rel = os.path.relpath(os.path.join(r, f), top)
                if rel not in leave:
                    found[rel] = open(os.path.join(r, f), 'rb').read()
        return found

    def keys():
        found = []
        for key in ['Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Arietta', 'Software\\Arietta',
                    'Software\\Classes\\Arietta.flac', 'Software\\Classes\\Applications\\arietta.exe',
                    'Software\\Classes\\Directory\\shell\\Arietta.Play', 'Software\\Classes\\Directory\\shell\\Arietta.Queue',
                    'Software\\Classes\\SystemFileAssociations\\.dsf\\shell\\Arietta.Queue',
                    'Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\arietta.exe']:
            if wine(build, root, '--builtin', 'reg', 'query', 'HKCU\\' + key, check=False)[0] == 0:
                found.append(key)
        return found

    wine(build, root, installer, '/S')
    want = files(folder)
    got = files(there, leave={'uninstall.exe'})
    if got != want:
        sys.exit(f'installed: {len(got)} files, {sum(got[k] != want.get(k) for k in got)} not as in the folder; the folder has {len(want)}')
    if len(keys()) != 8:
        sys.exit(f'installed: the registry has {keys()}')
    _, said = wine(build, root, '--builtin', 'reg', 'query', 'HKCU\\Software\\Classes\\Arietta.flac\\shell\\open\\command')
    if f'"{windows_there}\\arietta.exe" --together "%1"' not in said:
        sys.exit(f'installed: the command of a FLAC file is not as meant: {said}')
    print(f'installed under Wine: {len(got)} files as in the folder, the registry as meant')
    desktop = os.path.join(users, user, 'Desktop', 'Arietta.lnk')
    if os.path.exists(desktop):
        sys.exit('installed: a shortcut on the desktop, which was not asked for')
    open(os.path.join(there, 'a-file-of-the-users.txt'), 'w').write('mine')
    # A shortcut on the desktop stays through an update (its uninstaller takes it away).
    os.makedirs(os.path.dirname(desktop), exist_ok=True)
    open(desktop, 'wb').close()
    wine(build, root, installer, '/S')
    if not os.path.exists(desktop) or os.path.getsize(desktop) == 0:
        sys.exit('installed again: the shortcut on the desktop was not made anew')
    if files(there, leave={'uninstall.exe', 'a-file-of-the-users.txt'}) != want or not os.path.exists(os.path.join(there, 'a-file-of-the-users.txt')):
        sys.exit("installed again: not every file as in the folder, or the file of the user's gone")
    _, said = wine(build, root, os.path.join(there, 'arietta-play.exe'), '--version')
    if 'arietta-play' not in said:
        sys.exit(f'the installed arietta-play.exe said: {said!r}')
    print(f'installed again over itself, the desktop shortcut kept; the installed program says: {said.strip()}')
    # In place (as an update runs it): started plainly it copies itself to the temporary folder and
    # leaves at once, and the script ends Wine's processes when the first has ended.
    wine(build, root, os.path.join(there, 'uninstall.exe'), '/S', '_?=' + windows_there)
    left = sorted(files(there))
    if left != ['a-file-of-the-users.txt', 'uninstall.exe'] or keys() or os.path.exists(desktop) or os.path.exists(os.path.join(local, '..', 'Roaming', 'Microsoft', 'Windows', 'Start Menu', 'Programs', 'Arietta.lnk')):
        sys.exit(f'uninstalled: left {left}, in the registry {keys()}')
    _, said = wine(build, root, '--builtin', 'reg', 'query', 'HKCU\\Software\\Classes\\.flac\\OpenWithProgids', check=False)
    if 'Arietta' in said:
        sys.exit('uninstalled: Arietta is still in the Open with list of FLAC files')
    if open(library, 'rb').read() != library_before:
        sys.exit('uninstalled: the library was touched')
    shutil.rmtree(there)
    print('uninstalled: nothing left but the file of the user\'s; the library untouched')


if __name__ == '__main__':
    if len(sys.argv) == 6 and sys.argv[3] == '--try':
        main(sys.argv[1], sys.argv[2])
        try_it(os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[4]), os.path.abspath(sys.argv[5]))
    elif len(sys.argv) == 3:
        main(sys.argv[1], sys.argv[2])
    else:
        sys.exit(__doc__)
