# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# The fuzzing targets (fuzz/README.md): clang, with -fsanitize=fuzzer-no-link in the flags of
# everything else, so that the code under test is instrumented too.
set(ARIETTA_FUZZ_TARGETS http xml cue m3u radio lyrics eq text_in query bitstream carried dst dsf sacd flac tag_texts correction probe players game_music rip cast endpoint)
foreach(name ${ARIETTA_FUZZ_TARGETS})
  add_executable(fuzz-${name} fuzz_${name}.cpp)
  target_link_libraries(fuzz-${name} PRIVATE arietta_library arietta_engine)
  target_link_options(fuzz-${name} PRIVATE -fsanitize=fuzzer)
endforeach()
# Writes a first corpus for each target, from what the tests make.
find_package(GTest REQUIRED)
add_executable(fuzz-seeds make_seeds.cpp)
target_include_directories(fuzz-seeds PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(fuzz-seeds PRIVATE arietta_library arietta_engine GTest::gtest)
