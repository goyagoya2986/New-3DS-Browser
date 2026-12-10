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
LIBS     := -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lctru -lm

.PHONY: all clean

all: $(TARGET).3dsx

$(TARGET).elf: $(OBJ)
	$(CC) $(LDFLAGS) $(OBJ) $(LIBS) -o $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJ) $(TARGET).elf $(TARGET).3dsx
