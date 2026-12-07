# st version
VERSION = 0.8.5

# Customize below to fit your system

# paths
PREFIX = /usr/local
MANPREFIX = $(PREFIX)/share/man
ICONPREFIX = $(PREFIX)/share/pixmaps
ICONNAME = st.png

X11INC = /usr/X11R6/include
X11LIB = /usr/X11R6/lib

PKG_CONFIG = pkg-config

# session persistence (SQLite); set USE_SQLITE=0 to build without it
USE_SQLITE ?= 1

# includes and libs
INCS = -I$(X11INC) \
       `$(PKG_CONFIG) --cflags glib-2.0` \
       `$(PKG_CONFIG) --cflags fontconfig` \
       `$(PKG_CONFIG) --cflags freetype2` \
       `$(PKG_CONFIG) --cflags harfbuzz`
LIBS = -L$(X11LIB) -lm -lrt -lX11 -lutil -lXft -lgd \
       `$(PKG_CONFIG) --libs glib-2.0` \
       `$(PKG_CONFIG) --libs fontconfig` \
       `$(PKG_CONFIG) --libs freetype2` \
       `$(PKG_CONFIG) --libs harfbuzz`

# flags
# scrollback size (lines); each line costs cols*16 bytes, so the default 2000
# is ~2.56 MB at 80 cols / ~6.4 MB at 200 cols. must be >= window rows.
#CPPFLAGS += -DHISTSIZE=2000
STCPPFLAGS = -DVERSION=\"$(VERSION)\" -DICON=\"$(ICONPREFIX)/$(ICONNAME)\" -D_XOPEN_SOURCE=600
STCFLAGS = -O2 $(INCS) $(STCPPFLAGS) $(CPPFLAGS) $(CFLAGS)
STLDFLAGS = $(LIBS) $(LDFLAGS)

ifeq ($(USE_SQLITE),1)
INCS    += `$(PKG_CONFIG) --cflags sqlite3`
LIBS    += `$(PKG_CONFIG) --libs sqlite3`
STCPPFLAGS += -DUSE_SQLITE=1
endif

# OpenBSD:
#CPPFLAGS = -DVERSION=\"$(VERSION)\" -D_XOPEN_SOURCE=600 -D_BSD_SOURCE
#LIBS = -L$(X11LIB) -lm -lX11 -lutil -lXft \
#       `$(PKG_CONFIG) --libs fontconfig` \
#       `$(PKG_CONFIG) --libs freetype2`

# compiler and linker
CC = cc
