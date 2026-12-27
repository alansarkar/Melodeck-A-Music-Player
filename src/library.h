/* library.h - scanning a music folder into tracks, albums and artists */
#ifndef LIBRARY_H
#define LIBRARY_H

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib.h>

#define COVER_SIZE 320

typedef struct {
    char *name;
    char *artist;          /* album artist */
    char *year;
    char *dir;             /* folder of the first track, for folder images */
    GdkPixbuf *cover;      /* NULL when the album has no picture */
    GPtrArray *tracks;     /* Track*, not owned */
} Album;

typedef struct {
    char *path, *title, *artist, *genre;
    int disc, number;
    int seconds;
    Album *album;
} Track;

typedef struct {
    GPtrArray *tracks;     /* sorted: artist, album, disc, track number */
    GPtrArray *albums;     /* sorted: artist, album */
    GPtrArray *artists;    /* char*, sorted */
} Library;

/* progress is called from the scanning thread */
typedef void (*ScanProgress)(int found, gpointer data);

Library *library_scan(const char *folder, ScanProgress progress, gpointer data);
void library_free(Library *lib);

/* The saved copy of a scan: tags and covers, usable without the music files */
gboolean library_save(const Library *lib, const char *folder, const char *file);
Library *library_load(const char *file, char **folder); /* NULL if unreadable */

#endif
