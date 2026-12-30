// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/pw_graph.h"

#include "engine/pw_channels.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <string_view>
#include <cctype>
#include <set>

#include <pipewire/pipewire.h>
#include <spa/param/audio/dsd-utils.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw-types.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/param/props.h>
#include <spa/pod/iter.h>
#include <spa/utils/dict.h>
#include <spa/utils/string.h>

namespace arietta {

// One node we listen to: our own stream node, the node it is linked to, and behind a sink that
// is one part of a device the relay's stream and the device's own node.
struct PwGraphWatch::Bound {
	PwGraphWatch* watch = nullptr;
	uint32_t id = SPA_ID_INVALID;
	bool as_stream = false;             // its volume is a stream's (ours, a relay's), not a device's
	pw_proxy* proxy = nullptr;
	spa_hook listener{}, proxy_listener{};
	pw_node_info* info = nullptr;       // the node's info, merged from the updates (loop thread)
	// Parameters are asked for again whenever the node says they changed. A parameter that is gone
	// (a closed device has no format) gets no answer, so each question is followed by a sync: if
	// its "done" arrives before any answer, the old value is forgotten.
	struct Query {
		int seq = 0;
		bool answered = false;
	};
	Query format_query, props_query;
	int next_seq = 0;

	// From the node's info (guarded by the watch's mutex).
	bool have_info = false, hardware = false, bluetooth = false;
	std::string name, description;
	uint64_t serial = 0;
	std::string part_of;                // a sink that is one part of a device: the name of the device's own node
	std::set<std::string> part_channels;  // ... and which of its channels it is
	// From its Format param.
	bool have_format = false, format_is_dsd = false;
	std::string format;
	uint32_t rate = 0, channels = 0;
	ChannelLayout layout{};
	unsigned bits = 0;
	bool routed = false;                // a sound device sets its volume (by a route): see gain()
	std::string clock;                  // what its clock is called (clock_name below); empty: it does not say
	// From its Props param, as it says them: the volume of each channel, lowest and highest, and
	// the "soft" volumes if it names any. Which of the two is applied to the samples: gain().
	bool have_volume = false, muted = false, have_soft = false;
	double channel_min = 1.0, channel_max = 1.0, soft_min = 1.0, soft_max = 1.0;
	// For a sound device: what of its volume its own control does (channel over soft volume, per
	// channel), and whether that control is muted (muted, but not in software).
	double hard_min = 1.0, hard_max = 1.0;
	bool hard_muted = false;
	ConverterProps converter;           // from its Props too
	std::string encoder;                // alsa_encoder() of its device
	bool hardware_volume() const { return !as_stream && routed && have_soft; }

