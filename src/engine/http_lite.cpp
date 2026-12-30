// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/http_lite.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>

namespace arietta {

namespace {

constexpr size_t kLargestHead = 64 << 10;
constexpr size_t kLargestBody = 8 << 20;

std::string lower(std::string s) {
	for (char& c : s) c = (char)std::tolower((unsigned char)c);
	return s;
}

std::string trimmed(const std::string& s) {
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) ++a;
	while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
	return s.substr(a, b - a);
}

// The lines of a head after its first, as names and values.
std::map<std::string, std::string> headers_of(const std::string& head, size_t from) {
	std::map<std::string, std::string> out;
	while (from < head.size()) {
		size_t end = head.find("\r\n", from);
		if (end == std::string::npos) end = head.size();
		const std::string line = head.substr(from, end - from);
		const size_t colon = line.find(':');
		if (colon != std::string::npos) out[lower(trimmed(line.substr(0, colon)))] = trimmed(line.substr(colon + 1));
		from = end + 2;
	}
	return out;
}

struct Deadline {
	std::chrono::steady_clock::time_point at;
	explicit Deadline(int ms) : at(std::chrono::steady_clock::now() + std::chrono::milliseconds(ms)) {}
	int left() const { return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(at - std::chrono::steady_clock::now()).count()); }
};

// Reads until the empty line that ends a head. `rest`: what came after it in the same pieces.
bool read_head(net::Stream& from, std::string& head, std::string& rest, const Deadline& until) {
	std::string got;
	char buffer[4096];
	size_t looked = 0;                 // where the end can begin: what came before has been looked through
	for (;;) {
		const size_t end = got.find("\r\n\r\n", looked);
		looked = got.size() < 3 ? 0 : got.size() - 3;
		if (end != std::string::npos) {
			head = got.substr(0, end);
			rest = got.substr(end + 4);
			return true;
		}
		if (got.size() > kLargestHead || until.left() == 0) return false;
		const long n = from.read(buffer, sizeof buffer, until.left());
		if (n <= 0) return false;
		got.append(buffer, (size_t)n);
	}
}

// The rest of a body of a known length.
bool read_exactly(net::Stream& from, std::string& body, size_t length, const Deadline& until) {
	char buffer[16384];
	while (body.size() < length) {
		if (until.left() == 0) return false;
		const long n = from.read(buffer, std::min(sizeof buffer, length - body.size()), until.left());
		if (n <= 0) return false;
		body.append(buffer, (size_t)n);
	}
	return true;
}

// A body that comes in pieces, each with its length in front (in sixteens), ended by a piece of none.
// Goes on from `at` (where the pieces taken so far end), adding to `body`.
bool unchunk_more(const std::string& raw, size_t& at, std::string& body, bool& complete) {
	complete = false;
	for (;;) {
		const size_t line = raw.find("\r\n", at);
		if (line == std::string::npos) return true;                      // not all of it is here yet
		char* end = nullptr;
		const unsigned long length = std::strtoul(raw.c_str() + at, &end, 16);
		if (end == raw.c_str() + at || length > kLargestBody) return false;
		if (length == 0) {
			complete = true;
			return true;
		}
		if (raw.size() < line + 2 + length + 2) return true;
		body.append(raw, line + 2, length);
		at = line + 2 + length + 2;
		if (body.size() > kLargestBody) return false;
	}
}

}  // namespace

bool http_unchunk(const std::string& raw, std::string& body, bool& complete) {
	size_t at = 0;
	body.clear();
	return unchunk_more(raw, at, body, complete);
}

namespace {

const char* words_for(int status) {
	switch (status) {
	case 200: return "OK";
	case 206: return "Partial Content";
	case 400: return "Bad Request";
	case 404: return "Not Found";
	case 405: return "Method Not Allowed";
	case 416: return "Range Not Satisfiable";
	case 503: return "Service Unavailable";
	case 500: return "Internal Server Error";
	default: return "Status";
	}
}

}  // namespace

Url parse_url(const std::string& url) {
	Url u;
	const std::string scheme = "http://";
	if (lower(url.substr(0, scheme.size())) != scheme) return u;
	const size_t begin = scheme.size();
	const size_t slash = url.find('/', begin);
	std::string where = url.substr(begin, slash == std::string::npos ? std::string::npos : slash - begin);
	if (where.empty() || where.find('@') != std::string::npos) return u;
	const size_t colon = where.rfind(':');
	if (colon != std::string::npos) {
		const long port = std::strtol(where.c_str() + colon + 1, nullptr, 10);
		if (port <= 0 || port > 65535) return u;
		u.port = (uint16_t)port;
		where.resize(colon);
	}
	u.host = where;
	u.path = slash == std::string::npos ? "/" : url.substr(slash);
	u.ok = !u.host.empty() && u.path.find_first_of("\r\n ") == std::string::npos;
	return u;
}

std::string join_url(const std::string& document, const std::string& address) {
	if (lower(address.substr(0, 7)) == "http://") return address;
	const Url base = parse_url(document);
	if (!base.ok || address.empty()) return {};
	const std::string root = "http://" + base.host + ":" + std::to_string(base.port);
	if (address[0] == '/') return root + address;
	// Beside the document.
	std::string folder = base.path.substr(0, base.path.find('?'));
	folder.resize(folder.rfind('/') + 1);
	return root + folder + address;
}

