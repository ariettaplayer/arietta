// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A sound device for the tests that misbehaves on purpose: an ALSA plugin of our own
// (libasound_module_pcm_arietta_fake.so), loaded by a configuration the test writes
// (tests/fake_alsa_device.h). It has a clock of its own, as a card does, and takes from what it
// is given at that pace; what it "plays" can be written to a file. What it can be made to do,
// each a line of its configuration:
//   rates [ 44100 48000 ]          the rates it lists (default: 44.1 to 192 kHz)
//   formats [ S16_LE S32_LE ]      the sample formats it lists (DSD ones too)
//   channels [ 2 6 ]               the channel counts it lists
//   chmaps [ "FL,FR" "FL,FR,FC,LFE,SL,SR" ]   what it calls its channels (fixed), one per count
//   refuse_rates [ 96000 ]         rates it lists and then refuses when they are set
//   refuse_as "ENXIO"              with this error (default EINVAL; ENXIO is a USB interface's
//                                  "clock not valid", EBUSY a rate held by its other direction)
//   actual_rate 48000              the rate its clock really runs at, whatever was set
//   clock 1.05                     its clock that much fast (or slow)
//   hold_write "/tmp/write"        hold the first transfer until this file is removed
//   hold_empty "/tmp/empty"        on first running dry, make this file and wait for its removal
//   xrun_every_write true          every write says "broken pipe", and it can be made ready again each time
//   refuse_after_frames 12000      writes fail with EIO after this many frames
//   xrun_after 0.2                 one recoverable underrun after so many seconds of playing
//   vanish_after 0.5               gone after so many seconds of playing, as if unplugged
//   vanish_as "xrun"               how it goes: "disconnect" (the default; the kernel's way for a
//                                  USB device: every call then says "no such device") or "xrun"
//                                  (an underrun first, and only the attempt to begin again fails)
//   gone_file "/tmp/gone"          made when it goes; while it is there the device cannot be
//                                  opened (an unplugged card is not there to be opened again)
//   pause false                    it cannot pause
//   stall_after 0.5                after so many seconds of playing its position stops moving,
//                                  while it goes on saying it runs (a card whose clock stopped)
//   fail_first_start true          the first start says "broken pipe" (a USB device whose
//                                  feedback is not running yet)
//   fail_every_start true          every start says "broken pipe" (one whose feedback never runs)
//   steps_ms 10                    its position moves in steps of so many milliseconds (devices
//                                  that report it by the packet or the period: USB in 1 ms,
//                                  Bluetooth and some others in whole periods)
//   most_buffer_bytes 19200        it takes no larger buffer than that
//   least_buffer_bytes 576000      it takes no smaller buffer than that (a dmix configured with a long
//                                  one: 1.5 s of 32-bit stereo at 48 kHz)
//   record "/tmp/file.raw"         what it plays, as bytes, in the order played
//   starts "/tmp/starts"           a line added to that file each time it is started (a device
//                                  stopped and started again: a receiver behind it loses the
//                                  signal meanwhile)
//   listen "/tmp/file.raw"         makes it a capture device that hears what a playing twin
//                                  records into that file (a card's loopback, or a cable from
//                                  its output to its input): from where the file stood when it
//                                  was set up, at its own clock's pace and never ahead of what
//                                  was played, the bytes as they are (give both the same
//                                  formats and channels)
//   calls_itself "Direct Stream Mixing PCM"   what it says it is when asked (snd_pcm_dump), to
//                                  stand in for ALSA's mixer or a sound server's plugin
// Never a device anybody listens to: it makes no sound and reaches none.
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct Fake {
	snd_pcm_ioplug_t io{};
	snd_pcm_ioplug_callback_t callbacks{};
	// What it was told to be.
	std::vector<unsigned> rates{44100, 48000, 88200, 96000, 176400, 192000};
	std::vector<unsigned> formats{SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S32_LE};
	std::vector<unsigned> channels{2};
	std::vector<snd_pcm_chmap_t*> chmaps;
	std::vector<unsigned> refuse;
	int refuse_as = EINVAL;
	double stall_after = -1;
	double steps_ms = 0;
	double most_buffer_bytes = 16 << 20;  // and the largest
	double least_buffer_bytes = 256;   // the smallest buffer it takes (a dmix configured with a long one)
	bool fail_first_start = false;
	bool xrun_every_write = false;
	bool fail_every_start = false;
	unsigned actual_rate = 0;
	double clock = 1.0;
	double vanish_after = -1;
	double xrun_after = -1;
	long refuse_after_frames = -1;
	bool vanish_as_xrun = false;
	std::string record, gone_file, listen, starts, hold_empty, hold_write;
	std::string calls_itself = "Arietta stand-in device";
	// What it is doing.
	int timer = -1;
	FILE* out = nullptr;
	int in = -1;                   // the file listened to
	bool listening = false;        // set up once: what it hears goes on from there
	off_t heard_from = 0;          // the file's byte that is frame 0 since it was prepared
	std::vector<uint8_t> ring;     // the buffer: what was given and not played yet
	size_t frame = 0;              // bytes a frame
	double fps = 0;                // frames its clock takes a second
	bool running = false;
	Clock::time_point since;       // when it last began to run
	snd_pcm_uframes_t base = 0;    // where it was then
	snd_pcm_uframes_t played = 0;  // how far it has played since it was prepared
	double ran = 0;                // seconds it has run in all, for vanish_after
	bool gone = false;
	const snd_pcm_chmap_t* chmap_now = nullptr;

	void go() {
		gone = true;
		running = false;
		arm(false);
		if (!gone_file.empty())
			if (FILE* mark = std::fopen(gone_file.c_str(), "w")) std::fclose(mark);
	}

	~Fake() {
		for (snd_pcm_chmap_t* m : chmaps) std::free(m);
		if (timer >= 0) ::close(timer);
		if (out) std::fclose(out);
		if (in >= 0) ::close(in);
	}

	bool capture() const { return io.stream == SND_PCM_STREAM_CAPTURE; }

	// Frames of the file listened to that are there beyond heard_from.
	snd_pcm_uframes_t can_hear() const {
		struct stat st{};
		if (in < 0 || frame == 0 || fstat(in, &st) != 0 || st.st_size <= heard_from) return 0;
		return snd_pcm_uframes_t((st.st_size - heard_from) / off_t(frame));
	}

	void arm(bool on) {
		itimerspec t{};
		if (on && fps > 0) {
			const double every = std::max(0.001, double(io.period_size) / fps / 2);
			t.it_interval.tv_sec = time_t(every);
			t.it_interval.tv_nsec = long((every - double(t.it_interval.tv_sec)) * 1e9);
			t.it_value = t.it_interval;
		}
		timerfd_settime(timer, 0, &t, nullptr);
	}

	// What it plays leaves the buffer (and goes to the file).
	void play_to(snd_pcm_uframes_t to) {
		const snd_pcm_uframes_t size = io.buffer_size;
		while (played < to) {
			const snd_pcm_uframes_t at = played % size;
			const snd_pcm_uframes_t n = std::min<snd_pcm_uframes_t>(to - played, size - at);
			if (out) std::fwrite(ring.data() + at * frame, frame, n, out);
			played += n;
		}
		if (out) std::fflush(out);
	}

	double seconds_running() const {
		return running ? std::chrono::duration<double>(Clock::now() - since).count() : 0.0;
	}
};