	// What the node applies to the samples in software, lowest and highest of its channels.
	// - A stream (ours, a relay's) and a sink whose volume no device sets (a virtual output, a
	//   filter, a card in the Pro Audio profile, which has no routes) apply their channel volumes:
	//   that is all the volume there is.
	// - A sink whose volume a sound device sets says two things: the channel volumes are what the
	//   listener set, the "soft" volumes what of that is left to software (1.0 when the device's
	//   own control does it all). Only the soft ones touch the samples. Whether a device does set
	//   it is told by the sink's count of routes ("device.routes"), which the session manager
	//   goes by too; the volumes themselves read the same in both cases.
	// The first version went by the soft volumes for every sink, the second for every sink with a
	// device, and so called a card in the Pro Audio profile bit-perfect whatever volume was set.
	void gain(double& lowest, double& highest) const {
		const bool soft = !as_stream && routed && have_soft;
		lowest = soft ? soft_min : channel_min;
		highest = soft ? soft_max : channel_max;
	}
	// Muted in software: not where the device's own control does that, as with the volume.
	bool silenced() const { return muted && !(hardware_volume() && hard_muted); }
};

namespace {

// Bits of a sample that a PipeWire sample format carries exactly.
unsigned format_bits(const char* name) {
	if (!name) return 0;
	const std::string n = name;
	if (n.starts_with("S8") || n.starts_with("U8")) return 8;
	if (n.starts_with("S16") || n.starts_with("U16")) return 16;
	if (n.starts_with("S24") || n.starts_with("U24")) return 24;   // also S24_32
	if (n.starts_with("S32") || n.starts_with("U32")) return 32;
	if (n.starts_with("F32")) return 24;                            // a float holds 24 bits exactly
	if (n.starts_with("F64")) return 32;
	return 0;
}

const char* property(const spa_dict* props, const char* key) {
	const char* v = spa_dict_lookup(props, key);
	return v ? v : "";
}

// What PipeWire calls the clock of a node, by which its cards tell whether the device that leads
// the graph keeps their own time: the name it was given (in the Pro Audio profile the inputs and
// outputs of a card share one), else for a card one of its own for what it plays and one for what
// it records ("api.alsa.p-2"). Empty where the node does not say.
std::string clock_name(const spa_dict* props) {
	const std::string given = property(props, "clock.name"), card = property(props, "api.alsa.pcm.card"), factory = property(props, PW_KEY_FACTORY_NAME);
	if (!given.empty() || card.empty()) return given;
	return factory == "api.alsa.pcm.sink" ? "api.alsa.p-" + card : factory == "api.alsa.pcm.source" ? "api.alsa.c-" + card : std::string();
}

}  // namespace

struct PwGraphCallbacks {
	static void global(void* d, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
		static_cast<PwGraphWatch*>(d)->global(id, type, props);
	}
	static void global_remove(void* d, uint32_t id) { static_cast<PwGraphWatch*>(d)->global_remove(id); }
	static void node_info(void* d, const pw_node_info* info) {
		auto* b = static_cast<PwGraphWatch::Bound*>(d);
		b->watch->node_info(*b, info);
	}
	static void node_param(void* d, int seq, uint32_t id, uint32_t, uint32_t, const spa_pod* param) {
		auto* b = static_cast<PwGraphWatch::Bound*>(d);
		b->watch->node_param(*b, seq, id, param);
	}
	static void proxy_done(void* d, int seq) {
		auto* b = static_cast<PwGraphWatch::Bound*>(d);
		b->watch->node_done(*b, seq);
	}
	static const pw_proxy_events& proxy_events() {
		static const pw_proxy_events ev = [] {
			pw_proxy_events e{};
			e.version = PW_VERSION_PROXY_EVENTS;
			e.done = &PwGraphCallbacks::proxy_done;
			return e;
		}();
		return ev;
	}
	static const pw_registry_events& registry_events() {
		static const pw_registry_events ev = [] {
			pw_registry_events e{};
			e.version = PW_VERSION_REGISTRY_EVENTS;
			e.global = &PwGraphCallbacks::global;
			e.global_remove = &PwGraphCallbacks::global_remove;
			return e;
		}();
		return ev;
	}
	static const pw_node_events& node_events() {
		static const pw_node_events ev = [] {
			pw_node_events e{};
			e.version = PW_VERSION_NODE_EVENTS;
			e.info = &PwGraphCallbacks::node_info;
			e.param = &PwGraphCallbacks::node_param;
			return e;
		}();
		return ev;
	}
};

bool read_volume_props(const spa_pod* param, VolumeProps& out) {
	if (!param || !spa_pod_is_object(param)) return false;
	float volume = 1.0f, channel[64], soft[64];
	uint32_t n_channel = 0, n_soft = 0;
	bool mute = false, soft_mute = false, says = false;
	const spa_pod_prop* prop;
	SPA_POD_OBJECT_FOREACH(reinterpret_cast<const spa_pod_object*>(param), prop) {
		switch (prop->key) {
		case SPA_PROP_volume: says = spa_pod_get_float(&prop->value, &volume) == 0 || says; break;
		case SPA_PROP_mute: says = spa_pod_get_bool(&prop->value, &mute) == 0 || says; break;
		case SPA_PROP_softMute: says = spa_pod_get_bool(&prop->value, &soft_mute) == 0 || says; break;
		case SPA_PROP_channelVolumes:
			n_channel = spa_pod_copy_array(&prop->value, SPA_TYPE_Float, channel, 64);
			says = says || n_channel > 0;
			break;
		case SPA_PROP_softVolumes:
			n_soft = spa_pod_copy_array(&prop->value, SPA_TYPE_Float, soft, 64);
			says = says || n_soft > 0;
			break;
		default: break;
		}
	}
	if (!says) return false;
	// Both kinds of volume as the node says them, each times its one volume for all channels;
	// which of them is applied to the samples is decided where they are read (Bound::gain),
	// since it depends on what the node is.
	const auto range = [volume](const float* gains, uint32_t n, double& lowest, double& highest) {
		lowest = highest = volume;
		for (uint32_t i = 0; i < n; ++i) {
			const double g = (double)gains[i] * volume;
			lowest = i == 0 ? g : std::min(lowest, g);
			highest = i == 0 ? g : std::max(highest, g);
		}
	};
	VolumeProps v;
	range(channel, n_channel, v.channel_min, v.channel_max);
	range(soft, n_soft, v.soft_min, v.soft_max);
	// What the device's control does: per channel, what was set over what software does.
	for (uint32_t i = 0; i < n_channel && i < n_soft; ++i) {
		const double g = soft[i] > 0 ? (double)channel[i] / soft[i] : 1.0;
		v.hard_min = i == 0 ? g : std::min(v.hard_min, g);
		v.hard_max = i == 0 ? g : std::max(v.hard_max, g);
	}
	v.hard_muted = mute && !soft_mute;
	v.have_soft = n_soft > 0;
	v.muted = mute || soft_mute;
	out = v;
	return true;
}

bool read_converter_props(const spa_pod* param, ConverterProps& out) {
	if (!param || !spa_pod_is_object(param)) return false;
	const spa_pod_prop* params = spa_pod_find_prop(param, nullptr, SPA_PROP_params);
	if (!params || !spa_pod_is_struct(&params->value)) return false;
	ConverterProps c;
	bool says = false;
	const char* key = nullptr;
	// (SPA_POD_STRUCT_FOREACH is C in the headers of PipeWire 1.4: no C++ compiler takes it.)
	const void* const body = SPA_POD_BODY_CONST(&params->value);
	const uint32_t size = SPA_POD_BODY_SIZE(&params->value);
	for (const spa_pod* item = (const spa_pod*)body; spa_pod_is_inside(body, size, item); item = (const spa_pod*)spa_pod_next(item)) {
		if (!key) {
			if (spa_pod_get_string(item, &key) < 0 || !key) return false;
			continue;
		}
		const std::string_view name = key;
		key = nullptr;
		if (name == "dither.noise") {
			int32_t bits = 0;
			if (spa_pod_get_int(item, &bits) < 0) continue;
			c.noise_bits = std::max(bits, 0);
			says = true;
		} else if (name == "dither.method") {
			const char* method = nullptr;
			if (spa_pod_get_string(item, &method) < 0 || !method) continue;
			c.dither = std::strcmp(method, "none") == 0 ? "" : method;
			says = true;
		} else if (name == "audioconvert.filter-graph" || (name.starts_with("audioconvert.filter-graph.") && std::isdigit((unsigned char)name.back()))) {
			const char* graph = nullptr;
			if (spa_pod_get_string(item, &graph) < 0 || !graph) continue;
			c.filters = c.filters || *graph != 0;
			says = true;
		}
	}
	if (says) out = c;
	return says;
}

std::string alsa_encoder(const std::string& path) {
	// (Also named inside another: "plug:a52:0,3", "plug:'dca:CARD=PCH'".)
	for (const auto& [plugin, name] : {std::pair{"a52", "Dolby Digital"}, std::pair{"dca", "DTS"}, std::pair{"dcahdmi", "DTS"}})
		for (size_t at = 0; (at = path.find(plugin, at)) != std::string::npos; ++at) {
			const size_t end = at + std::strlen(plugin);
			if ((at == 0 || !std::isalnum((unsigned char)path[at - 1])) && (end == path.size() || path[end] == ':' || path[end] == '\'')) return name;
		}
	return {};
}

PwGraphWatch::PwGraphWatch(pw_core* core, std::function<void()> on_change)
	: on_change_(std::move(on_change)), own_id_(SPA_ID_INVALID), target_id_(SPA_ID_INVALID), relay_id_(SPA_ID_INVALID), device_id_(SPA_ID_INVALID), leader_id_(SPA_ID_INVALID), leader_for_(SPA_ID_INVALID) {
	if (!core) return;
	registry_ = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
	if (!registry_) return;
	registry_listener_ = new spa_hook{};
	pw_registry_add_listener(registry_, registry_listener_, &PwGraphCallbacks::registry_events(), this);
}

PwGraphWatch::~PwGraphWatch() {
	unbind(own_);
	unbind(target_);
	unbind(relay_);
	unbind(device_);
	if (registry_listener_) {
		spa_hook_remove(registry_listener_);
		delete registry_listener_;
	}
	if (registry_) pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
}

void PwGraphWatch::set_own_node(uint32_t id) {
	if (!registry_ || id == SPA_ID_INVALID || id == own_id_) return;
	own_id_ = id;
	recompute();
}

void PwGraphWatch::set_leader(uint32_t id, std::string clock) {
	{
		std::lock_guard lock(mutex_);
		running_ = id != SPA_ID_INVALID && id != own_id_;
		if (running_) {
			leader_id_ = id;
			leader_clock_ = std::move(clock);
		}
	}
	recompute();
}

void PwGraphWatch::bind(std::unique_ptr<Bound>& slot, uint32_t id, bool as_stream) {
	unbind(slot);
	auto b = std::make_unique<Bound>();
	b->watch = this;
	b->id = id;
	b->as_stream = as_stream;
	b->proxy = static_cast<pw_proxy*>(pw_registry_bind(registry_, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
	if (!b->proxy) return;
	pw_node_add_listener(reinterpret_cast<pw_node*>(b->proxy), &b->listener, &PwGraphCallbacks::node_events(), b.get());
	pw_proxy_add_listener(b->proxy, &b->proxy_listener, &PwGraphCallbacks::proxy_events(), b.get());
	std::lock_guard lock(mutex_);
	slot = std::move(b);
}

void PwGraphWatch::unbind(std::unique_ptr<Bound>& slot) {
	std::unique_ptr<Bound> b;
	{
		std::lock_guard lock(mutex_);
		b = std::move(slot);
	}
	if (!b) return;
	spa_hook_remove(&b->listener);
	spa_hook_remove(&b->proxy_listener);
	if (b->proxy) pw_proxy_destroy(b->proxy);
	if (b->info) pw_node_info_free(b->info);
}

void PwGraphWatch::global(uint32_t id, const char* type, const spa_dict* props) {
	if (!type || !props) return;
	if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
		NodeGlobal n;
		if (const char* v = spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL)) n.serial = std::strtoull(v, nullptr, 10);
		if (const char* v = spa_dict_lookup(props, PW_KEY_NODE_NAME)) n.name = v;
		if (const char* v = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION)) n.description = v;
		if (const char* v = spa_dict_lookup(props, PW_KEY_APP_NAME)) n.application = v;
		if (const char* v = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS)) n.media_class = v;
		if (const char* v = spa_dict_lookup(props, PW_KEY_CLIENT_ID)) n.client = (uint32_t)std::strtoul(v, nullptr, 10);
		nodes_[id] = std::move(n);
		recompute();
	} else if (std::strcmp(type, PW_TYPE_INTERFACE_Link) == 0) {
		const char* out = spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_NODE);
		const char* in = spa_dict_lookup(props, PW_KEY_LINK_INPUT_NODE);
		if (!out || !in) return;
		const auto number = [](const char* v) { return v ? (uint32_t)std::strtoul(v, nullptr, 10) : 0u; };
		links_[id] = {number(out), number(spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_PORT)), number(in), number(spa_dict_lookup(props, PW_KEY_LINK_INPUT_PORT))};
		recompute();
	} else if (std::strcmp(type, PW_TYPE_INTERFACE_Port) == 0) {
		// (It comes before any link to it.)
		GraphPort port;
		if (const char* v = spa_dict_lookup(props, PW_KEY_NODE_ID)) port.node = (uint32_t)std::strtoul(v, nullptr, 10);
		if (const char* v = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL)) port.channel = v;
		ports_[id] = std::move(port);
	}
}

