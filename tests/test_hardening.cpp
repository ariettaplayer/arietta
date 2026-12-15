// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The programs are built hardened (ARIETTA_HARDEN in CMakeLists.txt): their relocations read-only
// once they are bound, all bound at the start, no stack that can be run, the stack protector,
// calls of the C library fortified where the sizes are known. Read from the programs themselves:
// this test program, and the helper that reads untrusted files (arietta-probe).
#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#if defined(__linux__)
#include <elf.h>
#endif

namespace {

#if defined(__linux__) && !defined(ARIETTA_NOT_HARDENED)
struct Look {
	bool relro = false, bind_now = false, stack_runs = true, stack_protector = false;
	std::set<std::string> fortified;   // the C library's checking forms it calls (__memcpy_chk, ...)
	std::string problem;
};

Look look_at(const std::string& path) {
	Look l;
	std::ifstream f(path, std::ios::binary);
	const auto at = [&](uint64_t offset, void* to, size_t size) {
		f.clear();
		f.seekg((std::streamoff)offset);
		return (bool)f.read((char*)to, (std::streamsize)size);
	};
	Elf64_Ehdr eh{};
	if (!at(0, &eh, sizeof eh) || std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64) {
		l.problem = "not a 64-bit ELF file";
		return l;
	}
	std::vector<Elf64_Phdr> ph(eh.e_phnum);
	if (!at(eh.e_phoff, ph.data(), ph.size() * sizeof(Elf64_Phdr))) l.problem = "its program headers cannot be read";
	for (const Elf64_Phdr& p : ph) {
		if (p.p_type == PT_GNU_RELRO) l.relro = true;
		if (p.p_type == PT_GNU_STACK) l.stack_runs = (p.p_flags & PF_X) != 0;
		if (p.p_type != PT_DYNAMIC) continue;
		std::vector<Elf64_Dyn> dynamic(p.p_filesz / sizeof(Elf64_Dyn));
		if (!at(p.p_offset, dynamic.data(), dynamic.size() * sizeof(Elf64_Dyn))) l.problem = "its dynamic section cannot be read";
		for (const Elf64_Dyn& d : dynamic)
			if (d.d_tag == DT_BIND_NOW || (d.d_tag == DT_FLAGS && (d.d_un.d_val & DF_BIND_NOW)) || (d.d_tag == DT_FLAGS_1 && (d.d_un.d_val & DF_1_NOW)))
				l.bind_now = true;
	}
	std::vector<Elf64_Shdr> sh(eh.e_shnum);
	if (!at(eh.e_shoff, sh.data(), sh.size() * sizeof(Elf64_Shdr))) l.problem = "its section headers cannot be read";
	for (const Elf64_Shdr& s : sh) {
		if (s.sh_type != SHT_DYNSYM || s.sh_link >= sh.size()) continue;
		std::string names(sh[s.sh_link].sh_size, '\0');
		std::vector<Elf64_Sym> symbols(s.sh_size / sizeof(Elf64_Sym));
		if (!at(sh[s.sh_link].sh_offset, names.data(), names.size()) || !at(s.sh_offset, symbols.data(), symbols.size() * sizeof(Elf64_Sym))) {
			l.problem = "its symbols cannot be read";
			continue;
		}
		for (const Elf64_Sym& symbol : symbols) {
			if (symbol.st_name >= names.size()) continue;
			const std::string name(names.c_str() + symbol.st_name);
			if (name == "__stack_chk_fail") l.stack_protector = true;
			else if (name.size() > 6 && name.starts_with("__") && name.ends_with("_chk")) l.fortified.insert(name);
		}
	}
	return l;
}
#endif

}  // namespace

TEST(Hardening, TheProgramsAreBuiltHardened) {
#if !defined(__linux__)
	GTEST_SKIP() << "the build's hardening is for Linux (Windows' programs have ASLR and DEP from its linker)";
#elif defined(ARIETTA_NOT_HARDENED)
	GTEST_SKIP() << "built without ARIETTA_HARDEN (a Debug, sanitizer or fuzzing build, or switched off)";
#else
	if (std::getenv("ARIETTA_TEST_EMULATED")) GTEST_SKIP() << "under an emulator this program is the emulator";
	for (const std::string& path : {std::string("/proc/self/exe"), std::string(ARIETTA_PROBE_PATH)}) {
		SCOPED_TRACE(path);
		const Look l = look_at(path);
		ASSERT_EQ(l.problem, "");
		EXPECT_TRUE(l.relro);
		EXPECT_TRUE(l.bind_now);
		EXPECT_FALSE(l.stack_runs);
		EXPECT_TRUE(l.stack_protector);
		EXPECT_FALSE(l.fortified.empty());
	}
#endif
}
