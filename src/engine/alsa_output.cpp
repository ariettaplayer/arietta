// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/alsa_output.h"
#include "engine/stall_watch.h"

#include "engine/realtime.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <string>

#include <alsa/asoundlib.h>
#include <alsa/use-case.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

#include "engine/bitstream.h"
#include "engine/net.h"
#include "engine/pw_devices.h"
#include "engine/signal_path.h"

namespace arietta {

namespace {

constexpr size_t kRingBytes = 32u << 20;
const uint32_t kUsualRates[] = {32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
const uint32_t kDsdRates[] = {2822400, 3072000, 5644800, 6144000, 11289600, 12288000, 22579200, 24576000, 45158400, 49152000};

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The DSD layouts ALSA knows. `interleave` is what DsdPacker wants: bytes per channel in a row,
// negative if the oldest byte comes last (little-endian words).
struct DsdLayout {
	snd_pcm_format_t format;
	int interleave;
	unsigned width;
};
const DsdLayout kDsdLayouts[] = {{SND_PCM_FORMAT_DSD_U32_BE, 4, 4}, {SND_PCM_FORMAT_DSD_U32_LE, -4, 4}, {SND_PCM_FORMAT_DSD_U16_BE, 2, 2},
                                 {SND_PCM_FORMAT_DSD_U16_LE, -2, 2}, {SND_PCM_FORMAT_DSD_U8, 1, 1}};

unsigned pcm_format_bytes(snd_pcm_format_t f) {
	switch (f) {
	case SND_PCM_FORMAT_S16_LE:
	case SND_PCM_FORMAT_S16_BE: return 2;
	case SND_PCM_FORMAT_S24_3LE:
	case SND_PCM_FORMAT_S24_3BE: return 3;
	case SND_PCM_FORMAT_S24_LE:
	case SND_PCM_FORMAT_S32_LE: return 4;
	default: return 0;
	}
}
unsigned pcm_format_bits(snd_pcm_format_t f) {
	switch (f) {
	case SND_PCM_FORMAT_S16_LE:
	case SND_PCM_FORMAT_S16_BE: return 16;
	case SND_PCM_FORMAT_S24_3LE:
	case SND_PCM_FORMAT_S24_3BE:
	case SND_PCM_FORMAT_S24_LE: return 24;
	case SND_PCM_FORMAT_S32_LE: return 32;
	default: return 0;
	}
}

// Some USB interfaces take their samples with the most significant byte first (the kernel's
// quirks: Digidesign Mbox 1 to 3, MOTU MicroBook II, M-Audio Audiophile USB and Fast Track Pro
// in some of their modes). Such a stream is made in the little-endian twin of the format, and its
// bytes are turned round as it leaves (`to_device_order`).
snd_pcm_format_t little_endian_twin(snd_pcm_format_t f) {
	if (f == SND_PCM_FORMAT_S16_BE) return SND_PCM_FORMAT_S16_LE;
	if (f == SND_PCM_FORMAT_S24_3BE) return SND_PCM_FORMAT_S24_3LE;
	return f;
}

std::string open_error(int err, const std::string& device) {
	if (err == -EBUSY)
		return "the device " + device + " is in use by another program";
	if (err == -ENOENT || err == -ENODEV) return "there is no device " + device;
	if (err == -EHOSTDOWN) return "the device " + device + " leads to PipeWire, which is not running";
	return "cannot open " + device + ": " + snd_strerror(err);
}

// Loudspeaker names: ALSA's and ours.
Channel from_alsa(unsigned pos) {
	switch (pos & SND_CHMAP_POSITION_MASK) {
	case SND_CHMAP_MONO: return Channel::Mono;
	case SND_CHMAP_FL: return Channel::FL;
	case SND_CHMAP_FR: return Channel::FR;
	case SND_CHMAP_FC: return Channel::FC;
	case SND_CHMAP_LFE: return Channel::LFE;
	case SND_CHMAP_RL: return Channel::BL;
	case SND_CHMAP_RR: return Channel::BR;
	case SND_CHMAP_SL: return Channel::SL;
	case SND_CHMAP_SR: return Channel::SR;
	case SND_CHMAP_RC: return Channel::BC;
	case SND_CHMAP_FLC: return Channel::FLC;
	case SND_CHMAP_FRC: return Channel::FRC;
	case SND_CHMAP_TC: return Channel::TC;
	case SND_CHMAP_TFL: return Channel::TFL;
	case SND_CHMAP_TFC: return Channel::TFC;
	case SND_CHMAP_TFR: return Channel::TFR;
	case SND_CHMAP_TRL: return Channel::TBL;
	case SND_CHMAP_TRC: return Channel::TBC;
	case SND_CHMAP_TRR: return Channel::TBR;
	default: return Channel::Unknown;
	}
}

unsigned to_alsa(Channel c) {
	switch (c) {
	case Channel::Mono: return SND_CHMAP_MONO;
	case Channel::FL: return SND_CHMAP_FL;
	case Channel::FR: return SND_CHMAP_FR;
	case Channel::FC: return SND_CHMAP_FC;
	case Channel::LFE: return SND_CHMAP_LFE;
	case Channel::BL: return SND_CHMAP_RL;
	case Channel::BR: return SND_CHMAP_RR;
	case Channel::SL: return SND_CHMAP_SL;
	case Channel::SR: return SND_CHMAP_SR;
	case Channel::BC: return SND_CHMAP_RC;
	case Channel::FLC: return SND_CHMAP_FLC;
	case Channel::FRC: return SND_CHMAP_FRC;
	case Channel::TC: return SND_CHMAP_TC;
	case Channel::TFL: return SND_CHMAP_TFL;
	case Channel::TFC: return SND_CHMAP_TFC;
	case Channel::TFR: return SND_CHMAP_TFR;
	case Channel::TBL: return SND_CHMAP_TRL;
	case Channel::TBC: return SND_CHMAP_TRC;
	case Channel::TBR: return SND_CHMAP_TRR;
	case Channel::Unknown: break;
	}
	return SND_CHMAP_UNKNOWN;
}

// The channel map a configured device has now; `channels` is 0 if the device does not tell.
ChannelLayout current_map(snd_pcm_t* pcm, uint32_t* channels) {
	ChannelLayout out{};
	*channels = 0;
	snd_pcm_chmap_t* map = snd_pcm_get_chmap(pcm);
	if (!map) return out;
	*channels = map->channels;
	for (unsigned i = 0; i < map->channels && i < kMaxChannels; ++i) out[i] = from_alsa(map->pos[i]);
	std::free(map);
	return out;
}

// True unless the two say different things about some channel. A place either leaves unnamed fits.
bool maps_agree(const ChannelLayout& a, const ChannelLayout& b, uint32_t channels) {
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i)
		if (a[i] != Channel::Unknown && b[i] != Channel::Unknown && a[i] != b[i]) return false;
	return true;
}

std::string names_of(const ChannelLayout& layout, uint32_t channels) {
	std::string text;
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i) text += (i ? " " : "") + std::string(channel_name(layout[i]));
	return text;
}

// The card a device name speaks of ("hw:CARD=Audio,DEV=0", "hw:1,0", "plughw:Audio"), or -1 for a
// device that is not simply a card's (a file, a mixing plugin, "default").
int card_of(const std::string& device) {
	const size_t colon = device.find(':');
	if (colon == std::string::npos) return -1;
	const std::string kind = device.substr(0, colon);
	static const char* const direct[] = {"hw", "plughw", "sysdefault", "front", "iec958", "hdmi", "surround40", "surround51", "surround71"};
	bool known = false;
	for (const char* k : direct) known = known || kind == k;
	if (!known) return -1;
	std::string card = device.substr(colon + 1);
	const size_t named = card.find("CARD=");
	if (named != std::string::npos) card = card.substr(named + 5);
	card = card.substr(0, card.find(','));
	if (card.empty() || card.find('=') != std::string::npos) return -1;
	return snd_card_get_index(card.c_str());
}

// Opens without blocking. A device that is still busy right after its holder agreed to let go gets
// a moment: the holder closes it on its own time.
// ALSA's automatic conversions are switched off: a "plug" on the way (ALSA's default device
// mostly has one) would otherwise take any rate and format and convert them, by ALSA's own
// simple means and unseen, to what lies behind it. Without them it offers what lies behind
// (dmix's rate and format, say), and the player converts, with its own resampler and dither.
constexpr int kOpenMode = SND_PCM_NONBLOCK | SND_PCM_NO_AUTO_RESAMPLE | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_FORMAT;

int open_pcm(snd_pcm_t** pcm, const std::string& device, bool just_released) {
	int err = alsa_open(pcm, device, kOpenMode);
	for (int i = 0; err == -EBUSY && just_released && i < 40 && !net::given_up(); ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		err = alsa_open(pcm, device, kOpenMode);
	}
	return err;
}

// What the plugins on the way to a device say of themselves.
AlsaWay way_of(snd_pcm_t* pcm) {
	snd_output_t* out = nullptr;
	if (snd_output_buffer_open(&out) < 0) return {};
	snd_pcm_dump(pcm, out);
	char* text = nullptr;
	const size_t size = snd_output_buffer_string(out, &text);
	const std::string dump(text ? text : "", text ? size : 0);
	snd_output_close(out);
	return read_alsa_way(dump);
}

// A name for people: the card's name if the device belongs to a card.
std::string name_of(snd_pcm_t* pcm, const std::string& fallback) {
	snd_pcm_info_t* info;
	snd_pcm_info_alloca(&info);
	if (snd_pcm_info(pcm, info) < 0) return fallback;
	const int card = snd_pcm_info_get_card(info);
	char* name = nullptr;
	if (card >= 0 && snd_card_get_name(card, &name) == 0 && name) {
		std::string out = name;
		std::free(name);
		return out;
	}
	const char* pcm_name = snd_pcm_info_get_name(info);
	return pcm_name && *pcm_name ? pcm_name : fallback;
}

// What an open, not yet configured device can do.
// Whether the system's own description of a sound card says that its playback device is given
// in parts: pairs of outputs that are each a left and a right, as on an interface with four or
// eight line outputs. The description is ALSA's "use case" files (alsa-ucm-conf), by which the
// sound system goes too when it offers such a card as several outputs of two channels. Nothing
// is set on the card by asking: the files are read, and no verb of theirs is switched on.
bool described_in_parts(int card) {
	// Asked once for each card as long as the program runs (the card's own name is part of the
	// question, so that another card that takes the number later is asked anew): the files are
	// long, and a stream is opened more often than cards change.
	static std::mutex lock;
	static std::map<std::string, bool> known;
	char* card_name = nullptr;
	snd_card_get_name(card, &card_name);
	const std::string key = std::to_string(card) + ":" + (card_name ? card_name : "");
	std::free(card_name);
	const std::lock_guard<std::mutex> hold(lock);
	if (const auto it = known.find(key); it != known.end()) return it->second;
	bool& parts = known[key];
	parts = false;
	snd_use_case_mgr_t* described = nullptr;
	// The "-" in front: a card nobody has described is no error worth a message. "SplitPCM=1":
	// asked that way (as the sound system asks), a description says of each part which of the
	// card's channels it is; asked plainly, it names a made-up device of two channels instead.
	if (snd_use_case_mgr_open(&described, ("-<<<SplitPCM=1>>>hw:" + std::to_string(card)).c_str()) < 0 || !described) return false;
	const char** verbs = nullptr;
	const int n_verbs = snd_use_case_get_list(described, "_verbs", &verbs);      // each a name and a comment
	for (int v = 0; v + 1 < n_verbs && !parts; v += 2) {
		if (!verbs[v]) continue;
		const char** devices = nullptr;
		const int n_devices = snd_use_case_get_list(described, (std::string("_devices/") + verbs[v]).c_str(), &devices);
		for (int d = 0; d + 1 < n_devices && !parts; d += 2) {
			if (!devices[d]) continue;
			// A device that says which channel of the card its first channel is, is a part of it.
			const char* first = nullptr;
			if (snd_use_case_get(described, (std::string("=PlaybackChannel0/") + devices[d] + "/" + verbs[v]).c_str(), &first) == 0 && first) {
				parts = true;
				std::free(const_cast<char*>(first));
			}
		}
		if (n_devices > 0) snd_use_case_free_list(devices, n_devices);
	}
	if (n_verbs > 0) snd_use_case_free_list(verbs, n_verbs);
	snd_use_case_mgr_close(described);
	return parts;
}

// --- A digital output that carries data ---------------------------------------------------------
//
// What a digital output sends is sound or data, and it says which in the "channel status" that
// travels with it. A receiver that is handed a coded stream marked as sound may play it as
// sound: noise at full scale. So a coded stream leaves only through an output whose mark can be
// set, and the mark is found only where it is certain which control is the output's own:
//   - a control "IEC958 Playback Default" that names the very device; or
//   - on a graphics card (the HDMI and DisplayPort outputs of a card are numbered apart from the
//     devices: each has a control "ELD" that names its device, and the status controls stand in
//     the same order), the one with the output's place among them.
// A card with one such control and several devices (an analogue and a digital output) is left
// alone: marking the wrong one would send a stream where it is played.

struct StatusControl {
	bool found = false;
	unsigned numid = 0;
	bool has_eld = false;
	unsigned eld_numid = 0;
};

StatusControl status_control(snd_ctl_t* ctl, unsigned device) {
	StatusControl out;
	snd_ctl_elem_list_t* list;
	snd_ctl_elem_list_alloca(&list);
	if (snd_ctl_elem_list(ctl, list) < 0) return out;
	const unsigned count = snd_ctl_elem_list_get_count(list);
	if (count == 0 || snd_ctl_elem_list_alloc_space(list, count) < 0) return out;
	if (snd_ctl_elem_list(ctl, list) < 0) {
		snd_ctl_elem_list_free_space(list);
		return out;
	}
	struct Entry {
		unsigned device, index, numid;
		bool of_device;
	};
	std::vector<Entry> statuses, elds;
	for (unsigned i = 0; i < snd_ctl_elem_list_get_used(list); ++i) {
		const char* name = snd_ctl_elem_list_get_name(list, i);
		const auto iface = snd_ctl_elem_list_get_interface(list, i);
		const Entry e{snd_ctl_elem_list_get_device(list, i), snd_ctl_elem_list_get_index(list, i), snd_ctl_elem_list_get_numid(list, i), iface == SND_CTL_ELEM_IFACE_PCM};
		if (!name) continue;
		if (std::strcmp(name, "IEC958 Playback Default") == 0) statuses.push_back(e);
		else if (std::strcmp(name, "ELD") == 0 && e.of_device) elds.push_back(e);
	}
	snd_ctl_elem_list_free_space(list);
	std::sort(elds.begin(), elds.end(), [](const Entry& a, const Entry& b) { return a.device < b.device; });
	for (size_t place = 0; place < elds.size(); ++place)
		if (elds[place].device == device) {
			out.has_eld = true;
			out.eld_numid = elds[place].numid;
			for (const Entry& s : statuses)
				if (!s.of_device && s.index == place) {
					out.found = true;
					out.numid = s.numid;
				}
		}
	for (const Entry& s : statuses)
		if (s.of_device && s.device == device) {
			out.found = true;
			out.numid = s.numid;
		}
	return out;
}

bool card_and_device(snd_pcm_t* pcm, int& card, unsigned& device) {
	snd_pcm_info_t* info;
	snd_pcm_info_alloca(&info);
	if (snd_pcm_info(pcm, info) < 0 || snd_pcm_info_get_card(info) < 0) return false;
	card = snd_pcm_info_get_card(info);
	device = snd_pcm_info_get_device(info);
	return true;
}

// Sets what the output says of itself and notes what it said before. False if it has no mark of
// its own, or would not take it.
bool mark_as_data(snd_pcm_t* pcm, uint32_t rate, AlsaDataMark& mark) {
	mark = AlsaDataMark{};
	int card = -1;
	unsigned device = 0;
	if (!card_and_device(pcm, card, device)) return false;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return false;
	const StatusControl control = status_control(ctl, device);
	bool ok = false;
	if (control.found) {
		snd_ctl_elem_value_t* value;
		snd_ctl_elem_value_alloca(&value);
		snd_ctl_elem_value_set_numid(value, control.numid);
		if (snd_ctl_elem_read(ctl, value) >= 0) {
			snd_aes_iec958_t status;
			snd_ctl_elem_value_get_iec958(value, &status);
			std::memcpy(mark.was, status.status, 4);
			status.status[0] = (unsigned char)((status.status[0] | IEC958_AES0_NONAUDIO) & ~IEC958_AES0_PROFESSIONAL);
			status.status[1] = IEC958_AES1_CON_ORIGINAL | IEC958_AES1_CON_PCM_CODER;
			status.status[3] = rate == 32000 ? IEC958_AES3_CON_FS_32000 : rate == 44100 ? IEC958_AES3_CON_FS_44100 : rate == 48000 ? IEC958_AES3_CON_FS_48000
			                 : rate == 88200 ? IEC958_AES3_CON_FS_88200 : rate == 96000 ? IEC958_AES3_CON_FS_96000
			                 : rate == 176400 ? IEC958_AES3_CON_FS_176400 : rate == 192000 ? IEC958_AES3_CON_FS_192000
			                 : rate == 768000 ? IEC958_AES3_CON_FS_768000 : IEC958_AES3_CON_FS_NOTID;
			snd_ctl_elem_value_set_iec958(value, &status);
			if (snd_ctl_elem_write(ctl, value) >= 0 && snd_ctl_elem_read(ctl, value) >= 0) {
				snd_ctl_elem_value_get_iec958(value, &status);
				ok = (status.status[0] & IEC958_AES0_NONAUDIO) != 0;      // it says so itself now
			}
		}
	}
	snd_ctl_close(ctl);
	if (ok) {
		mark.card = card;
		mark.numid = control.numid;
		mark.set = true;
	}
	return ok;
}

// The output says again what it said before the stream.
void unmark(AlsaDataMark& mark) {
	if (!mark.set) return;
	mark.set = false;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(mark.card)).c_str(), 0) < 0) return;
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_value_set_numid(value, mark.numid);
	if (snd_ctl_elem_read(ctl, value) >= 0) {
		snd_aes_iec958_t status;
		snd_ctl_elem_value_get_iec958(value, &status);
		std::memcpy(status.status, mark.was, 4);
		status.status[0] = (unsigned char)(status.status[0] & ~IEC958_AES0_NONAUDIO);       // sound, whatever it said before
		snd_ctl_elem_value_set_iec958(value, &status);
		snd_ctl_elem_write(ctl, value);
	}
	snd_ctl_close(ctl);
}

