ifeq ($(strip $(DEVKITARM)),)
$(error "DEVKITARM is not set")
endif

include $(DEVKITARM)/3ds_rules

TARGET   := browser
SRC      := $(wildcard source/*.c) \
            $(wildcard libwebp/src/dec/*.c) \
            $(wildcard libwebp/src/dsp/*.c) \
            $(wildcard libwebp/src/utils/*.c)
OBJ      := $(SRC:.c=.o)

PORTLIBS_3DS := $(DEVKITPRO)/portlibs/3ds
CTRULIB      := $(DEVKITPRO)/libctru

ARCH     := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS   := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) \
            -D__3DS__ -Ilibwebp -Ilibwebp/src -I$(PORTLIBS_3DS)/include -I$(CTRULIB)/include
LDFLAGS  := -specs=3dsx.specs -g $(ARCH) \
            -L$(PORTLIBS_3DS)/lib -L$(CTRULIB)/lib
LIBS    := -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lctru -lm -lwebp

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
	bannertool makebanner -i $(APP_ICON) -a "$(APP_AUTHOR)" -t "$(APP_TITLE)" -o banner.bnr
	bannertool makesmdh -s "$(APP_TITLE)" -l "$(APP_TITLE)" -p "$(APP_AUTHOR)" -i $(APP_ICON) -o icon.icn
	makerom -f cia -o $(TARGET).cia -elf $(TARGET).elf -rsf app.rsf -banner banner.bnr -icon icon.icn -target t
	rm -f banner.bnr icon.icn
clean:
	rm -f $(OBJ) $(TARGET).elf $(TARGET).3dsx
