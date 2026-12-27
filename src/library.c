/* library.c - reads tags and cover art with FFmpeg's libavformat */
#include "library.h"

#include <glib/gstdio.h>
#include <libavformat/avformat.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    Library *lib;
    GHashTable *albums;    /* "artist\x1f" "album" -> Album* */
    GHashTable *seen_dirs; /* "dev:inode", stops symlink loops */
    ScanProgress progress;
    gpointer data;
} Scan;

static gboolean is_audio(const char *name)
{
    static const char *ext[] = { ".mp3", ".flac", ".ogg", ".oga", ".opus", ".m4a",
                                 ".aac", ".wav", ".wma", ".aiff", ".aif", ".ape",
                                 ".wv", ".mka" };
    const char *dot = strrchr(name, '.');
    if (!dot)
        return FALSE;
    for (guint i = 0; i < G_N_ELEMENTS(ext); i++)
        if (g_ascii_strcasecmp(dot, ext[i]) == 0)
            return TRUE;
    return FALSE;
}

/* MP3/MP4/FLAC keep tags on the container, Ogg/Opus on the stream */
static char *tag(AVFormatContext *ctx, int stream, const char *key)
{
    AVDictionaryEntry *e = av_dict_get(ctx->metadata, key, NULL, 0);
    if (!e)
        e = av_dict_get(ctx->streams[stream]->metadata, key, NULL, 0);
    if (!e || !e->value)
        return NULL;
    char *value = g_utf8_make_valid(e->value, -1);
    g_strstrip(value);
    if (!*value) {
        g_free(value);
        return NULL;
    }
    return value;
}

static GdkPixbuf *scaled(GdkPixbuf *src)
{
    if (!src)
        return NULL;
    /* centre-crop to a square so the grid lines up */
    int w = gdk_pixbuf_get_width(src), h = gdk_pixbuf_get_height(src);
    int side = MIN(w, h);
    GdkPixbuf *square = gdk_pixbuf_new_subpixbuf(src, (w - side) / 2, (h - side) / 2, side, side);
    GdkPixbuf *out = gdk_pixbuf_scale_simple(square, COVER_SIZE, COVER_SIZE, GDK_INTERP_BILINEAR);
    g_object_unref(square);
    g_object_unref(src);
    return out;
}

static GdkPixbuf *embedded_cover(AVFormatContext *ctx)
{
    for (unsigned i = 0; i < ctx->nb_streams; i++) {
        AVStream *s = ctx->streams[i];
        if (!(s->disposition & AV_DISPOSITION_ATTACHED_PIC) || s->attached_pic.size <= 0)
            continue;
        GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
        gboolean ok = gdk_pixbuf_loader_write(loader, s->attached_pic.data,
                                              s->attached_pic.size, NULL);
        ok = gdk_pixbuf_loader_close(loader, NULL) && ok;
        GdkPixbuf *pix = ok ? gdk_pixbuf_loader_get_pixbuf(loader) : NULL;
        if (pix)
            g_object_ref(pix);
        g_object_unref(loader);
        if (pix)
            return scaled(pix);
    }
    return NULL;
}

/* cover.jpg, folder.png, ... next to the music files */
static GdkPixbuf *folder_cover(const char *dir)
{
    static const char *wanted[] = { "cover", "folder", "front", "album", "albumart" };
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d)
        return NULL;
    char *best = NULL;
    guint best_rank = G_N_ELEMENTS(wanted);
    const char *name;
    while ((name = g_dir_read_name(d))) {
        const char *dot = strrchr(name, '.');
        if (!dot || (g_ascii_strcasecmp(dot, ".jpg") && g_ascii_strcasecmp(dot, ".jpeg") &&
                     g_ascii_strcasecmp(dot, ".png")))
            continue;
        for (guint i = 0; i < best_rank; i++) {
            if (strlen(wanted[i]) == (size_t)(dot - name) &&
                g_ascii_strncasecmp(name, wanted[i], dot - name) == 0) {
                g_free(best);
                best = g_build_filename(dir, name, NULL);
                best_rank = i;
                break;
            }
        }
    }
    g_dir_close(d);
    GdkPixbuf *pix = best ? gdk_pixbuf_new_from_file(best, NULL) : NULL;
    g_free(best);
    return scaled(pix);
}

