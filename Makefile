#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
# Switch 2 rules: same as libnx's switch_rules, but LIBNX points at libounce,
# __SWITCH2__ is defined, and SWITCH2_CPU holds the Cortex-A78C flags.
include $(DEVKITPRO)/libounce/switch2_rules

#---------------------------------------------------------------------------------
# TARGET is the name of the output
# BUILD is the directory where object files & intermediate files will be placed
# SOURCES is a list of directories containing source code
#
# APP_TITLE / APP_AUTHOR / APP_VERSION are stored in the .nacp file.
# APP_ICON selects the image embedded in the NRO; it can still be overridden
# on the make command line. Otherwise libounce supplies default_icon.jpg.
#---------------------------------------------------------------------------------
TARGET		:=	booruounce
BUILD		:=	build
SOURCES		:=	source

APP_TITLE	:=	BooruOunce
APP_AUTHOR	:=	Misakii-P / Seightttt
APP_VERSION	:=	1.0.0
APP_ICON	:=	$(TOPDIR)/booruounce.png

#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------
ARCH	:=	$(SWITCH2_CPU) -mtp=soft -fPIE

# -Wno-missing-field-initializers: libounce's own switch/sf/hipc.h trips
# -Wextra otherwise; nothing in this project uses partial initializers.
CFLAGS	:=	-g -Wall -Wextra -Wno-missing-field-initializers -O2 -ffunction-sections \
			$(ARCH) $(DEFINES)

CFLAGS	+=	$(INCLUDE)

# C++ sources live next to the C ones; stb_image.h stays C-compatible and is
# included from the C++ translation units. No STL, no exceptions, no RTTI:
# the app is plain structs plus free functions so the link stays small and
# nothing depends on static constructors running.
CXXFLAGS	:= $(CFLAGS) -fno-rtti -fno-exceptions -std=c++17

ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-specs=$(DEVKITPRO)/libounce/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)

# -lnx resolves to libounce.a (INPUT shim) thanks to switch2_rules.
# mbedTLS is NOT part of libounce.a (verified with nm); the three libraries
# must be listed in dependency order: mbedtls -> mbedx509 -> mbedcrypto.
# -lnx is repeated at the end because libmbedcrypto's entropy pulls in
# csrngGetRandomBytes from libounce.a, and the first scan is already done.
LIBS	:= -lnx -lmbedtls -lmbedx509 -lmbedcrypto \
		-lvorbisfile -lvorbis -logg -lm -lnx

#---------------------------------------------------------------------------------
# list of directories containing libraries, this must be the top level containing
# include and lib. The Switch 2 portlibs are added as an overlay by the rules.
#---------------------------------------------------------------------------------
LIBDIRS	:= $(PORTLIBS) $(LIBNX)

#---------------------------------------------------------------------------------
# no real need to edit anything past this point unless you need to add additional
# rules for different file extensions
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

# Both C and C++ sources are picked up; base_rules carries the %.o: %.cpp rule.
CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CXXFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))

export OFILES_SRC	:=	$(CFILES:.c=.o) $(CXXFILES:.cpp=.o)
export OFILES 	:=	$(OFILES_SRC)

# Link with the C++ driver so libstdc++/libsupc++ are available if ever needed.
export LD	:=	$(CXX)

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifneq ($(strip $(NO_ICON)),)
else
export NROFLAGS += --icon=$(APP_ICON)
endif

# Embed the original Booru3DS music in the NRO so playback needs no external
# asset path or network access. NO_ROMFS is available for diagnostic builds.
ifneq ($(strip $(NO_ROMFS)),)
else
export NROFLAGS += --romfsdir=$(CURDIR)/romfs
endif

ifneq ($(strip $(NO_NACP)),)
else
export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
endif

ifneq ($(APP_TITLEID),)
export NACPFLAGS += --titleid=$(APP_TITLEID)
endif

.PHONY: $(BUILD) clean all

#---------------------------------------------------------------------------------
all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

#---------------------------------------------------------------------------------
clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf

#---------------------------------------------------------------------------------
else
.PHONY:	all

DEPENDS	:=	$(OFILES:.o=.d)

#---------------------------------------------------------------------------------
# main targets
#---------------------------------------------------------------------------------
all	:	$(OUTPUT).nro

$(OUTPUT).nro	:	$(OUTPUT).elf $(OUTPUT).nacp

$(OUTPUT).elf	:	$(OFILES)

-include $(DEPENDS)

#---------------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------------