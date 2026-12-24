// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// For tests that make an older library file of today's: what the last version added, taken out again.
namespace test_files {

// Leaves version 20 (its number is for the caller to write). The triggers go first: SQLite changes
// no table while one of them names a table that is not there.
inline constexpr const char* kWithoutVersion21 =
	"DROP TRIGGER track_number_kept; DROP TRIGGER album_number_kept; DROP TRIGGER playlist_number_kept;"
	" DROP TABLE numbers; DROP TABLE albums_due; ALTER TABLE tracks DROP COLUMN aside; ALTER TABLE files DROP COLUMN came;"
	" ALTER TABLE files DROP COLUMN again; ";

}  // namespace test_files
