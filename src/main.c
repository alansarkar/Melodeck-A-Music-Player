/* main.c - Melodeck: a small MusicBee-style music player (GTK 3 + GStreamer) */
#include <gst/gst.h>
#include <gtk/gtk.h>
#include <string.h>

#include "icon_data.h"   /* generated from icons/melodeck.svg */
#include "library.h"

#define THUMB 140
#define ART 260

enum { T_ICON, T_NUM, T_TITLE, T_ARTIST, T_ALBUM, T_GENRE, T_TIME, T_PTR, T_COLS };
enum { A_PIX, A_TEXT, A_PTR, A_COLS };
enum { R_LABEL, R_NAME, R_COLS };
enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE };

static struct {
    GtkWidget *window, *search, *status;
    GtkWidget *artist_view, *album_view, *track_view;
    GtkListStore *artists, *albums, *tracks;
    GtkWidget *art, *np_title, *np_artist, *np_album, *up_next;
    GtkWidget *play_icon, *seek, *elapsed, *total, *volume, *shuffle, *repeat;
    GdkPixbuf *no_cover;

    Library *lib;
    char *folder;
    char *summary;         /* normal status line */
    char *filter_artist;   /* NULL = all artists */
    Album *filter_album;   /* NULL = all albums */
    gboolean scanning;

    GstElement *playbin;
    GPtrArray *queue;      /* Track*, in play order */
    int pos;               /* index into queue, -1 = nothing loaded */
    Track *current;
    gboolean playing;
    int errors;            /* failures in a row */
    int repeat_mode;
} app = { .pos = -1 };

/* ---------- settings ---------- */

static char *config_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "melodeck.ini", NULL);
}

static void save_config(void)
{
    GKeyFile *k = g_key_file_new();
    char *path = config_path();
    if (app.folder)
        g_key_file_set_string(k, "player", "folder", app.folder);
    g_key_file_set_double(k, "player", "volume", gtk_range_get_value(GTK_RANGE(app.volume)));
    g_key_file_set_boolean(k, "player", "shuffle",
                           gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.shuffle)));
    g_key_file_set_integer(k, "player", "repeat", app.repeat_mode);
    g_mkdir_with_parents(g_get_user_config_dir(), 0700);
    g_key_file_save_to_file(k, path, NULL);
    g_key_file_free(k);
    g_free(path);
}

static gboolean on_close(void)
{
    save_config();
    return FALSE; /* let the window close */
}

static char *cache_path(void)
{
    return g_build_filename(g_get_user_data_dir(), "melodeck", "library.db", NULL);
}

/* TRUE when the music folder is gone, or is just an empty mount point */
static gboolean drive_missing(void)
{
    if (!app.folder)
        return FALSE;
    GDir *d = g_dir_open(app.folder, 0, NULL);
    gboolean empty = !d || !g_dir_read_name(d);
    if (d)
        g_dir_close(d);
    return empty;
}

#define NOT_CONNECTED "Music drive not connected. Your library is saved; " \
                      "connect the drive to play."

/* ---------- helpers ---------- */

static char *clock_text(int s)
{
    if (s >= 3600)
        return g_strdup_printf("%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    return g_strdup_printf("%d:%02d", s / 60, s % 60);
}

static GdkPixbuf *cover_at(Album *album, int size)
{
    GdkPixbuf *src = album && album->cover ? album->cover : app.no_cover;
    return gdk_pixbuf_scale_simple(src, size, size, GDK_INTERP_BILINEAR);
}

static GdkPixbuf *make_placeholder(void)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, COVER_SIZE, COVER_SIZE);
    cairo_t *c = cairo_create(s);
    cairo_set_source_rgb(c, 0.17, 0.18, 0.21);
    cairo_paint(c);
    cairo_set_source_rgb(c, 0.40, 0.42, 0.48);
    cairo_arc(c, 125, 220, 34, 0, 2 * G_PI);      /* note head */
    cairo_fill(c);
    cairo_rectangle(c, 145, 90, 14, 132);         /* stem */
    cairo_fill(c);
    cairo_move_to(c, 145, 90);                    /* flag */
    cairo_curve_to(c, 180, 115, 225, 120, 215, 180);
    cairo_curve_to(c, 205, 140, 180, 140, 159, 132);
    cairo_fill(c);
    cairo_destroy(c);
    GdkPixbuf *pix = gdk_pixbuf_get_from_surface(s, 0, 0, COVER_SIZE, COVER_SIZE);
    cairo_surface_destroy(s);
    return pix;
}

static gboolean contains(const char *hay, const char *folded_needle)
{
    char *h = g_utf8_casefold(hay, -1);
    gboolean found = strstr(h, folded_needle) != NULL;
    g_free(h);
    return found;
}

static gboolean track_matches(const Track *t, const char *q)
{
    return !*q || contains(t->title, q) || contains(t->artist, q) ||
           contains(t->album->name, q) || contains(t->album->artist, q);
}

static char *query(void)
{
    return g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(app.search)), -1);
}

