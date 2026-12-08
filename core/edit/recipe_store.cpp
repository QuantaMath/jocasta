#include "edit/recipe_store.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "render/engine.h"

namespace jocasta {
namespace fs = std::filesystem;
namespace {

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

std::string number(float value) {
    if (!std::isfinite(value)) return "0";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.6g", static_cast<double>(value));
    return buf;
}

std::string boolean(bool value) { return value ? "true" : "false"; }

std::string trim_copy(std::string_view text) {
    size_t begin = 0, end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\n' || text[begin] == '\r' || text[begin] == '\t'))
        begin++;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\n' || text[end - 1] == '\r' ||
                           text[end - 1] == '\t'))
        end--;
    return std::string(text.substr(begin, end - begin));
}

}  // namespace

const EditStage* EditRecipe::find(std::string_view name) const {
    for (const auto& stage : stages)
        if (stage.name == name) return &stage;
    return nullptr;
}

EditStage* EditRecipe::find(std::string_view name) {
    for (auto& stage : stages)
        if (stage.name == name) return &stage;
    return nullptr;
}

void EditRecipe::set(const EditStage& stage) {
    if (auto* existing = find(stage.name)) {
        *existing = stage;
        return;
    }
    stages.push_back(stage);
}

std::string recipe_to_json(const EditRecipe& recipe) {
    std::string out = "{\"version\":" + std::to_string(recipe.version) + ",\"stages\":[";
    for (size_t i = 0; i < recipe.stages.size(); i++) {
        const EditStage& stage = recipe.stages[i];
        if (i) out += ',';
        out += "{\"name\":\"" + escape(stage.name) + "\",\"enabled\":";
        out += stage.on() ? "true" : "false";
        std::string body = trim_copy(stage.params_json);
        // `params_json` is an object body: drop optional outer braces so a
        // hand-written `{"a":1}` and `"a":1` serialize identically.
        if (!body.empty() && body.front() == '{') body = trim_copy(body.substr(1));
        if (!body.empty() && body.back() == '}') body = trim_copy(body.substr(0, body.size() - 1));
        if (!body.empty()) out += ',' + body;
        out += '}';
    }
    out += "]}";
    return out;
}

