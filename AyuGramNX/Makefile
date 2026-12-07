#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET      := Telegram-3DS
BUILD       := build
SOURCES     := source source/calls source/app source/ui source/mtproto source/platform vendor/Universal-Core
INCLUDES    := include vendor/opus/include vendor/Universal-Core vendor/stb_image vendor/libwebp/src vendor/thorvg/inc vendor/speexdsp/include cmake/speexdsp-minimal
ROMFS       := romfs
WEBP_SOURCE := vendor/libwebp
WEBP_BUILD  := $(TOPDIR)/$(BUILD)/libwebp
WEBP_LIB    := $(WEBP_BUILD)/libwebpdecoder.a
THORVG_SOURCE := vendor/thorvg
THORVG_BUILD  := $(TOPDIR)/$(BUILD)/thorvg
THORVG_LIB    := $(THORVG_BUILD)/libthorvg-minimal.a
SPEEX_BUILD := $(TOPDIR)/$(BUILD)/speex-echo
SPEEX_LIB := $(SPEEX_BUILD)/libspeex-echo.a
OPUS_SOURCE := vendor/opus
OPUS_BUILD := $(TOPDIR)/$(BUILD)/opus-fixed
OPUS_LIB := $(OPUS_BUILD)/.libs/libopus.a
FONT_FACES   := assets/NotoSans-Regular.ttf assets/NotoEmoji-3DS.ttf
FONT_SOURCES := $(FONT_FACES) include/tg3ds/ui/emoji_support.hpp
FONT_GLYPHS := $(BUILD)/telegram-ui.glyphs
ROMFS_FONT  := $(ROMFS)/telegram-ui.bcfnt
ROMFS_READING_FONTS := $(ROMFS)/telegram-ui-11.bcfnt
ROMFS_RICH_FONTS := $(ROMFS)/telegram-bold.bcfnt $(ROMFS)/telegram-italic.bcfnt $(ROMFS)/telegram-bold-italic.bcfnt $(ROMFS)/telegram-mono.bcfnt
COLOR_EMOJI_ATLASES := assets/emoji-color-atlas-0.rgba8 assets/emoji-color-atlas-1.rgba8
COLOR_EMOJI_MANIFEST := assets/emoji-color-atlas.meta
COLOR_EMOJI_VERIFY := $(BUILD)/emoji-color-atlas.verified
ROMFS_COLOR_EMOJI_ATLASES := $(ROMFS)/emoji-color-atlas-0.rgba8 $(ROMFS)/emoji-color-atlas-1.rgba8
TWEMOJI_PACK := assets/twemoji-17.pack
TWEMOJI_MANIFEST := assets/twemoji-17.meta
TWEMOJI_CATALOG := include/tg3ds/ui/twemoji_catalog.hpp
TWEMOJI_VERIFY := $(BUILD)/twemoji-17.verified
ROMFS_TWEMOJI_PACK := $(ROMFS)/twemoji-17.pack
ROMFS_APPLE_EMOJI_PACK := $(ROMFS)/emoji-apple.pack
APP_TITLE   := AAhead Unofficial Telegram
APP_DESCRIPTION := Unofficial Telegram client for Nintendo 3DS
APP_AUTHOR  := AAhead
EXTRA_DEFS  ?=

ARCH        := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS      := -g -Wall -Wextra -Werror=return-type -O2 -mword-relocations \
               -ffunction-sections $(ARCH)
CFLAGS      += $(INCLUDE) -D__3DS__ -D_GNU_SOURCE=1 -DTVG_STATIC $(EXTRA_DEFS)
CFLAGS      += -I$(PORTLIBS)/include/opus
CXXFLAGS    := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++17
ASFLAGS     := -g $(ARCH)
LDFLAGS     := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
LIBS        := $(THORVG_LIB) $(WEBP_LIB) $(SPEEX_LIB) -lcurl -lz -lopusfile $(OPUS_LIB) -lmpg123 -lvorbisidec -logg -lmbedtls -lmbedx509 -lmbedcrypto -lcitro2d -lcitro3d -lctru -lm
LIBDIRS     := $(PORTLIBS) $(CTRULIB)

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT := $(CURDIR)/$(TARGET)
export TOPDIR := $(CURDIR)
export VPATH := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

