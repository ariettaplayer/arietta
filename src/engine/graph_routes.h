// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where sound goes in a graph of nodes, their ports and the links between them, as PipeWire has one: a
// person or a program can lead what an output is given anywhere (a patch bay, a filter, a loopback), and
// join any port with any other. Pure logic on what the registry tells (pw_graph.*).
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace arietta {

struct GraphNode {
	bool output = false;               // something that sounds, or passes for it: a sink
	uint32_t program = 0;              // whose node it is (its client's number; 0: not told)
};
struct GraphPort {
	uint32_t node = 0;
	std::string channel;               // "FL", "AUX0"...; empty: not told
};
struct GraphLink {
	uint32_t out_node = 0, out_port = 0, in_node = 0, in_port = 0;
};

// How the ports of one node are joined with those of another.
struct Wiring {
	uint32_t channels = 0;             // that lead there
	bool crossed = false;              // one leads to two places or two lead to one there (they are added up), or one to another's
};
// `only`: the channels of `to` that are meant, where it is a card of which `from` gives out one part; empty: all.
Wiring wiring(const std::map<uint32_t, GraphLink>& links, const std::map<uint32_t, GraphPort>& ports, uint32_t from, uint32_t to, const std::set<std::string>& only = {});

// The outputs that are given what these nodes are given, by whatever way: linked to one of them (a sink's
// monitor), or behind any number of filters. What a program takes in may come out at any other node of its
// own (a loopback and most filters are two streams). Without the nodes themselves and `own`.
std::set<uint32_t> outputs_behind(const std::map<uint32_t, GraphLink>& links, const std::map<uint32_t, GraphNode>& nodes, const std::vector<uint32_t>& from, uint32_t own);

}  // namespace arietta
