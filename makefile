# sshOverWeb - build with MSYS2 UCRT64 (gcc, windres, git and make installed)
#
#   make            build sshonweb.exe (fetches CivetWeb on the first run)
#   make clean      remove the build output
#   make distclean  also remove the downloaded CivetWeb folder

CC        = gcc
WINDRES   = windres
TARGET    = sshonweb.exe

CIVET     = civetweb
CIVET_TAG = v1.16
CIVET_URL = https://github.com/civetweb/civetweb

# CivetWeb is compiled from source: websockets on, TLS linked in statically
# (OpenSSL 3, used by the encrypted --tls listener), CGI off.
# LIBSSH_STATIC is needed when linking libssh statically.
CFLAGS    = -O2 -Wall -I$(CIVET)/include -DUSE_WEBSOCKET -DNO_SSL_DL -DOPENSSL_API_3_0 -DNO_CGI -DLIBSSH_STATIC
LDFLAGS   = -mconsole -static
LDLIBS    = -lssh -lssl -lcrypto -lz -lws2_32 -lbcrypt -lcrypt32 -liphlpapi -lgdi32 -luser32 -ladvapi32

OBJS      = sshonweb.o pairing.o tls.o civetweb.o icon.o

# cmd.exe has no rm; MSYS2 shells do.
ifeq ($(findstring cmd,$(SHELL)),cmd)
  RM_F = del /Q /F
  RM_RF = rmdir /S /Q
else
  RM_F = rm -f
  RM_RF = rm -rf
endif

.PHONY: all clean distclean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS) $(LDLIBS)

# Your code. The CivetWeb checkout must exist first because of civetweb.h.
sshonweb.o: sshonweb.c pairing.h tls.h | $(CIVET)/src/civetweb.c
	$(CC) $(CFLAGS) -c -o $@ $<

# Phone pairing (uses OpenSSL).
pairing.o: pairing.c pairing.h
	$(CC) $(CFLAGS) -c -o $@ $<

# Self-signed certificate for the encrypted LAN listener (uses OpenSSL).
tls.o: tls.c tls.h
	$(CC) $(CFLAGS) -c -o $@ $<

# CivetWeb, built as its own object so editing sshonweb.c does not recompile it.
civetweb.o: $(CIVET)/src/civetweb.c
	$(CC) $(CFLAGS) -c -o $@ $<

# The icon: windres turns icon.rc (which points at icon.ico) into a linkable object.
icon.o: logo/icon.rc logo/sshOverWeb.ico
	$(WINDRES) --include-dir=logo logo/icon.rc -O coff -o $@

# Fetch CivetWeb if it is not there yet.
$(CIVET)/src/civetweb.c:
	git clone --depth 1 --branch $(CIVET_TAG) $(CIVET_URL) $(CIVET)

clean:
	-$(RM_F) $(OBJS) $(TARGET)

distclean: clean
	-$(RM_RF) $(CIVET)
