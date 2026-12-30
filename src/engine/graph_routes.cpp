// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/graph_routes.h"

#include <algorithm>

namespace arietta {

Wiring wiring(const std::map<uint32_t, GraphLink>& links, const std::map<uint32_t, GraphPort>& ports, uint32_t from, uint32_t to, const std::set<std::string>& only) {
	Wiring w;
	std::set<uint32_t> out, in;
	// The loudspeaker a port is for, where it names one. (Channels of a card without names are taken in their order.)
	const auto speaker = [&](uint32_t port) {
		const auto p = ports.find(port);
		const std::string name = p != ports.end() ? p->second.channel : std::string();
		return name.starts_with("AUX") || name == "UNK" || name == "NA" || name == "MONO" ? std::string() : name;
	};
	for (const auto& [id, link] : links) {
		if (link.out_node != from || link.in_node != to) continue;
		// (Of a card offered in parts: one that leads to another part's channel.)
		const auto there = ports.find(link.in_port);
		if (!only.empty() && there != ports.end() && !there->second.channel.empty() && !only.count(there->second.channel)) w.crossed = true;
		const std::string a = speaker(link.out_port), b = speaker(link.in_port);
		if (!out.insert(link.out_port).second || !in.insert(link.in_port).second || (!a.empty() && !b.empty() && a != b)) w.crossed = true;
	}
	w.channels = (uint32_t)std::min(out.size(), in.size());
	return w;
}

std::set<uint32_t> outputs_behind(const std::map<uint32_t, GraphLink>& links, const std::map<uint32_t, GraphNode>& nodes, const std::vector<uint32_t>& from, uint32_t own) {
	std::set<uint32_t> found, seen(from.begin(), from.end());
	std::vector<uint32_t> next(from.begin(), from.end());
	seen.insert(own);
	const auto node = [&](uint32_t id) {
		const auto n = nodes.find(id);
		return n != nodes.end() ? n->second : GraphNode{};
	};
	while (!next.empty()) {
		const uint32_t at = next.back();
		next.pop_back();
		// (The nodes of cards are the session manager's, all of them: they only lead on by links of their own.)
		const GraphNode here = node(at);
		const uint32_t program = here.output || std::find(from.begin(), from.end(), at) != from.end() ? 0 : here.program;
		for (const auto& [id, link] : links) {
			if (link.out_node != at && (program == 0 || node(link.out_node).program != program || node(link.out_node).output)) continue;
			if (!seen.insert(link.in_node).second) continue;
			if (node(link.in_node).output) found.insert(link.in_node);
			next.push_back(link.in_node);
		}
	}
	return found;
}

}  // namespace arietta
