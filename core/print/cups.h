// Print backend: CUPS through the lp/lpstat command line tools on POSIX; the
// spooler plus a GDI printer DC on Windows (win_print.cpp).
//
// libcups headers are not a build dependency here; lp and lpstat are part of
// every CUPS install and keep the core free of a linking requirement. Parsing
// and argument building are separate from running the tools so they can be
// tested with captured output.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "common.h"
#include "print/print_types.h"

namespace jocasta {

// Parses `lpstat -p -d -v` output into printers, in the order CUPS lists them.
std::vector<PrinterInfo> parse_lpstat(const std::string& text);

// Arguments for `lp` that send `pdf_path` to the chosen destination.
// The returned vector excludes the program name.
std::vector<std::string> lp_arguments(const PrintOptions& options, const std::string& pdf_path);

// Lists destinations. Never blocks longer than a couple of seconds; a missing
// backend tool returns an empty list rather than an error.
Result<std::vector<PrinterInfo>> list_printers();

// Submits the composed PDF. `message` receives the backend's confirmation on
// success or its error on failure.
Status submit_print(const PrintOptions& options, const std::string& pdf_path, std::string* message);

// Exposed for the CLI and tests: runs a command, capturing stdout+stderr.
Result<std::string> run_capture(const std::string& program, const std::vector<std::string>& args);

#ifdef _WIN32
// Spooler and GDI backend; cups.cpp dispatches here because Windows has no lp.
std::vector<PrinterInfo> list_printers_windows();
Status submit_print_windows(const PrintOptions& options, const std::filesystem::path& pdf_path,
                            std::string* message);
#endif

}  // namespace jocasta