/* ---------- filling the three views ---------- */

static void on_artist_changed(GtkTreeSelection *sel, gpointer data);
static void on_album_changed(GtkIconView *view, gpointer data);

static void fill_tracks(void)
{
    gtk_tree_view_set_model(GTK_TREE_VIEW(app.track_view), NULL);
    gtk_list_store_clear(app.tracks);
    char *q = query();
    int count = 0, seconds = 0;
    for (guint i = 0; app.lib && i < app.lib->tracks->len; i++) {
        Track *t = app.lib->tracks->pdata[i];
        if (app.filter_artist && g_strcmp0(app.filter_artist, t->album->artist))
            continue;
        if (app.filter_album && app.filter_album != t->album)
            continue;
        if (!track_matches(t, q))
            continue;
        char *num = t->number ? g_strdup_printf("%d", t->number) : g_strdup("");
        char *len = clock_text(t->seconds);
        gtk_list_store_insert_with_values(app.tracks, NULL, -1,
            T_ICON, t == app.current ? "media-playback-start-symbolic" : NULL,
            T_NUM, num, T_TITLE, t->title, T_ARTIST, t->artist,
            T_ALBUM, t->album->name, T_GENRE, t->genre, T_TIME, len, T_PTR, t, -1);
        g_free(num);
        g_free(len);
        count++;
        seconds += t->seconds;
    }
    g_free(q);
    gtk_tree_view_set_model(GTK_TREE_VIEW(app.track_view), GTK_TREE_MODEL(app.tracks));

    char *len = clock_text(seconds);
    char *text = g_strdup_printf("%d tracks  •  %s  •  %s%s", count, len,
                                 app.folder ? app.folder : "no folder chosen",
                                 drive_missing() ? "  (not connected)" : "");
    gtk_label_set_text(GTK_LABEL(app.status), text);
    g_free(app.summary);
    app.summary = text;
    g_free(len);
}

static void fill_albums(void)
{
    g_signal_handlers_block_by_func(app.album_view, on_album_changed, NULL);
    gtk_list_store_clear(app.albums);
    char *q = query();
    for (guint i = 0; app.lib && i < app.lib->albums->len; i++) {
        Album *a = app.lib->albums->pdata[i];
        if (app.filter_artist && g_strcmp0(app.filter_artist, a->artist))
            continue;
        gboolean match = FALSE;
        for (guint j = 0; j < a->tracks->len && !match; j++)
            match = track_matches(a->tracks->pdata[j], q);
        if (!match)
            continue;
        GdkPixbuf *pix = cover_at(a, THUMB);
        char *text = g_markup_printf_escaped(
            "<b>%s</b>\n<span size='small' alpha='65%%'>%s</span>", a->name, a->artist);
        gtk_list_store_insert_with_values(app.albums, NULL, -1,
                                          A_PIX, pix, A_TEXT, text, A_PTR, a, -1);
        g_object_unref(pix);
        g_free(text);
    }
    g_free(q);
    g_signal_handlers_unblock_by_func(app.album_view, on_album_changed, NULL);
}

static void fill_artists(void)
{
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.artist_view));
    g_signal_handlers_block_by_func(sel, on_artist_changed, NULL);
    gtk_list_store_clear(app.artists);
    guint n = app.lib ? app.lib->artists->len : 0;
    char *all = g_strdup_printf("All Artists (%u)", n);
    gtk_list_store_insert_with_values(app.artists, NULL, -1, R_LABEL, all, R_NAME, NULL, -1);
    g_free(all);
    for (guint i = 0; i < n; i++) {
        char *name = app.lib->artists->pdata[i];
        gtk_list_store_insert_with_values(app.artists, NULL, -1, R_LABEL, name, R_NAME, name, -1);
    }
    g_signal_handlers_unblock_by_func(sel, on_artist_changed, NULL);
}

/* ---------- playback ---------- */

static void update_up_next(void)
{
    GString *s = g_string_new(NULL);
    for (int i = app.pos + 1; app.pos >= 0 && i < (int)app.queue->len && i <= app.pos + 6; i++) {
        Track *t = app.queue->pdata[i];
        char *line = g_markup_printf_escaped("%s\n<span size='small' alpha='60%%'>%s</span>\n",
                                             t->title, t->artist);
        g_string_append(s, line);
        g_free(line);
    }
    gtk_label_set_markup(GTK_LABEL(app.up_next), s->len ? s->str : "Nothing queued");
    g_string_free(s, TRUE);
}

