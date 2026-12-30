# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.24)
project(arietta VERSION 1.0.0 LANGUAGES C CXX)
# The project's public address, once there is one (docs/releasing.md): the services Arietta asks
# want a way to reach whoever makes a program, and it goes into what Arietta calls itself there.
set(ARIETTA_ADDRESS "" CACHE STRING "The project's public address, told to the services Arietta asks (empty: Arietta's own)")
if(NOT ARIETTA_ADDRESS)
  set(ARIETTA_ADDRESS "https://github.com/ariettaplayer/arietta")
endif()
# The app's id: the name of its desktop entry, icons and software centre text, and the window's
# id on Wayland. Desktops remember "open with" choices by it, so it stays as it is.
set(ARIETTA_APP_ID "io.github.ariettaplayer.Arietta")
add_compile_definitions(ARIETTA_APP_ID="${ARIETTA_APP_ID}")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# What the range of a loop is made from is gone while the loop runs, as in every compiler before GCC 15 (C++23 later let
# it live on): code that needs the newer rule is then wrong here too, where the tests and the sanitizers see it.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-fno-range-for-ext-temps ARIETTA_TAKES_NO_RANGE_FOR_EXT_TEMPS)
if(ARIETTA_TAKES_NO_RANGE_FOR_EXT_TEMPS)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-range-for-ext-temps>)
endif()

# Hardening of the build's own, where the compiler and linker take it: packages made by makepkg,
# rpmbuild or dpkg-buildflags have their distribution's flags, the Flatpak and a plain
# `cmake --install` had none. What the given flags already say (a distribution's own
# _FORTIFY_SOURCE or _GLIBCXX_ASSERTIONS) is left as it is. Off for Debug (fortified calls need
# optimisation), for the sanitizers and the fuzzer (checks of their own), and for Windows (its
# programs have ASLR and DEP from the linker; MinGW's stack protector needs a library of its own).
# tests/test_hardening.cpp reads the programs for it.
set(ARIETTA_HARDEN_DEFAULT ON)
if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR ARIETTA_FUZZ OR CMAKE_CXX_FLAGS MATCHES "-fsanitize" OR WIN32 OR APPLE)
  set(ARIETTA_HARDEN_DEFAULT OFF)
endif()
option(ARIETTA_HARDEN "Build with fortified calls, the stack protector, stack clash and control flow protection, full RELRO" ${ARIETTA_HARDEN_DEFAULT})
if(ARIETTA_HARDEN)
  include(CheckCXXCompilerFlag)
  include(CheckLinkerFlag)
  string(TOUPPER "${CMAKE_BUILD_TYPE}" arietta_type)
  set(arietta_given "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${arietta_type}} ${CMAKE_CPP_FLAGS}")
  if(NOT arietta_given MATCHES "_FORTIFY_SOURCE")
    add_compile_definitions(_FORTIFY_SOURCE=3)
  endif()
  if(NOT arietta_given MATCHES "_GLIBCXX_ASSERTIONS")
    add_compile_definitions(_GLIBCXX_ASSERTIONS)
  endif()
  foreach(flag -fstack-protector-strong -fstack-clash-protection -fcf-protection=full -mbranch-protection=standard)
    string(MAKE_C_IDENTIFIER "ARIETTA_TAKES${flag}" taken)
    check_cxx_compiler_flag(${flag} ${taken})
    if(${taken})
      add_compile_options(${flag})
    endif()
  endforeach()
  foreach(option relro now noexecstack)
    check_linker_flag(CXX "LINKER:-z,${option}" ARIETTA_LINKS_z_${option})
    if(ARIETTA_LINKS_z_${option})
      add_link_options("LINKER:-z,${option}")
    endif()
  endforeach()
endif()

find_package(PkgConfig REQUIRED)
# The sound outputs are the system's own (src/engine/system_audio.h): on Linux PipeWire and ALSA.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
  pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
  # Optional: sd-bus, for asking the sound system to let go of a sound card (see src/engine/alsa_reserve.h).
  pkg_check_modules(SDBUS IMPORTED_TARGET libsystemd)
endif()
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec>=61.13.100 libavutil)
# The library: tags are read with TagLib (2.0 or later: it reads DSF and DSDIFF tags and has one way to get at pictures).
pkg_check_modules(TAGLIB REQUIRED IMPORTED_TARGET taglib>=2.0)
# ... and kept in an SQLite file (with its full-text search, FTS5).
pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3>=3.35)
find_package(Threads REQUIRED)
# Optional: a detector of text encodings, for cue sheets, playlists and lyrics that are written
# in neither UTF-8 nor the Western code page (see src/engine/text_in.h). Without it such files
# are read as Western text.
pkg_check_modules(UCHARDET IMPORTED_TARGET uchardet)
find_package(Iconv)
# Optional: libcdio, which reads audio CDs in a drive (see src/engine/cd_drive.h).
pkg_check_modules(CDIO IMPORTED_TARGET libcdio)
# Optional: Game Music Emu, which plays the music of game consoles (see src/engine/game_music.h).
pkg_check_modules(GME IMPORTED_TARGET libgme)
# Optional: Rubber Band (3.0 or later), which changes speed and pitch (see src/engine/speed.h).
pkg_check_modules(RUBBERBAND IMPORTED_TARGET rubberband>=3.0)
# Optional: OpenSSL (3.0 or later), for the encrypted connections Google Cast devices take
# (see src/engine/tls_stream.h). Without it no Cast device is played to.
find_package(OpenSSL 3.0)

