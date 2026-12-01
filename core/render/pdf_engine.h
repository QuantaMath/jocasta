#pragma once

#include <filesystem>
#include <mutex>
#include <string>

#include "render/engine.h"

struct fz_context;
struct fz_document;

namespace jocasta {

class PdfEngine final : public IViewEngine {
public:
    PdfEngine() = default;
    ~PdfEngine() override;

    Status open(const std::filesystem::path& path) override;
    int pageCount() const override { return page_count_; }
    SizeF pageSize(int page) const override;
    Status render(int page, float scale, Bitmap& out) override;
    std::vector<RectF> findText(int page, const std::string& needle) override;
    std::string pageText(int page) override;
    std::string documentText() override;

private:
    Status open_nolock(const std::filesystem::path& path);
    void close();

    fz_context* ctx_ = nullptr;
    fz_document* doc_ = nullptr;
    int page_count_ = 0;
    std::string path_;
    mutable std::mutex mu_;
};

}  // namespace jocasta
