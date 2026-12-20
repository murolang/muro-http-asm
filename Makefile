# Cortex-M3 image. The emitted core is Cortex-M0 Thumb and runs on this core.
# The image links step.s, render.s, and the three WebSocket books. request.s
# is emitted and not linked. Each WebSocket book is emitted with its own symbol
# prefix (ws_utf8_, ws_frame_, ws_upgrade_), so has, hasToken, and lower
# do not collide with step.s. Literal pools stay weak COMDAT and merge.
# No -z muldefs, and the emitted .s is not edited.
# No arm-none-eabi-gcc: clang compiles C, the GNU assembler assembles the
# books, and arm-none-eabi-ld links.

CLANG ?= clang
FUZZ_CC ?= $(CLANG)
DIFF_ITERS ?= 5000
FUZZ_TIME ?= 30
DIFF_SAN ?=
TARGET := --target=thumbv7m-none-eabi -mcpu=cortex-m3 -mthumb
# Headers live in board/include. -nostdinc keeps the build off the
# compiler resource directory, which is not the same layout on every clang.
FREESTANDING := -ffreestanding -fno-builtin -nostdlib -nostdinc \
	-Iboard/include -Iboard/mps2-an385 -Iboard -Icore -Ithird_party -Ithird_party/lwip/src/include
OPT := -Os -ffunction-sections -fdata-sections -fstack-usage \
	-fno-unwind-tables -fno-asynchronous-unwind-tables
CFLAGS := $(TARGET) $(FREESTANDING) $(OPT) -Wall -Wextra -Werror
LWIP_CFLAGS := $(TARGET) $(FREESTANDING) $(OPT) \
	-Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable \
	-Wno-address -Wno-empty-body

AS := arm-none-eabi-as
ASFLAGS := -mcpu=cortex-m0 -mthumb
LD := arm-none-eabi-ld
LDFLAGS := --gc-sections -z noexecstack -T board/mps2-an385/link.ld -Map=build/http.map

LWIP_CORE := init def inet_chksum ip mem memp netif pbuf stats sys tcp tcp_in tcp_out timeouts
LWIP_V4 := etharp icmp ip4 ip4_addr

OBJS := build/board.startup.o build/board.mem.o build/board.aeabi.o \
	build/board.uart.o build/board.systick.o build/board.lan9118.o \
	build/glue.abi.o build/glue.httpd.o build/glue.ws.o build/core.step.o \
	build/core.render.o build/core.ws_utf8.o build/core.ws_frame.o \
	build/core.ws_upgrade.o \
	$(foreach n,$(LWIP_CORE),build/lwip.$(n).o) \
	$(foreach n,$(LWIP_V4),build/lwip.$(n).o) \
	build/lwip.ethernet.o

.PHONY: all pico size-pico test-pico run test autobahn c-ref diff-test fuzz-smoke size clean FORCE

all: build/http.elf

build:
	mkdir -p build

build/http.elf: $(OBJS) board/mps2-an385/link.ld | build
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

build/core.step.s: core/step.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/step.s $@

build/core.step.o: build/core.step.s
	$(AS) $(ASFLAGS) -o $@ $<

build/core.render.s: core/render.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/render.s $@

build/core.render.o: build/core.render.s
	$(AS) $(ASFLAGS) -o $@ $<

# Each WebSocket book is emitted with its own symbol prefix, so its objects
# link next to step.o as they are.

build/core.ws_utf8.s: core/ws_utf8.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/ws_utf8.s $@

build/core.ws_frame.s: core/ws_frame.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/ws_frame.s $@

build/core.ws_upgrade.s: core/ws_upgrade.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/ws_upgrade.s $@

build/core.ws_utf8.o: build/core.ws_utf8.s
	$(AS) $(ASFLAGS) -o $@ $<

build/core.ws_frame.o: build/core.ws_frame.s
	$(AS) $(ASFLAGS) -o $@ $<

build/core.ws_upgrade.o: build/core.ws_upgrade.s
	$(AS) $(ASFLAGS) -o $@ $<

build/board.startup.o: board/mps2-an385/startup.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build/board.aeabi.o: board/aeabi.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build/glue.abi.o: glue/abi.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build/board.mem.o: board/mem.c | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/board.uart.o: board/mps2-an385/uart.c | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/board.systick.o: board/mps2-an385/systick.c board/board.h | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/board.lan9118.o: board/mps2-an385/lan9118.c board/mps2-an385/lan_frame.h board/board.h | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/glue.httpd.o: glue/httpd.c glue/ws.h core/muro_limits.h | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/glue.ws.o: glue/ws.c glue/ws.h core/muro_limits.h | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/lwip.%.o: third_party/lwip/src/core/%.c | build
	$(CLANG) $(LWIP_CFLAGS) -c $< -o $@

