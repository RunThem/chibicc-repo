# The allocator build switch (libcp/allocator.h): the default build
# selects the C library allocator. A custom build overrides
# ALLOCATOR_CFLAGS with an -include shim header plus the four
# LIBCP_* macros and leaves LIBCP_DEFAULT_ALLOCATOR undefined.
ALLOCATOR_CFLAGS ?= -DLIBCP_DEFAULT_ALLOCATOR
# 库对象可以看见内部伞头 (libcp/src); 驱动器对象与驱动器头 (main.c /
# codegen.c / driver.h / driver-util.h) 只允许公共 include. 两者都带
# ALLOCATOR_CFLAGS: 驱动器包含公共伞头, 分配器配置必须与库一致.
# test/driver-seam.sh 用 public-only 路径重编驱动器对象, 锁住第二个约束.
BASE_CFLAGS=-std=c11 -g -fno-common -Wall -Wno-switch
LIB_CFLAGS=$(BASE_CFLAGS) $(ALLOCATOR_CFLAGS) -Ilibcp/include -Ilibcp/src
DRIVER_CFLAGS=$(BASE_CFLAGS) $(ALLOCATOR_CFLAGS) -Ilibcp/include
CFLAGS=$(LIB_CFLAGS)

# Keep VERSION in sync with LIBCP_VERSION in the public umbrella.
VERSION=0.3.0
PREFIX ?= /usr/local
DESTDIR ?=
INSTALL ?= install

