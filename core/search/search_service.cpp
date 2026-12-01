#include "search/search_service.h"

#include <algorithm>
#include <set>

namespace jocasta {

Result<SearchPage> SearchService::search(std::string_view raw, int offset, int limit, int64_t category_id,
                                         int64_t tag_id, std::string sort) {
    ParsedQuery query = parse_query(raw);
    query.category_id = category_id;
    query.tag_id = tag_id;
    if (!sort.empty()) query.sort = std::move(sort);
    auto page = repo_.search(query, offset, limit);
    if (!page) return page;
    if (!query.simple_token || query.name_fragment.size() < 3) return page;

    auto frag = repo_.name_fragment(query.name_fragment, 100);
    if (!frag) return page;
    std::set<int64_t> seen;
    for (const auto& hit : page->hits) seen.insert(hit.id);
    for (auto& hit : frag->hits) {
        if (seen.insert(hit.id).second) {
            if (hit.snippet.empty()) hit.snippet = hit.title;
            page->hits.push_back(std::move(hit));
            page->total++;
        }
    }
    // The FTS page is already ordered by rank; trigram-only hits follow it.
    return page;
}

}  // namespace jocasta