// An output about to carry sound says so: a mark left behind (by a program that was ended
// in mid-stream, this one included) would have a receiver wait for data that never comes.
void mark_as_sound(snd_pcm_t* pcm) {
	int card = -1;
	unsigned device = 0;
	if (!card_and_device(pcm, card, device)) return;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return;
	const StatusControl control = status_control(ctl, device);
	if (control.found) {
		snd_ctl_elem_value_t* value;
		snd_ctl_elem_value_alloca(&value);
		snd_ctl_elem_value_set_numid(value, control.numid);
		if (snd_ctl_elem_read(ctl, value) >= 0) {
			snd_aes_iec958_t status;
			snd_ctl_elem_value_get_iec958(value, &status);
			if (status.status[0] & IEC958_AES0_NONAUDIO) {
				status.status[0] = (unsigned char)(status.status[0] & ~IEC958_AES0_NONAUDIO);
				snd_ctl_elem_value_set_iec958(value, &status);
				snd_ctl_elem_write(ctl, value);
			}
		}
	}
	snd_ctl_close(ctl);
}

// What is connected to an output of a graphics card says of itself (its "ELD"), as the control
// with that number holds it. Empty while nothing is connected.
std::vector<uint8_t> eld_bytes(snd_ctl_t* ctl, unsigned numid) {
	snd_ctl_elem_info_t* info;
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_info_set_numid(info, numid);
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_value_set_numid(value, numid);
	if (snd_ctl_elem_info(ctl, info) < 0 || snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_BYTES || snd_ctl_elem_read(ctl, value) < 0) return {};
	const size_t size = snd_ctl_elem_info_get_count(info);
	const auto* bytes = static_cast<const uint8_t*>(snd_ctl_elem_value_get_bytes(value));
	if (!bytes || size == 0 || size > 512) return {};
	return std::vector<uint8_t>(bytes, bytes + size);
}

// What the receiver behind a graphics card's output says it decodes, where the output can be
// marked as carrying data: only then may a stream be handed over.
std::vector<StreamTaken> streams_of_receiver(snd_pcm_t* pcm) {
	std::vector<StreamTaken> out;
	int card = -1;
	unsigned device = 0;
	if (!card_and_device(pcm, card, device)) return out;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return out;
	const StatusControl control = status_control(ctl, device);
	if (control.found && control.has_eld) {
		const std::vector<uint8_t> eld = eld_bytes(ctl, control.eld_numid);
		out = streams_in_eld(eld.data(), eld.size());
	}
	snd_ctl_close(ctl);
	return out;
}

// What each output of a graphics card has connected now: one entry for every device of the card
// that says such a thing at all, in the order of the devices.
std::vector<MonitorPlace> monitors_of(snd_ctl_t* ctl) {
	std::vector<MonitorPlace> out;
	snd_ctl_elem_list_t* list;
	snd_ctl_elem_list_alloca(&list);
	if (snd_ctl_elem_list(ctl, list) < 0) return out;
	const unsigned count = snd_ctl_elem_list_get_count(list);
	if (count == 0 || snd_ctl_elem_list_alloc_space(list, count) < 0) return out;
	if (snd_ctl_elem_list(ctl, list) < 0) {
		snd_ctl_elem_list_free_space(list);
		return out;
	}
	std::vector<std::pair<unsigned, unsigned>> controls;      // device, number of the control
	for (unsigned i = 0; i < snd_ctl_elem_list_get_used(list); ++i) {
		const char* name = snd_ctl_elem_list_get_name(list, i);
		if (name && std::strcmp(name, "ELD") == 0 && snd_ctl_elem_list_get_interface(list, i) == SND_CTL_ELEM_IFACE_PCM)
			controls.emplace_back(snd_ctl_elem_list_get_device(list, i), snd_ctl_elem_list_get_numid(list, i));
	}
	snd_ctl_elem_list_free_space(list);
	std::sort(controls.begin(), controls.end());
	for (const auto& [device, numid] : controls) {
		const std::vector<uint8_t> eld = eld_bytes(ctl, numid);
		out.push_back({device, monitor_in_eld(eld.data(), eld.size())});
	}
	return out;
}

// Which device this is, for telling it from another: the card by its own name (its number goes to
// whichever comes first), the device on it and what is connected there; no card: where it leads.
std::string identity_of(snd_pcm_t* pcm) {
	int card = -1;
	unsigned device = 0;
	if (snd_pcm_type(pcm) == SND_PCM_TYPE_HW && card_and_device(pcm, card, device)) {
		std::string which;
		snd_ctl_t* ctl = nullptr;
		if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), SND_CTL_NONBLOCK) < 0) return {};
		snd_ctl_card_info_t* info;
		snd_ctl_card_info_alloca(&info);
		if (snd_ctl_card_info(ctl, info) >= 0) which = "alsa:CARD=" + std::string(snd_ctl_card_info_get_id(info)) + ",DEV=" + std::to_string(device);
		for (const MonitorPlace& place : monitors_of(ctl))
			if (!which.empty() && place.device == device) which += ",NAME=" + place.monitor;
		snd_ctl_close(ctl);
		return which;
	}
	const std::string led = way_of(pcm).words();
	return "alsa:" + (led.empty() ? name_of(pcm, "default") : led);
}

// Whether the device is an output of a graphics card (HDMI, DisplayPort) with a receiver or a
// screen connected: such a thing must find the signal before it plays it.
bool feeds_a_screen_or_receiver(snd_pcm_t* pcm) {
	int card = -1;
	unsigned device = 0;
	if (!card_and_device(pcm, card, device)) return false;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return false;
	const StatusControl control = status_control(ctl, device);
	const bool connected = control.has_eld && !eld_bytes(ctl, control.eld_numid).empty();
	snd_ctl_close(ctl);
	return connected;
}

// Whether the device takes this sample format, this many channels (0: any) and this rate (0: any)
// together, as a USB device with several settings may not: each of them alone says little. And if
// not, how far they go. `chosen`: gets the parameters with them, where they do go together.
enum class Fits { Nothing, Format, Channels, All };
Fits go_together(snd_pcm_t* pcm, const snd_pcm_hw_params_t* hw, snd_pcm_format_t format, uint32_t channels, uint32_t rate, snd_pcm_hw_params_t* chosen = nullptr) {
	snd_pcm_hw_params_t* with;
	snd_pcm_hw_params_alloca(&with);
	snd_pcm_hw_params_copy(with, hw);
	if (snd_pcm_hw_params_set_format(pcm, with, format) < 0) return Fits::Nothing;
	if (channels != 0 && snd_pcm_hw_params_set_channels(pcm, with, channels) < 0) return Fits::Format;
	if (rate != 0 && snd_pcm_hw_params_set_rate(pcm, with, rate, 0) < 0) return Fits::Channels;
	if (chosen) snd_pcm_hw_params_copy(chosen, with);
	return Fits::All;
}

void probe(snd_pcm_t* pcm, DeviceCaps& caps) {
	caps.streams = streams_of_receiver(pcm);
	snd_pcm_hw_params_t* hw;
	snd_pcm_hw_params_alloca(&hw);
	if (snd_pcm_hw_params_any(pcm, hw) < 0) return;
	snd_pcm_hw_params_set_rate_resample(pcm, hw, 0);
	for (snd_pcm_format_t f : {SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S16_BE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_3BE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S32_LE})
		if (snd_pcm_hw_params_test_format(pcm, hw, f) == 0) {
			caps.formats.push_back(snd_pcm_format_name(f));
			caps.max_bits = std::max(caps.max_bits, pcm_format_bits(f));
		}
	unsigned channels = 0;
	if (snd_pcm_hw_params_get_channels_max(hw, &channels) == 0) caps.channels = std::min(channels, 64u);
	// The arrangements of channels: what the device says of itself. One that says nothing gets the
	// counts it takes, with the names everybody assumes for one and two channels and none beyond.
	if (snd_pcm_chmap_query_t** maps = snd_pcm_query_chmaps(pcm)) {
		for (snd_pcm_chmap_query_t** m = maps; *m; ++m) {
			const snd_pcm_chmap_t& map = (*m)->map;
			if (map.channels == 0 || map.channels > kMaxChannels) continue;
			DeviceLayout layout{map.channels, {}};
			for (unsigned i = 0; i < map.channels; ++i) layout.speakers[i] = from_alsa(map.pos[i]);
			bool known = false;
			for (const DeviceLayout& have : caps.layouts) known = known || (have.channels == layout.channels && have.speakers == layout.speakers);
			if (!known) caps.layouts.push_back(layout);
		}
		snd_pcm_free_chmaps(maps);
	}
	if (caps.layouts.empty())
		for (uint32_t c = 1; c <= kMaxChannels && c <= caps.channels; ++c)
			if (snd_pcm_hw_params_test_channels(pcm, hw, c) == 0)
				caps.layouts.push_back({c, c == 1 ? ChannelLayout{Channel::Mono} : c == 2 ? ChannelLayout{Channel::FL, Channel::FR} : ChannelLayout{}});
	// A card with more than two outputs that the system's own description gives as pairs is no
	// surround device, whatever its driver calls the channels. (Seen on an interface with four
	// line outputs, 2026-12-02: its driver names them left, right, centre and bass, by which a
	// 5.1 file's centre went to the third output, where no listener has a loudspeaker.) What is
	// known of it is that its first two outputs are a left and a right, and the rest are outputs.
	snd_pcm_info_t* info;
	snd_pcm_info_alloca(&info);
	if (caps.channels > 2 && snd_pcm_info(pcm, info) == 0 && snd_pcm_info_get_card(info) >= 0 && described_in_parts(snd_pcm_info_get_card(info))) {
		for (DeviceLayout& layout : caps.layouts) {
			if (layout.channels <= 2) continue;
			layout.speakers = ChannelLayout{};
			layout.speakers[0] = Channel::FL;
			layout.speakers[1] = Channel::FR;
		}
		caps.part = std::to_string(caps.channels) + " line outputs: two channels play on outputs 1 and 2";
	}
	if (caps.max_bits != 0)
		for (uint32_t rate : kUsualRates)
			if (snd_pcm_hw_params_test_rate(pcm, hw, rate, 0) == 0) caps.rates.push_back(rate);
	for (const uint32_t rate : kDsdRates)
		if (std::any_of(std::begin(kDsdLayouts), std::end(kDsdLayouts), [&](const DsdLayout& layout) { return go_together(pcm, hw, layout.format, 0, rate / (8 * layout.width)) == Fits::All; }))
			caps.dsd_rates.push_back(rate);
}

}  // namespace

namespace {
// ALSA's library prints its own complaints to the terminal. We report what matters ourselves.
void swallow_alsa_message(const char*, int, const char*, int, const char*, ...) {}
void quiet_alsa() {
	static const bool once = [] {
		snd_lib_error_set_handler(swallow_alsa_message);
		return true;
	}();
	(void)once;
}
}  // namespace

AlsaOutput::AlsaOutput(std::string device) : device_(std::move(device)) {
	quiet_alsa();
	ring_.storage.resize(kRingBytes);
	mlock(ring_.storage.data(), ring_.storage.size());   // best effort: the feeding thread should never wait for a page
}

AlsaOutput::~AlsaOutput() {
	close();
	let_go();
	if (card_ctl_) snd_ctl_close(card_ctl_);   // also where an open failed after finding it
	munlock(ring_.storage.data(), ring_.storage.size());
}

std::string AlsaOutput::last_error() const {
	std::lock_guard lock(text_mutex_);
	return error_;
}

void AlsaOutput::fail(const std::string& text) {
	{
		std::lock_guard lock(text_mutex_);
		if (error_.empty()) error_ = text;
	}
	failed_ = true;
}

bool AlsaOutput::open(const AudioFormat& fmt, std::string* error) {
	close();
	stop_keeper();
	if (fmt.channels == 0 || fmt.channels > kMaxChannels) {
		if (error) *error = "the audio has " + std::to_string(fmt.channels) + " channels";
		return false;
	}
	fmt_ = fmt;
	if (go_on_with_kept()) return true;
	let_go();
	if (fmt.kind == SampleKind::Coded) return open_device(Transport::Coded, error);
	if (fmt.kind != SampleKind::DSD) return open_device(Transport::Pcm, error);
	const bool dop_possible = (allow_dop_ || dop_only_) && fmt.rate % 16 == 0;
	std::string native_error;
	if (!dop_only_) {
		if (open_device(Transport::NativeDsd, &native_error)) return true;
		if (!dop_possible) {
			if (error) *error = native_error;
			return false;
		}
	} else if (!dop_possible) {
		if (error) *error = "this DSD rate cannot be sent as DSD over PCM";
		return false;
	}
	std::string dop_error;
	if (open_device(Transport::Dop, &dop_error)) return true;
	if (error) *error = dop_only_ ? "DSD over PCM is not possible: " + dop_error : native_error + "; DSD over PCM is not possible either: " + dop_error;
	return false;
}

