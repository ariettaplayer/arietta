#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Puts Arietta for Windows into a folder that runs on a Windows computer as it is.

    python3 -I tools/windows_package.py BUILD ROOT OUT [--zip] [--ffmpeg TARBALL]

BUILD is a build folder made with cmake/windows-cross.cmake, ROOT the folder of the libraries
(tools/msys2_fetch.py), OUT the folder to make (it must not exist yet). Into it go:

- the programs (arietta.exe, arietta-play.exe, arietta-library.exe, arietta-endpoint.exe, and
  arietta-probe.exe, the helper that reads files for the library, which must lie beside them),
  without their debug information;
- every DLL they need, and the DLLs those need, from ROOT or the cross compiler's own; what is
  found in neither is taken to be part of Windows, and listed in OUT/windows-dlls.txt to be
  looked over;
- Qt's plugins that a window, pictures, HTTPS and the network's state need on Windows, and the
  QML modules the app imports (and those they import), with a qt.conf that says where they are;
- the licence texts: Arietta's, and those of the MSYS2 packages whose files were taken along,
  with libraries.txt naming each package and its version (their sources are MSYS2's source
  packages of those names);
- the sources of this build (source/): what the public repository holds of the commit, checked
  for the words of never-public as tools/publish.sh does, since the programs carry GPL code of
  others. So the working tree must have no uncommitted changes, and the build must be of HEAD;
- README.txt, for whoever is given the folder.

--zip also makes OUT.zip. --ffmpeg names the source tarball of an FFmpeg built for Arietta
with packaging/ffmpeg/configure.sh and installed into ROOT (in place of MSYS2's, which carries
far more than a player needs): its DLLs are then taken as that build, and the tarball, the
script and the configuration the DLLs record go into source/, its licence into licences.
Nothing is run; the cross compiler's objdump reads what each file needs.
"""

import os
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import source_archive  # noqa: E402

PROGRAMS = ['arietta.exe', 'arietta-play.exe', 'arietta-library.exe', 'arietta-endpoint.exe', 'arietta-probe.exe']
TRIPLE = 'x86_64-w64-mingw32'
# Qt's plugins: (folder, files). Only what a window, pictures, HTTPS and the network's state need.
PLUGINS = [
    ('platforms', ['qwindows.dll', 'qoffscreen.dll']),       # the second for --shot, which draws without a screen
    ('styles', ['qmodernwindowsstyle.dll']),                 # the menu of the icon by the clock is a widget
    ('imageformats', ['qjpeg.dll', 'qgif.dll', 'qico.dll', 'qsvg.dll', 'qwebp.dll', 'qtiff.dll']),
    ('iconengines', ['qsvgicon.dll']),
    ('tls', ['qschannelbackend.dll', 'qcertonlybackend.dll']),   # HTTPS through Windows' own (the catalogue)
    ('networkinformation', ['qnetworklistmanager.dll']),
]
# The QML modules: folders under qml/, each with everything in it, except the folders named after it.
QML = [
    ('QtQml', []),
    ('QtQuick', ['Controls', 'Dialogs', 'Effects', 'LocalStorage', 'NativeStyle', 'Particles', 'Shapes', 'VectorImage', 'tooling']),
    ('QtQuick/Controls', ['designer', 'FluentWinUI3', 'Fusion', 'Imagine', 'Material', 'Universal', 'Windows', 'Native']),
    ('QtQuick/Dialogs', []),
    ('QtQuick/Shapes', []),
    ('QtQuick/Effects', []),
]
QT_CONF = """[Paths]
Prefix = .
Plugins = plugins
QmlImports = qml
Qml2Imports = qml
"""


def needs(path):
    """The DLLs a program or DLL names in its imports."""
    out = subprocess.run([TRIPLE + '-objdump', '-p', path], check=True, capture_output=True, text=True).stdout
    return re.findall(r'DLL Name: (\S+)', out)


def copy_tree(source, target, leave_out):
    os.makedirs(target, exist_ok=True)
    for name in sorted(os.listdir(source)):
        s, t = os.path.join(source, name), os.path.join(target, name)
        if os.path.isdir(s):
            if name not in leave_out:
                copy_tree(s, t, [])
        else:
            shutil.copy2(s, t)


README = """Arietta {version} for Windows

Installed (by the installer, arietta-{version}-windows-setup.exe), Arietta is in the Start menu, among
the programs "Open with" offers for the kinds of file it plays, with "Play with Arietta" and
"Add to Arietta's queue" in the menus of those files and of folders, and under Settings, Apps,
where it is uninstalled (the library and the settings stay unless you say otherwise). It is
installed for you alone and asks for no administrator.
As a folder (the zip), start arietta.exe, and keep the folder together: the programs need the
files beside them.

