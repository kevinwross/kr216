// kr216: load a K216 image, run it, and report why it stopped.
//
// The console's output goes to stdout and the diagnostics to stderr, so a guest program's
// bytes survive redirection. The exit status follows the guest's `exit` call, which is what a
// test harness checks.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "kr216/image.h"
#include "kr216/machine.h"

#if defined(KR216_HAS_PRESENTER)
#include "display_session.h"
#endif

namespace {

void usage(const char* program) {
    std::fprintf(stderr,
                 "usage: %s [--max-steps N] [--input TEXT] [--inputfile PATH]\n"
                 "          [--display[=MODE]] [--screenshot PATH] [--display-input TEXT]\n"
                 "          [--display-inputfile PATH] [--display-dump] [--dump-disassembly]\n"
                 "          [--symbols PATH] image\n"
                 "\n"
                 "  --max-steps N         stop after N instructions (default 10000000; 0 = no limit)\n"
                 "  --max-instructions N  alias for --max-steps\n"
                 "  --input TEXT          console input the guest can read with SYS read (debug serial)\n"
                 "  --inputfile PATH      queue a file's console input, then read stdin\n"
                 "  --console-input TEXT  canonical spelling of --input\n"
                 "  --console-inputfile PATH  canonical spelling of --inputfile\n"
                 "  --console             run with stdin and stdout as the guest console\n"
                 "  --display[=MODE]      present the text display in a window; MODE is auto (the\n"
                 "                        compiled backend), window (require a platform window) or\n"
                 "                        headless/null (no window). Off by default, so a run without\n"
                 "                        it is headless and unchanged\n"
                 "  --screenshot PATH     write the last presented screen as a binary P6 PPM; implies\n"
                 "                        --display=headless when --display is not given\n"
                 "  --display-input TEXT  scripted text for the display line editor (stdin); the input\n"
                 "                        source closes when the text is exhausted, so the guest sees EOF\n"
                 "  --display-inputfile PATH  read that display input from a file instead\n"
                 "  --display-dump        print the console bytes and the display screen after the run\n"
                 "  --kr216.display-dump  canonical spelling of --display-dump\n"
                 "  --dump-disassembly    print the executable section's instructions first\n"
                 "  --kr216.dump-disassembly  canonical spelling of --dump-disassembly\n"
                 "  -h, --help            print this help and exit\n"
                 "  --symbols PATH        label the trap PC and stack from a `krc --dump-symbols` listing\n",
                 program);
}

// The emulator's --display mode. Off is the default: no presenter is created, no window opens
// and every existing command behaves exactly as it did before the option existed.
enum class DisplayMode : std::uint8_t { Off = 0, Auto = 1, Window = 2, Headless = 3 };

// Accepts the surface-1 spelling set of docs/vm-cli.md plus `null`, the spelling this VM's
// docs give for the headless mode (the display ABI's "no input" spelling has no window either,
// so both map to the null backend).
bool parse_display_mode(const std::string& value, DisplayMode& mode) {
    if (value == "auto") {
        mode = DisplayMode::Auto;
        return true;
    }
    if (value == "window") {
        mode = DisplayMode::Window;
        return true;
    }
    if (value == "headless" || value == "null") {
        mode = DisplayMode::Headless;
        return true;
    }
    return false;
}

// A function range from a `krc --dump-symbols` listing:
//   function main 0x0208-0x0234 frame=12 type=i32
// The name is whatever sits between "function " and the range, so an operator
// spelled with spaces still parses.
struct FunctionSymbol {
    std::string name;
    std::uint16_t start = 0;
    std::uint16_t end = 0;
};

bool load_symbols(const char* path, std::vector<FunctionSymbol>& symbols) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        std::fprintf(stderr, "kr216: cannot open symbols %s\n", path);
        return false;
    }
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind("function ", 0) != 0) {
            continue;
        }
        const std::size_t range = line.rfind(" 0x");
        if (range == std::string::npos) {
            continue;
        }
        const char* numbers = line.c_str() + range + 1;
        char* parsed = nullptr;
        const unsigned long start = std::strtoul(numbers, &parsed, 0);
        if (parsed == numbers || *parsed != '-') {
            continue;
        }
        const char* end_text = parsed + 1;
        const unsigned long end = std::strtoul(end_text, &parsed, 0);
        if (parsed == end_text) {
            continue;
        }
        symbols.push_back({line.substr(9, range - 9),
                           static_cast<std::uint16_t>(start),
                           static_cast<std::uint16_t>(end)});
    }
    std::sort(symbols.begin(), symbols.end(),
              [](const FunctionSymbol& left, const FunctionSymbol& right) {
                  return left.start < right.start;
              });
    return true;
}