void PwGraphWatch::global_remove(uint32_t id) {
	const bool was_link = links_.erase(id) > 0;
	const bool was_node = nodes_.erase(id) > 0;
	ports_.erase(id);
	// The leader has gone, and its number may be dealt out again: whom the stream follows now it is told.
	if (was_node && id == leader_id_) {
		std::lock_guard lock(mutex_);
		leader_id_ = SPA_ID_INVALID;
	}
	if (was_link || was_node) recompute();
}

uint64_t PwGraphWatch::sink_serial() const {
	const auto node = nodes_.find(target_id_);
	if (node == nodes_.end() || node->second.media_class != "Audio/Sink") return 0;
	for (const auto& [id, link] : links_)
		if (link.out_node == own_id_ && link.in_node != target_id_) return 0;
	return node->second.serial;
}

std::string PwGraphWatch::sink_name() const { return sink_serial() ? nodes_.at(target_id_).name : std::string(); }
std::string PwGraphWatch::sink_description() const { return sink_serial() ? nodes_.at(target_id_).description : std::string(); }

std::vector<std::string> PwGraphWatch::users_of(const std::string& node_name) const {
	std::vector<std::string> users;
	uint32_t node = SPA_ID_INVALID;
	for (const auto& [id, n] : nodes_)
		if (n.name == node_name) node = id;
	if (node == SPA_ID_INVALID) return users;
	std::vector<uint32_t> seen;
	for (const auto& [id, link] : links_) {
		if (link.in_node != node || link.out_node == own_id_ || std::find(seen.begin(), seen.end(), link.out_node) != seen.end()) continue;
		seen.push_back(link.out_node);
		users.push_back(name_of(link.out_node));
	}
	std::sort(users.begin(), users.end());
	users.erase(std::unique(users.begin(), users.end()), users.end());
	return users;
}

