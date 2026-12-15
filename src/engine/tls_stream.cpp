// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/tls_stream.h"

#include <algorithm>
#include <chrono>

#if ARIETTA_HAVE_OPENSSL
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#endif

namespace arietta {

#if ARIETTA_HAVE_OPENSSL

struct TlsStream::State {
	SSL_CTX* ctx = nullptr;
	SSL* ssl = nullptr;
	BIO* in = nullptr;                             // what came, for OpenSSL to read (owned by `ssl`)
	BIO* out = nullptr;                            // what OpenSSL wrote, to be sent (owned by `ssl`)
	~State() {
		if (ssl) SSL_free(ssl);
		if (ctx) SSL_CTX_free(ctx);
	}
};

namespace {

using Clock = std::chrono::steady_clock;

int left_of(Clock::time_point until) {
	return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count());
}

std::string openssl_error() {
	const unsigned long e = ERR_get_error();
	if (!e) return "the encrypted connection failed";
	char text[256];
	ERR_error_string_n(e, text, sizeof text);
	return text;
}

}  // namespace

TlsStream::~TlsStream() = default;

bool TlsStream::flush(int timeout_ms) {
	char buffer[16384];
	for (;;) {
		const int n = BIO_read(s_->out, buffer, sizeof buffer);
		if (n <= 0) return true;
		if (!tcp_.write_all(buffer, (size_t)n, timeout_ms)) {
			broken_ = true;
			return false;
		}
	}
}

bool TlsStream::fill(int timeout_ms) {
	char buffer[16384];
	const long got = tcp_.read(buffer, sizeof buffer, timeout_ms);
	if (got == 0) {
		broken_ = true;                            // the other side has closed
		return false;
	}
	if (got < 0) return false;
	BIO_write(s_->in, buffer, (int)got);
	return true;
}

bool TlsStream::handshake(bool server, int timeout_ms, std::string* error) {
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	for (;;) {
		ERR_clear_error();
		const int r = server ? SSL_accept(s_->ssl) : SSL_connect(s_->ssl);
		if (!flush(left_of(until))) break;
		if (r == 1) return true;
		const int e = SSL_get_error(s_->ssl, r);
		if (e != SSL_ERROR_WANT_READ) {
			if (error) *error = openssl_error();
			return false;
		}
		if (left_of(until) == 0 || !fill(left_of(until))) break;
	}
	if (error) *error = broken_ ? "the device closed the connection" : "the device did not answer in time";
	return false;
}

std::unique_ptr<TlsStream> TlsStream::connect(const std::string& host, uint16_t port, int timeout_ms, std::string* error) {
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	std::unique_ptr<TlsStream> t(new TlsStream);
	t->tcp_ = net::connect_to(host, port, timeout_ms, error);
	if (!t->tcp_.valid()) return nullptr;
	t->s_ = std::make_unique<State>();
	t->s_->ctx = SSL_CTX_new(TLS_client_method());
	if (!t->s_->ctx) {
		if (error) *error = openssl_error();
		return nullptr;
	}
	SSL_CTX_set_min_proto_version(t->s_->ctx, TLS1_2_VERSION);
	SSL_CTX_set_verify(t->s_->ctx, SSL_VERIFY_NONE, nullptr);     // see the head of tls_stream.h
	t->s_->ssl = SSL_new(t->s_->ctx);
	t->s_->in = BIO_new(BIO_s_mem());
	t->s_->out = BIO_new(BIO_s_mem());
	if (!t->s_->ssl || !t->s_->in || !t->s_->out) {
		if (t->s_->in) BIO_free(t->s_->in);
		if (t->s_->out) BIO_free(t->s_->out);
		if (error) *error = openssl_error();
		return nullptr;
	}
	SSL_set_bio(t->s_->ssl, t->s_->in, t->s_->out);
	SSL_set_connect_state(t->s_->ssl);
	if (!t->handshake(false, left_of(until), error)) return nullptr;
	return t;
}

std::unique_ptr<TlsStream> TlsStream::accept(net::Stream connection, const std::string& certificate, const std::string& key, int timeout_ms, std::string* error) {
	std::unique_ptr<TlsStream> t(new TlsStream);
	t->tcp_ = std::move(connection);
	t->s_ = std::make_unique<State>();
	t->s_->ctx = SSL_CTX_new(TLS_server_method());
	if (!t->s_->ctx) return nullptr;
	BIO* c = BIO_new_mem_buf(certificate.data(), (int)certificate.size());
	BIO* k = BIO_new_mem_buf(key.data(), (int)key.size());
	X509* x = c ? PEM_read_bio_X509(c, nullptr, nullptr, nullptr) : nullptr;
	EVP_PKEY* p = k ? PEM_read_bio_PrivateKey(k, nullptr, nullptr, nullptr) : nullptr;
	const bool ok = x && p && SSL_CTX_use_certificate(t->s_->ctx, x) == 1 && SSL_CTX_use_PrivateKey(t->s_->ctx, p) == 1;
	if (x) X509_free(x);
	if (p) EVP_PKEY_free(p);
	if (c) BIO_free(c);
	if (k) BIO_free(k);
	if (!ok) {
		if (error) *error = openssl_error();
		return nullptr;
	}
	t->s_->ssl = SSL_new(t->s_->ctx);
	t->s_->in = BIO_new(BIO_s_mem());
	t->s_->out = BIO_new(BIO_s_mem());
	SSL_set_bio(t->s_->ssl, t->s_->in, t->s_->out);
	SSL_set_accept_state(t->s_->ssl);
	if (!t->handshake(true, timeout_ms, error)) return nullptr;
	return t;
}