static void update_now_playing(void)
{
    Track *t = app.current;
    GdkPixbuf *pix = cover_at(t ? t->album : NULL, ART);
    gtk_image_set_from_pixbuf(GTK_IMAGE(app.art), pix);
    g_object_unref(pix);
    gtk_label_set_text(GTK_LABEL(app.np_title), t ? t->title : "Nothing playing");
    gtk_label_set_text(GTK_LABEL(app.np_artist), t ? t->artist : "");
    char *album = !t ? g_strdup("")
                : t->album->year ? g_strdup_printf("%s (%s)", t->album->name, t->album->year)
                                 : g_strdup(t->album->name);
    gtk_label_set_text(GTK_LABEL(app.np_album), album);
    g_free(album);
    char *title = t ? g_strdup_printf("%s - %s  |  Melodeck", t->artist, t->title)
                    : g_strdup("Melodeck");
    gtk_window_set_title(GTK_WINDOW(app.window), title);
    g_free(title);

    /* move the little play marker in the track list */
    GtkTreeModel *m = GTK_TREE_MODEL(app.tracks);
    GtkTreeIter it;
    for (gboolean ok = gtk_tree_model_get_iter_first(m, &it); ok;
         ok = gtk_tree_model_iter_next(m, &it)) {
        Track *row;
        gtk_tree_model_get(m, &it, T_PTR, &row, -1);
        gtk_list_store_set(app.tracks, &it, T_ICON,
                           row == t ? "media-playback-start-symbolic" : NULL, -1);
    }
    update_up_next();
}

static void set_playing(gboolean playing)
{
    app.playing = playing;
    gst_element_set_state(app.playbin, playing ? GST_STATE_PLAYING : GST_STATE_PAUSED);
    gtk_image_set_from_icon_name(GTK_IMAGE(app.play_icon),
        playing ? "media-playback-pause-symbolic" : "media-playback-start-symbolic",
        GTK_ICON_SIZE_LARGE_TOOLBAR);
}

static void stop(void)
{
    gst_element_set_state(app.playbin, GST_STATE_NULL);
    app.playing = FALSE;
    app.current = NULL;
    app.pos = -1;
    gtk_image_set_from_icon_name(GTK_IMAGE(app.play_icon), "media-playback-start-symbolic",
                                 GTK_ICON_SIZE_LARGE_TOOLBAR);
    gtk_range_set_value(GTK_RANGE(app.seek), 0);
    gtk_label_set_text(GTK_LABEL(app.elapsed), "0:00");
    gtk_label_set_text(GTK_LABEL(app.total), "0:00");
    update_now_playing();
}

static void play_at(int pos)
{
    if (pos < 0 || pos >= (int)app.queue->len)
        return;
    Track *wanted = app.queue->pdata[pos];
    if (!g_file_test(wanted->path, G_FILE_TEST_EXISTS) && drive_missing()) {
        stop();
        gtk_label_set_text(GTK_LABEL(app.status), NOT_CONNECTED);
        return;
    }
    if (app.summary) {
        char *note = strstr(app.summary, "  (not connected)");
        if (note)
            *note = '\0';
        gtk_label_set_text(GTK_LABEL(app.status), app.summary);
    }
    app.pos = pos;
    app.current = app.queue->pdata[pos];
    gst_element_set_state(app.playbin, GST_STATE_NULL);
    char *uri = g_filename_to_uri(app.current->path, NULL, NULL);
    g_object_set(app.playbin, "uri", uri, NULL);
    g_free(uri);
    gtk_range_set_value(GTK_RANGE(app.seek), 0);
    gtk_range_set_range(GTK_RANGE(app.seek), 0, MAX(1, app.current->seconds));
    gtk_label_set_text(GTK_LABEL(app.elapsed), "0:00");
    char *len = clock_text(app.current->seconds);
    gtk_label_set_text(GTK_LABEL(app.total), len);
    g_free(len);
    set_playing(TRUE);
    update_now_playing();
}

/* shuffle everything after the current track */
static void shuffle_rest(void)
{
    for (int i = app.queue->len - 1; i > app.pos + 1; i--) {
        int j = g_random_int_range(app.pos + 1, i + 1);
        gpointer tmp = app.queue->pdata[i];
        app.queue->pdata[i] = app.queue->pdata[j];
        app.queue->pdata[j] = tmp;
    }
}

/* queue = what the track list shows right now, starting at `row` */
static void play_from_view(int row)
{
    GtkTreeModel *m = GTK_TREE_MODEL(app.tracks);
    GtkTreeIter it;
    g_ptr_array_set_size(app.queue, 0);
    for (gboolean ok = gtk_tree_model_get_iter_first(m, &it); ok;
         ok = gtk_tree_model_iter_next(m, &it)) {
        Track *t;
        gtk_tree_model_get(m, &it, T_PTR, &t, -1);
        g_ptr_array_add(app.queue, t);
    }
    if (!app.queue->len)
        return;
    app.errors = 0;
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.shuffle))) {
        /* move the chosen (or a random) track to the front, shuffle the rest */
        int first = row >= 0 ? row : g_random_int_range(0, app.queue->len);
        gpointer tmp = app.queue->pdata[0];
        app.queue->pdata[0] = app.queue->pdata[first];
        app.queue->pdata[first] = tmp;
        app.pos = 0;
        shuffle_rest();
        play_at(0);
    } else {
        play_at(MAX(row, 0));
    }
}

