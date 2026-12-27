# Melodeck

A MusicBee-style music player for Linux, written in C (GTK 3, GStreamer, FFmpeg).

## Install the libraries

Debian / Ubuntu / Mint:

    sudo apt install build-essential pkg-config libgtk-3-dev libgstreamer1.0-dev \
        libavformat-dev libavcodec-dev libavutil-dev gstreamer1.0-plugins-base \
        gstreamer1.0-plugins-good gstreamer1.0-libav

Fedora:

    sudo dnf install gcc make pkgconf-pkg-config gtk3-devel gstreamer1-devel \
        ffmpeg-free-devel gstreamer1-plugins-base gstreamer1-plugins-good gstreamer1-plugin-libav

Arch:

    sudo pacman -S base-devel gtk3 gstreamer gst-plugins-base gst-plugins-good \
        gst-libav ffmpeg

## Build and run

    make
    ./melodeck              # asks for your music folder the first time
    ./melodeck ~/Music      # or give it one

`make install-user` adds it to your application menu, for your user only.
(`sudo make install` installs it for all users instead. Use one or the other.)

On Wayland the panel icon comes from a menu entry, so Melodeck writes one for
you at startup: `~/.local/share/applications/melodeck.desktop`, with its icon in
`~/.local/share/melodeck/`. Delete those two if you remove the program.

## Using it

- Click an artist to see their albums; click an album to see its songs.
- Double-click a song or album to play. The visible list becomes the queue.
- Click empty space in the album grid to show all albums again.

| Key | Action |
| --- | --- |
| Space | Play / pause |
| Ctrl+Left / Ctrl+Right | Previous / next |
| Ctrl+F, Esc | Search, clear search |
| Ctrl+O | Choose folder |

Album art comes from the picture embedded in the file, or else from
`cover`, `folder`, `front`, `album` or `albumart` (.jpg/.png) in the album's folder.

If a song will not play (common with .m4a, .wma, .ape), install the extra
GStreamer codecs: `gstreamer1.0-libav` and `gstreamer1.0-plugins-bad`.

## Saved library

The first scan is saved, covers included, in `~/.local/share/melodeck/library.db`.
Later starts load it without reading your music folder, so your library still
shows when the drive is unmounted. Songs play again once the drive is back at
the same path.

After adding or removing music, press the refresh button to rescan. A scan that
finds nothing in the current folder leaves the saved library alone.

Settings are stored in `~/.config/melodeck.ini`.
