// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// As much of XML as a network player's description and its answers take: finding elements by
// their names and reading the text in them. Names are taken without what stands before a
// colon ("u:CurrentTransportState" is "CurrentTransportState"): devices choose such prefixes
// freely. Not a checker of documents: what is not well formed yields nothing, never a fault.
#include <string>
#include <string_view>
#include <vector>

namespace arietta {

// What stands inside every element of that name, in the document's order, as it is written
// (with the elements inside it). Elements of the name inside one another are found one by one.
std::vector<std::string> xml_elements(std::string_view xml, std::string_view name);
// The same, of the elements whose opening tag gives `attribute` (named without a prefix) this
// value, read as text ("&amp;" as "&"), in either kind of quotes.
std::vector<std::string> xml_elements_with(std::string_view xml, std::string_view name, std::string_view attribute, std::string_view value);
// The text of the first element of that name, with "&lt;" and the like read as the signs they
// stand for; empty if there is none.
std::string xml_value(std::string_view xml, std::string_view name);
// Text made fit to stand in a document, and back.
std::string xml_escape(std::string_view text);
std::string xml_unescape(std::string_view text);

}  // namespace arietta
