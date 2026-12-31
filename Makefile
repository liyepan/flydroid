# Host build for unpack and runtime checks. SPDX-License-Identifier: Apache-2.0
CC ?= gcc
ROOT := $(abspath .)
XZ := $(ROOT)/third_party/xz-embedded
BZ := $(ROOT)/third_party/bzip2
CFLAGS := -O2 -Wall -I$(ROOT)/native -I$(XZ)/userspace -I$(XZ)/linux/include/linux -I$(XZ)/linux/lib/xz -I$(BZ)
XZSRC := $(XZ)/linux/lib/xz/xz_crc32.c $(XZ)/linux/lib/xz/xz_dec_stream.c $(XZ)/linux/lib/xz/xz_dec_lzma2.c
BZSRC := $(BZ)/bzlib.c $(BZ)/decompress.c $(BZ)/huffman.c $(BZ)/crctable.c $(BZ)/randtable.c $(BZ)/compress_stub.c

.PHONY: all clean test
all: fd_host fd_rt

test: fd_host fd_rt
	$(CC) $(CFLAGS) -o /tmp/test_sandbox tools/test_sandbox.c native/fd_fs.c
	/tmp/test_sandbox
	./fd_rt /tmp/fw/guest/root --untranslate /tmp/fw/guest/root/system/bin/surfaceflinger | grep -qx /system/bin/surfaceflinger
	./fd_rt /data/data/com.flydroid.app/files/guest/root --untranslate /data/user/0/com.flydroid.app/files/guest/root/system/lib64/libxml2.so | grep -qx /system/lib64/libxml2.so
	sh tools/test_linker_section.sh

fd_host: tools/fd_host.c native/fd_archive.c native/fd_erofs.c native/fd_ext4.c native/fd_lz4.c native/fd_boot.c native/fd_apex.c native/fd_fs.c native/fd_props.c native/fd_display.c
	$(CC) $(CFLAGS) -pthread -o $@ tools/fd_host.c native/fd_archive.c native/fd_erofs.c native/fd_ext4.c native/fd_lz4.c native/fd_boot.c native/fd_apex.c native/fd_fs.c native/fd_props.c native/fd_display.c $(XZSRC) $(BZSRC) -lz

fd_rt: native/fd_rt.c native/fd_binder.c native/fd_props.c native/fd_display.c
	$(CC) $(CFLAGS) -pthread -o $@ native/fd_rt.c native/fd_binder.c native/fd_props.c native/fd_display.c

clean:
	rm -f fd_host fd_rt