# --- Vendored SACD ISO / DSDIFF readers (from the mpd-sacd fork, see README.md -> Third-party code) ---
add_library(sacd STATIC
  third_party/sacd/scarletbook.cpp
  third_party/sacd/sacd_disc.cpp
  third_party/sacd/sacd_dsdiff.cpp
  third_party/sacd/sacd_media.cpp)
target_include_directories(sacd PUBLIC third_party/sacd third_party/sacd/shim)
# Its disc texts are converted with iconv: part of the C library on Linux, a library of its own elsewhere.
if(Iconv_FOUND)
  target_link_libraries(sacd PRIVATE Iconv::Iconv)
endif()
# Third-party code: keep its warnings out of our build output.
target_compile_options(sacd PRIVATE -w)

# --- DST frame decoder (derived from FFmpeg's libavcodec/dstdec.c, LGPL-2.1-or-later) ---
add_library(dstdec STATIC third_party/dstdec/dstdec.cpp)
target_include_directories(dstdec PUBLIC third_party/dstdec)
target_compile_options(dstdec PRIVATE -Wall -Wextra)

# --- Playback engine ---
add_library(arietta_engine STATIC
  src/engine/audio_format.cpp
  src/engine/confine.cpp
  src/engine/source.cpp
  src/engine/dsf_source.cpp
  src/engine/cue.cpp
  src/engine/cd_toc.cpp
  src/engine/rip_drive_common.cpp
  src/engine/secure_read.cpp
  src/engine/drive_audition.cpp
  src/engine/drive_test.cpp
  src/engine/accuraterip.cpp
  src/engine/ctdb.cpp
  src/engine/ctdb_repair.cpp
  src/engine/m3u.cpp
  src/engine/text_in.cpp
  src/engine/loudness.cpp
  src/engine/loudness_scan.cpp
  src/engine/level.cpp
  src/engine/eq.cpp
  src/engine/deemphasis.cpp
  src/engine/dot.cpp
  src/engine/fft.cpp
  src/engine/convolver.cpp
  src/engine/correction.cpp
  src/engine/crossfade.cpp
  src/engine/crossfeed.cpp
  src/engine/null_output.cpp
  src/engine/http_lite.cpp
  src/engine/net_give_up.cpp
  src/engine/xml_lite.cpp
  src/engine/upnp.cpp
  src/engine/upnp_output.cpp
  src/engine/sha256.cpp
  src/engine/endpoint_protocol.cpp
  src/engine/endpoint_server.cpp
  src/engine/endpoint_output.cpp
  src/engine/json_lite.cpp
  src/engine/mdns.cpp
  src/engine/tls_stream.cpp
  src/engine/cast.cpp
  src/engine/airplay.cpp
  src/engine/asio_samples.cpp
  src/engine/player_place.cpp
  src/engine/dsd_stream.cpp
  src/engine/bitstream.cpp
  src/engine/bitstream_source.cpp
  src/engine/carried.cpp
  src/engine/lan_door.cpp
  src/engine/range_source.cpp
  src/engine/sacd_source.cpp
  src/engine/server_track.cpp
  src/engine/qr_code.cpp
  src/engine/session.cpp
  src/engine/standing.cpp
  src/engine/sacd_text.cpp
  src/engine/dst_decoder.cpp
  src/engine/dsd_to_pcm.cpp
  src/engine/dsd_modulator.cpp
  src/engine/pcm_to_dsd.cpp
  src/engine/processor.cpp
  src/engine/speed.cpp
  src/engine/resampler.cpp
  src/engine/runs_on.cpp
  src/engine/dither.cpp
  src/engine/downmix.cpp
  src/engine/volume.cpp
  src/engine/tap.cpp
  src/engine/device_caps.cpp
  src/engine/channel_mask.cpp
  src/engine/exclusive_open.cpp
  src/engine/graph_routes.cpp
  src/engine/signal_path.cpp
  src/engine/phrase.cpp
  src/engine/encoder.cpp
  src/engine/file_swap.cpp
  src/engine/dvd_image.cpp
  src/engine/ffmpeg_source.cpp
  src/engine/game_music.cpp
  src/engine/helper_process.cpp
  src/engine/radio.cpp
  src/engine/output_report.cpp
  src/engine/device_check.cpp
  src/engine/self_test.cpp
  src/engine/version.cpp
  src/engine/parts.cpp
  src/engine/player.cpp)