std::string PwGraphWatch::name_of(uint32_t node) const {
	const auto it = nodes_.find(node);
	if (it == nodes_.end()) return "node " + std::to_string(node);
	const NodeGlobal& n = it->second;
	return !n.application.empty() ? n.application : !n.description.empty() ? n.description : !n.name.empty() ? n.name : "node " + std::to_string(node);
}

// Works out which node our stream is linked to and who else is linked to that node.
void PwGraphWatch::recompute() {
	// A node can only be bound once the registry has announced it to us: PipeWire refuses a bind to
	// an object that is newer than what this client has been told about. Our own node's id is known
	// before its announcement arrives, so both nodes wait for theirs here.
	const bool own_known = own_id_ != SPA_ID_INVALID && nodes_.count(own_id_) != 0;
	if (own_known && (!own_ || own_->id != own_id_)) bind(own_, own_id_, true);
	else if (!own_known && own_) unbind(own_);

	uint32_t target = SPA_ID_INVALID;
	if (own_id_ != SPA_ID_INVALID)
		for (const auto& [id, link] : links_)
			if (link.out_node == own_id_) {
				target = link.in_node;
				break;
			}
	if (target != SPA_ID_INVALID && nodes_.count(target) == 0) target = SPA_ID_INVALID;
	if (target != target_id_) {
		target_id_ = target;
		if (target == SPA_ID_INVALID) unbind(target_);
		else bind(target_, target, false);
	}
	// A target that is one part of a device (it says so once its properties have come): the
	// device's own node is named by it, and the relay is the stream that leads from the sink into
	// that node (the session manager names it after the sink).
	uint32_t device = SPA_ID_INVALID, relay = SPA_ID_INVALID;
	if (target_id_ != SPA_ID_INVALID && target_ && !target_->part_of.empty()) {
		const std::string sink_name = nodes_[target_id_].name;
		for (const auto& [id, n] : nodes_)
			if (n.name == target_->part_of) device = id;
		if (device != SPA_ID_INVALID && !sink_name.empty())
			for (const auto& [id, link] : links_) {
				if (link.in_node != device || link.out_node == target_id_) continue;
				const auto from = nodes_.find(link.out_node);
				if (from != nodes_.end() && from->second.name.starts_with(sink_name)) relay = link.out_node;
			}
	}
	if (device != device_id_) {
		device_id_ = device;
		if (device == SPA_ID_INVALID) unbind(device_);
		else bind(device_, device, false);
	}
	if (relay != relay_id_) {
		relay_id_ = relay;
		if (relay == SPA_ID_INVALID) unbind(relay_);
		else bind(relay_, relay, true);
	}
	std::vector<std::string> others;
	std::set<uint32_t> seen;
	if (target_id_ != SPA_ID_INVALID)
		for (const auto& [id, link] : links_)
			if (link.in_node == target_id_ && link.out_node != own_id_ && seen.insert(link.out_node).second) others.push_back(name_of(link.out_node));
	// Into the device's own node lead the relays of its parts, each to channels of its own: what
	// plays on another part is not mixed with ours. Anything else that leads there is.
	if (device_id_ != SPA_ID_INVALID)
		for (const auto& [id, link] : links_) {
			if (link.in_node != device_id_ || link.out_node == relay_id_ || link.out_node == own_id_) continue;
			const auto from = nodes_.find(link.out_node);
			if (from != nodes_.end() && from->second.media_class == "Stream/Output/Audio/Internal") continue;
			if (seen.insert(link.out_node).second) others.push_back(name_of(link.out_node));
		}
	std::sort(others.begin(), others.end());
	// Where our stream leads beside the target, and where what the target is given is given too: from its
	// monitor (or its device's) to another output, by whatever way. A program that listens to a monitor and
	// plays nothing elsewhere is no output.
	std::vector<std::string> also_to, passed_on_to;
	std::set<uint32_t> beside;
	std::optional<Wiring> wires;
	if (own_id_ != SPA_ID_INVALID)
		for (const auto& [id, link] : links_)
			if (link.out_node == own_id_ && link.in_node != target_id_ && beside.insert(link.in_node).second) also_to.push_back(name_of(link.in_node));
	if (target_id_ != SPA_ID_INVALID) {
		std::map<uint32_t, GraphNode> graph;
		for (const auto& [id, n] : nodes_) graph[id] = {n.media_class.starts_with("Audio/Sink") || n.media_class.starts_with("Audio/Duplex"), n.client};
		std::vector<uint32_t> ours{target_id_};
		for (const uint32_t part : {device_id_, relay_id_})
			if (part != SPA_ID_INVALID) ours.push_back(part);
		for (const uint32_t id : outputs_behind(links_, graph, ours, own_id_))
			if (beside.insert(id).second) passed_on_to.push_back(name_of(id));
		wires = wiring(links_, ports_, own_id_, target_id_);
		if (device_id_ != SPA_ID_INVALID && relay_id_ != SPA_ID_INVALID) {
			const Wiring on = wiring(links_, ports_, relay_id_, device_id_, target_ ? target_->part_channels : std::set<std::string>());
			wires = Wiring{std::min(wires->channels, on.channels), wires->crossed || on.crossed};
		}
	}
	{
		std::lock_guard lock(mutex_);
		others_ = std::move(others);
		also_to_ = std::move(also_to);
		passed_on_to_ = std::move(passed_on_to);
		wiring_ = wires;
		// (The card: the device's own node, where the target is one part of it.)
		if (running_) leader_for_ = device_id_ != SPA_ID_INVALID ? device_id_ : target_id_;
		leader_name_ = nodes_.count(leader_id_) ? name_of(leader_id_) : std::string();
	}
	if (on_change_) on_change_();
}