Fake* of(snd_pcm_ioplug_t* io) { return static_cast<Fake*>(io->private_data); }

int fake_start(snd_pcm_ioplug_t* io) {
	Fake* f = of(io);
	if (f->gone) return -ENODEV;
	if (f->fail_first_start || f->fail_every_start) {
		f->fail_first_start = false;
		return -EPIPE;
	}
	f->running = true;
	f->since = Clock::now();
	f->base = f->played;
	if (!f->starts.empty())
		if (FILE* s = std::fopen(f->starts.c_str(), "a")) {
			std::fputs("start\n", s);
			std::fclose(s);
		}
	f->arm(true);
	return 0;
}

int fake_stop(snd_pcm_ioplug_t* io) {
	Fake* f = of(io);
	f->ran += f->seconds_running();
	f->running = false;
	f->arm(false);
	return 0;
}

snd_pcm_sframes_t fake_pointer(snd_pcm_ioplug_t* io) {
	Fake* f = of(io);
	if (f->gone) return -EPIPE;
	if (f->running && f->xrun_after >= 0 && f->ran + f->seconds_running() > f->xrun_after) {
		f->xrun_after = -1;
		return -EPIPE;
	}
	if (f->running && f->vanish_after >= 0 && f->ran + f->seconds_running() > f->vanish_after) {
		f->go();
		if (f->vanish_as_xrun) return -EPIPE;
		snd_pcm_ioplug_set_state(io, SND_PCM_STATE_DISCONNECTED);
		return snd_pcm_sframes_t(f->played % io->buffer_size);
	}
	if (f->running) {
		double seconds = f->seconds_running();
		if (f->stall_after >= 0) seconds = std::min(seconds, std::max(0.0, f->stall_after - f->ran));
		if (f->steps_ms > 0) seconds = std::floor(seconds * 1000.0 / f->steps_ms) * f->steps_ms / 1000.0;
		snd_pcm_uframes_t target = f->base + snd_pcm_uframes_t(std::llround(seconds * f->fps));
		if (f->capture()) {
			// What it has heard: never more than was played, nor more than its buffer holds.
			target = std::min({target, f->can_hear(), io->appl_ptr + io->buffer_size - 1});
			f->played = std::max(f->played, target);
			return snd_pcm_sframes_t(f->played % io->buffer_size);
		}
		const snd_pcm_uframes_t given = io->appl_ptr;
		if (target > given) {
			f->play_to(given);
			if (io->state != SND_PCM_STATE_DRAINING) return -EPIPE;   // ran dry
			target = given;
		}
		f->play_to(target);
	}
	return snd_pcm_sframes_t(f->played % io->buffer_size);
}

