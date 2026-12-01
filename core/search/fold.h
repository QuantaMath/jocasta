// Search folding: removes diacritics, lowercases, and maps Turkish letters to
// their ASCII base so that "Iğdır", "IGDIR" and "igdir" all match.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace jocasta {

std::string fold(std::string_view utf8);
std::string fold_ascii_lower(std::string_view utf8);   // no diacritic stripping

// UTF-8 helpers shared by the parser and tests.
size_t utf8_decode(std::string_view text, size_t offset, uint32_t* cp);
void utf8_append(std::string& out, uint32_t cp);
bool is_combining_mark(uint32_t cp);

}  // namespace jocasta