bool AlsaOutput::open_device(Transport transport, std::string* error) {
	const auto refuse = [&](snd_pcm_t* pcm, const std::string& why) {
		if (pcm) snd_pcm_close(pcm);
		if (error) *error = why;
		return false;
	};
	char text[160];
	snd_pcm_t* pcm = nullptr;
	// The sound system is asked to let go of the card first. Then the device is opened without
	// blocking: one that is busy all the same is an answer, not something to wait for.
	// An output known by what is connected to it: the device that carries that now, or none.
	std::string absent;
	const std::string device = device_now(&absent);
	if (device.empty()) return refuse(nullptr, absent);
	reserve_card();
	int err = open_pcm(&pcm, device, claim_.held());
	if (err == -EBUSY && !claim_.refusal().empty()) return refuse(nullptr, "the device " + device + " is in use: " + claim_.refusal());
	if (err < 0) return refuse(nullptr, open_error(err, device));
	// It stays without blocking: every write here takes "come back later" (EAGAIN) and waits with a
	// time limit. A blocking write waits inside alsa-lib for as long as the device takes nothing,
	// and a device whose position stops while it says it runs (a stopped clock; a sound server
	// that stalls behind ALSA's plugin) then held the feeder for ever, and closing the output with
	// it (until 2026-12-06; a card's own driver gives up after a while, a plugin need not).
	const bool hardware = snd_pcm_type(pcm) == SND_PCM_TYPE_HW;

	snd_pcm_hw_params_t* hw;
	snd_pcm_hw_params_alloca(&hw);
	if (snd_pcm_hw_params_any(pcm, hw) < 0) return refuse(pcm, "the device " + device + " cannot be set up");
	snd_pcm_hw_params_set_rate_resample(pcm, hw, 0);   // matters only for plugin devices: no resampling there either
	if (!have_caps_) {
		// While it is open and not yet set up: what the device can do, for whoever asks later.
		DeviceCaps caps;
		caps.id = device_;
		caps.name = name_for_people(pcm, device);
		caps.hardware = hardware;
		probe(pcm, caps);
		caps_ = caps;
		have_caps_ = true;
		snd_pcm_hw_params_any(pcm, hw);
		snd_pcm_hw_params_set_rate_resample(pcm, hw, 0);
	}

	// A device format that carries the stream exactly, and the rate that goes with it.
	std::vector<snd_pcm_format_t> candidates;
	uint32_t rate = fmt_.rate;
	int dsd_interleave = 0;
	if (transport == Transport::Pcm) {
		// 16-bit audio goes into the widest samples the device takes (at the top, exact): the volume
		// stage then has the device's full word to work in when the listener turns the volume down.
		// (S24_LE too: some cards take nothing else, and refused every 16-bit file until 2026-12-06.)
		// Big-endian ones come after their little-endian twins (see little_endian_twin).
		if (fmt_.pcm == PcmFormat::S16 || (floating_pcm(fmt_.pcm) && allow_float_to_16()))
			candidates = {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S24_3BE, SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S16_BE};
		else if (fmt_.pcm == PcmFormat::S32 && fmt_.bits > 24) candidates = {SND_PCM_FORMAT_S32_LE};
		else candidates = {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S24_3BE};
	} else if (transport == Transport::Dop) {
		if (!hardware && !trust_plugins_)
			return refuse(pcm, "it needs a hardware device (\"hw:...\"), which passes the samples on untouched; " + device + " is not one");
		if (where_) {
			// "The default" may be another device each time it is opened.
			const DefaultDevice::Device here{identity_of(pcm), name_for_people(pcm, device)};
			if (!where_->dop_may_go_to(here)) return refuse(pcm, "it is allowed for another output, not for \"" + here.name + "\"");
		}
		// (S24_LE last: cards that take 24 bits only in the low three bytes of four, as they take PCM.)
		candidates = {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_LE};
		rate = fmt_.rate / 16;
	} else if (transport == Transport::Coded) {
		// A coded stream for a receiver, in 16-bit words: they go out as they are, or at the top
		// of wider samples. It leaves only through an output that says of itself that it carries
		// data: played as sound by a receiver that took it for samples, it would be noise at full
		// scale. (For the tests, a device that is no hardware and writes to a file is let be.)
		if (!hardware && !trust_plugins_)
			return refuse(pcm, "it needs a hardware device (\"hw:...\"), which passes the words on untouched; " + device + " is not one");
		// (Eight channels of it are one stream at four times the rate, "high bit rate".)
		if (hardware && !mark_as_data(pcm, fmt_.rate * fmt_.channels / 2, mark_))
			return refuse(pcm, "this output cannot be marked as carrying data and not sound, without which no stream is handed to a receiver");
		candidates = {SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S32_LE};
	}
	// The first of them that goes with the channels and the rate.
	snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
	snd_pcm_format_t format = SND_PCM_FORMAT_UNKNOWN;
	Fits furthest = Fits::Nothing;
	const auto takes = [&](snd_pcm_format_t f, uint32_t at) {
		const Fits fits = go_together(pcm, hw, f, fmt_.channels, at, hw);
		furthest = std::max(furthest, fits);
		if (fits == Fits::All) format = f;
		return fits == Fits::All;
	};
	if (transport == Transport::NativeDsd) {
		for (const DsdLayout& layout : kDsdLayouts)
			if (takes(layout.format, fmt_.rate / (8 * layout.width))) {
				dsd_interleave = layout.interleave;
				rate = fmt_.rate / (8 * layout.width);
				break;
			}
		if (furthest == Fits::Nothing) return refuse(pcm, "the device " + device + " does not take native DSD");
	} else {
		for (snd_pcm_format_t f : candidates)
			if (takes(f, rate)) break;
	}
	if (format == SND_PCM_FORMAT_UNKNOWN) {
		// (Fractions, also a stage's doubles, want 24 at the least.)
		const bool fractions = fmt_.pcm == PcmFormat::F32 || fmt_.pcm == PcmFormat::F64;
		const unsigned bits = transport == Transport::Dop || fractions ? 24u : fmt_.pcm == PcmFormat::S16 ? 16u : fmt_.bits;
		const auto listed = [&](uint32_t r) { return std::find(caps_.rates.begin(), caps_.rates.end(), r) != caps_.rates.end(); };
		const bool layouts_have = std::any_of(caps_.layouts.begin(), caps_.layouts.end(), [&](const DeviceLayout& l) { return l.channels == fmt_.channels; });
		if (furthest == Fits::Nothing) std::snprintf(text, sizeof text, "the device takes no sample format that carries %u bits", bits);
		else if (furthest == Fits::Format && !layouts_have) std::snprintf(text, sizeof text, "the device does not take %u channels", fmt_.channels);
		else if (transport == Transport::NativeDsd) std::snprintf(text, sizeof text, "the device does not take DSD%u", dsd_multiple(fmt_.rate));
		else if (!listed(rate)) std::snprintf(text, sizeof text, "the device does not run at %.1f kHz", rate / 1000.0);
		else std::snprintf(text, sizeof text, "the device does not take %u bits in %u channels at %.1f kHz", bits, fmt_.channels, rate / 1000.0);
		// It has all three, and not together: noted for every rate it lists, so that the player
		// plans this audio for one that goes with it, and other audio as before.
		if (transport == Transport::Pcm && (furthest == Fits::Channels || layouts_have)) {
			const unsigned least = least_bits(fmt_, allow_float_to_16());
			for (const uint32_t r : caps_.rates)
				if (!caps_.refuses(least, fmt_.channels, r) &&
				    std::none_of(candidates.begin(), candidates.end(), [&](snd_pcm_format_t f) { return go_together(pcm, hw, f, fmt_.channels, r) == Fits::All; }))
					caps_.refusals.push_back({least, fmt_.channels, r});
		}
		unmark(mark_);
		return refuse(pcm, text);
	}
	if (transport != Transport::Coded && hardware) mark_as_sound(pcm);
	// A fifth of a second in the device, fed in pieces of a fortieth: enough to ride out a busy
	// moment, short enough that a pause is a pause.
	unsigned buffer_us = 200000, period_us = 25000;
	int dir = 0;
	snd_pcm_hw_params_set_buffer_time_near(pcm, hw, &buffer_us, &dir);
	dir = 0;
	snd_pcm_hw_params_set_period_time_near(pcm, hw, &period_us, &dir);
	if ((err = snd_pcm_hw_params(pcm, hw)) < 0) {
		unmark(mark_);
		// A rate the device listed and refuses when it is set (USB interfaces whose driver lists
		// every rate of the family, or whose clock is set to an outside source): it is taken off
		// the list, so that the player plans the next stream for a rate the device has.
		const auto listed = std::find(caps_.rates.begin(), caps_.rates.end(), rate);
		if (transport == Transport::Pcm && have_caps_ && listed != caps_.rates.end()) {
			caps_.rates.erase(listed);
			if (err == -ENXIO || err == -EBUSY) struck_.push_back({rate, now_ms()});
			std::snprintf(text, sizeof text, "the device lists %.1f kHz and refuses it when it is set (%s)", rate / 1000.0, snd_strerror(err));
			return refuse(pcm, text + std::string(err == -ENXIO ? ": its clock is not valid at that rate (set to an outside clock that is not there?)" : ""));
		}
		return refuse(pcm, std::string("the device refused the settings: ") + snd_strerror(err));
	}
	snd_pcm_uframes_t period = 0, buffer = 0;
	snd_pcm_hw_params_get_period_size(hw, &period, &dir);
	snd_pcm_hw_params_get_buffer_size(hw, &buffer);
	if (period == 0 || buffer == 0) {
		unmark(mark_);
		return refuse(pcm, "the device reports no buffer");
	}

	// The device's order of channels must be the order the audio comes in: nothing is moved here.
	// (The player puts the channels in the device's order before; see fit_layout.) A device that
	// lets its map be set is given ours.
	if (transport == Transport::Coded) {
		device_layout_ = ChannelLayout{};                // the two "channels" of a coded stream are no loudspeakers
	} else {
		const ChannelLayout want = fmt_.speakers();
		uint32_t have_channels = 0;
		ChannelLayout have = current_map(pcm, &have_channels);
		if (have_channels == fmt_.channels && !maps_agree(have, want, fmt_.channels)) {
			const size_t size = sizeof(snd_pcm_chmap_t) + fmt_.channels * sizeof(unsigned);
			std::vector<uint8_t> room(size);
			auto* map = reinterpret_cast<snd_pcm_chmap_t*>(room.data());
			map->channels = fmt_.channels;
			for (uint32_t i = 0; i < fmt_.channels; ++i) map->pos[i] = to_alsa(want[i]);
			snd_pcm_set_chmap(pcm, map);
			have = current_map(pcm, &have_channels);
			if (have_channels == fmt_.channels && !maps_agree(have, want, fmt_.channels))
				return refuse(pcm, "the device has its channels in another order (" + names_of(have, fmt_.channels) + ") than the audio (" +
				                   names_of(want, fmt_.channels) + ")");
		}
		device_layout_ = have_channels == fmt_.channels ? have : ChannelLayout{};
	}

	snd_pcm_sw_params_t* sw;
	snd_pcm_sw_params_alloca(&sw);
	snd_pcm_sw_params_current(pcm, sw);
	snd_pcm_sw_params_set_start_threshold(pcm, sw, std::min<snd_pcm_uframes_t>(buffer, 2 * period));
	snd_pcm_sw_params_set_avail_min(pcm, sw, period);
	snd_pcm_sw_params(pcm, sw);

	transport_ = transport;
	device_format_ = (int)format;
	ring_format_ = (int)little_endian_twin(format);
	dop_low_ = transport == Transport::Dop && format == SND_PCM_FORMAT_S24_LE;
	turn_bytes_ = transport == Transport::Pcm && ring_format_ != device_format_ ? pcm_format_bytes(format) : 0;
	device_format_name_ = snd_pcm_format_name(format);
	device_name_ = name_for_people(pcm, device);
	is_hardware_ = hardware || (trust_clock_ && snd_pcm_type(pcm) == SND_PCM_TYPE_IOPLUG);
	find_own_volume(pcm);
	// What lies between here and the sound on a device that is no card, and may change the
	// samples unseen (a sound server, ALSA's mixer, a plugin of a configuration file).
	way_unchecked_.clear();
	way_bluetooth_ = way_to_device_ = false;
	if (!is_hardware_ && !trust_plugins_) {
		const AlsaWay way = way_of(pcm);
		way_unchecked_ = way.unchecked;
		way_bluetooth_ = way.bluetooth;
		way_to_device_ = !way.server.empty() || way.mixes || way.card >= 0;
	}
	can_pause_ = snd_pcm_hw_params_can_pause(hw) == 1;
	device_rate_ = rate;
	{
		const double lead = lead_in_ >= 0 ? lead_in_ : hardware && feeds_a_screen_or_receiver(pcm) ? kLeadInHdmi : 0.0;
		lead_frames_ = (size_t)std::llround(std::min(lead, 10.0) * rate);
		if (std::getenv("ARIETTA_ALSA_DEBUG")) std::fprintf(stderr, "[alsa] silence before the audio: %.2f s\n", (double)lead_frames_ / rate);
	}
	period_frames_ = period;
	buffer_frames_ = buffer;
	if (transport == Transport::NativeDsd) {
		packer_.configure(fmt_.channels, dsd_interleave, false);
		sample_bytes_ = packer_.group_size();
		in_group_ = packer_.stride();
	} else if (transport == Transport::Dop) {
		dop_packer_ = DopPacker(fmt_.channels);
		sample_bytes_ = pcm_format_bytes(format);
		in_group_ = 2 * (size_t)fmt_.channels;
	} else {
		sample_bytes_ = pcm_format_bytes(format);
		in_group_ = fmt_.frame_bytes();
	}
	stride_ = sample_bytes_ * fmt_.channels;
	opened_device_ = device;
	opened_channels_ = fmt_.channels;
	pause_frames_ = transport == Transport::Coded ? pause_period(fmt_.coding) : 1;
	pause_words_.assign(transport == Transport::Coded && sample_bytes_ != 2 ? (period + pause_frames_) * fmt_.channels * 2 : 0, 0);
	begin_stream(pcm, false);
	return true;
}

