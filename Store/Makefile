# PS4 build (OpenOrbis). Produces homebrew.elf (the Store UI that Store-Loader's eboot.bin starts and
# self-updates) and the installable package (published as Store-R2.pkg). See tools/ps4-build for a Docker toolchain.

TITLE       := Store
VERSION     := 3.00
TITLE_ID    := NPXS39041
CONTENT_ID  := IV0002-NPXS39041_00-STOREUPD00000000

LIBS        := -luser_mem_sys -lc++ -lz -lc -lkernel -lcurl -lpolarssl -lsqlite -lSceLibcInternal \
               -lSceSysmodule -lSceSystemService -lSceUserService -lSceNet -lSceSsl -lSceHttp \
               -lScePad -lorbisPad -lorbisGl -lScePigletv2VSH -lSceVideoOut \
               -lSceBgft -lSceAppInstUtil -lSceCommonDialog -lSceMsgDialog

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
INTDIR      := build-ps4
SRCS        := $(filter-out src/platform_sdl.c,$(wildcard src/*.c))
OBJS        := $(patsubst src/%.c,$(INTDIR)/%.o,$(SRCS))

CFLAGS      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -O2 -g -fno-omit-frame-pointer \
               -Wall -Werror -Wno-unused-function -Wno-int-to-pointer-cast \
               -D__ORBIS__ -D__PS4__ -D_DEFAULT_SOURCE -std=c11 \
               -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include -Iinclude -isystem vendor
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib $(LIBS) $(TOOLCHAIN)/lib/crt1.o

UNAME_S     := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
CC          := /usr/local/opt/llvm/bin/clang
LD          := /usr/local/opt/llvm/bin/ld.lld
CDIR        := macos
else
CC          := clang
LD          := ld.lld
CDIR        := linux
endif

all: $(CONTENT_ID).pkg

# PkgTool names the package after the content ID; publish it as Store-R2.pkg
$(CONTENT_ID).pkg: pkg.gp4 homebrew.elf sce_sys/param.sfo loader
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core pkg_build $< .

# Always recurse so loader source changes reach the pkg
loader:
	$(MAKE) -C ../Store-Loader

homebrew.elf: $(OBJS)
	@# a fresh ID per link, so store.log always tells which build is running
	printf 'const char store_build_id[] = "%s";\n' "$$(date -u +%Y-%m-%dT%H:%M:%SZ)" > $(INTDIR)/build_id.c
	$(CC) $(CFLAGS) -o $(INTDIR)/build_id.o $(INTDIR)/build_id.c
	$(LD) $(OBJS) $(INTDIR)/build_id.o -o $(INTDIR)/store.elf $(LDFLAGS)
	$(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(INTDIR)/store.elf -out=$(INTDIR)/store.oelf --eboot "homebrew.elf" --paid 0x3800000000000011 --authinfo 000000000000000000000000001C004000FF000000000080000000000000000000000000000000000000008000400040000000000000008000000000000000080040FFFF000000F000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000

sce_sys/param.sfo: Makefile
	mkdir -p sce_sys
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_new $@
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 1
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value 32
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value 'gde'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value 0
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)'

$(INTDIR)/%.o: src/%.c $(wildcard include/*.h) | $(INTDIR)
	$(CC) $(CFLAGS) -o $@ $<

# the UI's primary fonts are linked in with .incbin (see src/fonts_embed.c)
$(INTDIR)/fonts_embed.o: $(wildcard assets/fonts/*.ttf)

$(INTDIR):
	mkdir -p $@

clean:
	rm -rf $(INTDIR) homebrew.elf $(CONTENT_ID).pkg sce_sys/param.sfo

.PHONY: all clean loader