Result<EditRecipe> recipe_from_json(std::string_view json) {
    EditRecipe recipe;
    std::string_view text = json;
    const auto version_at = text.find("\"version\"");
    if (version_at == std::string_view::npos)
        return Status::error(Error::invalid_argument, "recipe needs a version");
    const auto colon = text.find(':', version_at);
    if (colon == std::string_view::npos) return Status::error(Error::invalid_argument, "recipe version is malformed");
    recipe.version = std::atoi(std::string(text.substr(colon + 1, 8)).c_str());
    if (recipe.version < 1 || recipe.version > 1)
        return Status::error(Error::invalid_argument, "unsupported recipe version");

    // Split the stages array on brace depth so nested parameter objects stay
    // with their stage.
    const auto array_at = text.find("\"stages\"");
    if (array_at == std::string_view::npos) return Status::error(Error::invalid_argument, "recipe has no stages");
    const auto open = text.find('[', array_at);
    if (open == std::string_view::npos) return Status::error(Error::invalid_argument, "recipe stages are malformed");
    int depth = 1;
    bool in_string = false;
    size_t begin = open + 1;
    std::vector<std::string_view> objects;
    for (size_t i = open + 1; i < text.size(); i++) {
        const char c = text[i];
        if (in_string) {
            if (c == '\\') i++;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') in_string = true;
        else if (c == '{') depth++;
        else if (c == '}') depth--;
        else if (c == ']' && depth == 1) {
            if (i > begin) objects.push_back(text.substr(begin, i - begin));
            break;
        } else if (c == ',' && depth == 1) {
            objects.push_back(text.substr(begin, i - begin));
            begin = i + 1;
        }
    }
    for (std::string_view object : objects) {
        const auto name_field = json_field(object, "name");
        if (!name_field) return Status::error(Error::invalid_argument, "a stage has no name");
        EditStage stage;
        stage.name = *name_field;
        if (auto enabled = json_field(object, "enabled")) stage.enabled = *enabled == "false" ? "false" : "true";
        // Keep every parameter pair except the stage's own name and enabled
        // flags. Only the first occurrence of each is the header: a stage may
        // carry its own `name` parameter (the output mode does), and dropping
        // every one of them silently lost the filter on the way back in.
        std::string& body = stage.params_json;
        body.clear();
        bool first = true;
        bool seen_name = false, seen_enabled = false;
        size_t at = 0;
        while (at < object.size()) {
            const auto key_open = object.find('"', at);
            if (key_open == std::string_view::npos) break;
            const auto key_close = object.find('"', key_open + 1);
            if (key_close == std::string_view::npos) break;
            const std::string key(object.substr(key_open + 1, key_close - key_open - 1));
            const auto value_colon = object.find(':', key_close);
            if (value_colon == std::string_view::npos) break;
            // A value runs to the next comma at depth 0 of this object.
            size_t value_end = value_colon + 1;
            int inner = 0;
            bool quoted = false;
            for (; value_end < object.size(); value_end++) {
                const char c = object[value_end];
                if (quoted) {
                    if (c == '\\') value_end++;
                    else if (c == '"') quoted = false;
                    continue;
                }
                if (c == '"') quoted = true;
                else if (c == '[' || c == '{') inner++;
                else if (c == ']' || c == '}') inner--;
                else if (c == ',' && inner == 0) break;
            }
            const bool header = (key == "name" && !seen_name) || (key == "enabled" && !seen_enabled);
            if (key == "name") seen_name = true;
            if (key == "enabled") seen_enabled = true;
            if (!header) {
                if (!first) body += ',';
                first = false;
                body += '"' + escape(key) + "\":" + trim_copy(object.substr(value_colon + 1, value_end - value_colon - 1));
            }
            at = value_end + 1;
        }
        recipe.stages.push_back(std::move(stage));
    }
    return recipe;
}

namespace {

EditStage stage(std::string name, std::string body) {
    EditStage s;
    s.name = std::move(name);
    s.params_json = std::move(body);
    return s;
}

}  // namespace

EditRecipe recipe_from_image_ops(const ImageOps& ops) {
    EditRecipe recipe;
    recipe.set(stage("rotate", "\"degrees\":" + std::to_string(ops.rotation)));
    if (ops.has_quad()) {
        std::string body = "\"quad\":[";
        for (int i = 0; i < 8; i++) {
            if (i) body += ',';
            body += number(ops.quad[i]);
        }
        body += "],\"deskew\":" + number(ops.deskew_degrees);
        recipe.set(stage("autopage", body));
    }
    if (ops.has_region()) {
        recipe.set(stage("region", "\"rect\":[" + number(ops.region_x0) + "," + number(ops.region_y0) + "," +
                                       number(ops.region_x1) + "," + number(ops.region_y1) + "]"));
    }
    EditStage autocrop_stage;
    autocrop_stage.name = "autocrop";
    autocrop_stage.enabled = boolean(ops.autocrop);
    recipe.set(autocrop_stage);
    recipe.set(stage("shadow", "\"strength\":" + number(ops.clear_shadow ? std::clamp(ops.strength, 0.0f, 1.0f) : 0.0f) +
                                    ",\"preserve_color\":true"));
    if (ops.output_mode != OutputMode::color)
        recipe.set(stage("mode", std::string("\"name\":\"") + output_mode_name(ops.output_mode) + "\""));
    const float enhance = ops.enhance_strength > 0.0f ? ops.enhance_strength : ops.strength;
    recipe.set(stage("enhance",
                     "\"strength\":" + number(ops.enhance ? std::clamp(enhance, 0.0f, 1.0f) : 0.0f) + ""));
    if (ops.brightness != 0.0f) recipe.set(stage("brightness", "\"value\":" + number(ops.brightness)));
    if (ops.contrast != 0.0f) recipe.set(stage("contrast", "\"value\":" + number(ops.contrast)));
    if (ops.gamma != 1.0f) recipe.set(stage("gamma", "\"value\":" + number(ops.gamma)));
    if (ops.sharpen > 0.0f) recipe.set(stage("sharpen", "\"value\":" + number(ops.sharpen)));
    if (ops.denoise > 0.0f) recipe.set(stage("denoise", "\"value\":" + number(ops.denoise)));
    if (ops.show_through > 0.0f) recipe.set(stage("show_through", "\"value\":" + number(ops.show_through)));
    if (ops.auto_white_balance || ops.white_balance_r != 0.0f || ops.white_balance_g != 0.0f ||
        ops.white_balance_b != 0.0f)
        recipe.set(stage("white_balance", "\"auto\":" + boolean(ops.auto_white_balance) + ",\"r\":" +
                                               number(ops.white_balance_r) + ",\"g\":" +
                                               number(ops.white_balance_g) + ",\"b\":" +
                                               number(ops.white_balance_b)));
    if (ops.flip_horizontal || ops.flip_vertical)
        recipe.set(stage("flip", "\"horizontal\":" + boolean(ops.flip_horizontal) + ",\"vertical\":" +
                                     boolean(ops.flip_vertical)));
    if (ops.redact_count > 0) {
        std::string body = "\"boxes\":[";
        for (int i = 0; i < ops.redact_count && i < 16; i++) {
            if (i) body += ',';
            for (int k = 0; k < 4; k++) {
                if (k) body += ',';
                body += number(ops.redact[i][k]);
            }
        }
        body += ']';
        recipe.set(stage("redact", body));
    }
    if (ops.has_crop()) {
        recipe.set(stage("crop", "\"rect\":[" + number(ops.crop_x0) + "," + number(ops.crop_y0) + "," +
                                     number(ops.crop_x1) + "," + number(ops.crop_y1) + "]"));
    }
    return recipe;
}

namespace {

// Reads `[a,b,c,d]` into `out`. Numbers only, any whitespace around commas.
bool parse_floats(std::string text, float* out, int count) {
    for (char& c : text)
        if (c == '[' || c == ']' || c == ',') c = ' ';
    std::istringstream in(text);
    for (int i = 0; i < count; i++)
        if (!(in >> out[i])) return false;
    float extra = 0;
    return !(in >> extra);
}

// Same as parse_floats, for a list of unknown length. Truncates at `cap`.
bool parse_floats_many(std::string text, float* out, int cap, int* count) {
    for (char& c : text)
        if (c == '[' || c == ']' || c == ',') c = ' ';
    std::istringstream in(text);
    int n = 0;
    float value = 0;
    while (n < cap && (in >> value)) out[n++] = value;
    *count = n;
    return true;
}

}  // namespace

const char* output_mode_name(OutputMode mode) {
    switch (mode) {
        case OutputMode::enhanced: return "enhanced";
        case OutputMode::gray: return "gray";
        case OutputMode::black_white: return "bw";
        case OutputMode::ink_saver: return "ink";
        case OutputMode::magic_color: return "magic";
        case OutputMode::lighten: return "lighten";
        case OutputMode::color: break;
    }
    return "color";
}

OutputMode output_mode_from_name(std::string_view name) {
    if (name == "enhanced") return OutputMode::enhanced;
    if (name == "gray" || name == "grey") return OutputMode::gray;
    if (name == "bw" || name == "black_white") return OutputMode::black_white;
    if (name == "ink" || name == "ink_saver") return OutputMode::ink_saver;
    if (name == "magic" || name == "magic_color") return OutputMode::magic_color;
    if (name == "lighten") return OutputMode::lighten;
    return OutputMode::color;
}

float float_field(const EditStage* stage, std::string_view key, float fallback) {
    if (!stage) return fallback;
    auto value = json_field(stage->params_json, key);
    if (!value) return fallback;
    try {
        return std::stof(*value);
    } catch (...) {
        return fallback;
    }
}

ImageOps image_ops_from_recipe(const EditRecipe& recipe) {
    ImageOps ops;
    ops.strength = 0.6f;
    if (const EditStage* rotate = recipe.find("rotate")) {
        auto value = json_field(rotate->params_json, "degrees");
        if (value) {
            int degrees = std::atoi(value->c_str());
            degrees = ((degrees % 360) + 360) % 360;
            if (degrees == 90 || degrees == 180 || degrees == 270) ops.rotation = degrees;
        }
    }
    if (const EditStage* quad = recipe.find("autopage")) {
        auto value = json_field(quad->params_json, "quad");
        if (value) {
            float v[8];
            if (parse_floats(*value, v, 8)) std::copy(v, v + 8, ops.quad);
        }
        ops.deskew_degrees = std::clamp(float_field(quad, "deskew", 0.0f), -15.0f, 15.0f);
    }
    if (const EditStage* shadow = recipe.find("shadow")) {
        ops.strength = std::clamp(float_field(shadow, "strength", 0.0f), 0.0f, 1.0f);
        ops.clear_shadow = ops.strength > 0.0f;
    }
    if (const EditStage* enhance = recipe.find("enhance")) {
        const float amount = std::clamp(float_field(enhance, "strength", 0.0f), 0.0f, 1.0f);
        ops.enhance = amount > 0.0f;
        ops.enhance_strength = amount;
    }
    if (const EditStage* brightness = recipe.find("brightness"))
        ops.brightness = std::clamp(float_field(brightness, "value", 0.0f), -1.0f, 1.0f);
    if (const EditStage* contrast = recipe.find("contrast"))
        ops.contrast = std::clamp(float_field(contrast, "value", 0.0f), -1.0f, 1.0f);
    if (const EditStage* gamma = recipe.find("gamma")) {
        const float value = float_field(gamma, "value", 1.0f);
        ops.gamma = std::clamp(value, 0.2f, 5.0f);
    }
    if (const EditStage* sharpen = recipe.find("sharpen"))
        ops.sharpen = std::clamp(float_field(sharpen, "value", 0.0f), 0.0f, 1.0f);
    if (const EditStage* denoise = recipe.find("denoise"))
        ops.denoise = std::clamp(float_field(denoise, "value", 0.0f), 0.0f, 1.0f);
    if (const EditStage* through = recipe.find("show_through"))
        ops.show_through = std::clamp(float_field(through, "value", 0.0f), 0.0f, 1.0f);
    if (const EditStage* balance = recipe.find("white_balance")) {
        auto enabled = json_field(balance->params_json, "auto");
        ops.auto_white_balance = enabled && (*enabled == "true" || *enabled == "1");
        ops.white_balance_r = std::clamp(float_field(balance, "r", 0.0f), -1.0f, 1.0f);
        ops.white_balance_g = std::clamp(float_field(balance, "g", 0.0f), -1.0f, 1.0f);
        ops.white_balance_b = std::clamp(float_field(balance, "b", 0.0f), -1.0f, 1.0f);
    }
    if (const EditStage* flip = recipe.find("flip")) {
        auto horizontal = json_field(flip->params_json, "horizontal");
        auto vertical = json_field(flip->params_json, "vertical");
        ops.flip_horizontal = horizontal && (*horizontal == "true" || *horizontal == "1");
        ops.flip_vertical = vertical && (*vertical == "true" || *vertical == "1");
    }
    if (const EditStage* redact = recipe.find("redact")) {
        auto value = json_field(redact->params_json, "boxes");
        if (value) {
            float v[64];
            int count = 0;
            if (parse_floats_many(*value, v, 64, &count)) {
                ops.redact_count = std::min(count / 4, 16);
                for (int i = 0; i < ops.redact_count; i++)
                    for (int k = 0; k < 4; k++) ops.redact[i][k] = v[i * 4 + k];
            }
        }
    }
    if (const EditStage* mode = recipe.find("mode")) {
        auto name = json_field(mode->params_json, "name");
        if (name) ops.output_mode = output_mode_from_name(*name);
    }
    if (const EditStage* autocrop = recipe.find("autocrop")) {
        // The stage may carry its flag in `enabled` or in its own `value`.
        auto enabled = json_field(autocrop->params_json, "enabled");
        if (!enabled) enabled = json_field(autocrop->params_json, "value");
        ops.autocrop = enabled ? (*enabled != "false" && *enabled != "0") : autocrop->on();
    }
    auto rect = [&](std::string_view name, float& x0, float& y0, float& x1, float& y1) {
        const EditStage* s = recipe.find(name);
        if (!s) return;
        auto value = json_field(s->params_json, "rect");
        if (!value) return;
        float v[4];
        if (parse_floats(*value, v, 4)) {
            x0 = v[0];
            y0 = v[1];
            x1 = v[2];
            y1 = v[3];
        }
    };
    rect("region", ops.region_x0, ops.region_y0, ops.region_x1, ops.region_y1);
    rect("crop", ops.crop_x0, ops.crop_y0, ops.crop_x1, ops.crop_y1);
    return ops;
}

std::optional<std::string> json_field(std::string_view object, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    size_t at = object.find(needle);
    while (at != std::string_view::npos) {
        size_t colon = object.find(':', at + needle.size());
        if (colon == std::string_view::npos) return std::nullopt;
        size_t value = colon + 1;
        while (value < object.size() && (object[value] == ' ' || object[value] == '\t' || object[value] == '\n'))
            value++;
        if (value >= object.size()) return std::nullopt;
        if (object[value] == '"') {
            std::string out;
            for (size_t i = value + 1; i < object.size(); i++) {
                if (object[i] == '\\' && i + 1 < object.size()) {
                    out += object[++i];
                    continue;
                }
                if (object[i] == '"') return out;
                out += object[i];
            }
            return std::nullopt;
        }
        size_t end = value;
        int depth = 0;
        bool quoted = false;
        for (; end < object.size(); end++) {
            const char c = object[end];
            if (quoted) {
                if (c == '\\') end++;
                else if (c == '"') quoted = false;
                continue;
            }
            if (c == '"') quoted = true;
            else if (c == '[' || c == '{') depth++;
            else if (c == ']' || c == '}') {
                if (depth == 0) break;
                depth--;
            } else if (c == ',' && depth == 0) break;
        }
        return trim_copy(object.substr(value, end - value));
    }
    return std::nullopt;
}

fs::path RecipeStore::document_dir(int64_t document_id) const { return root_ / std::to_string(document_id); }
fs::path RecipeStore::render_path(int64_t document_id, int64_t revision) const {
    return document_dir(document_id) / (std::to_string(revision) + ".png");
}

fs::path RecipeStore::history_path(int64_t document_id) const {
    return document_dir(document_id) / "recipe.json";
}

Status RecipeStore::write_render(int64_t document_id, int64_t revision, const std::vector<uint8_t>& png) {
    if (png.empty()) return Status::error(Error::invalid_argument, "nothing to write");
    std::error_code ec;
    fs::create_directories(document_dir(document_id), ec);
    if (ec) return Status::error(Error::io, "cannot create the derived folder: " + ec.message());
    const fs::path final_path = render_path(document_id, revision);
    const fs::path temp = final_path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return Status::error(Error::io, "cannot write the edited image");
        out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        out.flush();
        if (!out) {
            fs::remove(temp, ec);
            return Status::error(Error::io, "the edited image could not be written");
        }
    }
    fs::rename(temp, final_path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return Status::error(Error::io, "cannot finish the edited image: " + ec.message());
    }
    return {};
}

