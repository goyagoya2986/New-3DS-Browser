ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

include $(DEVKITARM)/3ds_rules

TARGET  := browser
SOURCES := source
BUILD   := build

SRC     := $(wildcard $(SOURCES)/*.c $(SOURCES)/video/*.c $(SOURCES)/aac/libfaad/*.c)
OBJ     := $(SRC:.c=.o)

PORTLIBS_3DS := $(DEVKITPRO)/portlibs/3ds
CTRULIB      := $(DEVKITPRO)/libctru

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) \
           -D__3DS__ -Isource/aac/include -Ilibwebp -Ilibwebp/src -I$(PORTLIBS_3DS)/include -I$(CTRULIB)/include
LDFLAGS := -specs=3dsx.specs -g $(ARCH) \
           -L$(PORTLIBS_3DS)/lib -L$(CTRULIB)/lib
LIBS    := -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lwebp -lctru -lm

.PHONY: all clean cia

all: $(TARGET).3dsx

$(TARGET).elf: $(OBJ)
	$(CC) $(LDFLAGS) $(OBJ) $(LIBS) -o $@

# 音声デコーダ FAAD2 (GPLv2+) 用の設定
$(SOURCES)/aac/libfaad/%.o: CFLAGS += -I$(SOURCES)/aac/libfaad -DHAVE_INTTYPES_H=1 -DHAVE_STRING_H=1 -DHAVE_STRINGS_H=1 \
    -DHAVE_MEMCPY=1 -DHAVE_SYS_TYPES_H=1 -DHAVE_SYS_STAT_H=1 -DHAVE_LRINTF=1 -DPACKAGE_VERSION=\"2.11\" -w

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

APP_TITLE   := 3DS Browser
APP_AUTHOR  := ごーや
APP_ICON    := icon.png
APP_BANNER  := banner_src.png

cia: $(TARGET).elf
	python3 -c 'import wave, math, struct; from PIL import Image; icon = Image.open("$(APP_ICON)").convert("RGBA"); icon.resize((48, 48), Image.Resampling.LANCZOS).save("icon_48.png"); img = Image.new("RGBA", (256, 128), (30, 35, 45, 255)); big = Image.open("$(APP_BANNER)").convert("RGBA").resize((120, 120), Image.Resampling.LANCZOS); img.paste(big, (68, 4), big); img.save("banner.png"); w = wave.open("chime.wav", "wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(22050); frames = b"".join(struct.pack("<h", int(12000 * math.exp(-5 * (i/22050)) * math.sin(2 * math.pi * (880 if i < 2205 else 1318.5) * (i/22050)))) for i in range(6615)); w.writeframes(frames); w.close()'
	bannertool makebanner -i banner.png -a chime.wav -o banner.bnr
	bannertool makesmdh -s "$(APP_TITLE)" -l "$(APP_TITLE)" -p "$(APP_AUTHOR)" -i icon_48.png -o icon.icn
	makerom -f cia -o $(TARGET).cia -elf $(TARGET).elf -rsf app.rsf -banner banner.bnr -icon icon.icn
	rm -f icon_48.png banner.png chime.wav banner.bnr icon.icn

clean:
	rm -f $(OBJ) $(TARGET).elf $(TARGET).3dsx $(TARGET).cia
