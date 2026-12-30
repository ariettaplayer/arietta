// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Watches the PipeWire graph around one of our streams and collects the facts the signal path line
// is built from: which node the stream is linked to and whether that is a sound device, the format
// the device was opened with, the volume the sound system applies to our stream and to the device,
// and which other programs play into the same device.
//
// A sink may be one part of a device: PipeWire gives a sound card with four outputs as two
// sinks of two channels each ("Line A", "Line B"), and each of those is a relay in front of the
// card's own node, which other programs never see. The relay has no rate and no sample format
// of its own. For such a sink the watch follows the chain (sink, the relay's stream, the card)
// and takes the rate and the format from the card, the channels from the sink, and the volume
// from all three.
//
// One device leads the graph a stream runs in, and the others follow its clock. Which one that is,
// the stream is told by what it runs with (set_leader). The card's own properties name it too
// ("node.driver-id"), but PipeWire tells nobody when that changes while the card is open: another
// device that took the lead in mid-music was not seen, and one that had gone still counted.
//
// Create, destroy and set_own_node() with the thread loop locked (or from a loop callback).
// fill() may be called from any thread.
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "engine/graph_routes.h"
#include "engine/signal_path.h"

struct pw_core;
struct pw_node_info;
struct pw_registry;
struct spa_dict;
struct spa_hook;
struct spa_pod;

namespace arietta {

// What one Props object of a node says of its volume (`volume` times each channel's): the volumes
// set and the "soft" volumes, lowest and highest of the channels, and per channel what was set
// over what software does (a sound device's own control). A node may answer with more than one
// Props object (a sound card's sink: its volumes, then the card's details: name, device, latency
// offset), and one that names no volume says nothing about it: false, `out` untouched. Until
// 2026-12-11 such an object was read as "volume 1.0", and as it came last, a card whose volume
// PipeWire applied in software (a USB DAC at 46 %) was called bit-perfect.
struct VolumeProps {
	double channel_min = 1.0, channel_max = 1.0, soft_min = 1.0, soft_max = 1.0, hard_min = 1.0, hard_max = 1.0;
	bool muted = false, hard_muted = false, have_soft = false;
};
bool read_volume_props(const spa_pod* param, VolumeProps& out);

// What a node's converter is set to do to the samples beyond bringing them to the device's format (its Props' own
// parameters: a person sets them, for a sound of their own). False where the object says nothing of it.
struct ConverterProps {
	int noise_bits = 0;                 // noise added to so many of the lowest bits ("dither.noise")
	std::string dither;                 // the kind of dither for devices of few bits ("dither.method"), "" for none
	bool filters = false;               // a filter graph is loaded ("audioconvert.filter-graph")
};
bool read_converter_props(const spa_pod* param, ConverterProps& out);

// "Dolby Digital" or "DTS" where the ALSA device of that name encodes what it is given ("a52:0,3", "dca:..."); else "".
std::string alsa_encoder(const std::string& path);

class PwGraphWatch {
public:
	// on_change is called on the loop thread whenever a fact may have changed.
	PwGraphWatch(pw_core* core, std::function<void()> on_change);
	~PwGraphWatch();
	PwGraphWatch(const PwGraphWatch&) = delete;
	PwGraphWatch& operator=(const PwGraphWatch&) = delete;

	// The node id of our stream, once PipeWire has given it one.
	void set_own_node(uint32_t id);
	// Whose clock our stream runs by: the leading node's id and what it calls its clock. Our own id
	// says that nothing leads, because the stream does not run (a pause, a move to another output).
	void set_leader(uint32_t id, std::string clock);
	// On the PipeWire loop only. Zero while unlinked or linked to several targets.
	uint64_t sink_serial() const;
	// Whether our stream leads anywhere at all.
	bool linked() const { return target_id_ != 0xffffffffu; }
	// The name of that sink ("" as above).
	std::string sink_name() const;
	std::string sink_description() const;
	// Writes the target, device format, volumes and other programs into `facts`.
	void fill(PathFacts& facts) const;
	// The programs that have a stream into the node of that name (ours left out). For telling who
	// stands in the way when a stream of ours was not linked. Call with the loop locked.
	std::vector<std::string> users_of(const std::string& node_name) const;

private:
	struct Bound;
	friend struct PwGraphCallbacks;
	void global(uint32_t id, const char* type, const spa_dict* props);
	void global_remove(uint32_t id);
	void recompute();
	void bind(std::unique_ptr<Bound>& slot, uint32_t id, bool as_stream);
	void unbind(std::unique_ptr<Bound>& slot);
	void node_info(Bound& b, const pw_node_info* info);
	void node_param(Bound& b, int seq, uint32_t id, const spa_pod* param);
	void node_done(Bound& b, int seq);
	std::string name_of(uint32_t node) const;

	struct NodeGlobal {
		std::string name, description, application, media_class;
		uint64_t serial = 0;
		uint32_t client = 0;
	};

	std::function<void()> on_change_;
	pw_registry* registry_ = nullptr;
	spa_hook* registry_listener_ = nullptr;
	std::map<uint32_t, NodeGlobal> nodes_;
	std::map<uint32_t, GraphPort> ports_;
	std::map<uint32_t, GraphLink> links_;
	uint32_t own_id_, target_id_;
	std::unique_ptr<Bound> own_, target_;
	// Where the target is one part of a device: the stream that relays it, and the device's own node.
	uint32_t relay_id_, device_id_;
	std::unique_ptr<Bound> relay_, device_;

	mutable std::mutex mutex_;          // guards what fill() reads: the Bound data and what follows here
	std::vector<std::string> others_, also_to_, passed_on_to_;
	std::optional<Wiring> wiring_;      // of our stream's channels to the target's, and on to the device's; none: linked to nothing
	// The node that leads the graph, as our stream was last told while it ran, the name of its clock
	// and its own for words ("" until the registry has announced it). It says something of the card
	// it was told for: a stream that is switched off for a pause is told of nobody, keeps what it
	// was told, and may be linked to another card meanwhile.
	uint32_t leader_id_, leader_for_;
	std::string leader_clock_, leader_name_;
	bool running_ = false;              // it is told now
};

}  // namespace arietta
