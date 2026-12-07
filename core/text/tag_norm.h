// Tag identity is separate from tag display text. `normalize_tag` produces the
// stable key used for matching and uniqueness; `clean_tag_display` keeps the
// spelling the user typed, including ZWNJ and letter case.
#pragma once

#include <string>
#include <string_view>

namespace jocasta {

std::string clean_tag_display(std::string_view name);
std::string normalize_tag(std::string_view name);

}  // namespace jocasta