void PwGraphWatch::node_info(Bound& b, const pw_node_info* update) {
	if (!update) return;
	// An update carries only what changed (its property list is empty unless the properties did), so
	// it is merged into a full copy first. The merge also counts, per parameter, the changes that
	// were not looked at yet.
	b.info = pw_node_info_merge(b.info, update, b.info == nullptr);
	if (!b.info) return;
	bool part_changed = false;
	{
		std::lock_guard lock(mutex_);
		if (const spa_dict* props = b.info->props) {
			const char* api = spa_dict_lookup(props, PW_KEY_DEVICE_API);
			const char* factory = spa_dict_lookup(props, PW_KEY_FACTORY_NAME);
			const char* alsa_path = spa_dict_lookup(props, "api.alsa.path");
			b.routed = std::atoi(property(props, "device.routes")) > 0;
			b.bluetooth = (api && std::strcmp(api, "bluez5") == 0) || (factory && std::strncmp(factory, "api.bluez5", 10) == 0);
			b.hardware = !b.bluetooth && ((api && std::strcmp(api, "alsa") == 0) || (factory && std::strncmp(factory, "api.alsa", 8) == 0) || alsa_path);
			const char* d = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
			if (!d) d = spa_dict_lookup(props, PW_KEY_NODE_NICK);
			if (!d) d = spa_dict_lookup(props, PW_KEY_NODE_NAME);
			b.description = d ? d : "";
			b.name = property(props, PW_KEY_NODE_NAME);
			b.serial = std::strtoull(property(props, PW_KEY_OBJECT_SERIAL), nullptr, 10);
			b.encoder = alsa_path ? alsa_encoder(alsa_path) : std::string();
			b.clock = clock_name(props);
			// One part of a device (PipeWire's own way with a card whose outputs are given as
			// several sinks): it names the device's node, which says of itself that it is the whole.
			const char* whole = spa_dict_lookup(props, "api.alsa.split.name");
			const char* is_whole = spa_dict_lookup(props, "api.alsa.split.parent");
			const std::string part_of = whole && !(is_whole && spa_atob(is_whole)) ? whole : "";
			part_changed = part_of != b.part_of;
			b.part_of = part_of;
			if (const char* v = part_of.empty() ? nullptr : spa_dict_lookup(props, "api.alsa.split.position")) {
				b.part_channels.clear();
				std::string name;
				for (const char* c = v;; ++c) {
					if (*c != 0 && std::isalnum((unsigned char)*c)) name += *c;
					else if (!name.empty()) b.part_channels.insert(std::exchange(name, {}));
					if (*c == 0) break;
				}
			}
			b.have_info = true;
		}
	}
	// The chain behind the target is looked for once the target has said what it is.
	if (part_changed && &b == target_.get()) recompute();
	if (update->change_mask & PW_NODE_CHANGE_MASK_PARAMS)
		for (uint32_t i = 0; i < b.info->n_params; ++i) {
			spa_param_info& param = b.info->params[i];
			if (param.user == 0) continue;
			param.user = 0;
			Bound::Query* query = param.id == SPA_PARAM_Format ? &b.format_query : param.id == SPA_PARAM_Props ? &b.props_query : nullptr;
			if (!query) continue;
			if (!(param.flags & SPA_PARAM_INFO_READ)) {   // nothing to read: the value is gone
				std::lock_guard lock(mutex_);
				(param.id == SPA_PARAM_Format ? b.have_format : b.have_volume) = false;
				query->seq = 0;
				continue;
			}
			query->seq = ++b.next_seq;
			query->answered = false;
			pw_node_enum_params(reinterpret_cast<pw_node*>(b.proxy), query->seq, param.id, 0, UINT32_MAX, nullptr);
			pw_proxy_sync(b.proxy, query->seq);
		}
	if (on_change_) on_change_();
}

