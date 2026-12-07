// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Shim replacing MPD's tag types for the vendored SACD readers.
enum TagType {
	TAG_ARTIST, TAG_ALBUM, TAG_TITLE, TAG_DATE, TAG_GENRE,
	TAG_COMPOSER, TAG_PERFORMER, TAG_COMMENT, TAG_DISC, TAG_TRACK
};
