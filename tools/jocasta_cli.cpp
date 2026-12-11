// Headless harness for M1 acceptance and maintenance: import a folder,
// search, inspect stats and run integrity without opening a window.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "app/library.h"
#include "edit/recipe_store.h"
#include "imaging/autopage.h"
#include "imaging/detect.h"
#include "imaging/load.h"
#include "imaging/process.h"
#include "ingest/mime_sniff.h"

using namespace jocasta;

namespace {

void drain(Library& lib, const char* label) {
    Event ev;
    while (lib.events().pop(ev)) {
        if (ev.type == EventType::ingest_done || ev.type == EventType::job_error)
            std::printf("%s: %s\n", label, ev.message.c_str());
    }
}

bool wait_events(Library& lib, EventType type, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        Event ev;
        while (lib.events().pop(ev)) {
            if (ev.type == type) return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

void wait_jobs(Library& lib) {
    while (lib.pending_jobs() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

int usage() {
    std::fprintf(stderr,
                 "usage: jocasta-cli <library> import <file-or-folder>...\n"
                 "       jocasta-cli <library> search <query>\n"
                 "       jocasta-cli <library> stats\n"
                 "       jocasta-cli <library> integrity [--hash]\n"
                 "       jocasta-cli <library> printers\n"
                 "       jocasta-cli <library> print --ids 1,2 --pdf out.pdf [--paper a4] [--landscape]\n"
                 "                              [--nup 2] [--range 1-3] [--gray] [--duplex long|short]\n"
                 "                              [--copies 2] [--printer NAME] [--header TEXT] [--footer TEXT]\n"
                 "                              [--page-numbers] [--margin MM] [--title TEXT]\n"
                 "       With --send instead of --pdf the composed job goes to the printer.\n"
                 "       jocasta-cli <library> makepdf --images a.jpg,b.png [--rotate 90] [--autocrop]\n"
                 "                              [--enhance] [--shadow] [--strength F] [--page a4|letter|image]\n"
                 "                              [--split] [--sensitivity F] [--per-page]\n"
                 "                              [--auto-page] [--mode color|enhanced|gray|bw|ink|magic|lighten]\n"
                 "                              [--corners FILE] [--apply-to-library] [--report FILE]\n"
                 "                              [--margin MM] [--category ID] [--tags a,b] [--title TEXT]\n"
                 "       --apply-to-library applies the same recipe to library images before the PDF.\n"
                 "       --report writes a JSON summary: per page, the applied stages and the confidence.\n"
                 "       jocasta-cli <library> category list\n"
                 "       jocasta-cli <library> category rename <id> <name>\n"
                 "       jocasta-cli <library> category delete <id> [--yes]\n"
                 "       Delete prints what would move and refuses without --yes.\n");
    return 2;
}

bool parse_ids(const std::string& text, std::vector<int64_t>& out) {
    out.clear();
    size_t pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && (text[pos] == ',' || text[pos] == ' ')) pos++;
        if (pos >= text.size()) break;
        int64_t value = 0;
        bool any = false;
        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
            value = value * 10 + (text[pos] - '0');
            pos++;
            any = true;
        }
        if (!any) return false;
        out.push_back(value);
    }
    return !out.empty();
}

// Strict numeric parsing: the whole token must be one finite number in range.
bool parse_float(const char* name, const char* text, float min, float max, float& out) {
    if (!text || !text[0]) {
        std::fprintf(stderr, "%s needs a number\n", name);
        return false;
    }
    char* end = nullptr;
    const float value = std::strtof(text, &end);
    if (end == text || *end != '\0') {
        std::fprintf(stderr, "%s is not a number: \"%s\"\n", name, text);
        return false;
    }
    if (!std::isfinite(value)) {
        std::fprintf(stderr, "%s must be a finite number\n", name);
        return false;
    }
    if (value < min || value > max) {
        std::fprintf(stderr, "%s must be between %g and %g\n", name, static_cast<double>(min),
                     static_cast<double>(max));
        return false;
    }
    out = value;
    return true;
}

int print_command(Library& lib, int argc, char** argv) {
    PrintOptions options;
    options.paper = paper_from_kind(PaperKind::a4);
    options.header_rule = false;
    std::vector<int64_t> ids;
    std::string pdf;
    bool send = false;

    for (int i = 3; i < argc; i++) {
        std::string arg = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", name);
                return {};
            }
            return argv[++i];
        };
        if (arg == "--ids") {
            if (!parse_ids(next("--ids"), ids)) {
                std::fprintf(stderr, "bad --ids list\n");
                return 1;
            }
        } else if (arg == "--pdf") {
            pdf = next("--pdf");
        } else if (arg == "--send") {
            send = true;
        } else if (arg == "--paper") {
            std::string name = next("--paper");
            if (name == "a3") options.paper = paper_from_kind(PaperKind::a3);
            else if (name == "a5") options.paper = paper_from_kind(PaperKind::a5);
            else if (name == "letter") options.paper = paper_from_kind(PaperKind::letter);
            else if (name == "legal") options.paper = paper_from_kind(PaperKind::legal);
            else options.paper = paper_from_kind(PaperKind::a4);
        } else if (arg == "--landscape") {
            options.landscape = true;
        } else if (arg == "--nup") {
            options.pages_per_sheet = std::atoi(next("--nup").c_str());
        } else if (arg == "--range") {
            options.sheet_range = next("--range");
        } else if (arg == "--gray") {
            options.grayscale = true;
        } else if (arg == "--page-numbers") {
            options.page_numbers = true;
        } else if (arg == "--duplex") {
            std::string mode = next("--duplex");
            options.duplex = mode == "long" ? DuplexMode::long_edge
                             : mode == "short" ? DuplexMode::short_edge
                                               : DuplexMode::simplex;
        } else if (arg == "--copies") {
            options.copies = std::atoi(next("--copies").c_str());
        } else if (arg == "--printer") {
            options.printer = next("--printer");
        } else if (arg == "--header") {
            options.header = next("--header");
            options.header_rule = true;
        } else if (arg == "--footer") {
            options.footer = next("--footer");
        } else if (arg == "--margin") {
            float mm = static_cast<float>(std::atof(next("--margin").c_str()));
            options.margins = {mm, mm, mm, mm};
        } else if (arg == "--title") {
            options.title = next("--title");
        } else {
            std::fprintf(stderr, "unknown print option %s\n", arg.c_str());
            return 1;
        }
    }
    if (ids.empty()) {
        std::fprintf(stderr, "print needs --ids\n");
        return 1;
    }
    if (pdf.empty() && !send) {
        std::fprintf(stderr, "print needs --pdf or --send\n");
        return 1;
    }
    if (!pdf.empty()) {
        if (auto st = lib.print_export(ids, options, pdf); !st) {
            std::fprintf(stderr, "cannot write %s: %s\n", pdf.c_str(), st.message.c_str());
            return 1;
        }
        std::printf("wrote %s\n", pdf.c_str());
        if (!send) return 0;
    }
    uint64_t gen = lib.print_start(ids, options);
    if (!gen) {
        std::fprintf(stderr, "cannot start the print job\n");
        return 1;
    }
    if (!wait_events(lib, EventType::print_done, 120000)) {
        std::fprintf(stderr, "print timed out\n");
        return 1;
    }
    drain(lib, "print");
    return 0;
}

