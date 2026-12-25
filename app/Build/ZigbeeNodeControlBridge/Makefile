###############################################################################
#
# MODULE:   Makefile
#
# DESCRIPTION: Makefile for the Control Bridge
#
 ############################################################################
#
# This software is owned by NXP B.V. and/or its supplier and is protected
# under applicable copyright laws. All rights are reserved. We grant You,
# and any third parties, a license to use this software solely and
# exclusively on NXP products [NXP Microcontrollers such as  JN516x,
# JN517x].
# You, and any third parties must reproduce the copyright and warranty notice
# and any other legend of ownership on each copy or partial copy of the
# software.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
# AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
# IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
# LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
# CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
# SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
# CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
# ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
# POSSIBILITY OF SUCH DAMAGE.
#
# Copyright NXP B.V. 2015. All rights reserved
#
############################################################################

TARGET  =    ZigbeeNodeControlBridge

###############################################################################
# User definable make parameters that may be overwritten from the command line
# Chip variant
JENNIC_CHIP            ?= JN5169
JENNIC_CHIP_FAMILY     ?= JN516x
JENNIC_PCB             ?= DEVKIT2

ifeq ($(JENNIC_CHIP_FAMILY),JN516x)
JENNIC_CHIP            ?= JN5169
JENNIC_CHIP_FAMILY     ?= JN516x
JENNIC_SDK             ?= JN-SW-4170
ZNCLKCMD                = AppBuildZBPro.ld
JENNIC_PCB              = DEVKIT4
else
ifeq ($(JENNIC_CHIP_FAMILY),JN517x)
JENNIC_CHIP            ?= JN5179
JENNIC_CHIP_FAMILY     ?= JN517x
JENNIC_SDK             ?= JN-SW-4270
ZNCLKCMD                = AppBuildZBPro.ld
JENNIC_PCB              = DEVKIT5
endif
endif
ZBPRO_DEVICE_TYPE		= ZCR
JENNIC_MAC             ?= MiniMacShim
PDM_BUILD_TYPE         ?= _EEPROM
BAUD                   ?= 1000000

GP_SUPPORT             ?= 0
TRACE                  ?= 0

DEBUG                  ?= NONE
###############################################################################
# un-comment the lines below for Debugger
# Debug options - define DEBUG to enable
# DEBUG ?=HW
#
# Define which UART to use for HW debug
# DEBUG_PORT ?= UART1
# DEBUG_MODE ?= SWD

STACK_SIZE              = 6000
MINIMUM_HEAP_SIZE       = 2000

NODE                   ?= COORDINATOR

CRC_NEW                ?= CRC_XOR
#CRC_NEW                ?= CCITT_CRC

DISABLE_LTO ?= 1
ifneq ($(DISABLE_LTO),1)
$(error zps_psFindKeyDescr guard requires DISABLE_LTO=1)
endif

ifneq ($(GP_SUPPORT), 1)
GENERATED_FILE_NAME    ?= $(TARGET)_$(JENNIC_CHIP)_$(NODE)_$(BAUD)
else
GENERATED_FILE_NAME    ?= $(TARGET)_$(JENNIC_CHIP)_GP_Proxy_$(NODE)_$(BAUD)
endif

###############################################################################
# Select the network stack (e.g. MAC, ZBPro)

JENNIC_STACK           ?= ZCL

###############################################################################
# commands options
# enable optional commands as required per applicaion.
#
NETWORK_RECOVERY       ?= 0
STACK_MEASURE          ?= 0
APP_AHI_CONTROL        ?= 1

# SECURITY: the legacy 0x0B00/0x0B01/0x0B02 commands provide unauthenticated
# arbitrary PDM read/write/activation and must never be present in a production
# image.  They are retained solely for explicit bench development.  The name is
# intentionally alarming and the default is off.
INSECURE_DEV_RAW_PDM   ?= 0

# Typed Open Coordinator Backup metadata-export subset. This production/default
# switch does not implement restore or claim BackupCapable and is deliberately
# incompatible with raw PDM access.
OCB_TYPED_SUPPORT      ?= 1

# EXPERIMENTAL trusted-local-serial key export. This is intentionally off until
# hardware qualification. The nonce handshake prevents accidental invocation;
# it is NOT authentication and provides no confidentiality.
OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL ?= 0

