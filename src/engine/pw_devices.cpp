// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/pw_devices.h"

#include "engine/pw_channels.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <list>
#include <mutex>

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/debug/types.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/iec958-types.h>
#include <spa/param/audio/raw-types.h>
#include <spa/param/props.h>
#include <spa/pod/iter.h>
#include <spa/utils/result.h>
#include <spa/utils/string.h>

namespace arietta {

namespace {

const uint32_t kUsualRates[] = {32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
// DSD64 to DSD1024, both families, as bits per second.
const uint32_t kDsdRates[] = {2822400, 3072000, 5644800, 6144000, 11289600, 12288000, 22579200, 24576000, 45158400, 49152000};

unsigned format_bits(const char* name) {
	if (!name) return 0;
	const std::string n = name;
	if (n.starts_with("S8") || n.starts_with("U8")) return 8;
	if (n.starts_with("S16") || n.starts_with("U16")) return 16;
	if (n.starts_with("S24") || n.starts_with("U24")) return 24;
	if (n.starts_with("S32") || n.starts_with("U32")) return 32;
	return 0;   // float formats are the sound system's own, not something a device takes
}

// The numbers a format property allows: one value, a list, or a range.
struct Allowed {
	bool known = false, range = false;
	std::vector<uint32_t> values;   // a list; for a range: lowest and highest
	bool takes(uint32_t v) const {
		if (!known) return true;
		if (range) return values.size() == 2 && v >= values[0] && v <= values[1];
		return std::find(values.begin(), values.end(), v) != values.end();
	}
};

Allowed read_allowed(const spa_pod* format, uint32_t key) {
	Allowed a;
	const spa_pod_prop* prop = spa_pod_find_prop(format, nullptr, key);
	if (!prop) return a;
	uint32_t n = 0, choice = SPA_CHOICE_None;
	const spa_pod* values = spa_pod_get_values(&prop->value, &n, &choice);
	if (!values || n == 0 || (values->type != SPA_TYPE_Int && values->type != SPA_TYPE_Id)) return a;
	const auto* v = static_cast<const uint32_t*>(SPA_POD_BODY_CONST(values));
	a.known = true;
	if (choice == SPA_CHOICE_Range || choice == SPA_CHOICE_Step) {
		if (n < 3) return Allowed{};
		a.range = true;
		a.values = {v[1], v[2]};
	} else if (choice == SPA_CHOICE_Enum) {
		for (uint32_t i = 1; i < n; ++i) a.values.push_back(v[i]);   // v[0] is the default, repeated in the list
		if (a.values.empty()) a.values.push_back(v[0]);
	} else {
		a.values.push_back(v[0]);
	}
	return a;
}

struct Lister;

struct Sink {
	Lister* lister = nullptr;
	uint32_t id = 0;
	pw_proxy* proxy = nullptr;
	spa_hook listener{};
	DeviceCaps caps;
	Allowed pcm_rates, dsd_byte_rates;
	bool has_pcm = false, has_dsd = false;
	// A sound card whose outputs the sound system offers as several sinks: the card's own node is
	// kept from other programs (`whole`), and each sink that is a part of it names it (`part_of`)
	// and says which of its channels it is. What the card can do is asked of the card.
	bool whole = false;
	std::string part_of;
	std::vector<std::string> part_channels, all_channels;
	// For a report (pipewire_report): its properties, the formats it offers, the one it runs at, its volumes.
	std::vector<std::string> props_text, offered_text;
	std::string format_now, volumes, alsa_device;
};

struct Lister {
	pw_main_loop* loop = nullptr;
	pw_context* context = nullptr;
	pw_core* core = nullptr;
	pw_registry* registry = nullptr;
	spa_hook core_listener{}, registry_listener{}, settings_listener{}, defaults_listener{};
	pw_proxy* settings = nullptr;
	pw_proxy* defaults = nullptr;
	std::list<Sink> sinks;
	// From the "settings" metadata.
	uint32_t clock_rate = 0, force_rate = 0;
	std::vector<uint32_t> allowed_rates;
	bool have_settings = false;
	std::string default_sink;
	int sync_seq = 0, rounds = 0;
	bool failed = false;
	std::string error;
	bool detail = false;            // for a report: also each sink's properties, format and volumes
	std::string server_version;
};

// A property of a sink worth a report: what describes the device and how the sound system
// drives it. Left out: numbers of the moment (ids, serials), and anything that could name a
// person or a computer.
bool reportable(const char* key) {
	static const char* const left_out[] = {"object.id", "object.serial", "client.id", "factory.id", "device.id", "alsa.sync.id", "node.loop.name", "library.name"};
	for (const char* l : left_out)
		if (std::strcmp(key, l) == 0) return false;
	for (const char* part : {"serial", "host", "user", "process", ".pid", "application.", "address", ".ip."})
		if (std::strstr(key, part)) return false;
	const size_t length = std::strlen(key);
	if (length >= 3 && std::strcmp(key + length - 3, ".ip") == 0) return false;   // raop.ip and the like
	return true;
}

// A format the way a person can read it: "PCM S32LE, S24LE, rates 44100 to 384000, 2 channels: FL FR".
std::string format_words(const spa_pod* param) {
	uint32_t mtype = 0, msub = 0;
	if (spa_format_parse(param, &mtype, &msub) < 0) return "(a format that cannot be read)";
	if (mtype != SPA_MEDIA_TYPE_audio) return "(not audio)";
	std::string out = msub == SPA_MEDIA_SUBTYPE_raw ? "PCM" : msub == SPA_MEDIA_SUBTYPE_dsd ? "DSD" : msub == SPA_MEDIA_SUBTYPE_iec958 ? "IEC958 (coded streams)" : "subtype " + std::to_string(msub);
	const auto numbers = [](const Allowed& a, const char* unit) {
		std::string t;
		if (a.range && a.values.size() == 2) return std::to_string(a.values[0]) + " to " + std::to_string(a.values[1]) + unit;
		for (uint32_t v : a.values) t += (t.empty() ? "" : " ") + std::to_string(v);
		return t + unit;
	};
	const Allowed formats = read_allowed(param, SPA_FORMAT_AUDIO_format);
	if (formats.known) {
		std::string names;
		for (uint32_t f : formats.values) {
			const char* n = spa_type_audio_format_to_short_name(f);
			names += (names.empty() ? " " : ", ") + std::string(n ? n : "?");
		}
		out += names;
	}
	const Allowed codecs = read_allowed(param, SPA_FORMAT_AUDIO_iec958Codec);
	if (codecs.known) {
		std::string names;
		for (uint32_t c : codecs.values) {
			const char* n = spa_debug_type_find_short_name(spa_type_audio_iec958_codec, c);
			names += (names.empty() ? " " : ", ") + std::string(n ? n : "?");
		}
		out += names;
	}
	const Allowed rates = read_allowed(param, SPA_FORMAT_AUDIO_rate);
	if (rates.known) out += ", rate" + std::string(rates.values.size() == 1 && !rates.range ? " " : "s ") + numbers(rates, msub == SPA_MEDIA_SUBTYPE_dsd ? " bytes a second a channel" : " Hz");
	const Allowed channels = read_allowed(param, SPA_FORMAT_AUDIO_channels);
	if (channels.known) out += ", " + numbers(channels, " channels");
	if (const spa_pod_prop* prop = spa_pod_find_prop(param, nullptr, SPA_FORMAT_AUDIO_position)) {
		uint32_t ids[64];
		const uint32_t n = spa_pod_copy_array(&prop->value, SPA_TYPE_Id, ids, 64);
		std::string names;
		for (uint32_t i = 0; i < n; ++i) {
			const char* name = spa_debug_type_find_short_name(spa_type_audio_channel, ids[i]);
			names += (names.empty() ? "" : " ") + std::string(name ? name : "?");
		}
		if (!names.empty()) out += ": " + names;
	}
	if (msub == SPA_MEDIA_SUBTYPE_dsd) {
		int32_t interleave = 0;
		uint32_t bitorder = 0;
		if (const spa_pod_prop* p = spa_pod_find_prop(param, nullptr, SPA_FORMAT_AUDIO_interleave)) spa_pod_get_int(&p->value, &interleave);
		if (const spa_pod_prop* p = spa_pod_find_prop(param, nullptr, SPA_FORMAT_AUDIO_bitorder)) spa_pod_get_id(&p->value, &bitorder);
		out += ", interleave " + std::to_string(interleave) + ", bit order " + (bitorder == SPA_PARAM_BITORDER_msb ? "MSB" : bitorder == SPA_PARAM_BITORDER_lsb ? "LSB" : "?");
	}
	return out;
}

// "volume 1.000, mute no, channels 1.000 1.000, soft 1.000 1.000"
std::string volume_words(const spa_pod* param) {
	if (!spa_pod_is_object(param)) return {};
	std::string out;
	const auto floats = [](const spa_pod* pod) {
		float values[64];
		const uint32_t n = spa_pod_copy_array(pod, SPA_TYPE_Float, values, 64);
		std::string t;
		for (uint32_t i = 0; i < n; ++i) {
			char buf[32];
			std::snprintf(buf, sizeof buf, "%s%.3f", t.empty() ? "" : " ", values[i]);
			t += buf;
		}
		return t;
	};
	const spa_pod_prop* prop;
	SPA_POD_OBJECT_FOREACH(reinterpret_cast<const spa_pod_object*>(param), prop) {
		float f = 0;
		bool b = false;
		char buf[64];
		switch (prop->key) {
			case SPA_PROP_volume:
				if (spa_pod_get_float(&prop->value, &f) == 0) std::snprintf(buf, sizeof buf, "volume %.3f", f), out += (out.empty() ? "" : ", ") + std::string(buf);
				break;
			case SPA_PROP_mute:
				if (spa_pod_get_bool(&prop->value, &b) == 0) out += (out.empty() ? "" : ", ") + std::string("mute ") + (b ? "yes" : "no");
				break;
			case SPA_PROP_channelVolumes: out += (out.empty() ? "" : ", ") + std::string("channel volumes ") + floats(&prop->value); break;
			case SPA_PROP_softVolumes: out += (out.empty() ? "" : ", ") + std::string("soft volumes ") + floats(&prop->value); break;
			case SPA_PROP_softMute:
				if (spa_pod_get_bool(&prop->value, &b) == 0) out += (out.empty() ? "" : ", ") + std::string("soft mute ") + (b ? "yes" : "no");
				break;
			default: break;
		}
	}
	return out;
}

// "[ 44100, 48000 ]" or "44100" -> numbers
std::vector<uint32_t> numbers_in(const char* text) {
	std::vector<uint32_t> out;
	for (const char* p = text; p && *p;) {
		if (*p >= '0' && *p <= '9') {
			char* end = nullptr;
			out.push_back((uint32_t)std::strtoul(p, &end, 10));
			p = end;
		} else {
			++p;
		}
	}
	return out;
}

// "[AUX0,AUX1]" or "[ FL, FR ]" -> names
std::vector<std::string> names_in(const char* text) {
	std::vector<std::string> out;
	std::string word;
	for (const char* p = text; p && *p; ++p) {
		const bool letter = std::isalnum((unsigned char)*p) != 0;
		if (letter) word += *p;
		if ((!letter || p[1] == 0) && !word.empty()) {
			out.push_back(word);
			word.clear();
		}
	}
	return out;
}

// "outputs 1 and 2 of 4": where the channels of a part lie among those of the whole device.
std::string part_words(const std::vector<std::string>& part, const std::vector<std::string>& all) {
	std::vector<size_t> places;
	for (const std::string& channel : part) {
		const auto at = std::find(all.begin(), all.end(), channel);
		if (at == all.end()) return {};
		places.push_back((size_t)(at - all.begin()) + 1);
	}
	if (places.empty() || all.size() <= places.size()) return {};
	std::string words = places.size() == 1 ? "output " : "outputs ";
	for (size_t i = 0; i < places.size(); ++i)
		words += (i == 0 ? "" : i + 1 == places.size() ? " and " : ", ") + std::to_string(places[i]);
	return words + " of " + std::to_string(all.size());
}

int on_settings(void* data, uint32_t, const char* key, const char*, const char* value) {
	auto* l = static_cast<Lister*>(data);
	if (!key || !value) return 0;
	l->have_settings = true;
	const std::vector<uint32_t> n = numbers_in(value);
	if (std::strcmp(key, "clock.rate") == 0 && !n.empty()) l->clock_rate = n[0];
	else if (std::strcmp(key, "clock.force-rate") == 0 && !n.empty()) l->force_rate = n[0];
	else if (std::strcmp(key, "clock.allowed-rates") == 0) l->allowed_rates = n;
	return 0;
}

int on_defaults(void* data, uint32_t, const char* key, const char*, const char* value) {
	auto* l = static_cast<Lister*>(data);
	if (!key || !value || std::strcmp(key, "default.audio.sink") != 0) return 0;
	// {"name":"<node name>"}
	const char* at = std::strstr(value, "\"name\"");
	if (!at) return 0;
	at = std::strchr(at + 6, '"');
	if (!at) return 0;
	const char* end = std::strchr(at + 1, '"');
	if (end) l->default_sink.assign(at + 1, end);
	return 0;
}

void on_node_info(void* data, const pw_node_info* info) {
	auto* s = static_cast<Sink*>(data);
	if (!info || !info->props || !(info->change_mask & PW_NODE_CHANGE_MASK_PROPS)) return;
	const char* name = spa_dict_lookup(info->props, PW_KEY_NODE_NAME);
	const char* description = spa_dict_lookup(info->props, PW_KEY_NODE_DESCRIPTION);
	const char* api = spa_dict_lookup(info->props, PW_KEY_DEVICE_API);
	const char* factory = spa_dict_lookup(info->props, PW_KEY_FACTORY_NAME);
	s->caps.id = name ? name : "";
	s->caps.name = description ? description : s->caps.id;
	s->caps.hardware = (api && std::strcmp(api, "alsa") == 0) || (factory && std::strncmp(factory, "api.alsa", 8) == 0) ||
	                   spa_dict_lookup(info->props, "api.alsa.path");
	if (s->lister->detail) {
		s->props_text.clear();
		const spa_dict_item* item;
		spa_dict_for_each(item, info->props)
			if (item->key && item->value && reportable(item->key)) s->props_text.push_back(std::string(item->key) + " = " + item->value);
		std::sort(s->props_text.begin(), s->props_text.end());
	}
	const char* card = spa_dict_lookup(info->props, "alsa.card");
	const char* device = spa_dict_lookup(info->props, "alsa.device");
	if (card && device) s->alsa_device = std::string("hw:") + card + "," + device;
	const char* whole = spa_dict_lookup(info->props, "api.alsa.split.name");
	const char* is_whole = spa_dict_lookup(info->props, "api.alsa.split.parent");
	if (whole && !(is_whole && spa_atob(is_whole))) {
		s->part_of = whole;
		if (const char* v = spa_dict_lookup(info->props, "api.alsa.split.position")) s->part_channels = names_in(v);
		if (const char* v = spa_dict_lookup(info->props, "api.alsa.split.hw-position")) s->all_channels = names_in(v);
	}
}

void on_node_param(void* data, int, uint32_t id, uint32_t, uint32_t, const spa_pod* param) {
	auto* s = static_cast<Sink*>(data);
	if (param && s->lister->detail) {
		if (id == SPA_PARAM_EnumFormat) s->offered_text.push_back(format_words(param));
		else if (id == SPA_PARAM_Format) s->format_now = format_words(param);
		else if (id == SPA_PARAM_Props) s->volumes = volume_words(param);
	}
	if (!param || id != SPA_PARAM_EnumFormat) return;
	uint32_t mtype = 0, msub = 0;
	if (spa_format_parse(param, &mtype, &msub) < 0 || mtype != SPA_MEDIA_TYPE_audio) return;
	const Allowed channels = read_allowed(param, SPA_FORMAT_AUDIO_channels);
	uint32_t most_channels = 0;
	for (uint32_t c : channels.values) most_channels = std::max(most_channels, c);
	if (msub == SPA_MEDIA_SUBTYPE_raw) {
		s->has_pcm = true;
		s->pcm_rates = read_allowed(param, SPA_FORMAT_AUDIO_rate);
		const Allowed formats = read_allowed(param, SPA_FORMAT_AUDIO_format);
		for (uint32_t f : formats.values) {
			const char* name = spa_type_audio_format_to_short_name(f);
			if (!name) continue;
			if (std::find(s->caps.formats.begin(), s->caps.formats.end(), name) == s->caps.formats.end()) s->caps.formats.push_back(name);
			s->caps.max_bits = std::max(s->caps.max_bits, format_bits(name));
		}
		s->caps.channels = std::max(s->caps.channels, most_channels);
		// Which loudspeaker each channel is. A sink has one arrangement at a time (its profile).
		if (const spa_pod_prop* prop = spa_pod_find_prop(param, nullptr, SPA_FORMAT_AUDIO_position)) {
			uint32_t ids[64];
			const uint32_t n = spa_pod_copy_array(&prop->value, SPA_TYPE_Id, ids, 64);
			if (n > 0 && n <= kMaxChannels) {
				DeviceLayout layout{n, from_spa_positions(ids, n)};
				bool known = false;
				for (const DeviceLayout& have : s->caps.layouts) known = known || (have.channels == n && have.speakers == layout.speakers);
				if (!known) s->caps.layouts.push_back(layout);
			}
		}
	} else if (msub == SPA_MEDIA_SUBTYPE_dsd) {
		s->has_dsd = true;
		s->dsd_byte_rates = read_allowed(param, SPA_FORMAT_AUDIO_rate);
	}
}

const pw_node_events& node_events() {
	static const pw_node_events ev = [] {
		pw_node_events e{};
		e.version = PW_VERSION_NODE_EVENTS;
		e.info = on_node_info;
		e.param = on_node_param;
		return e;
	}();
	return ev;
}

void on_global(void* data, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
	auto* l = static_cast<Lister*>(data);
	if (!type || !props) return;
	if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
		const char* media_class = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
		// The outputs offered to programs, and the nodes the sound system keeps to itself: among
		// those is a sound card's own node where its outputs are offered as several sinks.
		const bool offered = media_class && std::strcmp(media_class, "Audio/Sink") == 0;
		const bool kept = media_class && std::strcmp(media_class, "Audio/Sink/Internal") == 0;
		if (!offered && !kept) return;
		Sink& s = l->sinks.emplace_back();
		s.lister = l;
		s.id = id;
		s.whole = kept;
		s.proxy = static_cast<pw_proxy*>(pw_registry_bind(l->registry, id, type, PW_VERSION_NODE, 0));
		if (!s.proxy) return;
		pw_node_add_listener(reinterpret_cast<pw_node*>(s.proxy), &s.listener, &node_events(), &s);
		pw_node_enum_params(reinterpret_cast<pw_node*>(s.proxy), 0, SPA_PARAM_EnumFormat, 0, UINT32_MAX, nullptr);
		if (l->detail) {
			pw_node_enum_params(reinterpret_cast<pw_node*>(s.proxy), 0, SPA_PARAM_Format, 0, UINT32_MAX, nullptr);
			pw_node_enum_params(reinterpret_cast<pw_node*>(s.proxy), 0, SPA_PARAM_Props, 0, UINT32_MAX, nullptr);
		}
	} else if (std::strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
		const char* name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
		static const pw_metadata_events settings_events = [] {
			pw_metadata_events e{};
			e.version = PW_VERSION_METADATA_EVENTS;
			e.property = on_settings;
			return e;
		}();
		static const pw_metadata_events defaults_events = [] {
			pw_metadata_events e{};
			e.version = PW_VERSION_METADATA_EVENTS;
			e.property = on_defaults;
			return e;
		}();
		if (name && std::strcmp(name, "settings") == 0 && !l->settings) {
			l->settings = static_cast<pw_proxy*>(pw_registry_bind(l->registry, id, type, PW_VERSION_METADATA, 0));
			if (l->settings) pw_metadata_add_listener(reinterpret_cast<pw_metadata*>(l->settings), &l->settings_listener, &settings_events, l);
		} else if (name && std::strcmp(name, "default") == 0 && !l->defaults) {
			l->defaults = static_cast<pw_proxy*>(pw_registry_bind(l->registry, id, type, PW_VERSION_METADATA, 0));
			if (l->defaults) pw_metadata_add_listener(reinterpret_cast<pw_metadata*>(l->defaults), &l->defaults_listener, &defaults_events, l);
		}
	}
}

// Two rounds: after the first, every output has been announced and asked; after the second, they
// have all answered.
void on_core_done(void* data, uint32_t id, int seq) {
	auto* l = static_cast<Lister*>(data);
	if (id != PW_ID_CORE || seq != l->sync_seq) return;
	if (++l->rounds < 2) l->sync_seq = pw_core_sync(l->core, PW_ID_CORE, 0);
	else pw_main_loop_quit(l->loop);
}

void on_core_info(void* data, const pw_core_info* info) {
	auto* l = static_cast<Lister*>(data);
	if (info && info->version) l->server_version = info->version;
}

void on_core_error(void* data, uint32_t id, int, int res, const char* message) {
	auto* l = static_cast<Lister*>(data);
	if (id != PW_ID_CORE) return;   // an output that went away while we asked: not our problem
	l->failed = true;
	l->error = message ? message : spa_strerror(res);
	pw_main_loop_quit(l->loop);
}

}  // namespace

namespace {

// Connects, asks every output what it is and can do, and leaves the answers in `l`; the
// outputs with what they can do are the result. `let_go` must follow, whatever happened.
std::vector<DeviceCaps> ask(Lister& l, std::string* error) {
	static std::once_flag once;
	std::call_once(once, [] { pw_init(nullptr, nullptr); });

	std::vector<DeviceCaps> result;
	const auto fail = [&](const char* what) {
		l.failed = true;
		l.error = what;
		if (error) *error = what;
		return result;
	};
	l.loop = pw_main_loop_new(nullptr);
	if (!l.loop) return fail("cannot create a PipeWire loop");
	l.context = pw_context_new(pw_main_loop_get_loop(l.loop), nullptr, 0);
	l.core = l.context ? pw_context_connect(l.context, nullptr, 0) : nullptr;
	if (!l.core) return fail("cannot connect to PipeWire");
	static const pw_core_events core_events = [] {
		pw_core_events e{};
		e.version = PW_VERSION_CORE_EVENTS;
		e.info = on_core_info;
		e.done = on_core_done;
		e.error = on_core_error;
		return e;
	}();
	static const pw_registry_events registry_events = [] {
		pw_registry_events e{};
		e.version = PW_VERSION_REGISTRY_EVENTS;
		e.global = on_global;
		return e;
	}();
	pw_core_add_listener(l.core, &l.core_listener, &core_events, &l);
	l.registry = pw_core_get_registry(l.core, PW_VERSION_REGISTRY, 0);
	pw_registry_add_listener(l.registry, &l.registry_listener, &registry_events, &l);
	l.sync_seq = pw_core_sync(l.core, PW_ID_CORE, 0);

	// Never wait for ever on a sound system that does not answer.
	spa_source* timeout = pw_loop_add_timer(pw_main_loop_get_loop(l.loop), [](void* data, uint64_t) {
		auto* lister = static_cast<Lister*>(data);
		lister->failed = true;
		lister->error = "PipeWire did not answer";
		pw_main_loop_quit(lister->loop);
	}, &l);
	const timespec three_seconds{3, 0};
	pw_loop_update_timer(pw_main_loop_get_loop(l.loop), timeout, const_cast<timespec*>(&three_seconds), nullptr, false);
	pw_main_loop_run(l.loop);
	pw_loop_destroy_source(pw_main_loop_get_loop(l.loop), timeout);

	if (l.failed) {
		if (error) *error = l.error;
		return result;
	}
	// The rates the sound system may run at.
	std::vector<uint32_t> system_rates;
	if (l.force_rate) system_rates = {l.force_rate};
	else {
		system_rates = l.allowed_rates;
		if (l.clock_rate && std::find(system_rates.begin(), system_rates.end(), l.clock_rate) == system_rates.end())
			system_rates.push_back(l.clock_rate);
	}
	if (!l.have_settings || system_rates.empty()) system_rates.assign(std::begin(kUsualRates), std::end(kUsualRates));
	std::sort(system_rates.begin(), system_rates.end());
	// A part of a device takes what the device takes: the rates and the sample formats are the
	// card's own (the part is a relay that says neither), the channels are the part's.
	for (Sink& s : l.sinks) {
		if (s.whole || s.part_of.empty()) continue;
		s.caps.part = part_words(s.part_channels, s.all_channels);
		for (const Sink& card : l.sinks) {
			if (!card.whole || card.caps.id != s.part_of || !card.has_pcm) continue;
			s.has_pcm = true;
			s.pcm_rates = card.pcm_rates;
			s.caps.formats = card.caps.formats;
			s.caps.max_bits = card.caps.max_bits;
		}
	}
	for (Sink& s : l.sinks) {
		if (s.caps.id.empty() || s.whole) continue;
		if (s.has_pcm)
			for (uint32_t r : system_rates)
				if (s.pcm_rates.takes(r)) s.caps.rates.push_back(r);
		if (s.has_pcm)
			for (uint32_t r : kUsualRates)
				if (s.pcm_rates.takes(r)) s.caps.own_rates.push_back(r);
		s.caps.further_part = !s.part_of.empty() && !(s.part_channels.size() == 2 && s.all_channels.size() >= 2 && s.part_channels[0] == s.all_channels[0] && s.part_channels[1] == s.all_channels[1]);
		if (s.has_dsd)
			for (uint32_t r : kDsdRates)
				if (s.dsd_byte_rates.takes(r / 8)) s.caps.dsd_rates.push_back(r);
		s.caps.is_default = s.caps.id == l.default_sink;
		result.push_back(s.caps);
	}
	return result;
}

void let_go(Lister& l) {
	for (Sink& s : l.sinks)
		if (s.proxy) {
			spa_hook_remove(&s.listener);
			pw_proxy_destroy(s.proxy);
		}
	if (l.settings) {
		spa_hook_remove(&l.settings_listener);
		pw_proxy_destroy(l.settings);
	}
	if (l.defaults) {
		spa_hook_remove(&l.defaults_listener);
		pw_proxy_destroy(l.defaults);
	}
	if (l.registry) {
		spa_hook_remove(&l.registry_listener);
		pw_proxy_destroy(reinterpret_cast<pw_proxy*>(l.registry));
	}
	if (l.core) {
		spa_hook_remove(&l.core_listener);
		pw_core_disconnect(l.core);
	}
	if (l.context) pw_context_destroy(l.context);
	if (l.loop) pw_main_loop_destroy(l.loop);
}

void describe_sink(const Sink& s, const std::string& heading, std::string& out) {
	out += "  " + heading + ": " + s.caps.id + " (\"" + s.caps.name + "\")\n";
	out += "    Runs at: " + (s.format_now.empty() ? std::string("nothing at the moment (not running, or closed by the session manager)") : s.format_now) + "\n";
	out += "    Offers:\n";
	for (const std::string& f : s.offered_text) out += "      " + f + "\n";
	if (s.offered_text.empty()) out += "      nothing it says\n";
	if (!s.volumes.empty()) out += "    Volumes: " + s.volumes + "\n";
	out += "    Properties:\n";
	for (const std::string& p : s.props_text) out += "      " + p + "\n";
}

}  // namespace

std::vector<DeviceCaps> list_pipewire_outputs(std::string* error) {
	Lister l;
	std::vector<DeviceCaps> result = ask(l, error);
	let_go(l);
	return result;
}

bool pipewire_is_there() {
	static std::once_flag once;
	std::call_once(once, [] { pw_init(nullptr, nullptr); });
	Lister l;
	l.loop = pw_main_loop_new(nullptr);
	l.context = l.loop ? pw_context_new(pw_main_loop_get_loop(l.loop), nullptr, 0) : nullptr;
	pw_core* core = l.context ? pw_context_connect(l.context, nullptr, 0) : nullptr;
	if (core) pw_core_disconnect(core);
	let_go(l);
	return core != nullptr;
}

std::string pipewire_report(const std::string& target, std::string* alsa_device) {
	Lister l;
	l.detail = true;
	std::string error;
	ask(l, &error);
	std::string out = std::string("PipeWire ") + pw_get_library_version() + " (the library)";
	if (!l.server_version.empty()) out += ", " + l.server_version + " (the server)";
	out += "\n";
	if (l.failed) {
		out += "  " + (error.empty() ? std::string("it could not be asked") : error) + "\n";
		let_go(l);
		return out;
	}
	if (l.have_settings) {
		out += "  Clock: rate " + std::to_string(l.clock_rate) + ", allowed rates";
		for (uint32_t r : l.allowed_rates) out += " " + std::to_string(r);
		out += l.force_rate ? ", forced to " + std::to_string(l.force_rate) : std::string(", not forced");
		out += "\n";
	}
	out += "  Default output: " + (l.default_sink.empty() ? std::string("none named") : l.default_sink) + "\n";
	const Sink* found = nullptr;
	for (const Sink& s : l.sinks)
		if (!s.whole && (target.empty() ? s.caps.id == l.default_sink : s.caps.id == target)) found = &s;
	if (!found) {
		out += "  No output " + (target.empty() ? std::string("is the default") : "is called " + target) + "\n";
	} else {
		describe_sink(*found, "The output", out);
		std::string device = found->alsa_device;
		if (!found->part_of.empty())
			for (const Sink& card : l.sinks)
				if (card.whole && card.caps.id == found->part_of) {
					describe_sink(card, "The card's own node, of which this output is a part", out);
					if (device.empty()) device = card.alsa_device;
				}
		if (alsa_device) *alsa_device = device;
	}
	let_go(l);
	return out;
}

std::string pipewire_alsa_device(const std::string& target) {
	Lister l;
	ask(l, nullptr);
	std::string device;
	if (!l.failed) {
		std::string default_sink = l.default_sink;
		for (const Sink& s : l.sinks)
			if (!s.whole && (target.empty() ? s.caps.id == default_sink : s.caps.id == target)) {
				device = s.alsa_device;
				if (device.empty() && !s.part_of.empty())
					for (const Sink& card : l.sinks)
						if (card.whole && card.caps.id == s.part_of) device = card.alsa_device;
			}
	}
	let_go(l);
	return device;
}

DeviceCaps find_pipewire_output(const std::string& target) {
	for (DeviceCaps& c : list_pipewire_outputs())
		if (target.empty() ? c.is_default : c.id == target) return c;
	return {};
}

}  // namespace arietta
