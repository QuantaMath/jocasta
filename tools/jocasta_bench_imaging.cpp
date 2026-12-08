// Imaging benchmark for the auto-clean pipeline. Writes one CSV-ish block to
// stdout so numbers can be copied into PROGRESS.md, and fails on a budget miss
// only when --strict is passed (CI keeps generous thresholds).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "edit/recipe_store.h"
#include "imaging/autoedit.h"
#include "imaging/autopage.h"
#include "imaging/detect.h"
#include "imaging/load.h"
#include "imaging/process.h"
#include "imaging/pyramid.h"
#include "imaging/shadow.h"
#include "jobs/parallel.h"
#include "pdf/build_pdf.h"
#include "render/thumbs.h"
#include "storage/sha256.h"

using namespace jocasta;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

Bitmap make_page(int w, int h, int variant) {
    Bitmap b;
    b.width = w;
    b.height = h;
    b.stride = w * 4;
    b.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    const int margin = std::min(w, h) / 14;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t* p = &b.pixels[(static_cast<size_t>(y) * w + x) * 4];
            const bool paper = x > margin && x < w - margin && y > margin && y < h - margin;
            int v = paper ? 238 : 70;
            if (paper && ((y / 22) % 4) == 0 && x > margin * 2 && x < w - margin * 2) v = 45;
            if (variant == 1 && paper) v = std::min(255, v + ((x * 20) / w));
            const double shade = 1.0 - 0.30 * (1.0 - static_cast<double>(x) / w);
            v = static_cast<int>(v * shade);
            p[0] = p[1] = p[2] = static_cast<uint8_t>(std::clamp(v, 0, 255));
            p[3] = 255;
        }
    }
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    bool strict = false;
    int pages = 10;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--strict") == 0) strict = true;
        else if (std::strcmp(argv[i], "--pages") == 0 && i + 1 < argc) pages = std::atoi(argv[++i]);
    }
    const int W = 4000, H = 3000;
    std::printf("auto-clean imaging bench\n");
    std::printf("machine: %u hardware threads, budget %d\n", std::thread::hardware_concurrency(), thread_budget());
    std::printf("page: %dx%d (%.1f MP)\n\n", W, H, W * (double)H / 1e6);

    Bitmap page = make_page(W, H, 0);
    const double page_mib = static_cast<double>(page.bytes()) / 1048576.0;
    std::printf("page memory: %.1f MiB RGBA\n", page_mib);

    auto t = Clock::now();
    Bitmap proxy = resize_rgba(page, 2000, 1500);
    std::printf("resize to 2000 px:            %8.1f ms\n", ms_since(t));

    ImageOps clean;
    clean.clear_shadow = true;
    clean.enhance = true;
    clean.strength = 0.6f;

    t = Clock::now();
    Bitmap full = page;
    process_image(full, clean);
    const double full_ms = ms_since(t);
    std::printf("shadow+enhance 12 MP:         %8.1f ms  (budget 1500)\n", full_ms);

    t = Clock::now();
    Bitmap small = proxy;
    process_image(small, clean);
    const double proxy_ms = ms_since(t);
    std::printf("shadow+enhance 2000 px:       %8.1f ms  (budget 100)\n", proxy_ms);

    t = Clock::now();
    Bitmap scaled = resize_rgba(page, 480, 360);
    process_image(scaled, clean);
    const double drag_ms = ms_since(t);
    std::printf("drag tier (480 px):           %8.1f ms\n", drag_ms);

    t = Clock::now();
    ShadowOptions shadow;
    shadow.strength = 0.6f;
    Bitmap shadowed = page;
    remove_shadow(shadowed, shadow);
    const double shadow_ms = ms_since(t);
    std::printf("shadow only 12 MP:            %8.1f ms\n", shadow_ms);

    t = Clock::now();
    const auto gain = shadow_gain_map(page, shadow);
    const double gain_ms = ms_since(t);
    std::printf("shadow gain map 12 MP:        %8.1f ms  (budget 150), %dx%d\n", gain_ms, gain.width,
                gain.height);

    t = Clock::now();
    Bitmap warped = page;
    const float quad[8] = {0.06f, 0.05f, 0.95f, 0.08f, 0.93f, 0.94f, 0.05f, 0.92f};
    warp_quad(warped, quad);
    std::printf("straighten 12 MP:             %8.1f ms\n", ms_since(t));

    t = Clock::now();
    const AutoPageResult autopage = detect_page(page);
    const double detect_ms = ms_since(t);
    std::printf("auto page 12 MP:              %8.1f ms  (budget 300) found=%d conf=%.2f\n", detect_ms,
                autopage.found ? 1 : 0, autopage.quad.confidence);

    // The real editor path: analyze once on a 900 px proxy, then render the
    // full page from that analysis. The analysis is what a preview, a commit
    // and a batch page all share.
    Bitmap proxy900 = resize_rgba(page, 900, 675);
    {
        // Where the analyze budget goes, so a regression names its stage.
        AutoPageOptions page_options;
        page_options.work_side = 900;
        t = Clock::now();
        const AutoPageResult proxy_page = detect_page(proxy900, page_options);
        const double proxy_detect_ms = ms_since(t);
        t = Clock::now();
        ShadowOptions proxy_shadow;
        proxy_shadow.work_side = 1024;
        const ShadowGainMap proxy_gain = shadow_gain_map(proxy900, proxy_shadow);
        const double proxy_gain_ms = ms_since(t);
        std::printf("  analyze: page %.1f ms (found=%d), gain map %.1f ms (%dx%d)\n", proxy_detect_ms,
                    proxy_page.found ? 1 : 0, proxy_gain_ms, proxy_gain.width, proxy_gain.height);
        // The same page with deskew off, to price the text-angle search.
        AutoPageOptions no_deskew = page_options;
        no_deskew.detect_deskew = false;
        t = Clock::now();
        const AutoPageResult page_without_skew = detect_page(proxy900, no_deskew);
        std::printf("  analyze: page without deskew %.1f ms (found=%d)\n", ms_since(t),
                    page_without_skew.found ? 1 : 0);
        t = Clock::now();
        const float skew = detect_skew(proxy900, 15.0f);
        std::printf("  analyze: deskew alone %.1f ms (%.2f deg)\n", ms_since(t), skew);
        t = Clock::now();
        const auto regions = detect_regions(proxy900);
        std::printf("  analyze: region scan %.1f ms (%zu boxes)\n", ms_since(t), regions.size());
    }
    t = Clock::now();
    const PageAnalysis analysis = analyze(proxy900);
    const double analyze_ms = ms_since(t);
    std::printf("analyze 900 px proxy:         %8.1f ms  (budget 50) found=%d conf=%.2f\n", analyze_ms,
                analysis.found ? 1 : 0, analysis.confidence);
    // One sample of a pool-backed stage wanders with scheduling. Repeat it and
    // report the median, which is what the budget is about.
    std::vector<double> analyze_runs;
    for (int i = 0; i < 8; i++) {
        t = Clock::now();
        const PageAnalysis again = analyze(proxy900);
        analyze_runs.push_back(ms_since(t));
        if (i == 0) (void)again;
    }
    std::sort(analyze_runs.begin(), analyze_runs.end());
    const double analyze_median = analyze_runs[analyze_runs.size() / 2];
    std::printf("analyze 900 px proxy, median: %8.1f ms  (budget 50)\n", analyze_median);

    ImageOps render_ops;
    render_ops.clear_shadow = true;
    render_ops.enhance = true;
    render_ops.strength = 0.6f;
    render_ops.deskew_degrees = analysis.found ? analysis.skew_deg : 2.0f;
    render_ops.output_mode = OutputMode::magic_color;
    if (analysis.found) std::copy(analysis.quad, analysis.quad + 8, render_ops.quad);
    t = Clock::now();
    auto rendered = render(page, render_ops, analysis);
    const double render_ms = ms_since(t);
    std::printf("render 12 MP (warp+shadow+magic): %5.1f ms (budget 300) ok=%d %dx%d\n", render_ms,
                rendered.ok() ? 1 : 0, rendered.ok() ? rendered->width : 0,
                rendered.ok() ? rendered->height : 0);
    // One resample: rendering twice must not change the timing much, which is
    // what a second interpolation pass would show.
    t = Clock::now();
    auto again = render(page, render_ops, analysis);
    const double render_again_ms = ms_since(t);
    std::printf("render 12 MP again:           %8.1f ms  (same path, warm)\n", render_again_ms);

    t = Clock::now();
    auto png = encode_png(warped);
    std::printf("PNG encode 12 MP:             %8.1f ms (%.1f MiB)\n", ms_since(t),
                png ? static_cast<double>(png->size()) / 1048576.0 : 0.0);

    // Pyramid: the same decode serves every preview size afterwards.
    t = Clock::now();
    ImagePyramid pyramid;
    pyramid.set(1, make_page(W, H, 1));
    const double pyramid_ms = ms_since(t);
    t = Clock::now();
    auto half = pyramid.level(1, 1);
    const double hit_us = ms_since(t) * 1000.0;
    std::printf("pyramid build (4 levels):     %8.1f ms, hit %.1f us, %.1f MiB\n", pyramid_ms, hit_us,
                static_cast<double>(pyramid.usage()) / 1048576.0);

    // 100-page batch: hold every page (the pre-streaming shape) versus one at
    // a time, which is what the streaming writer will do.
    const int batch = pages;
    t = Clock::now();
    size_t peak_held = 0;
    {
        std::vector<Bitmap> held;
        held.reserve(static_cast<size_t>(batch));
        for (int i = 0; i < batch; i++) {
            held.push_back(make_page(W, H, i % 2));
            peak_held = std::max(peak_held, held.size() * held.back().bytes());
        }
    }
    std::printf("batch %d pages built+held:     %8.1f ms, peak %.1f MiB\n", batch, ms_since(t),
                static_cast<double>(peak_held) / 1048576.0);

    // Parallel rows: a shadow-style pass over one page at N threads.
    t = Clock::now();
    std::vector<int> sums(static_cast<size_t>(H), 0);
    parallel_rows(H, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            long sum = 0;
            for (int x = 0; x < W; x++) sum += page.pixels[(static_cast<size_t>(y) * W + x) * 4];
            sums[static_cast<size_t>(y)] = static_cast<int>(sum / W);
        }
    });
    const double par_ms = ms_since(t);
    t = Clock::now();
    for (int y = 0; y < H; y++) {
        long sum = 0;
        for (int x = 0; x < W; x++) sum += page.pixels[(static_cast<size_t>(y) * W + x) * 4];
        sums[static_cast<size_t>(y)] = static_cast<int>(sum / W);
    }
    const double serial_ms = ms_since(t);
    std::printf("row pass serial / parallel:   %8.1f / %.1f ms\n", serial_ms, par_ms);

    // PDF writer, streaming shape: 10 pages, one at a time.
    std::vector<Bitmap> pdf_pages;
    pdf_pages.push_back(make_page(1200, 900, 0));
    t = Clock::now();
    PdfBuildOptions build;
    const auto path = std::filesystem::temp_directory_path() / "jocasta-bench-auto-clean.pdf";
    auto st = write_image_pdf(pdf_pages, build, path);
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    std::printf("PDF 1 x 1200x900:             %8.1f ms (%.2f MiB)%s\n", ms_since(t),
                static_cast<double>(size) / 1048576.0, st.ok() ? "" : " FAILED");
    std::filesystem::remove(path, ec);

    // Batch: 100 pages through the streaming writer, one page in memory at a
    // time. Peak RSS is the figure that matters; pages are generated small so
    // the run stays quick on a busy machine.
    {
        const int batch_pages = 100;
        const std::filesystem::path batch_path = std::filesystem::temp_directory_path() / "jocasta-bench-batch.pdf";
        PdfImageWriter writer;
        t = Clock::now();
        Status opened = writer.open(build, batch_path);
        size_t peak = 0;
        if (opened) {
            for (int i = 0; i < batch_pages; i++) {
                Bitmap page_i = make_page(1200, 900, i % 3);
                peak = std::max(peak, page_i.bytes());
                if (auto st = writer.add_page(page_i); !st) { opened = st; break; }
            }
            if (opened) opened = writer.finish();
        }
        const double batch_ms = ms_since(t);
        std::error_code ec2;
        const auto batch_size = std::filesystem::file_size(batch_path, ec2);
        std::printf("PDF batch 100 pages:          %8.1f ms (%.2f MiB, peak page %.1f MiB)%s\n", batch_ms,
                    static_cast<double>(batch_size) / 1048576.0, static_cast<double>(peak) / 1048576.0,
                    opened.ok() ? "" : " FAILED");
        std::filesystem::remove(batch_path, ec2);
    }

    std::printf("\nbudgets: analyze <= 50, render <= 300, proxy <= 100, full <= 1500, drag <= 30, detect <= 300, gain map <= 150 ms\n");
    bool ok = proxy_ms <= 100.0 && full_ms <= 1500.0 && drag_ms <= 30.0 && detect_ms <= 300.0 &&
              gain_ms <= 150.0 && analyze_median <= 50.0 && render_ms <= 300.0;
    std::printf("result: %s\n", ok ? "PASS" : "MISS");
    return (strict && !ok) ? 1 : 0;
}
