// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// arietta-endpoint: an endpoint of Arietta's own (engine/endpoint_protocol.h), for a computer
// beside a DAC. It waits for Arietta on the network and plays what it is sent through one of its
// outputs, with the DAC's clock setting the pace, and tells Arietta what happens to the samples.
//
//   arietta-endpoint [--name NAME] [--target OUTPUT | --direct OUTPUT | --asio DRIVER] [--dop] [--port N] [--keys FILE]
//   arietta-endpoint --outputs
//   arietta-endpoint --report [--target OUTPUT | --direct OUTPUT | --asio DRIVER]
//
//     --name NAME     what Arietta shows it as (the computer's name unless given)
//     --target OUTPUT an output of the sound system (as `--outputs` lists them)
//     --direct OUTPUT an output played directly, without the sound system
//     --asio DRIVER   an ASIO® driver (Windows): the device maker's own way to it, native DSD too
//     --dop           DSD may go to it inside PCM (only for a DAC that understands that)
//     --port N        another port than 19871
//     --keys FILE     where its id and the keys of the Ariettas paired with it are kept
//     --outputs       the outputs of this computer, and how to name them
//     --report        a report about the output, as `arietta-play --report` makes it (it only reads)
//
// An output is named by its id, or by words of its name that only it has ("--direct usb"): a
// Windows id is long and has braces, which PowerShell takes apart unless it is in quotes.
// It shows six figures: typed into Arietta (`arietta-play --endpoint HOST --pair FIGURES`, or
// in the app), they pair that Arietta with it for good. Only the local network is let in.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "cli/terminal.h"
#include "engine/endpoint_server.h"
#include "engine/output_report.h"
#include "engine/version.h"
#include "engine/system_audio.h"

using namespace arietta;
namespace fs = std::filesystem;

namespace {

std::atomic<bool> g_stop{false};

std::string computer_name() {
	char name[256] = {};
#ifdef _WIN32
	DWORD size = sizeof name;
	if (!GetComputerNameA(name, &size)) return "Arietta endpoint";
#else
	if (gethostname(name, sizeof name - 1) != 0) return "Arietta endpoint";
#endif
	return *name ? std::string(name) : "Arietta endpoint";
}

std::string default_keys() {
	fs::path data;
#ifdef _WIN32
	if (const char* local = std::getenv("LOCALAPPDATA"); local && *local) data = fs::path(local) / "Arietta Endpoint";
	else data = fs::temp_directory_path() / "Arietta Endpoint";
#else
	if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg == '/') data = xdg;
	else if (const char* home = std::getenv("HOME"); home && *home) data = fs::path(home) / ".local" / "share";
	else data = fs::temp_directory_path();
	data /= "arietta-endpoint";
#endif
	return (data / "keys").generic_string();
}

std::mutex g_say;

