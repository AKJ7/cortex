/**
 * @file test_inspect.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx expand`, `cx asm` and `cx debug`: rewritten commands, listings and debuggers.
 */
#include "test.hpp"

#include "cx/commands/inspect.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

using namespace cx;

namespace {

using Args = std::vector<std::string>;

const Args kGcc{"/usr/bin/g++", "-DCX_FEATURE_DEMO_JSON=1",
                "-I/inc",       "-O2",
                "-flto=auto",   "-MD",
                "-MT",          "x.o",
                "-MF",          "x.o.d",
                "-o",           "x.o",
                "-c",           "/src/a.cpp"};
const Args kClangPch{"clang++", "-Xclang", "-include-pch", "-Xclang", "/b/pch.pch", "-o", "a.o", "-c", "a.cpp"};
const Args kMsvc{"cl.exe", "/nologo", "/DX=1", "/GL", "/Fox.obj", "/Fdx.pdb", "/Yupch.h", "/Fpx.pch", "/c", "a.cpp"};

/// GCC's listing for `int square_it(int)` and `main` (ELF, with debug lines).
constexpr std::string_view kElf = R"(	.file	"a.cpp"
	.text
.Ltext0:
	.file 1 "a.cpp"
	.globl	_Z9square_iti
	.type	_Z9square_iti, @function
_Z9square_iti:
.LFB0:
	.loc 1 3 24
	.cfi_startproc
	movl	%edi, %eax
	imull	%edi, %eax
	ret
	.cfi_endproc
.LFE0:
	.size	_Z9square_iti, .-_Z9square_iti
	.globl	main
	.type	main, @function
main:
.LFB1:
	.loc 1 4 30
	call	_Z9square_iti
.L2:
	ret
	.size	main, .-main
	.section	.debug_info,"",@progbits
	.long	0x1234
	.section	.note.GNU-stack,"",@progbits
)";

/// Clang's listing on macOS: no `.type`/`.size`, an extra underscore.
constexpr std::string_view kMachO = R"(	.section	__TEXT,__text,regular,pure_instructions
	.globl	__Z9square_iti
__Z9square_iti:
	.cfi_startproc
	imull	%edi, %edi
	movl	%edi, %eax
	retq
	.cfi_endproc
	.globl	_main
_main:
LBB1_1:
	retq
	.cfi_endproc
)";

/// MSVC's /FA listing.
constexpr std::string_view kMasm = R"(_TEXT	SEGMENT
?square_it@@YAHH@Z PROC					; square_it, COMDAT
	imul	ecx, ecx
	mov	eax, ecx
	ret	0
?square_it@@YAHH@Z ENDP					; square_it
main	PROC
	ret	0
main	ENDP
_TEXT	ENDS
)";

} // namespace

TEST_CASE("inspect: preprocess commands for GCC, Clang and MSVC") {
    CHECK_EQ(inspect::preprocess_command(kGcc, false), (Args{"/usr/bin/g++", "-E", "-P", "-DCX_FEATURE_DEMO_JSON=1",
                                                             "-I/inc", "-O2", "-flto=auto", "/src/a.cpp"}));
    CHECK_EQ(inspect::preprocess_command(kGcc, true)[1], std::string{"-E"});
    CHECK_EQ(inspect::preprocess_command(kGcc, true)[2], std::string{"-DCX_FEATURE_DEMO_JSON=1"});
    CHECK_EQ(inspect::preprocess_command(kClangPch, false), (Args{"clang++", "-E", "-P", "a.cpp"}));
    CHECK_EQ(inspect::preprocess_command(kMsvc, false),
             (Args{"cl.exe", "/EP", "/nologo", "/DX=1", "/GL", "/c", "a.cpp"}));
    CHECK_EQ(inspect::preprocess_command(kMsvc, true)[1], std::string{"/E"});
    CHECK(inspect::preprocess_command({}, false).empty());
}

TEST_CASE("inspect: assembly commands for GCC, Clang and MSVC") {
    CHECK_EQ(inspect::assembly_command(kGcc, "/out/a.s", inspect::Syntax::Default, false),
             (Args{"/usr/bin/g++", "-S", "-o", "/out/a.s", "-DCX_FEATURE_DEMO_JSON=1", "-I/inc", "-O2", "/src/a.cpp"}));
    CHECK_EQ(inspect::assembly_command(kGcc, "/out/a.s", inspect::Syntax::Intel, true),
             (Args{"/usr/bin/g++", "-S", "-o", "/out/a.s", "-masm=intel", "-g", "-DCX_FEATURE_DEMO_JSON=1", "-I/inc",
                   "-O2", "/src/a.cpp"}));
    const Args debug{"g++", "-g", "-masm=att", "-c", "a.cpp"};
    CHECK_EQ(inspect::assembly_command(debug, "a.s", inspect::Syntax::Intel, true),
             (Args{"g++", "-S", "-o", "a.s", "-masm=intel", "-g", "a.cpp"}));
    const auto msvc =
        inspect::assembly_command(kMsvc, std::filesystem::path{"out"} / "a.asm", inspect::Syntax::Default, true);
    REQUIRE(msvc.size() == 8);
    CHECK_EQ(msvc[1], std::string{"/FAs"});
    CHECK_EQ(msvc[2], "/Fa" + (std::filesystem::path{"out"} / "a.asm").string());
    CHECK_EQ(msvc[3], "/Fo" + (std::filesystem::path{"out"} / "a.obj").string());
    CHECK(!std::ranges::contains(msvc, std::string{"/GL"}));
}