std::string label_for(const std::vector<FunctionSymbol>& symbols, std::uint16_t address) {
    const FunctionSymbol* found = nullptr;
    for (const auto& symbol : symbols) {
        if (symbol.start > address) {
            break;
        }
        found = &symbol;
    }
    if (found == nullptr || address >= found->end) {
        return {};
    }
    if (address == found->start) {
        return found->name;
    }
    char offset[16] = {};
    std::snprintf(offset, sizeof offset, "+0x%04x", address - found->start);
    return found->name + offset;
}

const char* trap_name(kr216::TrapCode code) {
    switch (code) {
    case kr216::TrapCode::Breakpoint: return "breakpoint";
    case kr216::TrapCode::IllegalInstruction: return "illegal instruction";
    case kr216::TrapCode::IllegalOperand: return "illegal operand";
    case kr216::TrapCode::AddressError: return "address error";
    }
    return "trap";
}

// The report's stack: the FP chain first ([FP] is the caller's FP and [FP+2] the
// return address, kr216-isa.md section 10.7), then, when the chain yields fewer
// than two frames, a bounded scan of the words above the interrupted SP. A scanned
// word that lands inside a known function is a candidate, not a frame: a local can
// hold a code address too, which is why the two are printed separately.
void print_stack(const kr216::Machine& machine,
                 const std::vector<FunctionSymbol>& symbols,
                 std::uint16_t fault_pc, std::uint16_t interrupted_sp) {
    std::fprintf(stderr, "  stack:\n");
    std::vector<std::uint16_t> shown;
    const auto print = [&](unsigned depth, std::uint16_t pc) {
        const std::string label = label_for(symbols, pc);
        std::fprintf(stderr, "    #%u 0x%04X%s%s\n", depth, pc,
                     label.empty() ? "" : "  ", label.c_str());
        shown.push_back(pc);
    };
    print(0, fault_pc);
    std::uint16_t frame = machine.state().r[13];
    unsigned depth = 1;
    while (depth <= 16 && frame != 0) {
        if ((frame & 1u) != 0u || frame < 0x0100 ||
            static_cast<std::uint32_t>(frame) + 3 > 0xFFF0) {
            std::fprintf(stderr, "    (unwindable at 0x%04X)\n", frame);
            break;
        }
        const std::uint16_t next = machine.read_memory_word(frame);
        const std::uint16_t return_pc =
            machine.read_memory_word(static_cast<std::uint16_t>(frame + 2));
        if (return_pc == 0) {
            std::fprintf(stderr,
                         "    (frame 0x%04X: [fp]=0x%04X [fp+2]=0x%04X)\n",
                         frame, next, return_pc);
            break;
        }
        print(depth, return_pc);
        ++depth;
        if (next <= frame) {
            break;
        }
        frame = next;
    }
    if (shown.size() < 2 && interrupted_sp != 0) {
        const std::uint32_t limit = std::min<std::uint32_t>(
            static_cast<std::uint32_t>(interrupted_sp) + 256, 0xFEF0);
        std::fprintf(stderr, "    scan from sp=0x%04X:\n", interrupted_sp);
        bool found = false;
        for (std::uint32_t at = interrupted_sp; at + 2 <= limit; at += 2) {
            const std::uint16_t word =
                machine.read_memory_word(static_cast<std::uint16_t>(at));
            if (word == 0) {
                continue;
            }
            const std::string label = label_for(symbols, word);
            if (label.empty() ||
                std::find(shown.begin(), shown.end(), word) != shown.end()) {
                continue;
            }
            std::fprintf(stderr, "      sp+0x%02X 0x%04X  %s  (candidate)\n",
                         static_cast<unsigned>(at - interrupted_sp), word,
                         label.c_str());
            found = true;
        }
        if (!found) {
            std::fprintf(stderr, "      (no candidate return addresses)\n");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t budget = 10'000'000;
    std::string input;
    bool dump = false;
    bool console = false;
    bool stdin_fallback = false;
    bool display_dump = false;
    // --display is off by default; --screenshot implies the headless backend when --display is
    // not given, because a screenshot needs a presented image and no window needs to open.
    bool display_requested = false;
    DisplayMode display_mode = DisplayMode::Off;
    bool screenshot_given = false;
    std::string screenshot_path;
    bool display_input_given = false;
    std::string display_input;
    // The refill lambda below outlives the block that arms it, so the cursor into
    // display_input must too: a block-local captured by reference dangled, and the
    // release build then read garbage and delivered no input.
    std::size_t display_position = 0;
    std::string symbols_path;
    const char* image_path = nullptr;

    // The four debugging instruments described in debug-instruments.md. They are
    // per-invocation state, not machine state, so they live beside the other
    // options; the machine exposes step(), state() and read_memory_word() for them.
    bool watch = false;
    std::uint16_t watch_address = 0;
    bool breakpoint = false;
    std::uint16_t break_address = 0;
    unsigned break_limit = 1;
    unsigned break_hits = 0;
    bool page = false;
    std::uint16_t page_base = 0;
    bool frame_pointer = false;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if ((argument == "--max-instructions" || argument == "--max-steps") &&
            index + 1 < argc) {
            budget = static_cast<std::size_t>(std::strtoull(argv[++index], nullptr, 0));
        } else if ((argument == "--input" || argument == "--console-input") &&
                   index + 1 < argc) {
            input = argv[++index];
        } else if ((argument == "--inputfile" || argument == "--console-inputfile") &&
                   index + 1 < argc) {
            const char* path = argv[++index];
            std::ifstream input_file(path, std::ios::binary);
            if (!input_file) {
                std::fprintf(stderr, "kr216: cannot open %s\n", path);
                return 2;
            }
            input.assign(std::istreambuf_iterator<char>(input_file),
                         std::istreambuf_iterator<char>());
            stdin_fallback = true;
        } else if (argument == "--console") {
            console = true;
        } else if (argument == "--display") {
            display_requested = true;
            display_mode = DisplayMode::Auto;
        } else if (argument.rfind("--display=", 0) == 0) {
            const std::string value = argument.substr(std::strlen("--display="));
            if (!parse_display_mode(value, display_mode)) {
                std::fprintf(stderr,
                             "kr216: invalid value for '--display': '%s' "
                             "(expected one of auto|window|headless|null)\n",
                             value.c_str());
                return 2;
            }
            display_requested = true;
        } else if (argument == "--screenshot" && index + 1 < argc) {
            screenshot_path = argv[++index];
            screenshot_given = true;
        } else if (argument.rfind("--screenshot=", 0) == 0) {
            screenshot_path = argument.substr(std::strlen("--screenshot="));
            screenshot_given = true;
        } else if (argument == "--screenshot") {
            std::fprintf(stderr, "kr216: option '--screenshot' needs a value (<path>)\n");
            return 2;
        } else if (argument == "--display-input" && index + 1 < argc) {
            display_input = argv[++index];
            display_input_given = true;
        } else if (argument == "--display-inputfile" && index + 1 < argc) {
            const char* path = argv[++index];
            std::ifstream display_file(path, std::ios::binary);
            if (!display_file) {
                std::fprintf(stderr, "kr216: cannot open %s\n", path);
                return 2;
            }
            display_input.assign(std::istreambuf_iterator<char>(display_file),
                                 std::istreambuf_iterator<char>());
            display_input_given = true;
        } else if (argument == "--display-dump" || argument == "--kr216.display-dump") {
            display_dump = true;
        } else if (argument == "--symbols" && index + 1 < argc) {
            symbols_path = argv[++index];
        } else if (argument == "--dump-disassembly" ||
                   argument == "--kr216.dump-disassembly") {
            dump = true;
        } else if (argument == "--watch" && index + 1 < argc) {
            watch_address = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 0));
            watch = true;
        } else if (argument == "--break" && index + 1 < argc) {
            break_address = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 0));
            breakpoint = true;
        } else if (argument == "--break-max" && index + 1 < argc) {
            break_limit = static_cast<unsigned>(std::strtoul(argv[++index], nullptr, 0));
        } else if (argument == "--watch-page" && index + 1 < argc) {
            page_base = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 0) & 0xF000u);
            page = true;
        } else if (argument == "--watch-fp") {
            frame_pointer = true;
        } else if (argument == "--help" || argument == "-h") {
            usage(argv[0]);
            return 0;
        } else if (!argument.empty() && argument[0] == '-') {
            usage(argv[0]);
            return 2;
        } else {
            image_path = argv[index];
        }
    }
    if (screenshot_given && screenshot_path.empty()) {
        std::fprintf(stderr, "kr216: invalid value for '--screenshot': '' (expected <path>)\n");
        return 2;
    }
