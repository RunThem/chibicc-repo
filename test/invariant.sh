#!/bin/bash
# 不变量故障注入锁 (工单 #59, ADR 0004): verify_shaping 检测力的直接证据.
#
# verify_shaping 常驻所有构建, 不受任何开关控制 (ADR 0004); 一段常驻断言
# 会不会只在从未失败的路径上空转, 靠本脚本给出直接证据: 脚本自行以
# -DCHIBICC_TEST_FAULTS 构建带故障注入的 chibicc (形态仿库层
# LIBCP_TEST_BUILTINS 先例, 注入块仅这个 -D 构建编入, 生产构建零变化),
# 注入点在整形出口与 verify_shaping 之间, 环境变量 CHIBICC_TEST_FAULT 选号
# 1-6, 每号对已整形的树伪造一条人为违例. 六条逐条断言 die 文案
# (internal compiler error: shaping invariant N (短名), 编号与短名与
# codegen.c 文件头共引) 命中并以失败退出; 文案锁风格仿 test/diagnostic.sh:
# 编译器参数与期望 stderr 原文并给, 逐字节 diff.
#
# 归属语义一并锁住: i01 与 i06 伪造的是同一条复合赋值残留, 节点路径归
# postorder, 初始化器树内归 init-explicit; i05 伪造的是宿主函数体内可抵达
# 的函数定义记录, 一律归 shape-once. 控制样例锁另一面: 未选号时注入不做
# 任何事, 普通编译照常成功.
#
# 用法: test/invariant.sh [objcc] [extra-include-flags] (由 make test 与
# make test-stage2 调用; make test 传宿主 cc, make test-stage2 传
# ./stage2/chibicc 与 -I<repo>/include - 自举编译器的引导头按 argv[0]
# 推导路径, 从 stage2/ 运行时找不到仓库的 include/, 与
# test/driver-seam.sh 的同一参数同因 - 并以 LIBCP_LIB 指向自举归档,
# 注入代码由此经过自举编译器编译一遍. 链接始终用宿主 cc, 与 stage2
# 构建自身的链接方式一致.)

set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
objcc=${1:-${CC:-cc}}
extra=${2:-}
linkcc=${CC:-cc}
lib=${LIBCP_LIB:-$root/libcp.a}

# 带路径的对象编译器解析为绝对路径: 锁循环会 cd 进临时目录.
case "$objcc" in
    */*) objcc="$(cd "$(dirname "$objcc")" && pwd)/$(basename "$objcc")" ;;
esac

if [ ! -f "$lib" ]; then
    echo "invariant: $lib is missing; run make libcp.a" >&2
    exit 1
fi

tmp=`mktemp -d /tmp/chibicc-inv-XXXXXX`
trap 'rm -rf $tmp' INT TERM HUP EXIT

# ---- 构建故障注入二进制: 注入块仅 -DCHIBICC_TEST_FAULTS 构建编入 ----

flags="-std=c11 -Wall -Wno-switch -DLIBCP_DEFAULT_ALLOCATOR -DCHIBICC_TEST_FAULTS -I$root/libcp/include $extra"
"$objcc" $flags -c "$root/main.c" -o "$tmp/main.o"
"$objcc" $flags -c "$root/codegen.c" -o "$tmp/codegen.o"
"$linkcc" -o "$tmp/chibicc" "$tmp/main.o" "$tmp/codegen.o" "$lib"
chibicc="$tmp/chibicc"

names=""

# snippet <name>: 后随 heredoc 为触发该违例的源码片段.
snippet() {
    names="$names $1"
    cat > "$tmp/$1.c"
}

# expect <name>: 后随 heredoc 为期望的 stderr 原文(逐字节).
expect() {
    cat > "$tmp/$1.expected"
}

# ---- 六条人为违例 (编号与短名与 codegen.c 文件头共引) ----

# 1 postorder: 逃过改写的复合赋值残留留在节点路径上.
snippet i01_postorder <<'SNIP'
int main() { int x; x = 1; return x; }
SNIP

expect i01_postorder <<'WANT'
i01_postorder.c:1: int main() { int x; x = 1; return x; }
                                         ^ internal compiler error: shaping invariant 1 (postorder)
WANT

# 2 label-order: 控制节点的 brk 标签被抹去, break 失去解析目标.
snippet i02_label_order <<'SNIP'
int main() { int x = 0; while (x) x = 1; return x; }
SNIP

expect i02_label_order <<'WANT'
i02_label_order.c:1: int main() { int x = 0; while (x) x = 1; return x; }
                                             ^ internal compiler error: shaping invariant 2 (label-order)
WANT

# 3 per-fn-slots: 一个函数的局部引用改指另一个函数的局部, 槽归属
# 错误函数.
snippet i03_per_fn_slots <<'SNIP'
int a() { int p; return p; }
int main() { int x; x; return 0; }
SNIP

expect i03_per_fn_slots <<'WANT'
i03_per_fn_slots.c:2: int main() { int x; x; return 0; }
                                          ^ internal compiler error: shaping invariant 3 (per-fn-slots)
WANT

# 4 no-reentry: switch 的 case 链头挂回自身形成环, 发射器沿环无限发射.
snippet i04_no_reentry <<'SNIP'
int main() { int x = 1; switch (x) { case 1: x = 2; break; } return x; }
SNIP

expect i04_no_reentry <<'WANT'
i04_no_reentry.c:1: int main() { int x = 1; switch (x) { case 1: x = 2; break; } return x; }
                                            ^ internal compiler error: shaping invariant 4 (no-reentry)
WANT

# 5 shape-once: 块内语句链头插入一条函数定义记录, 嵌套函数体可从宿主
# 函数体抵达.
snippet i05_shape_once <<'SNIP'
int main() { int x = 1; return x; }
SNIP

expect i05_shape_once <<'WANT'
i05_shape_once.c:1: int main() { int x = 1; return x; }
                                     ^ internal compiler error: shaping invariant 5 (shape-once)
WANT

# 6 init-explicit: 同一条复合赋值残留伪造在已 resolve 的初始化器树内.
snippet i06_init_explicit <<'SNIP'
int main() { int x = 1; return x; }
SNIP

expect i06_init_explicit <<'WANT'
i06_init_explicit.c:1: int main() { int x = 1; return x; }
                                            ^ internal compiler error: shaping invariant 6 (init-explicit)
WANT

fail=""
count=0

# 控制样例: 未选号时注入不做任何事, 普通编译必须照常成功.
cat > "$tmp/control.c" <<'SNIP'
int main() { int x = 1; return x; }
SNIP
if (cd "$tmp" && "$chibicc" -S -o control.s control.c) 2> "$tmp/control.err"; then
    echo "invariant control (no fault selected) ... passed"
else
    echo "invariant control ... FAILED (clean compile died)"
    cat "$tmp/control.err"
    fail="y"
fi

for n in $names; do
    count=$((count + 1))
    num=$((10#${n:1:2}))
    if (cd "$tmp" && CHIBICC_TEST_FAULT=$num "$chibicc" -S -o "$n.s" "$n.c") 2> "$tmp/$n.actual"; then
        echo "invariant $n ... FAILED (expected a die, got success)"
        fail="y"
        continue
    fi
    if diff -u "$tmp/$n.expected" "$tmp/$n.actual" > "$tmp/$n.diff" 2>&1; then
        echo "invariant $n ... passed"
    else
        echo "invariant $n ... FAILED (stderr drift)"
        cat "$tmp/$n.diff"
        fail="y"
    fi
done

if [ -n "$fail" ]; then
    echo "invariant lock: FAILED"
    exit 1
fi
echo "invariant lock: $count cases byte-exact"
