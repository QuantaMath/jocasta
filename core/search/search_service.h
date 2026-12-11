#pragma once

#include <string>
#include <string_view>
#include <vector>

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
    // Multi-select facets: any id in `category_ids` (with descendants) and any
    // id in `tag_ids` matches; the two facets are ANDed.
    Result<SearchPage> search_filtered(std::string_view raw, int offset, int limit,
                                       std::vector<int64_t> category_ids,
                                       std::vector<int64_t> tag_ids, std::string sort = {});

private:
    IDocumentRepo& repo_;
};

}  // namespace jocasta