// What a stream needs beside the device, which is set up (or runs already).
void AlsaOutput::begin_stream(snd_pcm_t* pcm, bool running) {
	const Transport transport = transport_;
	if (transport == Transport::Pcm) {
		const auto format = (snd_pcm_format_t)device_format_;
		const snd_pcm_format_t in_ring = little_endian_twin(format);
		const VolumeKernel::Container container = in_ring == SND_PCM_FORMAT_S16_LE ? VolumeKernel::Container::S16
		                                        : in_ring == SND_PCM_FORMAT_S24_3LE ? VolumeKernel::Container::S24_3
		                                        : in_ring == SND_PCM_FORMAT_S24_LE ? VolumeKernel::Container::S24_LOW : VolumeKernel::Container::S32;
		const unsigned bits = (unsigned)pcm_format_bits(format);
		volume_.configure(fmt_.channels, device_rate_, container, floating_pcm(fmt_.pcm) ? 32u : std::min<unsigned>(fmt_.bits, bits));
		volume_.set_device_bits(conversion_bits(fmt_.pcm, bits));
	}
	volume_.set_gain(transport == Transport::Pcm ? gain_.load() : 1.0);
	volume_.settle();                              // a stream starts at the volume that is set, without a glide
	// Two seconds of audio wait in our buffer, but never so much that what was handed to the device
	// last is overwritten: a pause or a seek takes that back out of the device (see soft_stop).
	ring_.configure(stride_, fmt_, transport == Transport::Pcm);
	const size_t behind = (size_t)(buffer_frames_ + 2 * period_frames_) * stride_;
	fill_limit_ = std::min(ring_.size() > 2 * behind ? ring_.size() - behind : ring_.size() / 2, (size_t)(ring_per_second() * 2.0));
	fill_limit_ -= fill_limit_ % stride_;

	quit_ = failed_ = paused_ = discard_req_ = false;
	started_ = draining_ = false;
	drained_to_ = UINT64_MAX;
	wpos_ = rpos_ = 0;
	delay_frames_ = 0;
	starved_bytes_ = 0;
	recovered_underruns_ = 0;
	dop_frames_ = 0;
	last_fed_ms_ = now_ms();
	carry_.clear();
	{
		std::lock_guard lock(text_mutex_);
		error_.clear();
	}
	pcm_ = pcm;
	// Now there is a stream, in a device opened for it or in one that ran on, and only now.
	if (where_) where_->leads_to({identity_of(pcm), device_name_}, allow_dop_ || dop_only_);
	goes_on_ = running;
	feeder_ = std::thread([this] { run(); });
}

bool AlsaOutput::go_on_with_kept() {
	if (!kept_ || fmt_.kind != SampleKind::PCM || fmt_.rate != device_rate_ || fmt_.channels != opened_channels_) return false;
	// The format the device has must be the one this stream would be given: open_device's lists have
	// the same order, so it is, wherever it carries the stream.
	const auto format = (snd_pcm_format_t)device_format_;
	const bool sixteen = format == SND_PCM_FORMAT_S16_LE || format == SND_PCM_FORMAT_S16_BE;
	if (fmt_.pcm == PcmFormat::S32 && fmt_.bits > 24 && format != SND_PCM_FORMAT_S32_LE) return false;
	if (sixteen && fmt_.pcm != PcmFormat::S16 && !(floating_pcm(fmt_.pcm) && allow_float_to_16())) return false;
	uint32_t channels = 0;
	const ChannelLayout have = current_map(kept_, &channels);
	if (channels == fmt_.channels && !maps_agree(have, fmt_.speakers(), fmt_.channels)) return false;
	if (snd_pcm_state(kept_) != SND_PCM_STATE_RUNNING || device_now(nullptr) != opened_device_) return false;
	snd_pcm_t* const pcm = kept_;
	kept_ = nullptr;
	in_group_ = fmt_.frame_bytes();
	find_own_volume(pcm);
	if (std::getenv("ARIETTA_ALSA_DEBUG")) std::fprintf(stderr, "[alsa] the next stream goes on in the running device\n");
	begin_stream(pcm, true);
	return true;
}

void AlsaOutput::keep_running() {
	pthread_setname_np(pthread_self(), "arietta-keeper");
	make_thread_realtime(60);
	std::vector<uint8_t> quiet(period_frames_ * stride_, 0);
	whisper(quiet.data(), period_frames_);
	to_device_order(quiet.data(), period_frames_);
	const int64_t until = now_ms() + kKeepMs;
	while (!keeper_quit_.load() && now_ms() < until) {
		snd_pcm_sframes_t delay = 0;
		if (snd_pcm_state(kept_) != SND_PCM_STATE_RUNNING || snd_pcm_delay(kept_, &delay) < 0) break;
		if (delay <= (snd_pcm_sframes_t)(2 * period_frames_)) {
			const snd_pcm_sframes_t n = snd_pcm_writei(kept_, quiet.data(), period_frames_);
			if (n < 0 && n != -EAGAIN) break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	if (keeper_quit_.load()) return;
	// Nothing came, or the device is gone or ran dry: it is free for others.
	snd_pcm_drop(kept_);
	snd_pcm_close(kept_);
	kept_ = nullptr;
}

void AlsaOutput::stop_keeper() {
	keeper_quit_ = true;
	if (keeper_.joinable()) keeper_.join();
}

void AlsaOutput::let_go() {
	stop_keeper();
	if (!kept_) return;
	snd_pcm_drop(kept_);
	snd_pcm_close(kept_);
	kept_ = nullptr;
}

void AlsaOutput::begin_softly() {
	if (pcm_ && transport_ == Transport::Pcm) volume_.fade_in();
}

void AlsaOutput::close() {
	if (!pcm_) return;
	// Stopped in mid-music: what plays is faded out first (the feeder does it as part of discarding).
	// (One that runs on after this must not play the rest of what it holds either.)
	if (transport_ == Transport::Pcm && started_.load() && !paused_.load() && !failed_.load() && (rpos_.load() < wpos_.load() || (keeps_signal() && !finished()))) discard();
	quit_ = true;
	if (feeder_.joinable()) feeder_.join();
	if (keeps_signal() && !failed_.load() && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING) {
		// The next stream may follow at once, and most do in the same format at the device (16 and 24
		// bits and lossy music all go out as 32-bit samples): stopped here, a receiver lost the signal
		// and the music waited a second for it, at each change between a FLAC and an AAC file.
		kept_ = pcm_;
		keeper_quit_ = false;
		keeper_ = std::thread([this] { keep_running(); });
	} else {
		snd_pcm_drop(pcm_);   // whatever is left is not wanted: a stream that should play out was drained before
		snd_pcm_close(pcm_);
	}
	pcm_ = nullptr;
	if (where_) where_->left();
	unmark(mark_);        // the output carries sound again
	put_card_back();      // the card's own volume as it was, where Arietta lowered DSD with it
	if (card_ctl_) snd_ctl_close(card_ctl_);
	card_ctl_ = nullptr;
	own_volume_numid_ = own_switch_numid_ = 0;
}

// Source bytes (whole device frames' worth) into the device's layout, in scratch_.
void AlsaOutput::convert(const uint8_t* in, size_t bytes) {
	if (transport_ == Transport::NativeDsd) {
		scratch_.resize(bytes);
		packer_.pack(in, scratch_.data(), bytes);
		return;
	}
	if (transport_ == Transport::Coded) {
		// The words of the stream as they are, or each at the top of a wider sample.
		if (sample_bytes_ == 2) {
			scratch_.assign(in, in + bytes);
		} else {
			const size_t words = bytes / 2;
			scratch_.assign(words * sample_bytes_, 0);
			for (size_t i = 0; i < words; ++i) std::memcpy(scratch_.data() + i * sample_bytes_ + (sample_bytes_ - 2), in + i * 2, 2);
		}
		return;
	}
	if (transport_ == Transport::Dop) {
		packed_.resize(bytes * 2);
		dop_packer_.pack(in, packed_.data(), bytes);   // per sample: 0, newer byte, older byte, marker
		const size_t samples = bytes / 2;
		if (dop_low_) {
			// The word in the low three bytes, the fourth its sign (the marker's top bit).
			scratch_.resize(samples * 4);
			for (size_t i = 0; i < samples; ++i) {
				std::memcpy(scratch_.data() + i * 4, packed_.data() + i * 4 + 1, 3);
				scratch_[i * 4 + 3] = (packed_[i * 4 + 3] & 0x80) ? 0xFF : 0x00;
			}
		} else if (sample_bytes_ == 4) {
			scratch_ = packed_;
		} else {
			scratch_.resize(samples * 3);
			for (size_t i = 0; i < samples; ++i) std::memcpy(scratch_.data() + i * 3, packed_.data() + i * 4 + 1, 3);
		}
		return;
	}
	const size_t samples = bytes / fmt_.frame_bytes() * fmt_.channels;
	scratch_.resize(samples * sample_bytes_);
	uint8_t* out = scratch_.data();
	const auto format = (snd_pcm_format_t)ring_format_;
	// A 32-bit value with the audio at the top, written in the device's layout (little-endian; a
	// device that wants the other order gets it as the samples leave).
	const auto put = [&](size_t i, int32_t v) {
		const auto u = (uint32_t)v;
		if (format == SND_PCM_FORMAT_S16_LE) {
			out[i * 2] = (uint8_t)(u >> 16);
			out[i * 2 + 1] = (uint8_t)(u >> 24);
		} else if (format == SND_PCM_FORMAT_S24_3LE) {
			out[i * 3] = (uint8_t)(u >> 8);
			out[i * 3 + 1] = (uint8_t)(u >> 16);
			out[i * 3 + 2] = (uint8_t)(u >> 24);
		} else {
			const uint32_t w = format == SND_PCM_FORMAT_S24_LE ? (uint32_t)(v >> 8) : u;   // 24 bits at the bottom, sign-extended
			out[i * 4] = (uint8_t)w;
			out[i * 4 + 1] = (uint8_t)(w >> 8);
			out[i * 4 + 2] = (uint8_t)(w >> 16);
			out[i * 4 + 3] = (uint8_t)(w >> 24);
		}
	};
	switch (fmt_.pcm) {
	case PcmFormat::S16:
		for (size_t i = 0; i < samples; ++i) {
			int16_t v;
			std::memcpy(&v, in + i * 2, 2);
			put(i, (int32_t)((uint32_t)(uint16_t)v << 16));
		}
		break;
	case PcmFormat::S32:
		for (size_t i = 0; i < samples; ++i) {
			int32_t v;
			std::memcpy(&v, in + i * 4, 4);
			put(i, v);
		}
		break;
	case PcmFormat::F32:
	case PcmFormat::F64: break;   // queued as-is in write() and converted at playback
	}
}

bool AlsaOutput::push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	StallWatch feeds;
	while (bytes > 0) {
		if (abort.load() || failed_.load()) return false;
		const uint64_t w = wpos_.load(std::memory_order_relaxed);
		const uint64_t r = rpos_.load(std::memory_order_acquire);
		const size_t filled = (size_t)(w - r);
		size_t space = filled >= fill_limit_ ? 0 : fill_limit_ - filled;
		space -= space % stride_;
		if (space == 0) {
			// Full, and the device has taken nothing for eight seconds while it should: it hangs.
			if (feeds.stalled(!paused_, (uint64_t)last_fed_ms_.load(), now_ms(), 8000)) {
				fail("the device stopped taking audio (was it unplugged or switched off?)");
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		const size_t n = std::min(space, bytes);
		data += ring_.write(w, data, n);
		wpos_.store(w + n, std::memory_order_release);
		bytes -= n;
		started_ = true;
	}
	return true;
}

bool AlsaOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	if (!pcm_ || failed_) return false;
	draining_ = false;
	carry_.insert(carry_.end(), data, data + bytes);
	const size_t whole = carry_.size() - carry_.size() % in_group_;
	if (whole == 0) return true;
	// Queue floating samples before integer conversion. Gain can still
	// change between this write and the instant the samples are heard.
	if (!ring_.stores_float()) convert(carry_.data(), whole);
	const bool ok = ring_.stores_float() ? push(carry_.data(), whole / in_group_ * stride_, abort)
	                                     : push(scratch_.data(), scratch_.size(), abort);
	carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)whole);
	return ok;
}

void AlsaOutput::finish() {
	if (!pcm_) return;
	if (!carry_.empty() && transport_ != Transport::Pcm) {
		// Complete the last device frame with DSD silence. It must not wait, so it goes in only if
		// there is room; it is a few microseconds of audio.
		carry_.resize(carry_.size() + (in_group_ - carry_.size() % in_group_) % in_group_, 0x69);
		convert(carry_.data(), carry_.size());
		const uint64_t w = wpos_.load(), r = rpos_.load();
		if (ring_.size() - (size_t)(w - r) >= scratch_.size()) {
			ring_.write(w, scratch_.data(), scratch_.size());
			wpos_.store(w + scratch_.size());
		}
	}
	carry_.clear();
	draining_ = true;
}

bool AlsaOutput::finished() const { return !pcm_ || failed_.load() || (draining_.load() && drained_to_.load() == wpos_.load()); }