#if !defined(KR216_HAS_PRESENTER)
    // The option exists in this build's help because the contract is the same everywhere; the
    // build that cannot honour it says so instead of silently running headless.
    if (display_requested || screenshot_given) {
        std::fprintf(
            stderr,
            "kr216: display support is not built (configure with -DKR216_DISPLAY=ON)\n");
        return 2;
    }
#endif
    if (image_path == nullptr) {
        usage(argv[0]);
        return 2;
    }

    std::vector<FunctionSymbol> symbols;
    if (!symbols_path.empty() &&
        !load_symbols(symbols_path.c_str(), symbols)) {
        return 2;
    }

    std::ifstream stream(image_path, std::ios::binary);
    if (!stream) {
        std::fprintf(stderr, "kr216: cannot open %s\n", image_path);
        return 2;
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)),
                                          std::istreambuf_iterator<char>());
    if (!stream.eof() && stream.fail()) {
        std::fprintf(stderr, "kr216: cannot read %s\n", image_path);
        return 2;
    }

    kr216::Image image;
    std::string error;
    if (!kr216::Image::parse(bytes.data(), bytes.size(), image, error)) {
        std::fprintf(stderr, "kr216: %s\n", error.c_str());
        return 2;
    }

    kr216::Machine machine;
    if (!kr216::load(image, bytes.data(), machine, error)) {
        std::fprintf(stderr, "kr216: %s\n", error.c_str());
        return 2;
    }
    machine.set_console_input(input);
    if (console || stdin_fallback) {
        // A line is read only when the guest has consumed everything queued, so
        // execution blocks exactly where an interactive console would wait.
        machine.set_console_input_refill([&machine] {
            std::string line;
            if (std::getline(std::cin, line)) {
                machine.push_console_input(line + "\n");
            }
        });
    }
    if (console) {
        machine.set_console_output_sink([](char byte) {
            std::fputc(byte, stdout);
            std::fflush(stdout);
        });
    }
    if (display_input_given) {
        // The display line editor is the guest's stdin. Feed it one line at a time once a poll
        // has armed it, and close the source when the script is exhausted so the guest observes
        // DISPLAY_END_OF_INPUT and a getchar loop terminates. A last line without a newline is
        // delivered as the final line at the close.
        machine.set_display_input_refill([&machine, &display_input, &display_position] {
            if (machine.display().line_ready()) {
                return;
            }
            if (display_position < display_input.size()) {
                if (!machine.display().editor_active()) {
                    return;  // the poll that arms the editor has not run yet
                }
                std::size_t end = display_input.find('\n', display_position);
                if (end == std::string::npos) {
                    end = display_input.size();
                } else {
                    ++end;
                }
                machine.display().push_text(display_input.substr(display_position, end - display_position));
                display_position = end;
                return;
            }
            machine.display().close_input();
        });
    }

    if (dump) {
        for (const kr216::ImageSection& section : image.sections) {
            if (!section.allocated() || !section.executable()) continue;
            std::uint16_t address = section.address;
            const std::uint32_t end = section.address + section.size;
            while (address < end) {
                std::uint8_t code[6] = {};
                for (int offset = 0; offset < 6; ++offset) {
                    const std::uint16_t at = static_cast<std::uint16_t>(address + offset);
                    code[offset] = at >= section.address && at < end ? machine.read_memory(at) : 0;
                }
                kr216::Instruction instruction;
                if (kr216::decode(code, sizeof code, instruction) != kr216::DecodeStatus::Ok) {
                    std::printf("%04X  ?\n", address);
                    break;
                }
                std::printf("%04X  ", address);
                for (int offset = 0; offset < instruction.length; ++offset) {
                    std::printf("%02X ", code[offset]);
                }
                std::printf(" %s\n", kr216::disassemble(instruction).c_str());
                address = static_cast<std::uint16_t>(address + instruction.length);
            }
        }
    }

    // The presenter is created before the machine runs, so a --display=window run opens its
    // window with the machine ready and --screenshot can present the final screen even when no
    // --display was given (headless). The backend is resolved here: auto selects the compiled
    // one, window refuses a build with no platform window, null is always available.
