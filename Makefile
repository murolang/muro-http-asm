# Cortex-M3 image. The emitted core is Cortex-M0 Thumb and runs on this core.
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
	build/glue.abi.o build/glue.httpd.o build/core.conn.o \
	$(foreach n,$(LWIP_CORE),build/lwip.$(n).o) \
	$(foreach n,$(LWIP_V4),build/lwip.$(n).o) \
	build/lwip.ethernet.o

.PHONY: all run test size size-step clean

all: build/http.elf

build:
	mkdir -p build

build/http.elf: $(OBJS) board/link.ld | build
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

build/core.conn.s: core/conn.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/conn.s $@

build/core.conn.o: build/core.conn.s
	$(AS) $(ASFLAGS) -o $@ $<

build/core.step.s: core/step.s scripts/split-sections.py | build
	python3 scripts/split-sections.py core/step.s $@

build/core.step.o: build/core.step.s
	$(AS) $(ASFLAGS) -o $@ $<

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

build/glue.httpd.o: glue/httpd.c | build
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

# Size check only, not a runnable image. step.s is linked before conn.s with
# stepFact kept live. Both books import the request book, so the shared
# symbols are defined twice; the first definition wins (-z muldefs).
# step.o comes first, so its copies of the shared names win. begin and
# step are defined only in conn.s and still come from conn.o. The result
# is a hybrid of the two books: a size check, not a bound on a wired image.
build/http-step.elf: build/core.step.o $(OBJS) board/link.ld | build
	$(LD) --gc-sections -z noexecstack -z muldefs -u stepFact -T board/link.ld -Map=build/http-step.map -o $@ build/core.step.o $(OBJS)

size-step: build/http-step.elf
	sh scripts/size-report.sh build/http-step.elf build/http-step.map /dev/null

clean:
	rm -rf build