void AlsaOutput::discard() {
	carry_.clear();
	if (!pcm_) return;
	started_ = false;
	volume_.settle();
	discard_to_ = wpos_.load();
	discard_req_ = true;
	// (Behind a device that is no card the fade is heard only after what the device holds: a
	// fifth of a second and more.)
	for (int i = 0; i < 200 && discard_req_.load() && !failed_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	volume_.fade_reset();   // what is written next starts at full level, unless begin_softly() follows
}

void AlsaOutput::set_paused(bool paused) {
	if (!paused) volume_.settle();                 // a volume set during the pause is there at once
	paused_ = paused;
}

bool AlsaOutput::set_gain(double linear) {
	gain_ = linear;
	if (!pcm_) return true;                        // it is there for the stream to come
	if (transport_ == Transport::NativeDsd || transport_ == Transport::Dop) {
		// DSD: the card's own volume, where the listener asked for it; else none but full.
		if (linear == 1.0) {
			put_card_back();
			return true;
		}
		return lower_card(linear);
	}
	if (transport_ != Transport::Pcm) return linear == 1.0;
	volume_.set_gain(linear);
	return true;
}

uint64_t AlsaOutput::played_bytes() const {
	// What the feeder has handed over, less what the device has not played yet.
	const uint64_t handed = rpos_.load();
	const int64_t pending = std::max<int64_t>(delay_frames_.load(), 0) * (int64_t)stride_;
	return given(pending >= (int64_t)handed ? 0 : handed - (uint64_t)pending);
}

double AlsaOutput::starved_seconds() const {
	const double per_second = ring_per_second();
	return per_second > 0 ? (double)starved_bytes_.load() / per_second : 0.0;
}

// Silence that keeps a receiver's signal (the lead, a pause, the gap of a jump) as the lowest bit
// of 24 going up and down at every frame: -138 dB, at half the rate, instead of digital zero. An
// AV receiver over HDMI mutes on digital zero and unmutes only once it hears something, with a
// fade-in of its own, so a quarter second of a song after a change of format was lost however long
// the silence of zeros before it was; with this it was not (heard 2026-12-18). Not on a device
// in front of which nothing waits (hold_signal), never in the music.
void AlsaOutput::whisper(uint8_t* out, size_t frames) {
	if (transport_ != Transport::Pcm) return;
	const snd_pcm_format_t f = (snd_pcm_format_t)device_format_;
	for (size_t i = 0; i < frames; ++i) {
		const bool up = (i & 1) == 0;
		for (unsigned c = 0; c < fmt_.channels; ++c) {
			uint8_t* s = out + i * stride_ + c * sample_bytes_;
			int32_t v = 0;
			if (f == SND_PCM_FORMAT_S32_LE) v = up ? 256 : -256;
			else if (f == SND_PCM_FORMAT_S24_LE || f == SND_PCM_FORMAT_S24_3LE || f == SND_PCM_FORMAT_S16_LE) v = up ? 1 : -1;
			else return;
			const uint32_t u = (uint32_t)v;
			for (size_t b = 0; b < sample_bytes_; ++b) s[b] = (uint8_t)(u >> (8 * b));
		}
	}
}

void AlsaOutput::fill_idle(uint8_t* out, size_t frames) {
	const size_t bytes = frames * stride_;
	if (transport_ == Transport::Coded) {
		// Pause bursts: the receiver keeps the stream and its decoder (pause_bursts in bitstream.h).
		// The gap they name is this run's, in sample periods of the coded audio, as other players
		// send it to receivers.
		const unsigned gap = fmt_.rate ? (unsigned)std::min<uint64_t>((uint64_t)frames * fmt_.coded_rate / fmt_.rate, 0xFFFF) : 0;
		if (sample_bytes_ == 2) {
			pause_bursts(fmt_.coding, fmt_.channels, frames, gap, out);
		} else {
			// Each word at the top of a wider sample.
			const size_t words = frames * fmt_.channels;
			if (pause_words_.size() < words * 2) pause_words_.resize(words * 2);
			pause_bursts(fmt_.coding, fmt_.channels, frames, gap, pause_words_.data());
			std::memset(out, 0, bytes);
			for (size_t i = 0; i < words; ++i) std::memcpy(out + i * sample_bytes_ + (sample_bytes_ - 2), pause_words_.data() + i * 2, 2);
		}
	} else if (transport_ == Transport::Pcm) {
		std::memset(out, 0, bytes);
	} else if (transport_ == Transport::NativeDsd) {
		std::memset(out, 0x69, bytes);   // DSD silence reads the same in every layout
	} else {
		// DoP: DSD silence in both data bytes; the marker is stamped afterwards.
		std::memset(out, 0x69, bytes);
		if (sample_bytes_ == 4 && !dop_low_)
			for (size_t i = 0; i < bytes; i += 4) out[i] = 0;
	}
}

bool AlsaOutput::burst_at(uint64_t pos) const {
	// The first two samples of the frame at that place (it may lie across the ring's end).
	uint8_t frame[8];
	const size_t n = std::min<size_t>(2 * sample_bytes_, sizeof frame);
	for (size_t i = 0; i < n; ++i) frame[i] = ring_.storage[(size_t)((pos + i) % ring_.size())];
	return n == 2 * sample_bytes_ && burst_begins(frame, sample_bytes_);
}

void AlsaOutput::to_device_order(uint8_t* data, size_t frames) const {
	if (turn_bytes_ == 0) return;
	const size_t samples = frames * fmt_.channels;
	if (turn_bytes_ == 2)
		for (size_t i = 0; i < samples; ++i) std::swap(data[2 * i], data[2 * i + 1]);
	else
		for (size_t i = 0; i < samples; ++i) std::swap(data[3 * i], data[3 * i + 2]);
}

void AlsaOutput::stamp_markers(uint8_t* out, size_t frames) {
	for (size_t f = 0; f < frames; ++f) {
		const uint8_t marker = (dop_frames_++ & 1) ? 0xFA : 0x05;
		for (unsigned c = 0; c < fmt_.channels; ++c) {
			uint8_t* word = out + f * stride_ + c * sample_bytes_;
			if (dop_low_) {
				word[2] = marker;                          // the top of 24 bits, and the sign above it
				word[3] = (marker & 0x80) ? 0xFF : 0x00;
			} else {
				word[sample_bytes_ - 1] = marker;
			}
		}
	}
}

// The feeding thread: the only one that talks to the device while it is open.
void AlsaOutput::run() {
	pthread_setname_np(pthread_self(), "arietta-feeder");
	// Real-time priority, its own or the broker's; without either this is an ordinary thread, and a
	// busy computer may then be heard.
	const std::string realtime = make_thread_realtime(60);
	if (std::getenv("ARIETTA_ALSA_DEBUG")) std::fprintf(stderr, "[alsa] feeder thread: %s\n", realtime.empty() ? "no real-time priority" : realtime.c_str());

	std::vector<uint8_t> chunk((period_frames_ + pause_frames_) * stride_);
	// The device is only started once a good piece of audio is waiting (or the stream is that short):
	// a decoder that needs a moment for its second piece must not be heard as a gap.
	const size_t head_start = std::min<size_t>(fill_limit_, (size_t)(device_rate_ * 0.15) * stride_);
	bool primed = false;
	bool playing_audio = false;   // the device ran with audio since the last pause, cut or recovery
	// Silence still to go before the audio (set_lead_in): whenever the device starts.
	size_t lead_left = goes_on_ ? 0 : lead_frames_;
	// An output that needs such a lead (a receiver or a screen behind it) is kept running through
	// pauses (ten minutes, as DoP) and jumps, with silence: then the receiver keeps the signal, and
	// what comes after a jump or a pause is heard from its first moment and without delay.
	// A coded stream always goes to a receiver, and its silence is pause bursts: kept running, the
	// receiver keeps the stream and its decoder, where it took half a second to find them again at
	// every pause and jump (an AV receiver, 2026-12-04). Its cuts fall between two bursts
	// (cut_at_burst below): a burst cut short is a fault to a receiver.
	const bool hold_signal = is_hardware_ && ((lead_frames_ > 0 && transport_ == Transport::Pcm) || transport_ == Transport::Coded);
	// Silence for such an output while there is nothing to play: only as much as keeps the device
	// from running dry (two pieces), so that audio that comes is not queued behind much of it.
	const auto device_low = [&]() -> bool {
		snd_pcm_sframes_t delay = 0;
		return snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING || snd_pcm_delay(pcm_, &delay) < 0 || delay <= (snd_pcm_sframes_t)(2 * period_frames_);
	};
	bool device_paused = false;
	int64_t paused_since = 0;
	uint64_t idle_run = 0;     // frames of silence written since the last frame of audio
	if (goes_on_) {
		snd_pcm_sframes_t held = 0;    // all of it silence
		if (snd_pcm_delay(pcm_, &held) == 0 && held > 0) idle_run = (uint64_t)held;
	}
	int64_t ended_ms = 0;      // when the end of a stream was found played
	// For cutting the sound softly. A device plays what is in its buffer, a fifth of a second of it,
	// so a fade written now would be heard that much later. Instead the audio that was handed over
	// but not played yet is taken back out of the device (snd_pcm_rewind), and its first hundredth
	// of a second is written again, fading out. The read position goes back with it: after a pause
	// that same audio is played again, fading in, and nothing is lost.
	const size_t fade_frames = (size_t)(device_rate_ * 0.015) + 2;
	// What is left in the device when audio is taken back, so that it does not run dry before the
	// fade is in it: a period at least. With 5 ms (until 2026-12-18) a click on a song while another
	// played often found the device dry before the fade was written; it started again straight
	// into the new song, and a receiver over HDMI lost the signal and the first second of the song
	// (FakeDevice.AReceiversSignalIsKeptThroughClicksAtAnyMoment: 26 restarts in 40 clicks).
	const snd_pcm_sframes_t margin = std::max<snd_pcm_sframes_t>((snd_pcm_sframes_t)(device_rate_ / 200), (snd_pcm_sframes_t)period_frames_);
	std::vector<uint8_t> fade(fade_frames * stride_);
	uint64_t real_run = 0;     // frames of audio handed to the device in a row, with no silence of ours between
	bool pause_cut = false;    // this pause has been carried out at the device
	bool pause_faded = false;  // ... by a fade: the device ran dry after it and has to be made ready again
	const bool debug = std::getenv("ARIETTA_ALSA_DEBUG") != nullptr;
	// Fades out what the device is playing. False if that cannot be done here (DSD, nothing to
	// take back or to fade): the caller then stops the device the hard way.
	// A device that is no card (a sound server's plugin, ALSA's mixer) cannot be trusted to give
	// back what it holds: there the fade goes after it, made of the audio that comes next, which
	// is not taken from the queue (after a pause it comes again, fading in). So the cut is heard
	// when the device has played what it held, a fifth of a second late, but without a click.
	const bool fade_behind = !is_hardware_;
	// A file records every frame written, including any padding meant for a sound server.
	const bool pad_end = fade_behind && snd_pcm_type(pcm_) != SND_PCM_TYPE_FILE;
	const size_t tail_frames = (size_t)(device_rate_ * 0.06);
	size_t end_pad = 0;        // frames of silence written behind the end of the stream (a device that is no card)
	StallWatch takes;          // whether it goes on taking what is written, whatever it says meanwhile
	uint64_t accepted = 0;     // ... frames, all of them
	int refusals = 0;          // errors in a row that were got over, with nothing taken in between
	StallWatch drains;         // whether it goes on playing the last of a stream
	uint64_t unstarted = 0;    // audio frames handed over since the device was last made ready, before it ran
	int failed_starts = 0;     // starts that failed since the device last ran
	// A failed start (often USB feedback not running yet) leaves none of
	// the prepared audio in the device after recovery. Replay it, whether
	// the start was automatic in writei or explicit for a short stream.
	const auto retry_start = [&](int code, size_t played_in_chunk) {
		if (debug) std::fprintf(stderr, "[alsa] the device failed to start, retrying\n");
		rpos_.store(rpos_.load(std::memory_order_relaxed) + played_in_chunk * stride_ - unstarted * stride_, std::memory_order_release);
		unstarted = 0;
		real_run = idle_run = 0;
		if (++failed_starts >= 5) {
			fail(std::string("the device does not start (") + snd_strerror(code) + ")");
			return false;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		return true;
	};
	std::vector<uint8_t> quiet(fade_behind ? tail_frames * stride_ : 0);
	// A coded stream is cut between two bursts: where the pause bursts begin, the burst before
	// them must be whole (the first pause burst comes where the next burst would have; a burst cut
	// short is a fault to the receiver). What the device holds and can give back is taken back
	// as far as the earliest beginning of a burst in it, so the cut is heard at once and, after a
	// pause, the music goes on from that burst with nothing lost. Where no beginning can be taken
	// back, the burst being sent is sent to its end first.
	std::vector<uint8_t> rest(transport_ == Transport::Coded ? period_frames_ * stride_ : 0);
	const auto cut_at_burst = [&]() -> bool {
		if (!is_hardware_ || snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING) return false;
		uint64_t r = rpos_.load(std::memory_order_relaxed);
		const snd_pcm_sframes_t can = snd_pcm_rewindable(pcm_);
		const snd_pcm_sframes_t most = std::min<snd_pcm_sframes_t>(can - (snd_pcm_sframes_t)(device_rate_ / 200), (snd_pcm_sframes_t)real_run);
		snd_pcm_sframes_t back = 0;
		for (snd_pcm_sframes_t t = most; t > 0; --t)
			if (burst_at(r - (uint64_t)t * stride_)) {
				back = t;
				break;
			}
		if (back > 0) {
			const snd_pcm_sframes_t got = snd_pcm_rewind(pcm_, (snd_pcm_uframes_t)back);
			if (got > 0) {
				r -= (uint64_t)got * stride_;
				rpos_.store(r, std::memory_order_release);
				real_run -= (uint64_t)got;
			}
		}
		if (debug) std::fprintf(stderr, "[alsa] cut between bursts: %ld frames can be taken back, %ld taken\n", (long)can, (long)back);
		if (real_run == 0 || burst_at(r)) return true;
		// The rest of the burst being sent, up to where the next begins (as far as the ring holds it).
		const uint64_t w = wpos_.load(std::memory_order_acquire);
		uint64_t end = r + stride_;
		while (end < w && !burst_at(end)) end += stride_;
		const size_t frames = (size_t)((std::min(end, w) - r) / stride_);
		size_t done = 0;
		bool dry = false;
		while (done < frames && !quit_.load() && !dry) {
			const size_t n = std::min<size_t>(frames - done, period_frames_);
			ring_.read(r + done * stride_, rest.data(), n, nullptr);
			size_t put = 0;
			int64_t took_at = now_ms();
			while (put < n && !quit_.load()) {
				const snd_pcm_sframes_t got = snd_pcm_writei(pcm_, rest.data() + put * stride_, n - put);
				if (got == -EAGAIN) {
					// A device that takes nothing for half a second takes no more of this burst.
					if (now_ms() - took_at > 500) {
						dry = true;
						break;
					}
					snd_pcm_wait(pcm_, 20);
					continue;
				}
				took_at = now_ms();
				if (got < 0) {
					dry = true;   // the device ran dry meanwhile: there is nothing left to finish
					break;
				}
				put += (size_t)got;
			}
			done += put;
		}
		rpos_.store(r + done * stride_, std::memory_order_release);
		real_run += done;
		if (debug) std::fprintf(stderr, "[alsa] cut between bursts: %zu frames sent to finish the burst\n", done);
		return true;
	};
	const auto soft_stop = [&]() -> bool {
		if (transport_ == Transport::Coded) return cut_at_burst();
		if (transport_ != Transport::Pcm || snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING) return false;
		uint64_t r = rpos_.load(std::memory_order_relaxed);
		size_t frames = 0;
		if (fade_behind) {
			frames = std::min<size_t>(fade_frames, (size_t)((wpos_.load(std::memory_order_acquire) - r) / stride_));
			if (debug) std::fprintf(stderr, "[alsa] soft stop behind what the device holds: %llu frames of audio in a row, %zu to fade\n", (unsigned long long)real_run, frames);
			if (real_run == 0 || frames < fade_frames / 2) return false;
		} else {
			const snd_pcm_sframes_t can = snd_pcm_rewindable(pcm_);
			// Stay clear of what the device is about to fetch (5 ms).
			const snd_pcm_sframes_t take = std::min<snd_pcm_sframes_t>(can - margin, (snd_pcm_sframes_t)real_run);
			if (debug) std::fprintf(stderr, "[alsa] soft stop: %ld frames can be taken back, %llu are audio in a row, taking %ld (a fade needs %zu)\n",
			                        (long)can, (unsigned long long)real_run, (long)take, fade_frames);
			if (take < (snd_pcm_sframes_t)fade_frames) return false;
			const snd_pcm_sframes_t back = snd_pcm_rewind(pcm_, (snd_pcm_uframes_t)take);
			if (back <= 0) return false;
			r -= (uint64_t)back * stride_;
			rpos_.store(r, std::memory_order_release);
			real_run -= (uint64_t)back;
			frames = std::min<size_t>(fade_frames, (size_t)back);
		}
		volume_.fade_out();
		ring_.read(r, fade.data(), frames, &volume_);
		to_device_order(fade.data(), frames);
		size_t done = 0;
		for (int tries = 0; done < frames && tries < 50; ++tries) {
			const snd_pcm_sframes_t n = snd_pcm_writei(pcm_, fade.data() + done * stride_, frames - done);
			if (n == -EAGAIN) {
				snd_pcm_wait(pcm_, 5);
				continue;
			}
			if (n < 0) break;          // the device ran dry meanwhile: the cut has happened, there is nothing to soften
			done += (size_t)n;
		}
		// Dry before any of the fade was in it: no soft stop. The jump then starts the device
		// again behind the lead, so that a receiver finds the signal in silence, not in the music.
		// (And the volume stage is open again: left faded out, it made silence of all that came after the pause.)
		if (done == 0 && snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING) {
			volume_.fade_reset();
			return false;
		}
		idle_run += done;              // heard, but not audio that counts as played: it comes again
		if (fade_behind && done == frames) {
			// Silence behind the fade, so that the device can be stopped once it has got into
			// that: such a device says less of what it still holds than it does (a sound server
			// keeps a few milliseconds of its own that it never counts), and a stop that comes a
			// little early then cuts silence, not the end of the fade.
			fill_idle(quiet.data(), tail_frames);
			size_t put = 0;
			for (int tries = 0; put < tail_frames && tries < 50; ++tries) {
				const snd_pcm_sframes_t n = snd_pcm_writei(pcm_, quiet.data() + put * stride_, tail_frames - put);
				if (n == -EAGAIN) {
					snd_pcm_wait(pcm_, 5);
					continue;
				}
				if (n < 0) break;
				put += (size_t)n;
			}
			idle_run += put;
		}
		if (debug) std::fprintf(stderr, "[alsa] soft stop: wrote %zu frames fading out\n", done);
		return true;
	};
	// Waits until the fade has been heard (a few milliseconds on a card; behind a device that is
	// no card, until what it held has played and it has got into the silence after the fade).
	const auto fade_heard = [&](const char* what) {
		const int waits = fade_behind ? (int)(500.0 * (double)(buffer_frames_ + tail_frames) / device_rate_) + 50 : 40;
		const snd_pcm_sframes_t enough = fade_behind ? (snd_pcm_sframes_t)(tail_frames - tail_frames / 4) : 0;
		int waited = 0;
		snd_pcm_sframes_t left = 0;
		for (; waited < waits && !quit_.load() && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING; ++waited) {
			if (snd_pcm_delay(pcm_, &left) < 0 || left <= enough) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		if (debug) std::fprintf(stderr, "[alsa] %s: waited %d x 2 ms for the fade to be heard, the device holds %ld frames\n", what, waited, (long)left);
	};
	const auto measure = [&] {
		snd_pcm_sframes_t delay = 0;
		if (snd_pcm_delay(pcm_, &delay) < 0 || delay < 0) delay = 0;
		// Silence we put in ourselves is not audio that is still to be heard.
		delay_frames_.store(std::max<int64_t>(0, (int64_t)delay - (int64_t)idle_run));
	};

	while (!quit_.load()) {
		if (discard_req_.load()) {
			playing_audio = false;
			// A seek, a skip or a stop: what plays now ends with a fade where that is possible, and
			// the fade is given the moment it needs before the rest is thrown away.
			// An output that keeps its signal runs on: the fade plays, and silence follows it until
			// the new audio comes (also during a pause, where it runs on with silence anyway).
			bool kept = false;
			if (!paused_.load() && soft_stop()) {
				kept = hold_signal;
				// The fade is given the time to be heard: on a card a few milliseconds, behind
				// what a device that is no card holds, as long as that lasts.
				if (!kept) fade_heard("jump");
			} else if (hold_signal && !device_paused && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING &&
			           (paused_.load() || real_run < fade_frames || snd_pcm_rewindable(pcm_) < (snd_pcm_sframes_t)fade_frames + margin)) {
				// Nothing of the music there to fade: the device holds silence of ours (a jump's
				// a moment before, the lead), or the first milliseconds of music behind it, or is
				// about to run dry. It runs on all the same, so that the receiver keeps the
				// signal: until 2026-12-13 it was stopped, and a jump asked for in such a moment
				// (another click on a song a moment after the first) began behind the whole lead
				// again, the receiver finding the signal anew and the beginning of the song lost.
				// The few milliseconds of music that came last, not yet heard, are taken back.
				kept = true;
				if (real_run > 0 && !paused_.load()) {
					const snd_pcm_sframes_t can = snd_pcm_rewindable(pcm_);
					const snd_pcm_sframes_t take = std::min<snd_pcm_sframes_t>(can - margin, (snd_pcm_sframes_t)real_run);
					if (take > 0 && snd_pcm_rewind(pcm_, (snd_pcm_uframes_t)take) > 0) real_run = 0;
				}
			}
			snd_pcm_sframes_t held = 0;
			if (kept && (snd_pcm_delay(pcm_, &held) < 0 || held < 0)) held = 0;
			if (!kept) {
				snd_pcm_drop(pcm_);
				snd_pcm_prepare(pcm_);
				lead_left = lead_frames_;   // the device starts again
			}
			if (debug) std::fprintf(stderr, "[alsa] jump: %s\n", kept ? "the device runs on with silence" : "the device is stopped");
			// The new place begins where the ring stood when the jump was asked for: discard() waits
			// a second for this, a fade behind what a device holds may take longer, and what the
			// player wrote of the new place meanwhile is kept.
			rpos_.store(discard_to_.load());
			delay_frames_ = 0;
			end_pad = 0;
			unstarted = 0;
			// What the device still holds (the end of the fade) is not audio of the new place.
			idle_run = (uint64_t)held;
			real_run = 0;
			device_paused = false;
			pause_faded = false;            // how the new place begins is the player's to say (begin_softly)
			primed = false;
			discard_req_ = false;
			continue;
		}
		bool keep_alive = false;
		if (paused_.load()) {
			playing_audio = false;
			if (paused_since == 0) {
				paused_since = now_ms();
				pause_cut = false;
			}
			// DoP: DSD silence with markers keeps the DAC in DSD mode for ten minutes. Everything
			// else: stop the device where it can be stopped, or let what it holds play out.
			// A paused short stream can be entirely inside a prepared PCM.
			// Don't clock it out with silence or mark it played before start.
			if (unstarted && snd_pcm_state(pcm_) == SND_PCM_STATE_PREPARED) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				continue;
			}
			keep_alive = (transport_ == Transport::Dop || hold_signal) && now_ms() - paused_since < 600'000 &&
			             (started_.load() || (hold_signal && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING));
			if (hold_signal && keep_alive && draining_.load() && rpos_.load() == wpos_.load()) {
				// The stream has ended and the device holds only silence of ours: it is finished,
				// pause or not.
				snd_pcm_sframes_t delay = 0;
				if (snd_pcm_delay(pcm_, &delay) < 0 || delay <= (snd_pcm_sframes_t)idle_run) {
					delay_frames_ = 0;
					drained_to_ = rpos_.load();
				}
			}
			if (hold_signal && keep_alive && !pause_cut) {
				// The sound fades out, and the device runs on with silence.
				pause_cut = true;
				if (soft_stop()) pause_faded = true;
			}
			if (!keep_alive) {
				// Softly if it can be done: the device then plays the fade and runs dry. Otherwise
				// the device is stopped where it stands, or left to play out what it holds.
				if (!pause_cut) {
					pause_cut = true;
					if (soft_stop()) {
						pause_faded = true;
						if (fade_behind) {
							// The fade is heard when the device has played what it held: then it
							// is stopped, and made ready again when the pause ends. (Left to run
							// dry, PulseAudio's plugin stays "running" and loses its way.)
							fade_heard("pause");
							snd_pcm_drop(pcm_);
							unstarted = 0;
							idle_run = 0;
							delay_frames_ = 0;
						}
					}
				}
				if (!pause_faded && !hold_signal && can_pause_ && !device_paused && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING && snd_pcm_pause(pcm_, 1) == 0) device_paused = true;
				if (!device_paused) measure();
				// A stream that has ended and of which nothing is left anywhere (the listener went
				// elsewhere during the pause, or the device played its buffer out) is finished, pause
				// or not: nobody must wait for the pause to end to learn that.
				if (!device_paused && draining_.load() && rpos_.load() == wpos_.load()) {
					snd_pcm_sframes_t delay = 0;
					if (snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING || snd_pcm_delay(pcm_, &delay) < 0 || delay <= (snd_pcm_sframes_t)idle_run) {
						delay_frames_ = 0;
						drained_to_ = rpos_.load();
					}
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				continue;
			}
		} else {
			paused_since = 0;
			if (device_paused) {
				snd_pcm_pause(pcm_, 0);
				device_paused = false;
			}
			if (pause_faded) {
				// The pause ended with a fade and the device ran dry after it (or ran on with
				// silence): ready it again, and let the same audio come back up.
				pause_faded = false;
				if (debug) std::fprintf(stderr, "[alsa] resume after a faded pause; device state %s\n", snd_pcm_state_name(snd_pcm_state(pcm_)));
				if (snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING) {
					snd_pcm_prepare(pcm_);
					lead_left = lead_frames_;   // it had run dry: it starts again
					idle_run = 0;
				}
				volume_.fade_in();
				real_run = 0;
			} else if (lead_frames_ && snd_pcm_state(pcm_) == SND_PCM_STATE_XRUN && !(draining_.load() && rpos_.load() == wpos_.load())) {
				// It ran dry during the pause without a fade (nothing could be taken back): it
				// starts again, behind the lead. (Not a stream that has played to its end: that
				// device was started again with the lead until the output was closed, which pause
				// bursts made visible.)
				if (snd_pcm_prepare(pcm_) == 0 && playing_audio) ++recovered_underruns_;
				playing_audio = false;
				lead_left = lead_frames_;
				idle_run = 0;
				real_run = 0;
			}
		}

		const uint64_t r = rpos_.load(std::memory_order_relaxed);
		const uint64_t w = wpos_.load(std::memory_order_acquire);
		// Silence first, while the decoder fills our buffer: a receiver finds the signal meanwhile.
		const size_t lead = keep_alive ? 0 : std::min<size_t>(lead_left, period_frames_);
		bool gap = false;   // silence that keeps the signal while the audio after a jump is on its way
		if (!primed && !keep_alive && lead == 0) {
			if ((size_t)(w - r) < head_start && !draining_.load()) {
				// Nothing to play yet, or not enough to start with: leave the device alone, unless
				// it keeps a receiver's signal and is about to run dry.
				gap = hold_signal && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING && device_low();
				if (!gap) {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
					continue;
				}
			} else {
				primed = true;
			}
		}
		if (keep_alive && hold_signal && !device_low()) {
			// Paused with the signal kept: no more silence than keeps the device going.
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			continue;
		}
		size_t frames = keep_alive || lead || gap ? 0 : std::min<size_t>((size_t)(w - r) / stride_, period_frames_);
		bool idle = false, starving = false;
		if (lead || gap) {
			frames = whole_pauses(lead ? lead : period_frames_);
			idle = true;
			fill_idle(chunk.data(), frames);
			if (hold_signal) whisper(chunk.data(), frames);
			lead_left -= std::min<size_t>(lead_left, frames);
		} else if (frames == 0) {
			if (!keep_alive && !started_.load() && !draining_.load()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				continue;
			}
			// The producer may have published the last block and called finish()
			// since we saw an empty queue. Check again after reading its end flag.
			const bool draining = !keep_alive && draining_.load();
			if (!keep_alive && wpos_.load(std::memory_order_acquire) != r) continue;
			// A short stream can end below ALSA's automatic start threshold.
			// PREPARED then means all its music is still waiting to be heard.
			if (draining && unstarted && snd_pcm_state(pcm_) == SND_PCM_STATE_PREPARED) {
				const int code = snd_pcm_start(pcm_);
				if (code < 0) {
					const int again = snd_pcm_recover(pcm_, code, 1);
					if (again < 0) {
						fail(std::string("the device does not start: ") + snd_strerror(again));
						break;
					}
					if (!retry_start(code, 0)) break;
					continue;
				}
				unstarted = 0;
				failed_starts = 0;
				playing_audio = true;
			}
			// Whether all the music has been played is asked before any silence is written behind it: a
			// device whose whole buffer is two pieces always runs low, and would get silence for ever.
			if (draining && ended_ms == 0 && keeps_signal() && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING) {
				snd_pcm_sframes_t delay = 0;
				if (snd_pcm_delay(pcm_, &delay) == 0 && delay <= (snd_pcm_sframes_t)idle_run) {
					delay_frames_ = 0;
					drained_to_ = r;
					ended_ms = now_ms();
				}
			}
			if (draining && pad_end && end_pad < tail_frames && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING) {
				// The stream has ended, on a device that is no card: silence after the last audio
				// carries it through what a sound server keeps and never counts as played (seen:
				// PulseAudio's plugin held the last 48 frames back, and its delay never came to 0).
				frames = whole_pauses(std::min(tail_frames - end_pad, (size_t)period_frames_));
				end_pad += frames;
				idle = true;
				fill_idle(chunk.data(), frames);
			} else if (draining && keeps_signal() && snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING && device_low() && (ended_ms == 0 || now_ms() - ended_ms < kKeepMs)) {
				// The stream has ended, before a receiver: silence behind it, so that the device still
				// runs when the next stream comes (close(), go_on_with_kept()).
				frames = period_frames_;
				idle = true;
				fill_idle(chunk.data(), frames);
				whisper(chunk.data(), frames);
			} else if (draining) {
				// The stream has ended: the device plays what it holds.
				snd_pcm_sframes_t delay = 0;
				const snd_pcm_sframes_t enough = (snd_pcm_sframes_t)idle_run - (pad_end ? (snd_pcm_sframes_t)(tail_frames / 4) : 0);
				if (snd_pcm_state(pcm_) != SND_PCM_STATE_RUNNING || snd_pcm_delay(pcm_, &delay) < 0 || delay <= enough) {
					delay_frames_ = 0;
					drained_to_ = r;
					if (ended_ms == 0) ended_ms = now_ms();
				} else {
					delay_frames_.store(std::max<int64_t>(0, (int64_t)delay - (int64_t)idle_run));
					// A device that says it runs and takes nothing for eight seconds hangs, as push()
					// says of a full ring; at the end of a stream nothing else would notice.
					if (drains.stalled(!paused_.load(), (uint64_t)INT64_MAX - (uint64_t)delay, now_ms(), 8000)) {
						fail("the device stopped taking audio (was it unplugged or switched off?)");
						break;
					}
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				continue;
			}
			if (!idle && !keep_alive) {
				// Our buffer is empty for the moment. As long as the device still holds more than
				// one piece, that is no trouble: wait for the decoder. A device that is not hardware
				// (a file, a plugin) has no clock that could run dry: wait for the decoder there too.
				snd_pcm_sframes_t delay = 0;
				if (!is_hardware_ ||
				    (snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING && snd_pcm_delay(pcm_, &delay) == 0 && delay > (snd_pcm_sframes_t)period_frames_)) {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
					continue;
				}
			}
			if (!idle) {
				// No audio although the stream is in full flow and the device is about to run dry (or a
				// paused DoP stream): silence keeps the device going, and a DAC in DSD mode.
				frames = whole_pauses(period_frames_);
				idle = true;
				fill_idle(chunk.data(), frames);
				if (hold_signal) whisper(chunk.data(), frames);
				starving = !keep_alive;
			}
		} else {
			ring_.read(r, chunk.data(), frames, transport_ == Transport::Pcm ? &volume_ : nullptr);
			to_device_order(chunk.data(), frames);
		}
		if (transport_ == Transport::Dop) stamp_markers(chunk.data(), frames);

		size_t done = 0, chunk_unstarted = 0;
		bool restart = false;
		// A cut may come in the middle of a write, but not in the middle of a pause burst.
		const size_t unit = idle ? pause_frames_ : 1;
		while (done < frames && !quit_.load() && !(discard_req_.load() && done % unit == 0)) {
			const bool prepared_before = snd_pcm_state(pcm_) == SND_PCM_STATE_PREPARED;
			snd_pcm_sframes_t n = snd_pcm_writei(pcm_, chunk.data() + done * stride_, frames - done);
			if (n > 0) accepted += (uint64_t)n;
			else if (n != -EAGAIN && ++refusals > 1) std::this_thread::sleep_for(std::chrono::milliseconds(5));     // (no faster than that, again and again)
			if (n > 0) refusals = 0;
			// As in push() (the last of a stream is written when nobody waits there any more); also over errors
			// that are got over again and again.
			if (takes.stalled(!paused_.load(), accepted, now_ms(), 8000)) {
				fail("the device stopped taking audio (was it unplugged or switched off?)");
				break;
			}
			if (n == -EAGAIN) {
				snd_pcm_wait(pcm_, 20);
				continue;
			}
			if (n < 0) {
				const int code = (int)n;
				// Some drivers say "underrun" when the device has gone, and only the attempt to
				// begin again says why it cannot: that is the reason to give.
				const int again = snd_pcm_recover(pcm_, code, 1);
				if (again < 0) {
					const bool gone = again == -ENODEV || again == -EBADFD || again == -ENOTTY || code == -ENODEV || code == -EBADFD;
					fail(gone ? "the device is gone (unplugged or switched off?)" : std::string("the device reported: ") + snd_strerror(again));
					break;
				}
				if (code == -EPIPE && !prepared_before && playing_audio) ++recovered_underruns_;
				playing_audio = false;
				if (prepared_before && (unstarted > 0 || chunk_unstarted > 0)) {
					restart = retry_start(code, idle ? 0 : done - chunk_unstarted);
					break;
				}
				continue;   // an underrun in the device: it is ready again, go on
			}
			// Only silence accepted by the device counts, including a partial
			// write before a cut or a failure.
			if (starving) starved_bytes_.fetch_add((size_t)n * stride_, std::memory_order_relaxed);
			done += (size_t)n;
			if (snd_pcm_state(pcm_) == SND_PCM_STATE_RUNNING) {
				if (!idle) playing_audio = true;
				unstarted = chunk_unstarted = 0;
				failed_starts = 0;
			} else chunk_unstarted += (size_t)n;
		}
		if (failed_.load()) break;
		if (restart) continue;
		takes.begin_again();      // (the next is written when there is something to write)
		if (!idle) unstarted += chunk_unstarted;
		// What the device was given counts, also when a cut came while it was being given (a
		// device may take a piece in parts: PulseAudio's plugin does): a soft stop fades from the
		// frame after the last one the device has. (Until 2026-12-06 such a part was not counted,
		// and the fade began with audio heard already: half a wave back, the sign turned over.)
		if (idle) {
			idle_run += done;
			if (done) real_run = 0;
		} else if (done) {
			idle_run = 0;
			ended_ms = 0;
			drains.begin_again();   // audio again: the end of a stream, when it comes, is watched afresh
			real_run = std::min<uint64_t>(real_run + done, buffer_frames_);
			rpos_.store(r + done * stride_, std::memory_order_release);
		}
		if (discard_req_.load()) continue;
		measure();
		last_fed_ms_.store(now_ms());
	}
}

std::string AlsaOutput::device_now(std::string* why) const { return alsa_device_now(device_, why); }

std::string alsa_mark_report(int card, unsigned device) {
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return "the card's controls cannot be opened";
	const StatusControl control = status_control(ctl, device);
	std::string out;
	if (!control.found && !control.has_eld) {
		snd_ctl_close(ctl);
		return out;   // no digital output that could carry them: nothing to say
	}
	if (control.found) out = "the channel status of this output is the control numbered " + std::to_string(control.numid);
	else out = "no control is certainly this output's channel status: Dolby and DTS are decoded here, never handed over";
	if (control.has_eld) {
		const std::vector<uint8_t> eld = eld_bytes(ctl, control.eld_numid);
		const std::string monitor = monitor_in_eld(eld.data(), eld.size());
		out += "; its ELD is the control numbered " + std::to_string(control.eld_numid) + (eld.empty() ? ", empty (nothing connected)" : monitor.empty() ? "" : ", which names " + monitor);
	}
	snd_ctl_close(ctl);
	return out;
}

std::string alsa_device_now(const std::string& id, std::string* why) {
	std::string card, monitor;
	if (!monitor_output(id, card, monitor)) return id;
	const int index = snd_card_get_index(card.c_str());
	snd_ctl_t* ctl = nullptr;
	if (index < 0 || snd_ctl_open(&ctl, ("hw:" + std::to_string(index)).c_str(), 0) < 0) {
		if (why) *why = "the sound card (" + card + ") whose output " + monitor + " is connected to is not there";
		return {};
	}
	const std::vector<MonitorPlace> places = monitors_of(ctl);
	snd_ctl_close(ctl);
	const int device = device_of_monitor(places, monitor);
	if (device >= 0) return "hw:CARD=" + card + ",DEV=" + std::to_string(device);
	if (why)
		*why = device == -2 ? "more than one output of this computer has a " + monitor + " connected, and by name they cannot be told apart: choose one of them anew"
		                    : monitor + " is not connected at the moment: it is switched off or in standby, or its cable is out. Nothing is played anywhere else instead";
	return {};
}

// The name of the device for people: the card's, and for an output known by what is connected
// to it, that too ("HDA NVidia, <the receiver>").
std::string AlsaOutput::name_for_people(snd_pcm_t* pcm, const std::string& device) const {
	std::string card, monitor;
	const std::string name = name_of(pcm, device);
	// A device that is no card: where it leads ("PulseAudio", a card through dmix).
	if (snd_pcm_type(pcm) != SND_PCM_TYPE_HW && !trust_plugins_) {
		const std::string led = way_of(pcm).words();
		if (!led.empty()) return led;
	}
	return monitor_output(device_, card, monitor) ? name + ", " + monitor : name;
}

void AlsaOutput::reserve_card() const {
	if (claim_.held()) return;
	std::string of_monitor, monitor;
	const int card = monitor_output(device_, of_monitor, monitor) ? snd_card_get_index(of_monitor.c_str()) : card_of(device_);
	claim_.ask(card, "Arietta", device_, now_ms());
}

namespace {

// The card's control `numid` as it stands: its range, its dB scale and its values, one a channel.
// False where it is no whole-number control with a scale.
bool read_card_volume(snd_ctl_t* ctl, unsigned numid, long& min, long& max, std::vector<unsigned>& tlv, std::vector<long>& values) {
	snd_ctl_elem_id_t* id;
	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_id_set_numid(id, numid);
	snd_ctl_elem_info_t* info;
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_info_set_id(info, id);
	if (snd_ctl_elem_info(ctl, info) < 0 || snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_INTEGER || !snd_ctl_elem_info_is_tlv_readable(info)) return false;
	snd_ctl_elem_info_get_id(info, id);
	min = snd_ctl_elem_info_get_min(info);
	max = snd_ctl_elem_info_get_max(info);
	tlv.assign(256, 0);
	if (snd_ctl_elem_tlv_read(ctl, id, tlv.data(), (unsigned)(tlv.size() * sizeof(unsigned))) < 0) return false;
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_value_set_id(value, id);
	if (snd_ctl_elem_read(ctl, value) < 0) return false;
	values.clear();
	const unsigned channels = std::min(snd_ctl_elem_info_get_count(info), 64u);
	for (unsigned c = 0; c < channels; ++c) values.push_back(snd_ctl_elem_value_get_integer(value, c));
	return !values.empty();
}

bool write_card_volume(snd_ctl_t* ctl, unsigned numid, const std::vector<long>& values) {
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_value_set_numid(value, numid);
	if (snd_ctl_elem_read(ctl, value) < 0) return false;
	for (size_t c = 0; c < values.size(); ++c) snd_ctl_elem_value_set_integer(value, (unsigned)c, values[c]);
	return snd_ctl_elem_write(ctl, value) >= 0;
}

// A card's own volume control (own_volume_control), its controls opened: null where there is none.
struct OwnFound {
	snd_ctl_t* ctl = nullptr;
	unsigned volume = 0, onoff = 0;
};
OwnFound own_volume_of(snd_pcm_t* pcm) {
	OwnFound found;
	int card = -1;
	unsigned device = 0;
	if (snd_pcm_type(pcm) != SND_PCM_TYPE_HW || !card_and_device(pcm, card, device)) return found;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), SND_CTL_NONBLOCK) < 0) return found;
	unsigned playback = 0;
	snd_pcm_info_t* info;
	snd_pcm_info_alloca(&info);
	for (int d = -1; snd_ctl_pcm_next_device(ctl, &d) == 0 && d >= 0;) {
		snd_pcm_info_set_device(info, (unsigned)d);
		snd_pcm_info_set_subdevice(info, 0);
		snd_pcm_info_set_stream(info, SND_PCM_STREAM_PLAYBACK);
		if (snd_ctl_pcm_info(ctl, info) == 0) ++playback;
	}
	std::vector<CardControl> controls;
	std::vector<unsigned> numids;
	snd_ctl_elem_list_t* list;
	snd_ctl_elem_list_alloca(&list);
	if (snd_ctl_elem_list(ctl, list) == 0) {
		const unsigned count = snd_ctl_elem_list_get_count(list);
		if (count > 0 && snd_ctl_elem_list_alloc_space(list, count) == 0 && snd_ctl_elem_list(ctl, list) == 0) {
			for (unsigned i = 0; i < snd_ctl_elem_list_get_used(list); ++i) {
				controls.push_back({snd_ctl_elem_list_get_name(list, i), snd_ctl_elem_list_get_interface(list, i) == SND_CTL_ELEM_IFACE_MIXER, snd_ctl_elem_list_get_index(list, i)});
				numids.push_back(snd_ctl_elem_list_get_numid(list, i));
			}
			snd_ctl_elem_list_free_space(list);
		}
	}
	const OwnVolume own = own_volume_control(controls, playback);
	if (own.volume < 0) {
		snd_ctl_close(ctl);
		return found;
	}
	found.ctl = ctl;
	found.volume = numids[(size_t)own.volume];
	if (own.onoff >= 0) found.onoff = numids[(size_t)own.onoff];
	return found;
}

}  // namespace

DeviceCaps AlsaOutput::capabilities() const {
	if (have_caps_ && !pcm_) {
		for (const StruckRate& r : struck_)
			if (now_ms() - r.when_ms >= refusal_lasts_ms_) caps_.rates.insert(std::upper_bound(caps_.rates.begin(), caps_.rates.end(), r.rate), r.rate);
		std::erase_if(struck_, [&](const StruckRate& r) { return now_ms() - r.when_ms >= refusal_lasts_ms_; });
	}
	if (have_caps_ || pcm_) return caps_;
	// Whoever asks this output what its device can do is about to play to it: the card is asked for now.
	const std::string device = device_now(nullptr);
	if (device.empty()) return {};      // what the output is known by is not connected: nothing known
	reserve_card();
	snd_pcm_t* pcm = nullptr;
	if (open_pcm(&pcm, device, claim_.held()) < 0) return {};   // busy or gone: nothing known
	DeviceCaps caps;
	caps.id = device_;
	caps.name = name_for_people(pcm, device);
	caps.hardware = snd_pcm_type(pcm) == SND_PCM_TYPE_HW;
	probe(pcm, caps);
	if (card_volume_dsd_ && (!caps.dsd_rates.empty() || allow_dop_)) {
		const OwnFound own = own_volume_of(pcm);
		if (own.ctl) {
			long min = 0, max = 0;
			std::vector<unsigned> tlv;
			std::vector<long> values;
			caps.dsd_volume = read_card_volume(own.ctl, own.volume, min, max, tlv, values) && !card_values_lowered(tlv, min, max, values, 0.5).empty();
			snd_ctl_close(own.ctl);
		}
	}
	snd_pcm_close(pcm);
	caps_ = caps;
	have_caps_ = true;
	return caps_;
}

OwnVolume own_volume_control(const std::vector<CardControl>& controls, unsigned playback_devices) {
	OwnVolume own;
	if (playback_devices != 1) return own;
	static const std::string kVolume = " Playback Volume", kSwitch = " Playback Switch";
	const auto ends = [](const std::string& s, const std::string& end) { return s.size() > end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0; };
	for (size_t i = 0; i < controls.size(); ++i)
		if (controls[i].mixer && ends(controls[i].name, kVolume)) {
			if (own.volume >= 0) return {};   // more than one: which is the device's is not certain
			own.volume = (int)i;
		}
	if (own.volume < 0) return own;
	const CardControl& v = controls[(size_t)own.volume];
	const std::string onoff = v.name.substr(0, v.name.size() - kVolume.size()) + kSwitch;
	for (size_t i = 0; i < controls.size(); ++i)
		if (controls[i].mixer && controls[i].name == onoff && controls[i].index == v.index) own.onoff = (int)i;
	return own;
}

std::vector<long> card_values_lowered(const std::vector<unsigned>& tlv_given, long min, long max, const std::vector<long>& found, double gain) {
	if (tlv_given.size() < 2 || max <= min || found.empty()) return {};
	std::vector<unsigned> tlv = tlv_given;      // alsa-lib's functions take it as not const
	unsigned* db = nullptr;
	if (snd_tlv_parse_dB_info(tlv.data(), (unsigned)(tlv.size() * sizeof(unsigned)), &db) <= 0 || !db) return {};
	const long change = gain > 0 ? std::lround(2000.0 * std::log10(std::min(gain, 1.0))) : 0;   // in hundredths of a dB
	std::vector<long> out;
	for (long v : found) {
		v = std::clamp(v, min, max);
		if (gain <= 0) {
			out.push_back(min);
			continue;
		}
		long now = 0;
		if (snd_tlv_convert_to_dB(db, min, max, v, &now) < 0) return {};
		if (now <= SND_CTL_TLV_DB_GAIN_MUTE) {
			out.push_back(v);                    // silent already
			continue;
		}
		const long target = now + change;
		long down = min, up = min, at_down = 0, at_up = 0;
		if (snd_tlv_convert_from_dB(db, min, max, target, &down, -1) < 0 || snd_tlv_convert_from_dB(db, min, max, target, &up, 1) < 0) return {};
		down = std::clamp(down, min, max);
		up = std::clamp(up, min, max);
		if (snd_tlv_convert_to_dB(db, min, max, down, &at_down) < 0 || snd_tlv_convert_to_dB(db, min, max, up, &at_up) < 0) return {};
		const long nearest = std::abs(at_up - target) < std::abs(target - at_down) ? up : down;
		out.push_back(std::clamp(nearest, min, v));
	}
	return out;
}

void AlsaOutput::find_own_volume(snd_pcm_t* pcm) {
	own_volume_numid_ = own_switch_numid_ = 0;
	if (card_ctl_) snd_ctl_close(card_ctl_);
	card_ctl_ = nullptr;
	const OwnFound found = own_volume_of(pcm);
	card_ctl_ = found.ctl;
	own_volume_numid_ = found.volume;
	own_switch_numid_ = found.onoff;
}

bool AlsaOutput::lower_card(double gain) {
	if (!card_volume_dsd_ || !card_ctl_ || own_volume_numid_ == 0) return false;
	long min = 0, max = 0;
	std::vector<unsigned> tlv;
	std::vector<long> now;
	if (!read_card_volume(card_ctl_, own_volume_numid_, min, max, tlv, now)) return false;
	// Changed meanwhile by somebody else (the desktop's mixer, alsamixer): lowered from there now,
	// and put back there.
	if (card_lowered_ && now != card_set_) card_lowered_ = false;
	if (!card_lowered_) card_found_ = now;
	const std::vector<long> set = card_values_lowered(tlv, min, max, card_found_, gain);
	if (set.size() != card_found_.size() || !write_card_volume(card_ctl_, own_volume_numid_, set)) return false;
	card_set_ = set;
	card_lowered_ = true;
	return true;
}

void AlsaOutput::put_card_back() {
	if (!card_lowered_) return;
	card_lowered_ = false;
	if (!card_ctl_ || own_volume_numid_ == 0) return;
	long min = 0, max = 0;
	std::vector<unsigned> tlv;
	std::vector<long> now;
	// Only where it is still as Arietta set it: a change somebody made meanwhile stays.
	if (read_card_volume(card_ctl_, own_volume_numid_, min, max, tlv, now) && now == card_set_) write_card_volume(card_ctl_, own_volume_numid_, card_found_);
}

// What the card's own control does now, in the facts (read only; nothing is set).
void AlsaOutput::read_own_volume(PathFacts& f) const {
	if (!card_ctl_ || own_volume_numid_ == 0) return;
	snd_ctl_elem_id_t* id;
	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_id_set_numid(id, own_volume_numid_);
	snd_ctl_elem_info_t* info;
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_info_set_id(info, id);
	if (snd_ctl_elem_info(card_ctl_, info) < 0 || snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_INTEGER) return;
	snd_ctl_elem_info_get_id(info, id);
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_value_set_id(value, id);
	if (snd_ctl_elem_read(card_ctl_, value) < 0) return;
	const unsigned channels = std::min(snd_ctl_elem_info_get_count(info), 64u);
	bool any = false, silent = false;
	double low = 1.0, high = 1.0;
	for (unsigned c = 0; c < channels; ++c) {
		long centi = 0;
		if (snd_ctl_convert_to_dB(card_ctl_, id, snd_ctl_elem_value_get_integer(value, c), &centi) < 0) return;   // no dB scale: nothing said
		if (centi <= -9999999) silent = true;   // the lowest step mutes
		const double g = centi <= -9999999 ? 0.0 : std::pow(10.0, (double)centi / 2000.0);
		low = any ? std::min(low, g) : g;
		high = any ? std::max(high, g) : g;
		any = true;
	}
	if (!any) return;
	bool off = silent && high == 0.0;
	if (own_switch_numid_ != 0) {
		snd_ctl_elem_value_t* sw;
		snd_ctl_elem_value_alloca(&sw);
		snd_ctl_elem_value_set_numid(sw, own_switch_numid_);
		if (snd_ctl_elem_read(card_ctl_, sw) >= 0 && !snd_ctl_elem_value_get_boolean(sw, 0)) off = true;
	}
	f.have_hardware_volume = true;
	f.hardware_volume_ours = card_lowered_;
	f.hardware_volume_min = low;
	f.hardware_volume_max = high;
	f.hardware_muted = off;
}

OutputPath AlsaOutput::path() const {
	PathFacts f;
	f.stream = fmt_;
	f.transport = transport_ == Transport::NativeDsd ? PathFacts::Transport::NativeDsd
	            : transport_ == Transport::Dop ? PathFacts::Transport::Dop
	            : transport_ == Transport::Coded ? PathFacts::Transport::Coded : PathFacts::Transport::Pcm;
	if (transport_ == Transport::Dop) {
		f.stream = AudioFormat{};
		f.stream.kind = SampleKind::PCM;
		f.stream.rate = device_rate_;
		f.stream.channels = fmt_.channels;
		f.stream.pcm = PcmFormat::S32;
		f.stream.bits = 24;
	}
	// The device runs at the stream's rate, in the format we set: ALSA converts nothing (kOpenMode).
	// On a card no software volume exists on the way; on a device that is no card, what lies
	// behind is named among what is not checked (way_unchecked_).
	f.dsd_layout = device_format_name_;
	f.graph_rate = f.stream.rate;
	f.have_target = true;
	f.target = device_name_;
	f.hardware = is_hardware_ || way_to_device_;
	f.no_mixer = is_hardware_;   // behind a sound server or dmix there is a sound device; what lies between is not checked
	f.have_device_format = true;
	f.device_is_dsd = transport_ == Transport::NativeDsd;
	f.device_format = device_format_name_;
	f.device_rate = f.stream.rate;
	f.device_channels = fmt_.channels;
	f.device_layout = device_layout_;
	f.device_bits = transport_ == Transport::NativeDsd ? 1 : pcm_format_bits((snd_pcm_format_t)device_format_);
	f.have_stream_volume = true;
	f.have_device_volume = true;
	if (transport_ == Transport::Pcm) {
		f.own_gain = volume_.gain();
		f.own_bits = volume_.working_bits();
		f.own_shaped = volume_.working_shaped();
		f.own_reduces = volume_.reducing();
	}
	f.unchecked = way_unchecked_;
	f.bluetooth = way_bluetooth_;
	read_own_volume(f);
	return describe_path(f, is_hardware_ ? fact(Phrase::Direct) : Fact());
}

int alsa_card_of(const std::string& device) { return card_of(device); }

void alsa_quiet() { quiet_alsa(); }

namespace {

bool definition_leads_to_pipewire(snd_config_t* top, snd_config_t* definition, int deep);

// A device by its name, or as it is described in place of one.
bool leads_to_pipewire(snd_config_t* top, const char* name, int deep) {
	snd_config_t* definition = nullptr;
	if (deep > 8 || snd_config_search_definition(top, "pcm", name, &definition) < 0) return false;
	const bool leads = definition_leads_to_pipewire(top, definition, deep + 1);
	snd_config_delete(definition);
	return leads;
}

bool definition_leads_to_pipewire(snd_config_t* top, snd_config_t* definition, int deep) {
	const char* text = nullptr;
	if (snd_config_get_string(definition, &text) >= 0) return text && leads_to_pipewire(top, text, deep);
	snd_config_t* part = nullptr;
	if (deep > 8 || snd_config_get_type(definition) != SND_CONFIG_TYPE_COMPOUND) return false;
	if (snd_config_search(definition, "type", &part) >= 0 && snd_config_get_string(part, &text) >= 0 && text && std::strcmp(text, "pipewire") == 0) return true;
	// What a plugin hands the sound on to: "slave.pcm" (a plug, softvol, a route), or a way out and
	// a way in of their own (asym).
	for (const char* behind : {"slave.pcm", "playback.pcm", "capture.pcm"})
		if (snd_config_search(definition, behind, &part) >= 0 && definition_leads_to_pipewire(top, part, deep + 1)) return true;
	return false;
}

}  // namespace

bool alsa_leads_to_pipewire(const std::string& device) {
	if (alsa_card_of(device) >= 0) return false;
	quiet_alsa();
	snd_config_t* top = nullptr;
	if (snd_config_update_ref(&top) < 0 || !top) return false;
	const bool leads = leads_to_pipewire(top, device.c_str(), 0);
	snd_config_unref(top);
	return leads;
}

int alsa_open(snd_pcm_t** pcm, const std::string& device, int mode, bool capture) {
	if (alsa_leads_to_pipewire(device) && !pipewire_is_there()) return -EHOSTDOWN;
	return snd_pcm_open(pcm, device.c_str(), capture ? SND_PCM_STREAM_CAPTURE : SND_PCM_STREAM_PLAYBACK, mode);
}

std::vector<DeviceCaps> list_alsa_outputs() {
	quiet_alsa();
	std::vector<DeviceCaps> out;
	for (int card = -1; snd_card_next(&card) == 0 && card >= 0;) {
		snd_ctl_t* ctl = nullptr;
		const std::string card_name = "hw:" + std::to_string(card);
		if (snd_ctl_open(&ctl, card_name.c_str(), 0) < 0) continue;
		snd_ctl_card_info_t* card_info;
		snd_ctl_card_info_alloca(&card_info);
		if (snd_ctl_card_info(ctl, card_info) < 0) {
			snd_ctl_close(ctl);
			continue;
		}
		// What is connected to each of a graphics card's outputs: such an output is known by that.
		const std::vector<MonitorPlace> places = monitors_of(ctl);
		for (int device = -1; snd_ctl_pcm_next_device(ctl, &device) == 0 && device >= 0;) {
			snd_pcm_info_t* info;
			snd_pcm_info_alloca(&info);
			snd_pcm_info_set_device(info, (unsigned)device);
			snd_pcm_info_set_subdevice(info, 0);
			snd_pcm_info_set_stream(info, SND_PCM_STREAM_PLAYBACK);
			if (snd_ctl_pcm_info(ctl, info) < 0) continue;   // no playback on this one
			DeviceCaps caps;
			// By the card's id rather than its number, which can change from one start to the next.
			caps.id = std::string("hw:CARD=") + snd_ctl_card_info_get_id(card_info) + ",DEV=" + std::to_string(device);
			caps.name = std::string(snd_ctl_card_info_get_name(card_info)) + ", " + snd_pcm_info_get_name(info);
			caps.hardware = true;
			snd_pcm_t* pcm = nullptr;
			if (snd_pcm_open(&pcm, caps.id.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) == 0) {
				probe(pcm, caps);
				snd_pcm_close(pcm);
			}
			for (const MonitorPlace& place : places)
				if (place.device == (unsigned)device && device_of_monitor(places, place.monitor) == device) {
					caps.id = monitor_output_id(snd_ctl_card_info_get_id(card_info), place.monitor);
					caps.name = std::string(snd_ctl_card_info_get_name(card_info)) + ", " + place.monitor;
				}
			out.push_back(std::move(caps));
		}
		snd_ctl_close(ctl);
	}
	return out;
}

std::string monitor_output_id(const std::string& card, const std::string& monitor) { return "monitor:CARD=" + card + ",NAME=" + monitor; }

AlsaWay read_alsa_way(const std::string& dump) {
	AlsaWay way;
	// Each plugin's description begins with a line of its own words ("Direct Stream Mixing PCM",
	// "Hardware PCM card 1 'X' device 0 subdevice 0", a plugin's name such as "ALSA <-> PulseAudio
	// PCM I/O Plugin"); what lies behind follows, after "Slave: " or on a line of its own, and a
	// plug writes it on its own line ("Plug PCM: Null PCM"). Setups are indented; a plugin's own
	// facts are "key: value".
	std::istringstream in(dump);
	std::string line;
	bool first = true;
	while (std::getline(in, line)) {
		while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) line.pop_back();
		if (line.empty() || line[0] == ' ' || line[0] == '\t') continue;
		bool behind = first;
		first = false;
		for (bool again = true; again;) {
			again = false;
			for (const char* prefix : {"Slave: ", "Plug PCM: "})
				if (line.rfind(prefix, 0) == 0) {
					if (prefix[0] == 'P') way.chain.push_back("Plug PCM");
					line = line.substr(std::strlen(prefix));
					behind = again = true;
				}
		}
		if (line.empty() || line == "Its setup is:") continue;
		if (behind || (line.find("PCM") != std::string::npos && line.find(": ") == std::string::npos)) way.chain.push_back(line);
	}
	for (const std::string& title : way.chain) {
		std::string low = title;
		for (char& c : low) c = (char)std::tolower((unsigned char)c);
		const auto has = [&](const char* w) { return low.find(w) != std::string::npos; };
		int card = -1;
		unsigned device = 0;
		char name[128] = "";
		if (std::sscanf(title.c_str(), "Hardware PCM card %d '%127[^']' device %u", &card, name, &device) == 3 ||
		    std::sscanf(title.c_str(), "Hardware PCM card %d '' device %u", &card, &device) == 2) {
			way.card = card;
			way.device = device;
			way.card_name = name;
		} else if (has("pulseaudio")) {
			way.server = "PulseAudio";
		} else if (has("pipewire")) {
			way.server = "PipeWire";
		} else if (has("jack")) {
			way.server = "JACK";
		} else if (has("bluealsa") || has("bluetooth")) {
			way.server = "Bluetooth (BlueALSA)";
			way.bluetooth = true;
		} else if (has("direct stream mixing")) {
			way.mixes = true;
		} else if (has("soft volume")) {
			way.unchecked.push_back(fact(Phrase::AlsaSoftVolume));
		} else if (!(has("hardware pcm") || has("plug pcm") || has("hooks pcm") || has("null pcm") || has("file pcm") || has("copy conversion") ||
		             has("direct stream sharing") || has("mmap emulation"))) {
			// Anything else may change the samples (a rate, a route, an equaliser), and of a
			// plugin nobody here knows nothing can be said.
			way.unchecked.push_back(fact(Phrase::AlsaPlugin, {}, {title}));
		}
	}
	if (!way.server.empty())
		way.unchecked.insert(way.unchecked.begin(), fact(Phrase::SoundServer, {}, {way.server}));
	else if (way.mixes)
		way.unchecked.insert(way.unchecked.begin(), fact(Phrase::AlsaMixer));
	return way;
}

