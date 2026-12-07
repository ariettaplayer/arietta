// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// What ALSA and the kernel say of a device, for a report about an output (output_report.h).
// Nothing here plays or sets anything: the device is opened only to ask what it takes, a device
// in use is left alone (the kernel's own files say what it runs at and for whom), the card's
// description in the use-case files is read without switching a verb on.
#include "engine/alsa_output.h"

#include <alsa/asoundlib.h>
#include <alsa/use-case.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace arietta {

namespace {

void swallow(const char*, int, const char*, int, const char*, ...) {}

std::string text_of(const std::string& path) {
	std::ifstream in(path);
	if (!in) return {};
	std::ostringstream all;
	all << in.rdbuf();
	return all.str();
}

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
	return s;
}

// A file of the kernel's, indented, with the lines left out that begin with one of `leave_out`
// (moments and counters that say nothing about the device, and ids unique to one device).
std::string kernel_file(const std::string& path, const std::string& indent, std::initializer_list<const char*> leave_out = {}, size_t most_lines = 400) {
	std::istringstream in(text_of(path));
	std::string out, line;
	size_t lines = 0;
	while (std::getline(in, line) && lines < most_lines) {
		bool left = false;
		for (const char* l : leave_out) left = left || line.rfind(l, 0) == 0;
		if (left) continue;
		out += indent + line + "\n";
		++lines;
	}
	return out;
}

std::string process_name(int pid) {
	if (pid <= 0) return {};
	return trimmed(text_of("/proc/" + std::to_string(pid) + "/comm"));
}

// The card and device a name of an ALSA device means: "hw:CARD=Audio,DEV=0", "hw:1,0",
// "plughw:Audio", "front:CARD=X,DEV=0". False for what names no card (plugins, files).
bool card_and_device_of(const std::string& name, int& card, int& device) {
	const size_t colon = name.find(':');
	if (colon == std::string::npos) return false;
	const std::string kind = name.substr(0, colon);
	static const char* const direct[] = {"hw", "plughw", "sysdefault", "front", "iec958", "hdmi", "surround40", "surround51", "surround71"};
	if (std::none_of(std::begin(direct), std::end(direct), [&](const char* k) { return kind == k; })) return false;
	std::vector<std::string> parts;
	std::string rest = name.substr(colon + 1), part;
	std::istringstream in(rest);
	while (std::getline(in, part, ',')) parts.push_back(part);
	std::string card_text, device_text = "0";
	for (size_t i = 0; i < parts.size(); ++i) {
		const std::string& p = parts[i];
		if (p.rfind("CARD=", 0) == 0) card_text = p.substr(5);
		else if (p.rfind("DEV=", 0) == 0) device_text = p.substr(4);
		else if (p.find('=') == std::string::npos) (i == 0 ? card_text : device_text) = p;
	}
	if (card_text.empty()) return false;
	card = snd_card_get_index(card_text.c_str());
	device = std::atoi(device_text.c_str());
	return card >= 0;
}

