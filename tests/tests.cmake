# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The tests, read by CMakeLists.txt with include() (so every path here counts from the top of the
# sources, and the programs land beside the others in the build folder).
find_package(GTest REQUIRED)
enable_testing()
add_executable(arietta-tests ${ARIETTA_PROGRAM_EXTRAS}
  tests/test_bitstream.cpp tests/test_carried.cpp tests/test_cd.cpp tests/test_rip.cpp tests/test_convolver.cpp tests/test_crossfade.cpp tests/test_crossfeed.cpp tests/test_cue.cpp tests/test_device_caps.cpp tests/test_dither.cpp tests/test_dsd_pack.cpp tests/test_dsd_to_pcm.cpp tests/test_dsf.cpp tests/test_dsdiff.cpp tests/test_dst.cpp tests/test_encoder.cpp tests/test_eq.cpp tests/test_deemphasis.cpp tests/test_speed.cpp
  tests/test_ffmpeg.cpp tests/test_game_music.cpp tests/test_guess.cpp tests/test_large_library.cpp tests/test_layout.cpp tests/test_channel_mask.cpp tests/test_level.cpp tests/test_kept.cpp tests/test_known_again.cpp tests/test_library.cpp tests/test_listening.cpp tests/test_imports.cpp tests/test_lookup.cpp tests/test_loudness.cpp tests/test_lyrics.cpp tests/test_m3u.cpp tests/test_open_paths.cpp tests/test_pcm_to_dsd.cpp tests/test_player.cpp tests/test_player_place.cpp tests/test_playlists.cpp tests/test_query.cpp tests/test_radio.cpp tests/test_qr_code.cpp tests/test_resampler.cpp tests/test_runs_on.cpp
  tests/test_sacd_iso.cpp tests/test_sacd_text.cpp tests/test_scanner.cpp tests/test_convert_folder.cpp tests/test_self_test.cpp tests/test_session.cpp tests/test_signal_path.cpp tests/test_output_report.cpp tests/test_exclusive_open.cpp tests/test_sources.cpp tests/test_tag_writer.cpp tests/test_tags.cpp tests/test_text_in.cpp tests/test_upnp.cpp tests/test_endpoint.cpp tests/test_cast.cpp tests/test_airplay.cpp tests/test_volume.cpp tests/test_whereabouts.cpp tests/test_tap.cpp
  tests/test_watch.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(arietta-tests PRIVATE tests/test_alsa_output.cpp tests/test_reserve.cpp tests/test_fake_device.cpp tests/test_pw_props.cpp tests/test_hardening.cpp tests/test_confine.cpp tests/test_read_errors.cpp)
  # A sound device that misbehaves on purpose: an ALSA plugin the tests load by a configuration
  # of their own (tests/fake_alsa_device.h).
  add_library(asound_module_pcm_arietta_fake MODULE tests/fake_alsa_device.cpp)
  target_link_libraries(asound_module_pcm_arietta_fake PRIVATE PkgConfig::ALSA)
  target_compile_definitions(asound_module_pcm_arietta_fake PRIVATE PIC)   # ALSA's plugin symbols, the shared-library way
  add_dependencies(arietta-tests asound_module_pcm_arietta_fake)
  target_compile_definitions(arietta-tests PRIVATE ARIETTA_FAKE_ALSA_PLUGIN="$<TARGET_FILE:asound_module_pcm_arietta_fake>")
endif()
target_sources(arietta-tests PRIVATE tests/test_asio.cpp)
if(WIN32)
  # A stand-in ASIO driver (tests/fake_asio_driver.cpp): a COM library the tests register and
  # Arietta loads as it loads any ASIO driver.
  add_library(fake_asio_driver MODULE tests/fake_asio_driver.cpp tests/fake_asio_driver.def)
  set_target_properties(fake_asio_driver PROPERTIES PREFIX "")
  target_include_directories(fake_asio_driver PRIVATE third_party/asiosdk)
  target_link_libraries(fake_asio_driver PRIVATE ole32 uuid)
  add_dependencies(arietta-tests fake_asio_driver)
endif()
target_link_libraries(arietta-tests PRIVATE arietta_engine arietta_library GTest::gtest_main)
if(MINGW)
  # The access list of a file on a server, as TagWriter.AFileOnAServer... has Windows give it.
  target_link_options(arietta-tests PRIVATE "LINKER:--wrap=__imp_GetNamedSecurityInfoW,--wrap=__imp_SetNamedSecurityInfoW")
endif()
if(NOT ARIETTA_HARDEN)
  target_compile_definitions(arietta-tests PRIVATE ARIETTA_NOT_HARDENED)
endif()
# The scanner's tests run the real helper, and one that crashes, hangs and talks nonsense on demand.
add_executable(arietta-test-probe tests/fake_probe.cpp ${ARIETTA_PROGRAM_EXTRAS})
target_link_libraries(arietta-test-probe PRIVATE arietta_library)
add_dependencies(arietta-tests arietta-probe arietta-test-probe arietta-library)
# Arietta's own stages run on signals of tools/measure.py, which draws the graphs of docs/measurements.
add_executable(arietta-measure tests/measure_main.cpp ${ARIETTA_PROGRAM_EXTRAS})
target_link_libraries(arietta-measure PRIVATE arietta_engine)
# Where the helpers are. Built for Windows on another system, the build folder's path means
# nothing where the tests run: there they are found beside the tests by their names.
if(CMAKE_CROSSCOMPILING)
  set(ARIETTA_HELPER_PATH "$<TARGET_FILE_NAME:arietta-probe>")
  set(ARIETTA_FAKE_HELPER_PATH "$<TARGET_FILE_NAME:arietta-test-probe>")
else()
  set(ARIETTA_HELPER_PATH "$<TARGET_FILE:arietta-probe>")
  set(ARIETTA_FAKE_HELPER_PATH "$<TARGET_FILE:arietta-test-probe>")
endif()
target_compile_definitions(arietta-tests PRIVATE
  ARIETTA_PROBE_PATH="${ARIETTA_HELPER_PATH}" ARIETTA_FAKE_PROBE_PATH="${ARIETTA_FAKE_HELPER_PATH}"
  ARIETTA_LIBRARY_TOOL="$<TARGET_FILE:arietta-library>")
include(GoogleTest)
# Built for another system, the tests are run there (or under Wine), not listed at build time.
if(NOT CMAKE_CROSSCOMPILING)
  gtest_discover_tests(arietta-tests)
endif()
# The app without its window: what plays as the window would see it, on the output that plays into nothing.
if(TARGET arietta_app)
  add_executable(arietta-app-tests tests/test_app.cpp tests/test_window.cpp tests/test_pictures.cpp tests/test_light.cpp tests/test_path_words.cpp tests/test_engine_words.cpp tests/test_remote_page.cpp ${ARIETTA_PROGRAM_EXTRAS})
  find_package(Qt6 QUIET COMPONENTS Test)
  target_link_libraries(arietta-app-tests PRIVATE arietta_app arietta_uiplugin Qt6::Test Qt6::GuiPrivate GTest::gtest)
  add_dependencies(arietta-app-tests arietta-probe arietta-test-probe)
  target_compile_definitions(arietta-app-tests PRIVATE ARIETTA_PROBE_PATH="${ARIETTA_HELPER_PATH}" ARIETTA_FAKE_PROBE_PATH="${ARIETTA_FAKE_HELPER_PATH}"
                             ARIETTA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The stand-in sound device, for the silent check of the output in use.
    add_dependencies(arietta-app-tests asound_module_pcm_arietta_fake)
    target_link_libraries(arietta-app-tests PRIVATE PkgConfig::ALSA)
    target_compile_definitions(arietta-app-tests PRIVATE ARIETTA_FAKE_ALSA_PLUGIN="$<TARGET_FILE:asound_module_pcm_arietta_fake>")
  endif()
  if(NOT CMAKE_CROSSCOMPILING)
    gtest_discover_tests(arietta-app-tests)
  endif()
  # Films the visuals frame by frame and measures how much they flash (tools/flash_films.py builds and runs it).
  if(NOT WIN32)
    add_executable(arietta-picture-film EXCLUDE_FROM_ALL tests/picture_film.cpp)
    set_target_properties(arietta-picture-film PROPERTIES AUTOMOC ON)
    target_link_libraries(arietta-picture-film PRIVATE arietta_app arietta_uiplugin Qt6::Quick Qt6::GuiPrivate)
  endif()
endif()