build/lwip.etharp.o: third_party/lwip/src/core/ipv4/etharp.c | build
	$(CLANG) $(LWIP_CFLAGS) -c $< -o $@

build/lwip.icmp.o: third_party/lwip/src/core/ipv4/icmp.c | build
	$(CLANG) $(LWIP_CFLAGS) -c $< -o $@

build/lwip.ip4.o: third_party/lwip/src/core/ipv4/ip4.c | build
	$(CLANG) $(LWIP_CFLAGS) -c $< -o $@

build/lwip.ip4_addr.o: third_party/lwip/src/core/ipv4/ip4_addr.c | build
	$(CLANG) $(LWIP_CFLAGS) -c $< -o $@

build/lwip.ethernet.o: third_party/lwip/src/netif/ethernet.c | build
	$(CLANG) $(LWIP_CFLAGS) -c $< -o $@

run: build/http.elf
	PORT=$${PORT:-18080} sh scripts/run-qemu.sh

test: build/http.elf build/test-lan-rx
	build/test-lan-rx
	sh scripts/test-http.sh

autobahn: build/http.elf
	sh scripts/test-autobahn.sh

CORE_OBJS := build/core.step.o build/core.render.o build/core.ws_utf8.o \
	build/core.ws_frame.o build/core.ws_upgrade.o

build/core-harness.elf: $(CORE_OBJS) fuzz/core.ld | build
	$(LD) -z noexecstack -T fuzz/core.ld -o $@ $(CORE_OBJS)

CREF_SRCS := build/c-ref/step.c build/c-ref/render.c build/c-ref/ws_utf8.c \
	build/c-ref/ws_frame.c build/c-ref/ws_upgrade.c
CREF_OBJS := $(CREF_SRCS:.c=.o)
CREF_FUZZ_OBJS := $(patsubst build/c-ref/%.c,build/c-ref-fuzz/%.o,$(CREF_SRCS))
DIFF_FLAGS_VAL := $(CLANG)|$(DIFF_SAN)
FUZZ_FLAGS_VAL := $(FUZZ_CC)

c-ref:
	sh scripts/emit-c-ref.sh

$(CREF_SRCS):
	@echo "Missing $@. Generate the C reference books first:" >&2
	@echo "  MURO_SRC=../muro MURO_HTTP=../muro-http MIX_ENV=dev make c-ref" >&2
	@exit 1

FORCE:

build/diff-flags.stamp: FORCE | build
	@printf '%s\n' "$(DIFF_FLAGS_VAL)" > $@.tmp
	@if cmp -s $@.tmp $@ 2>/dev/null; then rm -f $@.tmp; else mv $@.tmp $@; rm -f $(CREF_OBJS) build/diff-core; fi

build/c-ref/%.o: build/c-ref/%.c fuzz/c_shim.h build/diff-flags.stamp
	$(CLANG) -O2 -std=c11 $(DIFF_SAN) -Ibuild/c-ref -include fuzz/c_shim.h \
		-Wno-unused-function -Wno-unused-parameter -Wno-unused-variable \
		-c $< -o $@

build/diff-core: fuzz/diff_core.c fuzz/thumb_vm.c fuzz/thumb_vm.h fuzz/c_shim.c fuzz/c_shim.h $(CREF_OBJS) build/diff-flags.stamp | build
	$(CLANG) -O2 -std=c11 -Wall -Wextra -Werror -DDIFF_STANDALONE $(DIFF_SAN) \
		-Ifuzz -Ibuild/c-ref -include fuzz/c_shim.h \
		fuzz/diff_core.c fuzz/thumb_vm.c fuzz/c_shim.c $(CREF_OBJS) -o $@