ifeq ($(INSECURE_DEV_RAW_PDM),1)
ifeq ($(OCB_TYPED_SUPPORT),1)
$(error INSECURE_DEV_RAW_PDM cannot be enabled with production OCB_TYPED_SUPPORT)
endif
CFLAGS += -DINSECURE_DEV_RAW_PDM
$(warning SECURITY WARNING: building unauthenticated development-only raw PDM UART commands)
endif

ifeq ($(OCB_TYPED_SUPPORT),1)
CFLAGS += -DOCB_TYPED_SUPPORT
endif

ifeq ($(OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL),1)
ifneq ($(OCB_TYPED_SUPPORT),1)
$(error OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL requires OCB_TYPED_SUPPORT)
endif
ifeq ($(INSECURE_DEV_RAW_PDM),1)
$(error experimental OCB cannot be combined with INSECURE_DEV_RAW_PDM)
endif
CFLAGS += -DOCB_KEY_EXPORT_RESTORE_EXPERIMENTAL
endif

# Hub NCP ABI (docs/HUB_NCP_ABI.md): passthrough, strict APS send, network
# state, table pages, install-code keys and the EXPERIMENTAL, unqualified
# restore. A separate image for a host that owns ZCL and the device database
# (zigbee-rs-hub); off by default so the stock-compatible image is unchanged.
HUB_NCP                ?= 0

ifeq ($(HUB_NCP),1)
ifneq ($(OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL),1)
$(error HUB_NCP requires OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL=1)
endif
CFLAGS += -DHUB_NCP
endif

# RF module variant (docs/RF_MODULE_VARIANTS.md): the module's TX power
# limits and PA/LNA front-end control, fixed at build time. LEGACY keeps the
# stock behaviour (vAppApiSetHighPowerMode(HPM05), no compliance limits) and
# the stock image.
RF_MODULE              ?= LEGACY
RF_MODULES             := JN5169_M00_ETSI JN5169_M03_ETSI JN5169_M00_FCC \
                          JN5169_M03_FCC JN5169_M06_FCC EBYTE_E75_ETSI \
                          EBYTE_E75_FCC ZHWG11LM_SKY66112

ifneq ($(RF_MODULE),LEGACY)
ifeq ($(filter $(RF_MODULE),$(RF_MODULES)),)
$(error RF_MODULE=$(RF_MODULE) is not one of LEGACY $(RF_MODULES))
endif
ifneq ($(JENNIC_CHIP),JN5169)
$(error RF_MODULE variants are defined for JN5169 only)
endif
CFLAGS += -DRF_MODULE_$(RF_MODULE)
endif

###############################################################################

CFLAGS  += -DUART_BAUD_RATE=$(BAUD)
CFLAGS  += -D$(NODE)
CFLAGS	+= -D$(CRC_NEW)
CFLAGS  += -DZIGATE_CONTROL_BRIDGE_OVERLAY

ifeq ($(DEBUG), UART1)
CFLAGS  += -DDBG_ENABLE
CLFAGS  += -DDEBUG_BDB
$(info Building with debug UART1...)
CFLAGS  += -DUART_DEBUGGING
CFLAGS  += -DDEBUG_UART=DBG_E_UART_1
#CFLAGS  += -DDEBUG_APP_OTA
CFLAGS += -DDEBUG_CLD_IASZONE
CFLAGS  += -DEBUG_TL_NEGATIVE
CFLAGS  += -DDEBUG_COMMISSION
CFLAGS  += -DDEBUG_SCAN_REQ
CFLAGS  += -DDEBUG_SCAN
CFLAGS  += -DDEBUG_ZCL
CFLAGS	+= -DDEBUG_NWK_RECOVERY
#CFLAGS	+= -DDEBUG_PDM_EXTENDED
CFLAGS	+= -DDEBUG_ZB_CONTROLBRIDGE_TASK
CFLAGS  += -DTRACE_APP
#CFLAGS += -DDEBUG_SERIAL_LINK

CFLAGS += -DDEBUG_APP_GP
CFLAGS += -DTRACE_GP_DEBUG

endif


ifeq ($(NETWORK_RECOVERY), 1)
CFLAGS	+= -DNETWORK_RECOVERY
endif

ifeq ($(STACK_MEASURE), 1)
CFLAGS	+= -DSTACK_MEASURE
endif

ifeq ($(APP_AHI_CONTROL), 1)
CFLAGS	+= -DAPP_AHI_CONTROL
endif