int printers_command(Library& lib) {
    auto printers = lib.printers();
    if (!printers) {
        std::fprintf(stderr, "cannot list printers: %s\n", printers.status().message.c_str());
        return 1;
    }
    if (printers->empty()) {
        std::printf("no printers found\n");
        return 0;
    }
    for (const auto& p : *printers) {
        std::printf("%s%s  %s%s\n", p.name.c_str(), p.default_printer ? " (default)" : "", p.state_text.c_str(),
                    p.accepting ? "" : "  [disabled]");
        if (!p.location.empty()) std::printf("    %s\n", p.location.c_str());
    }
    return 0;
}

std::vector<std::string> collect(const std::string& path) {
    std::vector<std::string> out;
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        for (auto it = std::filesystem::recursive_directory_iterator(
                 path, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file(ec)) out.push_back(it->path().string());
        }
    } else if (std::filesystem::is_regular_file(path, ec)) {
        out.push_back(path);
    }
    return out;
}

std::string json_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        } else out += c;
    }
    return out;
}

// Auto page on one file. Kept here so the CLI uses the same detector as the UI.
Status detect_page_quad(const std::string& path, AutoPageResult* out) {
    auto bitmap = load_image_rgba(path, 100);
    if (!bitmap) return bitmap.status();
    *out = detect_page(*bitmap);
    return {};
}