bool TlsStream::make_certificate(std::string& certificate, std::string& key, const std::string& host) {
	EVP_PKEY* p = EVP_EC_gen("P-256");
	X509* x = X509_new();
	bool ok = p && x;
	if (ok) {
		ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
		X509_gmtime_adj(X509_getm_notBefore(x), -3600);
		X509_gmtime_adj(X509_getm_notAfter(x), 3600L * 24);
		X509_set_pubkey(x, p);
		X509_NAME* name = X509_NAME_new();
		X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)(host.empty() ? "Test Cast" : host.c_str()), -1, -1, 0);
		X509_set_subject_name(x, name);
		X509_set_issuer_name(x, name);
		X509_NAME_free(name);
		if (!host.empty()) {
			// An address by number is named as one (a client compares it with an IP entry only).
			const bool number = host.find_first_not_of("0123456789.") == std::string::npos || host.find(':') != std::string::npos;
			X509_EXTENSION* also = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, ((number ? "IP:" : "DNS:") + host).c_str());
			ok = also && X509_add_ext(x, also, -1) == 1;
			if (also) X509_EXTENSION_free(also);
		}
		ok = ok && X509_sign(x, p, EVP_sha256()) > 0;
	}
	if (ok) {
		BIO* c = BIO_new(BIO_s_mem());
		BIO* k = BIO_new(BIO_s_mem());
		ok = PEM_write_bio_X509(c, x) == 1 && PEM_write_bio_PrivateKey(k, p, nullptr, nullptr, 0, nullptr, nullptr) == 1;
		char* data = nullptr;
		long n = BIO_get_mem_data(c, &data);
		certificate.assign(data, (size_t)n);
		n = BIO_get_mem_data(k, &data);
		key.assign(data, (size_t)n);
		BIO_free(c);
		BIO_free(k);
	}
	if (x) X509_free(x);
	if (p) EVP_PKEY_free(p);
	return ok;
}

long TlsStream::read(void* to, size_t n, int timeout_ms) {
	if (broken_) return -1;
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	for (;;) {
		ERR_clear_error();
		const int r = SSL_read(s_->ssl, to, (int)std::min<size_t>(n, 1 << 20));
		flush(left_of(until));                     // (a key update asks for an answer)
		if (r > 0) return r;
		const int e = SSL_get_error(s_->ssl, r);
		if (e == SSL_ERROR_ZERO_RETURN) return 0;
		if (e != SSL_ERROR_WANT_READ) {
			broken_ = true;
			return -1;
		}
		if (!fill(left_of(until))) return broken_ ? 0 : -1;
	}
}

bool TlsStream::readable(int timeout_ms) const { return broken_ || tcp_.readable(timeout_ms); }

bool TlsStream::write_all(const void* from, size_t n, int timeout_ms) {
	if (broken_) return false;
	ERR_clear_error();
	size_t done = 0;
	while (done < n) {
		const int r = SSL_write(s_->ssl, (const char*)from + done, (int)std::min<size_t>(n - done, 1 << 20));
		if (r <= 0) {
			broken_ = true;
			return false;
		}
		done += (size_t)r;
	}
	return flush(timeout_ms);
}

#else

struct TlsStream::State {};

TlsStream::~TlsStream() = default;

std::unique_ptr<TlsStream> TlsStream::connect(const std::string&, uint16_t, int, std::string* error) {
	if (error) *error = "this Arietta was built without OpenSSL, which an encrypted connection needs";
	return nullptr;
}

std::unique_ptr<TlsStream> TlsStream::accept(net::Stream, const std::string&, const std::string&, int, std::string* error) {
	if (error) *error = "this Arietta was built without OpenSSL";
	return nullptr;
}

bool TlsStream::make_certificate(std::string&, std::string&, const std::string&) { return false; }
long TlsStream::read(void*, size_t, int) { return -1; }
bool TlsStream::readable(int) const { return false; }
bool TlsStream::write_all(const void*, size_t, int) { return false; }
bool TlsStream::handshake(bool, int, std::string*) { return false; }
bool TlsStream::flush(int) { return false; }
bool TlsStream::fill(int) { return false; }

#endif

}  // namespace arietta
