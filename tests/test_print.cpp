#include "doctest.h"

#include <fstream>
#include <string>
#include <vector>

#include "print/composer.h"
#include "print/cups.h"
#include "print/layout.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

TEST_CASE("paper sizes swap for landscape") {
    PrintOptions options;
    options.paper = paper_from_kind(PaperKind::a4);
    auto portrait = sheet_size(options);
    CHECK(portrait.width == doctest::Approx(210.0));
    CHECK(portrait.height == doctest::Approx(297.0));

    options.landscape = true;
    auto landscape = sheet_size(options);
    CHECK(landscape.width == doctest::Approx(297.0));
    CHECK(landscape.height == doctest::Approx(210.0));

    // Letter is shorter than A4 but wider.
    options.paper = paper_from_kind(PaperKind::letter);
    options.landscape = false;
    auto letter = sheet_size(options);
    CHECK(letter.width == doctest::Approx(215.9));
    CHECK(letter.height == doctest::Approx(279.4));

    CHECK(std::string(paper_name(PaperKind::letter)) == "Letter");
    CHECK(std::string(paper_media_name(paper_from_kind(PaperKind::a5))) == "A5");
}

TEST_CASE("n-up grids cover every supported page count") {
    int columns = 0, rows = 0;
    nup_grid(1, &columns, &rows);
    CHECK(columns == 1);
    CHECK(rows == 1);
    nup_grid(2, &columns, &rows);
    CHECK(columns == 2);
    CHECK(rows == 1);
    nup_grid(4, &columns, &rows);
    CHECK(columns == 2);
    CHECK(rows == 2);
    nup_grid(6, &columns, &rows);
    CHECK(columns == 3);
    CHECK(rows == 2);
    nup_grid(9, &columns, &rows);
    CHECK(columns == 3);
    CHECK(rows == 3);
    nup_grid(16, &columns, &rows);
    CHECK(columns == 4);
    CHECK(rows == 4);

    PrintOptions options;
    options.pages_per_sheet = 4;
    CHECK(sheet_count_for(options, 0) == 0);
    CHECK(sheet_count_for(options, 1) == 1);
    CHECK(sheet_count_for(options, 4) == 1);
    CHECK(sheet_count_for(options, 5) == 2);
    CHECK(sheet_count_for(options, 9) == 3);
}

TEST_CASE("pages are placed inside the margins and inside their cells") {
    PrintOptions options;
    options.paper = paper_from_kind(PaperKind::a4);
    options.pages_per_sheet = 4;
    options.margins = {12.0f, 12.0f, 12.0f, 12.0f};
    options.header_rule = false;   // no chrome strip, so the area is exact

    std::vector<SourcePage> pages(4);
    for (int i = 0; i < 4; i++) {
        pages[static_cast<size_t>(i)].document_index = i;
        pages[static_cast<size_t>(i)].page = 0;
        pages[static_cast<size_t>(i)].width_mm = 210.0f;
        pages[static_cast<size_t>(i)].height_mm = 297.0f;
    }

    SheetPlan plan = plan_sheet(options, pages, 0);
    REQUIRE(plan.pages.size() == 4);
    CHECK(plan.columns == 2);
    CHECK(plan.rows == 2);

    for (const auto& placed : plan.pages) {
        CHECK(placed.x_mm >= 12.0f - 0.01f);
        CHECK(placed.y_mm >= 12.0f - 0.01f);
        CHECK(placed.x_mm + placed.width_mm <= 210.0f - 12.0f + 0.01f);
        CHECK(placed.y_mm + placed.height_mm <= 297.0f - 12.0f + 0.01f);
    }
    // The four cells are distinct: one page per quadrant.
    CHECK(plan.pages[0].x_mm < plan.pages[1].x_mm);
    CHECK(plan.pages[0].y_mm < plan.pages[2].y_mm);

    // A second sheet starts after the first four pages.
    std::vector<SourcePage> five(5);
    for (int i = 0; i < 5; i++) {
        five[static_cast<size_t>(i)].document_index = i;
        five[static_cast<size_t>(i)].width_mm = 100.0f;
        five[static_cast<size_t>(i)].height_mm = 100.0f;
    }
    SheetPlan second = plan_sheet(options, five, 1);
    REQUIRE(second.pages.size() == 1);
    CHECK(second.pages[0].document_index == 4);
}