ifneq ($(GP_SUPPORT), 1)
ifeq ($(NODE), COORDINATOR)
$(info Building Node Coordinator Only...)
APP_ZPSCFG = ZigbeeNodeControlBridgeCoordinator.zpscfg
else
$(info Building Node Full functionality ...)
APP_ZPSCFG = ZigbeeNodeControlBridge.zpscfg
endif
else
ifeq ($(NODE), COORDINATOR)
$(info Building Node Coordinator Only...)
APP_ZPSCFG = ZigbeeNodeControlBridgeCoordinator_GP_Proxy.zpscfg
else
$(info Building Node Full functionality ...)
APP_ZPSCFG = ZigbeeNodeControlBridge_GP_Proxy.zpscfg
endif
endif

ifeq ($(GP_SUPPORT), 1)
CFLAGS  +=-DGP_PROXY_BASIC_DEVICE
$(info  "NOTE: Make sure that app_GP.cfg Manually Changed to have device ID as 0x0061 and also remove GP cluster id from in cluster list of Endpoint 242 for Proxy build")
CFLAGS  += -DGP_CERITIFICATION_TEST
CFLAGS  += -DCLD_GREENPOWER
APP_CLUSTERS_GREENPOWER_SRC ?=1
endif

###############################################################################
# Path definitions

# Use if application directory contains multiple targets
APP_BASE               = $(abspath ../..)
# Layout note (zigate-jn5169-firmware): the JN-SW-4170 v2395 SDK lives at the
# repository root (upstream history preserved), and the application subtree is
# rooted at <repo>/app. Upstream expected the SDK under $(APP_BASE)/../sdk/,
# so this is the single structural deviation from the OpenLumi Makefile.
# Override with SDK_BASE_DIR=... on the command line if relocating the SDK.
SDK_BASE_DIR           ?= $(abspath $(APP_BASE)/..)
APP_BLD_DIR            = $(APP_BASE)/Build/ZigbeeNodeControlBridge
APP_SRC_DIR            = $(APP_BASE)/Source/ZigbeeNodeControlBridge
ZBC_SRC_DIR            = $(COMPONENTS_BASE_DIR)/ZigbeeCommon/Source
APP_COMMON_SRC_DIR     = $(APP_BASE)/Source/Common
BDB_SRC_DIR            = $(COMPONENTS_BASE_DIR)/BDB/Source
HWAPI_SRC_DIR          = $(COMPONENTS_BASE_DIR)/HardwareAPI/Source

ifeq ($(JENNIC_CHIP_FAMILY),JN517x)

INTERRUPT_HANDLER_BBC = zps_isrMAC
LDFLAGS += -Wl,-u$(INTERRUPT_HANDLER_BBC) -Wl,-defsym,vAHI_IntHandlerBbc_select=$(INTERRUPT_HANDLER_BBC)

endif

###############################################################################
# Application Source files
# Note: Path to source file is found using vpath below, so only .c filename is required

ifeq ($(JENNIC_CHIP_FAMILY),JN516x)
APPSRC = irq_JN516x.S
APPSRC += portasm_JN516x.S
APPSRC += port_JN516x.c
endif
ifeq ($(JENNIC_CHIP_FAMILY),JN517x)
APPSRC = port_JN517x.c
endif
APPSRC += pdum_gen.c
APPSRC += zps_gen.c
APPSRC += app_Znc_cmds.c
APPSRC += app_general_events_handler.c
APPSRC += app_zcl_event_handler.c
APPSRC += app_start.c
APPSRC += zigate_compat.c
APPSRC += SerialLink.c
APPSRC += uart.c
APPSRC += pdum_apdu.S
APPSRC += app_ota_server.c
APPSRC += custom_diag.c
APPSRC += zps_key_index_guard.c
ifeq ($(OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL),1)
APPSRC += ocb_experimental.c
endif
ifeq ($(HUB_NCP),1)
APPSRC += hub_ncp.c
endif
ifneq ($(RF_MODULE),LEGACY)
APPSRC += rf_module.c
ifeq ($(JENNIC_CHIP_FAMILY),JN516x)
APPSRC += AHI_ModuleConfiguration.c
endif
endif
ifeq ($(JENNIC_CHIP_FAMILY),JN517x)
APPSRC += AHI_ModuleConfiguration.c
endif

ifeq ($(NETWORK_RECOVERY), 1)
APPSRC += app_network_recovery.c
endif

ifeq ($(STACK_MEASURE), 1)
APPSRC += StackMeasure.c
endif

ifeq ($(APP_AHI_CONTROL), 1)
APPSRC += app_ahi_commands.c
endif

ifeq ($(GP_SUPPORT), 1)
APPSRC += app_green_power.c
endif

