#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""The sources of a build that is given to others, as a tarball.

    python3 -I tools/source_archive.py OUT_FOLDER [COMMIT]

What the public repository holds of COMMIT (default HEAD): the paths of tools/public-files.txt,
checked for the words of never-public as tools/publish.sh checks them. A build of Arietta given
to anybody (the Windows folder, a Flatpak) carries GPL code of others, so its sources go with it:
this tarball, made from the very commit the build is of. With HEAD the working tree must have no
uncommitted changes to tracked files, or the tarball would not be the sources of the build.
Writes OUT_FOLDER/arietta-VERSION-COMMIT.tar.gz and prints its path.
"""
import gzip
import os
import re
import subprocess
import sys
import tempfile


def git(here, *args, binary=False):
    return subprocess.run(['git', '-C', here] + list(args), check=True, capture_output=True, text=not binary).stdout


def make(here, commit, out, version=None):
    """Writes the tarball into the folder OUT and gives back the commit's short name."""
    if commit == 'HEAD' and git(here, 'status', '--porcelain', '--untracked-files=no').strip():
        sys.exit('uncommitted changes: the sources given along would not be those of the build')
    short = git(here, 'rev-parse', '--short=7', commit + '^{commit}').strip()
    if version is None:
        version = re.search(r'project\(arietta VERSION ([0-9.]+)', git(here, 'show', commit + ':CMakeLists.txt')).group(1)
    never = os.path.join(git(here, 'rev-parse', '--path-format=absolute', '--git-common-dir').strip(), 'info', 'never-public')
    if not os.path.isfile(never) or os.path.getsize(never) == 0:
        sys.exit('%s is missing: without it no sources are given along' % never)
    paths = [l.strip() for l in git(here, 'show', commit + ':tools/public-files.txt').splitlines()
             if l.strip() and not l.lstrip().startswith('#')]
    prefix = 'arietta-%s-%s' % (version, short)
    tar = git(here, 'archive', '--format=tar', '--prefix=%s/' % prefix, commit, '--', *paths, binary=True)
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(['tar', '-x', '-C', tmp], input=tar, check=True)
        with open(never) as f:
            words = '\n'.join(l.rstrip('\n') for l in f if l.strip() and not l.lstrip().startswith('#'))
        found = subprocess.run(['grep', '-r', '-I', '-n', '-i', '-E', '-f', '-', tmp], input=words, capture_output=True, text=True)
        # (Which file and which line, not what stands there. Lines that were decided on, "FILE:LINE" in agreed-public beside it, pass as they are.)
        agreed = os.path.join(os.path.dirname(never), 'agreed-public')
        passes = open(agreed).read().splitlines() if os.path.isfile(agreed) else []
        where = [l.replace(tmp + '/' + prefix + '/', '').split(':', 2) for l in found.stdout.splitlines()]
        where = [w for w in where if w[0] + ':' + w[-1] not in passes]
        if where:
            sys.exit('words of never-public in the sources:\n' + '\n'.join(':'.join(w[:2]) for w in where))
        # 1: looked through and nothing found. A line grep cannot read finds none of the words.
        if found.returncode > 1 or not words.strip():
            sys.exit('%s cannot be read as patterns: without it no sources are given along\n%s' % (never, found.stderr[:300]))
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, prefix + '.tar.gz')
    # mtime 0 and no name in the gzip head: the same commit gives the same bytes.
    with open(path, 'wb') as raw, gzip.GzipFile(fileobj=raw, mode='wb', compresslevel=9, mtime=0, filename='') as f:
        f.write(tar)
    return short


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = sys.argv[1]
    commit = sys.argv[2] if len(sys.argv) == 3 else 'HEAD'
    short = make(here, commit, out)
    version = re.search(r'project\(arietta VERSION ([0-9.]+)', git(here, 'show', commit + ':CMakeLists.txt')).group(1)
    print(os.path.join(out, 'arietta-%s-%s.tar.gz' % (version, short)))
