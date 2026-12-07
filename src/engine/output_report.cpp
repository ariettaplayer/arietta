// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/output_report.h"

#include <cstdio>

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
		lines.push_back("in use at the moment (by the sound system or another program): what it can do is not known");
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
		out += "    " + route_option(route) + " " + found->id + "\n";
		for (const std::string& line : ability_lines(*found)) out += "    " + line + "\n";
		if (!found->formats.empty()) {
			out += "    Sample formats ";
			for (const std::string& f : found->formats) out += (&f == &found->formats.front() ? "" : ", ") + f;
			out += "\n";
		}
	}
	out += "\n";
	out += output_details(route, found ? found->id : id);
	return out;
}

}  // namespace arietta