TEST_CASE("fit modes scale as documented") {
    std::vector<SourcePage> pages(1);
    pages[0].width_mm = 200.0f;
    pages[0].height_mm = 200.0f;

    PrintOptions options;
    options.paper = paper_from_kind(PaperKind::a4);
    options.header_rule = false;
    options.margins = {10, 10, 10, 10};

    // Fit fills the 190 mm cell in both directions, enlarging small pages.
    SheetPlan fit = plan_sheet(options, pages, 0);
    CHECK(fit.pages[0].width_mm == doctest::Approx(190.0));

    // A small page grows to fill the cell instead of printing tiny.
    std::vector<SourcePage> small(1);
    small[0].width_mm = 100.0f;
    small[0].height_mm = 150.0f;
    SheetPlan grown = plan_sheet(options, small, 0);
    CHECK(grown.pages[0].height_mm == doctest::Approx(277.0));
    CHECK(grown.pages[0].width_mm == doctest::Approx(184.667f));

    options.fit = FitMode::custom;
    options.scale_percent = 50;
    SheetPlan half = plan_sheet(options, pages, 0);
    CHECK(half.pages[0].width_mm == doctest::Approx(100.0));

    // Fill covers the cell, so it grows past the fit size.
    options.fit = FitMode::fill;
    SheetPlan fill = plan_sheet(options, pages, 0);
    CHECK(fill.pages[0].width_mm > 190.0f);

    // Actual keeps 100% regardless of the cell.
    options.fit = FitMode::actual;
    SheetPlan actual = plan_sheet(options, pages, 0);
    CHECK(actual.pages[0].width_mm == doctest::Approx(200.0));
}

TEST_CASE("sheet ranges parse, clamp and reject bad input") {
    std::vector<int> out;
    CHECK(parse_sheet_range("", 5, out));
    CHECK(out.size() == 5);

    CHECK(parse_sheet_range("1", 5, out));
    REQUIRE(out.size() == 1);
    CHECK(out[0] == 0);

    CHECK(parse_sheet_range("2-4", 5, out));
    REQUIRE(out.size() == 3);
    CHECK(out[0] == 1);
    CHECK(out[2] == 3);

    CHECK(parse_sheet_range("1,3,5", 5, out));
    REQUIRE(out.size() == 3);
    CHECK(out[2] == 4);

    // Out-of-range entries are dropped, reversed ranges are accepted.
    CHECK(parse_sheet_range("4-2,9", 5, out));
    REQUIRE(out.size() == 3);
    CHECK(out[0] == 1);
    CHECK(out[2] == 3);

    CHECK_FALSE(parse_sheet_range("abc", 5, out));
    CHECK_FALSE(parse_sheet_range("1-", 5, out));
    CHECK_FALSE(parse_sheet_range("1;2", 5, out));
}

TEST_CASE("chrome text expands placeholders") {
    std::string text = expand_chrome_text("{title} {date} page {page} of {pages} on {printer}", "Invoice", 2, 7,
                                          "Office", "2026-12-01");
    CHECK(text == "Invoice 2026-12-01 page 2 of 7 on Office");
    // An empty date falls back to today rather than printing braces.
    std::string fallback = expand_chrome_text("{date}", "t", 1, 1, "", "");
    CHECK(fallback.size() == 10);
    CHECK(fallback.find('{') == std::string::npos);
}

TEST_CASE("lpstat output maps to printer entries") {
    const std::string text =
        "printer HP_LaserJet disabled since Sun 29 Nov 2026 11:53:13 AM +0330 -\n"
        "\tPrinter disappeared or cups-browsed shutdown\n"
        "printer Office is idle.  enabled since Mon 01 Dec 2026 09:00:00 AM +0330\n"
        "system default destination: Office\n"
        "device for HP_LaserJet: usb://HP/LaserJet%20M506?serial=BF4C01\n"
        "device for Office: ipp://192.168.1.20/ipp/print\n";
    auto printers = parse_lpstat(text);
    REQUIRE(printers.size() == 2);

    CHECK(printers[0].name == "HP_LaserJet");
    CHECK_FALSE(printers[0].accepting);
    CHECK(printers[0].state_text == "disabled");
    CHECK(printers[0].location.find("usb://") == 0);

    CHECK(printers[1].name == "Office");
    CHECK(printers[1].accepting);
    CHECK(printers[1].state_text == "idle");
    CHECK(printers[1].default_printer);
    CHECK_FALSE(printers[0].default_printer);
    CHECK(printers[1].location == "ipp://192.168.1.20/ipp/print");
}

TEST_CASE("lpstat without printers or a default is not an error") {
    CHECK(parse_lpstat("").empty());
    CHECK(parse_lpstat("no system default destination\n").empty());

    auto printers = parse_lpstat("printer Solo is idle.  enabled since now\n");
    REQUIRE(printers.size() == 1);
    CHECK_FALSE(printers[0].default_printer);
}

TEST_CASE("lp arguments carry every selected option") {
    PrintOptions options;
    options.copies = 3;
    options.printer = "Office";
    options.paper = paper_from_kind(PaperKind::a4);
    options.landscape = true;
    options.pages_per_sheet = 4;
    options.sheet_range = "1-3";
    options.grayscale = true;
    options.duplex = DuplexMode::long_edge;
    options.title = "Quarterly report";

    auto args = lp_arguments(options, "/tmp/job.pdf");
    auto joined = [&] {
        std::string all;
        for (const auto& a : args) all += a + " ";
        return all;
    }();
    CHECK(joined.find("-n 3 ") != std::string::npos);
    CHECK(joined.find("-d Office ") != std::string::npos);
    CHECK(joined.find("media=A4") != std::string::npos);
    CHECK(joined.find("landscape") != std::string::npos);
    CHECK(joined.find("number-up=4") != std::string::npos);
    CHECK(joined.find("page-ranges=1-3") != std::string::npos);
    CHECK(joined.find("ColorModel=Gray") != std::string::npos);
    CHECK(joined.find("sides=two-sided-long-edge") != std::string::npos);
    CHECK(joined.find("-t Quarterly report") != std::string::npos);
    CHECK(args.back() == "/tmp/job.pdf");

    // A single-sided default job stays minimal.
    PrintOptions plain;
    plain.paper = paper_from_kind(PaperKind::a4);
    auto minimal = lp_arguments(plain, "/tmp/x.pdf");
    std::string text;
    for (const auto& a : minimal) text += a + " ";
    CHECK(text.find("sides=") == std::string::npos);
    CHECK(text.find("number-up=") == std::string::npos);
    CHECK(text.find("ColorModel") == std::string::npos);
    CHECK(text.find("-d ") == std::string::npos);
}