target_include_directories(arietta_engine PUBLIC src)
# Which commit a build is made from, for reports about faults (src/engine/version.h): written at
# every build, replaced only when it changes. Sources that are no git checkout (a tarball) name
# it with -DARIETTA_GIVEN_COMMIT=... where the builder knows it (tools/deb_build.sh).
set(ARIETTA_GIVEN_COMMIT "" CACHE STRING "the commit sources without .git are of, for --version")
set(ARIETTA_COMMIT_HEADER "${CMAKE_BINARY_DIR}/generated/arietta_commit.h")
add_custom_target(arietta_commit
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR} -DOUT=${ARIETTA_COMMIT_HEADER} -DGIVEN=${ARIETTA_GIVEN_COMMIT} -P ${CMAKE_SOURCE_DIR}/cmake/version.cmake
  BYPRODUCTS ${ARIETTA_COMMIT_HEADER}
  VERBATIM)
add_dependencies(arietta_engine arietta_commit)
target_include_directories(arietta_engine PRIVATE ${CMAKE_BINARY_DIR}/generated)
# Steinberg's ASIO SDK: the interface of ASIO drivers (third_party/asiosdk, GPL version 3).
target_include_directories(arietta_engine PRIVATE third_party/asiosdk)
set_source_files_properties(src/engine/version.cpp PROPERTIES COMPILE_DEFINITIONS ARIETTA_ENGINE_VERSION="${PROJECT_VERSION}")
target_link_libraries(arietta_engine PUBLIC sacd dstdec PkgConfig::FFMPEG Threads::Threads)
# What belongs to one system: its sound outputs, its network.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(arietta_engine PRIVATE
    src/engine/system_audio_linux.cpp
    src/engine/alsa_output.cpp
    src/engine/alsa_capture.cpp
    src/engine/alsa_report.cpp
    src/engine/alsa_reserve.cpp
    src/engine/realtime.cpp
    src/engine/confine_linux.cpp
    src/engine/pw_devices.cpp
    src/engine/pw_graph.cpp
    src/engine/pw_capture.cpp
    src/engine/pw_output.cpp)
  target_link_libraries(arietta_engine PUBLIC PkgConfig::PIPEWIRE PkgConfig::ALSA)
  if(SDBUS_FOUND)
    target_link_libraries(arietta_engine PUBLIC PkgConfig::SDBUS)
    target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_SDBUS=1)
  else()
    target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_SDBUS=0)
    message(STATUS "sd-bus not found: --alsa will not ask the sound system to release a device")
  endif()
elseif(WIN32)
  target_sources(arietta_engine PRIVATE src/engine/system_audio_windows.cpp src/engine/wasapi_output.cpp src/engine/asio_output.cpp src/engine/confine_none.cpp)
  target_link_libraries(arietta_engine PUBLIC ole32 avrt)
else()
  target_sources(arietta_engine PRIVATE src/engine/system_audio_none.cpp src/engine/confine_none.cpp)
endif()
if(WIN32)
  target_sources(arietta_engine PRIVATE src/engine/net_windows.cpp src/engine/helper_process_windows.cpp src/engine/file_swap_windows.cpp)
  target_link_libraries(arietta_engine PUBLIC ws2_32 iphlpapi)
  # Unicode everywhere: file names and text in UTF-8 (the manifest of each program makes it the
  # code page of the process too: packaging/windows/arietta.manifest).
  target_compile_definitions(arietta_engine PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
else()
  target_sources(arietta_engine PRIVATE src/engine/net_posix.cpp src/engine/helper_process_posix.cpp src/engine/file_swap_posix.cpp)
endif()
if(Iconv_FOUND)
  target_link_libraries(arietta_engine PUBLIC Iconv::Iconv)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_ICONV=1)
else()
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_ICONV=0)
endif()
if(UCHARDET_FOUND AND Iconv_FOUND)
  target_link_libraries(arietta_engine PUBLIC PkgConfig::UCHARDET)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_UCHARDET=1)
else()
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_UCHARDET=0)
  message(STATUS "uchardet not found: lyrics in neither UTF-8 nor the Western code page are read as Western")
endif()
if(CDIO_FOUND)
  target_sources(arietta_engine PRIVATE src/engine/cd_drive.cpp src/engine/rip_drive.cpp)
  target_link_libraries(arietta_engine PUBLIC PkgConfig::CDIO)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_CDIO=1)
else()
  target_sources(arietta_engine PRIVATE src/engine/cd_drive_none.cpp src/engine/rip_drive_none.cpp)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_CDIO=0)
  message(STATUS "libcdio not found: audio CDs in a drive are not played")
endif()
if(GME_FOUND)
  target_link_libraries(arietta_engine PUBLIC PkgConfig::GME)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_GME=1)
else()
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_GME=0)
  message(STATUS "libgme not found: the music of game consoles is not played")
endif()
if(OPENSSL_FOUND)
  target_link_libraries(arietta_engine PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_OPENSSL=1)
else()
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_OPENSSL=0)
  message(STATUS "OpenSSL 3 not found: Google Cast devices are not played to")