static void next_track(gboolean automatic)
{
    if (app.pos < 0)
        return;
    if (automatic && app.repeat_mode == REPEAT_ONE)
        play_at(app.pos);
    else if (app.pos + 1 < (int)app.queue->len)
        play_at(app.pos + 1);
    else if (app.repeat_mode == REPEAT_ALL)
        play_at(0);
    else
        stop();
}

static void on_play(void)
{
    if (app.pos < 0)
        play_from_view(-1);
    else
        set_playing(!app.playing);
}

static void on_next(void) { next_track(FALSE); }

static void on_prev(void)
{
    gint64 ns = 0;
    if (app.pos < 0)
        return;
    gst_element_query_position(app.playbin, GST_FORMAT_TIME, &ns);
    /* restart the song unless we are right at its start */
    play_at(ns > 3 * GST_SECOND || app.pos == 0 ? app.pos : app.pos - 1);
}

static gboolean on_bus(GstBus *bus, GstMessage *msg, gpointer data)
{
    (void)bus;
    (void)data;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
        app.errors = 0;
        next_track(TRUE);
    } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        char *text = g_strdup_printf("Cannot play %s: %s",
                                     app.current ? app.current->title : "file", err->message);
        g_clear_error(&err);
        if (drive_missing()) {          /* unplugged: don't skip through the queue */
            stop();
            gtk_label_set_text(GTK_LABEL(app.status), NOT_CONNECTED);
            g_free(text);
            return TRUE;
        }
        /* skip bad files, but give up after three in a row */
        if (++app.errors < 3 && app.pos + 1 < (int)app.queue->len)
            play_at(app.pos + 1);
        else
            stop();
        gtk_label_set_text(GTK_LABEL(app.status), text);
        g_free(text);
    }
    return TRUE;
}

static gboolean on_tick(gpointer data)
{
    (void)data;
    gint64 ns;
    if (app.playing && gst_element_query_position(app.playbin, GST_FORMAT_TIME, &ns)) {
        int s = ns / GST_SECOND;
        if (s > 0)
            app.errors = 0;
        gtk_range_set_value(GTK_RANGE(app.seek), (double)ns / GST_SECOND);
        char *t = clock_text(s);
        gtk_label_set_text(GTK_LABEL(app.elapsed), t);
        g_free(t);
    }
    return G_SOURCE_CONTINUE;
}

static gboolean on_seek(GtkRange *r, GtkScrollType type, double value, gpointer data)
{
    (void)r;
    (void)type;
    (void)data;
    if (app.current)
        gst_element_seek_simple(app.playbin, GST_FORMAT_TIME,
                                GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
                                (gint64)(CLAMP(value, 0, app.current->seconds) * GST_SECOND));
    return FALSE;
}

static void on_volume(GtkRange *r, gpointer data)
{
    (void)data;
    double v = gtk_range_get_value(r);
    g_object_set(app.playbin, "volume", v * v * v, NULL); /* feels linear to the ear */
}

static void on_shuffle(GtkToggleButton *b, gpointer data)
{
    (void)data;
    if (gtk_toggle_button_get_active(b) && app.pos >= 0) {
        shuffle_rest();
        update_up_next();
    }
}

static void show_repeat(void)
{
    static const char *label[] = { "Repeat: off", "Repeat: all", "Repeat: one" };
    gtk_button_set_label(GTK_BUTTON(app.repeat), label[app.repeat_mode]);
}

static void on_repeat(void)
{
    app.repeat_mode = (app.repeat_mode + 1) % 3;
    show_repeat();
}

/* ---------- library loading (in a background thread) ---------- */

typedef struct { char *folder; Library *lib; } ScanJob;

static gboolean show_progress(gpointer n)
{
    if (app.scanning) {
        char *text = g_strdup_printf("Scanning…  %d tracks found", GPOINTER_TO_INT(n));
        gtk_label_set_text(GTK_LABEL(app.status), text);
        g_free(text);
    }
    return G_SOURCE_REMOVE;
}

static void scan_progress(int found, gpointer data)
{
    (void)data;
    g_idle_add(show_progress, GINT_TO_POINTER(found));
}

static void show_library(void)
{
    fill_artists();
    fill_albums();
    fill_tracks();
}

static gboolean scan_done(gpointer data)
{
    ScanJob *job = data;
    app.scanning = FALSE;
    /* An unplugged drive scans as empty. Never let that wipe a saved library. */
    if (!job->lib->tracks->len && app.lib && app.lib->tracks->len &&
        !g_strcmp0(job->folder, app.folder)) {
        gtk_label_set_text(GTK_LABEL(app.status),
                           "No music found. Is the drive connected? Kept your saved library.");
        library_free(job->lib);
        g_free(job->folder);
        g_free(job);
        return G_SOURCE_REMOVE;
    }
    stop();                               /* the queue points into the old library */
    g_ptr_array_set_size(app.queue, 0);
    update_up_next();
    g_clear_pointer(&app.filter_artist, g_free);
    app.filter_album = NULL;
    library_free(app.lib);
    app.lib = job->lib;
    g_free(app.folder);
    app.folder = job->folder;
    g_free(job);
    show_library();
    save_config();
    char *cache = cache_path();
    if (!library_save(app.lib, app.folder, cache))
        gtk_label_set_text(GTK_LABEL(app.status), "Could not save the library cache.");
    g_free(cache);
    return G_SOURCE_REMOVE;
}