ifeq ($(strip $(CPPFILES)),)
export LD := $(CC)
else
export LD := $(CXX)
endif

export OFILES := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                  -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export _3DSXDEPS := $(if $(NO_SMDH),,$(OUTPUT).smdh)
export _3DSXFLAGS += --smdh=$(CURDIR)/$(TARGET).smdh
ifneq ($(ROMFS),)
export _3DSXFLAGS += --romfs=$(CURDIR)/$(ROMFS)
endif
export APP_TITLE APP_DESCRIPTION APP_AUTHOR

.PHONY: all clean $(BUILD)

all: $(BUILD)

$(BUILD): $(ROMFS_FONT) $(ROMFS_READING_FONTS) $(ROMFS_RICH_FONTS) $(ROMFS_COLOR_EMOJI_ATLASES) $(ROMFS_TWEMOJI_PACK) $(ROMFS_APPLE_EMOJI_PACK) $(WEBP_LIB) $(THORVG_LIB) $(SPEEX_LIB) $(OPUS_LIB)
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

$(ROMFS_FONT): $(FONT_SOURCES) tools/make_font_whitelist.py tools/verify_bcfnt_emoji.py
	@[ -d $(BUILD) ] || mkdir -p $(BUILD)
	@[ -d $(ROMFS) ] || mkdir -p $(ROMFS)
	@python3 tools/make_font_whitelist.py > $(FONT_GLYPHS)
	@mkbcfnt -s 18 -w $(FONT_GLYPHS) -o $@ $(FONT_FACES)
	@python3 tools/verify_bcfnt_emoji.py $@ include/tg3ds/ui/emoji_support.hpp

$(ROMFS)/telegram-bold.bcfnt: assets/Telegram3DS-Bold.ttf
$(ROMFS)/telegram-italic.bcfnt: assets/Telegram3DS-Italic.ttf
$(ROMFS)/telegram-bold-italic.bcfnt: assets/Telegram3DS-BoldItalic.ttf
$(ROMFS)/telegram-mono.bcfnt: assets/Telegram3DS-Mono.ttf
$(ROMFS_RICH_FONTS): tools/make_font_whitelist.py
	@mkdir -p $(BUILD) $(ROMFS)
	@python3 tools/make_font_whitelist.py > $(BUILD)/$(notdir $@).glyphs
	@mkbcfnt -s 18 -w $(BUILD)/$(notdir $@).glyphs -o $@ $(filter %.ttf,$^)

$(ROMFS)/telegram-ui-%.bcfnt: $(FONT_SOURCES) tools/make_font_whitelist.py
	@[ -d $(BUILD) ] || mkdir -p $(BUILD)
	@[ -d $(ROMFS) ] || mkdir -p $(ROMFS)
	@python3 tools/make_font_whitelist.py > $(BUILD)/telegram-ui-$*.glyphs
	@mkbcfnt -s $* -w $(BUILD)/telegram-ui-$*.glyphs -o $@ $(FONT_FACES)

$(COLOR_EMOJI_VERIFY): $(COLOR_EMOJI_ATLASES) $(COLOR_EMOJI_MANIFEST) include/tg3ds/ui/emoji_support.hpp include/tg3ds/ui/emoji_sequence_support.hpp tools/verify_color_emoji_atlas.py
	@[ -d $(BUILD) ] || mkdir -p $(BUILD)
	@python3 tools/verify_color_emoji_atlas.py $(COLOR_EMOJI_MANIFEST) \
		include/tg3ds/ui/emoji_support.hpp \
		include/tg3ds/ui/emoji_sequence_support.hpp $(COLOR_EMOJI_ATLASES)
	@touch $@

$(ROMFS)/emoji-color-atlas-%.rgba8: assets/emoji-color-atlas-%.rgba8 $(COLOR_EMOJI_VERIFY)
	@[ -d $(ROMFS) ] || mkdir -p $(ROMFS)
	@test "$$(wc -c < $< | tr -d ' ')" = "1048576"
	@cp $< $@