void hold_once(std::string& path) {
	if (path.empty()) return;
	if (FILE* mark = std::fopen(path.c_str(), "w")) std::fclose(mark);
	for (int i = 0; i < 3000 && access(path.c_str(), F_OK) == 0; ++i) usleep(1000);
	path.clear();
}

// Keep the first empty delay query in flight until the test has queued more.
int delayed_answer(snd_pcm_ioplug_t* io, snd_pcm_sframes_t* delay) {
	Fake* f = of(io);
	fake_pointer(io);
	*delay = snd_pcm_sframes_t(io->appl_ptr - f->played);
	if (f->running && *delay == 0) hold_once(f->hold_empty);
	return 0;
}

snd_pcm_sframes_t fake_transfer(snd_pcm_ioplug_t* io, const snd_pcm_channel_area_t* areas, snd_pcm_uframes_t offset, snd_pcm_uframes_t size) {
	Fake* f = of(io);
	if (f->gone) return -ENODEV;
	if (f->capture()) {
		uint8_t* to = static_cast<uint8_t*>(areas[0].addr) + (areas[0].first + offset * areas[0].step) / 8;
		const size_t bytes = size * f->frame;
		const ssize_t got = ::pread(f->in, to, bytes, f->heard_from + off_t(io->appl_ptr * f->frame));
		if (got < ssize_t(bytes)) std::memset(to + std::max<ssize_t>(got, 0), 0, bytes - size_t(std::max<ssize_t>(got, 0)));
		return snd_pcm_sframes_t(size);
	}
	hold_once(f->hold_write);
	if (f->xrun_every_write) return -EPIPE;
	if (f->refuse_after_frames == 0) return -EIO;
	if (f->refuse_after_frames > 0) {
		size = std::min(size, snd_pcm_uframes_t(f->refuse_after_frames));
		f->refuse_after_frames -= long(size);
	}
	// Interleaved: one area's start is the frame's start.
	const uint8_t* from = static_cast<const uint8_t*>(areas[0].addr) + (areas[0].first + offset * areas[0].step) / 8;
	const snd_pcm_uframes_t buffer = io->buffer_size;
	snd_pcm_uframes_t done = 0;
	while (done < size) {
		const snd_pcm_uframes_t at = (io->appl_ptr + done) % buffer;
		const snd_pcm_uframes_t n = std::min<snd_pcm_uframes_t>(size - done, buffer - at);
		std::memcpy(f->ring.data() + at * f->frame, from + done * f->frame, n * f->frame);
		done += n;
	}
	return snd_pcm_sframes_t(size);
}

int fake_close(snd_pcm_ioplug_t* io) {
	delete of(io);
	return 0;
}

int fake_hw_params(snd_pcm_ioplug_t* io, snd_pcm_hw_params_t*) {
	Fake* f = of(io);
	if (f->gone) return -ENODEV;
	if (std::find(f->refuse.begin(), f->refuse.end(), io->rate) != f->refuse.end()) return -f->refuse_as;
	f->frame = size_t(snd_pcm_format_physical_width(io->format) / 8) * io->channels;
	if (f->frame == 0) return -EINVAL;
	f->ring.assign(io->buffer_size * f->frame, 0);
	f->fps = double(f->actual_rate ? f->actual_rate : io->rate) * f->clock;
	f->chmap_now = nullptr;
	for (const snd_pcm_chmap_t* m : f->chmaps)
		if (m->channels == io->channels) f->chmap_now = m;
	return 0;
}