void say(const std::string& words) {
	std::lock_guard lock(g_say);
	const std::time_t now = std::time(nullptr);
	char when[32];
	std::strftime(when, sizeof when, "%H:%M:%S", std::localtime(&now));
	std::printf("%s  %s\n", when, words.c_str());
	std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
	arietta::cli::prepare_console();
	const char* usage = "usage: arietta-endpoint [--name NAME] [--target OUTPUT | --direct OUTPUT | --asio DRIVER] [--dop] [--port N] [--keys FILE]\n"
	                    "       arietta-endpoint --outputs\n"
	                    "       arietta-endpoint --report [--target OUTPUT | --direct OUTPUT | --asio DRIVER]\n"
	                    "An OUTPUT is its id as --outputs lists it (in quotes), or words of its name that only it has: --direct usb\n";
	bool report = false;
	endpoint::Server::Options options;
	options.name = computer_name();
	options.keys_file = default_keys();
	Route route = Route::Shared;
	std::string device;
	OutputOptions output_options;
	for (int a = 1; a < argc; ++a) {
		const std::string s = argv[a];
		// What follows an option that takes a value is its value, unless it is another option: a
		// Windows id typed in PowerShell without quotes is left out by it, and "--direct --dop"
		// played to an output called "--dop" (2026-12-13).
		const bool takes_value = s == "--name" || s == "--target" || s == "--direct" || s == "--asio" || s == "--keys" || s == "--port";
		if (takes_value && (a + 1 >= argc || std::string(argv[a + 1]).rfind("--", 0) == 0)) {
			if (s == "--target" || s == "--direct" || s == "--asio")
				std::fprintf(stderr, "arietta-endpoint: %s needs the output after it: its id as --outputs lists it, in quotes (PowerShell leaves an id in braces out\n"
				             "  without them), or words of its name that only it has, like %s usb\n", s.c_str(), s.c_str());
			else
				std::fprintf(stderr, "arietta-endpoint: %s needs a value after it\n%s", s.c_str(), usage);
			return 2;
		}
		const bool has_value = takes_value;
		if (s == "--version") {
			std::printf("arietta-endpoint %s\n", arietta_version().c_str());
			return 0;
		} else if (s == "--help" || s == "-h") {
			std::printf("%s", usage);
			return 0;
		} else if (s == "--outputs") {
#ifdef _WIN32
			const Route ways[] = {Route::Shared, Route::Direct, Route::Asio};
#else
			const Route ways[] = {Route::Shared, Route::Direct};
#endif
			for (const Route r : ways) {
				std::string why;
				// ASIO's drivers by their names: one is loaded only when Arietta plays to it.
				const std::vector<DeviceCaps> outputs = list_outputs(r, &why);
				std::printf("%s%s:\n", r == ways[0] ? "" : "\n", route_words(r).c_str());
				if (outputs.empty()) std::printf("  none%s%s\n", why.empty() ? "" : ": ", why.c_str());
				for (const DeviceCaps& d : outputs) {
					std::printf("%s %s%s\n", d.is_default ? "*" : " ", d.name.empty() ? d.id.c_str() : d.name.c_str(), d.is_default ? "  (default)" : "");
					std::printf("    %s %s\n", r == Route::Shared ? "--target" : r == Route::Direct ? "--direct" : "--asio", shell_word(d.id).c_str());
				}
			}
			std::printf("\nAn output may also be named by words of its name that only it has, like --direct usb.\n");
			return 0;
		} else if (s == "--report") {
			report = true;
		} else if (s == "--dop") {
			output_options.allow_dop = true;
		} else if (has_value && s == "--name") {
			options.name = argv[++a];
		} else if (has_value && s == "--target") {
			route = Route::Shared;
			device = argv[++a];
		} else if (has_value && s == "--direct") {
			route = Route::Direct;
			device = argv[++a];
		} else if (has_value && s == "--asio") {
			route = Route::Asio;
			device = argv[++a];
		} else if (has_value && s == "--keys") {
			options.keys_file = argv[++a];
		} else if (has_value && s == "--port") {
			const int port = std::atoi(argv[++a]);
			if (port <= 0 || port > 65535) {
				std::fprintf(stderr, "arietta-endpoint: --port takes a number from 1 to 65535\n%s", usage);
				return 2;
			}
			options.port = (uint16_t)port;
		} else {
			std::fprintf(stderr, "arietta-endpoint: unknown option %s\n%s", s.c_str(), usage);
			return 2;
		}
	}
#ifndef _WIN32
	if (route == Route::Asio) {
		std::fprintf(stderr, "arietta-endpoint: ASIO® drivers are a way of Windows; here --target or --direct (--outputs lists them)\n");
		return 2;
	}
#endif
	if (route != Route::Shared && device.empty()) {
		std::fprintf(stderr, "arietta-endpoint: %s needs the output after it (--outputs lists them)\n", route == Route::Asio ? "--asio" : "--direct");
		return 2;
	}
	// The output named, by its id or by words of its name: said by its name from the start, so
	// that a wrong one is seen here and not only when Arietta plays.
	std::string shown = "the sound system's default output";
	if (!device.empty()) {
		std::string why;
		const std::vector<DeviceCaps> outputs = list_outputs(route, &why);
		std::vector<std::string> several;
		if (const DeviceCaps* found = output_named(outputs, device, &several)) {
			device = found->id;
			shown = found->name.empty() ? found->id : found->name;
		} else if (!several.empty()) {
			std::fprintf(stderr, "arietta-endpoint: \"%s\" is in the names of %zu outputs:", device.c_str(), several.size());
			for (const std::string& name : several) std::fprintf(stderr, "\n  %s", name.c_str());
			std::fprintf(stderr, "\nName one by more of its words, or by its id (--outputs lists them).\n");
			return 2;
		} else {
			shown = "\"" + device + "\"";
			std::fprintf(stderr, "arietta-endpoint: no output of this computer is called \"%s\" now%s%s; --outputs lists them. "
			             "It is looked for again each time Arietta plays.\n", device.c_str(), why.empty() ? "" : ": ", why.c_str());
		}
	}
	if (report) {
		std::printf("%s", without_ids(output_report(route, device)).c_str());
		return 0;
	}
	// An output for each Arietta that comes: never another than the one named, as everywhere. With
	// none named, "--dop" is a word about the first device the music is led to, for as long as this runs.
	output_options.default_device = std::make_shared<DefaultDevice>();
	options.make_output = [route, device, output_options](std::string* why) { return open_output(route, device, output_options, why); };
	options.say = say;
	endpoint::Server server(options);
	std::string error;
	if (!server.start(&error)) {
		std::fprintf(stderr, "arietta-endpoint: %s\n", error.c_str());
		return 1;
	}
	say("This is \"" + options.name + "\", playing to " + shown + " (" + route_words(route) + ").");
	std::signal(SIGINT, [](int) { g_stop = true; });
	std::signal(SIGTERM, [](int) { g_stop = true; });
	while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));
	say("Stopping.");
	server.stop();
	return 0;
}