static gpointer scan_thread(gpointer data)
{
    ScanJob *job = data;
    job->lib = library_scan(job->folder, scan_progress, NULL);
    g_idle_add(scan_done, job);
    return NULL;
}

static void load_folder(const char *folder)
{
    if (app.scanning)
        return;
    app.scanning = TRUE;
    ScanJob *job = g_new0(ScanJob, 1);
    job->folder = g_strdup(folder);
    gtk_label_set_text(GTK_LABEL(app.status), "Scanning…");
    g_thread_unref(g_thread_new("scan", scan_thread, job));
}

static void choose_folder(void)
{
    GtkWidget *d = gtk_file_chooser_dialog_new("Choose your music folder",
        GTK_WINDOW(app.window), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    gtk_window_set_default_size(GTK_WINDOW(d), 820, 560);
    const char *start = app.folder ? app.folder
                                   : g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
    if (start && g_file_test(start, G_FILE_TEST_IS_DIR))
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), start);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *folder = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        if (folder)
            load_folder(folder);
        g_free(folder);
    }
    gtk_widget_destroy(d);
}

static void rescan(void)
{
    if (app.folder)
        load_folder(app.folder);
}

/* ---------- view events ---------- */

static void on_artist_changed(GtkTreeSelection *sel, gpointer data)
{
    (void)data;
    GtkTreeModel *m;
    GtkTreeIter it;
    g_clear_pointer(&app.filter_artist, g_free);
    if (gtk_tree_selection_get_selected(sel, &m, &it))
        gtk_tree_model_get(m, &it, R_NAME, &app.filter_artist, -1);
    app.filter_album = NULL;
    fill_albums();
    fill_tracks();
}

static void on_album_changed(GtkIconView *view, gpointer data)
{
    (void)data;
    GList *sel = gtk_icon_view_get_selected_items(view);
    GtkTreeIter it;
    app.filter_album = NULL;
    if (sel && gtk_tree_model_get_iter(GTK_TREE_MODEL(app.albums), &it, sel->data))
        gtk_tree_model_get(GTK_TREE_MODEL(app.albums), &it, A_PTR, &app.filter_album, -1);
    g_list_free_full(sel, (GDestroyNotify)gtk_tree_path_free);
    fill_tracks();
}

static void on_album_activated(void) { play_from_view(-1); }

static void on_track_activated(GtkTreeView *v, GtkTreePath *path, GtkTreeViewColumn *c, gpointer d)
{
    (void)v;
    (void)c;
    (void)d;
    play_from_view(gtk_tree_path_get_indices(path)[0]);
}

static void on_search(void)
{
    app.filter_album = NULL;
    fill_albums();
    fill_tracks();
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer data)
{
    (void)w;
    (void)data;
    gboolean ctrl = e->state & GDK_CONTROL_MASK;
    gboolean typing = gtk_widget_has_focus(app.search);
    if (ctrl && e->keyval == GDK_KEY_f)
        gtk_widget_grab_focus(app.search);
    else if (ctrl && e->keyval == GDK_KEY_o)
        choose_folder();
    else if (ctrl && e->keyval == GDK_KEY_Right)
        on_next();
    else if (ctrl && e->keyval == GDK_KEY_Left)
        on_prev();
    else if (e->keyval == GDK_KEY_space && !typing)
        on_play();
    else if (e->keyval == GDK_KEY_Escape && typing)
        gtk_entry_set_text(GTK_ENTRY(app.search), "");
    else
        return FALSE;
    return TRUE;
}

/* ---------- building the window ---------- */

static const char *CSS =
    "window, .view, iconview { background-color: #1b1d22; color: #e4e6eb; }"
    "#playerbar { background-color: #111216; padding: 8px 14px; border-bottom: 1px solid #2c2f36; }"
    "#sidebar, #sidebar .view, #nowplaying { background-color: #15171b; }"
    "#nowplaying { padding: 14px; }"
    "#status { background-color: #111216; color: #8b909b; padding: 3px 12px; font-size: 90%; }"
    ".heading { color: #f0a030; font-weight: bold; font-size: 85%; padding: 8px 10px 4px 10px; }"
    ".view:selected, iconview:selected { background-color: #3a4a66; color: #ffffff; }"
    "treeview.view { padding: 4px; }"
    "treeview header button { background: #15171b; color: #8b909b; border: none;"
    "  border-bottom: 1px solid #2c2f36; border-radius: 0; font-weight: normal; }"
    "button { background: #23262d; color: #e4e6eb; border: 1px solid #30343d;"
    "  border-radius: 6px; box-shadow: none; text-shadow: none; }"
    "button:hover { background: #2e323b; }"
    "button:checked { background: #f0a030; color: #111216; }"
    "#play { border-radius: 24px; min-width: 44px; min-height: 44px;"
    "  background: #f0a030; color: #111216; border: none; }"
    "entry { background: #23262d; color: #e4e6eb; border: 1px solid #30343d; border-radius: 6px; }"
    "scale trough { background: #2c2f36; min-height: 4px; border: none; }"
    "scale highlight { background: #f0a030; border: none; }"
    "scale slider { min-width: 12px; min-height: 12px; background: #e4e6eb; border: none; }"
    "paned > separator { background-image: none; background-color: #2c2f36; }";

