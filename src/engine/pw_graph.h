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
// Create, destroy and set_own_node() with the thread loop locked (or from a loop callback).
// fill() may be called from any thread.
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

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

class PwGraphWatch {
public:
	// on_change is called on the loop thread whenever a fact may have changed.
	PwGraphWatch(pw_core* core, std::function<void()> on_change);
	~PwGraphWatch();
	PwGraphWatch(const PwGraphWatch&) = delete;
	PwGraphWatch& operator=(const PwGraphWatch&) = delete;

	// The node id of our stream, once PipeWire has given it one.
	void set_own_node(uint32_t id);
	// On the PipeWire loop only. Zero while unlinked or linked to several targets.
	uint64_t sink_serial() const;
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
	};
	struct LinkGlobal {
		uint32_t out_node, in_node;
	};

	std::function<void()> on_change_;
	pw_registry* registry_ = nullptr;
	spa_hook* registry_listener_ = nullptr;
	std::map<uint32_t, NodeGlobal> nodes_;
	std::map<uint32_t, LinkGlobal> links_;
	uint32_t own_id_, target_id_;
	std::unique_ptr<Bound> own_, target_;
	// Where the target is one part of a device: the stream that relays it, and the device's own node.
	uint32_t relay_id_, device_id_;
	std::unique_ptr<Bound> relay_, device_;

	mutable std::mutex mutex_;          // guards what fill() reads: the Bound data and others_
	std::vector<std::string> others_;
};

}  // namespace arietta