std::string card_part(int card) {
	std::string out;
	snd_ctl_t* ctl = nullptr;
	if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) return "  The card's controls cannot be opened.\n";
	snd_ctl_card_info_t* info;
	snd_ctl_card_info_alloca(&info);
	if (snd_ctl_card_info(ctl, info) == 0) {
		out += "  Card " + std::to_string(card) + " \"" + snd_ctl_card_info_get_id(info) + "\": " + snd_ctl_card_info_get_name(info) + "\n";
		out += std::string("    driver ") + snd_ctl_card_info_get_driver(info) + "; mixer \"" + snd_ctl_card_info_get_mixername(info) + "\"; components \"" +
		       snd_ctl_card_info_get_components(info) + "\"\n";
		out += std::string("    long name: ") + snd_ctl_card_info_get_longname(info) + "\n";
	}
	const std::string dir = "/proc/asound/card" + std::to_string(card);
	if (const std::string usb = trimmed(text_of(dir + "/usbid")); !usb.empty()) out += "    USB id " + usb + "\n";
	// A graphics card's or a computer's own sound chips: who made them (the first lines of each
	// codec's description; the rest is long and about the chip's insides).
	std::error_code ec;
	std::vector<std::string> codecs, elds;
	for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
		const std::string name = entry.path().filename().string();
		if (name.rfind("codec#", 0) == 0) codecs.push_back(entry.path().string());
		else if (name.rfind("eld#", 0) == 0) elds.push_back(entry.path().string());
	}
	std::sort(codecs.begin(), codecs.end());
	std::sort(elds.begin(), elds.end());
	for (const std::string& c : codecs) {
		std::istringstream in(text_of(c));
		std::string line, head;
		for (int i = 0; i < 6 && std::getline(in, line); ++i)
			if (line.rfind("Codec:", 0) == 0 || line.rfind("Vendor Id:", 0) == 0 || line.rfind("Subsystem Id:", 0) == 0 || line.rfind("Revision Id:", 0) == 0)
				head += (head.empty() ? "" : "; ") + line;
		if (!head.empty()) out += "    " + std::filesystem::path(c).filename().string() + ": " + head + "\n";
	}
	// What is connected to each output that says so (HDMI, DisplayPort), as the kernel reads it.
	for (const std::string& e : elds) {
		const std::string text = text_of(e);
		if (text.find("monitor_present\t\t1") == std::string::npos) continue;
		out += "    " + std::filesystem::path(e).filename().string() + " (something connected):\n";
		out += kernel_file(e, "      ", {"port_id", "codec_pin_nid", "codec_dev_id", "codec_cvt_nid"});
	}
	// Every control of the card: which one is whose is what decides where the "data" mark goes.
	snd_ctl_elem_list_t* list;
	snd_ctl_elem_list_alloca(&list);
	if (snd_ctl_elem_list(ctl, list) == 0) {
		const unsigned count = snd_ctl_elem_list_get_count(list);
		if (count > 0 && snd_ctl_elem_list_alloc_space(list, count) == 0 && snd_ctl_elem_list(ctl, list) == 0) {
			out += "    Controls (number, interface, name, index, device):\n";
			for (unsigned i = 0; i < snd_ctl_elem_list_get_used(list) && i < 400; ++i) {
				const unsigned numid = snd_ctl_elem_list_get_numid(list, i);
				std::string line = "      " + std::to_string(numid) + "  " + snd_ctl_elem_iface_name(snd_ctl_elem_list_get_interface(list, i)) + "  \"" +
				                   snd_ctl_elem_list_get_name(list, i) + "\"  " + std::to_string(snd_ctl_elem_list_get_index(list, i)) + "  " +
				                   std::to_string(snd_ctl_elem_list_get_device(list, i));
				// The channel status as it is set now: its first four bytes.
				if (std::strstr(snd_ctl_elem_list_get_name(list, i), "IEC958") && std::strstr(snd_ctl_elem_list_get_name(list, i), "Default")) {
					snd_ctl_elem_value_t* value;
					snd_ctl_elem_value_alloca(&value);
					snd_ctl_elem_value_set_numid(value, numid);
					snd_aes_iec958_t status{};
					if (snd_ctl_elem_read(ctl, value) == 0) {
						snd_ctl_elem_value_get_iec958(value, &status);
						char buf[64];
						std::snprintf(buf, sizeof buf, "  = AES0 0x%02x AES1 0x%02x AES2 0x%02x AES3 0x%02x", status.status[0], status.status[1], status.status[2], status.status[3]);
						line += buf;
					}
				}
				out += line + "\n";
			}
			if (snd_ctl_elem_list_get_used(list) > 400) out += "      (and more)\n";
		}
		snd_ctl_elem_list_free_space(list);
	}
	snd_ctl_close(ctl);
	// The card's description in the use-case files (alsa-ucm-conf), by which PipeWire decides how
	// to offer it: each verb's devices with their PCM and channels.
	snd_use_case_mgr_t* ucm = nullptr;
	if (snd_use_case_mgr_open(&ucm, ("-<<<SplitPCM=1>>>hw:" + std::to_string(card)).c_str()) == 0 && ucm) {
		std::string described;
		const char** verbs = nullptr;
		const int n_verbs = snd_use_case_get_list(ucm, "_verbs", &verbs);
		for (int v = 0; v + 1 < n_verbs; v += 2) {
			if (!verbs[v]) continue;
			described += std::string("      verb \"") + verbs[v] + "\"\n";
			const char** devices = nullptr;
			const int n_devices = snd_use_case_get_list(ucm, (std::string("_devices/") + verbs[v]).c_str(), &devices);
			for (int d = 0; d + 1 < n_devices; d += 2) {
				if (!devices[d]) continue;
				std::string line = std::string("        device \"") + devices[d] + "\"";
				for (const char* key : {"PlaybackPCM", "PlaybackChannels", "PlaybackChannel0", "PlaybackChannel1", "PlaybackChannel2", "PlaybackChannel3",
				                        "CapturePCM", "CaptureChannels"}) {
					const char* value = nullptr;
					if (snd_use_case_get(ucm, (std::string("=") + key + "/" + devices[d] + "/" + verbs[v]).c_str(), &value) == 0 && value) {
						line += std::string(" ") + key + "=" + value;
						std::free(const_cast<char*>(value));
					}
				}
				described += line + "\n";
			}
			if (n_devices > 0) snd_use_case_free_list(devices, n_devices);
		}
		if (n_verbs > 0) snd_use_case_free_list(verbs, n_verbs);
		snd_use_case_mgr_close(ucm);
		out += described.empty() ? "    The use-case files describe this card with no verbs.\n" : "    As the use-case files describe the card:\n" + described;
	} else {
		out += "    The use-case files do not describe this card.\n";
	}
	return out;
}

