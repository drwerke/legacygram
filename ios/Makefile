# Build of Legacygram for iOS 6 (armv7 + armv7s) from Linux: Theos toolchain, iPhoneOS 9.3 SDK, OpenSSL 3.5 LTS.
# First time: tools/setup_toolchain.sh (then tools/build_opus.sh, build_webp.sh, build_vpx.sh, build_ffmpeg.sh)
#
#   make            -> build/Legacygram.app (fat armv7+armv7s binary, fake-signed with ldid)
#   make ipa        -> build/Legacygram.ipa
#   make check      -> checks toolchain, SDK and OpenSSL
#   make plists     -> checks Info.plist and entitlements.plist (python3 plistlib) and runs `lint`
#   make lint       -> checks every *.lproj against en (keys, placeholders, plural forms, CFBundleLocalizations); see docs/TRANSLATING.md
#   make newlang CODE=de -> creates TGLApp/de.lproj with every key of English as a comment and an empty value
# The bundle is rebuilt from scratch on every `make app`: a removed resource does not stay in the .app.
#   make release    -> NEUTRAL package without any api_id/api_hash: a clean build in build-release/ (never touches build/), compiled
#                      with -DTGL_NO_EMBEDDED_KEYS so TGLSecrets.h is not even included, then verified by tools/check_release.py
#                      (marker test: fails if the embedded-keys path was compiled). Output: build-release/Legacygram-$(VERSION).ipa
#                      The user enters their own pair on first launch. `make ipa` stays the PERSONAL build (uses TGLSecrets.h if present).
#   make clean
#
# Variables (from the command line or the environment):
#   SDK                  path of the SDK (default: toolchain/iPhoneOS9.3.sdk)
#   TOOLCHAIN_PREFIX     prefix of clang, ld, lipo, ldid
#   OPENSSL_DIR          contains include/openssl/ and lib/libcrypto.a (OpenSSL 3.5 for iOS, tools/build_openssl.sh; fat armv7+armv7s;
#                        or OPENSSL_LIB_armv7 / OPENSSL_LIB_armv7s for two separate libraries)
#   CLANG LIPO LDID PYTHON  tools
# Do NOT define TGL_OPENSSL_MIN: the device build needs the real OpenSSL headers.

TC := $(abspath $(CURDIR)/../toolchain)
SDK ?= $(TC)/iPhoneOS9.3.sdk
TOOLCHAIN_PREFIX ?= $(TC)/linux/iphone/bin/
OPENSSL_DIR ?= $(TC)/openssl35
# Prefix of the per-arch static libopus (tools/build_opus.sh): $(OPUS_DIR)-armv7, $(OPUS_DIR)-armv7s.
OPUS_DIR ?= $(TC)/opus
# Same for the WebP decoder (tools/build_webp.sh): $(WEBP_DIR)-armv7, $(WEBP_DIR)-armv7s.
WEBP_DIR ?= $(TC)/webp
# libvpx, VP8 only (tools/build_vpx.sh): $(VPX_DIR)-armv7, $(VPX_DIR)-armv7s.
VPX_DIR ?= $(TC)/vpx
# libavcodec and libavutil, H.264 and HEVC decoders only (tools/build_ffmpeg.sh): $(FFMPEG_DIR)-armv7, $(FFMPEG_DIR)-armv7s.
FFMPEG_DIR ?= $(TC)/ffmpeg-av
CLANG ?= $(TOOLCHAIN_PREFIX)clang
LIPO ?= $(TOOLCHAIN_PREFIX)lipo
LD_NAME ?= $(TOOLCHAIN_PREFIX)ld
LDID ?= $(TOOLCHAIN_PREFIX)ldid
PYTHON ?= python3
ARCHS ?= armv7 armv7s
MINVER := 6.0
VERSION := 0.5.0

APP_NAME := Legacygram
SRC_DIR := TGLApp
RES_DIR := Resources
SCHEMA := ../schema/api.tl
CORE_DIR := ../core
OUT ?= build
# The identifier inside the signature must be the bundle id: ldid would use the file name ("Legacygram").
BUNDLE_ID := org.legacygram.app
EXTRA_DEFS ?=
# Only the public package is stripped: debug symbols carry the absolute paths (and so the user name) of the build machine.
STRIP ?= $(TOOLCHAIN_PREFIX)strip
STRIP_BIN ?=
APP_DIR := $(OUT)/$(APP_NAME).app
IPA := $(OUT)/$(APP_NAME).ipa
FAT := $(OUT)/$(APP_NAME).bin

