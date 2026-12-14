ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

include $(DEVKITARM)/3ds_rules

TARGET  := browser
SOURCES := source
BUILD   := build

SRC     := $(wildcard $(SOURCES)/*.c)
OBJ     := $(SRC:.c=.o)

PORTLIBS_3DS := $(DEVKITPRO)/portlibs/3ds
CTRULIB      := $(DEVKITPRO)/libctru

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) \
           -D__3DS__ -Ilibwebp -Ilibwebp/src -I$(PORTLIBS_3DS)/include -I$(CTRULIB)/include
LDFLAGS := -specs=3dsx.specs -g $(ARCH) \
           -L$(PORTLIBS_3DS)/lib -L$(CTRULIB)/lib
LIBS    := -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lwebp -lctru -lm

.PHONY: all clean cia

all: $(TARGET).3dsx

$(TARGET).elf: $(OBJ)
	$(CC) $(LDFLAGS) $(OBJ) $(LIBS) -o $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

APP_TITLE   := 3DS Browser
APP_AUTHOR  := Homebrew
APP_ICON    := $(DEVKITPRO)/libctru/default_icon.png

cia: $(TARGET).elf
	python3 -c 'import wave; from PIL import Image; img = Image.new("RGBA", (256, 128), (30, 35, 45, 255)); icon = Image.open("$(APP_ICON)").resize((96, 96)); img.paste(icon, (80, 16), icon if icon.mode=="RGBA" else None); img.save("banner.png"); w = wave.open("silent.wav", "wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(22050); w.writeframes(b"\x00\x00" * 2205); w.close()'
	bannertool makebanner -i banner.png -a silent.wav -o banner.bnr
	bannertool makesmdh -s "$(APP_TITLE)" -l "$(APP_TITLE)" -p "$(APP_AUTHOR)" -i $(APP_ICON) -o icon.icn
	makerom -f cia -o $(TARGET).cia -elf $(TARGET).elf -rsf app.rsf -banner banner.bnr -icon icon.icn -target t
	rm -f banner.png silent.wav banner.bnr icon.icn

clean:
	rm -f $(OBJ) $(TARGET).elf $(TARGET).3dsx $(TARGET).cia