static void add_file(Scan *scan, const char *path)
{
    AVFormatContext *ctx = NULL;
    if (avformat_open_input(&ctx, path, NULL, NULL) < 0)
        return;
    if (avformat_find_stream_info(ctx, NULL) < 0) {
        avformat_close_input(&ctx);
        return;
    }
    int stream = av_find_best_stream(ctx, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (stream < 0) {
        avformat_close_input(&ctx);
        return;
    }

    Track *t = g_new0(Track, 1);
    t->path = g_strdup(path);
    t->title = tag(ctx, stream, "title");
    t->artist = tag(ctx, stream, "artist");
    t->genre = tag(ctx, stream, "genre");
    if (!t->title) {
        t->title = g_filename_display_basename(path);
        char *dot = strrchr(t->title, '.');
        if (dot)
            *dot = '\0';
    }
    if (!t->artist)
        t->artist = g_strdup("Unknown Artist");
    if (!t->genre)
        t->genre = g_strdup("");
    if (ctx->duration > 0)
        t->seconds = (int)((ctx->duration + AV_TIME_BASE / 2) / AV_TIME_BASE);

    char *num = tag(ctx, stream, "track");
    char *disc = tag(ctx, stream, "disc");
    t->number = num ? atoi(num) : 0;   /* "3/12" reads as 3 */
    t->disc = disc ? atoi(disc) : 1;

    char *album_name = tag(ctx, stream, "album");
    char *album_artist = tag(ctx, stream, "album_artist");
    char *year = tag(ctx, stream, "date");
    char *compilation = tag(ctx, stream, "compilation");
    if (!album_name)
        album_name = g_strdup("Unknown Album");
    if (!album_artist)
        album_artist = g_strdup(compilation && atoi(compilation) ? "Various Artists" : t->artist);

    char *a = g_utf8_casefold(album_artist, -1), *b = g_utf8_casefold(album_name, -1);
    char *key = g_strconcat(a, "\x1f", b, NULL);
    g_free(a);
    g_free(b);

    Album *album = g_hash_table_lookup(scan->albums, key);
    if (!album) {
        album = g_new0(Album, 1);
        album->name = g_strdup(album_name);
        album->artist = g_strdup(album_artist);
        album->dir = g_path_get_dirname(path);
        album->tracks = g_ptr_array_new();
        g_hash_table_insert(scan->albums, key, album);
        g_ptr_array_add(scan->lib->albums, album);
    } else {
        g_free(key);
    }
    if (!album->year && year)
        album->year = g_strndup(year, 4);
    if (!album->cover)
        album->cover = embedded_cover(ctx);
    t->album = album;
    g_ptr_array_add(album->tracks, t);
    g_ptr_array_add(scan->lib->tracks, t);

    g_free(num);
    g_free(disc);
    g_free(album_name);
    g_free(album_artist);
    g_free(year);
    g_free(compilation);
    avformat_close_input(&ctx);

    if (scan->progress && scan->lib->tracks->len % 25 == 0)
        scan->progress(scan->lib->tracks->len, scan->data);
}

static void walk(Scan *scan, const char *dir)
{
    GStatBuf st;
    if (g_stat(dir, &st) != 0)
        return;
    char *id = g_strdup_printf("%lu:%lu", (unsigned long)st.st_dev, (unsigned long)st.st_ino);
    if (!g_hash_table_add(scan->seen_dirs, id))
        return;
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d)
        return;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        if (name[0] == '.')
            continue;
        char *path = g_build_filename(dir, name, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_DIR))
            walk(scan, path);
        else if (is_audio(name) && g_file_test(path, G_FILE_TEST_IS_REGULAR))
            add_file(scan, path);
        g_free(path);
    }
    g_dir_close(d);
}

static int cmp_text(const char *a, const char *b)
{
    char *x = g_utf8_casefold(a, -1), *y = g_utf8_casefold(b, -1);
    int r = g_utf8_collate(x, y);
    g_free(x);
    g_free(y);
    return r;
}