static GtkWidget *scrolled(GtkWidget *child)
{
    GtkWidget *s = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(s), child);
    return s;
}

static GtkWidget *heading(const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "heading");
    return l;
}

static GtkWidget *icon_button(const char *icon, const char *tip, GCallback cb)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(b, tip);
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    g_signal_connect(b, "clicked", cb, NULL);
    return b;
}

static GtkWidget *info_label(void)
{
    GtkWidget *l = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 24);
    return l;
}

static GtkWidget *build_player_bar(void)
{
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_name(bar, "playerbar");

    GtkWidget *play = icon_button("media-playback-start-symbolic", "Play / pause (Space)",
                                  G_CALLBACK(on_play));
    gtk_widget_set_name(play, "play");
    app.play_icon = gtk_button_get_image(GTK_BUTTON(play));

    app.elapsed = gtk_label_new("0:00");
    app.total = gtk_label_new("0:00");
    app.seek = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 1);
    gtk_scale_set_draw_value(GTK_SCALE(app.seek), FALSE);
    gtk_widget_set_can_focus(app.seek, FALSE);
    g_signal_connect(app.seek, "change-value", G_CALLBACK(on_seek), NULL);

    app.shuffle = gtk_toggle_button_new_with_label("Shuffle");
    gtk_widget_set_valign(app.shuffle, GTK_ALIGN_CENTER);
    g_signal_connect(app.shuffle, "toggled", G_CALLBACK(on_shuffle), NULL);
    app.repeat = gtk_button_new_with_label("Repeat: off");
    gtk_widget_set_valign(app.repeat, GTK_ALIGN_CENTER);
    g_signal_connect(app.repeat, "clicked", G_CALLBACK(on_repeat), NULL);

    app.volume = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 0.05);
    gtk_scale_set_draw_value(GTK_SCALE(app.volume), FALSE);
    gtk_widget_set_size_request(app.volume, 100, -1);
    gtk_widget_set_tooltip_text(app.volume, "Volume");
    g_signal_connect(app.volume, "value-changed", G_CALLBACK(on_volume), NULL);

    gtk_box_pack_start(GTK_BOX(bar), icon_button("media-skip-backward-symbolic",
                       "Previous (Ctrl+Left)", G_CALLBACK(on_prev)), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), play, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), icon_button("media-skip-forward-symbolic",
                       "Next (Ctrl+Right)", G_CALLBACK(on_next)), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.elapsed, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(bar), app.seek, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.total, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(bar), app.shuffle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.repeat, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), gtk_image_new_from_icon_name(
                       "audio-volume-high-symbolic", GTK_ICON_SIZE_BUTTON), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.volume, FALSE, FALSE, 0);
    return bar;
}

static GtkWidget *build_sidebar(void)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_name(box, "sidebar");

    GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *open = gtk_button_new_with_label("Open folder…");
    gtk_widget_set_tooltip_text(open, "Choose your music folder (Ctrl+O)");
    g_signal_connect(open, "clicked", G_CALLBACK(choose_folder), NULL);
    gtk_box_pack_start(GTK_BOX(tools), open, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(tools), icon_button("view-refresh-symbolic", "Rescan folder",
                       G_CALLBACK(rescan)), FALSE, FALSE, 0);
    g_object_set(tools, "margin", 8, NULL);

    app.search = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.search), "Search (Ctrl+F)");
    gtk_widget_set_margin_start(app.search, 8);
    gtk_widget_set_margin_end(app.search, 8);
    g_signal_connect(app.search, "search-changed", G_CALLBACK(on_search), NULL);

    app.artists = gtk_list_store_new(R_COLS, G_TYPE_STRING, G_TYPE_STRING);
    app.artist_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app.artists));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(app.artist_view), FALSE);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(app.artist_view), FALSE);
    GtkCellRenderer *r = gtk_cell_renderer_text_new();
    g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, "ypad", 5, "xpad", 6, NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(app.artist_view), -1, "", r,
                                                "text", R_LABEL, NULL);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(app.artist_view)), "changed",
                     G_CALLBACK(on_artist_changed), NULL);

    gtk_box_pack_start(GTK_BOX(box), tools, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), app.search, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), heading("ARTISTS"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), scrolled(app.artist_view), TRUE, TRUE, 0);
    return box;
}