TEST_CASE("inspect: functions of ELF, Mach-O and MASM listings") {
    const auto elf = inspect::functions(kElf);
    REQUIRE(elf.size() == 2);
    CHECK_EQ(elf[0].symbol, std::string{"_Z9square_iti"});
    CHECK_EQ(elf[1].symbol, std::string{"main"});
    CHECK(std::ranges::contains(elf[1].lines, std::string{".L2:"}));
    const auto macho = inspect::functions(kMachO);
    REQUIRE(macho.size() == 2);
    CHECK_EQ(macho[1].symbol, std::string{"_main"});
    const auto masm = inspect::functions(kMasm);
    REQUIRE(masm.size() == 2);
    CHECK_EQ(masm[0].name, std::string{"square_it"});
    CHECK_EQ(masm[1].name, std::string{"main"});
    CHECK_EQ(masm[0].lines.size(), std::size_t{5});
}

TEST_CASE("inspect: selecting assembly by function") {
    if (inspect::demangle("_Z9square_iti")) {
        CHECK_EQ(*inspect::demangle("_Z9square_iti"), std::string{"square_it(int)"});
        CHECK_EQ(*inspect::demangle("__Z9square_iti"), std::string{"square_it(int)"});
        const auto one = inspect::select_assembly(kElf, "square");
        REQUIRE_OK(one);
        CHECK_EQ(*one, std::string{"square_it(int):\n\tmovl\t%edi, %eax\n\timull\t%edi, %eax\n\tret\n"});
        const auto calls = inspect::select_assembly(kElf, "main");
        REQUIRE_OK(calls);
        CHECK(calls->find("call\tsquare_it(int)") != std::string::npos);
        CHECK(calls->find(".L2:") != std::string::npos);
        CHECK_OK(inspect::select_assembly(kMachO, "square_it"));
    }
    CHECK(!inspect::demangle("main"));
    // The symbol matches too.
    CHECK_OK(inspect::select_assembly(kElf, "_Z9square"));
    const auto masm = inspect::select_assembly(kMasm, "square_it");
    REQUIRE_OK(masm);
    CHECK(masm->find("imul\tecx, ecx") != std::string::npos);
    CHECK(masm->find("main") == std::string::npos);
    const auto none = inspect::select_assembly(kElf, "nope");
    REQUIRE(!none);
    CHECK(none.error().message().find("main") != std::string::npos);
    // The whole file, without bookkeeping and debug sections.
    const auto all = inspect::select_assembly(kElf, std::nullopt);
    REQUIRE_OK(all);
    CHECK(all->find(".cfi_") == std::string::npos);
    CHECK(all->find(".LFB0") == std::string::npos);
    CHECK(all->find("0x1234") == std::string::npos);
    CHECK(all->find(".loc") == std::string::npos);
    CHECK(all->find(".L2:") != std::string::npos);
}

TEST_CASE("inspect: interleaving source lines") {
    std::random_device rd;
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) / std::format("cx-inspect-{:x}", rd());
    REQUIRE_OK(fs::create_directories(dir));
    REQUIRE_OK(
        fs::write_file(dir / "a.cpp", "#include <x>\n\nint square_it(int v) { return v * v; }\nint main() {}\n"));
    const auto annotated = inspect::annotate_source(kElf, dir);
    CHECK(annotated.find("# a.cpp:3: int square_it(int v) { return v * v; }") != std::string::npos);
    CHECK(annotated.find("# a.cpp:4: int main() {}") != std::string::npos);
    const auto shown = inspect::select_assembly(annotated, "main");
    REQUIRE_OK(shown);
    CHECK(shown->find("# a.cpp:4:") != std::string::npos);
    (void)fs::remove_all(dir);
}

TEST_CASE("inspect: debuggers") {
    CHECK(inspect::parse_debugger("gdb")->kind == inspect::Debugger::Gdb);
    CHECK(inspect::parse_debugger("lldb")->kind == inspect::Debugger::Lldb);
    CHECK(inspect::parse_debugger("vs")->kind == inspect::Debugger::VisualStudio);
    const auto custom = inspect::parse_debugger("/opt/llvm/bin/lldb-20");
    REQUIRE_OK(custom);
    CHECK(custom->kind == inspect::Debugger::Lldb);
    CHECK_EQ(custom->program.value_or(""), std::string{"/opt/llvm/bin/lldb-20"});
    CHECK(inspect::parse_debugger("./stub")->kind == inspect::Debugger::Gdb);
    CHECK_ERR(inspect::parse_debugger(""));
    CHECK(inspect::default_debugger("cl.exe") == inspect::Debugger::VisualStudio);
    CHECK(inspect::default_debugger("/usr/bin/clang++-20") == inspect::Debugger::Lldb);
#ifndef __APPLE__
    CHECK(inspect::default_debugger("/usr/bin/g++") == inspect::Debugger::Gdb);
#endif
    CHECK_EQ(inspect::debugger_command(inspect::Debugger::Gdb, "gdb", "/t/prog", {"a", "b"}),
             (Args{"gdb", "--args", "/t/prog", "a", "b"}));
    CHECK_EQ(inspect::debugger_command(inspect::Debugger::Lldb, "lldb", "/t/prog", {"a"}),
             (Args{"lldb", "--", "/t/prog", "a"}));
    CHECK_EQ(inspect::debugger_command(inspect::Debugger::VisualStudio, "devenv", "prog.exe", {}),
             (Args{"devenv", "/debugexe", "prog.exe"}));
    CHECK(inspect::runner_supports_debugging({"/usr/bin/qemu-aarch64", "-L", "/sysroot"}));
    CHECK(!inspect::runner_supports_debugging({"qemu-system-arm", "-M", "virt", "-kernel"})); // no `-g <port>`
    CHECK(!inspect::runner_supports_debugging({"wine"}));
    CHECK(!inspect::runner_supports_debugging({}));
}
