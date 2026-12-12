# SPDX-License-Identifier: MIT
CROSS_COMPILE ?= arm-none-eabi-
HOST_CC ?= cc
PYTHON ?= python3
NOR ?=
KEYPAD ?= 0
RF_PROBE ?= 0
BUILD ?= ../../build/k10pro-keypad$(KEYPAD)-rf$(RF_PROBE)
ROOT := ../..
K := research/firmware
CC := $(CROSS_COMPILE)gcc
OBJCOPY := $(CROSS_COMPILE)objcopy
INCLUDES := -I. -I$(ROOT)/App -I$(K)/include
DEFINES := -DK10_ENABLE_KEYPAD=$(KEYPAD) -DK10_ENABLE_RF_PROBE=$(RF_PROBE)
ARCH := -mcpu=cortex-m0plus -mthumb -mfloat-abi=soft
CFLAGS := $(ARCH) -std=gnu11 -Os -g -ffreestanding -fno-builtin -fno-common \
 -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns \
 -ffunction-sections -fdata-sections -Wall -Wextra -Werror -DNDEBUG
OBJS := $(addprefix $(BUILD)/,main.o bridge.o rf_gpio.o rf_contract.o cw_core.o hal.o display.o keypad.o spi_nor.o runtime.o startup.o font.o)
.DEFAULT_GOAL := verify
.PHONY: verify test FORCE
$(BUILD):
	mkdir -p $@
FORCE:
$(BUILD)/config: FORCE | $(BUILD)
	@printf '%s\n' '$(CC) $(CFLAGS) $(DEFINES) $(INCLUDES)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp
$(OBJS): $(BUILD)/config
$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) $(INCLUDES) $(DEFINES) -MMD -MP -c $< -o $@
$(BUILD)/%.o: $(K)/src/%.c | $(BUILD)
	$(CC) $(CFLAGS) $(INCLUDES) $(DEFINES) -MMD -MP -c $< -o $@
$(BUILD)/startup.o: $(K)/startup.S | $(BUILD)
	$(CC) $(ARCH) -g -c $< -o $@
$(BUILD)/font.o: $(ROOT)/App/font.c | $(BUILD)
	$(CC) $(filter-out -Werror,$(CFLAGS)) $(INCLUDES) -MMD -MP -c $< -o $@
$(BUILD)/k10pro-port.elf: $(OBJS) $(K)/linker.ld
	$(CC) $(ARCH) -nostdlib -T$(K)/linker.ld -Wl,--gc-sections,--build-id=none,-z,noexecstack,-Map=$(BUILD)/k10pro-port.map $(OBJS) -lgcc -o $@
	$(CROSS_COMPILE)size $@
$(BUILD)/k10pro-port.raw: $(BUILD)/k10pro-port.elf
	$(OBJCOPY) -O binary $< $@
verify: $(BUILD)/k10pro-port.raw
	$(PYTHON) research/tools/verify_image.py $< > $(BUILD)/verification.json
	cat $(BUILD)/verification.json
	@test -z "$$($(CROSS_COMPILE)nm -u $(BUILD)/k10pro-port.elf)"
	@$(CROSS_COMPILE)nm --defined-only $(BUILD)/k10pro-port.elf | awk '$$NF == "hal_power_off_pending" {sense=1} $$NF == "hal_system_reset" {reset=1} END {exit !(sense && reset)}'
test: | $(BUILD)
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG $(INCLUDES) -c bridge.c -o $(BUILD)/host-bridge.o
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG $(INCLUDES) -c rf_gpio.c -o $(BUILD)/host-rf.o
	$(HOST_CC) -std=gnu11 -Wall -Wextra -UNDEBUG $(INCLUDES) -c $(ROOT)/App/font.c -o $(BUILD)/host-font.o
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG $(INCLUDES) test_bridge.c $(BUILD)/host-bridge.o $(BUILD)/host-rf.o $(BUILD)/host-font.o -o $(BUILD)/host-test
	$(BUILD)/host-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG $(INCLUDES) test_receiver.c rf_contract.c cw_core.c -o $(BUILD)/host-receiver-test
	$(BUILD)/host-receiver-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG -DK10PRO_PORT -ffunction-sections -fdata-sections $(INCLUDES) \
		test_resident_channels.c $(ROOT)/App/k10_channels.c $(ROOT)/App/frequencies.c $(ROOT)/App/dcs.c \
		-Wl,--gc-sections -o $(BUILD)/host-resident-channels
	$(BUILD)/host-resident-channels $(if $(NOR),"$(NOR)")
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG -DK10PRO_PORT $(INCLUDES) \
		test_resident_memory.c $(ROOT)/App/k10_memory.c $(ROOT)/App/driver/k10_nor.c \
		$(ROOT)/App/k10_bands.c -o $(BUILD)/host-resident-memory
	$(BUILD)/host-resident-memory
-include $(OBJS:.o=.d)
