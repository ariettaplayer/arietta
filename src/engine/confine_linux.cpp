// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Confining a helper on Linux: a seccomp filter that refuses the calls a reader of files never
// needs, and Landlock's rule that a helper which only reads writes nothing anywhere. A deny list,
// not a list of what is allowed: FFmpeg, TagLib and the C library call what they call, and a
// call left off an allow list would end a helper on some system's libraries; what is refused here
// is what reaches beyond the process.
#include "engine/confine.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

// LeakSanitizer looks at the threads when the program ends from a tracer that shares its memory
// (clone with CLONE_VM) and attaches to them (ptrace): a build with the sanitizers, which is never
// shipped, keeps both.
#if defined(__SANITIZE_ADDRESS__)
#define ARIETTA_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(leak_sanitizer)
#define ARIETTA_SANITIZED 1
#endif
#endif
#ifndef ARIETTA_SANITIZED
#define ARIETTA_SANITIZED 0
#endif

namespace arietta {

namespace {

#if defined(__x86_64__)
constexpr uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr uint32_t kArch = AUDIT_ARCH_AARCH64;
#elif defined(__riscv) && __riscv_xlen == 64
constexpr uint32_t kArch = AUDIT_ARCH_RISCV64;
#else
constexpr uint32_t kArch = 0;   // not known here: no filter
#endif

// The calls refused (with EPERM): making sockets (so no network: the helper's own input and output
// it has already), starting programs, tracing or reading other processes, io_uring (its calls
// pass by a filter), and what changes the system or the process's view of it.
const std::vector<long>& refused() {
	static const std::vector<long> calls = {
		__NR_socket, __NR_socketpair, __NR_connect, __NR_bind, __NR_listen, __NR_accept, __NR_accept4,
		__NR_execve, __NR_execveat, __NR_process_vm_readv, __NR_process_vm_writev,
		__NR_mount, __NR_umount2, __NR_pivot_root, __NR_chroot, __NR_setns, __NR_unshare,
		__NR_bpf, __NR_perf_event_open, __NR_userfaultfd, __NR_keyctl, __NR_add_key, __NR_request_key,
		__NR_kexec_load, __NR_init_module, __NR_finit_module, __NR_delete_module, __NR_personality,
		__NR_mknodat, __NR_tkill,
#ifdef __NR_fork
		__NR_fork,
#endif
#ifdef __NR_vfork
		__NR_vfork,
#endif
#ifdef __NR_mknod
		__NR_mknod,
#endif
#ifdef __NR_kexec_file_load
		__NR_kexec_file_load,
#endif
#ifdef __NR_io_uring_setup
		__NR_io_uring_setup, __NR_io_uring_enter, __NR_io_uring_register,
#endif
#ifdef __NR_open_by_handle_at
		__NR_open_by_handle_at,
#endif
#ifdef __NR_pidfd_open
		__NR_pidfd_open,
#endif
#ifdef __NR_pidfd_getfd
		__NR_pidfd_getfd,
#endif
#ifdef __NR_pidfd_send_signal
		__NR_pidfd_send_signal,
#endif
	};
	return calls;
}

bool filter_calls() {
	if (kArch == 0) return false;
	const auto self = (uint32_t)getpid();
	std::vector<sock_filter> f;
	const auto add = [&](sock_filter s) { f.push_back(s); };
	const auto field = [](size_t offset) -> sock_filter { return BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offset); };
	const uint32_t no = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);
	// Another kind of call than the process's own (on x86-64, i386's by int 0x80): ended.
	add(field(offsetof(seccomp_data, arch)));
	add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kArch, 1, 0));
	add(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
	add(field(offsetof(seccomp_data, nr)));
#if defined(__x86_64__)
	add(BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1));   // x32's calls
	add(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
#endif
	if (!ARIETTA_SANITIZED) {
		add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_ptrace, 0, 1));
		add(BPF_STMT(BPF_RET | BPF_K, no));
	}
	for (long nr : refused()) {
		add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)nr, 0, 1));
		add(BPF_STMT(BPF_RET | BPF_K, no));
	}
	// clone3 says "not here", so that the C library makes its threads with clone, whose flags a
	// filter can see (clone3 passes them in memory).