#if defined(KR216_HAS_PRESENTER)
    std::unique_ptr<kr216::DisplaySession> display_session;
    if (display_requested || screenshot_given) {
        const DisplayMode mode = display_requested ? display_mode : DisplayMode::Off;
        krc::presenter::Backend backend = krc::presenter::Backend::Null;
        if (mode == DisplayMode::Auto) {
            backend = krc::presenter::Backend::Auto;
        } else if (mode == DisplayMode::Window) {
            backend = krc::presenter::compiled_backend();
            if (backend == krc::presenter::Backend::Null) {
                std::fprintf(stderr,
                             "kr216: --display=window: this build has no window backend "
                             "(only the null backend is compiled)\n");
                return 2;
            }
        }
        try {
            display_session = std::make_unique<kr216::DisplaySession>(
                machine.display(), backend, std::string("kr216: ") + image_path);
        } catch (const std::invalid_argument& error) {
            std::fprintf(stderr, "kr216: %s\n", error.what());
            return 2;
        }
        if (!display_session->valid()) {
            std::fprintf(
                stderr, "kr216: cannot open the %s display window\n",
                std::string(krc::presenter::backend_name(display_session->backend())).c_str());
            return 2;
        }
    }
#endif

    // With an instrument asked for, the single run() call becomes a step loop:
    // each instrument has to sample before and after one instruction, which run()
    // does not offer.
    // Zero is the family's "no limit" spelling. The core's run() takes a hard
    // count, so an unlimited run gets the largest representable budget; no
    // practical run reaches it, and every instrumented loop uses the same value.
    const bool unlimited = budget == 0;
    const std::size_t run_budget =
        unlimited ? std::numeric_limits<std::size_t>::max() : budget;