std::string AlsaWay::words() const {
	if (!server.empty()) return server;
	if (mixes) return (card_name.empty() ? std::string("a sound card") : card_name) + " through ALSA's mixer (dmix)";
	return {};
}

AlsaWay alsa_way_of(const std::string& device, std::string* why) {
	quiet_alsa();
	snd_pcm_t* pcm = nullptr;
	const int err = alsa_open(&pcm, device, kOpenMode);
	if (err < 0) {
		if (why) *why = open_error(err, device);
		return {};
	}
	AlsaWay way = way_of(pcm);
	snd_pcm_close(pcm);
	return way;
}

DeviceCaps alsa_default_output(std::string* why) {
	quiet_alsa();
	DeviceCaps caps;
	caps.id = "default";
	caps.is_default = true;
	snd_pcm_t* pcm = nullptr;
	const int err = alsa_open(&pcm, "default", kOpenMode);
	if (err < 0) {
		if (why) *why = "ALSA's default device: " + open_error(err, "default");
		caps.name = "ALSA's default device";
		return caps;
	}
	const AlsaWay way = way_of(pcm);
	// A sound device lies behind a sound server or ALSA's mixer: what lies between is said where the path is.
	caps.hardware = snd_pcm_type(pcm) == SND_PCM_TYPE_HW || !way.server.empty() || way.mixes || way.card >= 0;
	caps.name = way.words();
	if (caps.name.empty()) caps.name = way.card >= 0 && !way.card_name.empty() ? way.card_name : name_of(pcm, "ALSA's default device");
	caps.device_id = identity_of(pcm);
	probe(pcm, caps);
	snd_pcm_close(pcm);
	return caps;
}

