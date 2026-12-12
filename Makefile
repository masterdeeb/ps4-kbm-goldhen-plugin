# GoldHEN Plugin Makefile (OpenOrbis PS4 Toolchain + GoldHEN_Plugins_SDK)
TARGET      := kbm_auto_switcher.prx
ELF_TARGET  := kbm_auto_switcher.elf
OELF_TARGET := kbm_auto_switcher.oelf

TOOLCHAIN   ?= $(OO_PS4_TOOLCHAIN)
GOLDHEN_SDK ?= /tmp/goldhen-sdk

CC          := clang
LD          := ld.lld
FSELF       := $(TOOLCHAIN)/bin/linux/create-fself

CFLAGS      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall \
               -D__USE_KLOG__ -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include \
               -I$(GOLDHEN_SDK)/include

LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x -e _init \
               --eh-frame-hdr -L$(TOOLCHAIN)/lib -L$(GOLDHEN_SDK) \
               -lSceLibcInternal -lkernel -lSceSystemService -lSceSysmodule -lGoldHEN_Hook

all: $(TARGET)

main.o: main.c
	$(CC) $(CFLAGS) -c main.c -o main.o

$(ELF_TARGET): main.o
	$(LD) $(GOLDHEN_SDK)/build/crtprx.o main.o -o $(ELF_TARGET) $(LDFLAGS)

$(TARGET): $(ELF_TARGET)
	$(FSELF) -in=$(ELF_TARGET) -out=$(OELF_TARGET) --lib=$(TARGET) --paid 0x3800000000000011

clean:
	rm -f main.o $(ELF_TARGET) $(OELF_TARGET) $(TARGET)