// The node has answered everything asked before this sync.
void PwGraphWatch::node_done(Bound& b, int seq) {
	bool changed = false;
	{
		std::lock_guard lock(mutex_);
		if (b.format_query.seq == seq && !b.format_query.answered && b.have_format) {
			b.have_format = false;
			changed = true;
		}
		if (b.props_query.seq == seq && !b.props_query.answered && b.have_volume) {
			b.have_volume = false;
			changed = true;
		}
	}
	if (changed && on_change_) on_change_();
}

void PwGraphWatch::node_param(Bound& b, int seq, uint32_t id, const spa_pod* param) {
	if (!param) return;
	{
		std::lock_guard lock(mutex_);
		if (id == SPA_PARAM_Format && b.format_query.seq == seq) b.format_query.answered = true;
		if (id == SPA_PARAM_Format) {
			uint32_t mtype = 0, msub = 0;
			if (spa_format_parse(param, &mtype, &msub) < 0 || mtype != SPA_MEDIA_TYPE_audio) return;
			if (msub == SPA_MEDIA_SUBTYPE_raw) {
				spa_audio_info_raw info{};
				if (spa_format_audio_raw_parse(param, &info) < 0) return;
				const char* name = spa_type_audio_format_to_short_name(info.format);
				b.format = name ? name : "";
				b.bits = format_bits(name);
				b.rate = info.rate;
				b.channels = info.channels;
				b.layout = from_spa_positions(info.position, info.channels);
				b.format_is_dsd = false;
				b.have_format = true;
			} else if (msub == SPA_MEDIA_SUBTYPE_dsd) {
				spa_audio_info_dsd info{};
				if (spa_format_audio_dsd_parse(param, &info) < 0) return;
				b.format = "DSD";
				b.bits = 1;
				b.rate = info.rate;
				b.channels = info.channels;
				b.layout = from_spa_positions(info.position, info.channels);
				b.format_is_dsd = true;
				b.have_format = true;
			}
		} else if (id == SPA_PARAM_Props) {
			read_converter_props(param, b.converter);
			VolumeProps v;
			if (read_volume_props(param, v)) {
				if (b.props_query.seq == seq) b.props_query.answered = true;
				b.channel_min = v.channel_min;
				b.channel_max = v.channel_max;
				b.soft_min = v.soft_min;
				b.soft_max = v.soft_max;
				b.hard_min = v.hard_min;
				b.hard_max = v.hard_max;
				b.hard_muted = v.hard_muted;
				b.have_soft = v.have_soft;
				b.muted = v.muted;
				b.have_volume = true;
			}
		}
	}
	if (on_change_) on_change_();
}