bool monitor_output(const std::string& id, std::string& card, std::string& monitor) {
	static const std::string head = "monitor:CARD=";
	if (id.rfind(head, 0) != 0) return false;
	const size_t name = id.find(",NAME=", head.size());
	if (name == std::string::npos) return false;
	card = id.substr(head.size(), name - head.size());
	monitor = id.substr(name + 6);
	return !card.empty() && !monitor.empty();
}

int device_of_monitor(const std::vector<MonitorPlace>& places, const std::string& monitor) {
	int found = -1;
	if (monitor.empty()) return found;
	for (const MonitorPlace& place : places)
		if (place.monitor == monitor) found = found == -1 ? (int)place.device : -2;
	return found;
}

std::string followed_output_id(const std::string& id, const std::string& kept_name, const std::string& card_name, const std::vector<MonitorPlace>& places) {
	// Only a card's device by its number, and only a device that says what is connected to it.
	static const std::string head = "hw:CARD=";
	const size_t dev = id.find(",DEV=");
	if (id.rfind(head, 0) != 0 || dev == std::string::npos) return id;
	const std::string card = id.substr(head.size(), dev - head.size());
	const std::string number = id.substr(dev + 5);
	if (card.empty() || number.empty() || number.size() > 4 || number.find_first_not_of("0123456789") != std::string::npos) return id;
	const unsigned device = (unsigned)std::stoul(number);
	if (std::none_of(places.begin(), places.end(), [&](const MonitorPlace& place) { return place.device == device; })) return id;
	// What the device was called when it was chosen: the card's name, a comma, and either the
	// device's own name ("HDMI 1": nothing was connected) or that of what was connected.
	const std::string prefix = card_name + ", ";
	if (card_name.empty() || kept_name.rfind(prefix, 0) != 0) return id;
	const std::string kept = kept_name.substr(prefix.size());
	const bool own = kept.rfind("HDMI ", 0) == 0 && kept.size() > 5 && kept.find_first_not_of("0123456789", 5) == std::string::npos;
	if (kept.empty() || own) return id;
	// Two with that name connected cannot be told apart: the number is all there is.
	if (device_of_monitor(places, kept) == -2) return id;
	// Connected to the same device, to another by now, or to none at the moment: it is what was chosen.
	return monitor_output_id(card, kept);
}

std::string alsa_output_id_now(const std::string& id, const std::string& kept_name) {
	quiet_alsa();
	const int card = card_of(id);
	snd_ctl_t* ctl = nullptr;
	if (card < 0 || snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return id;
	snd_ctl_card_info_t* card_info;
	snd_ctl_card_info_alloca(&card_info);
	const std::string card_name = snd_ctl_card_info(ctl, card_info) == 0 ? snd_ctl_card_info_get_name(card_info) : "";
	const std::vector<MonitorPlace> places = monitors_of(ctl);
	snd_ctl_close(ctl);
	return followed_output_id(id, kept_name, card_name, places);
}

}  // namespace arietta