LIB_DIR=libcp/src
LIB_SRCS=$(wildcard $(LIB_DIR)/*.c)
LIB_OBJS=$(LIB_SRCS:.c=.o)
LIB_HDR=$(LIB_DIR)/libcp.h
DRIVER_SRCS=main.c codegen.c
DRIVER_OBJS=$(DRIVER_SRCS:.c=.o)
DRIVER_HDRS=driver.h driver-util.h
PUBLIC_HDRS=$(wildcard libcp/include/libcp/*.h)

# clang-format scope: the library (sources and headers) plus the driver.
# Tests and tools are deliberately out of scope.
FMT_SRCS=$(LIB_SRCS) $(LIB_HDR) $(PUBLIC_HDRS) $(DRIVER_SRCS) $(DRIVER_HDRS)

TEST_SRCS=$(wildcard test/*.c)
TESTS=$(TEST_SRCS:.c=.exe)

# 前端 benchmark: 独立 -O2 构建与分配器 shim, 不进入
# all / test / install. BENCH_CFLAGS 刻意不含 ALLOCATOR_CFLAGS: 库对象
# 必须走 bench/alloc_shim.h 的四个宏, 而不是 LIBCP_DEFAULT_ALLOCATOR.
BENCH_CFLAGS=-std=c11 -O2 -g -fno-common -Wall -Wno-switch \
  -D_POSIX_C_SOURCE=200809L -Ilibcp/include -Ilibcp/src \
  -include bench/alloc_shim.h
BENCH_OBJS=$(LIB_SRCS:$(LIB_DIR)/%.c=bench/obj/%.o)

# Linux also builds the shared library (PLAN L3.3b); macOS only promises
# the archive.
ifeq ($(shell uname -s),Linux)
ALL=chibicc libcp.so
CHECK_LIBS=libcp.a libcp.so
else
ALL=chibicc
CHECK_LIBS=libcp.a
endif

all: $(ALL)

# Stage 1

chibicc: libcp.a $(DRIVER_OBJS)
	$(CC) $(CFLAGS) -o $@ $(DRIVER_OBJS) libcp.a $(LDFLAGS)

libcp.a: $(LIB_OBJS)
	$(AR) rcs $@ $^

# The shared library (PLAN L3.3b): Linux only, PIC objects built with
# hidden visibility, D7 exported through LIBCP_API. macOS only
# promises the archive.
ifeq ($(shell uname -s),Linux)
libcp.so.0: $(LIB_SRCS:.c=.pic.o)
	$(CC) $(CFLAGS) -shared -Wl,-soname,libcp.so.0 -o $@ $^

libcp.so: libcp.so.0
	ln -sf libcp.so.0 $@

%.pic.o: %.c $(LIB_HDR) $(PUBLIC_HDRS)
	$(CC) $(LIB_CFLAGS) -fPIC -fvisibility=hidden -c -o $@ $<
endif

# 库对象与驱动器对象的编译规则分开: 前者带内部 include, 后者只带
# 公共 include. 误加内部 include 会在构建期和 test/driver-seam.sh 同时失败.
$(LIB_OBJS): $(LIB_DIR)/%.o: $(LIB_DIR)/%.c $(LIB_HDR) $(PUBLIC_HDRS)
	$(CC) $(LIB_CFLAGS) -c -o $@ $<

$(DRIVER_OBJS): %.o: %.c $(DRIVER_HDRS) $(PUBLIC_HDRS)
	$(CC) $(DRIVER_CFLAGS) -c -o $@ $<

test/%.exe: chibicc test/%.c test/common test/test.h
	./chibicc -Iinclude -Itest -c -o test/$*.o test/$*.c
	$(CC) -pthread -o $@ test/$*.o -xc test/common

# The CST formatter MVP (PLAN-l5 W4): the library's first real consumer,
# built against libcp.a through the public headers only. The target is
# fmt-tool because `fmt` is the binary it produces.
fmt-tool: libcp.a tools/fmt.c
	$(CC) $(CFLAGS) -o fmt tools/fmt.c libcp.a

# Source formatting with the repo-root .clang-format, over libcp/ and the
# driver only (never test/). It is named `format`, not `fmt`, because
# `fmt` is the formatter binary.
#
# The major version has a floor, not an exact pin: clang-format output is
# not stable across major releases, and this tree was formatted under
# version 20 (the header in .clang-format). Both targets refuse anything
# older and accept newer majors for local use. Newer majors can align
# continuation lines differently (23 does), so a tree formatted with one
# may fail the gate CI runs, which still installs the 20.1.8 release (see
# .github/workflows/format.yml). `format` stays a developer convenience
# and skips silently when clang-format is missing; `format-check` is the
# read-only gate and fails instead.
# Two passes: the first realigns trailing comment continuation lines that
# hold non-ASCII text, the second settles them, so a rerun is a no-op.
CLANG_FORMAT ?= clang-format
CLANG_FORMAT_VERSION ?= 20

format:
	@command -v $(CLANG_FORMAT) >/dev/null 2>&1 || { \
	  echo "format: $(CLANG_FORMAT) not found, $(words $(FMT_SRCS)) files left untouched"; exit 0; }
	@v=$$($(CLANG_FORMAT) --version | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -n 1); \
	  major=$${v%%.*}; \
	  [ -n "$$major" ] && [ "$$major" -ge $(CLANG_FORMAT_VERSION) ] || { \
	    echo "format: clang-format $(CLANG_FORMAT_VERSION) or newer required, found: $$($(CLANG_FORMAT) --version)"; exit 1; }
	$(CLANG_FORMAT) -i --style=file $(FMT_SRCS)
	$(CLANG_FORMAT) -i --style=file $(FMT_SRCS)

format-check:
	@command -v $(CLANG_FORMAT) >/dev/null 2>&1 || { \
	  echo "format-check: $(CLANG_FORMAT) not found (clang-format $(CLANG_FORMAT_VERSION) or newer required)"; exit 1; }
	@v=$$($(CLANG_FORMAT) --version | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -n 1); \
	  major=$${v%%.*}; \
	  [ -n "$$major" ] && [ "$$major" -ge $(CLANG_FORMAT_VERSION) ] || { \
	    echo "format-check: clang-format $(CLANG_FORMAT_VERSION) or newer required, found: $$($(CLANG_FORMAT) --version)"; exit 1; }
	$(CLANG_FORMAT) --dry-run --Werror --style=file $(FMT_SRCS)

# The C-to-C printer (PLAN-c2c): a regression gate over layer 3, run by
# make test / make test-stage2 only. It is not part of `all` and not
# installed; test/c2c.sh uses it to prove the layer-3 tree regenerates a
# compilable TU (golden bytes, normalized AST, byte-identical -S).
c2c: libcp.a tools/c2c.c
	$(CC) $(CFLAGS) -o $@ tools/c2c.c libcp.a

# 前端 benchmark: bench-tool 只构建, bench 构建并运行 bench/run.sh(仅
# Linux, 由脚本自己守卫). 库对象编到 bench/obj, 归档为
# bench/libcp_bench.a; harness 链接 bench/libcp-bench.
bench/obj/%.o: $(LIB_DIR)/%.c $(LIB_HDR) $(PUBLIC_HDRS) bench/alloc_shim.h
	mkdir -p $(@D)
	$(CC) $(BENCH_CFLAGS) -c -o $@ $<

bench/obj/alloc_shim.o: bench/alloc_shim.c bench/alloc_shim.h
	mkdir -p $(@D)
	$(CC) $(BENCH_CFLAGS) -c -o $@ $<

bench/libcp_bench.a: $(BENCH_OBJS) bench/obj/alloc_shim.o
	$(AR) rcs $@ $^

bench/libcp-bench: bench/bench.c bench/libcp_bench.a
	$(CC) $(BENCH_CFLAGS) -o $@ bench/bench.c bench/libcp_bench.a

bench-tool: bench/libcp-bench

bench: bench-tool
	BENCH_CFLAGS='$(BENCH_CFLAGS)' bench/run.sh

test: $(TESTS)
	test/docs-links.sh
	test/style.sh
	test/docs-facts.sh
	test/driver-seam.sh "$(CC)"
	for i in $^; do echo $$i; ./$$i || exit 1; echo; done
	test/driver.sh ./chibicc
	test/diagnostic.sh ./chibicc
	test/warning.sh ./chibicc
	test/shape.sh ./chibicc
	test/invariant.sh "$(CC)"
	test/ast.sh ./chibicc
	test/trivia.sh ./chibicc
	test/cst.sh ./chibicc
	test/cst-stats.sh ./chibicc
	test/expand.sh ./chibicc
	test/library.sh
	test/coord.sh
	test/allocator.sh
	test/self-test.sh
	test/outside.sh
	LIBCP_LIB="$(CURDIR)/libcp.a" test/context-audit.sh --strict
	test/boundary.sh --strict
	test/sema-boundary.sh
	$(MAKE) fmt-tool
	test/fmt.sh ./chibicc ./fmt
	$(MAKE) c2c
	test/c2c.sh ./chibicc ./c2c

test-all: test test-stage2

# The public-surface gate (PLAN L3.1d): header self-containment, a
# consumer that sees only libcp/include, the symbol checks, and the
# install / pkg-config layout (L3.3c).
check-library: $(CHECK_LIBS) libcp.pc
	test/library.sh
	test/coord.sh
	test/allocator.sh
	test/public-api.sh
	test/install.sh

# The implicit-context gate (PLAN-explicit-context E10): the library has
# no thread-local accessor, and codegen carries no context pointer of its
# own. Run by test and available on its own.
check-context: libcp.a
	LIBCP_LIB="$(CURDIR)/libcp.a" test/context-audit.sh --strict

# 错误边界闸门 (spec #77): 公共入口要么配 ENTER/LEAVE 边界, 要么在脚本
# 白名单里带一行理由; 单出口; setjmp 与 exit( 的出现点被锁死; libcp/src
# 禁 cleanup attribute (自举编译器会忽略它). --self-test 证明每条规则能红.
check-boundary:
	test/boundary.sh --strict

# 风格闸门: 全部 tracked 文本文件不得含中文标点, HEAD 提交信息须为大写
# 开头, 无结尾句号的纯 ASCII.
check-style:
	test/style.sh

# Stage 2

STAGE2_LIB_OBJS=$(LIB_SRCS:$(LIB_DIR)/%.c=stage2/$(LIB_DIR)/%.o)
STAGE2_LIB_FLAGS=$(ALLOCATOR_CFLAGS) -Ilibcp/include -Ilibcp/src
STAGE2_DRIVER_FLAGS=$(ALLOCATOR_CFLAGS) -Ilibcp/include

stage2/chibicc: stage2/libcp.a $(DRIVER_OBJS:%=stage2/%)
	$(CC) $(CFLAGS) -o $@ $(DRIVER_OBJS:%=stage2/%) stage2/libcp.a $(LDFLAGS)

stage2/libcp.a: $(STAGE2_LIB_OBJS)
	$(AR) rcs $@ $^

# 与 stage 1 同一拆分: 库对象经过内部 include, 驱动器对象只用公共 include.
$(STAGE2_LIB_OBJS): stage2/$(LIB_DIR)/%.o: $(LIB_DIR)/%.c chibicc $(LIB_HDR) $(PUBLIC_HDRS)
	mkdir -p $(@D)
	./chibicc $(STAGE2_LIB_FLAGS) -c -o $@ $<

stage2/main.o stage2/codegen.o: stage2/%.o: %.c chibicc $(DRIVER_HDRS) $(PUBLIC_HDRS)
	mkdir -p $(@D)
	./chibicc $(STAGE2_DRIVER_FLAGS) -c -o $@ $<

stage2/test/%.exe: stage2/chibicc test/%.c test/common test/test.h
	mkdir -p stage2/test
	./stage2/chibicc -Iinclude -Itest -c -o stage2/test/$*.o test/$*.c
	$(CC) -pthread -o $@ stage2/test/$*.o -xc test/common

# The formatter against the self-hosted library archive.
stage2/fmt: stage2/libcp.a tools/fmt.c
	$(CC) $(CFLAGS) -o $@ tools/fmt.c stage2/libcp.a

# The same gate against the self-hosted archive.
stage2/c2c: stage2/libcp.a tools/c2c.c
	$(CC) $(CFLAGS) -o $@ tools/c2c.c stage2/libcp.a

test-stage2: libcp.a stage2/libcp.a $(TESTS:test/%=stage2/test/%)
	test/driver-seam.sh ./stage2/chibicc "-I$(CURDIR)/include"
	for i in $(TESTS:test/%=stage2/test/%); do echo $$i; ./$$i || exit 1; echo; done
	test/driver.sh ./stage2/chibicc
	test/diagnostic.sh ./stage2/chibicc
	test/warning.sh ./stage2/chibicc
	test/shape.sh ./stage2/chibicc
	LIBCP_LIB="$(CURDIR)/stage2/libcp.a" test/invariant.sh ./stage2/chibicc "-I$(CURDIR)/include"
	test/ast.sh ./stage2/chibicc
	test/trivia.sh ./stage2/chibicc
	test/cst.sh ./stage2/chibicc
	test/cst-stats.sh ./stage2/chibicc
	test/expand.sh ./stage2/chibicc
	LIBCP_LIB="$(CURDIR)/stage2/libcp.a" test/library.sh
	LIBCP_LIB="$(CURDIR)/stage2/libcp.a" test/coord.sh
	LIBCP_LIB="$(CURDIR)/stage2/libcp.a" test/self-test.sh
	LIBCP_LIB="$(CURDIR)/stage2/libcp.a" test/public-api.sh
	LIBCP_LIB="$(CURDIR)/stage2/libcp.a" test/outside.sh
	$(MAKE) stage2/fmt
	test/fmt.sh ./stage2/chibicc ./stage2/fmt
	$(MAKE) stage2/c2c
	test/c2c.sh ./stage2/chibicc ./stage2/c2c

# Packaging (PLAN L3.3c).

libcp.pc: libcp.pc.in
	sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@VERSION@|$(VERSION)|g' $< > $@

install: all
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/include/libcp
	$(INSTALL) -m 644 $(PUBLIC_HDRS) $(DESTDIR)$(PREFIX)/include/libcp
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/lib
	$(INSTALL) -m 644 libcp.a $(DESTDIR)$(PREFIX)/lib
ifeq ($(shell uname -s),Linux)
	$(INSTALL) -m 755 libcp.so.0 $(DESTDIR)$(PREFIX)/lib
	ln -sf libcp.so.0 $(DESTDIR)$(PREFIX)/lib/libcp.so
endif
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/lib/pkgconfig
	sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@VERSION@|$(VERSION)|g' \
	  libcp.pc.in > libcp.pc.tmp
	$(INSTALL) -m 644 libcp.pc.tmp \
	  $(DESTDIR)$(PREFIX)/lib/pkgconfig/libcp.pc
	rm -f libcp.pc.tmp
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/share/licenses/libcp
	$(INSTALL) -m 644 LICENSE $(DESTDIR)$(PREFIX)/share/licenses/libcp

# Misc.

clean:
	rm -rf chibicc fmt c2c libcp.a libcp.so libcp.so.0 libcp.pc libcp.pc.tmp tmp* $(TESTS) test/*.s test/*.exe stage2 bench/obj bench/libcp_bench.a bench/libcp-bench
	find * -type f '(' -name '*~' -o -name '*.o' ')' -exec rm {} ';'

# Docker (amd64 Linux) 测试环境: 本机是 macOS ARM64, chibicc 生成的 x86-64 代码
# 无法在本机汇编/运行, 完整测试集经由 OrbStack 的 Rosetta 在 amd64 容器中运行.
# 实测 tcc 的 -run/bcheck 运行时(SIGSEGV)只认 overlayfs: 在 virtiofs 挂载路径
# 或 docker volume(ext4)上都会崩溃, 失败点还会漂移(tinycc 112_backtrace).
# 因此仓库只读挂载, 源码拷贝到容器可写层(/work)后构建运行; 这同时保证本机的
# darwin 构建产物不受影响.

THIRDPARTY ?= tinycc libpng git sqlite cpython

# 拷贝源码到容器可写层(排除本机构建产物与 thirdparty 缓存)
BOOT = mkdir -p /work && tar -C /src --exclude=./.git --exclude=./.cache --exclude=./.codegraph --exclude=./thirdparty --exclude=./chibicc --exclude=./libcp.a --exclude="./libcp.so*" --exclude=./stage2 --exclude=./compile_commands.json --exclude=./test/*.exe --exclude="*.o" --exclude="*.s" -cf - . | tar -C /work -xf -

docker-image:
	docker build --platform linux/amd64 -t chibicc:amd64 .

docker-test: docker-image
	docker run --rm --platform linux/amd64 -v $(CURDIR):/src:ro chibicc:amd64 \
	  bash -c '$(BOOT) && cd /work && make -j$$(nproc) test-all'

# 默认依次跑五个 thirdparty 脚本(由小到大), 可用 THIRDPARTY=git 或
# THIRDPARTY="git sqlite" 选择子集. tinycc 实测约 15 s; git/sqlite/cpython
# 的测试套件需要数小时, 首次运行还需要网络 clone. clone 缓存保存在仓库的
# thirdparty/ 目录(已被 .gitignore 忽略), 容器启动时拷入本地盘, 结束后同步回.
# test/thirdparty/make 会在 PATH 中拦截 tinycc 的 make test, 跳过 Rosetta 下
# 不稳定的 106_pthread/112_backtrace/113_btdll 三个用例(详见该文件注释).

docker-test-thirdparty: docker-image
	docker run --rm --platform linux/amd64 -v $(CURDIR):/src chibicc:amd64 \
	  bash -c '$(BOOT) && mkdir -p /work/thirdparty && cd /work && chmod +x /work/test/thirdparty/make && export PATH=/work/test/thirdparty:$$PATH && make -j$$(nproc) chibicc || exit 1; rc=0; for t in $(THIRDPARTY); do echo "=== thirdparty: $$t ==="; [ -d /src/thirdparty/$$t ] && cp -a /src/thirdparty/$$t /work/thirdparty/; bash test/thirdparty/$$t.sh || { echo "thirdparty/$$t.sh FAILED"; rc=1; }; mkdir -p /src/thirdparty && cp -an /work/thirdparty/$$t /src/thirdparty/ 2>/dev/null; done; exit $$rc'

# 同一个 thirdparty 脚本集的本地版(devcontainer 就是这类环境: x86_64 Linux,
# chibicc 生成的 x86-64 汇编直接由 as/ld 消费, 不需要容器). 与 docker 版的两点
# 差别, 都是故意的:
# 1. 不把 test/thirdparty 放进 PATH - 那里的 make shim 只为 Rosetta 跳过
#    106_pthread/112_backtrace/113_btdll 三个用例, 真 x86-64 上应让它们真跑;
#    tinycc.sh 首行的 git reset --hard 会恢复此前被 shim 删掉的三个源文件.
# 2. 不把源码拷到 /work - overlayfs 只对 tcc 的 -run/bcheck 运行时必要(见上),
#    与原生执行无关.
# 仅在 x86-64 Linux 上有意义, 其它平台报错并指向 docker-test-thirdparty.
# 用法: make test-thirdparty THIRDPARTY=tinycc (或 "git sqlite", 默认全跑).
test-thirdparty: chibicc
	@[ "$$(uname -s)/$$(uname -m)" = "Linux/x86_64" ] || { \
	  echo "test-thirdparty: 需要 x86-64 Linux (本机 $$(uname -s)/$$(uname -m)); 请改用 make docker-test-thirdparty"; exit 1; }
	@bad=`find thirdparty -mindepth 1 ! -user $$(id -un) -print -quit 2>/dev/null`; [ -z "$$bad" ] || { \
	  echo "test-thirdparty: $$bad 属于其它用户 - docker-test-thirdparty 以 root 回写 clone 缓存, 先跑:"; \
	  echo "  sudo chown -R $$(id -un):$$(id -gn) thirdparty"; exit 1; }
	@rc=0; for t in $(THIRDPARTY); do echo "=== thirdparty: $$t ==="; \
	  bash test/thirdparty/$$t.sh || { echo "thirdparty/$$t.sh FAILED"; rc=1; }; done; exit $$rc

# 汇编快照(拆分线的等价性基线): 在 docker 内构建 chibicc 后对全部 test/*.c
# 跑 ./chibicc -S, 把 .s 存档到 .cache/snapshot(已被 .gitignore 忽略).
# 每步重构结束跑 docker-snapshot-diff, 与基线逐字节 diff, 防行为回归;
# 基线需要重置时(如刻意的行为变化提交后)跑 docker-snapshot.
# 快照在容器内生成: 本机没有 x86-64 Linux 的系统头, -S 需要它们做预处理.

# 容器内构建 chibicc 并生成快照, 以 tar 流输出到 stdout, 由宿主机解包.
# 快照用固定值覆盖 __TIMESTAMP__/__DATE__/__TIME__: test/macro.c 会把它们编进
# 字符串字面量, 时钟值会让逐字节 diff 每次都失败. 固定值格式与内置宏一致
# (11/8/24 字符), 不影响 macro.c 的 strlen 断言; 行为测试(docker-test)不受影响.
SNAPSHOT_DATEFLAGS = -D__TIMESTAMP__="\"Mon Jan  1 00:00:00 2024\"" -D__DATE__="\"Jan  1 2024\"" -D__TIME__="\"00:00:00\""

SNAPSHOT_RUN = docker run --rm --platform linux/amd64 -v $(CURDIR):/src:ro chibicc:amd64 \
  bash -c '$(BOOT) && cd /work && make -j$$(nproc) chibicc >&2 && mkdir snapshot \
    && for f in test/*.c; do ./chibicc -Iinclude -Itest $(SNAPSHOT_DATEFLAGS) -S -o snapshot/$$(basename $$f .c).s $$f || exit 1; done \
    && tar -C /work -cf - snapshot'

docker-snapshot: docker-image
	@mkdir -p .cache && rm -rf .cache/snapshot
	@$(SNAPSHOT_RUN) | tar -C .cache -xf -
	@echo "snapshot: `ls .cache/snapshot | wc -l | tr -d ' '` files -> .cache/snapshot"

docker-snapshot-diff: docker-image
	@rm -rf .cache/.snaptmp .cache/snapshot.new && mkdir -p .cache/.snaptmp
	@$(SNAPSHOT_RUN) | tar -C .cache/.snaptmp -xf - \
	  && mv .cache/.snaptmp/snapshot .cache/snapshot.new && rmdir .cache/.snaptmp
	@if [ ! -d .cache/snapshot ]; then rm -rf .cache/snapshot.new; \
	  echo "snapshot diff: no baseline (.cache/snapshot); run 'make docker-snapshot' first"; exit 1; fi
	@rc=0; diff -ru .cache/snapshot .cache/snapshot.new || rc=1; rm -rf .cache/snapshot.new; \
	  [ $$rc -eq 0 ] && echo "snapshot diff: empty" || { echo "snapshot diff: NON-EMPTY (see diff above)"; exit 1; }

# 汇编等价性闸门(原生 Linux 路径): 在 BASE 的临时 worktree 里构建 chibicc,
# 与当前树对同一批 test/*.c 的 -S 产物逐字节比较. 时间宏沿用上面的
# SNAPSHOT_DATEFLAGS. 用法: make asm-diff BASE=<ref>.

asm-diff:
	@[ -n '$(BASE)' ] || { echo "asm-diff: BASE=<ref> required"; exit 2; }
	@tools/asm-diff.sh '$(BASE)' $(SNAPSHOT_DATEFLAGS)

.PHONY: all fmt-tool format test clean test-stage2 test-all test-thirdparty asm-diff check-library check-context check-boundary check-style install docker-image docker-test docker-test-thirdparty docker-snapshot docker-snapshot-diff bench bench-tool