static GtkWidget *build_albums(void)
{
    app.albums = gtk_list_store_new(A_COLS, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_POINTER);
    app.album_view = gtk_icon_view_new_with_model(GTK_TREE_MODEL(app.albums));
    GtkIconView *v = GTK_ICON_VIEW(app.album_view);

    GtkCellRenderer *pix = gtk_cell_renderer_pixbuf_new();
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(v), pix, FALSE);
    gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(v), pix, "pixbuf", A_PIX);
    GtkCellRenderer *text = gtk_cell_renderer_text_new();
    g_object_set(text, "ellipsize", PANGO_ELLIPSIZE_END, "width", THUMB,
                 "width-chars", 16, "max-width-chars", 16, "xalign", 0.5,
                 "alignment", PANGO_ALIGN_CENTER, NULL);
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(v), text, FALSE);
    gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(v), text, "markup", A_TEXT);

    gtk_icon_view_set_item_width(v, THUMB);
    gtk_icon_view_set_column_spacing(v, 10);
    gtk_icon_view_set_row_spacing(v, 10);
    g_signal_connect(v, "selection-changed", G_CALLBACK(on_album_changed), NULL);
    g_signal_connect(v, "item-activated", G_CALLBACK(on_album_activated), NULL);
    return scrolled(app.album_view);
}

static GtkWidget *build_tracks(void)
{
    app.tracks = gtk_list_store_new(T_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                    G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                    G_TYPE_STRING, G_TYPE_POINTER);
    app.track_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app.tracks));
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(app.track_view), FALSE);
    g_signal_connect(app.track_view, "row-activated", G_CALLBACK(on_track_activated), NULL);

    GtkCellRenderer *icon = gtk_cell_renderer_pixbuf_new();
    GtkTreeViewColumn *mark = gtk_tree_view_column_new_with_attributes("", icon,
                                  "icon-name", T_ICON, NULL);
    gtk_tree_view_column_set_min_width(mark, 24);
    gtk_tree_view_append_column(GTK_TREE_VIEW(app.track_view), mark);

    static const struct { const char *name; int col, width, expand; } cols[] = {
        { "#", T_NUM, 34, 0 },        { "Title", T_TITLE, 160, 1 },
        { "Artist", T_ARTIST, 110, 1 }, { "Album", T_ALBUM, 110, 1 },
        { "Genre", T_GENRE, 80, 0 },  { "Time", T_TIME, 56, 0 },
    };
    for (guint i = 0; i < G_N_ELEMENTS(cols); i++) {
        GtkCellRenderer *r = gtk_cell_renderer_text_new();
        g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, "ypad", 4, NULL);
        GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(cols[i].name, r,
                                   "text", cols[i].col, NULL);
        gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
        gtk_tree_view_column_set_fixed_width(c, cols[i].width);
        gtk_tree_view_column_set_expand(c, cols[i].expand);
        gtk_tree_view_column_set_resizable(c, TRUE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(app.track_view), c);
    }
    return scrolled(app.track_view);
}

static GtkWidget *build_now_playing(void)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_name(box, "nowplaying");
    app.art = gtk_image_new();
    app.np_title = info_label();
    app.np_artist = info_label();
    app.np_album = info_label();
    PangoAttrList *big = pango_attr_list_new();
    pango_attr_list_insert(big, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    pango_attr_list_insert(big, pango_attr_scale_new(1.25));
    gtk_label_set_attributes(GTK_LABEL(app.np_title), big);
    pango_attr_list_unref(big);

    app.up_next = info_label();
    gtk_label_set_xalign(GTK_LABEL(app.up_next), 0);
    gtk_label_set_yalign(GTK_LABEL(app.up_next), 0);

    gtk_box_pack_start(GTK_BOX(box), app.art, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), app.np_title, FALSE, FALSE, 6);
    gtk_box_pack_start(GTK_BOX(box), app.np_artist, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), app.np_album, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), heading("UP NEXT"), FALSE, FALSE, 10);
    gtk_box_pack_start(GTK_BOX(box), scrolled(app.up_next), TRUE, TRUE, 0);
    return box;
}

/* write `text` to `path` unless it already holds exactly that */
static gboolean update_file(const char *path, const char *text)
{
    char *old = NULL;
    gboolean same = g_file_get_contents(path, &old, NULL, NULL) && !strcmp(old, text);
    g_free(old);
    if (same)
        return FALSE;
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    return g_file_set_contents(path, text, -1, NULL);
}

/* A Wayland panel (KDE Plasma included) ignores the icon a GTK 3 window sets.
 * It looks up melodeck.desktop instead, so make sure ours exists, even when
 * the program was never installed. The icon is given as a full path, which
 * does not depend on the icon theme cache. */