ifeq ($(PDM_BUILD_TYPE), _NONE)
APPSRC += pdm_host.c
endif

ifeq ($(PDM_BUILD_TYPE), _EXT_FLASH)
APPSRC += pdm_external_memory.c
endif

LIBNAME = $(TARGET)_PDM$(PDM_BUILD_TYPE)_BAUD_$(BAUD)_DEBUG_$(DEBUG)


###############################################################################
# Standard Application header search paths

INCFLAGS += -I$(APP_SRC_DIR)
INCFLAGS += -I$(APP_SRC_DIR)/zcl_overlay
INCFLAGS += -I$(APP_SRC_DIR)/..
INCFLAGS += -I$(APP_COMMON_SRC_DIR)

# Application specific include files
INCFLAGS += -I$(COMPONENTS_BASE_DIR)/ZigbeeCommon/Include
INCFLAGS += -I$(COMPONENTS_BASE_DIR)/Random/Include
INCFLAGS += -I$(COMPONENTS_BASE_DIR)/Aes/Include
INCFLAGS += -I$(COMPONENTS_BASE_DIR)/HardwareAPI/Include

INCFLAGS += -I$(COMPONENTS_BASE_DIR)/BDB/Source/OutOfBand

###############################################################################
# Application libraries
# Specify additional Component libraries

#APPLIBS +=

###############################################################################

# You should not need to edit below this line

APP_CLUSTERS_MEASUREMENT_AND_SENSING_SRC    ?= 1
APP_CLUSTERS_HVAC_SRC                       ?= 1
APP_CLUSTERS_IAS_SRC                        ?= 1
APP_CLUSTERS_SMART_ENERGY_SRC               ?= 1
APP_CLUSTERS_ENERGY_AT_HOME_SRC             ?= 1
APP_CLUSTERS_OTA_SRC                        ?= 1
APP_CLUSTER_LIGHTING_SRC                    ?= 1
APP_CLUSTERS_APPLIANCE_MANAGEMENT_SRC       ?= 1
APP_CLUSTERS_CLOSURES_SRC                   ?= 1
APP_CLUSTERS_SECURITY_AND_SAFETY_SRC        ?= 1
BDB_SUPPORT_OOBC                            ?= 1
BDB_SUPPORT_NWK_STEERING                    ?= 1
BDB_SUPPORT_NWK_FORMATION                   ?= 1
ifneq ($(NODE), COORDINATOR)
APP_CLUSTER_COMMISSIONING_SRC               ?= 1
# BDB features  Enable as required
BDB_SUPPORT_TOUCHLINK_INITIATOR_ROUTER      ?= 1
endif

###############################################################################
###############################################################################
# Optional stack features to pull relevant libraries into the build.

OPTIONAL_STACK_FEATURES = $(shell $(ZPSCONFIG) -n $(TARGET) -f $(APP_SRC_DIR)/$(APP_ZPSCFG) -y )
###############################################################################
# Configure for the selected chip or chip family

include $(SDK_BASE_DIR)/Chip/Common/Build/config.mk
include $(SDK_BASE_DIR)/Platform/Common/Build/config.mk
include $(SDK_BASE_DIR)/Stack/Common/Build/config.mk
include $(SDK_BASE_DIR)/Components/BDB/Build/config.mk

# Apply mandatory interposition after SDK includes. Using override earlier
# prevents their LDFLAGS += search paths from taking effect.
override LDFLAGS += -Wl,--wrap=zps_psFindKeyDescr
ifeq ($(HUB_NCP),1)
# hub_ncp.c: the stack's own records are read only at their own length,
# and not written while the persisted state is rejected.
override LDFLAGS += -Wl,--wrap=PDM_eReadDataFromRecord
override LDFLAGS += -Wl,--wrap=PDM_eSaveRecordData
endif

###############################################################################

TEMP            = $(APPSRC:.c=.o)
APPOBJS         = $(TEMP:.S=.o)

# v2395's cluster implementation has an extra source-level guard that cannot
# be global: CLD_WINDOW_COVERING also enables the unused ZHA server device.
WindowCovering.o: CFLAGS += -DCLD_WINDOW_COVERING