const char* chmap_type_name(int type) {
	switch (type) {
		case SND_CHMAP_TYPE_FIXED: return "fixed";
		case SND_CHMAP_TYPE_VAR: return "any order";
		case SND_CHMAP_TYPE_PAIRED: return "in pairs";
		default: return "none";
	}
}

// What an open device takes: every format, the channels and rates, the sizes of its buffer.
std::string abilities_part(snd_pcm_t* pcm) {
	std::string out;
	snd_pcm_hw_params_t* hw;
	snd_pcm_hw_params_alloca(&hw);
	if (snd_pcm_hw_params_any(pcm, hw) < 0) return "    It does not say what it takes.\n";
	snd_pcm_hw_params_set_rate_resample(pcm, hw, 0);
	std::string formats;
	for (int f = 0; f <= SND_PCM_FORMAT_LAST; ++f)
		if (snd_pcm_format_name((snd_pcm_format_t)f) && snd_pcm_hw_params_test_format(pcm, hw, (snd_pcm_format_t)f) == 0)
			formats += (formats.empty() ? "" : ", ") + std::string(snd_pcm_format_name((snd_pcm_format_t)f));
	out += "    Formats: " + (formats.empty() ? std::string("none") : formats) + "\n";
	std::string access;
	for (snd_pcm_access_t a : {SND_PCM_ACCESS_MMAP_INTERLEAVED, SND_PCM_ACCESS_MMAP_NONINTERLEAVED, SND_PCM_ACCESS_RW_INTERLEAVED, SND_PCM_ACCESS_RW_NONINTERLEAVED})
		if (snd_pcm_hw_params_test_access(pcm, hw, a) == 0) access += (access.empty() ? "" : ", ") + std::string(snd_pcm_access_name(a));
	out += "    Access: " + access + "\n";
	unsigned cmin = 0, cmax = 0, rmin = 0, rmax = 0;
	int dir = 0;
	snd_pcm_hw_params_get_channels_min(hw, &cmin);
	snd_pcm_hw_params_get_channels_max(hw, &cmax);
	snd_pcm_hw_params_get_rate_min(hw, &rmin, &dir);
	snd_pcm_hw_params_get_rate_max(hw, &rmax, &dir);
	out += "    Channels " + std::to_string(cmin) + " to " + std::to_string(cmax) + "; rates " + std::to_string(rmin) + " to " + std::to_string(rmax) + " Hz";
	std::string usual;
	for (unsigned r : {8000u, 11025u, 16000u, 22050u, 32000u, 44100u, 48000u, 64000u, 88200u, 96000u, 176400u, 192000u, 352800u, 384000u, 705600u, 768000u, 1411200u, 1536000u})
		if (r >= rmin && r <= rmax && snd_pcm_hw_params_test_rate(pcm, hw, r, 0) == 0) usual += (usual.empty() ? "" : " ") + std::to_string(r);
	out += "; of the usual ones: " + (usual.empty() ? std::string("none") : usual) + "\n";
	snd_pcm_uframes_t pmin = 0, pmax = 0, bmin = 0, bmax = 0;
	snd_pcm_hw_params_get_period_size_min(hw, &pmin, &dir);
	snd_pcm_hw_params_get_period_size_max(hw, &pmax, &dir);
	snd_pcm_hw_params_get_buffer_size_min(hw, &bmin);
	snd_pcm_hw_params_get_buffer_size_max(hw, &bmax);
	out += "    Period " + std::to_string(pmin) + " to " + std::to_string(pmax) + " frames; buffer " + std::to_string(bmin) + " to " + std::to_string(bmax) + " frames\n";
	out += std::string("    Can pause: ") + (snd_pcm_hw_params_can_pause(hw) ? "yes" : "no") + "; can resume: " + (snd_pcm_hw_params_can_resume(hw) ? "yes" : "no") + "\n";
	if (snd_pcm_chmap_query_t** maps = snd_pcm_query_chmaps(pcm)) {
		out += "    Channel maps it offers:\n";
		for (snd_pcm_chmap_query_t** m = maps; *m; ++m) {
			char buf[256];
			if (snd_pcm_chmap_print(&(*m)->map, sizeof buf, buf) < 0) continue;
			out += std::string("      ") + chmap_type_name((*m)->type) + ": " + buf + "\n";
		}
		snd_pcm_free_chmaps(maps);
	} else {
		out += "    It offers no channel maps.\n";
	}
	return out;
}

}  // namespace

