# Host build and tests (Linux). The device build is ios/Makefile.
CC ?= gcc
CRYPTO ?= /usr/lib/x86_64-linux-gnu/libcrypto.so.3
SSL ?= /usr/lib/x86_64-linux-gnu/libssl.so.3
CFLAGS = -std=c99 -D_GNU_SOURCE -DTGL_OPENSSL_MIN -Wall -Wextra -Werror -g -O1 -Icore -Itoolchain/opus-host/include -Itoolchain/webp-host/include -Itoolchain/vpx-host/include -isystem toolchain/ffmpeg-av-host/include -fsanitize=address,undefined -fno-sanitize-recover=undefined
LIBS = toolchain/opus-host/lib/libopus.a toolchain/webp-host/lib/libwebpdecoder.a toolchain/vpx-host/lib/libvpx.a toolchain/ffmpeg-av-host/lib/libavcodec.a toolchain/ffmpeg-av-host/lib/libavutil.a $(SSL) $(CRYPTO) -lz -lm -lpthread
CORE = $(wildcard core/*.c)
HDR = $(wildcard core/*.h) $(wildcard core/*.inc)
T = crypto tl schema session client cache chats media book voice wakebudget mp4 webp emoji plural call callsig callmgr stun srtp dtls ice callnet resample rtcp jitter callaudio video callseen layout stickers wallpaper model swdec callpeer gif seen h264rtp heic files vwriter typing more groups fmt album diskuse tone reactn sched markup poll threads gifs e2e e2eui
# The core once, for every program below (the same flags, sanitizers included)
build/obj/%.o: core/%.c $(HDR)
	@mkdir -p build/obj
	$(CC) $(CFLAGS) -c -o $@ $<
build/libcore.a: $(CORE:core/%.c=build/obj/%.o)
	@rm -f $@
	ar rcs $@ $^
.DEFAULT_GOAL = all
all: build/tgl_probe build/tgl_login build/tgl_voice_tool
build/tgl_probe: host/tgl_probe.c build/libcore.a $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< build/libcore.a $(LIBS)
build/tgl_login: host/tgl_login.c build/libcore.a $(HDR) host/rich_cmds.h host/bot_cmds.h
build/tgl_login: host/tgl_login.c build/libcore.a $(HDR) host/rich_cmds.h host/poll_cmds.h host/thread_cmds.h host/gif_cmds.h host/e2e_cmds.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< build/libcore.a $(LIBS)
build/tgl_voice_tool: host/tgl_voice_tool.c build/libcore.a $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< build/libcore.a $(LIBS)
build/test_%: tests/test_%.c build/libcore.a $(HDR) $(wildcard tests/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< build/libcore.a $(LIBS)
test: $(T:%=build/test_%) build/tgl_probe build/tgl_login
	@for t in $(T); do echo "== $$t"; ./build/test_$$t || exit 1; done
	./build/test_plural --masks | python3 ios/tools/lint_strings.py --check-masks
	python3 tests/test_handshake.py
	python3 tests/test_chats.py || exit 1
	python3 tests/test_once.py || exit 1
	python3 tests/test_groups.py || exit 1
	python3 tests/test_bots.py || exit 1
	python3 tests/test_rich.py || exit 1
	python3 tests/test_reactn.py || exit 1
	python3 tests/test_sched.py || exit 1
	python3 tests/test_polls.py || exit 1
	python3 tests/test_threads.py || exit 1
	python3 tests/test_gifs.py || exit 1
	python3 tests/test_e2e.py || exit 1
	@if [ -f tests/test_login.py ]; then python3 tests/test_login.py || exit 1; fi
probe: build/tgl_probe
	./build/tgl_probe --test
clean:
	rm -rf build
.PHONY: all test probe clean
# CPU figures of the voice path (optimised, no sanitizer): build/tgl_audio_bench
build/tgl_audio_bench: host/tgl_audio_bench.c core/tgl_resample.c core/tgl_resample.h
	@mkdir -p build
	$(CC) -std=c99 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -Icore -Itoolchain/opus-host/include -o $@ host/tgl_audio_bench.c core/tgl_resample.c toolchain/opus-host/lib/libopus.a -lm
build/tgl_video_bench: host/tgl_video_bench.c
	@mkdir -p build
	$(CC) -std=c99 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -Itoolchain/vpx-hostbench/include -o $@ host/tgl_video_bench.c toolchain/vpx-hostbench/lib/libvpx.a -lm
bench: build/tgl_audio_bench build/tgl_video_bench
	./build/tgl_audio_bench
	./build/tgl_video_bench
.PHONY: bench