#if defined(KR216_HAS_PRESENTER)
    // A windowed run pumps between chunks of machine work rather than once at exit: the screen
    // follows the guest and typed input is delivered on the next pump. The chunk is instruction
    // count, not wall time, so the executed instruction stream is exactly the un-chunked one.
    constexpr std::size_t kDisplayPumpInterval = 4096;
    bool display_closed = false;
    const auto pump_display = [&]() -> bool {
        if (display_session != nullptr && !display_session->pump()) {
            display_closed = true;
            return false;
        }
        return true;
    };
#endif
    kr216::StopReason reason = kr216::StopReason::Running;
    bool stopped_at_break = false;
    if (!watch && !breakpoint && !page && !frame_pointer) {
#if defined(KR216_HAS_PRESENTER)
        if (display_session != nullptr) {
            std::size_t remaining = run_budget;
            while (remaining > 0) {
                const std::size_t chunk = std::min(kDisplayPumpInterval, remaining);
                reason = machine.run(chunk);
                remaining -= chunk;
                if (!pump_display() || reason != kr216::StopReason::Running) {
                    break;
                }
            }
        } else
#endif
        {
            reason = machine.run(run_budget);
        }
    } else {
        std::vector<std::uint8_t> page_before;
        std::size_t done = 0;
        while (done < run_budget) {
            const std::uint16_t pc = machine.state().r[14];
            if (breakpoint && pc == break_address) {
                std::printf("break at 0x%04X: ", static_cast<unsigned>(pc));
                for (unsigned index = 2; index < 10; ++index) {
                    std::printf("r%u=0x%04X ", index,
                                static_cast<unsigned>(machine.state().r[index]));
                }
                std::printf("fp=0x%04X sp=0x%04X\n",
                            static_cast<unsigned>(machine.state().r[13]),
                            static_cast<unsigned>(machine.state().r[15]));
                if (++break_hits >= break_limit) {
                    // A breakpoint ends the run where it stopped, so the budget
                    // message must not claim the program ran out of instructions.
                    stopped_at_break = true;
                    break;
                }
            }
            const std::uint16_t fp_before = machine.state().r[13];
            const std::uint16_t watched_before =
                watch ? machine.read_memory_word(watch_address) : 0;
            if (page && page_before.empty()) {
                page_before.resize(4096, 0);
                for (std::uint32_t byte = 0; byte < 4096; ++byte) {
                    page_before[byte] =
                        machine.read_memory(static_cast<std::uint16_t>(page_base + byte));
                }
            }
            reason = machine.step();
            ++done;
#if defined(KR216_HAS_PRESENTER)
            if ((done % kDisplayPumpInterval) == 0 && !pump_display()) {
                break;
            }
#endif
            if (watch) {
                const std::uint16_t watched_after = machine.read_memory_word(watch_address);
                if (watched_after != watched_before) {
                    std::printf("watch 0x%04X at pc=0x%04X: 0x%04X -> 0x%04X\n",
                                static_cast<unsigned>(watch_address),
                                static_cast<unsigned>(pc),
                                static_cast<unsigned>(watched_before),
                                static_cast<unsigned>(watched_after));
                }
            }
            if (page) {
                for (std::uint32_t byte = 0; byte < 4096; ++byte) {
                    const std::uint8_t value =
                        machine.read_memory(static_cast<std::uint16_t>(page_base + byte));
                    if (value != page_before[byte]) {
                        std::printf("page 0x%04X at pc=0x%04X: 0x%02X -> 0x%02X\n",
                                    static_cast<unsigned>(page_base + byte),
                                    static_cast<unsigned>(pc),
                                    static_cast<unsigned>(page_before[byte]),
                                    static_cast<unsigned>(value));
                        page_before[byte] = value;
                    }
                }
            }
            if (frame_pointer && machine.state().r[13] != fp_before) {
                std::printf("fp 0x%04X -> 0x%04X at pc=0x%04X\n",
                            static_cast<unsigned>(fp_before),
                            static_cast<unsigned>(machine.state().r[13]),
                            static_cast<unsigned>(pc));
            }
            if (reason != kr216::StopReason::Running) {
                break;
            }
        }
    }
