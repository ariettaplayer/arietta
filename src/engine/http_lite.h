// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// As much of HTTP as talking to a network player takes: asking a device for its description
// and telling it what to do (a request, an answer, the connection closed), and reading what a
// device asks of us when it comes to fetch audio. Plain HTTP only: these are devices on the
// listener's own network, and they speak nothing else.
//
// Everything that arrives is somebody else's text: lengths are bounded, and what does not
// have the shape it should is no request and no answer.
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "engine/net.h"

namespace arietta {

struct Url {
	bool ok = false;
	std::string host;
	uint16_t port = 80;
	std::string path = "/";            // with what follows a "?"
};
// "http://192.168.1.20:8080/a/b?c" in its parts. Not ok for anything that is not plain HTTP.
Url parse_url(const std::string& url);
// An address that stands in a document, made whole: "/control" in a document that came from
// "http://host:8080/desc/device.xml" is "http://host:8080/control".
std::string join_url(const std::string& document, const std::string& address);

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpAnswer {
	int status = 0;
	std::map<std::string, std::string> headers;        // names in small letters
	std::string body;
	std::string own_address;           // this computer's address on the way to that device
};
// One request and its answer. False, with the reason, if the device could not be reached or
// what came back was no answer. `body` empty and method "GET": nothing is sent along.
bool http_ask(const std::string& method, const std::string& url, const HttpHeaders& headers, const std::string& body, HttpAnswer& answer, int timeout_ms = 5000,
              std::string* error = nullptr);

struct HttpRequest {
	std::string method, target;        // "GET", "/stream/abc.wav"
	std::map<std::string, std::string> headers;        // names in small letters
	std::string body;
};
// What somebody who connected asks. False if nothing that is a request came within the time.
// `largest_body`: a request with a longer body is not read (8 MiB at the most in any case).
bool read_request(net::Stream& from, HttpRequest& request, int timeout_ms = 5000, size_t largest_body = 8 << 20);

// The pieces of the above, for tests and fuzzing: the head of a request or an answer (without
// the empty line that ends it), and a body sent in chunks (false where it cannot be one;
// `complete` once its last chunk is there).
bool parse_request_head(const std::string& head, HttpRequest& request);
bool parse_answer_head(const std::string& head, HttpAnswer& answer);
bool http_unchunk(const std::string& raw, std::string& body, bool& complete);
// The beginning of an answer: the status line and these headers, with the empty line that ends them.
std::string http_head(int status, const HttpHeaders& headers);

}  // namespace arietta