std::string alsa_report(const std::string& id) {
	snd_lib_error_set_handler(swallow);
	std::string out = "ALSA " + std::string(snd_asoundlib_version()) + ", device " + id + "\n";
	std::string why;
	const std::string device = alsa_device_now(id, &why);
	if (device.empty()) return out + "  " + why + "\n";
	if (device != id) out += "  which is " + device + " at the moment\n";
	int card = -1, number = 0;
	bool of_card = card_and_device_of(device, card, number);

	// The device: what the kernel shows of it (also while somebody else has it open), then what
	// it says it takes when asked.
	if (of_card) {
		const std::string pcm_dir = "/proc/asound/card" + std::to_string(card) + "/pcm" + std::to_string(number) + "p";
		out += "  The device as the kernel shows it:\n" + kernel_file(pcm_dir + "/info", "    ");
		const std::string status = text_of(pcm_dir + "/sub0/status");
		if (status.find("closed") != std::string::npos) {
			out += "    now: not in use\n";
		} else {
			std::istringstream in(status);
			std::string line;
			while (std::getline(in, line)) {
				if (line.rfind("state:", 0) == 0) out += "    now: " + line + "\n";
				else if (line.rfind("owner_pid", 0) == 0) {
					const int pid = std::atoi(line.substr(line.find(':') + 1).c_str());
					out += "    in use by " + (process_name(pid).empty() ? std::string("a program") : process_name(pid)) + "\n";
				}
			}
			out += "    set to:\n" + kernel_file(pcm_dir + "/sub0/hw_params", "      ");
		}
		// A USB device's own description of its ways in (formats, rates, channel names per setting).
		const std::string stream = "/proc/asound/card" + std::to_string(card) + "/stream" + std::to_string(number);
		if (std::filesystem::exists(stream)) out += "  As the USB device describes itself:\n" + kernel_file(stream, "    ");
	}
	snd_pcm_t* pcm = nullptr;
	// Opened as the output opens it: with ALSA's conversions off, so that a device that is no card
	// says what lies behind it takes (alsa_output.cpp, kOpenMode).
	const int err = snd_pcm_open(&pcm, device.c_str(), SND_PCM_STREAM_PLAYBACK,
	                             SND_PCM_NONBLOCK | SND_PCM_NO_AUTO_RESAMPLE | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_FORMAT);
	if (err == 0) {
		if (!of_card) {
			// Where ALSA's plugins lead, as each says of itself, and the card at the end of it.
			snd_output_t* dump = nullptr;
			if (snd_output_buffer_open(&dump) == 0) {
				snd_pcm_dump(pcm, dump);
				char* text = nullptr;
				const size_t size = snd_output_buffer_string(dump, &text);
				const AlsaWay way = read_alsa_way(std::string(text ? text : "", text ? size : 0));
				snd_output_close(dump);
				out += "  The way through ALSA's plugins:";
				for (size_t i = 0; i < way.chain.size(); ++i) out += (i ? " -> " : " ") + way.chain[i];
				out += way.chain.empty() ? " nothing it says\n" : "\n";
				for (const std::string& u : way.unchecked) out += "    not seen from here: " + u + "\n";
				if (way.card >= 0) {
					card = way.card;
					number = (int)way.device;
					of_card = true;
					const std::string pcm_dir = "/proc/asound/card" + std::to_string(card) + "/pcm" + std::to_string(number) + "p";
					out += "  The card's device at the end of it, as the kernel shows it:\n" + kernel_file(pcm_dir + "/info", "    ");
					if (text_of(pcm_dir + "/sub0/status").find("closed") == std::string::npos) out += "    set to:\n" + kernel_file(pcm_dir + "/sub0/hw_params", "      ");
				}
			}
		}
		out += "  What it takes, asked by Arietta:\n" + abilities_part(pcm);
		snd_pcm_close(pcm);
	} else {
		out += std::string("  It could not be opened to ask what it takes: ") + snd_strerror(err) + (err == -EBUSY ? " (another program, or the sound system, has it)" : "") + "\n";
	}
	if (of_card) {
		if (const std::string mark = alsa_mark_report(card, (unsigned)number); !mark.empty()) out += "  For Dolby and DTS: " + mark + "\n";
		out += card_part(card);
	}
	return out;
}

std::string alsa_kernel_device(const std::string& id) {
	const std::string device = alsa_device_now(id);
	int card = -1, number = 0;
	if (device.empty()) return {};
	if (!card_and_device_of(device, card, number)) {
		// A device that is no card may end at one (ALSA's mixer, dmix, in front of it).
		const AlsaWay way = alsa_way_of(device);
		if (way.card < 0) return {};
		card = way.card;
		number = (int)way.device;
	}
	return "hw:" + std::to_string(card) + "," + std::to_string(number);
}

std::string alsa_params_now(const std::string& device) {
	int card = -1, number = 0;
	if (!card_and_device_of(device, card, number)) return {};
	return text_of("/proc/asound/card" + std::to_string(card) + "/pcm" + std::to_string(number) + "p/sub0/hw_params");
}

}  // namespace arietta