int fake_prepare(snd_pcm_ioplug_t* io) {
	Fake* f = of(io);
	if (f->gone) return -ENODEV;
	f->ran += f->seconds_running();
	f->running = false;
	f->arm(false);
	if (f->capture()) {
		// The first time from where the file stands; after that on from what was heard.
		struct stat st{};
		if (!f->listening) f->heard_from = f->in >= 0 && fstat(f->in, &st) == 0 ? st.st_size / off_t(f->frame) * off_t(f->frame) : 0;
		else f->heard_from += off_t(f->played * f->frame);
		f->listening = true;
	}
	f->played = 0;
	f->base = 0;
	return 0;
}

int fake_pause(snd_pcm_ioplug_t* io, int enable) {
	Fake* f = of(io);
	if (f->gone) return -ENODEV;
	if (enable) {
		fake_pointer(io);
		f->ran += f->seconds_running();
		f->running = false;
		f->arm(false);
	} else {
		f->running = true;
		f->since = Clock::now();
		f->base = f->played;
		f->arm(true);
	}
	return 0;
}

int fake_poll_revents(snd_pcm_ioplug_t* io, struct pollfd* pfd, unsigned int nfds, unsigned short* revents) {
	Fake* f = of(io);
	uint64_t ticks = 0;
	if (nfds > 0 && (pfd[0].revents & POLLIN)) (void)!::read(f->timer, &ticks, sizeof ticks);
	const unsigned short ready = f->capture() ? POLLIN : POLLOUT;
	*revents = nfds > 0 && (pfd[0].revents & POLLIN) ? ready : 0;
	if (f->gone) *revents = ready | POLLERR;
	return 0;
}

snd_pcm_chmap_query_t** fake_query_chmaps(snd_pcm_ioplug_t* io) {
	Fake* f = of(io);
	if (f->chmaps.empty()) return nullptr;
	auto** list = static_cast<snd_pcm_chmap_query_t**>(std::calloc(f->chmaps.size() + 1, sizeof(snd_pcm_chmap_query_t*)));
	for (size_t i = 0; i < f->chmaps.size(); ++i) {
		const snd_pcm_chmap_t* m = f->chmaps[i];
		auto* q = static_cast<snd_pcm_chmap_query_t*>(std::malloc(sizeof(snd_pcm_chmap_query_t) + m->channels * sizeof(unsigned int)));
		q->type = SND_CHMAP_TYPE_FIXED;
		q->map.channels = m->channels;
		std::memcpy(q->map.pos, m->pos, m->channels * sizeof(unsigned int));
		list[i] = q;
	}
	return list;
}

snd_pcm_chmap_t* fake_get_chmap(snd_pcm_ioplug_t* io) {
	const snd_pcm_chmap_t* m = of(io)->chmap_now;
	if (!m) return nullptr;
	auto* copy = static_cast<snd_pcm_chmap_t*>(std::malloc(sizeof(snd_pcm_chmap_t) + m->channels * sizeof(unsigned int)));
	copy->channels = m->channels;
	std::memcpy(copy->pos, m->pos, m->channels * sizeof(unsigned int));
	return copy;
}

int fake_set_chmap(snd_pcm_ioplug_t* io, const snd_pcm_chmap_t* map) {
	// Fixed: what it is already called is taken, nothing else.
	const snd_pcm_chmap_t* m = of(io)->chmap_now;
	if (!m) return -ENXIO;
	return m->channels == map->channels && std::memcmp(m->pos, map->pos, m->channels * sizeof(unsigned int)) == 0 ? 0 : -EINVAL;
}

snd_pcm_ioplug_callback_t callbacks_with_pause() {
	snd_pcm_ioplug_callback_t c{};
	c.start = fake_start;
	c.stop = fake_stop;
	c.pointer = fake_pointer;
	c.transfer = fake_transfer;
	c.close = fake_close;
	c.hw_params = fake_hw_params;
	c.prepare = fake_prepare;
	c.pause = fake_pause;
	c.poll_revents = fake_poll_revents;
	c.query_chmaps = fake_query_chmaps;
	c.get_chmap = fake_get_chmap;
	c.set_chmap = fake_set_chmap;
	return c;
}
const snd_pcm_ioplug_callback_t kWithPause = callbacks_with_pause();
const snd_pcm_ioplug_callback_t kWithoutPause = [] {
	snd_pcm_ioplug_callback_t c = callbacks_with_pause();
	c.pause = nullptr;
	return c;
}();