endif()
if(RUBBERBAND_FOUND)
  target_link_libraries(arietta_engine PUBLIC PkgConfig::RUBBERBAND)
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_RUBBERBAND=1)
else()
  target_compile_definitions(arietta_engine PUBLIC ARIETTA_HAVE_RUBBERBAND=0)
  message(STATUS "Rubber Band 3 not found: speed and pitch cannot be changed")
endif()
target_compile_options(arietta_engine PRIVATE -Wall -Wextra)

# --- Command-line player ---
add_library(arietta_library STATIC
  src/library/cover.cpp
  src/library/db.cpp
  src/library/guess.cpp
  src/library/library.cpp
  src/library/listening.cpp
  src/library/imports.cpp
  src/library/player_import.cpp
  src/library/lookup.cpp
  src/library/flac_tags.cpp
  src/library/loudness_job.cpp
  src/library/lyrics.cpp
  src/library/checked_stream.cpp
  src/library/convert.cpp
  src/library/convert_folder.cpp
  src/library/rip_job.cpp
  src/library/rip_drives.cpp
  src/library/names_job.cpp
  src/library/open_paths.cpp
  src/library/paths.cpp
  src/library/playlist_file.cpp
  src/library/own_notes.cpp
  src/library/playlists.cpp
  src/library/stations.cpp
  src/library/outbox.cpp
  src/library/editions.cpp
  src/library/profile_backup.cpp
  src/library/file_signature.cpp
  src/library/whereabouts.cpp
  src/library/bluray.cpp
  src/library/probe.cpp
  src/library/query.cpp
  src/library/probe_pool.cpp
  src/library/scanner.cpp
  src/library/tag_texts.cpp
  src/library/tag_writer.cpp
  src/library/tags.cpp
  src/library/text.cpp
  src/library/walk.cpp
  src/library/network_share.cpp
)
# Watching the library's folders is done with what each system has for it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(arietta_library PRIVATE src/library/watch_inotify.cpp)
elseif(WIN32)
  target_sources(arietta_library PRIVATE src/library/watch_windows.cpp)
else()
  target_sources(arietta_library PRIVATE src/library/watch_none.cpp)
endif()
target_include_directories(arietta_library PUBLIC src)
target_link_libraries(arietta_library PUBLIC arietta_engine PkgConfig::TAGLIB PkgConfig::SQLITE)
target_compile_options(arietta_library PRIVATE -Wall -Wextra)