diff-test: build/core-harness.elf build/diff-core
	./build/diff-core --iters=$(DIFF_ITERS) fuzz/corpus/*

build/c-ref-fuzz: | build
	mkdir -p build/c-ref-fuzz

build/fuzz-flags.stamp: FORCE | build
	@printf '%s\n' "$(FUZZ_FLAGS_VAL)" > $@.tmp
	@if cmp -s $@.tmp $@ 2>/dev/null; then rm -f $@.tmp; else mv $@.tmp $@; rm -f $(CREF_FUZZ_OBJS) build/thumb_vm_fuzz.o build/c_shim_fuzz.o build/fuzz-core; fi

build/c-ref-fuzz/%.o: build/c-ref/%.c fuzz/c_shim.h build/fuzz-flags.stamp | build/c-ref-fuzz
	$(FUZZ_CC) -O2 -std=c11 -fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer \
		-Ibuild/c-ref -include fuzz/c_shim.h \
		-Wno-unused-function -Wno-unused-parameter -Wno-unused-variable \
		-c $< -o $@

build/thumb_vm_fuzz.o: fuzz/thumb_vm.c fuzz/thumb_vm.h build/fuzz-flags.stamp | build
	$(FUZZ_CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
		-Ifuzz -c fuzz/thumb_vm.c -o $@

build/c_shim_fuzz.o: fuzz/c_shim.c fuzz/c_shim.h build/fuzz-flags.stamp | build
	$(FUZZ_CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
		-Ifuzz -c fuzz/c_shim.c -o $@

build/fuzz-core: fuzz/diff_core.c fuzz/thumb_vm.h fuzz/c_shim.h build/thumb_vm_fuzz.o build/c_shim_fuzz.o $(CREF_FUZZ_OBJS) build/fuzz-flags.stamp | build
	$(FUZZ_CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer \
		-Ifuzz -Ibuild/c-ref -include fuzz/c_shim.h \
		fuzz/diff_core.c build/thumb_vm_fuzz.o build/c_shim_fuzz.o $(CREF_FUZZ_OBJS) -o $@

fuzz-smoke: build/core-harness.elf build/fuzz-core
	rm -rf build/fuzz-work
	cp -r fuzz/corpus build/fuzz-work
	./build/fuzz-core build/fuzz-work -print_funcs=0 -max_total_time=$(FUZZ_TIME) -max_len=1024 -print_final_stats=1
	rm -rf build/fuzz-work

build/test-lan-rx: scripts/test-lan-rx.c board/mps2-an385/lan_frame.h | build
	$(CLANG) -Wall -Wextra -Werror -Iboard/mps2-an385 -o $@ scripts/test-lan-rx.c

# ================================================================
# W5500-EVB-Pico (RP2040 Cortex-M0+ + W5500 SPI0 MACRAW, UF2)
# ================================================================
PICO_DIR := build/w5500-evb-pico
STATIC_IP ?=
IP ?= 192.168.1.50
MASK ?= 255.255.255.0
GW ?= 192.168.1.1
MAC ?=

PICO_NET_DEFS :=
ifeq ($(STATIC_IP),1)
PICO_IPV4_ERR := $(shell python3 -c 'import re, sys; vals = list(zip(["IP", "MASK", "GW"], sys.argv[1:])); bad = [k + "=" + repr(v) for k, v in vals if not re.fullmatch(r"(0|[1-9][0-9]{0,2})(\.(0|[1-9][0-9]{0,2})){3}", v) or any(int(o) > 255 for o in v.split("."))]; m = 0 if bad else sum(int(o) << (24 - 8 * i) for i, o in enumerate(sys.argv[2].split("."))); inv = (~m) & 0xFFFFFFFF; print("invalid IPv4 setting: " + ", ".join(bad) + " (expected a.b.c.d with 0..255)") if bad else (print("invalid MASK=" + repr(sys.argv[2]) + " (expected contiguous non-zero netmask, e.g. 255.255.255.0)") if m == 0 or (inv & (inv + 1)) != 0 else None)' '$(IP)' '$(MASK)' '$(GW)')
ifneq ($(PICO_IPV4_ERR),)
$(error $(PICO_IPV4_ERR))
endif
PICO_IP_PARTS := $(subst ., ,$(IP))
PICO_MASK_PARTS := $(subst ., ,$(MASK))
PICO_GW_PARTS := $(subst ., ,$(GW))
PICO_NET_DEFS += -DBOARD_STATIC_IP \
	-DBOARD_IP_0=$(word 1,$(PICO_IP_PARTS)) -DBOARD_IP_1=$(word 2,$(PICO_IP_PARTS)) \
	-DBOARD_IP_2=$(word 3,$(PICO_IP_PARTS)) -DBOARD_IP_3=$(word 4,$(PICO_IP_PARTS)) \
	-DBOARD_MASK_0=$(word 1,$(PICO_MASK_PARTS)) -DBOARD_MASK_1=$(word 2,$(PICO_MASK_PARTS)) \
	-DBOARD_MASK_2=$(word 3,$(PICO_MASK_PARTS)) -DBOARD_MASK_3=$(word 4,$(PICO_MASK_PARTS)) \
	-DBOARD_GW_0=$(word 1,$(PICO_GW_PARTS)) -DBOARD_GW_1=$(word 2,$(PICO_GW_PARTS)) \
	-DBOARD_GW_2=$(word 3,$(PICO_GW_PARTS)) -DBOARD_GW_3=$(word 4,$(PICO_GW_PARTS))
endif
ifneq ($(MAC),)
PICO_MAC_ERR := $(shell python3 -c 'import re, sys; m = sys.argv[1]; print("invalid MAC=" + repr(m) + " (expected six colon-separated hex bytes, e.g. 02:4d:55:52:4f:02)") if not re.fullmatch(r"[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}", m) else None' '$(MAC)')
ifneq ($(PICO_MAC_ERR),)
$(error $(PICO_MAC_ERR))
endif
PICO_MAC_PARTS := $(subst :, ,$(MAC))
PICO_NET_DEFS += \
	-DBOARD_MAC_0=0x$(word 1,$(PICO_MAC_PARTS)) -DBOARD_MAC_1=0x$(word 2,$(PICO_MAC_PARTS)) \
	-DBOARD_MAC_2=0x$(word 3,$(PICO_MAC_PARTS)) -DBOARD_MAC_3=0x$(word 4,$(PICO_MAC_PARTS)) \
	-DBOARD_MAC_4=0x$(word 5,$(PICO_MAC_PARTS)) -DBOARD_MAC_5=0x$(word 6,$(PICO_MAC_PARTS))
endif

PICO_TARGET := --target=thumbv6m-none-eabi -mcpu=cortex-m0plus -mthumb
PICO_FREESTANDING := -ffreestanding -fno-builtin -nostdlib -nostdinc \
	-Iboard/include -Iboard/w5500-evb-pico -Iboard -Icore -Ithird_party -Ithird_party/lwip/src/include
PICO_CFLAGS := $(PICO_TARGET) $(PICO_FREESTANDING) $(OPT) $(PICO_NET_DEFS) -Wall -Wextra -Werror
PICO_LWIP_CFLAGS := $(PICO_TARGET) $(PICO_FREESTANDING) $(OPT) $(PICO_NET_DEFS) \
	-Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable \
	-Wno-address -Wno-empty-body
PICO_ASFLAGS := -mcpu=cortex-m0plus -mthumb
PICO_LDFLAGS := --gc-sections -z noexecstack -T board/w5500-evb-pico/link.ld -Map=$(PICO_DIR)/http.map
PICO_FLAGS_VAL := $(CLANG)|$(PICO_NET_DEFS)

PICO_LWIP_CORE := $(LWIP_CORE) udp
PICO_LWIP_V4 := $(LWIP_V4) dhcp

PICO_C_OBJS := $(PICO_DIR)/board.mem.o \
	$(PICO_DIR)/board.clock.o $(PICO_DIR)/board.uart.o $(PICO_DIR)/board.systick.o \
	$(PICO_DIR)/board.spi.o $(PICO_DIR)/board.w5500_core.o $(PICO_DIR)/board.w5500.o \
	$(PICO_DIR)/glue.httpd.o $(PICO_DIR)/glue.ws.o \
	$(foreach n,$(PICO_LWIP_CORE),$(PICO_DIR)/lwip.$(n).o) \
	$(foreach n,$(PICO_LWIP_V4),$(PICO_DIR)/lwip.$(n).o) \
	$(PICO_DIR)/lwip.ethernet.o

PICO_OBJS := $(PICO_DIR)/board.boot2.o $(PICO_DIR)/board.startup.o \
	build/board.aeabi.o $(PICO_DIR)/board.aeabi_div.o build/glue.abi.o \
	$(CORE_OBJS) $(PICO_C_OBJS)

$(PICO_DIR): | build
	mkdir -p $(PICO_DIR)

$(PICO_DIR)/flags.stamp: FORCE | $(PICO_DIR)
	@printf '%s\n' "$(PICO_FLAGS_VAL)" > $@.tmp
	@if cmp -s $@.tmp $@ 2>/dev/null; then rm -f $@.tmp; else mv $@.tmp $@; rm -f $(PICO_C_OBJS) $(PICO_DIR)/http.elf $(PICO_DIR)/http.uf2; fi

$(PICO_DIR)/board.boot2_raw.o: board/w5500-evb-pico/boot2.s | $(PICO_DIR)
	$(AS) $(PICO_ASFLAGS) -o $@ $<

$(PICO_DIR)/board.boot2_raw.bin: $(PICO_DIR)/board.boot2_raw.o
	arm-none-eabi-objcopy -O binary $< $@

$(PICO_DIR)/board.boot2_padded.s: $(PICO_DIR)/board.boot2_raw.bin scripts/pad-boot2.py
	python3 scripts/pad-boot2.py $< $@

$(PICO_DIR)/board.boot2.o: $(PICO_DIR)/board.boot2_padded.s
	$(AS) $(PICO_ASFLAGS) -o $@ $<

$(PICO_DIR)/board.startup.o: board/w5500-evb-pico/startup.s | $(PICO_DIR)
	$(AS) $(PICO_ASFLAGS) -o $@ $<

$(PICO_DIR)/board.aeabi_div.o: board/w5500-evb-pico/aeabi_div.s | $(PICO_DIR)
	$(AS) $(ASFLAGS) -o $@ $<

$(PICO_DIR)/board.mem.o: board/mem.c $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/board.clock.o: board/w5500-evb-pico/clock.c board/w5500-evb-pico/rp2040.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/board.uart.o: board/w5500-evb-pico/uart.c board/w5500-evb-pico/rp2040.h board/board.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/board.systick.o: board/w5500-evb-pico/systick.c board/w5500-evb-pico/rp2040.h board/board.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/board.spi.o: board/w5500-evb-pico/spi.c board/w5500-evb-pico/rp2040.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/board.w5500_core.o: board/w5500-evb-pico/w5500_core.c board/w5500-evb-pico/w5500_core.h board/w5500-evb-pico/w5500_frame.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/board.w5500.o: board/w5500-evb-pico/w5500.c board/w5500-evb-pico/w5500_core.h board/w5500-evb-pico/w5500_frame.h board/w5500-evb-pico/rp2040.h board/w5500-evb-pico/lwipopts.h board/board.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/glue.httpd.o: glue/httpd.c glue/ws.h core/muro_limits.h board/board.h board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/glue.ws.o: glue/ws.c glue/ws.h core/muro_limits.h board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.%.o: third_party/lwip/src/core/%.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.etharp.o: third_party/lwip/src/core/ipv4/etharp.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.icmp.o: third_party/lwip/src/core/ipv4/icmp.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.ip4.o: third_party/lwip/src/core/ipv4/ip4.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.ip4_addr.o: third_party/lwip/src/core/ipv4/ip4_addr.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.dhcp.o: third_party/lwip/src/core/ipv4/dhcp.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/lwip.ethernet.o: third_party/lwip/src/netif/ethernet.c board/w5500-evb-pico/lwipopts.h $(PICO_DIR)/flags.stamp | $(PICO_DIR)
	$(CLANG) $(PICO_LWIP_CFLAGS) -c $< -o $@

$(PICO_DIR)/http.elf: $(PICO_OBJS) board/w5500-evb-pico/link.ld | $(PICO_DIR)
	$(LD) $(PICO_LDFLAGS) -o $@ $(PICO_OBJS)

$(PICO_DIR)/http.uf2: $(PICO_DIR)/http.elf scripts/elf2uf2.py
	python3 scripts/elf2uf2.py $(PICO_DIR)/http.elf $@

pico: $(PICO_DIR)/http.uf2

size-pico: $(PICO_DIR)/http.elf
	sh scripts/size-report.sh $(PICO_DIR)/http.elf $(PICO_DIR)/http.map /dev/null

$(PICO_DIR)/test-w5500: scripts/test-w5500.c board/w5500-evb-pico/w5500_core.c board/w5500-evb-pico/w5500_core.h board/w5500-evb-pico/w5500_frame.h | $(PICO_DIR)
	$(CLANG) -O2 -std=c11 -Wall -Wextra -Werror -Iboard/w5500-evb-pico -o $@ scripts/test-w5500.c board/w5500-evb-pico/w5500_core.c

$(PICO_DIR)/aeabi-div.elf: $(PICO_DIR)/board.aeabi_div.o fuzz/core.ld | $(PICO_DIR)
	$(LD) -z noexecstack -T fuzz/core.ld -o $@ $(PICO_DIR)/board.aeabi_div.o

$(PICO_DIR)/test-aeabi-div: scripts/test-aeabi-div.c fuzz/thumb_vm.c fuzz/thumb_vm.h | $(PICO_DIR)
	$(CLANG) -O2 -std=c11 -Wall -Wextra -Werror -Ifuzz -o $@ scripts/test-aeabi-div.c fuzz/thumb_vm.c

test-pico: pico size-pico $(PICO_DIR)/test-w5500 $(PICO_DIR)/aeabi-div.elf $(PICO_DIR)/test-aeabi-div
	$(PICO_DIR)/test-w5500
	$(PICO_DIR)/test-aeabi-div $(PICO_DIR)/aeabi-div.elf
	python3 scripts/test-rp2040-image.py $(PICO_DIR)/http.elf $(PICO_DIR)/http.uf2

size: build/http.elf
	sh scripts/size-report.sh

clean:
	rm -rf build
