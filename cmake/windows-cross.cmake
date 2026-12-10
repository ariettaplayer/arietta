# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Building Arietta for Windows on Linux, with the MinGW-w64 compilers (UCRT, as Arch's
# mingw-w64-gcc is) and the Windows builds of the libraries that MSYS2 makes for its UCRT64
# environment, unpacked by tools/msys2_fetch.py into ARIETTA_WINDOWS_ROOT (a folder; the
# libraries are in its "ucrt64" folder). See docs/development.md, "Portability".
#
#   python3 -I tools/msys2_fetch.py R ffmpeg taglib sqlite gtest uchardet libiconv
#   cmake -S . -B build-windows -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-cross.cmake -DARIETTA_WINDOWS_ROOT=R
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(ARIETTA_TRIPLE x86_64-w64-mingw32)
set(CMAKE_C_COMPILER ${ARIETTA_TRIPLE}-gcc)
set(CMAKE_CXX_COMPILER ${ARIETTA_TRIPLE}-g++)
set(CMAKE_RC_COMPILER ${ARIETTA_TRIPLE}-windres)

# Also for the checks CMake makes with small programs of its own.
if(NOT ARIETTA_WINDOWS_ROOT)
  set(ARIETTA_WINDOWS_ROOT "$ENV{ARIETTA_WINDOWS_ROOT}")
endif()
if(NOT ARIETTA_WINDOWS_ROOT)
  message(FATAL_ERROR "ARIETTA_WINDOWS_ROOT: the folder with the Windows builds of the libraries (tools/msys2_fetch.py)")
endif()
set(ENV{ARIETTA_WINDOWS_ROOT} "${ARIETTA_WINDOWS_ROOT}")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ARIETTA_WINDOWS_ROOT)

set(CMAKE_FIND_ROOT_PATH "${ARIETTA_WINDOWS_ROOT}/ucrt64" /usr/${ARIETTA_TRIPLE})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# pkg-config reads the libraries' own descriptions; their prefix is "/ucrt64".
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${ARIETTA_WINDOWS_ROOT}")
set(ENV{PKG_CONFIG_LIBDIR} "${ARIETTA_WINDOWS_ROOT}/ucrt64/lib/pkgconfig:${ARIETTA_WINDOWS_ROOT}/ucrt64/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