# The helper that reads files for the library's scanner, in a process of its own.
# On Windows every program carries a manifest: Windows 10 and later, and UTF-8 as its code page.
set(ARIETTA_PROGRAM_EXTRAS)
if(WIN32)
  set(ARIETTA_PROGRAM_EXTRAS ${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/manifest.rc)
  set_property(SOURCE ${ARIETTA_PROGRAM_EXTRAS} APPEND PROPERTY COMPILE_DEFINITIONS
    ARIETTA_RC_MAJOR=${PROJECT_VERSION_MAJOR} ARIETTA_RC_MINOR=${PROJECT_VERSION_MINOR} ARIETTA_RC_PATCH=${PROJECT_VERSION_PATCH})
endif()
# Which program it is, for the description Windows names it by ("FileDescription": the "Open
# with" list, the Task Manager, the media controls' overlay; the texts are in manifest.rc).
function(arietta_describe target which)
  if(WIN32)
    target_compile_definitions(${target} PRIVATE ARIETTA_RC_${which})
  endif()
endfunction()

add_executable(arietta-probe src/library/probe_main.cpp ${ARIETTA_PROGRAM_EXTRAS})
arietta_describe(arietta-probe PROBE)
target_link_libraries(arietta-probe PRIVATE arietta_library)
target_compile_options(arietta-probe PRIVATE -Wall -Wextra)

add_executable(arietta-library src/cli/library_main.cpp src/cli/terminal.cpp ${ARIETTA_PROGRAM_EXTRAS})
arietta_describe(arietta-library LIBRARY)
target_link_libraries(arietta-library PRIVATE arietta_library)
target_compile_options(arietta-library PRIVATE -Wall -Wextra)

add_executable(arietta-play src/cli/main.cpp src/cli/terminal.cpp ${ARIETTA_PROGRAM_EXTRAS})
arietta_describe(arietta-play PLAY)
target_link_libraries(arietta-play PRIVATE arietta_engine arietta_library)

# The endpoint of Arietta's own, for a computer beside a DAC (engine/endpoint_server.h).
add_executable(arietta-endpoint src/cli/endpoint_main.cpp src/cli/terminal.cpp ${ARIETTA_PROGRAM_EXTRAS})
arietta_describe(arietta-endpoint ENDPOINT)
target_link_libraries(arietta-endpoint PRIVATE arietta_engine)
target_compile_options(arietta-endpoint PRIVATE -Wall -Wextra)

# --- The desktop app (Qt 6 / QML) ---
option(ARIETTA_APP "Build the desktop app (needs Qt 6)" ON)
# For packages nothing brings a newer one of: the first start asks whether Arietta may look for new releases
# (src/app/release_watch.h). Not for a distribution's own packages, which come with its updates.
set(ARIETTA_ASK_RELEASES_DEFAULT OFF)
if(WIN32)
  set(ARIETTA_ASK_RELEASES_DEFAULT ON)
endif()
option(ARIETTA_ASK_RELEASES "The first start asks whether Arietta may look for new releases" ${ARIETTA_ASK_RELEASES_DEFAULT})
if(ARIETTA_APP)
  # 6.8: the oldest Qt it is built with (Debian 13, tools/distro_check.sh); QTP0004 is 6.8's too.
  find_package(Qt6 6.8 QUIET COMPONENTS Quick QuickControls2 Svg Widgets Network)
  if(Qt6_FOUND)
    qt_policy(SET QTP0001 NEW)
    qt_policy(SET QTP0004 NEW)
    # What the window is made of, apart from the window: also what the app's tests are built on.
    qt_add_library(arietta_app STATIC
      src/app/profiles.cpp src/app/profiles.h src/app/library_store.cpp src/app/playback.cpp src/app/path_words.cpp src/app/path_words.h src/app/engine_words.cpp src/app/engine_words.h src/app/straight_way.cpp src/app/playback_presets.cpp src/app/cover_provider.cpp src/app/instance.cpp src/app/lookup_client.cpp src/app/discs.cpp src/app/ripper.cpp src/app/remote.cpp src/app/listenbrainz.cpp src/app/lastfm.cpp src/app/lastfm.h src/app/station_finder.cpp src/app/lyrics_lookup.cpp src/app/headphone_lookup.cpp src/app/release_watch.cpp src/app/about.cpp src/app/about.h src/app/sound_pictures.cpp src/app/sound_pictures.h src/app/flash_limit.h src/app/tools.cpp src/app/servers.cpp src/app/system_media.cpp src/app/system_media.h src/app/stay_awake.cpp src/app/stay_awake.h src/app/app_folders.cpp src/app/app_folders.h src/app/window_place.cpp src/app/window_place.h
      src/app/desktop.cpp src/app/desktop.h src/app/frame_colours.cpp src/app/frame_colours.h src/app/languages.cpp src/app/languages.h src/app/file_manager.cpp src/app/file_manager.h
      src/app/library_store.h src/app/playback.h src/app/cover_provider.h src/app/row_model.h src/app/instance.h src/app/lookup_client.h src/app/remote.h)
    # The page a phone's browser is given (remote.h), built in.
    qt_add_resources(arietta_app "remote" PREFIX "/arietta/remote" BASE "src/app/web"
      FILES src/app/web/remote.html src/app/web/remote.css src/app/web/remote.js src/app/web/manifest.webmanifest)
    set_target_properties(arietta_app PROPERTIES AUTOMOC ON)
    target_compile_options(arietta_app PRIVATE -Wall -Wextra)
    target_compile_definitions(arietta_app PRIVATE ARIETTA_VERSION="${PROJECT_VERSION}" ARIETTA_ADDRESS="${ARIETTA_ADDRESS}")
    # The project's Last.fm key (lastfm.h): an API key and its shared secret, the first two runs of
    # 32 hex figures in ARIETTA_LASTFM_FILE (by default lastfm-key.txt beside this file, which git
    # ignores). Never in the sources; a build without the file has no Last.fm.
    set(ARIETTA_LASTFM_FILE "${CMAKE_SOURCE_DIR}/lastfm-key.txt" CACHE FILEPATH "The project's Last.fm API key and shared secret (not in the sources)")
    set(ARIETTA_LASTFM_KEY "")
    set(ARIETTA_LASTFM_SECRET "")
    if(EXISTS "${ARIETTA_LASTFM_FILE}")
      file(READ "${ARIETTA_LASTFM_FILE}" lastfm_text)
      string(REGEX MATCHALL "[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]" lastfm_runs "${lastfm_text}")
      list(LENGTH lastfm_runs lastfm_count)
      if(lastfm_count GREATER_EQUAL 2)
        list(GET lastfm_runs 0 ARIETTA_LASTFM_KEY)
        list(GET lastfm_runs 1 ARIETTA_LASTFM_SECRET)
        message(STATUS "Last.fm: the key of ${ARIETTA_LASTFM_FILE}")
      else()
        message(WARNING "${ARIETTA_LASTFM_FILE} holds no key and secret (two runs of 32 hex figures): no Last.fm")
      endif()
    else()
      message(STATUS "Last.fm: none (no ${ARIETTA_LASTFM_FILE})")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ARIETTA_LASTFM_FILE}")
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/lastfm_key.h" CONTENT
      "// Generated by CMakeLists.txt from ARIETTA_LASTFM_FILE: never commit.\n#pragma once\nnamespace arietta_lastfm {\ninline constexpr const char* kKey = \"${ARIETTA_LASTFM_KEY}\";\ninline constexpr const char* kSecret = \"${ARIETTA_LASTFM_SECRET}\";\n}\n")
    target_include_directories(arietta_app PRIVATE ${CMAKE_BINARY_DIR}/generated)
    target_include_directories(arietta_app PUBLIC src)
    target_link_libraries(arietta_app PUBLIC arietta_library Qt6::Quick Qt6::Network Qt6::Widgets Qt6::Svg)
    if(WIN32)
      # Windows' media controls (system_media.h): the Windows Runtime's activation and strings.
      target_sources(arietta_app PRIVATE src/app/system_media_windows.cpp)
      # The windows' frames in Arietta's colours (frame_colours.h): DWM's attributes.
      target_link_libraries(arietta_app PUBLIC runtimeobject dwmapi)
    endif()
    # The window itself (the QML module "Arietta", the typeface and the logo): a library of its
    # own, so that the app's tests load the very window the program shows and press its keys.
    qt_add_library(arietta_ui STATIC)
    set_target_properties(arietta_ui PROPERTIES AUTOMOC ON)
    set_source_files_properties(src/app/qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
    target_include_directories(arietta_ui PRIVATE src/app)
    qt_add_qml_module(arietta_ui URI Arietta VERSION 1.0
      SOURCES src/app/cover_colour.cpp src/app/cover_colour.h src/app/spectral_history.cpp src/app/spectral_history.h src/app/vectorscope.cpp src/app/vectorscope.h src/app/stereo_art.cpp src/app/stereo_art.h src/app/sound_art.cpp src/app/sound_art.h src/app/neon_harbour.cpp
        src/app/card_item.cpp src/app/card_item.h src/app/card_made.h
        src/app/light_scene.cpp src/app/light_scene.h src/app/light_view.cpp src/app/light_view.h src/app/spectral_ridges.h
        src/app/landscape_light.cpp src/app/landscape_light.h
        src/app/strings_light.cpp src/app/strings_light.h src/app/stars_light.cpp src/app/stars_light.h
        src/app/city_view.cpp src/app/city_view.h src/app/city_scene.cpp src/app/city_scene.h src/app/city_plate.cpp src/app/city_light.cpp src/app/city_light.h
        src/app/sound_rows.cpp src/app/sound_rows.h
      RESOURCE_PREFIX /qt/qml
      OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/qml/Arietta
      QML_FILES
        src/app/qml/Main.qml src/app/qml/Theme.qml src/app/qml/Label2.qml src/app/qml/TextButton.qml src/app/qml/SureButton.qml src/app/qml/Cover.qml
        src/app/qml/AlbumGrid.qml src/app/qml/TrackList.qml src/app/qml/SeekBar.qml src/app/qml/NowBar.qml
        src/app/qml/AlbumsPage.qml src/app/qml/AlbumPage.qml src/app/qml/ArtistLink.qml src/app/qml/ArtistsPage.qml src/app/qml/ArtistPage.qml src/app/qml/ComposerPage.qml
        src/app/qml/BrowsePage.qml src/app/qml/SearchPage.qml src/app/qml/QueuePage.qml src/app/qml/SettingsPage.qml
        src/app/qml/EditMenu.qml src/app/qml/Field.qml src/app/qml/SettingRow.qml src/app/qml/Framed.qml src/app/qml/FramedRow.qml src/app/qml/InUse.qml src/app/qml/RowWord.qml src/app/qml/NoteEditor.qml src/app/qml/PlaylistChooser.qml src/app/qml/PlaylistsPage.qml src/app/qml/PlaylistPage.qml src/app/qml/RadioPage.qml src/app/qml/ServerPage.qml
        src/app/qml/FoldersPage.qml src/app/qml/NowPage.qml src/app/qml/Rating.qml src/app/qml/EqPage.qml src/app/qml/EqCurve.qml src/app/qml/AsioLogo.qml src/app/qml/ReportPage.qml src/app/qml/RulePage.qml src/app/qml/NamesPage.qml src/app/qml/ConvertPage.qml src/app/qml/RipPage.qml
        src/app/qml/ListeningPage.qml src/app/qml/VisualsPage.qml
        src/app/qml/VuMeters.qml src/app/qml/VuDial.qml src/app/qml/TubeBars.qml src/app/qml/GlassTube.qml src/app/qml/GlassPane.qml src/app/qml/ScopeLines.qml src/app/qml/CoverHalo.qml src/app/qml/SpectrumContours.qml
        src/app/qml/Chevron.qml src/app/qml/Choice.qml src/app/qml/BrowseBar.qml src/app/qml/SortHeading.qml src/app/qml/AlbumList.qml src/app/qml/TracksPage.qml src/app/qml/DiscPage.qml src/app/qml/DiscNamesPage.qml
        src/app/qml/Press.qml src/app/qml/RowMenu.qml src/app/qml/Ring.qml src/app/qml/KeyedList.qml src/app/qml/ViewKeys.js
        src/app/qml/MiniPlayer.qml src/app/qml/PlayerKeys.qml src/app/qml/AboutPart.qml src/app/qml/HomePage.qml src/app/qml/Sign.qml src/app/qml/ClearMark.qml)
    # The typeface and the logo, from branding/ (made by the scripts there; see its README).
    qt_add_resources(arietta_ui "branding" PREFIX "/arietta/branding" BASE "branding"
      FILES branding/font/AriettaSans-Light.ttf branding/font/AriettaSans-Regular.ttf branding/font/AriettaSans-Bold.ttf
            branding/logo/arietta-logotype-on-dark.svg branding/logo/arietta-mark-on-dark.svg
            branding/logo/arietta-logotype.svg branding/logo/arietta-mark.svg
            branding/icons/hicolor/scalable/apps/arietta.svg)
    # The pictures of light (city_view.h, light_view.h) draw on the graphics card, through Qt's own layer over them, whose headers
    # are among Qt's private ones.
    find_package(Qt6 REQUIRED COMPONENTS ShaderTools)
    # (Qt warns of these at every configure. Only rhi/qrhi.h is used, which Qt documents and keeps within a minor version.)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
    find_package(Qt6 QUIET COMPONENTS GuiPrivate)
    target_link_libraries(arietta_ui PRIVATE Qt6::GuiPrivate)
    qt_add_shaders(arietta_ui "picture_shaders" PREFIX "/arietta/shaders" BASE "src/app/shaders" GLSL "300es,330" HLSL 50 MSL 12
      FILES src/app/shaders/full.vert src/app/shaders/down.frag src/app/shaders/up.frag
            src/app/shaders/city.vert src/app/shaders/city.frag src/app/shaders/cityshow.frag
            src/app/shaders/stage.frag src/app/shaders/stageshow.frag
            src/app/shaders/light.vert src/app/shaders/lightshow.frag
            src/app/shaders/land.vert src/app/shaders/land.frag src/app/shaders/landground.frag
            src/app/shaders/string.vert src/app/shaders/string.frag src/app/shaders/stringground.frag
            src/app/shaders/star.vert src/app/shaders/star.frag src/app/shaders/starground.frag
            src/app/shaders/meter.frag src/app/shaders/needle.frag src/app/shaders/tubes.frag src/app/shaders/wall.frag
            src/app/shaders/level.frag src/app/shaders/pane.frag src/app/shaders/trace.frag src/app/shaders/scopeglow.frag
            src/app/shaders/halo.frag src/app/shaders/contours.frag)
    # The licence, shown in Settings' About part (about.h).
    qt_add_resources(arietta_ui "scenes" PREFIX "/arietta/scenes" BASE "src/app/scenes"
        FILES src/app/scenes/boulevard-dark.jpg src/app/scenes/boulevard-full.jpg src/app/scenes/boulevard-map.png
              src/app/scenes/harbour-dark.jpg src/app/scenes/harbour-full.jpg src/app/scenes/harbour-map.png
              src/app/scenes/sign-dark.jpg src/app/scenes/sign-full.jpg src/app/scenes/sign-map.png
              src/app/scenes/record.jpg src/app/scenes/meters.jpg)
    qt_add_resources(arietta_ui "licence" PREFIX "/arietta/licence" BASE "LICENSES"
      FILES LICENSES/GPL-3.0-or-later.txt)
    # Steinberg's logo, shown beside the ASIO® drivers among the outputs, as its licence asks
    # (third_party/asiosdk/UPSTREAM.txt).
    qt_add_resources(arietta_ui "asio" PREFIX "/arietta/asio" BASE "third_party/asiosdk/logo"
      FILES third_party/asiosdk/logo/asio-compatible-logo-white.svg)
    target_link_libraries(arietta_ui PUBLIC Qt6::Quick Qt6::QuickControls2 Qt6::Svg PRIVATE arietta_app)
    # The window's words in other languages (src/app/languages.h). translations/arietta_<code>.ts
    # are made and brought up to date from the QML and the app's C++ by `ninja update_translations`
    # (lupdate), and built into the window as :/i18n/arietta_<code>.qm (lrelease). English is
    # what the code says; its own file holds only the forms of words that count ("%n track(s)":
    # "1 track", "2 tracks"), which is why the tools are needed even for an English window.
    find_package(Qt6 QUIET COMPONENTS LinguistTools)
    if(NOT Qt6LinguistTools_FOUND)
      message(FATAL_ERROR "The app needs Qt's translation tools (Qt6LinguistTools): qt6-tools on Arch, "
        "qt6-tools-dev and qt6-l10n-tools on Debian and Ubuntu, qt6-qttools-devel and qt6-linguist on Fedora. "
        "Or build without the app: -DARIETTA_APP=OFF")
    endif()
    # The phone's page is English for now (it is served to the phone's browser as it is).
    set_property(TARGET arietta_app PROPERTY QT_EXCLUDE_SOURCES_FROM_TRANSLATION "src/app/web/*")
    qt_add_translations(TARGETS arietta_ui
      SOURCE_TARGETS arietta_ui arietta_app
      TS_FILES translations/arietta_de.ts translations/arietta_hr.ts
      PLURALS_TS_FILE translations/arietta_en.ts
      RESOURCE_PREFIX /i18n
      LUPDATE_OPTIONS -no-obsolete -locations none)
    qt_add_executable(arietta src/app/main.cpp src/cli/terminal.cpp ${ARIETTA_PROGRAM_EXTRAS})
    # A program with a window, not one of the console (no black window opens beside it on Windows).
    set_target_properties(arietta PROPERTIES WIN32_EXECUTABLE ON)
    set_target_properties(arietta PROPERTIES AUTOMOC ON)
    target_compile_options(arietta PRIVATE -Wall -Wextra)
    target_link_libraries(arietta PRIVATE arietta_app arietta_uiplugin Qt6::Quick Qt6::QuickControls2 Qt6::Svg Qt6::Widgets)
    if(ARIETTA_ASK_RELEASES)
      target_compile_definitions(arietta PRIVATE ARIETTA_ASK_RELEASES)
      message(STATUS "The first start asks whether to look for new releases")
    endif()
    # Media keys and the desktop's media widget (MPRIS) need the session bus: the desktops of
    # Linux and the BSDs. (MSYS2's Qt for Windows has the bus module too, with no bus to talk to.)
    if(UNIX AND NOT APPLE)
      find_package(Qt6 QUIET COMPONENTS DBus)
    endif()
    if(Qt6DBus_FOUND)
      target_sources(arietta_app PRIVATE src/app/mpris.cpp src/app/mpris.h src/app/notes.cpp src/app/notes.h src/app/awake_bus.cpp src/app/awake_bus.h)
      target_link_libraries(arietta_app PUBLIC Qt6::DBus)
      target_compile_definitions(arietta_app PUBLIC ARIETTA_HAVE_QTDBUS=1)
    endif()
    include(GNUInstallDirs)
    install(TARGETS arietta RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    # The entry for the desktop's menus and "open with" lists names the program by its full
    # path, which is known only when it is installed (cmake --install build --prefix ...); a
    # Flatpak names it by its name alone (flatpak makes that line "flatpak run ...").
    set(ARIETTA_DESKTOP_PROGRAM "" CACHE STRING "The program as the desktop entry names it (default: its full installed path)")
    install(CODE "
      set(ARIETTA_EXEC \"${ARIETTA_DESKTOP_PROGRAM}\")
      if(ARIETTA_EXEC STREQUAL \"\")
        set(ARIETTA_EXEC \"\\\"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/arietta\\\"\")   # quoted: the path may have spaces
      endif()
      configure_file(\"${CMAKE_CURRENT_SOURCE_DIR}/packaging/${ARIETTA_APP_ID}.desktop.in\"
                     \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications/${ARIETTA_APP_ID}.desktop\" @ONLY)
      message(STATUS \"Installing: \$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications/${ARIETTA_APP_ID}.desktop\")
      list(APPEND CMAKE_INSTALL_MANIFEST_FILES \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications/${ARIETTA_APP_ID}.desktop\")
    ")
    # The icons, under the app's id (branding/ names them "arietta").
    file(GLOB arietta_icons RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/branding/icons/hicolor ${CMAKE_CURRENT_SOURCE_DIR}/branding/icons/hicolor/*/apps/*.svg)
    foreach(icon ${arietta_icons})
      get_filename_component(place ${icon} DIRECTORY)
      get_filename_component(name ${icon} NAME)
      string(REPLACE "arietta" "${ARIETTA_APP_ID}" name ${name})
      install(FILES branding/icons/hicolor/${icon} DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${place} RENAME ${name})
    endforeach()
    # What software centres show of Arietta (KDE Discover, GNOME Software).
    install(FILES packaging/${ARIETTA_APP_ID}.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
    # Installed straight to where it is used (not into a package's staging folder, whose
    # packager does this by a rule of its own): the desktop is told that the kinds of file
    # named in the entry have another program, so that "open with" offers it at once.
    install(CODE "
      if(\"\$ENV{DESTDIR}\" STREQUAL \"\")
        find_program(ARIETTA_TELL_DESKTOP update-desktop-database)
        if(ARIETTA_TELL_DESKTOP)
          execute_process(COMMAND \"\${ARIETTA_TELL_DESKTOP}\" -q \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications\")
        endif()
      endif()
    ")
  else()
    message(STATUS "Qt 6 was not found: the desktop app is not built")
  endif()
endif()

# The programs for the command line, and the scanner's helper beside them (it is looked for there).
include(GNUInstallDirs)
install(TARGETS arietta-play arietta-library arietta-probe arietta-endpoint RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# --- Tests (where the sources have them) ---
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/CMakeLists.txt")
  option(ARIETTA_FUZZ "Build the fuzzing targets (clang; see fuzz/README.md)" OFF)
  if(ARIETTA_FUZZ)
    add_subdirectory(fuzz)
  endif()
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/tests.cmake")
  # On where GoogleTest is there; a package that does not run them says -DARIETTA_TESTS=OFF.
  find_package(GTest QUIET)
  option(ARIETTA_TESTS "Build the tests (GoogleTest)" ${GTest_FOUND})
  if(ARIETTA_TESTS)
    include(tests/tests.cmake)
  endif()
endif()