Windows may say "Windows protected your PC", because the program is not signed:
choose "More info", then "Run anyway".

The media keys of the keyboard work also while another window is in front, and Windows shows
what plays where it shows media (above the volume, in the quick settings, on the lock screen).
Not there yet on Windows: notifications.

A sound device with an ASIO\u00ae driver of its own is among the outputs (Settings, Output; on
the command line "arietta-play --asio DRIVER"): two channels on the driver's first two outputs,
and native DSD where the driver takes it. ASIO is a registered trademark of Steinberg Media
Technologies GmbH.

arietta-play.exe and arietta-library.exe are the programs for the command line
(arietta-play --help). "arietta-play --outputs" lists the sound devices, and
"arietta-play --report" tells what Arietta sees of one, for reports of faults.
"arietta-library rip --to FOLDER --drive D:" rips the audio CD in drive D: into FOLDER, with
a log beside the files ("arietta-library --help" says more). If its second line says "plain
reads only", Windows did not let Arietta send the drive commands: start it from a command
prompt opened as administrator to have the drive's error pointers and sub-channel.

arietta-endpoint.exe makes this computer an endpoint for Arietta on another one: it plays what
that Arietta sends it through one of its outputs ("arietta-endpoint --outputs" lists them) and
shows six figures to pair it with that Arietta, once. An output is named by a word of its name
that only it has ("arietta-endpoint --direct usb", or "--asio usb" through an ASIO driver), or
by its id in quotes as the list has it. Windows asks whether to let it reach the network: the
private network is enough.