#ifdef __NR_clone3
	add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_clone3, 0, 1));
	add(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA)));
#endif
	// clone: threads only (a new process would be one the filter does not hold back less).
	add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)__NR_clone, 0, 3));
	add(field(offsetof(seccomp_data, args[0])));
	add(BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, ARIETTA_SANITIZED ? CLONE_THREAD | CLONE_VM : CLONE_THREAD, 1, 0));
	add(BPF_STMT(BPF_RET | BPF_K, no));
	add(field(offsetof(seccomp_data, nr)));
	// Signals: to itself only (abort, a thread of its own), never to the program that started it.
	for (long nr : {(long)__NR_kill, (long)__NR_tgkill}) {
		add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)nr, 0, 4));
		add(field(offsetof(seccomp_data, args[0])));
		add(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, self, 1, 0));
		add(BPF_STMT(BPF_RET | BPF_K, no));
		add(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
	}
	add(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
	sock_fprog program{(unsigned short)f.size(), f.data()};
	return syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, 0, &program) == 0;
}

// Landlock, by its numbers (stable: the kernel's interface), so that headers of any age do.
bool files_beneath(const std::vector<std::string>& write_in) {
#if defined(__NR_landlock_create_ruleset) && defined(__NR_landlock_add_rule) && defined(__NR_landlock_restrict_self)
	const long abi = syscall(__NR_landlock_create_ruleset, nullptr, 0, 1u /* VERSION */);
	if (abi < 1) return false;
	struct {
		uint64_t fs = 0, net = 0, scoped = 0;
	} attr;
	// Every right to change a file system: writing a file, making, removing and renaming anything,
	// and running a program; held nowhere but beneath the folders given. Reading is not handled,
	// so it stays.
	attr.fs = (1ull << 0) | (1ull << 1) | (1ull << 4) | (1ull << 5) | (1ull << 6) | (1ull << 7) | (1ull << 8) | (1ull << 9) | (1ull << 10) |
	          (1ull << 11) | (1ull << 12);
	// What holds beneath them: writing, making and removing files and folders (a copy beside the
	// file, the converter's files and folders), never a device, a socket, a pipe or a link.
	uint64_t there = (1ull << 1) | (1ull << 4) | (1ull << 5) | (1ull << 7) | (1ull << 8);
	if (abi >= 2) attr.fs |= 1ull << 13, there |= 1ull << 13;   // moving a file to another folder
	if (abi >= 3) attr.fs |= 1ull << 14, there |= 1ull << 14;   // making a file shorter
	size_t size = sizeof(uint64_t);
	if (abi >= 4) {
		attr.net = (1ull << 0) | (1ull << 1);   // TCP: no port taken, none connected to
		size = 2 * sizeof(uint64_t);
	}
	if (abi >= 6) {
		attr.scoped = (1ull << 0) | (1ull << 1);   // no abstract sockets or signals outside
		size = 3 * sizeof(uint64_t);
	}
	const long ruleset = syscall(__NR_landlock_create_ruleset, &attr, size, 0u);
	if (ruleset < 0) return false;
	for (const std::string& folder : write_in) {
		const int fd = open(folder.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
		if (fd < 0) continue;   // not there: nothing can be written there either
		struct __attribute__((packed)) {
			uint64_t allowed;
			int32_t parent;
		} beneath{there, fd};
		syscall(__NR_landlock_add_rule, (int)ruleset, 1 /* PATH_BENEATH */, &beneath, 0u);
		close(fd);
	}
	const bool done = syscall(__NR_landlock_restrict_self, (int)ruleset, 0u) == 0;
	close((int)ruleset);
	return done;
#else
	return false;
#endif
}

}  // namespace

Confined confine_helper(const std::vector<std::string>& write_in) {
	Confined c;
	// Needed by both, and of use by itself: nothing it starts may gain rights its maker had not.
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return c;
	c.files = files_beneath(outermost_folders(write_in));
	c.calls = filter_calls();
	return c;
}

}  // namespace arietta
