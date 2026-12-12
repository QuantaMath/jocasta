/* Per-user UI view preferences. The C99 UI reads and writes these directly;
 * the file is a flat JSON object at $XDG_CONFIG_HOME/jocasta/ui.json. */
#ifndef JOCASTA_APP_VIEW_PREFS_H
#define JOCASTA_APP_VIEW_PREFS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct jn_view_prefs {
    int grid_mode;      /* 0 list, 1 thumbnails */
    int sort_mode;      /* 0 relevance, 1 added, 2 title, 3 size, 4 date */
    int sort_dir;       /* 0 ascending, 1 descending */
    int page_size;      /* 50, 100, 200 or 500 */
    int show_sidebar;   /* 0/1 */
    int show_preview;   /* 0/1 */
    int show_details;   /* viewer metadata panel 0/1 */
    int back_pos;       /* tab back arrow: 0 in front of tab, 1 before Library, 2 before Command */
} jn_view_prefs;

void jn_view_prefs_defaults(jn_view_prefs *p);

/* 1 when a valid file was read, 0 otherwise (p keeps defaults). */
int jn_view_prefs_load(const char *path, jn_view_prefs *p);

/* 1 on success. Values outside the accepted ranges are clamped. */
int jn_view_prefs_save(const char *path, const jn_view_prefs *p);

/* 1 on success; $XDG_CONFIG_HOME/jocasta/ui.json, else
 * $HOME/.config/jocasta/ui.json. Returns 0 when the path does not fit. */
int jn_view_prefs_path(char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* JOCASTA_APP_VIEW_PREFS_H */