struct CornerEntry {
    std::string path;
    float corners[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    float deskew = 0.0f;
    bool has_corners = false;
};

// Reads the optional corners file. The format is deliberately tiny: a flat
// object per page, so a report from an earlier run can be edited and fed back.
Result<std::vector<CornerEntry>> read_corners(const std::string& path) {
    std::ifstream in(path);
    if (!in) return Status::error(Error::io, "cannot open the corners file");
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<CornerEntry> entries;
    size_t pos = 0;
    while ((pos = text.find('{', pos)) != std::string::npos) {
        const size_t end = text.find('}', pos);
        if (end == std::string::npos) break;
        const std::string body = text.substr(pos + 1, end - pos - 1);
        pos = end + 1;
        CornerEntry entry;
        if (auto value = json_field(body, "path")) entry.path = *value;
        if (entry.path.empty()) continue;
        if (auto value = json_field(body, "corners")) {
            // The recipe reader is not exposed; the corners are plain numbers
            // between brackets and commas.
            std::string text = *value;
            for (char& c : text)
                if (c == '[' || c == ']' || c == ',') c = ' ';
            std::istringstream in(text);
            float v[8];
            bool ok = true;
            for (int i = 0; i < 8 && ok; i++) ok = static_cast<bool>(in >> v[i]);
            if (ok) {
                std::copy(v, v + 8, entry.corners);
                entry.has_corners = true;
            }
        }
        if (auto value = json_field(body, "deskew")) {
            try {
                entry.deskew = std::stof(*value);
            } catch (...) {
            }
        }
        entries.push_back(std::move(entry));
    }
    if (entries.empty()) return Status::error(Error::invalid_argument, "the corners file lists no pages");
    return entries;
}

// Applies the same recipe to the library document that holds these bytes. The
// match is by content hash, so the caller may pass a copy of the file.
void apply_recipe_to_library(Library& lib, const std::string& path, const ImageOps& ops) {
    const int64_t id = lib.document_for_file(path);
    if (id <= 0) {
        std::fprintf(stderr, "%s: not in the library, skipped for --apply-to-library\n", path.c_str());
        return;
    }
    uint64_t gen = lib.apply_edit(id, recipe_from_image_ops(ops));
    if (!gen) return;
    Event ev;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (std::chrono::steady_clock::now() < deadline) {
        while (lib.events().pop(ev)) {
            if (ev.type == EventType::edit_done && ev.generation == gen) {
                if (ev.code != 0) std::fprintf(stderr, "%s: edit failed: %s\n", path.c_str(), ev.message.c_str());
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::fprintf(stderr, "%s: edit timed out\n", path.c_str());
}

std::vector<std::string> split_list(const std::string& text) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t comma = text.find(',', pos);
        if (comma == std::string::npos) comma = text.size();
        std::string part = text.substr(pos, comma - pos);
        if (!part.empty()) out.push_back(part);
        pos = comma + 1;
    }
    return out;
}

int makepdf_command(Library& lib, int argc, char** argv) {
    Library::ScanRequest request;
    std::string images;
    request.build.sizing = PageSizing::fit_page;
    request.build.page_width_mm = 210.0f;
    request.build.page_height_mm = 297.0f;
    request.build.margin_mm = 10.0f;

    // Options first, then apply them to every page. Keeps --rotate and friends
    // simple and order independent.
    int rotation = 0;
    bool autocrop = false, enhance = false, shadow = false, split = false, per_page = false;
    bool auto_page = false, apply_to_library = false;
    float strength = 0.6f, sensitivity = 0.5f;
    std::string page = "a4";
    std::string tags;
    std::string mode_name = "color";
    std::string corners_path;
    std::string report_path;
    for (int i = 3; i < argc; i++) {
        std::string arg = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        // Numeric options reject a following option token as a missing value.
        auto next_number = [&](const char* name) -> const char* {
            if (i + 1 >= argc || (argv[i + 1][0] == '-' && argv[i + 1][1] == '-')) {
                std::fprintf(stderr, "%s needs a value\n", name);
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--images") images = next("--images");
        else if (arg == "--rotate") {
            const char* text = next_number("--rotate");
            float value = 0.0f;
            if (!text || !parse_float("--rotate", text, -36000.0f, 36000.0f, value)) return 2;
            if (std::fmod(value, 90.0f) != 0.0f) {
                std::fprintf(stderr, "--rotate must be a multiple of 90\n");
                return 2;
            }
            rotation = (static_cast<int>(value) % 360 + 360) % 360;
        }
        else if (arg == "--autocrop") autocrop = true;
        else if (arg == "--enhance") enhance = true;
        else if (arg == "--shadow") shadow = true;
        else if (arg == "--split") split = true;
        else if (arg == "--per-page") per_page = true;
        else if (arg == "--auto-page") auto_page = true;
        else if (arg == "--apply-to-library") apply_to_library = true;
        else if (arg == "--mode") mode_name = next("--mode");
        else if (arg == "--corners") corners_path = next("--corners");
        else if (arg == "--report") report_path = next("--report");
        else if (arg == "--sensitivity") {
            const char* text = next_number("--sensitivity");
            if (!text || !parse_float("--sensitivity", text, 0.0f, 1.0f, sensitivity)) return 2;
        }
        else if (arg == "--strength") {
            const char* text = next_number("--strength");
            if (!text || !parse_float("--strength", text, 0.0f, 1.0f, strength)) return 2;
        }
        else if (arg == "--page") page = next("--page");
        else if (arg == "--margin") {
            const char* text = next_number("--margin");
            if (!text || !parse_float("--margin", text, 0.0f, 1000.0f, request.build.margin_mm)) return 2;
        }
        else if (arg == "--category") {
            const char* text = next_number("--category");
            if (!text) return 2;
            char* end = nullptr;
            const long long id = std::strtoll(text, &end, 10);
            if (end == text || *end != '\0') {
                std::fprintf(stderr, "--category is not a number: \"%s\"\n", text);
                return 2;
            }
            request.category_id = id;
        }
        else if (arg == "--tags") tags = next("--tags");
        else if (arg == "--title") request.title = next("--title");
        else {
            std::fprintf(stderr, "unknown option %s\n", arg.c_str());
            return 2;
        }
    }
    if (images.empty()) {
        std::fprintf(stderr, "--images is required\n");
        return 2;
    }
    if (page == "image") {
        request.build.sizing = PageSizing::image_size;
    } else if (page == "letter") {
        request.build.page_width_mm = 215.9f;
        request.build.page_height_mm = 279.4f;
    } else if (page != "a4") {
        std::fprintf(stderr, "--page takes a4, letter or image\n");
        return 2;
    }
    OutputMode mode = OutputMode::color;
    if (mode_name == "color" || mode_name == "colour") mode = OutputMode::color;
    else if (mode_name == "enhanced") mode = OutputMode::enhanced;
    else if (mode_name == "gray" || mode_name == "grey") mode = OutputMode::gray;
    else if (mode_name == "bw" || mode_name == "black_white") mode = OutputMode::black_white;
    else if (mode_name == "ink" || mode_name == "ink_saver") mode = OutputMode::ink_saver;
    else if (mode_name == "magic" || mode_name == "magic_color") mode = OutputMode::magic_color;
    else if (mode_name == "lighten") mode = OutputMode::lighten;
    else {
        std::fprintf(stderr, "--mode takes color, enhanced, gray, bw, ink, magic or lighten\n");
        return 2;
    }

    // Optional corners file: {"pages":[{"path":"a.jpg","corners":[...8],"deskew":-0.4}, ...]}.
    // Lets a caller reuse the quads auto page reported instead of re-detecting.
    std::vector<CornerEntry> corners;
    if (!corners_path.empty()) {
        auto parsed = read_corners(corners_path);
        if (!parsed) {
            std::fprintf(stderr, "cannot read %s: %s\n", corners_path.c_str(), parsed.status().message.c_str());
            return 1;
        }
        corners = std::move(*parsed);
    }
    auto corner_for = [&](const std::string& path) -> const CornerEntry* {
        for (const auto& entry : corners)
            if (entry.path == path) return &entry;
        return nullptr;
    };

    // The report lists what was applied per page so a batch can be audited.
    std::vector<std::string> report_lines;
    auto report_page = [&](const std::string& path, const AutoPageResult* quad, const ImageOps& ops) {
        char line[640];
        std::snprintf(line, sizeof line,
                      "  {\"path\":\"%s\",\"found\":%d,\"needs_review\":%d,\"confidence\":%.3f,"
                      "\"source\":\"%s\",\"deskew\":%.2f,\"rotation\":%d,\"shadow\":%.2f,\"mode\":\"%s\"}",
                      json_escape(path).c_str(), quad ? (quad->found ? 1 : 0) : 0,
                      quad ? (quad->needs_review ? 1 : 0) : 0, quad ? quad->quad.confidence : 0.0f,
                      quad ? json_escape(quad->quad.source).c_str() : "",
                      ops.deskew_degrees, ops.rotation, ops.clear_shadow ? ops.strength : 0.0f,
                      output_mode_name(ops.output_mode));
        report_lines.push_back(line);
    };

    for (const auto& path : split_list(images)) {
        Library::ScanPage scan_page;
        scan_page.path = path;
        scan_page.ops.rotation = rotation;
        scan_page.ops.autocrop = autocrop;
        scan_page.ops.enhance = enhance;
        scan_page.ops.clear_shadow = shadow;
        scan_page.ops.strength = strength;
        scan_page.ops.output_mode = mode;
        AutoPageResult quad;
        if (auto_page) {
            if (auto st = detect_page_quad(path, &quad); !st) {
                std::fprintf(stderr, "%s: %s\n", path.c_str(), st.message.c_str());
                return 1;
            }
            if (quad.found && !quad.needs_review) {
                std::copy(quad.quad.corners, quad.quad.corners + 8, scan_page.ops.quad);
                scan_page.ops.deskew_degrees = quad.deskew_degrees;
            } else {
                std::fprintf(stderr, "%s: page needs review (confidence %.2f)\n", path.c_str(),
                             quad.quad.confidence);
            }
        }
        if (const CornerEntry* entry = corner_for(path)) {
            if (entry->has_corners) std::copy(entry->corners, entry->corners + 8, scan_page.ops.quad);
            scan_page.ops.deskew_degrees = entry->deskew;
        }
        if (apply_to_library) apply_recipe_to_library(lib, path, scan_page.ops);
        report_page(path, auto_page ? &quad : nullptr, scan_page.ops);
        if (!split) {
            request.pages.push_back(std::move(scan_page));
            continue;
        }
        // Detection measures in the rotated frame, so rotate the copy first.
        auto bitmap = load_image_rgba(path, lib.config().limits.max_image_megapixels);
        if (!bitmap) {
            std::fprintf(stderr, "cannot read %s: %s\n", path.c_str(), bitmap.status().message.c_str());
            return 1;
        }
        if (auto st = rotate_image(*bitmap, rotation); !st) {
            std::fprintf(stderr, "cannot rotate %s: %s\n", path.c_str(), st.message.c_str());
            return 1;
        }
        auto regions = detect_regions(*bitmap, {.sensitivity = sensitivity, .min_area = 0.02f});
        // One region is the whole page; cropping to it (or to the gap above the
        // desk) would turn an ordinary scan into an ink block. Leave it whole.
        if (regions.size() < 2) {
            request.pages.push_back(std::move(scan_page));
            std::printf("%s: no split found, keeping the whole page\n", path.c_str());
            continue;
        }
        for (const auto& region : regions) {
            Library::ScanPage piece = scan_page;
            piece.ops.region_x0 = region.x0;
            piece.ops.region_y0 = region.y0;
            piece.ops.region_x1 = region.x1;
            piece.ops.region_y1 = region.y1;
            request.pages.push_back(std::move(piece));
        }
        std::printf("%s: split into %zu page(s)\n", path.c_str(), regions.size());
    }
    for (const auto& tag : split_list(tags)) request.tags.push_back(tag);
    request.pdfs_per_page = per_page;

    const int report_pages = static_cast<int>(request.pages.size());
    uint64_t gen = lib.scan_to_pdf(std::move(request));
    if (!gen) {
        std::fprintf(stderr, "scan request rejected\n");
        return 1;
    }
    // The backend emits one success event per created document (current 1..N,
    // total N), then a terminal error/cancel event, or a single code 3 event
    // when every page duplicates an existing document.
    std::vector<int64_t> created;
    std::string terminal_message;
    int terminal_code = 0;
    bool finished = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(600);
    while (!finished && std::chrono::steady_clock::now() < deadline) {
        Event ev;
        while (lib.events().pop(ev)) {
            if (ev.type != EventType::scan_done || ev.generation != gen) continue;
            terminal_message = ev.message;
            if (ev.code == 0) {
                if (ev.document_id && std::find(created.begin(), created.end(), ev.document_id) == created.end())
                    created.push_back(ev.document_id);
                if (ev.current >= ev.total) {
                    terminal_code = 0;
                    finished = true;
                    break;
                }
            } else {
                terminal_code = ev.code;
                finished = true;
                break;
            }
        }
        if (!finished) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    wait_jobs(lib);
    if (!finished) {
        std::fprintf(stderr, "scan failed: timed out\n");
        return 1;
    }
    if (!created.empty()) {
        if (created.size() == 1) {
            std::printf("created document %lld\n", static_cast<long long>(created.front()));
        } else {
            std::printf("created %zu documents:", created.size());
            for (int64_t id : created) std::printf(" %lld", static_cast<long long>(id));
            std::printf("\n");
        }
    }
    if (!report_path.empty()) {
        std::ofstream out(report_path);
        if (!out) {
            std::fprintf(stderr, "cannot write %s\n", report_path.c_str());
            return 1;
        }
        out << "{\"version\":1,\"pages\":" << report_pages << ",\"created\":[";
        for (size_t i = 0; i < created.size(); i++) out << (i ? "," : "") << created[i];
        out << "],\"items\":[\n";
        for (size_t i = 0; i < report_lines.size(); i++) out << report_lines[i] << (i + 1 < report_lines.size() ? ",\n" : "\n");
        out << "]}\n";
    }
    if (terminal_code == 0) {
        if (!terminal_message.empty()) std::printf("%s\n", terminal_message.c_str());
        return 0;
    }
    if (terminal_code == 3) {
        std::printf("%s\n", terminal_message.empty() ? "nothing new to create" : terminal_message.c_str());
        return 0;
    }
    if (terminal_code != 0) {
        std::fprintf(stderr, "scan failed: %s\n",
                     terminal_message.empty() ? "the scan was stopped" : terminal_message.c_str());
        return 1;
    }
    if (created.empty()) {
        std::fprintf(stderr, "scan failed: %s\n",
                     terminal_message.empty() ? "no document was created" : terminal_message.c_str());
        return 1;
    }
    if (!terminal_message.empty()) std::printf("%s\n", terminal_message.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    Library lib;
    if (auto st = lib.open(argv[1]); !st) {
        std::fprintf(stderr, "cannot open library: %s\n", st.message.c_str());
        return 1;
    }
    std::string command = argv[2];
    if (command == "import") {
        if (argc < 4) return usage();
        std::vector<std::string> files;
        for (int i = 3; i < argc; i++) {
            auto found = collect(argv[i]);
            files.insert(files.end(), found.begin(), found.end());
        }
        if (files.empty()) {
            std::fprintf(stderr, "no files found\n");
            return 1;
        }
        uint64_t batch = lib.import_paths(files);
        if (!wait_events(lib, EventType::ingest_done, 600000)) {
            std::fprintf(stderr, "import timed out\n");
            return 1;
        }
        drain(lib, "import");
        wait_jobs(lib);
        auto stats = lib.stats();
        lib.refresh_stats();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        stats = lib.stats();
        std::printf("batch %llu queued; jobs drained\n", static_cast<unsigned long long>(batch));
        if (stats) std::printf("library now holds %lld documents\n", (long long)stats->total_documents);
        return 0;
    }
    if (command == "search") {
        if (argc < 4) return usage();
        uint64_t gen = lib.search(argv[3], 0, 50);
        std::shared_ptr<SearchPage> page;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            if (lib.search_result(gen, page)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!page) {
            std::fprintf(stderr, "search timed out\n");
            return 1;
        }
        std::printf("%d result(s) for \"%s\"\n", page->total, argv[3]);
        for (const auto& hit : page->hits) {
            std::printf("  [%lld] %s (%s)\n      %s\n", (long long)hit.id, hit.title.c_str(),
                        hit.mime.c_str(), hit.snippet.c_str());
        }
        return 0;
    }
    if (command == "printers") return printers_command(lib);
    if (command == "print") return print_command(lib, argc, argv);
    if (command == "makepdf") return makepdf_command(lib, argc, argv);
    if (command == "category") {
        if (argc < 4) return usage();
        std::string action = argv[3];
        auto cats = lib.categories();
        if (!cats) {
            std::fprintf(stderr, "cannot list categories: %s\n", cats.status().message.c_str());
            return 1;
        }
        if (action == "list") {
            for (const auto& c : *cats)
                std::printf("%lld\t%s\t%s\t%lld documents\n", (long long)c.id,
                            c.parent_id ? "child" : "root", c.name.c_str(),
                            (long long)c.document_count);
            return 0;
        }
        if (action == "rename") {
            if (argc < 6) return usage();
            auto st = lib.rename_category(std::atoll(argv[4]), argv[5]);
            if (!st) {
                std::fprintf(stderr, "cannot rename: %s\n", st.message.c_str());
                return 1;
            }
            std::printf("renamed %s to %s\n", argv[4], argv[5]);
            return 0;
        }
        if (action == "delete") {
            if (argc < 5) return usage();
            int64_t id = std::atoll(argv[4]);
            auto impact = lib.category_impact(id);
            if (!impact) {
                std::fprintf(stderr, "cannot delete: %s\n", impact.status().message.c_str());
                return 1;
            }
            const char* destination = impact->destination_name.empty() ? "Uncategorized"
                                                                       : impact->destination_name.c_str();
            std::printf("delete \"%s\": %d document(s) and %d subcategor%s move to \"%s\"\n",
                        impact->name.c_str(), impact->document_count, impact->child_count,
                        impact->child_count == 1 ? "y" : "ies", destination);
            bool confirmed = false;
            for (int i = 5; i < argc; i++)
                if (std::strcmp(argv[i], "--yes") == 0) confirmed = true;
            if (!confirmed) {
                std::fprintf(stderr, "refusing without --yes\n");
                return 1;
            }
            auto st = lib.delete_category(id);
            if (!st) {
                std::fprintf(stderr, "cannot delete: %s\n", st.message.c_str());
                return 1;
            }
            std::printf("deleted %s\n", argv[4]);
            return 0;
        }
        return usage();
    }
    if (command == "stats") {
        lib.refresh_stats();
        wait_jobs(lib);
        auto stats = lib.stats();
        if (!stats) {
            std::fprintf(stderr, "stats unavailable\n");
            return 1;
        }
        std::printf("documents: %lld, bytes: %lld, trash: %lld, duplicates avoided: %lld\n",
                    (long long)stats->total_documents, (long long)stats->total_bytes,
                    (long long)stats->trashed_documents, (long long)stats->duplicates_avoided);
        for (const auto& t : stats->by_type)
            std::printf("  %-30s %6lld  %10lld bytes\n", t.name.c_str(), (long long)t.count,
                        (long long)t.bytes);
        return 0;
    }
    if (command == "integrity") {
        bool hash = argc > 3 && std::strcmp(argv[3], "--hash") == 0;
        lib.start_integrity(hash);
        wait_jobs(lib);
        auto report = lib.integrity();
        if (!report) {
            std::fprintf(stderr, "integrity check unavailable\n");
            return 1;
        }
        std::printf("scanned %lld: %lld missing, %lld orphans, %lld size, %lld hash\n",
                    (long long)report->scanned, (long long)report->missing, (long long)report->orphans,
                    (long long)report->size_mismatches, (long long)report->hash_mismatches);
        for (const auto& issue : report->issues)
            std::printf("  %s %s (%s)\n", issue.rel_path.c_str(), issue.detail.c_str(),
                        issue.document_id ? "document" : "orphan");
        return 0;
    }
    return usage();
}