TEST_CASE("a custom paper size reaches lp in points") {
    PrintOptions options;
    options.paper.kind = PaperKind::custom;
    options.paper.width_mm = 100.0f;
    options.paper.height_mm = 150.0f;
    auto args = lp_arguments(options, "/tmp/x.pdf");
    bool found = false;
    for (const auto& a : args) {
        if (a.rfind("media=Custom.", 0) == 0) {
            found = true;
            // 100 mm ≈ 283.5 pt, 150 mm ≈ 425.2 pt
            CHECK(a.find("283.5") != std::string::npos);
            CHECK(a.find("425.2") != std::string::npos);
        }
    }
    CHECK(found);
}

TEST_CASE("composition writes one PDF sheet per N-up group") {
    ComposeInput input;
    input.sources.push_back({1, "sample", data_path("sample.pdf")});
    input.options.paper = paper_from_kind(PaperKind::a4);
    input.options.title = "Compose test";
    input.options.header_rule = false;

    auto pages = collect_pages(input);
    REQUIRE(pages);
    CHECK(pages->size() == 2);   // the sample has two pages
    CHECK(pages->at(0).width_mm > 100.0f);

    TempDir dir;
    auto one = dir.path / "one.pdf";
    REQUIRE(write_pdf(input, *pages, one));
    CHECK(std::filesystem::file_size(one) > 500);

    input.options.pages_per_sheet = 2;
    auto two = dir.path / "two.pdf";
    REQUIRE(write_pdf(input, *pages, two));

    // Reopening proves the file is a valid PDF with the expected sheet count.
    auto reopen = [](const std::filesystem::path& path) {
        ComposeInput probe;
        probe.sources.push_back({1, "probe", path});
        return collect_pages(probe);
    };
    auto one_pages = reopen(one);
    REQUIRE(one_pages);
    CHECK(one_pages->size() == 2);   // two source pages on two sheets
    auto two_pages = reopen(two);
    REQUIRE(two_pages);
    CHECK(two_pages->size() == 1);   // both pages on one sheet
    CHECK(two_pages->at(0).width_mm > 200.0f);   // A4 width
}

TEST_CASE("preview renders the composed sheet at the requested dpi") {
    ComposeInput input;
    input.sources.push_back({1, "sample", data_path("sample.pdf")});
    input.options.paper = paper_from_kind(PaperKind::a4);
    input.options.header_rule = false;

    auto pages = collect_pages(input);
    REQUIRE(pages);

    auto preview = render_sheet(input, *pages, 0, 96);
    REQUIRE(preview);
    // A4 at 96 dpi is 794 x 1123 px.
    CHECK(preview->width == doctest::Approx(794).epsilon(0.01));
    CHECK(preview->height == doctest::Approx(1123).epsilon(0.01));
    CHECK(preview->pixels.size() == static_cast<size_t>(preview->stride) * preview->height);

    // Something was drawn: not every pixel is white.
    bool ink = false;
    for (size_t i = 0; i < preview->pixels.size() && !ink; i += 4)
        ink = preview->pixels[i] < 200 || preview->pixels[i + 1] < 200 || preview->pixels[i + 2] < 200;
    CHECK(ink);

    // An out-of-range sheet is rejected rather than silently returning sheet 0.
    CHECK_FALSE(render_sheet(input, *pages, 5, 96));
}

TEST_CASE("grayscale conversion flattens colour") {
    Bitmap bitmap;
    bitmap.width = 2;
    bitmap.height = 1;
    bitmap.stride = 8;
    bitmap.pixels = {255, 0, 0, 255, 0, 255, 0, 255};
    to_grayscale(bitmap);
    CHECK(bitmap.pixels[0] == bitmap.pixels[1]);
    CHECK(bitmap.pixels[1] == bitmap.pixels[2]);
    CHECK(bitmap.pixels[4] == bitmap.pixels[5]);
    CHECK(bitmap.pixels[5] == bitmap.pixels[6]);
    CHECK(bitmap.pixels[3] == 255);   // alpha untouched
}

TEST_CASE("printing a missing file fails instead of crashing") {
    ComposeInput input;
    input.sources.push_back({1, "gone", data_path("does-not-exist.pdf")});
    auto pages = collect_pages(input);
    CHECK_FALSE(pages);
    CHECK(pages.status().code == Error::not_found);
}