Status RecipeStore::write_png(int64_t document_id, int64_t revision, int width, int height,
                              const std::vector<uint8_t>& rgba) {
    if (width <= 0 || height <= 0 || rgba.empty()) return Status::error(Error::invalid_argument, "empty image");
    // Encode to memory first: stb only takes a narrow path, which mangles
    // non-ASCII library locations on Windows (F8).
    std::vector<uint8_t> png;
    png.reserve(rgba.size() / 2);
    struct Sink {
        std::vector<uint8_t>* out;
        static void write(void* ctx, void* data, int size) {
            auto* sink = static_cast<Sink*>(ctx);
            const auto* bytes = static_cast<const uint8_t*>(data);
            sink->out->insert(sink->out->end(), bytes, bytes + size);
        }
    } sink{&png};
    if (!stbi_write_png_to_func(&Sink::write, &sink, width, height, 4, rgba.data(), width * 4))
        return Status::error(Error::internal, "PNG encoding failed");
    return write_render(document_id, revision, png);
}

Status RecipeStore::remove_render(int64_t document_id, int64_t revision) {
    std::error_code ec;
    fs::remove(render_path(document_id, revision), ec);
    return {};
}

Status RecipeStore::remove_document(int64_t document_id) {
    std::error_code ec;
    fs::remove_all(document_dir(document_id), ec);
    return {};
}