# Implicit function declarations are FORBIDDEN in the host-diagnostic and
# ZiGate overlay translation units.
#
# The OpenLumi application relied on C89 implicit declarations for the APDU
# pool helpers u8GetApduUse()/u8GetMaxApdu(): with no prototype in scope GCC
# assumes `int f()`, which silently discards argument checking and assumes the
# wrong return type. Those two are now declared in zigate_apdu_diag.h, and this
# flag makes any future recurrence a hard build error rather than a warning
# nobody reads. Scoped per-object rather than globally, because the stock SDK
# sources in this tree are not clean under this flag and are out of scope.
DIAG_STRICT_OBJS = \
    custom_diag.o \
    zps_key_index_guard.o \
    ocb_experimental.o \
    hub_ncp.o \
    rf_module.o \
    app_general_events_handler.o \
    app_zcl_event_handler.o \
    app_Znc_cmds.o \
    zigate_compat.o

$(DIAG_STRICT_OBJS): CFLAGS += -Werror=implicit-function-declaration

###############################################################################
# Application dynamic dependencies

APPDEPS         = $(APPOBJS:.o=.d)


###############################################################################
# Linker

# Add application libraries before chip specific libraries to linker so
# symbols are resolved correctly (i.e. ordering is significant for GCC)

APPLDLIBS := $(foreach lib,$(APPLIBS),$(if $(wildcard $(addprefix $(COMPONENTS_BASE_DIR)/Library/lib,$(addsuffix _$(JENNIC_CHIP).a,$(lib)))),$(addsuffix _$(JENNIC_CHIP),$(lib)),$(addsuffix _$(JENNIC_CHIP_FAMILY),$(lib))))
LDLIBS := $(APPLDLIBS) $(LDLIBS)
LDLIBS += JPT_$(JENNIC_CHIP)