bool http_ask(const std::string& method, const std::string& url, const HttpHeaders& headers, const std::string& body, HttpAnswer& answer, int timeout_ms, std::string* error) {
	answer = HttpAnswer{};
	const auto no = [&](const std::string& why) {
		if (error) *error = why;
		return false;
	};
	const Url to = parse_url(url);
	if (!to.ok) return no("\"" + url + "\" is no address of a device on the network");
	// Nothing of what is asked may end the line it stands in (a device's description could
	// otherwise make a request of its own shape out of a header).
	const auto plain = [](std::string_view text) { return text.find_first_of(std::string_view("\r\n\0", 3)) == std::string_view::npos; };
	if (method.empty() || method.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ-") != std::string::npos || !plain(to.path))
		return no("\"" + method + " " + url + "\" is no request that can be sent");
	for (const auto& [name, value] : headers)
		if (name.empty() || name.find_first_of(" :") != std::string::npos || !plain(name) || !plain(value))
			return no("a header of the request to " + to.host + " is not one line");
	const Deadline until(timeout_ms);
	std::string why;
	net::Stream connection = net::connect_to(to.host, to.port, timeout_ms, &why);
	if (!connection.valid()) return no(why);
	answer.own_address = connection.own_address();
	std::string request = method + " " + to.path + " HTTP/1.1\r\nHost: " + to.host + ":" + std::to_string(to.port) + "\r\nConnection: close\r\n";
	for (const auto& [name, value] : headers) request += name + ": " + value + "\r\n";
	if (!body.empty() || method != "GET") request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
	request += "\r\n" + body;
	if (!connection.write_all(request.data(), request.size(), until.left())) return no(to.host + " did not take the question");
	std::string head, rest;
	if (!read_head(connection, head, rest, until)) return no(to.host + " did not answer");
	if (!parse_answer_head(head, answer)) return no(to.host + " answered something that is no answer");
	const auto length = answer.headers.find("content-length");
	const auto coding = answer.headers.find("transfer-encoding");
	if (coding != answer.headers.end() && lower(coding->second).find("chunked") != std::string::npos) {
		char buffer[16384];
		size_t taken = 0;                 // of `rest`: the pieces that are in the body (not gone through again at every read)
		for (;;) {
			bool complete = false;
			if (!unchunk_more(rest, taken, answer.body, complete)) return no(to.host + " answered something that is no answer");
			if (complete) break;
			const long n = until.left() > 0 ? connection.read(buffer, sizeof buffer, until.left()) : -1;
			if (n <= 0) break;                             // what is there is taken as it is
			rest.append(buffer, (size_t)n);
			if (rest.size() > 2 * kLargestBody) return no(to.host + " sent more than a device has to say");
		}
	} else if (length != answer.headers.end()) {
		const unsigned long wanted = std::strtoul(length->second.c_str(), nullptr, 10);
		if (wanted > kLargestBody) return no(to.host + " sent more than a device has to say");
		answer.body = rest.substr(0, wanted);
		if (!read_exactly(connection, answer.body, wanted, until)) return no(to.host + " broke off in the middle of its answer");
	} else {
		// Until it closes.
		answer.body = rest;
		char buffer[16384];
		while (answer.body.size() <= kLargestBody && until.left() > 0) {
			const long n = connection.read(buffer, sizeof buffer, until.left());
			if (n <= 0) break;
			answer.body.append(buffer, (size_t)n);
		}
	}
	return true;
}

bool parse_answer_head(const std::string& head, HttpAnswer& answer) {
	// "HTTP/1.1 200 OK"
	const size_t first_end = head.find("\r\n");
	const std::string first = head.substr(0, first_end);
	const size_t space = first.find(' ');
	if (first.compare(0, 5, "HTTP/") != 0 || space == std::string::npos) return false;
	answer.status = std::atoi(first.c_str() + space + 1);
	answer.headers = headers_of(head, first_end == std::string::npos ? head.size() : first_end + 2);
	return true;
}

bool parse_request_head(const std::string& head, HttpRequest& request) {
	request = HttpRequest{};
	const size_t first_end = head.find("\r\n");
	const std::string first = head.substr(0, first_end);
	const size_t a = first.find(' '), b = first.rfind(' ');
	if (a == std::string::npos || b == a || first.compare(b + 1, 5, "HTTP/") != 0) return false;
	request.method = first.substr(0, a);
	request.target = first.substr(a + 1, b - a - 1);
	request.headers = headers_of(head, first_end == std::string::npos ? head.size() : first_end + 2);
	return !request.method.empty() && !request.target.empty();
}

bool read_request(net::Stream& from, HttpRequest& request, int timeout_ms, size_t largest_body) {
	request = HttpRequest{};
	const Deadline until(timeout_ms);
	std::string head, rest;
	if (!read_head(from, head, rest, until) || !parse_request_head(head, request)) return false;
	const auto length = request.headers.find("content-length");
	if (length != request.headers.end()) {
		const unsigned long wanted = std::strtoul(length->second.c_str(), nullptr, 10);
		if (wanted > std::min(largest_body, kLargestBody)) return false;
		request.body = rest.substr(0, wanted);
		if (!read_exactly(from, request.body, wanted, until)) return false;
	}
	return true;
}

std::string http_head(int status, const HttpHeaders& headers) {
	std::string head = "HTTP/1.1 " + std::to_string(status) + " " + words_for(status) + "\r\n";
	for (const auto& [name, value] : headers) head += name + ": " + value + "\r\n";
	return head + "\r\n";
}

}  // namespace arietta