bool RecipeStore::has_render(int64_t document_id, int64_t revision) const {
    std::error_code ec;
    return fs::is_regular_file(render_path(document_id, revision), ec);
}

Result<std::vector<EditRevision>> RecipeStore::history(int64_t document_id) {
    std::vector<EditRevision> out;
    const fs::path path = history_path(document_id);
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return out;
    std::ifstream in(path, std::ios::binary);
    if (!in) return Status::error(Error::io, "cannot read the edit history");
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    size_t at = 0;
    while (true) {
        const auto rev_at = text.find("\"rev\"", at);
        if (rev_at == std::string::npos) break;
        const auto colon = text.find(':', rev_at);
        if (colon == std::string::npos) break;
        EditRevision entry;
        entry.revision = std::atoll(text.c_str() + colon + 1);
        const auto recipe_at = text.find("\"recipe\"", colon);
        if (recipe_at == std::string::npos) break;
        const auto quote = text.find('"', text.find(':', recipe_at) + 1);
        if (quote == std::string::npos) break;
        std::string recipe;
        for (size_t i = quote + 1; i < text.size(); i++) {
            if (text[i] == '\\' && i + 1 < text.size()) {
                recipe += text[++i];
                continue;
            }
            if (text[i] == '"') break;
            recipe += text[i];
        }
        entry.recipe_json = recipe;
        if (entry.revision > 0) out.push_back(std::move(entry));
        at = quote + 1;
    }
    std::sort(out.begin(), out.end(), [](const EditRevision& a, const EditRevision& b) {
        return a.revision > b.revision;
    });
    return out;
}