Arietta is free software under the GNU General Public License, version 3 or later
(licences). These programs are built with Steinberg's ASIO SDK, which Arietta uses under
version 3 of that licence, and so are under version 3 (GPL-3.0-only). The sources of this very
build are in the folder source; the project is at
https://github.com/ariettaplayer/arietta
The libraries beside the programs were built by MSYS2 (https://www.msys2.org){ffmpeg}.
libraries.txt names each with its version, their licences are in licences\\libraries, and
their sources are MSYS2's source packages of those names: https://repo.msys2.org/mingw/sources/
"""
FFMPEG_DLL = re.compile(r'(avcodec|avformat|avutil|swresample)-[0-9]+\.dll$', re.I)


def packages_of(root):
    """For every file the MSYS2 packages unpacked into ROOT, the package's name and version."""
    owner = {}
    folder = os.path.join(root, 'packages')
    record = os.path.join(root, 'unpacked.txt')
    if not os.path.exists(record):
        sys.exit('%s is not there: fetch the libraries again with tools/msys2_fetch.py (it says which of its packages it unpacked)' % record)
    unpacked = set(open(record).read().split())
    for name in sorted(os.listdir(folder)):
        if name not in unpacked:
            continue
        m = re.match(r'mingw-w64-ucrt-x86_64-(.+)-([^-]+-[^-]+)-any\.pkg\.tar\.zst$', name)
        if not m:
            continue
        listed = subprocess.run(['tar', '--zstd', '-t', '-f', os.path.join(folder, name)], check=True, capture_output=True, text=True).stdout
        for path in listed.splitlines():
            owner[os.path.normpath(os.path.join(root, path))] = (m.group(1), m.group(2))
    return owner


def ffmpeg_configuration(dll):
    """The options FFmpeg was configured with, as its DLL records them."""
    data = open(dll, 'rb').read()
    at = data.find(b'--prefix=')
    return data[at:data.index(b'\0', at)].decode() if at >= 0 else '(not recorded)'


# What Arietta writes with (the converter and the ripper: FLAC, ALAC and AAC in .m4a, WAV, Opus,
# MP3 where the encoders are there), and what only the tests make their material with.
# What the ripper and the converter write: FLAC, ALAC and AAC (in MP4), WAV, Opus and MP3 (the
# last two through libopus and LAME: windows-preview-10 was built without them, and offered neither).
NEEDED = {'encoder': {'flac', 'alac', 'aac', 'pcm_s16le', 'pcm_s24le', 'libopus', 'libmp3lame'}, 'muxer': {'flac', 'ipod', 'wav', 'opus', 'mp3'},
          'protocol': {'subfile'}, 'demuxer': {'mpegps'}}
FOR_TESTS = {'encoder': {'ac3', 'eac3', 'dca', 'truehd', 'mp2'}, 'muxer': {'spdif', 'matroska'}}


def ffmpeg_enables(configuration, kind):
    """The components of one kind an FFmpeg configuration enables by name."""
    names = set()
    for value in re.findall(r"--enable-%s=('[^']*'|\S+)" % kind, configuration):
        names.update(value.strip("'").split(','))
    return names


def check_ffmpeg(configuration):
    """Refuses an FFmpeg the package must not carry: one that cannot write what Arietta writes
    (an FFmpeg configured with an older ffmpeg-configure.sh made a package whose ripper could
    write no FLAC; one without the subfile protocol plays no DVD image), or one built with the tests' material."""
    for kind in ('encoder', 'muxer', 'protocol', 'demuxer'):
        missing = NEEDED[kind] - ffmpeg_enables(configuration, kind)
        if missing:
            sys.exit('this FFmpeg has no %s %s: configure it anew with packaging/ffmpeg/configure.sh'
                     ' (with --enable-libopus --enable-libmp3lame)' % (kind, ', '.join(sorted(missing))))
        extra = FOR_TESTS.get(kind, set()) & ffmpeg_enables(configuration, kind)
        if extra:
            sys.exit('this FFmpeg was built --for-tests (%s %s): the package carries one without' % (kind, ', '.join(sorted(extra))))


def main(build, root, out, make_zip, ffmpeg=None):
    if os.path.exists(out):
        sys.exit('%s is there already' % out)
    lib = os.path.join(root, 'ucrt64')
    places = [os.path.join(lib, 'bin'), os.path.join('/usr', TRIPLE, 'bin')]
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    with open(os.path.join(here, 'CMakeLists.txt')) as f:
        version = re.search(r'project\(arietta VERSION ([0-9.]+)', f.read()).group(1)
    os.makedirs(out)
    commit = source_archive.make(here, 'HEAD', os.path.join(out, 'source'), version)
    taken = []   # what came from ROOT, for its licences
    for p in PROGRAMS:
        shutil.copy2(os.path.join(build, p), os.path.join(out, p))
        subprocess.run([TRIPLE + '-strip', '--strip-all', os.path.join(out, p)], check=True)   # debug information and symbols stay in BUILD
    qt = os.path.join(lib, 'share', 'qt6')
    for folder, files in PLUGINS:
        os.makedirs(os.path.join(out, 'plugins', folder), exist_ok=True)
        for f in files:
            shutil.copy2(os.path.join(qt, 'plugins', folder, f), os.path.join(out, 'plugins', folder, f))
            taken.append(os.path.join(qt, 'plugins', folder, f))
    for folder, leave_out in QML:
        copy_tree(os.path.join(qt, 'qml', folder), os.path.join(out, 'qml', folder), leave_out)
        taken.append(os.path.join(qt, 'qml', folder, 'qmldir'))
    with open(os.path.join(out, 'qt.conf'), 'w', newline='\r\n') as f:
        f.write(QT_CONF)

    # Every DLL that something in the folder needs, and what those need.
    windows, seen = set(), set()
    todo = [os.path.join(d, f) for d, _, fs in os.walk(out) for f in fs if f.lower().endswith(('.exe', '.dll'))]
    while todo:
        for name in needs(todo.pop()):
            key = name.lower()
            if key in seen:
                continue
            seen.add(key)
            found = next((os.path.join(p, n) for p in places if os.path.isdir(p) for n in os.listdir(p) if n.lower() == key), None)
            if found is None:
                windows.add(name)
                continue
            target = os.path.join(out, os.path.basename(found))
            shutil.copy2(found, target)
            taken.append(found)
            todo.append(target)
    with open(os.path.join(out, 'windows-dlls.txt'), 'w') as f:
        f.write('\n'.join(sorted(windows, key=str.lower)) + '\n')

    shutil.copytree(os.path.join(here, 'LICENSES'), os.path.join(out, 'licences'))
    owner = packages_of(root)
    used, compiler, ours = set(), set(), []
    for path in taken:
        path = os.path.normpath(path)
        if path in owner:
            used.add(owner[path])
        elif ffmpeg and FFMPEG_DLL.match(os.path.basename(path)):
            ours.append(path)
        elif path.startswith(os.path.join('/usr', TRIPLE)):
            compiler.add(os.path.basename(path))
        else:
            sys.exit('%s: from no package of %s' % (path, root))
    lines = ['The libraries beside the programs, as MSYS2 builds them for Windows (UCRT64): the',
             'package, its version. Their sources: https://repo.msys2.org/mingw/sources/',
             'mingw-w64-NAME-VERSION.src.tar.zst. Their licences: licences\\libraries\\NAME.', '']
    for name, ver in sorted(used):
        lines.append('%s %s' % (name, ver))
        # Its licence: MSYS2's packages have it, but for some, whose licences (from the libraries' own
        # sources) are kept here. A library without one is not taken along unsaid.
        for lic in (os.path.join(root, 'ucrt64', 'share', 'licenses', name), os.path.join(here, 'packaging', 'windows', 'licences', name)):
            if os.path.isdir(lic) and os.listdir(lic):
                shutil.copytree(lic, os.path.join(out, 'licences', 'libraries', name))
                break
        else:
            sys.exit('%s: no licence of it in MSYS2\'s package; put the one from its sources into packaging/windows/licences/%s' % (name, name))
    if compiler:
        lines += ['', 'From the compiler (MinGW-w64 GCC %s): %s.' % (subprocess.run([TRIPLE + '-gcc', '-dumpversion'], check=True, capture_output=True, text=True).stdout.strip(), ', '.join(sorted(compiler))),
                  "GCC's runtime libraries are under the GNU GPL version 3 with the GCC Runtime Library Exception",
                  '(https://www.gnu.org/licenses/gcc-exception-3.1.html); winpthreads under its own licence',
                  '(licences\\libraries\\winpthreads).']
        # (copytree fails where it is not there, as it should)
        shutil.copytree('/usr/share/licenses/mingw-w64-winpthreads', os.path.join(out, 'licences', 'libraries', 'winpthreads'))
    if ours:
        # FFmpeg as built for Arietta: its sources, how it was configured, its licence.
        base = os.path.basename(ffmpeg)
        shutil.copy2(ffmpeg, os.path.join(out, 'source', base))
        with open(os.path.join(out, 'source', 'ffmpeg-configure.sh'), 'w') as f:
            f.write(subprocess.run(['git', '-C', here, 'show', 'HEAD:packaging/ffmpeg/configure.sh'], check=True, capture_output=True, text=True).stdout)
        avutil = next(p for p in ours if os.path.basename(p).lower().startswith('avutil'))
        check_ffmpeg(ffmpeg_configuration(avutil))
        with open(os.path.join(out, 'source', 'ffmpeg-configuration.txt'), 'w', newline='\r\n') as f:
            f.write('FFmpeg was configured for these DLLs with (from ffmpeg-configure.sh):\n\n%s\n' % ffmpeg_configuration(avutil))
        top = re.sub(r'\.tar\.[a-z0-9]+$', '', base)
        with tarfile.open(ffmpeg) as t:
            licence = t.extractfile(top + '/COPYING.LGPLv2.1').read()
        os.makedirs(os.path.join(out, 'licences', 'libraries', 'ffmpeg'))
        with open(os.path.join(out, 'licences', 'libraries', 'ffmpeg', 'COPYING.LGPLv2.1'), 'wb') as f:
            f.write(licence)
        lines += ['', '%s, built for Arietta (%s): LGPL version 2.1 or later. Its sources and the way it' % (top.replace('-', ' '), ', '.join(sorted(os.path.basename(p) for p in ours))),
                  'was configured are in the folder source; its licence: licences\\libraries\\ffmpeg.']
    with open(os.path.join(out, 'libraries.txt'), 'w', newline='\r\n') as f:
        f.write('\n'.join(lines) + '\n')
    with open(os.path.join(out, 'README.txt'), 'w', newline='\r\n', encoding='utf-8') as f:
        f.write(README.format(version=version, ffmpeg=', FFmpeg for Arietta' if ours else ''))
    if make_zip:
        with zipfile.ZipFile(out + '.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for d, _, fs in os.walk(out):
                for f in sorted(fs):
                    path = os.path.join(d, f)
                    z.write(path, os.path.join(os.path.basename(out), os.path.relpath(path, out)))
    size = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(out) for f in fs)
    print('%s: Arietta %s (%s), %d DLLs taken along, %d from Windows, %d packages of MSYS2%s, %.0f MiB' % (out, version, commit, len(seen) - len(windows), len(windows), len(used), ', FFmpeg built for it' if ours else '', size / 2**20))


if __name__ == '__main__':
    args, ffmpeg = sys.argv[1:], None
    if '--ffmpeg' in args:
        at = args.index('--ffmpeg')
        if at + 1 >= len(args):
            sys.exit(__doc__)
        ffmpeg = os.path.abspath(args[at + 1])
        del args[at:at + 2]
    make_zip = '--zip' in args
    args = [a for a in args if a != '--zip']
    if len(args) != 3:
        sys.exit(__doc__)
    main(*args, make_zip=make_zip, ffmpeg=ffmpeg)