#if defined(KR216_HAS_PRESENTER)
    if (display_session != nullptr) {
        // The final pump paints the screen the guest left behind and asks the window to
        // redraw, so the hash and the screenshot describe the final image rather than the last
        // intermediate one shown while the machine was running.
        if (!display_closed) {
            (void)display_session->pump();
        }
        if (screenshot_given && !display_session->screenshot_ppm(screenshot_path)) {
            std::fprintf(stderr, "kr216: cannot write screenshot %s\n", screenshot_path.c_str());
            return 2;
        }
        const std::uint64_t presentations = display_session->presentations();
        std::fprintf(stderr,
                     "kr216: display: %s backend %ux%u, %llu present%s, "
                     "presentation hash %llu\n",
                     std::string(krc::presenter::backend_name(display_session->backend()))
                         .c_str(),
                     static_cast<unsigned>(display_session->presentation_width()),
                     static_cast<unsigned>(display_session->presentation_height()),
                     static_cast<unsigned long long>(presentations),
                     presentations == 1 ? "" : "s",
                     static_cast<unsigned long long>(display_session->presentation_hash()));
    }
#endif
    if (display_dump) {
        // Two named sections so a test can tell the debug serial console from stdio's display.
        // The screen is rendered as text rows: every cell code is one character, blanks are
        // spaces, and trailing blanks are trimmed.
        std::printf("console:\n");
        std::fwrite(machine.console_output().data(), 1, machine.console_output().size(), stdout);
        std::printf("\ndisplay:\n");
        const krc::display::TextDisplay& display = machine.display();
        std::uint16_t last_row = 0;
        bool any = false;
        for (std::uint16_t row = 0; row < display.rows(); ++row) {
            for (std::uint16_t col = 0; col < display.cols(); ++col) {
                if (display.cell(row, col).code != 0) {
                    last_row = row;
                    any = true;
                }
            }
        }
        if (any) {
            for (std::uint16_t row = 0; row <= last_row; ++row) {
                std::string line;
                for (std::uint16_t col = 0; col < display.cols(); ++col) {
                    const std::uint16_t code = display.cell(row, col).code;
                    line.push_back(code >= 0x20 && code < 0x7F
                                       ? static_cast<char>(code)
                                       : ' ');
                }
                while (!line.empty() && line.back() == ' ') {
                    line.pop_back();
                }
                std::printf("%s\n", line.c_str());
            }
        }
    } else if (!console) {
        std::fwrite(machine.console_output().data(), 1, machine.console_output().size(), stdout);
    }

