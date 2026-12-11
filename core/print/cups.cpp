#include "print/cups.h"

#ifdef _WIN32
#include <stdio.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <cstring>

#include "print/layout.h"

namespace jocasta {

std::vector<PrinterInfo> parse_lpstat(const std::string& text) {
    std::vector<PrinterInfo> printers;
    std::string default_name;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = trim(text.substr(pos, end - pos));
        pos = end + 1;

        if (starts_with(line, "system default destination:")) {
            default_name = trim(line.substr(std::strlen("system default destination:")));
        } else if (starts_with(line, "printer ")) {
            // "printer NAME is idle. enabled since ..." / "printer NAME disabled since ..."
            std::string rest = line.substr(std::strlen("printer "));
            size_t space = rest.find(' ');
            if (space == std::string::npos) continue;
            PrinterInfo info;
            info.name = rest.substr(0, space);
            std::string state = rest.substr(space + 1);
            if (starts_with(state, "is ")) state = state.substr(3);
            info.accepting = !starts_with(state, "disabled");
            // Keep a short human state: up to the first '.' or " since".
            std::string short_state = state;
            size_t since = short_state.find(" since ");
            if (since != std::string::npos) short_state = short_state.substr(0, since);
            size_t dot = short_state.find('.');
            if (dot != std::string::npos) short_state = short_state.substr(0, dot);
            info.state_text = trim(short_state);
            printers.push_back(std::move(info));
        } else if (starts_with(line, "device for ")) {
            // "device for NAME: usb://HP/LaserJet"
            std::string rest = line.substr(std::strlen("device for "));
            size_t colon = rest.find(':');
            if (colon == std::string::npos) continue;
            std::string name = trim(rest.substr(0, colon));
            for (auto& p : printers) {
                if (p.name == name) {
                    p.location = trim(rest.substr(colon + 1));
                    break;
                }
            }
        }
    }
    for (auto& p : printers) {
        p.default_printer = !default_name.empty() && p.name == default_name;
    }
    return printers;
}

std::vector<std::string> lp_arguments(const PrintOptions& options, const std::string& pdf_path) {
    std::vector<std::string> args;
    args.push_back("-n");
    args.push_back(std::to_string(options.copies > 0 ? options.copies : 1));
    if (!options.printer.empty()) {
        args.push_back("-d");
        args.push_back(options.printer);
    }
    std::string media = paper_media_name(options.paper);
    if (media == "Custom") {
        // CUPS takes a raw size in points: mm * 72 / 25.4.
        char buf[64];
        std::snprintf(buf, sizeof buf, "Custom.%.1fx%.1f",
                      options.paper.width_mm * 72.0f / 25.4f, options.paper.height_mm * 72.0f / 25.4f);
        media = buf;
    }
    args.push_back("-o");
    args.push_back("media=" + media);
    if (options.landscape) {
        args.push_back("-o");
        args.push_back("landscape");
    }
    if (options.pages_per_sheet > 1) {
        args.push_back("-o");
        args.push_back("number-up=" + std::to_string(options.pages_per_sheet));
    }
    // The composed PDF already holds only the selected sheets, renumbered from
    // one; forwarding sheet_range as page-ranges would drop the wrong pages.
    if (options.grayscale) {
        args.push_back("-o");
        args.push_back("ColorModel=Gray");
    }
    if (options.duplex == DuplexMode::long_edge) {
        args.push_back("-o");
        args.push_back("sides=two-sided-long-edge");
    } else if (options.duplex == DuplexMode::short_edge) {
        args.push_back("-o");
        args.push_back("sides=two-sided-short-edge");
    }
    args.push_back("-t");
    args.push_back(options.title.empty() ? "Jocasta document" : options.title);
    args.push_back(pdf_path);
    return args;
}

Result<std::string> run_capture(const std::string& program, const std::vector<std::string>& args) {
#ifdef _WIN32
    // CUPS is not present on Windows; this path mostly reports the missing
    // tool. _popen still lets the rest of the core build and run unchanged.
    auto quote = [](const std::string& value) {
        std::string out = "\"";
        for (char c : value) {
            if (c == '"') out += '\\';
            out += c;
        }
        out += '"';
        return out;
    };
    std::string command = quote(program);
    for (const auto& arg : args) command += " " + quote(arg);
    FILE* pipe = _popen(command.c_str(), "rb");
    if (!pipe) return Status::error(Error::io, "cannot run " + program);
    std::string output;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, pipe)) > 0) output.append(buf, n);
    const int code = _pclose(pipe);
    if (code == 0) return output;
    const std::string detail = trim(output);
    return Status::error(Error::io, detail.empty() ? program + " failed" : detail);
#else
    int pipefd[2];
    if (::pipe(pipefd) != 0) return Status::error(Error::io, std::string("pipe: ") + std::strerror(errno));

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return Status::error(Error::io, std::string("fork: ") + std::strerror(errno));
    }
    if (pid == 0) {
        // Child: stderr joins stdout so the caller sees diagnostics too.
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(program.c_str()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp(program.c_str(), argv.data());
        _exit(127);
    }
    ::close(pipefd[1]);
    std::string output;
    char buf[4096];
    for (;;) {
        ssize_t n = ::read(pipefd[0], buf, sizeof buf);
        if (n > 0) {
            output.append(buf, static_cast<size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(pipefd[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return output;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
        return Status::error(Error::not_found, program + " is not installed");
    return Status::error(Error::io, trim(output).empty() ? program + " failed" : trim(output));
#endif
}

Result<std::vector<PrinterInfo>> list_printers() {
#ifdef _WIN32
    return list_printers_windows();
#else
    auto text = run_capture("lpstat", {"-p", "-d", "-v"});
    if (!text) {
        // No CUPS at all is a normal state on a machine without printers.
        if (text.status().code == Error::not_found) return std::vector<PrinterInfo>{};
        return text.status();
    }
    return parse_lpstat(*text);
#endif
}

Status submit_print(const PrintOptions& options, const std::string& pdf_path, std::string* message) {
#ifdef _WIN32
    return submit_print_windows(options, pdf_path, message);
#else
    auto out = run_capture("lp", lp_arguments(options, pdf_path));
    if (message) *message = out ? trim(*out) : out.status().message;
    return out ? Status{} : out.status();
#endif
}

}  // namespace jocasta
