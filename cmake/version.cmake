# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Writes the header that says which commit a build was made from (src/engine/version.cpp reads
# it). Run at every build, not when the build is set up, so that it is never the commit of some
# earlier day; the file is only replaced when the words change, so nothing is compiled again for
# nothing. Sources that are not a git checkout (a release's tarball) have no commit to name.
#   cmake -DSRC=<source folder> -DOUT=<header> -P version.cmake
set(commit "")
if(EXISTS "${SRC}/.git")
  execute_process(COMMAND git -C "${SRC}" describe --always --dirty --abbrev=7
                  OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE result)
  if(NOT result EQUAL 0)
    set(commit "")
  endif()
endif()
file(WRITE "${OUT}.new" "#define ARIETTA_COMMIT \"${commit}\"\n")
file(COPY_FILE "${OUT}.new" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.new")
