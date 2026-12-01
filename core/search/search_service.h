#pragma once

#include <string>
#include <string_view>

#include "common.h"
#include "db/repo.h"
#include "search/query_parser.h"

namespace jocasta {

class SearchService {
public:
    explicit SearchService(IDocumentRepo& repo) : repo_(repo) {}

    // Runs on a worker thread. Merges a trigram name match into FTS results
    // for simple single-token queries (Section 10).
    Result<SearchPage> search(std::string_view raw, int offset, int limit, int64_t category_id = 0,
                              int64_t tag_id = 0, std::string sort = {});

private:
    IDocumentRepo& repo_;
};

}  // namespace jocasta