Status RecipeStore::push_history(int64_t document_id, const EditRevision& entry, size_t keep) {
    auto existing = history(document_id);
    if (!existing) return existing.status();
    std::vector<EditRevision> list = std::move(*existing);
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const EditRevision& r) { return r.revision == entry.revision; }),
               list.end());
    list.insert(list.begin(), entry);
    if (list.size() > keep) list.resize(keep);

    std::error_code ec;
    fs::create_directories(document_dir(document_id), ec);
    if (ec) return Status::error(Error::io, "cannot create the derived folder: " + ec.message());
    const fs::path final_path = history_path(document_id);
    const fs::path temp = final_path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return Status::error(Error::io, "cannot write the edit history");
        out << "{\"version\":1,\"entries\":[";
        for (size_t i = 0; i < list.size(); i++) {
            if (i) out << ',';
            out << "{\"rev\":" << list[i].revision << ",\"recipe\":\"" << escape(list[i].recipe_json) << "\"}";
        }
        out << "]}";
        out.flush();
        if (!out) return Status::error(Error::io, "the edit history could not be written");
    }
    fs::rename(temp, final_path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return Status::error(Error::io, "cannot finish the edit history: " + ec.message());
    }
    // Drop render files that fell out of the history window.
    if (auto all = history(document_id)) {
        const int64_t limit = entry.revision + static_cast<int64_t>(keep) + 32;
        for (int64_t revision = 1; revision < limit; revision++) {
            bool kept = false;
            for (const auto& r : *all)
                if (r.revision == revision) kept = true;
            if (!kept) remove_render(document_id, revision);
        }
    }
    return {};
}

}  // namespace jocasta
