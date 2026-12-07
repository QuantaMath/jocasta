#include "ui.h"

/* Reusable tag autocomplete. It owns no page state: callers pass the CSV
 * buffer they already store, so the same component serves the metadata
 * dialog, bulk editing, the scan wizard, or any future surface. */
static bool tag_selected(const char *csv, const char *normalized) {
    char copy[1024];
    snprintf(copy, sizeof copy, "%s", csv);
    char *save = NULL;
    for (char *part = strtok_r(copy, ",", &save); part; part = strtok_r(NULL, ",", &save)) {
        while (*part == ' ' || *part == '\t') part++;
        char key[256];
        if (jn_normalize_tag(part, key, sizeof key).code != JN_OK) continue;
        if (strcmp(key, normalized) == 0) return true;
    }
    return false;
}

bool tag_autocomplete_draw(cui_ctx *ui, app *a, const char *id, tag_autocomplete *state,
                           char *buf, size_t cap, const char *label) {
    if (!ui || !state || !buf || cap == 0) return false;
    char before[1024];
    snprintf(before, sizeof before, "%s", buf);
    char input_id[96];
    snprintf(input_id, sizeof input_id, "%s-tags", id);
    char pending[96] = "";
    bool reset = state->reset;
    state->reset = false;
    bool changed = cui_tag_input(ui, input_id, buf, cap, .label = i18n_tr(label), .max_tags = 32,
                                 .pending = pending, .pending_cap = (int)sizeof pending,
                                 .reset_pending = reset);

    /* The field holds the text being typed until a comma or Enter commits it.
     * The component copies it out so suggestions appear while typing and stop
     * showing once a suggestion is committed. */
    snprintf(state->pending, sizeof state->pending, "%s", pending);
    size_t query_len = strlen(pending);
    if (query_len == 0 || query_len >= sizeof state->query) return changed;
    snprintf(state->query, sizeof state->query, "%s", pending);
    char normalized[256];
    if (jn_normalize_tag(state->query, normalized, sizeof normalized).code != JN_OK) return changed;
    if (!normalized[0]) return changed;

    const char *names[6];
    int matches = 0;
    bool exact = false;
    for (int i = 0; i < a->ntags && matches < 6; i++) {
        char key[256];
        snprintf(key, sizeof key, "%s", a->tags[i].normalized_name);
        if (!key[0] && jn_normalize_tag(a->tags[i].name, key, sizeof key).code != JN_OK) continue;
        if (strcmp(key, normalized) == 0) exact = true;
        if (tag_selected(buf, key)) continue;
        if (strncmp(key, normalized, strlen(normalized)) != 0 &&
            strstr(key, normalized) == NULL)
            continue;
        names[matches++] = a->tags[i].name;
    }

    if (matches == 0 && exact) return changed;
    /* Suggestion chips keep keyboard focus in the field: taking it would blur
     * the field first, commit the typed prefix, and clear the very list the
     * click was aimed at. */
    cui_row(ui, .gap = 6, .wrap = true, .width = CUI_FILL) {
        for (int i = 0; i < matches; i++) {
            if (cui_button(ui, names[i], .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                           .keep_focus = true)) {
                changed |= cui_tag_input_accept(ui, input_id, buf, cap, names[i]);
            }
        }
        if (!exact && !tag_selected(buf, normalized)) {
            char create[300];
            snprintf(create, sizeof create, "%s «%s»", i18n_tr("Create"), state->query);
            if (cui_button(ui, create, .size = CUI_SIZE_SM, .variant = CUI_BUTTON_GHOST,
                           .keep_focus = true)) {
                changed |= cui_tag_input_accept(ui, input_id, buf, cap, state->query);
            }
        }
    }
    return changed || strcmp(before, buf) != 0;
}