$(TWEMOJI_VERIFY): $(TWEMOJI_PACK) $(TWEMOJI_MANIFEST) $(TWEMOJI_CATALOG) tools/verify_twemoji_pack.py tools/build_emoji_categories.py assets/unicode/emoji-test-17.0.txt include/tg3ds/ui/emoji_categories.hpp
	@[ -d $(BUILD) ] || mkdir -p $(BUILD)
	@python3 tools/verify_twemoji_pack.py $(TWEMOJI_MANIFEST) \
		$(TWEMOJI_CATALOG) $(TWEMOJI_PACK)
	@python3 tools/build_emoji_categories.py --check
	@touch $@

$(ROMFS_TWEMOJI_PACK): $(TWEMOJI_PACK) $(TWEMOJI_VERIFY)
	@[ -d $(ROMFS) ] || mkdir -p $(ROMFS)
	@cp $< $@

$(ROMFS_APPLE_EMOJI_PACK): assets/emoji-apple.pack assets/emoji-apple.meta.json tools/verify_apple_emoji_pack.py $(TWEMOJI_VERIFY)
	@python3 tools/verify_apple_emoji_pack.py
	@[ -d $(ROMFS) ] || mkdir -p $(ROMFS)
	@cp $< $@

# Telegram's normal static stickers are WebP.  devkitPro's 3DS portlibs do
# not ship a WebP package, so build only the official decoder target from the
# pinned upstream source.  No encoder, tools, threads, or SIMD backend enters
# the 3DS binary.
$(WEBP_LIB): $(TOPDIR)/$(WEBP_SOURCE)/CMakeLists.txt
	@cmake -S "$(TOPDIR)/$(WEBP_SOURCE)" -B "$(WEBP_BUILD)" \
		-DCMAKE_SYSTEM_NAME=Generic \
		-DCMAKE_C_COMPILER="$(DEVKITARM)/bin/arm-none-eabi-gcc" \
		-DCMAKE_AR="$(DEVKITARM)/bin/arm-none-eabi-ar" \
		-DCMAKE_RANLIB="$(DEVKITARM)/bin/arm-none-eabi-ranlib" \
		-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
		-DCMAKE_C_FLAGS="$(ARCH) -D__3DS__" \
		-DCMAKE_BUILD_TYPE=Release \
		-DBUILD_SHARED_LIBS=OFF \
		-DWEBP_ENABLE_SIMD=OFF \
		-DWEBP_USE_THREAD=OFF \
		-DWEBP_BUILD_ANIM_UTILS=OFF \
		-DWEBP_BUILD_CWEBP=OFF \
		-DWEBP_BUILD_DWEBP=OFF \
		-DWEBP_BUILD_EXTRAS=OFF \
		-DWEBP_BUILD_GIF2WEBP=OFF \
		-DWEBP_BUILD_IMG2WEBP=OFF \
		-DWEBP_BUILD_VWEBP=OFF \
		-DWEBP_BUILD_WEBPINFO=OFF \
		-DWEBP_BUILD_WEBPMUX=OFF \
		-DWEBP_BUILD_LIBWEBPMUX=OFF
	@cmake --build "$(WEBP_BUILD)" --target webpdecoder -j2

# Telegram TGS stickers are gzip-compressed Lottie. Build a deliberately
# narrow ThorVG archive: software rasterizer + Lottie only, without threads,
# SIMD, expressions, file loaders or unrelated image codecs.
$(THORVG_LIB): $(TOPDIR)/cmake/thorvg-minimal/CMakeLists.txt \
               $(TOPDIR)/cmake/thorvg-minimal/config.h \
               $(TOPDIR)/$(THORVG_SOURCE)/inc/thorvg.h
	@cmake -S "$(TOPDIR)/cmake/thorvg-minimal" -B "$(THORVG_BUILD)" \
		-DTHORVG_ROOT="$(TOPDIR)/$(THORVG_SOURCE)" \
		-DCMAKE_SYSTEM_NAME=Generic \
		-DCMAKE_CXX_COMPILER="$(DEVKITARM)/bin/arm-none-eabi-g++" \
		-DCMAKE_AR="$(DEVKITARM)/bin/arm-none-eabi-ar" \
		-DCMAKE_RANLIB="$(DEVKITARM)/bin/arm-none-eabi-ranlib" \
		-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
		-DCMAKE_CXX_FLAGS="$(ARCH) -D__3DS__ -D_GNU_SOURCE=1 -fno-exceptions -fno-rtti" \
		-DCMAKE_BUILD_TYPE=Release
	@cmake --build "$(THORVG_BUILD)" --target thorvg-minimal -j2

