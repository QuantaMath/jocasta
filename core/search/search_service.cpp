#include "search/search_service.h"

#include <algorithm>
#include <set>

namespace jocasta {

Result<SearchPage> SearchService::search(std::string_view raw, int offset, int limit, int64_t category_id,
                                         int64_t tag_id, std::string sort) {
    std::vector<int64_t> category_ids;
    std::vector<int64_t> tag_ids;
    if (category_id) category_ids.push_back(category_id);
    if (tag_id) tag_ids.push_back(tag_id);
    return search_filtered(raw, offset, limit, std::move(category_ids), std::move(tag_ids),
                           std::move(sort));
}

Result<SearchPage> SearchService::search_filtered(std::string_view raw, int offset, int limit,
                                                  std::vector<int64_t> category_ids,
                                                  std::vector<int64_t> tag_ids, std::string sort) {
    ParsedQuery query = parse_query(raw);
    query.category_ids = std::move(category_ids);
    query.tag_ids = std::move(tag_ids);
    if (!sort.empty()) query.sort = std::move(sort);
    auto page = repo_.search(query, offset, limit);
    if (!page) return page;
    if (!query.simple_token || query.name_fragment.size() < 3 || page->total_capped) return page;

    // Trigram-only rows are ordered by id, so they only extend a relevance
    // page; other sorts must stay in the requested order.
    std::string_view effective_sort = query.sort;
    if (!effective_sort.empty() && effective_sort.front() == '-') effective_sort.remove_prefix(1);
    if (effective_sort != "relevance") return page;

    // FTS hits fill the page first; trigram-only hits follow them, so a page
    // never reports more than `limit` rows and later pages do not repeat hits.
    const int fts_total = page->total;
    const int fts_hits = static_cast<int>(page->hits.size());
    const int remaining = std::max(0, page->limit - fts_hits);
    const int tri_offset = std::max(0, page->offset - fts_total);
    auto frag = repo_.name_fragment(query, tri_offset, std::max(1, remaining));
    if (!frag) return page;
    std::set<int64_t> seen;
    for (const auto& hit : page->hits) seen.insert(hit.id);
    int to_add = remaining;
    for (auto& hit : frag->hits) {
        if (to_add <= 0) break;
        if (seen.insert(hit.id).second) {
            if (hit.snippet.empty()) hit.snippet = hit.title;
            page->hits.push_back(std::move(hit));
            --to_add;
        }
    }
    const int64_t combined = static_cast<int64_t>(fts_total) + frag->total;
    page->total_capped = page->total_capped || frag->total_capped || combined > kSearchTotalCap;
    page->total = static_cast<int>(std::min<int64_t>(combined, kSearchTotalCap));
    return page;
}

}  // namespace jocasta