bool numbers(snd_config_t* n, std::vector<unsigned>& to) {
	to.clear();
	snd_config_iterator_t i, next;
	snd_config_for_each(i, next, n) {
		long v = 0;
		if (snd_config_get_integer(snd_config_iterator_entry(i), &v) < 0) return false;
		to.push_back(unsigned(v));
	}
	return true;
}

bool words(snd_config_t* n, std::vector<std::string>& to) {
	to.clear();
	snd_config_iterator_t i, next;
	snd_config_for_each(i, next, n) {
		const char* s = nullptr;
		if (snd_config_get_string(snd_config_iterator_entry(i), &s) < 0) return false;
		to.push_back(s);
	}
	return true;
}

}  // namespace

extern "C" SND_PCM_PLUGIN_DEFINE_FUNC(arietta_fake) {
	(void)root;
	auto* f = new Fake;
	bool can_pause = true;
	snd_config_iterator_t i, next;
	snd_config_for_each(i, next, conf) {
		snd_config_t* n = snd_config_iterator_entry(i);
		const char* id = nullptr;
		if (snd_config_get_id(n, &id) < 0) continue;
		const std::string key = id;
		if (key == "comment" || key == "type" || key == "hint") continue;
		bool ok = true;
		std::vector<std::string> list;
		if (key == "rates") ok = numbers(n, f->rates);
		else if (key == "refuse_rates") ok = numbers(n, f->refuse);
		else if (key == "channels") ok = numbers(n, f->channels);
		else if (key == "formats") {
			ok = words(n, list);
			f->formats.clear();
			for (const std::string& w : list) {
				const snd_pcm_format_t fmt = snd_pcm_format_value(w.c_str());
				if (fmt == SND_PCM_FORMAT_UNKNOWN) ok = false;
				f->formats.push_back(unsigned(fmt));
			}
		} else if (key == "chmaps") {
			ok = words(n, list);
			for (const std::string& w : list) {
				snd_pcm_chmap_t* m = snd_pcm_chmap_parse_string(w.c_str());
				if (!m) ok = false;
				else f->chmaps.push_back(m);
			}
		} else if (key == "actual_rate") {
			long v = 0;
			ok = snd_config_get_integer(n, &v) == 0;
			f->actual_rate = unsigned(v);
		} else if (key == "clock") {
			ok = snd_config_get_ireal(n, &f->clock) == 0;
		} else if (key == "refuse_after_frames") {
			ok = snd_config_get_integer(n, &f->refuse_after_frames) == 0 && f->refuse_after_frames >= 0;
		} else if (key == "xrun_after") {
			ok = snd_config_get_ireal(n, &f->xrun_after) == 0;
		} else if (key == "vanish_after") {
			ok = snd_config_get_ireal(n, &f->vanish_after) == 0;
		} else if (key == "steps_ms") {
			ok = snd_config_get_ireal(n, &f->steps_ms) == 0;
		} else if (key == "least_buffer_bytes") {
			ok = snd_config_get_ireal(n, &f->least_buffer_bytes) == 0 && f->least_buffer_bytes >= 256 && f->least_buffer_bytes <= (16 << 20);
		} else if (key == "most_buffer_bytes") {
			ok = snd_config_get_ireal(n, &f->most_buffer_bytes) == 0 && f->most_buffer_bytes >= 256 && f->most_buffer_bytes <= (16 << 20);
		} else if (key == "stall_after") {
			ok = snd_config_get_ireal(n, &f->stall_after) == 0;
		} else if (key == "fail_first_start") {
			const int b = snd_config_get_bool(n);
			ok = b >= 0;
			f->fail_first_start = b == 1;
		} else if (key == "xrun_every_write") {
			const int b = snd_config_get_bool(n);
			ok = b >= 0;
			f->xrun_every_write = b == 1;
		} else if (key == "fail_every_start") {
			const int b = snd_config_get_bool(n);
			ok = b >= 0;
			f->fail_every_start = b == 1;
		} else if (key == "refuse_as") {
			const char* s = nullptr;
			ok = snd_config_get_string(n, &s) == 0;
			if (ok) {
				const std::string e = s;
				f->refuse_as = e == "ENXIO" ? ENXIO : e == "EBUSY" ? EBUSY : e == "EIO" ? EIO : e == "EINVAL" ? EINVAL : 0;
				ok = f->refuse_as != 0;
			}
		} else if (key == "pause") {
			const int b = snd_config_get_bool(n);
			ok = b >= 0;
			can_pause = b == 1;
		} else if (key == "vanish_as") {
			const char* s = nullptr;
			ok = snd_config_get_string(n, &s) == 0 && (std::strcmp(s, "xrun") == 0 || std::strcmp(s, "disconnect") == 0);
			if (ok) f->vanish_as_xrun = std::strcmp(s, "xrun") == 0;
		} else if (key == "hold_empty" || key == "hold_write") {
			const char* s = nullptr;
			ok = snd_config_get_string(n, &s) == 0;
			if (ok) (key == "hold_empty" ? f->hold_empty : f->hold_write) = s;
		} else if (key == "record" || key == "gone_file" || key == "calls_itself" || key == "listen" || key == "starts") {
			const char* s = nullptr;
			ok = snd_config_get_string(n, &s) == 0;
			if (ok) (key == "record" ? f->record : key == "gone_file" ? f->gone_file : key == "listen" ? f->listen : key == "starts" ? f->starts : f->calls_itself) = s;
		} else {
			SNDERR("arietta_fake: unknown setting %s", id);
			ok = false;
		}
		if (!ok) {
			SNDERR("arietta_fake: the setting %s is not understood", id);
			delete f;
			return -EINVAL;
		}
	}
	// A device plays, or with `listen` records (and then only that).
	if ((stream == SND_PCM_STREAM_CAPTURE) != !f->listen.empty()) {
		delete f;
		return -EINVAL;
	}
	if (!f->listen.empty() && (f->in = ::open(f->listen.c_str(), O_RDONLY | O_CLOEXEC)) < 0) {
		delete f;
		return -ENODEV;   // nothing plays into it
	}
	if (!f->gone_file.empty() && access(f->gone_file.c_str(), F_OK) == 0) {
		delete f;
		return -ENODEV;
	}
	if (!f->record.empty() && !(f->out = std::fopen(f->record.c_str(), "wb"))) {
		delete f;
		return -errno;
	}
	f->timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (f->timer < 0) {
		delete f;
		return -errno;
	}
	f->io.version = SND_PCM_IOPLUG_VERSION;
	f->io.name = f->calls_itself.c_str();
	f->callbacks = can_pause ? kWithPause : kWithoutPause;
	if (!f->hold_empty.empty()) f->callbacks.delay = delayed_answer;
	f->io.callback = &f->callbacks;
	f->io.private_data = f;
	f->io.poll_fd = f->timer;
	f->io.poll_events = POLLIN;
	f->io.mmap_rw = 0;
	int err = snd_pcm_ioplug_create(&f->io, name, stream, mode);
	if (err < 0) {
		delete f;
		return err;
	}
	const unsigned kinds[] = {SND_PCM_ACCESS_RW_INTERLEAVED};
	if ((err = snd_pcm_ioplug_set_param_list(&f->io, SND_PCM_IOPLUG_HW_ACCESS, 1, kinds)) < 0 ||
	    (err = snd_pcm_ioplug_set_param_list(&f->io, SND_PCM_IOPLUG_HW_FORMAT, unsigned(f->formats.size()), f->formats.data())) < 0 ||
	    (err = snd_pcm_ioplug_set_param_list(&f->io, SND_PCM_IOPLUG_HW_CHANNELS, unsigned(f->channels.size()), f->channels.data())) < 0 ||
	    (err = snd_pcm_ioplug_set_param_list(&f->io, SND_PCM_IOPLUG_HW_RATE, unsigned(f->rates.size()), f->rates.data())) < 0 ||
	    (err = snd_pcm_ioplug_set_param_minmax(&f->io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 64, 4 << 20)) < 0 ||
	    (err = snd_pcm_ioplug_set_param_minmax(&f->io, SND_PCM_IOPLUG_HW_BUFFER_BYTES, unsigned(f->least_buffer_bytes), unsigned(f->most_buffer_bytes))) < 0 ||
	    (err = snd_pcm_ioplug_set_param_minmax(&f->io, SND_PCM_IOPLUG_HW_PERIODS, 2, 1024)) < 0) {
		snd_pcm_ioplug_delete(&f->io);   // calls close, which deletes f
		return err;
	}
	*pcmp = f->io.pcm;
	return 0;
}

extern "C" {
SND_PCM_PLUGIN_SYMBOL(arietta_fake)
}
