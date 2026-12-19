# Host build and tests (Linux). The device build is ios/Makefile.
CC ?= gcc
CRYPTO ?= /usr/lib/x86_64-linux-gnu/libcrypto.so.3
SSL ?= /usr/lib/x86_64-linux-gnu/libssl.so.3
CFLAGS = -std=c99 -D_GNU_SOURCE -DTGL_OPENSSL_MIN -Wall -Wextra -Werror -g -O1 -Icore -Itoolchain/opus-host/include -Itoolchain/webp-host/include -fsanitize=address,undefined -fno-sanitize-recover=undefined
LIBS = toolchain/opus-host/lib/libopus.a toolchain/webp-host/lib/libwebpdecoder.a $(SSL) $(CRYPTO) -lz -lm -lpthread
CORE = $(wildcard core/*.c)
HDR = $(wildcard core/*.h)
T = crypto tl schema session client cache chats media book voice wakebudget mp4 webp emoji plural call callsig callmgr stun srtp dtls ice callnet resample rtcp jitter callaudio callseen
all: build/tgl_probe build/tgl_login build/tgl_voice_tool
build/tgl_probe: host/tgl_probe.c $(CORE) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE) $(LIBS)
build/tgl_login: host/tgl_login.c $(CORE) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE) $(LIBS)
build/tgl_voice_tool: host/tgl_voice_tool.c $(CORE) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE) $(LIBS)
build/test_%: tests/test_%.c $(CORE) $(HDR) $(wildcard tests/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE) $(LIBS)
test: $(T:%=build/test_%) build/tgl_probe build/tgl_login
	@for t in $(T); do echo "== $$t"; ./build/test_$$t || exit 1; done
	./build/test_plural --masks | python3 ios/tools/lint_strings.py --check-masks
	python3 tests/test_handshake.py
	python3 tests/test_chats.py || exit 1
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
bench: build/tgl_audio_bench
	./build/tgl_audio_bench
.PHONY: bench
