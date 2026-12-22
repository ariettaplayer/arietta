// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/output_report.h"

#include <cctype>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavutil/avutil.h>
}

#include "engine/audio_format.h"
#include "engine/version.h"

namespace arietta {

std::string rate_list(const std::vector<uint32_t>& rates) {
	std::string out;
	for (uint32_t r : rates) {
		char buf[32];
		std::snprintf(buf, sizeof buf, r % 1000 ? "%.1f" : "%.0f", r / 1000.0);
		out += (out.empty() ? "" : ", ") + std::string(buf);
	}
	return out + " kHz";
}

std::vector<std::string> ability_lines(const DeviceCaps& o) {
	std::vector<std::string> lines;
	if (o.rates.empty() && o.dsd_rates.empty()) {
		lines.push_back(o.refused_all ? "refused every format it was asked for in this way: the report about it says which, and what it answered"
		                              : "in use at the moment (by the sound system or another program): what it can do is not known");
		return lines;
	}
	if (!o.part.empty()) lines.push_back(o.part);
	if (o.rates.empty()) lines.push_back("PCM  none");
	else lines.push_back("PCM  up to " + std::to_string(o.max_bits) + " bits, " + std::to_string(o.channels) + " channel" + (o.channels == 1 ? "" : "s") + ", at " + rate_list(o.rates));
	// The arrangements of loudspeakers it offers: "stereo, 5.1, 7.1", or how many channels it has without names.
	if (!o.layouts.empty()) {
		std::string text;
		for (const DeviceLayout& l : o.layouts) {
			bool named = false, all = true;
			for (uint32_t i = 0; i < l.channels && i < kMaxChannels; ++i) {
				named = named || l.speakers[i] != Channel::Unknown;
				all = all && l.speakers[i] != Channel::Unknown;
			}
			// A left and a right among plain outputs (a card with several line outputs).
			const std::string one = named && (all || o.part.empty()) ? layout_name(l.speakers, l.channels)
			                      : named ? "left and right, among " + std::to_string(l.channels) + " outputs"
			                      : std::to_string(l.channels) + " without names";
			if (text.find(one) == std::string::npos) text += (text.empty() ? "" : ", ") + one;
		}
		lines.push_back("Loudspeakers  " + text);
	}
	// Coded streams its receiver decodes itself: those Arietta hands over as the file has them,
	// and those the receiver names beyond them.
	if (!o.streams.empty()) {
		std::string handed, others;
		for (const StreamTaken& s : o.streams) {
			std::string& list = o.takes_coding(s.coding) ? handed : others;
			list += (list.empty() ? "" : ", ") + std::string(coding_name(s.coding));
		}
		if (!handed.empty()) lines.push_back("Streams  handed to the receiver as the file has them: " + handed);
		if (!others.empty())
			lines.push_back(std::string(handed.empty() ? "Streams" : "       ") + "  the receiver also decodes " + others + " (decoded here: this output cannot carry " +
			                (others.find(',') == std::string::npos ? "it" : "them") + ")");
	}
	if (o.dsd_rates.empty()) {
		lines.push_back("DSD  not native: converted to PCM (or sent as DSD over PCM with --dop, if the device understands that)");
		return lines;
	}
	// "DSD64, DSD128"; the 48 kHz family (rare) only as a remark.
	std::string dsd;
	bool other_family = false;
	for (uint32_t r : o.dsd_rates) {
		if (r % 44100 != 0) {
			other_family = true;
			continue;
		}
		dsd += (dsd.empty() ? "" : ", ") + ("DSD" + std::to_string(dsd_multiple(r)));
	}
	lines.push_back("DSD  native: " + dsd + (other_family ? " (and the same at the rates of the 48 kHz family)" : ""));
	return lines;
}

std::string report_head() {
	std::string out = "Arietta " + arietta_version() + ": a report about an output\n";
	for (const std::string& line : system_lines()) out += line + "\n";
	out += std::string("FFmpeg ") + av_version_info() + "\n";
	return out;
}

std::string shell_word(const std::string& id) {
	if (!id.empty() && id.find_first_of(" \t'\"$&;()<>|*?{}[]`") == std::string::npos) return id;
	return "\"" + id + "\"";
}

const DeviceCaps* output_named(const std::vector<DeviceCaps>& outputs, const std::string& given, std::vector<std::string>* several) {
	if (given.empty()) return nullptr;
	for (const DeviceCaps& o : outputs)
		if (o.id == given) return &o;
	const auto lower = [](std::string text) {
		for (char& c : text) c = (char)std::tolower((unsigned char)c);
		return text;
	};
	const std::string words = lower(given);
	const DeviceCaps* found = nullptr;
	std::vector<std::string> names;
	for (const DeviceCaps& o : outputs)
		if (lower(o.name).find(words) != std::string::npos) {
			found = &o;
			names.push_back(o.name);
		}
	if (names.size() > 1) {
		if (several) *several = names;
		return nullptr;
	}
	return found;
}

std::string output_report(Route route, const std::string& id) {
	std::string out = report_head() + "\n";

	// What Arietta makes of it: the same as --outputs.
	std::string why;
	const std::vector<DeviceCaps> outputs = list_outputs(route, &why);
	const DeviceCaps* found = nullptr;
	for (const DeviceCaps& o : outputs)
		if (id.empty() ? o.is_default : o.id == id) found = &o;
	out += route_words(route) + ":\n";
	if (!found) {
		out += "  " + (id.empty() ? std::string("the default output") : id) + ": not among the outputs listed now";
		out += why.empty() ? std::string("\n") : " (" + why + ")\n";
		out += "  Listed: " + std::to_string(outputs.size()) + (outputs.size() == 1 ? " output" : " outputs");
		for (const DeviceCaps& o : outputs) out += (&o == &outputs.front() ? ": " : ", ") + o.id;
		out += "\n";
	} else {
		out += "  " + found->name + (found->is_default ? "  (default)" : "") + (found->hardware ? "" : "  (not a sound device: a filter or virtual output)") + "\n";
		out += "    " + route_option(route) + " " + shell_word(found->id) + "\n";
		for (const std::string& line : ability_lines(*found)) out += "    " + line + "\n";
		if (!found->formats.empty()) {
			out += "    Sample formats ";
			for (const std::string& f : found->formats) out += (&f == &found->formats.front() ? "" : ", ") + f;
			out += "\n";
		}
	}
	out += "\n";
	out += output_details(route, found ? found->id : id);
	return without_ids(std::move(out));
}

std::string without_ids(std::string text) {
	const auto is_hex = [](char c) { return std::isxdigit((unsigned char)c) != 0; };
	const auto ends_token = [](char c) { return std::isspace((unsigned char)c) || c == '"' || c == '\'' || c == ',' || c == ';' || c == ')' || c == '('; };
	// (1) A USB card's name: what stands between "usb-" and the "-NN" of its interface, which is
	// followed by a dot or the end and by nothing with an underscore in it (the profile behind it,
	// "analog-surround-51", has none; maker, model and serial are joined by them). Makers' names
	// have dots ("Apple Inc."): cut at the first dot, the serial behind it stayed. Where no such
	// number is found, all of the rest is left out.
	for (const char* prefix : {"alsa_output.usb-", "alsa_input.usb-", "alsa_card.usb-"}) {
		for (size_t at = text.find(prefix); at != std::string::npos; at = text.find(prefix, at + 1)) {
			const size_t from = at + std::strlen(prefix);
			size_t end = from;
			while (end < text.size() && !ends_token(text[end])) ++end;
			size_t cut = end;
			for (size_t i = from; i + 3 <= end; ++i)
				if (text[i] == '-' && std::isdigit((unsigned char)text[i + 1]) && std::isdigit((unsigned char)text[i + 2]) && (i + 3 == end || text[i + 3] == '.') &&
				    text.find('_', i) >= end) {
					cut = i;
					break;
				}
			if (cut > from) text.replace(from, cut - from, "(left out)");
		}
	}
	// (2) Six two-digit hex numbers joined by ':', '_' or '-': a Bluetooth or network address.
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size();) {
		const char joiner = i + 2 < text.size() ? text[i + 2] : '\0';
		bool address = (i == 0 || !(is_hex(text[i - 1]) || text[i - 1] == joiner)) && (joiner == ':' || joiner == '_' || joiner == '-') && i + 17 <= text.size();
		for (size_t k = 0; address && k < 6; ++k) {
			const size_t p = i + 3 * k;
			address = is_hex(text[p]) && is_hex(text[p + 1]) && (k == 5 || text[p + 2] == joiner);
		}
		if (address && i + 17 < text.size() && (is_hex(text[i + 17]) || (text[i + 17] == joiner && i + 18 < text.size() && is_hex(text[i + 18])))) address = false;
		if (address) {
			out += "(address left out)";
			i += 17;
		} else {
			out += text[i++];
		}
	}
	text = std::move(out);
	// (3) A GUID in braces: {8-4-4-4-12}.
	for (size_t at = text.find('{'); at != std::string::npos; at = text.find('{', at + 1)) {
		static const int parts[] = {8, 4, 4, 4, 12};
		size_t p = at + 1;
		bool guid = true;
		for (int k = 0; guid && k < 5; ++k) {
			for (int n = 0; guid && n < parts[k]; ++n, ++p) guid = p < text.size() && is_hex(text[p]);
			if (guid) guid = p < text.size() && text[p] == (k == 4 ? '}' : '-');
			++p;
		}
		if (guid) text.replace(at, p - at, "{left out}");
	}
	return text;
}

}  // namespace arietta
