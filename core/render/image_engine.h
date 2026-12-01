#pragma once

#include <filesystem>
#include <memory>

#include "render/engine.h"

namespace jocasta {

class ImageEngine final : public IViewEngine {
public:
    ImageEngine() = default;
    ~ImageEngine() override = default;

    Status open(const std::filesystem::path& path) override;
    int pageCount() const override { return opened_ ? 1 : 0; }
    SizeF pageSize(int page) const override;
    Status render(int page, float scale, Bitmap& out) override;
    std::vector<RectF> findText(int, const std::string&) override { return {}; }
    std::string pageText(int) override { return {}; }
    int imageWidth() const override { return source_.width; }
    int imageHeight() const override { return source_.height; }

private:
    bool opened_ = false;
    Bitmap source_;
};

}  // namespace jocasta
