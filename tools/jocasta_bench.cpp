// Synthetic search benchmark (Section 10): 100,000 documents, FTS5 + trigram.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "db/repo.h"
#include "platform.h"
#include "search/query_parser.h"
#include "search/search_service.h"

using namespace jocasta;
using Clock = std::chrono::steady_clock;

static double ms(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

int main(int argc, char** argv) {
    int n = argc > 1 ? std::atoi(argv[1]) : 100000;
    if (n <= 0) n = 100000;
    auto dir = std::filesystem::temp_directory_path() / ("jocasta-bench-" + std::to_string(process_id()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto repo = make_sqlite_repo();
    if (auto st = repo->open(dir / "library.db"); !st) {
        std::fprintf(stderr, "open: %s\n", st.message.c_str());
        return 1;
    }
    const char* words[] = {"invoice", "budget", "report", "archive", "meeting", "contract",
                           "photo", "scan", "letter", "receipt", "summary", "project"};
    const char* mimes[] = {"application/pdf", "image/png", "text/plain", "image/jpeg"};
    std::printf("inserting %d documents...\n", n);
    auto t0 = Clock::now();
    for (int i = 0; i < n; i++) {
        Document d;
        char sha[65];
        std::snprintf(sha, sizeof sha, "%064x", i + 1);
        d.sha256 = sha;
        d.title = std::string("Document ") + std::to_string(i) + " " + words[i % 12];
        d.orig_name = d.title + ".bin";
        d.rel_path = "files/aa/bb/" + d.sha256 + ".bin";
        d.mime = mimes[i % 4];
        d.size_bytes = 1000 + (i % 500) * 4096;
        d.added_at = "2026-01-02T03:04:05Z";
        d.modified_at = d.added_at;
        DocText text;
        text.body = std::string("The ") + words[(i / 2) % 12] + " " + words[(i / 3) % 12] + " for item " +
                    std::to_string(i) + " mentions the " + words[(i / 5) % 12] + " and the " +
                    words[(i / 7) % 12] + ". Unique token u" + std::to_string(i) + ".";
        std::vector<std::string> tags;
        if (i % 10 == 0) tags.push_back("Finance");
        if (i % 25 == 0) tags.push_back("Archive");
        if (auto id = repo->insert_document(d, text, tags); !id) {
            std::fprintf(stderr, "insert %d: %s\n", i, id.status().message.c_str());
            return 1;
        }
    }
    auto t1 = Clock::now();
    std::printf("insert: %.2f s (%.0f docs/s)\n", ms(t0, t1) / 1000.0, n / (ms(t0, t1) / 1000.0));

    // The import batch ends with a checkpoint, as Library does.
    repo->checkpoint();
    SearchService service(*repo);
    {
        std::error_code ec;
        std::printf("wal size after checkpoint: %lld\n",
                    (long long)std::filesystem::file_size(dir / "library.db-wal", ec));
        auto a = Clock::now();
        auto p = repo->search(parse_query("invoice"), 0, 50);
        auto b = Clock::now();
        auto c = Clock::now();
        auto n = repo->name_fragment("invoice", 100);
        auto d = Clock::now();
        std::printf("diagnostic: repo.search %.2f ms (total %d), trigram %.2f ms (%d)\n",
                    ms(a, b), p ? p->total : -1, ms(c, d), n ? n->total : -1);
    }
    struct Case { const char* query; };
    const Case cases[] = {
        {"invoice"}, {"budget report"}, {"\"budget report\""}, {"invoice -meeting"},
        {"tag:Finance"}, {"type:pdf"}, {"size:>1mb"}, {"u999"}, {"zebr"}, {"before:2026-01-01"}, {"budget"},
    };
    for (const auto& c : cases) {
        double total = 0, worst = 0;
        int results = 0;
        for (int k = 0; k < 20; k++) {
            auto a = Clock::now();
            auto page = service.search(c.query, 0, 50);
            auto b = Clock::now();
            double t = ms(a, b);
            total += t;
            if (t > worst) worst = t;
            if (page) results = page->total;
        }
        std::printf("%-24s avg %6.2f ms  worst %6.2f ms  total %d\n", c.query, total / 20.0, worst, results);
    }
    {
        double total = 0, worst = 0;
        for (int k = 0; k < 20; k++) {
            auto a = Clock::now();
            auto page = service.search("", 0, 50);
            auto b = Clock::now();
            double t = ms(a, b);
            total += t;
            if (t > worst) worst = t;
        }
        std::printf("%-24s avg %6.2f ms  worst %6.2f ms\n", "(list page)", total / 20.0, worst);
    }
    repo->close();
    if (getenv("JOCASTA_BENCH_KEEP")) std::printf("kept %s\n", dir.string().c_str());
    else std::filesystem::remove_all(dir);
    return 0;
}