static void register_icon(void)
{
    char *icon = g_build_filename(g_get_user_data_dir(), "melodeck", "melodeck.svg", NULL);
    char *entry = g_build_filename(g_get_user_data_dir(), "applications",
                                   "melodeck.desktop", NULL);
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    gboolean changed = update_file(icon, ICON_SVG);
    gtk_window_set_default_icon_from_file(icon, NULL);

    if (exe && !strpbrk(exe, "\"`$\\%\n")) {
        char *text = g_strdup_printf("[Desktop Entry]\nType=Application\nName=Melodeck\n"
            "Comment=Play your local music\nExec=\"%s\"\nIcon=%s\n"
            "StartupWMClass=melodeck\nCategories=AudioVideo;Audio;Player;\n", exe, icon);
        changed = update_file(entry, text) || changed;
        g_free(text);
    }
    if (changed) {
        /* tell Plasma right away; these do not exist on other desktops */
        char *tool = g_find_program_in_path("kbuildsycoca6");
        if (!tool)
            tool = g_find_program_in_path("kbuildsycoca5");
        if (tool) {
            char *argv[] = { tool, NULL };
            g_spawn_sync(NULL, argv, NULL,
                         G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
            g_free(tool);
        }
    }
    g_free(exe);
    g_free(entry);
    g_free(icon);
}

static void build_window(void)
{
    /* use one known theme so the folder dialog matches on every desktop */
    g_object_set(gtk_settings_get_default(), "gtk-theme-name", "Adwaita",
                 "gtk-application-prefer-dark-theme", TRUE, NULL);
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app.window), 1280, 760);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(on_key), NULL);
    g_signal_connect(app.window, "delete-event", G_CALLBACK(on_close), NULL);
    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkWidget *centre = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_paned_pack1(GTK_PANED(centre), build_albums(), TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(centre), build_tracks(), TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(centre), 390);

    GtkWidget *left = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_pack1(GTK_PANED(left), build_sidebar(), FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(left), centre, TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(left), 220);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(body), left, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(body), build_now_playing(), FALSE, FALSE, 0);

    app.status = gtk_label_new("");
    gtk_widget_set_name(app.status, "status");
    gtk_label_set_xalign(GTK_LABEL(app.status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(app.status), PANGO_ELLIPSIZE_MIDDLE);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(root), build_player_bar(), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), body, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), app.status, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(app.window), root);
}

int main(int argc, char **argv)
{
    /* Wayland docks find the icon through this name: it must match melodeck.desktop */
    g_set_prgname("melodeck");
    gtk_init(&argc, &argv);
    gst_init(&argc, &argv);

    app.playbin = gst_element_factory_make("playbin", NULL);
    if (!app.playbin) {
        g_printerr("GStreamer 'playbin' is missing. Install gstreamer1.0-plugins-base.\n");
        return 1;
    }
    /* audio only, so embedded cover art never opens a video window */
    g_object_set(app.playbin, "flags", 0x02 | 0x10, NULL);
    GstBus *bus = gst_element_get_bus(app.playbin);
    gst_bus_add_watch(bus, on_bus, NULL);
    gst_object_unref(bus);

    app.queue = g_ptr_array_new();
    app.no_cover = make_placeholder();
    register_icon();
    build_window();

    GKeyFile *k = g_key_file_new();
    char *path = config_path(), *saved = NULL;
    double volume = 0.8;
    if (g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL)) {
        saved = g_key_file_get_string(k, "player", "folder", NULL);
        volume = g_key_file_get_double(k, "player", "volume", NULL);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.shuffle),
            g_key_file_get_boolean(k, "player", "shuffle", NULL));
        app.repeat_mode = CLAMP(g_key_file_get_integer(k, "player", "repeat", NULL), 0, 2);
    }
    g_key_file_free(k);
    g_free(path);
    gtk_range_set_value(GTK_RANGE(app.volume), volume);
    show_repeat();

    fill_artists();
    fill_tracks();
    update_now_playing();
    gtk_widget_show_all(app.window);
    gtk_widget_grab_focus(app.track_view);
    g_timeout_add(250, on_tick, NULL);

    /* Use the saved library if there is one: no rescan, drive or no drive.
     * A different folder on the command line is scanned instead. */
    char *asked = argc > 1 && g_file_test(argv[1], G_FILE_TEST_IS_DIR)
                      ? g_canonicalize_filename(argv[1], NULL) : NULL;
    char *cache = cache_path(), *cached_folder = NULL;
    Library *cached = library_load(cache, &cached_folder);
    g_free(cache);
    if (cached && (!asked || !g_strcmp0(asked, cached_folder))) {
        app.lib = cached;
        app.folder = cached_folder;
        cached_folder = NULL;
        show_library();
    } else {
        library_free(cached);
        if (asked) {
            load_folder(asked);
        } else if (saved && g_file_test(saved, G_FILE_TEST_IS_DIR)) {
            load_folder(saved);
        } else if (saved) {
            app.folder = g_strdup(saved);
            gtk_label_set_text(GTK_LABEL(app.status),
                               "Music folder not found. Connect the drive and press refresh.");
        } else {
            choose_folder();
        }
    }
    g_free(cached_folder);
    g_free(asked);
    g_free(saved);

    gtk_main();
    gst_element_set_state(app.playbin, GST_STATE_NULL);
    gst_object_unref(app.playbin);
    return 0;
}
