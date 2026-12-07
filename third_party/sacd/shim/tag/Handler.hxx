// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Shim replacing MPD's TagHandler for the vendored SACD readers.
#include "tag/Type.hxx"
#include <string_view>

class TagHandler {
public:
	virtual ~TagHandler() = default;
	virtual void OnTag(TagType type, std::string_view value) = 0;
};