static int cmp_album(gconstpointer pa, gconstpointer pb)
{
    const Album *a = *(Album *const *)pa, *b = *(Album *const *)pb;
    int r = cmp_text(a->artist, b->artist);
    return r ? r : cmp_text(a->name, b->name);
}

static int cmp_track(gconstpointer pa, gconstpointer pb)
{
    const Track *a = *(Track *const *)pa, *b = *(Track *const *)pb;
    int r = cmp_album(&a->album, &b->album);
    if (!r)
        r = a->disc - b->disc;
    if (!r)
        r = a->number - b->number;
    return r ? r : strcmp(a->path, b->path);
}

static int cmp_name(gconstpointer a, gconstpointer b)
{
    return cmp_text(*(char *const *)a, *(char *const *)b);
}

static Library *library_new(void)
{
    Library *lib = g_new0(Library, 1);
    lib->tracks = g_ptr_array_new();
    lib->albums = g_ptr_array_new();
    lib->artists = g_ptr_array_new_with_free_func(g_free);
    return lib;
}

static void list_artists(Library *lib)
{
    GHashTable *names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < lib->albums->len; i++) {
        Album *al = lib->albums->pdata[i];
        if (g_hash_table_add(names, g_utf8_casefold(al->artist, -1)))
            g_ptr_array_add(lib->artists, g_strdup(al->artist));
    }
    g_hash_table_destroy(names);
    g_ptr_array_sort(lib->artists, cmp_name);
}

Library *library_scan(const char *folder, ScanProgress progress, gpointer data)
{
    av_log_set_level(AV_LOG_QUIET);

    Library *lib = library_new();
    Scan scan = { lib,
                  g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
                  g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
                  progress, data };
    walk(&scan, folder);
    g_hash_table_destroy(scan.albums);
    g_hash_table_destroy(scan.seen_dirs);

    g_ptr_array_sort(lib->albums, cmp_album);
    g_ptr_array_sort(lib->tracks, cmp_track);

    for (guint i = 0; i < lib->albums->len; i++) {
        Album *al = lib->albums->pdata[i];
        g_ptr_array_sort(al->tracks, cmp_track);
        if (!al->cover)
            al->cover = folder_cover(al->dir);
    }
    list_artists(lib);
    return lib;
}

void library_free(Library *lib)
{
    if (!lib)
        return;
    for (guint i = 0; i < lib->tracks->len; i++) {
        Track *t = lib->tracks->pdata[i];
        g_free(t->path);
        g_free(t->title);
        g_free(t->artist);
        g_free(t->genre);
        g_free(t);
    }
    for (guint i = 0; i < lib->albums->len; i++) {
        Album *a = lib->albums->pdata[i];
        g_free(a->name);
        g_free(a->artist);
        g_free(a->year);
        g_free(a->dir);
        g_clear_object(&a->cover);
        g_ptr_array_free(a->tracks, TRUE);
        g_free(a);
    }
    g_ptr_array_free(lib->tracks, TRUE);
    g_ptr_array_free(lib->albums, TRUE);
    g_ptr_array_free(lib->artists, TRUE);
    g_free(lib);
}

/* ---------- saved library ---------- */

/* version, folder, albums(name, artist, year, jpeg),
 * tracks(path, title, artist, genre, disc, number, seconds, album index).
 * Paths are byte strings because file names need not be UTF-8. */
#define CACHE_VERSION 1
#define CACHE_TYPE "(uaya(sssay)a(aysssiiiu))"

