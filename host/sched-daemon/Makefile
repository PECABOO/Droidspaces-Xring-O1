# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Makefile for u2604-schedd (host x86_64 test build, ASan/UBSan build, and
# Android aarch64 NDK r27c build).

PREFIX_MAP := -ffile-prefix-map=$(CURDIR)=. -fmacro-prefix-map=$(CURDIR)=.
COMMON_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -D_FORTIFY_SOURCE=2 $(PREFIX_MAP)
ASAN_CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer $(PREFIX_MAP)

HOST_CC ?= gcc
NDK_HOME ?= $(HOME)/opt/android/android-ndk-r27c
ANDROID_CC ?= $(NDK_HOME)/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android35-clang
ANDROID_STRIP ?= $(NDK_HOME)/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip

SRC := u2604-schedd.c

.PHONY: all host asan android clean

all: host asan

host: u2604-schedd

u2604-schedd: $(SRC)
	$(HOST_CC) $(COMMON_CFLAGS) -o $@ $<

asan: u2604-schedd-asan

u2604-schedd-asan: $(SRC)
	$(HOST_CC) $(ASAN_CFLAGS) -o $@ $<

android: u2604-schedd-aarch64

u2604-schedd-aarch64: $(SRC)
	$(ANDROID_CC) $(COMMON_CFLAGS) -fPIE -pie -o $@ $<
	$(ANDROID_STRIP) --strip-unneeded $@

clean:
	rm -f u2604-schedd u2604-schedd-asan u2604-schedd-aarch64
