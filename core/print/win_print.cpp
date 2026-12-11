// Windows print backend: the spooler enumerates destinations and GDI renders
// the composed PDF onto a printer DC. Windows has no CUPS, so cups.cpp
// dispatches here; nothing is handed to an external PDF app.
#include "print/cups.h"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winspool.h>

#include <mupdf/fitz.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "platform.h"

namespace jocasta {
namespace {

std::string from_wide(const wchar_t* text) {
    if (!text || !*text) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(static_cast<size_t>(size) - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring to_wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (size <= 1) return {};
    std::wstring out(static_cast<size_t>(size) - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), size);
    return out;
}

std::wstring default_printer_name() {
    DWORD size = 0;
    GetDefaultPrinterW(nullptr, &size);
    if (size == 0) return {};
    std::vector<wchar_t> buffer(size);
    if (!GetDefaultPrinterW(buffer.data(), &size)) return {};
    return buffer.data();
}

// One composed sheet as a top-down BGRA device-independent bitmap, which
// StretchDIBits takes as BI_RGB. MuPDF hands back tightly packed RGB.
struct SheetBits {
    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    BITMAPINFO info = {};
};

int page_to_sheet(fz_context* ctx, fz_document* doc, int index, int dpi, SheetBits& out) {
    int code = 0;
    fz_page* page = nullptr;
    fz_pixmap* pix = nullptr;
    fz_try(ctx) {
        page = fz_load_page(ctx, doc, index);
        const fz_matrix ctm = fz_scale(static_cast<float>(dpi) / 72.0f, static_cast<float>(dpi) / 72.0f);
        pix = fz_new_pixmap_from_page(ctx, page, ctm, fz_device_rgb(ctx), 0);
        out.width = pix->w;
        out.height = pix->h;
        out.pixels.resize(static_cast<size_t>(pix->w) * pix->h * 4);
        const int n = pix->n;
        for (int y = 0; y < pix->h; y++) {
            const unsigned char* src = pix->samples + static_cast<size_t>(y) * pix->stride;
            uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * pix->w * 4;
            for (int x = 0; x < pix->w; x++) {
                const unsigned char* in = src + x * n;
                dst[x * 4 + 0] = n >= 3 ? in[2] : in[0];   // B
                dst[x * 4 + 1] = n >= 3 ? in[1] : in[0];   // G
                dst[x * 4 + 2] = in[0];                    // R
                dst[x * 4 + 3] = 0;                        // BI_RGB ignores alpha
            }
        }
        out.info.bmiHeader.biSize = sizeof out.info.bmiHeader;
        out.info.bmiHeader.biWidth = pix->w;
        out.info.bmiHeader.biHeight = -pix->h;   // top-down, matching the rows above
        out.info.bmiHeader.biPlanes = 1;
        out.info.bmiHeader.biBitCount = 32;
        out.info.bmiHeader.biCompression = BI_RGB;
    }
    fz_catch(ctx) { code = 1; }
    if (pix) fz_drop_pixmap(ctx, pix);
    if (page) fz_drop_page(ctx, page);
    return code;
}

// Spools every sheet of an opened PDF onto `dc`. GDI calls cannot throw, so
// this runs outside fz_try; only the renders are guarded, inside page_to_sheet.
Status spool_sheets(fz_context* ctx, fz_document* doc, int sheets, HDC dc, int width, int height, int dpi,
                    int copies, const std::wstring& doc_name) {
    for (int copy = 0; copy < copies; copy++) {
        DOCINFOW info = {};
        info.cbSize = sizeof info;
        info.lpszDocName = doc_name.c_str();
        if (StartDocW(dc, &info) <= 0)
            return Status::error(Error::io, "the printer rejected the job (" +
                                                std::to_string(GetLastError()) + ")");
        Status page_result;
        for (int sheet = 0; sheet < sheets && page_result.ok(); sheet++) {
            SheetBits bits;
            if (page_to_sheet(ctx, doc, sheet, dpi, bits) != 0) {
                page_result = Status::error(Error::unsupported,
                                            "cannot render sheet " + std::to_string(sheet + 1));
                break;
            }
            if (StartPage(dc) <= 0) {
                page_result = Status::error(Error::io, "the printer rejected a page (" +
                                                          std::to_string(GetLastError()) + ")");
                break;
            }
            RECT all = {0, 0, width, height};
            HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
            FillRect(dc, &all, white);
            DeleteObject(white);
            // Fit the sheet inside the printable area without distortion.
            const double fit = std::min(static_cast<double>(width) / bits.width,
                                        static_cast<double>(height) / bits.height);
            const int draw_w = std::max(1, static_cast<int>(bits.width * fit));
            const int draw_h = std::max(1, static_cast<int>(bits.height * fit));
            StretchDIBits(dc, (width - draw_w) / 2, (height - draw_h) / 2, draw_w, draw_h, 0, 0, bits.width,
                          bits.height, bits.pixels.data(), &bits.info, DIB_RGB_COLORS, SRCCOPY);
            if (EndPage(dc) <= 0) {
                page_result = Status::error(Error::io, "the printer failed on a page (" +
                                                          std::to_string(GetLastError()) + ")");
                break;
            }
        }
        if (!page_result.ok()) {
            AbortDoc(dc);
            return page_result;
        }
        if (EndDoc(dc) <= 0)
            return Status::error(Error::io, "the spooler rejected the job (" +
                                                std::to_string(GetLastError()) + ")");
    }
    return Status{};
}

}  // namespace

std::vector<PrinterInfo> list_printers_windows() {
    const DWORD flags = PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS;
    DWORD needed = 0, count = 0;
    if (!EnumPrintersW(flags, nullptr, 2, nullptr, 0, &needed, &count) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return {};   // a machine without a spooler has no printers, same as no CUPS
    if (needed == 0 || count == 0) return {};

    std::vector<unsigned char> buffer(needed);
    if (!EnumPrintersW(flags, nullptr, 2, buffer.data(), needed, &needed, &count)) return {};
    const auto* entries = reinterpret_cast<const PRINTER_INFO_2W*>(buffer.data());
    const std::string default_name = from_wide(default_printer_name().c_str());

    std::vector<PrinterInfo> printers;
    for (DWORD i = 0; i < count; i++) {
        const PRINTER_INFO_2W& entry = entries[i];
        if (!entry.pPrinterName || !*entry.pPrinterName) continue;
        PrinterInfo info;
        info.name = from_wide(entry.pPrinterName);
        bool duplicate = false;
        for (const auto& known : printers) duplicate = duplicate || known.name == info.name;
        if (duplicate) continue;   // level 2 can list one device twice
        info.location = from_wide(entry.pLocation);

        const DWORD status = entry.Status;
        const bool offline =
            (status & PRINTER_STATUS_OFFLINE) || (entry.Attributes & PRINTER_ATTRIBUTE_WORK_OFFLINE);
        const bool paused = (status & PRINTER_STATUS_PAUSED) != 0;
        const bool failed = (status & (PRINTER_STATUS_ERROR | PRINTER_STATUS_NOT_AVAILABLE)) != 0;
        info.accepting = !(offline || paused || failed);
        if (offline) info.state_text = "offline";
        else if (paused) info.state_text = "paused";
        else if (failed) info.state_text = "error";
        else if (status & PRINTER_STATUS_PRINTING) info.state_text = "printing";
        else info.state_text = "ready";
        info.default_printer = !default_name.empty() && info.name == default_name;
        printers.push_back(std::move(info));
    }
    return printers;
}

Status submit_print_windows(const PrintOptions& options, const std::filesystem::path& pdf_path,
                            std::string* message) {
    const std::wstring printer = options.printer.empty() ? default_printer_name() : to_wide(options.printer);
    if (printer.empty()) return Status::error(Error::not_found, "no printer is selected");

    HDC dc = CreateDCW(L"WINSPOOL", printer.c_str(), nullptr, nullptr);
    if (!dc)
        return Status::error(Error::not_found, "cannot open printer " + from_wide(printer.c_str()) + " (" +
                                                   std::to_string(GetLastError()) + ")");

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) {
        DeleteDC(dc);
        return Status::error(Error::internal, "cannot create the print context");
    }
    fz_register_document_handlers(ctx);

    const std::wstring doc_name = to_wide(options.title.empty() ? "Jocasta document" : options.title);
    const int width = GetDeviceCaps(dc, HORZRES);
    const int height = GetDeviceCaps(dc, VERTRES);
    // 300 dpi is print quality; a full A4 sheet is then ~35 MB of pixels, so
    // rendering above 300 only costs memory. ponytail: fixed cap, make it a
    // setting when a user asks for a 600 dpi job.
    const int dpi = std::min(std::max(GetDeviceCaps(dc, LOGPIXELSY), 150), 300);
    const int copies = options.copies > 0 ? options.copies : 1;

    Status result;
    fz_document* doc = nullptr;
    int sheets = 0;
    fz_try(ctx) {
        doc = fz_open_document(ctx, path_to_utf8(pdf_path).c_str());
        sheets = fz_count_pages(ctx, doc);
        if (sheets < 1) fz_throw(ctx, FZ_ERROR_FORMAT, "the print job has no sheets");
        // ponytail: one spool job per copy. Fold into dmCopies when a driver
        // that mishandles repeated jobs shows up.
    }
    fz_catch(ctx) {
        result = Status::error(Error::unsupported,
                               std::string("cannot open the print job: ") + fz_caught_message(ctx));
    }
    if (result.ok()) result = spool_sheets(ctx, doc, sheets, dc, width, height, dpi, copies, doc_name);
    if (doc) fz_drop_document(ctx, doc);
    fz_drop_context(ctx);
    DeleteDC(dc);
    if (result.ok() && message) *message = "Print job sent to " + from_wide(printer.c_str());
    return result;
}

}  // namespace jocasta

#endif  // _WIN32