gboolean library_save(const Library *lib, const char *folder, const char *file)
{
    GVariantBuilder albums, tracks;
    g_variant_builder_init(&albums, G_VARIANT_TYPE("a(sssay)"));
    g_variant_builder_init(&tracks, G_VARIANT_TYPE("a(aysssiiiu)"));
    GHashTable *index = g_hash_table_new(NULL, NULL);

    for (guint i = 0; i < lib->albums->len; i++) {
        Album *a = lib->albums->pdata[i];
        gchar *jpeg = NULL;
        gsize size = 0;
        if (a->cover && !gdk_pixbuf_save_to_buffer(a->cover, &jpeg, &size, "jpeg", NULL,
                                                   "quality", "90", NULL))
            size = 0;
        g_variant_builder_add(&albums, "(sss@ay)", a->name, a->artist, a->year ? a->year : "",
            g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, size ? jpeg : "", size, 1));
        g_free(jpeg);
        g_hash_table_insert(index, a, GUINT_TO_POINTER(i));
    }
    for (guint i = 0; i < lib->tracks->len; i++) {
        Track *t = lib->tracks->pdata[i];
        g_variant_builder_add(&tracks, "(^aysssiiiu)", t->path, t->title, t->artist, t->genre,
            t->disc, t->number, t->seconds,
            GPOINTER_TO_UINT(g_hash_table_lookup(index, t->album)));
    }
    g_hash_table_destroy(index);

    GVariant *v = g_variant_ref_sink(g_variant_new("(u^aya(sssay)a(aysssiiiu))",
                                     CACHE_VERSION, folder, &albums, &tracks));
    char *dir = g_path_get_dirname(file);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    /* writes a temporary file first, so a crash cannot leave half a cache */
    gboolean ok = g_file_set_contents(file, g_variant_get_data(v), g_variant_get_size(v), NULL);
    g_variant_unref(v);
    return ok;
}

Library *library_load(const char *file, char **folder)
{
    gchar *data;
    gsize size;
    if (!g_file_get_contents(file, &data, &size, NULL))
        return NULL;
    GVariant *v = g_variant_ref_sink(g_variant_new_from_data(G_VARIANT_TYPE(CACHE_TYPE),
                                     data, size, FALSE, g_free, data));
    guint32 version = 0;
    if (g_variant_is_normal_form(v))
        g_variant_get_child(v, 0, "u", &version);
    if (version != CACHE_VERSION) {
        g_variant_unref(v);
        return NULL;
    }

    Library *lib = library_new();
    GVariantIter *albums, *tracks;
    g_variant_get(v, CACHE_TYPE, NULL, NULL, &albums, &tracks);
    g_variant_get_child(v, 1, "^ay", folder);

    const char *name, *artist, *year;
    GVariant *jpeg;
    while (g_variant_iter_loop(albums, "(&s&s&s@ay)", &name, &artist, &year, &jpeg)) {
        Album *a = g_new0(Album, 1);
        a->name = g_strdup(name);
        a->artist = g_strdup(artist);
        a->year = *year ? g_strdup(year) : NULL;
        a->tracks = g_ptr_array_new();
        gsize n;
        const guchar *bytes = g_variant_get_fixed_array(jpeg, &n, 1);
        if (n) {
            GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
            gboolean ok = gdk_pixbuf_loader_write(loader, bytes, n, NULL);
            ok = gdk_pixbuf_loader_close(loader, NULL) && ok;
            if (ok && gdk_pixbuf_loader_get_pixbuf(loader))
                a->cover = g_object_ref(gdk_pixbuf_loader_get_pixbuf(loader));
            g_object_unref(loader);
        }
        g_ptr_array_add(lib->albums, a);
    }

    const char *title, *genre;
    GVariant *path;
    int disc, number, seconds;
    guint32 album;
    while (g_variant_iter_loop(tracks, "(@ay&s&s&siiiu)", &path, &title, &artist, &genre,
                               &disc, &number, &seconds, &album)) {
        if (album >= lib->albums->len)
            continue;
        Track *t = g_new0(Track, 1);
        t->path = g_strdup(g_variant_get_bytestring(path));
        t->title = g_strdup(title);
        t->artist = g_strdup(artist);
        t->genre = g_strdup(genre);
        t->disc = disc;
        t->number = number;
        t->seconds = seconds;
        t->album = lib->albums->pdata[album];
        g_ptr_array_add(t->album->tracks, t);
        g_ptr_array_add(lib->tracks, t);
    }
    g_variant_iter_free(albums);
    g_variant_iter_free(tracks);
    g_variant_unref(v);
    list_artists(lib);
    return lib;
}