void PwGraphWatch::fill(PathFacts& f) const {
	std::lock_guard lock(mutex_);
	f.also_to = also_to_;
	f.passed_on_to = passed_on_to_;
	if (wiring_) {
		f.linked_channels = (int)wiring_->channels;
		f.crossed_channels = wiring_->crossed;
	}
	if (own_ && own_->have_volume) {
		f.have_stream_volume = true;
		own_->gain(f.stream_volume_min, f.stream_volume_max);
		f.stream_muted = own_->muted;
	}
	if (target_ && target_->have_info) {
		f.have_target = true;
		f.target = target_->description;
		f.target_id = target_->name;
		f.target_serial = target_->serial;
		f.hardware = target_->hardware;
		f.bluetooth = target_->bluetooth;
		if (target_->part_of.empty()) {
			if (target_->have_format) {
				f.have_device_format = true;
				f.device_is_dsd = target_->format_is_dsd;
				f.device_format = target_->format;
				f.device_rate = target_->rate;
				f.device_channels = target_->channels;
				f.device_layout = target_->layout;
				f.device_bits = target_->bits;
			}
			if (target_->have_volume) {
				f.have_device_volume = true;
				target_->gain(f.device_volume_min, f.device_volume_max);
				f.device_muted = target_->silenced();
				if (target_->hardware && target_->hardware_volume()) {
					f.have_hardware_volume = true;
					f.hardware_volume_min = target_->hard_min;
					f.hardware_volume_max = target_->hard_max;
					f.hardware_muted = target_->hard_muted;
				}
			}
		} else {
			// One part of a device. The rate and the sample format are the device's own; the
			// channels are the part's (two of the device's four); the volume is what the sink,
			// its relay and the device apply one after the other. Until all of the chain has
			// answered, nothing is said: the path line then has it among what is not checked yet.
			if (device_ && device_->have_format) {
				f.have_device_format = true;
				f.device_is_dsd = device_->format_is_dsd;
				f.device_format = device_->format;
				f.device_rate = device_->rate;
				f.device_bits = device_->bits;
				f.device_channels = target_->have_format ? target_->channels : 0;
				f.device_layout = target_->layout;
			}
			if (target_->have_volume && relay_ && relay_->have_volume && device_ && device_->have_volume) {
				f.have_device_volume = true;
				f.device_volume_min = f.device_volume_max = 1.0;
				for (const Bound* node : {target_.get(), relay_.get(), device_.get()}) {
					double lowest = 1.0, highest = 1.0;
					node->gain(lowest, highest);
					f.device_volume_min *= lowest;
					f.device_volume_max *= highest;
				}
				f.device_muted = target_->silenced() || relay_->silenced() || device_->silenced();
				if (device_->hardware && device_->hardware_volume()) {
					f.have_hardware_volume = true;
					f.hardware_volume_min = device_->hard_min;
					f.hardware_volume_max = device_->hard_max;
					f.hardware_muted = device_->hard_muted;
				}
			}
		}
	}
	// A card that does not lead the graph follows the clock of the one that does, and PipeWire
	// resamples what it plays all the time to keep them together, unless both go by one clock: it
	// goes by the name of the leader's. (A virtual output keeps no time of its own.)
	if (const Bound* card = target_ && !target_->part_of.empty() ? device_.get() : target_.get(); card && card->hardware) {
		if (leader_id_ == SPA_ID_INVALID || leader_for_ != card->id) f.clock_open = true;
		else if (leader_id_ != card->id && (card->clock.empty() || leader_name_.empty())) f.clock_open = true;
		else if (leader_id_ != card->id && card->clock != leader_clock_) f.clock_of = leader_name_;
	}
	// What their converters are set to do, each once: our stream's, the sink's and those of a card given in parts.
	const auto add = [&](Fact what) {
		if (std::find(f.converter.begin(), f.converter.end(), what) == f.converter.end()) f.converter.push_back(std::move(what));
	};
	for (const Bound* node : {own_.get(), target_.get(), relay_.get(), device_.get()}) {
		if (!node) continue;
		if (!node->encoder.empty()) f.encoded_to = node->encoder;
		if (node->converter.noise_bits > 0) add(fact(Phrase::SystemAddsNoise));
		if (node->converter.filters) add(fact(Phrase::SystemFilters));
		// (Its dither is only at work where a device takes few bits.)
		if (node != own_.get() && !node->converter.dither.empty() && f.have_device_format && !f.device_is_dsd && f.device_bits > 0 && f.device_bits < 24)
			add(fact(Phrase::SystemDithers, {}, {node->converter.dither}));
	}
	f.others = others_;
}

}  // namespace arietta
