// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Writes a first corpus for each fuzzing target into OUT/<target>/: files of each kind as the
// tests make them, so that the fuzzer begins from the inside of a format and not at its door.
// Usage: fuzz-seeds OUT
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "dolby_test_frames.h"
#include "engine/accuraterip.h"
#include "engine/airplay.h"
#include "engine/cast.h"
#include "engine/endpoint_protocol.h"
#include "library/db.h"
#include "library/lyrics.h"
#include "library/probe.h"
#include "library/tag_writer.h"
#include "dst_test_encoder.h"
#include "game_music_files.h"
#include "sacd_test_image.h"
#include "tag_test_files.h"
#include "test_files.h"

using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

namespace {

fs::path out;

void seed(const std::string& target, const Bytes& bytes) {
	const fs::path dir = out / target;
	fs::create_directories(dir);
	int n = 0;
	while (fs::exists(dir / ("seed-" + std::to_string(n)))) ++n;
	std::ofstream(dir / ("seed-" + std::to_string(n)), std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
}
void seed(const std::string& target, const std::string& text) { seed(target, Bytes(text.begin(), text.end())); }
Bytes with_first(uint8_t first, const Bytes& rest) {
	Bytes b{first};
	b.insert(b.end(), rest.begin(), rest.end());
	return b;
}
Bytes bytes_of(const std::string& s) { return Bytes(s.begin(), s.end()); }
Bytes read_file(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	return Bytes(std::istreambuf_iterator<char>(f), {});
}
Bytes noise_dsd(size_t bytes, unsigned seed) {
	std::mt19937 r(seed);
	Bytes b(bytes);
	for (uint8_t& v : b) v = (uint8_t)r();
	return b;
}

}  // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: fuzz-seeds OUT\n");
		return 2;
	}
	out = argv[1];

	seed("cast", std::string(1, '\0') + R"({"requestId":3,"type":"MEDIA_STATUS","status":[{"mediaSessionId":1,"playerState":"PLAYING","currentTime":12.25,"media":{"contentId":"http://a/b","metadata":{"title":"\u00e9\ud83c\udfb5"}}}]})");
	seed("cast", std::string(1, '\0') + R"({"type":"RECEIVER_STATUS","status":{"applications":[{"appId":"CC1AD845","transportId":"web-5","sessionId":"s"}],"volume":{"level":0.5,"muted":false}}})");
	{
		arietta::CastMessage m;
		m.source = "receiver-0";
		m.destination = "sender-arietta";
		m.space = "urn:x-cast:com.google.cast.receiver";
		m.text = R"({"type":"PING"})";
		seed("cast", std::string("\1") + arietta::cast_frame(m).substr(4));
	}
	seed("cast", std::string("\2\0\0\x84\0\0\0\0\x01\0\0\0\0\x0b_googlecast\x04_tcp\x05local\0\0\x0c\x80\x01\0\0\x11\x94\0\x06\x03" "abc\xc0\x0c", 53));
	seed("cast", "\x03" "192.168.1.30:8009");
	seed("cast", std::string("\4") + "RTSP/1.0 200 OK\r\nCSeq: 3\r\nTransport: RTP/AVP/UDP;unicast;mode=record;server_port=6000;control_port=6001;timing_port=6002\r\nSession: 1\r\n\r\n");
	{
		std::vector<int16_t> samples(352 * 2);
		for (size_t i = 0; i < samples.size(); ++i) samples[i] = (int16_t)(i * 31);
		const std::vector<uint8_t> frame = arietta::alac_frame(samples.data(), 352);
		seed("cast", std::string("\5") + std::string(frame.begin(), frame.end()));
		const std::vector<uint8_t> shorter = arietta::alac_frame(samples.data(), 17);
		seed("cast", std::string("\5") + std::string(shorter.begin(), shorter.end()));
	}
	seed("cast", std::string("\6") + "0011AABBCCDD@Living room\ncn=0,1\net=0,4\ntp=UDP\nam=Stand-in");
	{
		// The endpoint's messages: the kind in the first byte (its number in endpoint_protocol.h).
		namespace endpoint = arietta::endpoint;
		namespace wire = arietta::wire;
		const auto endpoint_seed = [&](endpoint::Kind kind, const wire::Writer& w) {
			seed("endpoint", std::string(1, (char)kind) + std::string(w.data().begin(), w.data().end()));
		};
		arietta::AudioFormat f;
		f.kind = arietta::SampleKind::PCM;
		f.pcm = arietta::PcmFormat::S32;
		f.rate = 96000;
		f.channels = 6;
		f.bits = 24;
		f.layout = arietta::default_layout(6);
		arietta::DeviceCaps c;
		c.id = "alsa_output.usb";
		c.name = "USB DAC";
		c.rates = {44100, 48000, 96000, 192000};
		c.max_bits = 32;
		c.channels = 2;
		c.layouts = {{2, arietta::default_layout(2)}};
		c.dsd_rates = {2822400};
		c.streams = {{arietta::Coding::Ac3, 6, {48000}}};
		arietta::OutputPath p;
		p.text = "bit-perfect to USB DAC (96 kHz, S32LE)";
		p.exact = true;
		endpoint::Status s;
		s.stream = 2;
		s.received = 1 << 20;
		s.error = "the device went";
		wire::Writer open, welcome, path, status;
		open.u32(1);
		endpoint::put(open, f);
		open.f64(0.5);
		open.u32(1);
		endpoint_seed(endpoint::Kind::Open, open);
		welcome.bytes(std::string(64, 'x').data(), 64);
		endpoint::put(welcome, c);
		endpoint_seed(endpoint::Kind::Welcome, welcome);
		path.u32(1);
		endpoint::put(path, p);
		endpoint_seed(endpoint::Kind::Path, path);
		endpoint::put(status, s);
		endpoint_seed(endpoint::Kind::Status, status);
		wire::Writer challenge;
		challenge.u16(endpoint::kVersion);
		challenge.bytes(std::string(16, 'i').data(), 16);
		challenge.text("Living room");
		challenge.bytes(std::string(32, 'n').data(), 32);
		endpoint_seed(endpoint::Kind::Challenge, challenge);
		// The same bodies with the first byte choosing each of the four round trips.
		wire::Writer caps;
		endpoint::put(caps, c);
		seed("endpoint", std::string(1, '\1') + std::string(caps.data().begin(), caps.data().end()));
		wire::Writer format;
		endpoint::put(format, f);
		seed("endpoint", std::string(1, '\0') + std::string(format.data().begin(), format.data().end()));
		wire::Writer path_only;
		endpoint::put(path_only, p);
		seed("endpoint", std::string(1, '\2') + std::string(path_only.data().begin(), path_only.data().end()));
	}
	seed("http", "GET /stream/abc123.wav HTTP/1.1\r\nHost: 192.168.1.2:19870\r\nRange: bytes=100-\r\nUser-Agent: GStreamer\r\nIcy-MetaData: 1");
	seed("http", "POST /api/do HTTP/1.1\r\nHost: 192.168.1.2:19870\r\nContent-Type: application/json\r\nContent-Length: 15\r\nX-Arietta-Key: 00ff");
	seed("http", "HTTP/1.1 200 OK\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nTransfer-Encoding: chunked\r\nServer: Linux UPnP/1.0");
	seed("http", "5\r\nhello\r\n1a;ext=1\r\nabcdefghijklmnopqrstuvwxyz\r\n0\r\n\r\n");
	seed("http", "http://192.168.1.20:60006/upnp/desc/aios_device/aios_device.xml\n../control/AVTransport?x=1");

	const std::string description =
	    "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><URLBase>http://192.168.1.20:60006/</URLBase><device><deviceType>urn:schemas-test:device:Box:1</deviceType>"
	    "<friendlyName>Living &amp; room &#x263A;</friendlyName><manufacturer>Made Up</manufacturer><modelName>Model T</modelName><UDN>uuid:box</UDN>"
	    "<deviceList><device><deviceType>urn:schemas-upnp-org:device:MediaServer:1</deviceType><UDN>uuid:server</UDN><serviceList><service>"
	    "<serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>/control/other</controlURL></service></serviceList></device>"
	    "<device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><UDN>uuid:test-player</UDN><serviceList>"
	    "<service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>/control/play</controlURL></service>"
	    "<service><serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType><controlURL>volume</controlURL></service>"
	    "<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>/control/takes</controlURL></service>"
	    "</serviceList></device></deviceList></device><!-- a comment --></root>";
	seed("xml", description);
	// One that names control addresses at other hosts and a kind with a line break in it (refused).
	seed("xml", "<root><URLBase>http://127.0.0.1:631/</URLBase><device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><serviceList>"
	            "<service><serviceType>urn:schemas-upnp-org:service:AVTransport:1&#13;&#10;X-More: yes</serviceType><controlURL>/av</controlURL></service>"
	            "<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>http://192.168.1.1/cm</controlURL></service>"
	            "</serviceList></device></root>");
	seed("xml", "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:GetPositionInfoResponse xmlns:u=\"urn:x\">"
	            "<Track>1</Track><TrackDuration>0:04:12.500</TrackDuration><RelTime>0:01:02</RelTime><TrackURI><![CDATA[http://192.168.1.2:19870/stream/x.wav]]></TrackURI>"
	            "</u:GetPositionInfoResponse></s:Body></s:Envelope>");
	seed("xml", "http-get:*:audio/wav:*,http-get:*:audio/L16;rate=44100;channels=2:DLNA.ORG_PN=LPCM,http-get:*:audio/flac:*,http-get:*:audio/x-dsf:*");

	seed("cue", "REM GENRE Jazz\nREM DATE 1959\nPERFORMER \"Band\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:00:00\n"
	            "  TRACK 02 AUDIO\n    TITLE \"Two\"\n    PERFORMER \"Someone else\"\n    FLAGS PRE DCP\n    INDEX 00 04:58:20\n    INDEX 01 05:00:00\n");
	seed("cue", "FILE \"01 One.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Two\"\n    INDEX 00 03:10:42\n"
	            "FILE \"02 Two.wav\" WAVE\n    INDEX 01 00:00:00\n  TRACK 03 AUDIO\n    INDEX 01 02:00:00\nCATALOG 0123456789012\n");
	{
		// FLAC's cue sheet block, behind three bytes of rate and one spare.
		const Bytes block = test_files::flac_cue_block({{0, 1, "USABC7200001", true, false, {{0, 1}}}, {88200, 2, "", true, true, {{0, 0}, {5880, 1}}},
		                                                 {300000, 3, "", false, false, {{0, 1}}}, {400000, 170, "", true, false, {}}});
		Bytes withrate = {0x00, 0xAC, 0x44, 0};
		withrate.insert(withrate.end(), block.begin(), block.end());
		seed("cue", withrate);
	}
	seed("players", std::string("\0", 1) + "<rhythmdb version=\"2.0\"><entry type=\"song\"><title>A &amp; B</title><location>file:///m/a%20b.flac</location>"
	                "<rating>4</rating><play-count>7</play-count><last-played>1690000000</last-played></entry></rhythmdb>" + std::string("\0", 1) +
	                "<rhythmdb-playlists><playlist name=\"Mix\" type=\"static\"><location>file:///m/a%20b.flac</location></playlist></rhythmdb-playlists>");
	seed("players", "\1<?xml version=\"1.0\"?><!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"x\"><plist version=\"1.0\"><dict><key>Tracks</key><dict>"
	                "<key>1</key><dict><key>Track ID</key><integer>1</integer><key>Rating</key><integer>80</integer><key>Play Date UTC</key>"
	                "<date>2023-10-01T20:15:00Z</date><key>Location</key><string>file://localhost/C:/M/a.mp3</string></dict></dict>"
	                "<key>Playlists</key><array><dict><key>Name</key><string>Drive</string><key>Playlist Items</key><array><dict>"
	                "<key>Track ID</key><integer>1</integer></dict></array></dict></array></dict></plist>");
	seed("players", "\2file://localhost/C:/Users/x/a%20b.flac");
	{
		// A player's database, small: Strawberry's tables with a song and a playlist.
		const fs::path db = out / "strawberry-seed.db";
		fs::remove(db);
		{
			arietta::Db d(db.generic_string());
			d.exec("PRAGMA page_size = 512; CREATE TABLE songs (title TEXT, artist TEXT, album TEXT, url TEXT NOT NULL, playcount INTEGER, skipcount INTEGER,"
			       " lastplayed INTEGER, rating REAL, unavailable INTEGER DEFAULT 0);"
			       "INSERT INTO songs VALUES ('A', 'B', 'C', 'file:///m/a.flac', 3, 1, 1690000000, 0.8, 0);"
			       "CREATE TABLE playlists (name TEXT NOT NULL, special_type TEXT);"
			       "CREATE TABLE playlist_items (playlist INTEGER NOT NULL, collection_id INTEGER, url TEXT, title TEXT, artist TEXT, album TEXT);"
			       "INSERT INTO playlists VALUES ('Mix', NULL); INSERT INTO playlist_items VALUES (1, 1, NULL, NULL, NULL, NULL);");
		}
		std::ifstream in(db, std::ios::binary);
		seed("players", with_first(3, Bytes(std::istreambuf_iterator<char>(in), {})));
		fs::remove(db);
	}
	// What a rip reads from elsewhere (the first byte: 0 AccurateRip, 1 CUETools database, 2
	// sub-channel, 3 the drive list, 4 parity, 5 a table of contents).
	{
		arietta::CdToc toc;
		for (int32_t start : {0, 1000, 2500}) toc.tracks.push_back({(int)toc.tracks.size() + 1, start, true, false});
		toc.leadout = 4000;
		const arietta::AccurateRipId id = arietta::accuraterip_id(toc);
		Bytes ar{0, 3};
		auto put32 = [&](uint32_t v) {
			for (int i = 0; i < 4; ++i) ar.push_back((uint8_t)(v >> (8 * i)));
		};
		put32(id.id1);
		put32(id.id2);
		put32(id.cddb);
		for (uint32_t i = 0; i < 3; ++i) {
			ar.push_back(5);
			put32(0x11111111u * (i + 1));
			put32(0x0abc0000u + i);
		}
		seed("rip", ar);
		seed("rip", "\1<ctdb><entry confidence=\"8\" crc32=\"e0a03be5\" hasparity=\"/parity/94933\" id=\"94933\" npar=\"8\" stride=\"5880\" syndrome=\"U5VQSKpJeu1+GUqT6KNUrw==\" "
		            "toc=\"0:1000:2500:4000\" trackcrcs=\"c6858467 bd788446 d479ac2e\" /></ctdb>");
		seed("rip", Bytes{2, 0x01, 0x01, 0x01, 0x00, 0x00, 0x10, 0x00, 0x00, 0x02, 0x10, 0x00, 0x00});
		std::string list(69, '\0');
		list[0] = 30;
		const std::string name = "PLEXTOR  - DVDR   PX-716A";
		std::copy(name.begin(), name.end(), list.begin() + 2);
		list[35] = 12;
		seed("rip", "\3" + list);
		Bytes parity{4, 6};
		for (int i = 0; i < 64; ++i) parity.push_back((uint8_t)(i * 37));
		seed("rip", parity);
		seed("rip", Bytes{5, 0, 0, 0, 0, 0, 0xe8, 3, 0, 0, 0, 0xc4, 9, 0, 0, 1});
	}
	// (The first byte names the kind: 1 NSFe, 2 SPC, 5 VGM.)
	seed("game_music", with_first(1, game_music_files::nsfe({{440, "One", 1500, 500}, {660, "", -1, -1}})));
	seed("game_music", with_first(2, game_music_files::spc("Quiet Song", 3, 1000)));
	seed("game_music", with_first(5, game_music_files::vgm(440, 880, true)));
	seed("game_music", with_first(5, game_music_files::vgm(440, 880, false)));
	seed("m3u", "#EXTM3U\n#EXTINF:123,Artist - Title\nmusic/a.flac\n#ARIETTA:track=3,area=multichannel,from=1.5,to=20.25\n../disc.iso\n#EXTINF:-1,Radio\nhttp://example.invalid/x.mp3\nC:\\Music\\b.mp3\n");
	seed("m3u", "[playlist]\nNumberOfEntries=3\nFile1=http://one.example.invalid/live\nTitle1=Radio One\nLength1=-1\nFile2=C:\\Music\\a.mp3\nArietta2=track=2\nFile3=file:///m/b%20c.flac\nVersion=2\n");
	seed("m3u", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\"><title>A &amp; B</title><trackList><track><location>file:///m/a%20b.flac</location>"
	            "<location>a.flac</location><title>T</title><creator>C</creator><album>A</album><duration>215000</duration><meta rel=\"https://github.com/ariettaplayer/arietta/part\">track=3,from=1.5</meta>"
	            "</track><track><location>https://radio.example.invalid/live</location></track></trackList></playlist>\n");
	seed("radio", "StreamTitle='Some Band - A Song (It\\'s Live)';StreamUrl='';");
	seed("radio", "icy-name: Some Radio\r\nicy-genre: Jazz\r\nicy-metaint: 16000\r\n");
	seed("lyrics", "[ar:Artist]\n[ti:Title]\n[offset:+120]\n[00:12.00][01:30.5]First line\nA translation\n[00:15.20]<00:15.20>Word <00:15.80>by word\n[length: 3:20]\n[Verse 1: Somebody]\n");
	seed("lyrics", "Plain words\nwithout times\n\n[Chorus]\nAgain\n");
	seed("eq", "Preamp: -5,4 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.2 dB Q 0.70\nFilter 2: ON PK Fc 1000 Hz Gain -3 dB Q 1.4\nFilter 3: ON HSC Fc 10000 Hz Gain 2 dB Q 0.7\n"
	           "Filter 4: ON LPQ Fc 18000 Hz Q 0.7\nFilter 5: ON HP Fc 20 Hz\nFilter 6: ON NO Fc 60 Hz Q 30\nFilter 7: ON BP Fc 500 Hz Q 2\nFilter 8: ON AP Fc 800 Hz Q 1\nFilter 9: OFF PK Fc 3000 Hz Gain 9 dB Q 4\n");
	seed("text_in", "Plain ASCII and UTF-8: café, Dvořák, 東京\n");
	seed("text_in", Bytes{0xFF, 0xFE, 'D', 0, 'v', 0, 0x59, 0x01, 'a', 0, 'k', 0});
	seed("text_in", Bytes{0, 'A', 0, 'b', 0, 'c', 0, 0xE9});
	seed("text_in", Bytes{'D', 'v', 'o', 0xF8, 0xE1, 'k', ' ', 0x8A, 'e', 0x9A, 't', 0xED});
	seed("text_in", Bytes{0x93, 0x8C, 0x8B, 0x9E, ' ', 0x82, 0xA0, 0x82, 0xA2, 0x82, 0xA4});
	for (const char* rule : {"rating >= 4 and not played in 30 days", "(genre is jazz or genre is blues) and year < 1970 order by year, album",
	                         "added in 2 weeks order by added down", "unplayed and lossless order by random limit 2 hours", "composer has bach and (dsd or rate >= 88.2)",
	                         "length > 4:30 and title has \"love\" limit 50", "added before 2025-06-01 or played after 2025"})
		seed("query", rule);

	// Coded audio: what FFmpeg's encoders make (where this FFmpeg has them).
	const auto frames_or_none = [](auto make) -> std::vector<Bytes> {
		try {
			return make();
		} catch (const std::exception&) {
			return {};
		}
	};
	const std::vector<Bytes> ac3 = frames_or_none([] { return dolby_test::frames(false, 0.2, 1); });
	const std::vector<Bytes> eac3 = frames_or_none([] { return dolby_test::frames(true, 0.2, 2); });
	const std::vector<Bytes> dts = frames_or_none([] { return dolby_test::dts_frames(0.2, 3); });
	const std::vector<Bytes> truehd = frames_or_none([] { return dolby_test::truehd_units(0.1, 4); });
	if (!ac3.empty()) seed("bitstream", with_first(0, with_first(0, dolby_test::joined(ac3))));
	if (!eac3.empty()) seed("bitstream", with_first(1, with_first(7, dolby_test::joined(eac3))));
	if (!truehd.empty()) seed("bitstream", with_first(2, with_first(3, dolby_test::joined(truehd))));
	if (!dts.empty()) {
		seed("bitstream", with_first(3, with_first(0, dolby_test::joined(dts))));
		Bytes hd = dts[0];
		const Bytes sub = dolby_test::dts_substream(600, 5);
		hd.insert(hd.end(), sub.begin(), sub.end());
		seed("bitstream", with_first(4, with_first(0, hd)));
	}
	const std::vector<Bytes> cd = frames_or_none([] { return dolby_test::dts_cd_frames(0.3, 6); });
	if (!cd.empty()) {
		seed("carried", with_first(0, dolby_test::dts_cd(cd)));
		seed("carried", with_first(0, dolby_test::dts_cd(cd, true)));
		// The same as a WAV file, for its own reader (the first byte's second bit).
		seed("carried", with_first(2, test_files::wav(2, 44100, 16, dolby_test::dts_cd(cd))));
	}
	if (!ac3.empty()) seed("carried", with_first(1, dolby_test::bursts(false, ac3)));

	// DST frames from the tests' own encoder, of a few kinds.
	std::vector<Bytes> dst_frames;
	for (int kind = 0; kind < 3; ++kind) {
		dst_test::FrameParams p;
		p.channels = 2;
		p.bytes_per_channel = 4704;
		p.one_table_set_per_channel = kind == 1;
		p.half_probability = kind == 2;
		p.rice_method = kind - 1;
		p.filters = {{100, -50, 25, -10}, {60, 30}};
		p.probabilities = {{40, 60, 80}, {128}};
		const Bytes dsd = noise_dsd(2 * 4704, kind);
		dst_frames.push_back(dst_test::encode_frame(p, dsd.data()));
		seed("dst", with_first(1, dst_frames.back()));
	}
	seed("dst", with_first(1, dst_test::stored_frame(noise_dsd(2 * 4704, 9).data(), 2 * 4704)));

	// DSF, DSDIFF and SACD images.
	seed("dsf", test_files::dsf_tagged(test_files::id3_tag({test_files::id3_text("TIT2", {"A title"})})));
	seed("dsf", test_files::dsf_tagged({}, 4));
	seed("sacd", with_first(1, test_files::dsdiff_plain(2, noise_dsd(2 * 4704 * 4, 11))));
	seed("sacd", with_first(1, test_files::dsdiff_dst(2, dst_frames, true)));
	// Rates that are no DSD's (refused before the frames are sized from them).
	seed("sacd", with_first(1, test_files::dsdiff_plain(6, noise_dsd(2 * 4704 * 4, 12), 0xFFFFFFF8u)));
	seed("sacd", with_first(1, test_files::dsdiff_dst(2, dst_frames, true, 2822400 * 3)));
	{
		// With a checksum behind each frame, one of them wrong.
		std::vector<uint32_t> crcs;
		for (size_t i = 0; i < dst_frames.size(); ++i) crcs.push_back((uint32_t)(0x9E3779B9u * (i + 1)));
		seed("sacd", with_first(1, test_files::dsdiff_dst(2, dst_frames, false, 2822400, &crcs)));
	}
	for (const bool dst : {false, true}) {
		sacd_test::ImageSpec spec;
		spec.dst = dst;
		for (int f = 0; f < 12; ++f) spec.frames.push_back(dst ? dst_frames[(size_t)f % dst_frames.size()] : noise_dsd(2 * 4704, 20 + f));
		spec.tracks = {{2, 4, "One", "Someone"}, {7, 5, "Two"}};
		const sacd_test::Image image = sacd_test::write_image(dst ? "seed-dst" : "seed-plain", spec);
		seed("sacd", with_first(0, read_file(image.path)));
	}
	{
		// Two areas; and the same with each area's table missing one of its two track lists (the
		// first area its second, the second area its first), which once left the second area with
		// the first one's list in freed memory.
		sacd_test::ImageSpec stereo, six;
		six.channels = 6;
		for (int f = 0; f < 12; ++f) {
			stereo.frames.push_back(noise_dsd(2 * 4704, 40 + f));
			six.frames.push_back(noise_dsd(6 * 4704, 60 + f));
		}
		stereo.tracks = six.tracks = {{2, 4, "One"}, {7, 5, "Two"}};
		const sacd_test::Image image = sacd_test::write_image("seed-two-areas", stereo, &six);
		Bytes disc = read_file(image.path);
		seed("sacd", with_first(0, disc));
		const auto sector = [&](uint32_t lsn) { return disc.begin() + (std::ptrdiff_t)lsn * SACD_LSN_SIZE; };
		std::fill(sector(sacd_test::kAreaTocSector + 2), sector(sacd_test::kAreaTocSector + 3), (uint8_t)0);
		std::copy(sector(sacd_test::kSecondAreaTocSector + 2), sector(sacd_test::kSecondAreaTocSector + 3), sector(sacd_test::kSecondAreaTocSector + 1));
		seed("sacd", with_first(0, disc));
	}

	// FLAC files with comments, a picture, both.
	seed("flac", test_files::flac_tagged({{"TITLE", "A title"}, {"ARTIST", "One"}, {"ARTIST", "Two"}, {"ALBUM", "Album"}}));
	seed("flac", test_files::flac_with({{4, test_files::vorbis_comments({{"TITLE", "x"}})}, {6, test_files::flac_picture(3, "image/png", "front", Bytes(64, 7))}, {1, Bytes(100, 0)}}));
	{
		// A disc in one file with its cue sheet block (a ripper's image), and the same behind an
		// ID3 tag.
		const Bytes pcm(6 * 44100 * 4, 1);
		const Bytes cue = test_files::flac_cue_block({{0, 1, "USABC7200001", true, false, {{0, 1}}},
		                                              {2 * 44100 - 10 * 588, 2, "", true, false, {{0, 0}, {10 * 588, 1}}},
		                                              {4 * 44100, 3, "", false, true, {{0, 1}}},
		                                              {6 * 44100, 170, "", true, false, {}}});
		Bytes f = test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4, test_files::vorbis_comments({{"ALBUM", "Album"}}));
		Bytes block = {5, (uint8_t)(cue.size() >> 16), (uint8_t)(cue.size() >> 8), (uint8_t)cue.size()};
		block.insert(block.end(), cue.begin(), cue.end());
		f.insert(f.begin() + 42, block.begin(), block.end());
		seed("flac", f);
		Bytes tagged = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 20};
		tagged.resize(30, 0);
		tagged.insert(tagged.end(), f.begin(), f.end());
		seed("flac", tagged);
	}
	{
		// The texts of tags of every kind, each file as small as it can be (nothing decodes these).
		using namespace test_files;
		const auto id3 = [](unsigned version) {
			return id3_tag({id3_frame("TIT2", {1, 0xFF, 0xFE, 'O', 0, 0, 0, 0xFE, 0xFF, 0, 'P'}, version), id3_frame("TPE1", {3, 'B', 0xC3, 0xB6}, version),
			                id3_frame("COMM", {0, 'e', 'n', 'g', 'a', 0, 'b'}, version), id3_frame("TXXX", {2, 0, 'a', 0, 0, 0, 'b'}, version)}, version);
		};
		seed("tag_texts", wav_with_info({{"INAM", "Old"}, {"IART", "Bj\xF6rk"}, {"ICMT", "odd"}}));
		for (const unsigned version : {3u, 4u}) seed("tag_texts", mp3_tagged(id3(version), 1));
		seed("tag_texts", Bytes{'I', 'D', '3', 2, 0, 0, 0, 0, 0, 10, 'T', 'T', '2', 0, 0, 4, 0, 'O', 'l', 'd'});
		seed("tag_texts", dsdiff_tagged("One", "Two", id3(4)));
		Bytes behind = {0, 0, 0x55, 'x'};                        // a tag behind something else
		const Bytes mp3 = mp3_tagged(id3(3), 1);
		behind.insert(behind.end(), mp3.begin(), mp3.end());
		seed("tag_texts", behind);
		seed("tag_texts", flac_tagged({{"TITLE", "A title"}, {"ARTIST", "One"}}));
		Bytes ape = {'A', 'P', 'E', 'T', 'A', 'G', 'E', 'X'}, items;
		put_le(items, 3, 4), put_le(items, 0, 4), put_text(items, "Title"), items.push_back(0), put_text(items, "a"), items.push_back(0), put_text(items, "b");
		put_le(ape, 2000, 4), put_le(ape, items.size() + 32, 4), put_le(ape, 1, 4), put_le(ape, 0x80000000u, 4), put_le(ape, 0, 8);
		items.insert(items.end(), ape.begin(), ape.end());
		seed("tag_texts", items);
		const auto page = [](Bytes& out, const Bytes& packet) {
			put_text(out, "OggS"), put_le(out, 0, 8), put_le(out, 0, 2), put_le(out, 7, 4), put_le(out, 0, 8), out.push_back(1), out.push_back((uint8_t)packet.size());
			out.insert(out.end(), packet.begin(), packet.end());
		};
		for (const char* codec : {"OpusHead", "\x01vorbis", "Speex   ", "\x7F" "FLAC"}) {
			Bytes ogg, first, second;
			put_text(first, codec);
			put_text(second, codec[0] == 'O' ? "OpusTags" : codec[0] == 1 ? "\x03vorbis" : "");
			if (codec[0] == 0x7F) second = {4, 0, 0, 0};
			const Bytes comments = vorbis_comments({{"TITLE", "x"}, {"ARTIST", "y"}});
			second.insert(second.end(), comments.begin(), comments.end());
			page(ogg, first), page(ogg, second);
			seed("tag_texts", ogg);
		}
		const auto atom = [](const char* name, const Bytes& content) {
			Bytes out;
			put_be(out, content.size() + 8, 4), put_text(out, name), out.insert(out.end(), content.begin(), content.end());
			return out;
		};
		const auto all = [](std::initializer_list<Bytes> parts) {
			Bytes out;
			for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
			return out;
		};
		const Bytes data = atom("data", {0, 0, 0, 1, 0, 0, 0, 0, 'O', 'l', 'd'});
		const Bytes own = atom("----", all({atom("mean", {0, 0, 0, 0, 'c', 'o', 'm'}), atom("name", {0, 0, 0, 0, 'O', 'w', 'n'}), data}));
		seed("tag_texts", all({atom("ftyp", {'M', '4', 'A', ' '}), atom("moov", atom("udta", atom("meta", all({{0, 0, 0, 0}, atom("ilst", all({atom("\xA9nam", data), own, atom("trkn", atom("data", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 12, 0, 0})), atom("gnre", atom("data", {0, 0, 0, 0, 0, 0, 0, 0, 0, 18})), atom("cpil", atom("data", {0, 0, 0, 21, 0, 0, 0, 0, 1}))}))}))))}));
	}
	// Correction filters as WAV: float and 24-bit.
	std::vector<float> impulse(512, 0.f);
	impulse[10] = 1.f;
	impulse[11] = -0.3f;
	seed("correction", test_files::wav_float(2, 44100, [&] {
		std::vector<float> both;
		for (float v : impulse) both.push_back(v), both.push_back(v * 0.9f);
		return both;
	}()));
	Bytes s24;
	for (int i = 0; i < 256; ++i) {
		const int v = i == 5 ? 0x7FFFFF : (i * 977) % 2000 - 1000;
		s24.push_back((uint8_t)v), s24.push_back((uint8_t)(v >> 8)), s24.push_back((uint8_t)(v >> 16));
	}
	seed("correction", test_files::wav(1, 48000, 24, s24));
	// What the scanner's helpers answer, of each kind.
	{
		arietta::FileRecord record;
		record.has_picture = true;
		for (int t = 0; t < 2; ++t) {
			arietta::TrackRecord track;
			track.subtrack = t;
			track.area = t;
			track.tags.title = "Title " + std::to_string(t);
			track.tags.artists = {"One", "Two"};
			track.isrc = "XX0000000000";
			track.from = t * 100.5;
			record.tracks.push_back(track);
		}
		seed("probe", with_first(0, bytes_of(arietta::pack(record))));
		arietta::FileRecord broken;
		broken.problem = "could not be read";
		seed("probe", with_first(0, bytes_of(arietta::pack(broken))));
		arietta::LoudnessResult loudness;
		loudness.ok = true;
		loudness.lufs = -14.2;
		loudness.blocks = {0.1f, 0.2f, 0.3f};
		seed("probe", with_first(1, bytes_of(arietta::pack(loudness))));
		arietta::Lyrics lyrics = arietta::parse_lyrics("[00:01.00]One\n[00:02.50]Two\n");
		lyrics.from = "the file's tags";
		seed("probe", with_first(2, bytes_of(arietta::pack(lyrics))));
		arietta::NamesWrite names;
		names.ok = true;
		names.file = "/music/a.flac";
		names.copy = "/music/.arietta-a.writing.flac";
		names.written = {"title", "artist"};
		seed("probe", with_first(3, bytes_of(arietta::pack(names))));
		arietta::ConvertResult converted;
		converted.ok = true;
		converted.made = "Opus 160k";
		converted.seconds = 215.5;
		converted.notes = {"12 sample(s) were clipped"};
		seed("probe", with_first(4, bytes_of(arietta::pack(converted))));
	}
	std::printf("seeds written to %s\n", out.c_str());
	return 0;
}