###############################################################################
# Build configuration stamp. Every object and the generated stack files depend
# on it, and it is rewritten when the configuration changes (RF_MODULE,
# HUB_NCP, NODE and every other variable that reaches the compiler or the
# link): switching a variant without `clean` rebuilds everything instead of
# linking objects built for the previous one.
CONFIG_STAMP := $(APP_BLD_DIR)/build-config.stamp
CONFIG_TEXT  := $(subst ',,$(strip $(CFLAGS) $(INCFLAGS) $(LDFLAGS) $(LDLIBS) $(APP_ZPSCFG)))
ifneq ($(CONFIG_TEXT),$(shell cat $(CONFIG_STAMP) 2>/dev/null))
$(shell printf '%s\n' '$(CONFIG_TEXT)' > $(CONFIG_STAMP))
endif
###############################################################################
# Dependency rules

.PHONY: all clean
# Path to directories containing application source
vpath % $(APP_SRC_DIR):$(APP_SRC_DIR)/zcl_overlay:$(APP_COMMON_SRC_DIR):$(UTIL_SRC_DIR):$(ZCL_SRC):$(ZCL_SRC_DIRS):$(BDB_SRC_DIR):$(HWAPI_SRC_DIR)

all: $(GENERATED_FILE_NAME).bin

-include $(APPDEPS)
%.d:
#    rm -f $*.o
ifeq ($(JENNIC_CHIP_FAMILY),JN517x)
$(APP_SRC_DIR)/pdum_gen.c $(APP_SRC_DIR)/pdum_gen.h $(APP_SRC_DIR)/pdum_apdu.S: $(APP_SRC_DIR)/$(APP_ZPSCFG) $(PDUMCONFIG) $(CONFIG_STAMP)
	$(info Configuring the PDUM ...)
	$(PDUMCONFIG) -z $(TARGET) -e LITTLE_ENDIAN_PROCESSOR -f $< -o $(APP_SRC_DIR)

$(APP_SRC_DIR)/zps_gen.c $(APP_SRC_DIR)/zps_gen.h: $(APP_SRC_DIR)/$(APP_ZPSCFG) $(ZPSCONFIG) $(CONFIG_STAMP)
	$(info Configuring the Zigbee Protocol Stack ...)
	$(ZPSCONFIG) -n $(TARGET) -e LITTLE_ENDIAN_PROCESSOR -t $(JENNIC_CHIP) -l $(ZPS_NWK_LIB) -a $(ZPS_APL_LIB) -c $(TOOL_COMMON_BASE_DIR)/$(TOOLCHAIN_PATH) -f $< -o $(APP_SRC_DIR)


pdum_gen.o zps_gen.o: CFLAGS += -fno-lto
endif

ifeq ($(JENNIC_CHIP_FAMILY),JN516x)
$(APP_SRC_DIR)/pdum_gen.c $(APP_SRC_DIR)/pdum_gen.h $(APP_SRC_DIR)/pdum_apdu.S: $(APP_SRC_DIR)/$(APP_ZPSCFG) $(PDUMCONFIG) $(CONFIG_STAMP)
	$(info Configuring the PDUM ...)
	$(PDUMCONFIG) -z $(TARGET)  -f $< -o $(APP_SRC_DIR)

$(APP_SRC_DIR)/zps_gen.c $(APP_SRC_DIR)/zps_gen.h: $(APP_SRC_DIR)/$(APP_ZPSCFG) $(ZPSCONFIG) $(CONFIG_STAMP)
	$(info Configuring the Zigbee Protocol Stack ...)
	$(ZPSCONFIG) -n $(TARGET)  -t $(JENNIC_CHIP) -l $(ZPS_NWK_LIB) -a $(ZPS_APL_LIB) -c $(TOOL_COMMON_BASE_DIR)/$(TOOLCHAIN_PATH) -f $< -o $(APP_SRC_DIR)

endif

%.o: %.S $(CONFIG_STAMP)
	$(info Assembling $< ...)
	$(CC) -c -o $(subst Source,Build,$@) $(CFLAGS) $(INCFLAGS) $< -MD -MF $*.d -MP
	@echo

%.o: %.c $(APP_SRC_DIR)/pdum_gen.c $(APP_SRC_DIR)/pdum_gen.h $(APP_SRC_DIR)/pdum_apdu.S $(APP_SRC_DIR)/zps_gen.c $(APP_SRC_DIR)/zps_gen.h $(CONFIG_STAMP)
	$(info Compiling $< ...)
	$(CC) -c -o $(subst Source,Build,$@) $(CFLAGS) $(INCFLAGS) $< -MD -MF $*.d -MP
	@echo

$(GENERATED_FILE_NAME).elf: $(APPOBJS) $(addsuffix.a,$(addprefix $(COMPONENTS_BASE_DIR)/Library/lib,$(APPLDLIBS)))
	$(info Linking $@ ...)
	$(CC) -Wl,--gc-sections -Wl,-u_AppColdStart -Wl,-u_AppWarmStart $(LDFLAGS) -T$(ZNCLKCMD) -o $@ -Wl,--start-group $(APPOBJS) $(addprefix -l,$(LDLIBS))  -lm -Wl,--end-group -Wl,-Map,$(GENERATED_FILE_NAME).map

	$(SIZE) $@

# Do a second linking with LTO disabled
	$(CC) -Wl,--cref -Wl,--gc-sections -Wl,-u_AppColdStart -Wl,-u_AppWarmStart $(LDFLAGS) -T$(ZNCLKCMD) -L $(SDK_BASE_DIR)/Stack/ZCL/Build/  -o $@ -Wl,--start-group $(APPOBJS) $(addprefix -l,$(LDLIBS)) -lm -Wl,--end-group -fno-lto -Wl,-Map,$(GENERATED_FILE_NAME)_NOLTO.map
# Run the Pyt


ifeq ($(JENNIC_CHIP_FAMILY),JN517x)
$(GENERATED_FILE_NAME).bin: $(GENERATED_FILE_NAME).elf
	$(info Generating binary ...)
	$(OBJCOPY) -S -O binary $< $@
else
$(GENERATED_FILE_NAME).bin: $(GENERATED_FILE_NAME).elf
	$(info Generating binary ...)
	$(OBJCOPY) -j .version -j .bir -j .flashheader -j .vsr_table -j .vsr_handlers -j .ro_mac_address -j .ro_ota_header -j .ro_se_customData -j .rodata -j .text -j .data -j .bss -j .heap -j .stack -S -O binary $< $@

endif

ifeq ($(OS),Windows_NT)
	$(SDK_BASE_DIR)/Tools/Memsize/memsize.exe $(APP_BLD_DIR)/$(GENERATED_FILE_NAME).elf $(APP_BLD_DIR)/$(GENERATED_FILE_NAME)_NOLTO.map $(TARGET).json
endif

################################################################################

clean:
	rm -f $(CONFIG_STAMP) $(APPOBJS) $(APPDEPS) $(GENERATED_FILE_NAME).bin $(GENERATED_FILE_NAME).elf $(GENERATED_FILE_NAME).map $(GENERATED_FILE_NAME)_NOLTO.map *.o *.d
	rm -f $(APP_SRC_DIR)/pdum_gen.* $(APP_SRC_DIR)/zps_gen*.* $(APP_SRC_DIR)/pdum_apdu.*

###############################################################################
