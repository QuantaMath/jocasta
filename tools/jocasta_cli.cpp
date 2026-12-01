// Headless harness for M1 acceptance and maintenance: import a folder,
// search, inspect stats and run integrity without opening a window.
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "app/library.h"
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
                 "       With --send instead of --pdf the composed job goes to CUPS.\n"
                 "       jocasta-cli <library> makepdf --images a.jpg,b.png [--rotate 90] [--autocrop]\n"
                 "                              [--enhance] [--shadow] [--strength F] [--page a4|letter|image]\n"
                 "                              [--margin MM] [--category ID] [--tags a,b] [--title TEXT]\n");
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
        std::printf("no CUPS printers found\n");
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
    bool autocrop = false, enhance = false, shadow = false;
    float strength = 0.6f;
    std::string page = "a4";
    std::string tags;
    for (int i = 3; i < argc; i++) {
        std::string arg = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--images") images = next("--images");
        else if (arg == "--rotate") rotation = std::atoi(next("--rotate").c_str());
        else if (arg == "--autocrop") autocrop = true;
        else if (arg == "--enhance") enhance = true;
        else if (arg == "--shadow") shadow = true;
        else if (arg == "--strength") strength = static_cast<float>(std::atof(next("--strength").c_str()));
        else if (arg == "--page") page = next("--page");
        else if (arg == "--margin") request.build.margin_mm = static_cast<float>(std::atof(next("--margin").c_str()));
        else if (arg == "--category") request.category_id = std::atoll(next("--category").c_str());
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
    for (const auto& path : split_list(images)) {
        Library::ScanPage scan_page;
        scan_page.path = path;
        scan_page.ops.rotation = rotation;
        scan_page.ops.autocrop = autocrop;
        scan_page.ops.enhance = enhance;
        scan_page.ops.clear_shadow = shadow;
        scan_page.ops.strength = strength;
        request.pages.push_back(std::move(scan_page));
    }
    for (const auto& tag : split_list(tags)) request.tags.push_back(tag);

    uint64_t gen = lib.scan_to_pdf(std::move(request));
    if (!gen) {
        std::fprintf(stderr, "scan request rejected\n");
        return 1;
    }
    int64_t doc_id = 0;
    std::string failure;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(600);
    while (std::chrono::steady_clock::now() < deadline) {
        Event ev;
        while (lib.events().pop(ev)) {
            if (ev.type != EventType::scan_done || ev.generation != gen) continue;
            doc_id = ev.document_id;
            if (ev.code != 0) failure = ev.message;
        }
        if (doc_id || !failure.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    wait_jobs(lib);
    if (doc_id) {
        std::printf("created document %lld\n", static_cast<long long>(doc_id));
        return 0;
    }
    std::fprintf(stderr, "scan failed: %s\n", failure.empty() ? "timed out" : failure.c_str());
    return 1;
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