$(SPEEX_LIB): $(TOPDIR)/cmake/speexdsp-minimal/CMakeLists.txt $(TOPDIR)/cmake/speexdsp-minimal/speexdsp_config_types.h $(wildcard $(TOPDIR)/vendor/speexdsp/libspeexdsp/*)
	@cmake -S "$(TOPDIR)/cmake/speexdsp-minimal" -B "$(SPEEX_BUILD)" \
		-DCMAKE_SYSTEM_NAME=Generic \
		-DCMAKE_C_COMPILER="$(DEVKITARM)/bin/arm-none-eabi-gcc" \
		-DCMAKE_AR="$(DEVKITARM)/bin/arm-none-eabi-ar" \
		-DCMAKE_RANLIB="$(DEVKITARM)/bin/arm-none-eabi-ranlib" \
		-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
		-DCMAKE_C_FLAGS="$(ARCH) -D__3DS__ -D_GNU_SOURCE=1" \
		-DCMAKE_BUILD_TYPE=Release
	@cmake --build "$(SPEEX_BUILD)" --target speex-echo -j2

# devkitPro's portlibs Opus 1.4 is a floating-point build; the ARM11 VFP makes
# its SILK encoder and stereo decoder several times slower than fixed point.
# Build the same upstream version fixed-point with ARMv5E/ARMv6 inline and
# external assembly. The floating-point API stays available because the
# portlibs opusfile (voice messages) links against it; no NEON or run-time
# CPU detection enters the binary.
$(OPUS_LIB): $(TOPDIR)/$(OPUS_SOURCE)/configure $(TOPDIR)/$(OPUS_SOURCE)/celt/arm/arm2gnu.pl
	@mkdir -p "$(OPUS_BUILD)"
	@cd "$(OPUS_BUILD)" && \
		PATH="$(DEVKITARM)/bin:$$PATH" \
		CC="$(DEVKITARM)/bin/arm-none-eabi-gcc" \
		AR="$(DEVKITARM)/bin/arm-none-eabi-ar" \
		RANLIB="$(DEVKITARM)/bin/arm-none-eabi-ranlib" \
		CFLAGS="$(ARCH) -O3 -mword-relocations -ffunction-sections -fdata-sections" \
		CPPFLAGS="-D_3DS -D__3DS__ -I$(PORTLIBS)/include -I$(CTRULIB)/include" \
		LDFLAGS="-L$(PORTLIBS)/lib -L$(CTRULIB)/lib" \
		LIBS="-lctru" \
		"$(TOPDIR)/$(OPUS_SOURCE)/configure" --host=arm-none-eabi --quiet \
			--disable-shared --enable-static --enable-fixed-point \
			--disable-rtcd --disable-intrinsics --disable-stack-protector \
			--disable-doc --disable-extra-programs >/dev/null
	@PATH="$(DEVKITARM)/bin:$$PATH" $(MAKE) --no-print-directory -C "$(OPUS_BUILD)" libopus.la >/dev/null
	@$(DEVKITARM)/bin/arm-none-eabi-nm "$@" | grep -q " T silk_encode_frame_FIX"
	@$(DEVKITARM)/bin/arm-none-eabi-nm "$@" | grep -q " T celt_pitch_xcorr_edsp"

clean:
	@rm -rf $(BUILD) $(TARGET).3dsx $(TARGET).elf $(TARGET).smdh

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).3dsx: $(OUTPUT).elf $(_3DSXDEPS)
$(OUTPUT).elf: $(OFILES) $(WEBP_LIB) $(THORVG_LIB) $(SPEEX_LIB) $(OPUS_LIB)

-include $(DEPENDS)

endif