#if defined(KR216_HAS_PRESENTER)
    // A window close stops the machine where it is; it is neither budget exhaustion nor a trap,
    // so report it as the deliberate stop it was instead of the status switch below.
    if (display_closed) {
        std::fprintf(stderr, "kr216: display closed after %llu instructions\n",
                     static_cast<unsigned long long>(machine.state().retired));
        return 0;
    }
#endif

    switch (reason) {
    case kr216::StopReason::Exited:
        return machine.exit_code();
    case kr216::StopReason::Halted:
        if (stopped_at_break) {
            return 0;
        }
        std::fprintf(stderr, "kr216: halted after %llu instructions\n",
                     static_cast<unsigned long long>(machine.state().retired));
        return 0;
    case kr216::StopReason::Running:
        if (!unlimited) {
            std::fprintf(stderr, "kr216: instruction budget exhausted (%zu)\n", budget);
        }
        return 3;
    case kr216::StopReason::Faulted: {
        const kr216::Trap& trap = machine.trap();
        const std::uint16_t pc = trap.valid ? trap.pc : machine.state().r[14];
        const std::string pc_label = label_for(symbols, pc);
        // The trap frame keeps the interrupted SP at EFP+6; when no frame could be
        // pushed (EFP is zero) the machine is still on the faulting stack. The record
        // keeps the SP from before the first frame, so a zero-vector cascade cannot
        // report the SP of its last frame instead.
        const std::uint16_t efp = machine.state().r[12];
        const std::uint16_t interrupted_sp =
            trap.valid ? trap.sp
                       : (efp != 0 ? static_cast<std::uint16_t>(efp + 6)
                                   : machine.state().r[15]);
        if (trap.valid && trap.code == kr216::TrapCode::AddressError) {
            if (trap.fetch) {
                std::fprintf(stderr,
                             "trap %u (%s) at 0x%04X while fetching an instruction\n",
                             static_cast<unsigned>(trap.code), trap_name(trap.code),
                             trap.address);
            } else {
                std::fprintf(stderr, "trap %u (%s) at 0x%04X while %s %u byte%s\n",
                             static_cast<unsigned>(trap.code), trap_name(trap.code),
                             trap.address, trap.write ? "writing" : "reading",
                             static_cast<unsigned>(trap.width),
                             trap.width == 1 ? "" : "s");
            }
            std::fprintf(stderr, "  pc 0x%04X%s%s\n", pc,
                         pc_label.empty() ? "" : "  ", pc_label.c_str());
        } else if (trap.valid) {
            std::fprintf(stderr, "trap %u (%s) at 0x%04X%s%s\n",
                         static_cast<unsigned>(trap.code), trap_name(trap.code), pc,
                         pc_label.empty() ? "" : "  ", pc_label.c_str());
        } else {
            std::fprintf(stderr, "kr216: faulted at 0x%04X%s%s\n", pc,
                         pc_label.empty() ? "" : "  ", pc_label.c_str());
        }
        std::fprintf(stderr,
                     "  fp=0x%04X sp=0x%04X r2=0x%04X r3=0x%04X r4=0x%04X r5=0x%04X\n",
                     machine.state().r[13], interrupted_sp, machine.state().r[2],
                     machine.state().r[3], machine.state().r[4], machine.state().r[5]);
        std::fprintf(stderr, "  r6=0x%04X r7=0x%04X r8=0x%04X r9=0x%04X\n",
                     machine.state().r[6], machine.state().r[7], machine.state().r[8],
                     machine.state().r[9]);
        print_stack(machine, symbols, pc, interrupted_sp);
        return 4;
    }
    }
    return 4;
}