CORE_SRC := $(wildcard $(CORE_DIR)/*.c)
APP_SRC := $(wildcard $(SRC_DIR)/*.m)
FRAMEWORKS := -framework UIKit -framework Foundation -framework Security -framework CoreGraphics -framework CoreText -framework QuartzCore -framework ImageIO -framework AddressBook -framework CFNetwork -framework SystemConfiguration -framework AudioToolbox -framework AVFoundation -framework CoreMedia -framework AssetsLibrary -framework CoreVideo -framework OpenGLES -framework QuickLook -framework MobileCoreServices
LD_PATH := $(shell command -v $(LD_NAME) 2>/dev/null)
OPENSSL_LIB ?= $(OPENSSL_DIR)/lib/libcrypto.a
$(foreach a,$(ARCHS),$(eval OPENSSL_LIB_$(a) ?= $(OPENSSL_LIB)))
# libssl.a (DTLS for calls) sits next to each libcrypto.a unless OPENSSL_SSL_LIB_<arch> says otherwise; it links BEFORE libcrypto
$(foreach a,$(ARCHS),$(eval OPENSSL_SSL_LIB_$(a) ?= $(dir $(OPENSSL_LIB_$(a)))libssl.a))

ARCH_FLAGS = -target $(1)-apple-ios$(MINVER) -arch $(1) -isysroot $(SDK) -miphoneos-version-min=$(MINVER)
# The SDK is newer than the target: using an API later than iOS 6 must be an error.
AVAIL := -Werror=unguarded-availability -Werror=implicit-function-declaration
# clang 11 can swap a store and a load of the same [base, index] address in its last scheduling pass for armv7 (seen in OpenSSL 3.5,
# crash on a 3GS): that pass and the analysis behind it stay off.
NOSWAP := -mllvm -enable-aa-sched-mi=false -mllvm -post-RA-scheduler=false
CFLAGS_C = $(AVAIL) $(NOSWAP) -std=c99 -O2 -g -Wall -Wextra -Wno-unused-parameter -I$(CORE_DIR) -I$(OPENSSL_DIR)/include
CFLAGS_M = $(EXTRA_DEFS) $(AVAIL) $(NOSWAP) -x objective-c -std=gnu99 -O2 -g -Wall -Wextra -Wno-unused-parameter -fobjc-arc \
           -I$(CORE_DIR) -I$(SRC_DIR) -I$(OPENSSL_DIR)/include

# --- checks (skipped for clean/help/plists/lint and for `make -n`) ---------------------------------
DRY := $(findstring n,$(firstword -$(MAKEFLAGS)))
NOCHECK_GOALS := clean help plists lint newlang
NEEDS_TOOLCHAIN := $(filter-out $(NOCHECK_GOALS),$(if $(MAKECMDGOALS),$(MAKECMDGOALS),all))
ifneq ($(NEEDS_TOOLCHAIN),)
ifeq ($(DRY),)
  ifeq ($(shell command -v $(CLANG) 2>/dev/null),)
    $(error clang not found ($(CLANG)). Run tools/setup_toolchain.sh or pass CLANG=/path/to/clang)
  endif
  ifeq ($(LD_PATH),)
    $(error linker '$(LD_NAME)' not found in PATH: run tools/setup_toolchain.sh)
  endif
  ifeq ($(shell command -v $(LIPO) 2>/dev/null),)
    $(error '$(LIPO)' not found: cctools-port is needed (TOOLCHAIN_PREFIX=...))
  endif
  ifeq ($(shell command -v $(LDID) 2>/dev/null),)
    $(error ldid not found: needed for the fake signature (LDID=/path/to/ldid))
  endif
  ifeq ($(wildcard $(SDK)/System/Library/Frameworks/UIKit.framework),)
    $(error iPhoneOS SDK not found in '$(SDK)': run tools/setup_toolchain.sh or pass SDK=...)
  endif
  ifeq ($(wildcard $(OPENSSL_DIR)/include/openssl/evp.h),)
    $(error OpenSSL headers not found in '$(OPENSSL_DIR)/include': run tools/build_openssl.sh or pass OPENSSL_DIR=...)
  endif
  $(foreach a,$(ARCHS),$(if $(wildcard $(OPUS_DIR)-$(a)/lib/libopus.a),,$(error libopus.a for $(a) not found: run tools/build_opus.sh)))
  $(foreach a,$(ARCHS),$(if $(wildcard $(VPX_DIR)-$(a)/lib/libvpx.a),,$(error libvpx.a for $(a) not found: run tools/build_vpx.sh)))
  $(foreach a,$(ARCHS),$(if $(wildcard $(FFMPEG_DIR)-$(a)/lib/libavcodec.a),,$(error libavcodec.a for $(a) not found: run tools/build_ffmpeg.sh)))
  $(foreach a,$(ARCHS),$(if $(wildcard $(WEBP_DIR)-$(a)/lib/libwebpdecoder.a),,$(error libwebpdecoder.a for $(a) not found: run tools/build_webp.sh)))
  $(foreach a,$(ARCHS),$(if $(wildcard $(OPENSSL_LIB_$(a))),,$(error libcrypto.a for $(a) not found: '$(OPENSSL_LIB_$(a))')))
  $(foreach a,$(ARCHS),$(if $(wildcard $(OPENSSL_SSL_LIB_$(a))),,$(error libssl.a for $(a) not found: '$(OPENSSL_SSL_LIB_$(a))' (tools/build_openssl.sh builds it))))
endif
endif

.PHONY: all app ipa release check plists lint newlang clean help
all: app

help:
	@sed -n '2,18p' Makefile

check:
	@echo "SDK=$(SDK)"; echo "linker=$(LD_PATH)"; echo "OpenSSL=$(OPENSSL_DIR)"; echo "archs=$(ARCHS)"; echo "checks passed"

lint:
	@$(PYTHON) tools/lint_strings.py $(SRC_DIR)

newlang:
	@test -n "$(CODE)" || { echo 'usage: make newlang CODE=de'; exit 1; }
	@$(PYTHON) tools/new_language.py $(CODE) $(SRC_DIR)

plists: lint
	@$(PYTHON) -c "import plistlib,sys; [plistlib.load(open(f,'rb')) for f in sys.argv[1:]]; print('plist ok')" \
	  $(SRC_DIR)/Info.plist $(SRC_DIR)/entitlements.plist

# --- per-architecture compilation -------------------------------------------------------------------------
# No -fobjc-arc at link time: it would look for libarclite, which is only needed under iOS 6.
define ARCH_template
$(OUT)/$(1)/core/%.o: $(CORE_DIR)/%.c $(wildcard $(CORE_DIR)/*.h) $(wildcard $(CORE_DIR)/*.inc) $(OPENSSL_DIR)/include/openssl/opensslv.h
	@mkdir -p $$(@D)
	$(CLANG) $(call ARCH_FLAGS,$(1)) $(CFLAGS_C) -I$(OPUS_DIR)-$(1)/include -I$(WEBP_DIR)-$(1)/include -I$(VPX_DIR)-$(1)/include -isystem $(FFMPEG_DIR)-$(1)/include -c $$< -o $$@
$(OUT)/$(1)/app/%.o: $(SRC_DIR)/%.m $(wildcard $(SRC_DIR)/*.h) $(wildcard $(CORE_DIR)/*.h) $(wildcard $(CORE_DIR)/*.inc) $(OPENSSL_DIR)/include/openssl/opensslv.h
	@mkdir -p $$(@D)
	$(CLANG) $(call ARCH_FLAGS,$(1)) $(CFLAGS_M) -c $$< -o $$@
$(OUT)/$(1)/$(APP_NAME): $(patsubst $(CORE_DIR)/%.c,$(OUT)/$(1)/core/%.o,$(CORE_SRC)) \
                         $(patsubst $(SRC_DIR)/%.m,$(OUT)/$(1)/app/%.o,$(APP_SRC))
	$(CLANG) $(call ARCH_FLAGS,$(1)) -Wl,-dead_strip -fuse-ld=$(LD_PATH) -o $$@ $$^ $(OPENSSL_SSL_LIB_$(1)) $(OPENSSL_LIB_$(1)) $(OPUS_DIR)-$(1)/lib/libopus.a $(WEBP_DIR)-$(1)/lib/libwebpdecoder.a $(VPX_DIR)-$(1)/lib/libvpx.a $(FFMPEG_DIR)-$(1)/lib/libavcodec.a $(FFMPEG_DIR)-$(1)/lib/libavutil.a -lz $(FRAMEWORKS) 2>$$@.log; \
	  rc=$$$$?; grep -vE 'built for iOS Simulator|iOS 6.0.0 is deprecated' $$@.log >&2; exit $$$$rc
endef
$(foreach a,$(ARCHS),$(eval $(call ARCH_template,$(a))))

# --- bundle --------------------------------------------------------------------------------------------------
# `app` is phony: the bundle is always reassembled from scratch (lipo + copies + ldid are instant), so a file
# removed from Resources/ or *.lproj does not stay in the .app. Only compilation has real dependencies.
$(FAT): $(foreach a,$(ARCHS),$(OUT)/$(a)/$(APP_NAME))
	$(LIPO) -create -output $@ $^
	$(if $(STRIP_BIN),$(STRIP_BIN) -S -x $@)
	$(if $(STRIP_BIN),$(PYTHON) tools/neutral_paths.py $@)

app: $(FAT) $(SRC_DIR)/Info.plist $(SRC_DIR)/entitlements.plist
	@test -f $(SCHEMA) || { echo "missing $(SCHEMA)"; exit 1; }
	rm -rf $(APP_DIR)
	mkdir -p $(APP_DIR)
	cp $(FAT) $(APP_DIR)/$(APP_NAME)
	cp $(SRC_DIR)/Info.plist $(APP_DIR)/Info.plist
	cp $(SCHEMA) $(APP_DIR)/api.tl
	@for f in $(RES_DIR)/*.png $(RES_DIR)/*.wav; do if [ -f "$$f" ]; then cp "$$f" $(APP_DIR)/; fi; done   # ring.wav: the incoming call tone
	@for f in $(RES_DIR)/emoji/*.png; do if [ -f "$$f" ]; then cp "$$f" $(APP_DIR)/; fi; done   # emoji atlases (flat: TGLEmojiText looks them up by name)
	@for d in $(RES_DIR)/*.lproj $(SRC_DIR)/*.lproj; do \
	   if [ -d "$$d" ]; then mkdir -p "$(APP_DIR)/$$(basename $$d)" && cp -R "$$d/." "$(APP_DIR)/$$(basename $$d)/"; fi; done
	$(LDID) -S$(SRC_DIR)/entitlements.plist -I$(BUNDLE_ID) $(APP_DIR)/$(APP_NAME)

ipa: app
	rm -rf $(OUT)/Payload $(IPA)
	mkdir -p $(OUT)/Payload
	cp -R $(APP_DIR) $(OUT)/Payload/
	cd $(OUT) && zip -qry $(APP_NAME).ipa Payload
	@echo "created $(IPA)"

# Neutral release. A separate output directory, wiped first, so that no object of a personal build (which may contain the
# embedded pair) can be linked in; build/ is left alone. Sequential on purpose (no -j). The check looks for build markers only:
# it never reads, prints or searches for the credentials themselves.
RELEASE_OUT := build-release
release: plists
	@$(PYTHON) -c "import plistlib,sys; d=plistlib.load(open(sys.argv[1],'rb')); v='$(VERSION)'; sys.exit(0 if d['CFBundleShortVersionString']==v and d['CFBundleVersion']==v else 'Info.plist version is not '+v)" $(SRC_DIR)/Info.plist
	rm -rf $(RELEASE_OUT)
	$(MAKE) OUT=$(RELEASE_OUT) EXTRA_DEFS=-DTGL_NO_EMBEDDED_KEYS STRIP_BIN=$(STRIP) ipa
	$(PYTHON) tools/check_release.py $(RELEASE_OUT)/$(APP_NAME).app/$(APP_NAME) $(RELEASE_OUT)/$(APP_NAME).ipa
	cp $(RELEASE_OUT)/$(APP_NAME).ipa $(RELEASE_OUT)/$(APP_NAME)-$(VERSION).ipa
	@echo "created $(RELEASE_OUT)/$(APP_NAME)-$(VERSION).ipa"
	@echo "NEUTRAL package: no api_id/api_hash embedded (checked with the markers). Each user enters their own at first launch."

clean:
	rm -rf $(OUT)
