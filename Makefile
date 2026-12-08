# Cortex-M3 image. The emitted core is Cortex-M0 Thumb and runs on this core.
# The image links step.s and the three WebSocket books. request.s is emitted
# and not linked. After each WebSocket object is assembled,
# scripts/localize-ws.py hides every text symbol except the glue entry
# points (objcopy -L). has, hasToken, and lower are also defined in step.s
# with different types, so those copies stay local. Literal pools stay
# weak COMDAT and merge. No -z muldefs, and the emitted .s is not edited.
# No arm-none-eabi-gcc: clang compiles C, the GNU assembler assembles the
# books, and arm-none-eabi-ld links.

CLANG ?= clang
TARGET := --target=thumbv7m-none-eabi -mcpu=cortex-m3 -mthumb
# Headers live in board/include. -nostdinc keeps the build off the
# compiler resource directory, which is not the same layout on every clang.
FREESTANDING := -ffreestanding -fno-builtin -nostdlib -nostdinc \
	-Iboard/include -Iboard -Icore -Ithird_party -Ithird_party/lwip/src/include
OPT := -Os -ffunction-sections -fdata-sections -fstack-usage
CFLAGS := $(TARGET) $(FREESTANDING) $(OPT) -Wall -Wextra -Werror
LWIP_CFLAGS := $(TARGET) $(FREESTANDING) $(OPT) \
	-Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable \
	-Wno-address -Wno-empty-body

AS := arm-none-eabi-as
ASFLAGS := -mcpu=cortex-m0 -mthumb
LD := arm-none-eabi-ld
LDFLAGS := --gc-sections -z noexecstack -T board/link.ld -Map=build/http.map

LWIP_CORE := init def inet_chksum ip mem memp netif pbuf stats sys tcp tcp_in tcp_out timeouts
LWIP_V4 := etharp icmp ip4 ip4_addr

OBJS := build/board.startup.o build/board.mem.o build/board.aeabi.o \
	build/board.uart.o build/board.systick.o build/board.lan9118.o \
	build/glue.abi.o build/glue.httpd.o build/glue.ws.o build/core.step.o \
	build/core.ws_utf8.o build/core.ws_frame.o build/core.ws_upgrade.o \
	$(foreach n,$(LWIP_CORE),build/lwip.$(n).o) \
	$(foreach n,$(LWIP_V4),build/lwip.$(n).o) \
	build/lwip.ethernet.o

.PHONY: all run test size clean

all: build/http.elf

build:
	mkdir -p build

build/http.elf: $(OBJS) board/link.ld | build
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

build/core.step.s: core/step.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/step.s $@

build/core.step.o: build/core.step.s
	$(AS) $(ASFLAGS) -o $@ $<

# Localize text symbols the glue does not call. A failed objcopy does not
# replace the previous object: the recipe writes $@.uns and then the result.

build/core.ws_utf8.s: core/ws_utf8.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/ws_utf8.s $@

build/core.ws_frame.s: core/ws_frame.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/ws_frame.s $@

build/core.ws_upgrade.s: core/ws_upgrade.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/ws_upgrade.s $@

build/core.ws_utf8.o: build/core.ws_utf8.s scripts/keep-ws-utf8.txt scripts/localize-ws.py
	$(AS) $(ASFLAGS) -o $@.uns $<
	python3 scripts/localize-ws.py $@.uns $@ scripts/keep-ws-utf8.txt
	rm -f $@.uns

build/core.ws_frame.o: build/core.ws_frame.s scripts/keep-ws-frame.txt scripts/localize-ws.py
	$(AS) $(ASFLAGS) -o $@.uns $<
	python3 scripts/localize-ws.py $@.uns $@ scripts/keep-ws-frame.txt
	rm -f $@.uns

build/core.ws_upgrade.o: build/core.ws_upgrade.s scripts/keep-ws-upgrade.txt scripts/localize-ws.py
	$(AS) $(ASFLAGS) -o $@.uns $<
	python3 scripts/localize-ws.py $@.uns $@ scripts/keep-ws-upgrade.txt
	rm -f $@.uns

build/board.startup.o: board/startup.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build/board.aeabi.o: board/aeabi.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build/glue.abi.o: glue/abi.s | build
	$(AS) $(ASFLAGS) -o $@ $<

build/board.mem.o: board/mem.c | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/board.uart.o: board/uart.c | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/board.systick.o: board/systick.c | build
	$(CLANG) $(CFLAGS) -c $< -o $@

build/board.lan9118.o: board/lan9118.c | build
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

build/test-lan-rx: scripts/test-lan-rx.c board/lan_frame.h | build
	$(CLANG) -Wall -Wextra -Werror -Iboard -o $@ scripts/test-lan-rx.c

size: build/http.elf
	sh scripts/size-report.sh

clean:
	rm -rf build
