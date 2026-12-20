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
	build/core.render.o build/core.ws_utf8.o build/core.ws_frame.o \
	build/core.ws_upgrade.o \
	$(foreach n,$(LWIP_CORE),build/lwip.$(n).o) \
	$(foreach n,$(LWIP_V4),build/lwip.$(n).o) \
	build/lwip.ethernet.o

.PHONY: all run test autobahn c-ref diff-test fuzz-smoke size clean FORCE

all: build/http.elf

build:
	mkdir -p build

build/http.elf: $(OBJS) board/link.ld | build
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
	@if cmp -s $@.tmp $@ 2>/dev/null; then rm -f $@.tmp; else mv $@.tmp $@; fi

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
	@if cmp -s $@.tmp $@ 2>/dev/null; then rm -f $@.tmp; else mv $@.tmp $@; fi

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

build/test-lan-rx: scripts/test-lan-rx.c board/lan_frame.h | build
	$(CLANG) -Wall -Wextra -Werror -Iboard -o $@ scripts/test-lan-rx.c

size: build/http.elf
	sh scripts/size-report.sh

clean:
	rm -rf build
