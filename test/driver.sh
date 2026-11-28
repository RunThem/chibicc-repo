#!/bin/bash
chibicc=$1

tmp=`mktemp -d /tmp/chibicc-test-XXXXXX`
trap 'rm -rf $tmp' INT TERM HUP EXIT
echo > $tmp/empty.c

check() {
    if [ $? -eq 0 ]; then
        echo "testing $1 ... passed"
    else
        echo "testing $1 ... failed"
        exit 1
    fi
}

# -o
rm -f $tmp/out
$chibicc -c -o $tmp/out $tmp/empty.c
[ -f $tmp/out ]
check -o

# -h and --help: detailed help on stdout, nothing on stderr, exit 0.
$chibicc --help > $tmp/help 2> $tmp/help.err
[ $? -eq 0 ] && [ -s $tmp/help ] && [ ! -s $tmp/help.err ]
check '--help writes help to stdout'

$chibicc -h > $tmp/help-h 2> $tmp/help-h.err
[ $? -eq 0 ] && cmp -s $tmp/help $tmp/help-h && [ ! -s $tmp/help-h.err ]
check '-h matches --help'

grep -q '^Usage: chibicc' $tmp/help
check '--help prints usage'

missing=
while IFS= read -r pat; do
    grep -Eq -- "$pat" $tmp/help || missing="$missing $pat"
done <<'EOF'
^  -c[[:space:]]
^  -S[[:space:]]
^  -E[[:space:]]
^  -P[[:space:]]
^  -o <path>[[:space:]]
^  -x <lang>[[:space:]]
^  -###[[:space:]]
^  -h, --help[[:space:]]
^  -I <dir>[[:space:]]
^  -idirafter <dir>[[:space:]]
^  -D <name>\[=<value>\][[:space:]]
^  -U <name>[[:space:]]
^  -include <file>[[:space:]]
^  -M[[:space:]]
^  -MD[[:space:]]
^  -MMD[[:space:]]
^  -MF <file>[[:space:]]
^  -MT <target>[[:space:]]
^  -MQ <target>[[:space:]]
^  -MP[[:space:]]
^  -l<lib>[[:space:]]
^  -L <dir>[[:space:]]
^  -Wl,<arg>\[,<arg>\][[:space:]]
^  -Xlinker <arg>[[:space:]]
^  -s[[:space:]]
^  -static[[:space:]]
^  -shared[[:space:]]
^  -fcommon[[:space:]]
^  -fno-common[[:space:]]
^  -fpic, -fPIC[[:space:]]
^  -O<n>, -W<name>, -g<n>, -std=<std>$
^  -ffreestanding, -fno-builtin, -fno-omit-frame-pointer,$
^  -fno-stack-protector, -fno-strict-aliasing$
^  -m64, -mno-red-zone, -w$
^  -dump-tokens[[:space:]]
^  -reconstruct[[:space:]]
^  -dump-cst[[:space:]]
^  -reconstruct-cst[[:space:]]
^  -verify-cst[[:space:]]
^  -dump-expansions[[:space:]]
^  -verify-expansions[[:space:]]
^  -dump-ast[[:space:]]
^  -cc1[[:space:]]
^  -cc1-input <file>[[:space:]]
^  -cc1-output <file>[[:space:]]
EOF
if [ -n "$missing" ]; then
    echo "help misses:$missing"
    exit 1
fi
check '--help lists every option'

# The read-only channel section ends with the frozen priority sentence.
grep -q '^ *这些通道优先于 -E, -M, -S 与 -c; 同给时后者被忽略\.$' $tmp/help
check '--help states the read-only channel priority'

rm -f $tmp/help-out
$chibicc -h -o $tmp/help-out $tmp/empty.c > /dev/null 2>&1
[ ! -e $tmp/help-out ]
check '--help takes precedence and does not compile'

$chibicc -o > /dev/null 2> $tmp/usage.err
[ $? -ne 0 ] && grep -q '^Usage: chibicc' $tmp/usage.err &&
    grep -q "Try 'chibicc --help'" $tmp/usage.err
check 'missing argument prints usage hint'

# 路由行为锁: 只读通道的选项清单从 --help 的只读通道小节解析, 不手抄.
# 小节头是单独一行, 选项行两空格缩进, 小节止于空行; 末尾说明句缩进更深,
# 不匹配选项行模式. help 增删通道选项时锁自动跟进.
channels=$(awk '
    /^只读通道:$/ { in_section = 1; next }
    in_section && /^$/ { in_section = 0 }
    in_section && /^  -[a-z-]+ / { print $1 }
' $tmp/help)
[ -n "$channels" ]
check 'help read-only channel section parses into options'

# 每个通道以一个样本 C 文件运行 -###: 正确路由下 stderr 恰好一行, 是
# 驱动的 -cc1 重入命令; 单行蕴含没有任何 as 或 ld 子进程行. 通道被错
# 路由进编译路径时 stderr 变两到三行, 该锁当场红.
echo 'int main(void) { return 0; }' > $tmp/route.c
while IFS= read -r opt; do
    ok=1
    $chibicc -### $opt $tmp/route.c > /dev/null 2> $tmp/route.err || ok=0
    [ "$(wc -l < $tmp/route.err)" -eq 1 ] || ok=0
    grep -q ' -cc1 ' $tmp/route.err || ok=0
    grep -q ' -cc1-input ' $tmp/route.err || ok=0
    grep -qE '^(as|ld) ' $tmp/route.err && ok=0
    if [ $ok -eq 0 ]; then
        echo "$opt -### stderr was:" >&2
        cat $tmp/route.err >&2
    fi
    [ $ok -eq 1 ]
    check "read-only channel $opt routes to a single -cc1 re-entry"
done <<EOF
$channels
EOF

# 跨层组合当场拒绝: 两个不同停止层的通道同给时报错退出非 0, 文案点名
# 两个选项且与命令行顺序无关. 每行是 选项A|选项B|冻结文案; 两个方向各跑
# 一遍, stderr 逐字等于冻结文案, stdout 不产出任何通道输出. 文案中的两个
# 选项按通道表序排列, 因此交换命令行顺序文案不变.
while IFS='|' read -r a b msg; do
    ok=1
    for combo in "$a $b" "$b $a"; do
        rm -f $tmp/layer.out
        $chibicc $combo $tmp/route.c > $tmp/layer.out 2> $tmp/layer.err
        [ $? -ne 0 ] || ok=0
        [ ! -s $tmp/layer.out ] || ok=0
        [ "$(cat $tmp/layer.err)" = "$msg" ] || ok=0
    done
    if [ $ok -eq 0 ]; then
        echo "$a $b stderr was:" >&2
        cat $tmp/layer.err >&2
    fi
    [ $ok -eq 1 ]
    check "cross-layer channels $a $b are rejected"
done <<'EOF'
-dump-tokens|-dump-ast|cannot combine -dump-tokens and -dump-ast: they stop at different layers
-dump-ast|-verify-cst|cannot combine -verify-cst and -dump-ast: they stop at different layers
-reconstruct|-dump-expansions|cannot combine -reconstruct and -dump-expansions: they stop at different layers
-dump-expansions|-dump-ast|cannot combine -dump-expansions and -dump-ast: they stop at different layers
EOF

# 同层组合保留: 两个 raw 层通道一次运行, 共享该层一次前端工作, 退出 0
# 且两条产出都在 (token dump 与按 token 流重建的原始字节).
printf 'int same_layer;\n' > $tmp/same.c
$chibicc -dump-tokens -reconstruct $tmp/same.c > $tmp/same.out 2> $tmp/same.err
[ $? -eq 0 ] && grep -q 'T 1 4 ident same_layer' $tmp/same.out &&
    grep -q '^int same_layer;$' $tmp/same.out
check 'same-layer channels share one run'

# 同层的 CST 与 provenance 组合同样保留; verify 通道成功时静默.
$chibicc -dump-cst -verify-cst $tmp/same.c > $tmp/same-cst.out 2> $tmp/same-cst.err
[ $? -eq 0 ] && grep -q '^TU' $tmp/same-cst.out && [ ! -s $tmp/same-cst.err ]
check 'same-layer cst channels share one run'
$chibicc -dump-expansions -verify-expansions $tmp/same.c > $tmp/same-exp.out 2> $tmp/same-exp.err
[ $? -eq 0 ] && grep -q 'ident same_layer' $tmp/same-exp.out && [ ! -s $tmp/same-exp.err ]
check 'same-layer expansion channels share one run'

# 停止层对 -E 与 -M/-MD 的优先级行为锁: 通道与它们同给时通道赢, 输出是
# 该层产物, 不是 -E 的预处理结果, 也不是依赖表. -dump-ast 是回归重点: 它
# 的分派曾排在依赖输出与 -E 之后, raw 与 provenance 两层则一直早退在前,
# 这里把三个停止层各锁一组, 断言正面命中该层产物标记, 反证 -E 行标记与
# 依赖表形都不在.
$chibicc -dump-ast -E $tmp/route.c > $tmp/ast-e.out 2> $tmp/ast-e.err
[ $? -eq 0 ] && [ ! -s $tmp/ast-e.err ] &&
    grep -q 'ND_FUNCDEF .*name="main"' $tmp/ast-e.out &&
    ! grep -q '^# 1 ' $tmp/ast-e.out && ! grep -q '\.o: ' $tmp/ast-e.out
check 'read-only channel beats -E at the ast layer'
$chibicc -dump-ast -M $tmp/route.c > $tmp/ast-m.out 2> $tmp/ast-m.err
[ $? -eq 0 ] && [ ! -s $tmp/ast-m.err ] &&
    grep -q 'ND_FUNCDEF .*name="main"' $tmp/ast-m.out &&
    ! grep -q '^# 1 ' $tmp/ast-m.out && ! grep -q '\.o: ' $tmp/ast-m.out
check 'read-only channel beats -M at the ast layer'
$chibicc -dump-tokens -E $tmp/route.c > $tmp/tok-e.out 2> $tmp/tok-e.err
[ $? -eq 0 ] && [ ! -s $tmp/tok-e.err ] &&
    grep -q '^T 1 4 ident main$' $tmp/tok-e.out &&
    ! grep -q '^# 1 ' $tmp/tok-e.out && ! grep -q '^int main' $tmp/tok-e.out
check 'read-only channel beats -E at the raw layer'
$chibicc -dump-expansions -E $tmp/route.c > $tmp/exp-e.out 2> $tmp/exp-e.err
[ $? -eq 0 ] && [ ! -s $tmp/exp-e.err ] &&
    grep -q ' ident main -$' $tmp/exp-e.out &&
    ! grep -q '^# 1 ' $tmp/exp-e.out && ! grep -q '^int main' $tmp/exp-e.out
check 'read-only channel beats -E at the provenance layer'

# -S
echo 'int main() {}' | $chibicc -S -o- -xc - | grep -q 'main:'
check -S

# Default output file
rm -f $tmp/out.o $tmp/out.s
echo 'int main() {}' > $tmp/out.c
(cd $tmp; $OLDPWD/$chibicc -c out.c)
[ -f $tmp/out.o ]
check 'default output file'

(cd $tmp; $OLDPWD/$chibicc -c -S out.c)
[ -f $tmp/out.s ]
check 'default output file'

# Multiple input files
rm -f $tmp/foo.o $tmp/bar.o
echo 'int x;' > $tmp/foo.c
echo 'int y;' > $tmp/bar.c
(cd $tmp; $OLDPWD/$chibicc -c $tmp/foo.c $tmp/bar.c)
[ -f $tmp/foo.o ] && [ -f $tmp/bar.o ]
check 'multiple input files'

rm -f $tmp/foo.s $tmp/bar.s
echo 'int x;' > $tmp/foo.c
echo 'int y;' > $tmp/bar.c
(cd $tmp; $OLDPWD/$chibicc -c -S $tmp/foo.c $tmp/bar.c)
[ -f $tmp/foo.s ] && [ -f $tmp/bar.s ]
check 'multiple input files'

# -o with multiple inputs and -c/-S/-E is rejected. The -S/-E operands
# must be combined logically; a bitwise or is only accidentally equal.
! $chibicc -c -o $tmp/out $tmp/foo.c $tmp/bar.c 2>/dev/null
check 'multiple inputs with -o and -c'
! $chibicc -S -o $tmp/out $tmp/foo.c $tmp/bar.c 2>/dev/null
check 'multiple inputs with -o and -S'
! $chibicc -E -o $tmp/out $tmp/foo.c $tmp/bar.c 2>/dev/null
check 'multiple inputs with -o and -E'

# -o 加多输入加只读通道同样拒绝: 每个输入截断式重写同一个 -o 文件, 只有
# 最后一个输入的输出存活. 逐通道锁: 拒绝判定用停止层派生谓词, 所有通道
# 都命中; 若改回逐选项罗列并漏抄一个, 该锁当场红.
for opt in $channels; do
    rm -f $tmp/out
    ! $chibicc $opt -o $tmp/out $tmp/foo.c $tmp/bar.c 2>/dev/null
    check "multiple inputs with -o and $opt"
    [ ! -e $tmp/out ]
    check "multiple inputs with -o and $opt write no output"
done

# 单输入加 -o 加只读通道保持可用: 通道输出写进 -o 文件.
rm -f $tmp/out
$chibicc -dump-tokens -o $tmp/out $tmp/foo.c 2>/dev/null
[ -s $tmp/out ]
check 'single input with -o and a read-only channel'

# Run linker
rm -f $tmp/foo
echo 'int main() { return 0; }' | $chibicc -o $tmp/foo -xc -xc -
$tmp/foo
check linker

rm -f $tmp/foo
echo 'int bar(); int main() { return bar(); }' > $tmp/foo.c
echo 'int bar() { return 42; }' > $tmp/bar.c
$chibicc -o $tmp/foo $tmp/foo.c $tmp/bar.c
$tmp/foo
[ "$?" = 42 ]
check linker

# a.out
rm -f $tmp/a.out
echo 'int main() {}' > $tmp/foo.c
(cd $tmp; $OLDPWD/$chibicc foo.c)
[ -f $tmp/a.out ]
check a.out

# -E
echo foo > $tmp/out
echo "#include \"$tmp/out\"" | $chibicc -E -xc - | grep -q foo
check -E

echo foo > $tmp/out1
echo "#include \"$tmp/out1\"" | $chibicc -E -o $tmp/out2 -xc -
cat $tmp/out2 | grep -q foo
check '-E and -o'

# -E -o 同样把起始行标记写进输出文件.
grep -q '^# 1 "-"' $tmp/out2
check '-E and -o line marker'

# 默认 -E 输出起始行标记.
printf 'int p;\n' | $chibicc -E -xc - | grep -q '^# 1 "-"'
check '-E line marker'

# -P 关闭行标记, 输出与加标记之前逐字节相同.
printf 'int p;\n' | $chibicc -P -E -xc - > $tmp/p.out
printf 'int p;\n' > $tmp/p.expected
cmp -s $tmp/p.out $tmp/p.expected
check '-P'

# -I
mkdir $tmp/dir
echo foo > $tmp/dir/i-option-test
echo "#include \"i-option-test\"" | $chibicc -I$tmp/dir -E -xc - | grep -q foo
check -I

# -D
echo foo | $chibicc -Dfoo -E -xc - | grep -q 1
check -D

# -D
echo foo | $chibicc -Dfoo=bar -E -xc - | grep -q bar
check -D

# -U
echo foo | $chibicc -Dfoo=bar -Ufoo -E -xc - | grep -q foo
check -U

# ignored options
$chibicc -c -O -Wall -g -std=c11 -ffreestanding -fno-builtin \
         -fno-omit-frame-pointer -fno-stack-protector -fno-strict-aliasing \
         -m64 -mno-red-zone -w -o /dev/null $tmp/empty.c
check 'ignored options'

# BOM marker
printf '\xef\xbb\xbfxyz\n' | $chibicc -E -o- -xc - | grep -q '^xyz'
check 'BOM marker'

# Inline functions
echo 'inline void foo() {}' > $tmp/inline1.c
echo 'inline void foo() {}' > $tmp/inline2.c
echo 'int main() { return 0; }' > $tmp/inline3.c
$chibicc -o /dev/null $tmp/inline1.c $tmp/inline2.c $tmp/inline3.c
check inline

echo 'extern inline void foo() {}' > $tmp/inline1.c
echo 'int foo(); int main() { foo(); }' > $tmp/inline2.c
$chibicc -o /dev/null $tmp/inline1.c $tmp/inline2.c
check inline

echo 'static inline void f1() {}' | $chibicc -o- -S -xc - | grep -v -q f1:
check inline

echo 'static inline void f1() {} void foo() { f1(); }' | $chibicc -o- -S -xc - | grep -q f1:
check inline

echo 'static inline void f1() {} static inline void f2() { f1(); } void foo() { f1(); }' | $chibicc -o- -S -xc - | grep -q f1:
check inline

echo 'static inline void f1() {} static inline void f2() { f1(); } void foo() { f1(); }' | $chibicc -o- -S -xc - | grep -v -q f2:
check inline

echo 'static inline void f1() {} static inline void f2() { f1(); } void foo() { f2(); }' | $chibicc -o- -S -xc - | grep -q f1:
check inline

echo 'static inline void f1() {} static inline void f2() { f1(); } void foo() { f2(); }' | $chibicc -o- -S -xc - | grep -q f2:
check inline

echo 'static inline void f2(); static inline void f1() { f2(); } static inline void f2() { f1(); } void foo() {}' | $chibicc -o- -S -xc - | grep -v -q f1:
check inline

echo 'static inline void f2(); static inline void f1() { f2(); } static inline void f2() { f1(); } void foo() {}' | $chibicc -o- -S -xc - | grep -v -q f2:
check inline

echo 'static inline void f2(); static inline void f1() { f2(); } static inline void f2() { f1(); } void foo() { f1(); }' | $chibicc -o- -S -xc - | grep -q f1:
check inline

echo 'static inline void f2(); static inline void f1() { f2(); } static inline void f2() { f1(); } void foo() { f1(); }' | $chibicc -o- -S -xc - | grep -q f2:
check inline

echo 'static inline void f2(); static inline void f1() { f2(); } static inline void f2() { f1(); } void foo() { f2(); }' | $chibicc -o- -S -xc - | grep -q f1:
check inline

echo 'static inline void f2(); static inline void f1() { f2(); } static inline void f2() { f1(); } void foo() { f2(); }' | $chibicc -o- -S -xc - | grep -q f2:
check inline

# -idirafter
mkdir -p $tmp/dir1 $tmp/dir2
echo foo > $tmp/dir1/idirafter
echo bar > $tmp/dir2/idirafter
echo "#include \"idirafter\"" | $chibicc -I$tmp/dir1 -I$tmp/dir2 -E -xc - | grep -q foo
check -idirafter
echo "#include \"idirafter\"" | $chibicc -idirafter $tmp/dir1 -I$tmp/dir2 -E -xc - | grep -q bar
check -idirafter

# A separated -I argument adds the directory to the include search path.
echo sep > $tmp/dir2/separated-i
echo "#include \"separated-i\"" | $chibicc -I $tmp/dir2 -E -xc - | grep -q sep
check '-I separated argument'

# A separated -idirafter argument adds the directory, and the directory is
# not treated as an input file.
echo after > $tmp/dir1/only-idirafter
echo "#include \"only-idirafter\"" | $chibicc -idirafter $tmp/dir1 -E -xc - | grep -q after
check '-idirafter separated argument'

# -fcommon
echo 'int foo;' | $chibicc -S -o- -xc - | grep -q '\.comm foo'
check '-fcommon (default)'

echo 'int foo;' | $chibicc -fcommon -S -o- -xc - | grep -q '\.comm foo'
check '-fcommon'

# -fno-common
echo 'int foo;' | $chibicc -fno-common -S -o- -xc - | grep -q '^foo:'
check '-fno-common'

# -include
echo foo > $tmp/out.h
echo bar | $chibicc -include $tmp/out.h -E -o- -xc - | grep -q -z 'foo.*bar'
check -include
echo NULL | $chibicc -Iinclude -include stdio.h -E -o- -xc - | grep -q 0
check -include
# -include goes through the context include search, so -I and -idirafter
# directories both resolve it.
echo foo > $tmp/include-user.h
echo bar | $chibicc -I$tmp -include include-user.h -E -o- -xc - | grep -q -z 'foo.*bar'
check '-include searches -I'
mkdir -p $tmp/include-after
echo foo > $tmp/include-after/include-after.h
echo bar | $chibicc -idirafter $tmp/include-after -include include-after.h -E -o- -xc - | grep -q -z 'foo.*bar'
check '-include searches -idirafter'

# -x
echo 'int x;' | $chibicc -c -xc -o $tmp/foo.o -
check -xc
echo 'x:' | $chibicc -c -x assembler -o $tmp/foo.o -
check '-x assembler'

echo 'int x;' > $tmp/foo.c
$chibicc -c -x assembler -x none -o $tmp/foo.o $tmp/foo.c
check '-x none'

# -E
echo foo | $chibicc -E - | grep -q foo
check -E

# .a file
echo 'void foo() {}' | $chibicc -c -xc -o $tmp/foo.o -
echo 'void bar() {}' | $chibicc -c -xc -o $tmp/bar.o -
ar rcs $tmp/foo.a $tmp/foo.o $tmp/bar.o
echo 'void foo(); void bar(); int main() { foo(); bar(); }' > $tmp/main.c
$chibicc -o $tmp/foo $tmp/main.c $tmp/foo.a
check '.a'

# .so file
echo 'void foo() {}' | cc -fPIC -c -xc -o $tmp/foo.o -
echo 'void bar() {}' | cc -fPIC -c -xc -o $tmp/bar.o -
cc -shared -o $tmp/foo.so $tmp/foo.o $tmp/bar.o
echo 'void foo(); void bar(); int main() { foo(); bar(); }' > $tmp/main.c
$chibicc -o $tmp/foo $tmp/main.c $tmp/foo.so
check '.so'

# A child's failure status reaches the driver (waitpid + WIFEXITED decode).
$chibicc -S -o $tmp/no-such-dir/out.s $tmp/empty.c 2>/dev/null
[ $? -ne 0 ]
check 'subprocess failure status'

# -M
echo '#include "out2.h"' > $tmp/out.c
echo '#include "out3.h"' >> $tmp/out.c
touch $tmp/out2.h $tmp/out3.h
$chibicc -M -I$tmp $tmp/out.c | grep -q -z '^out.o: .*/out\.c .*/out2\.h .*/out3\.h'
check -M

# -MF
$chibicc -MF $tmp/mf -M -I$tmp $tmp/out.c
grep -q -z '^out.o: .*/out\.c .*/out2\.h .*/out3\.h' $tmp/mf
check -MF

# -MP
$chibicc -MF $tmp/mp -MP -M -I$tmp $tmp/out.c
grep -q '^.*/out2.h:' $tmp/mp
check -MP
grep -q '^.*/out3.h:' $tmp/mp
check -MP

# -MT
$chibicc -MT foo -M -I$tmp $tmp/out.c | grep -q '^foo:'
check -MT
$chibicc -MT foo -MT bar -M -I$tmp $tmp/out.c | grep -q '^foo bar:'
check -MT

# -MD
echo '#include "out2.h"' > $tmp/md2.c
echo '#include "out3.h"' > $tmp/md3.c
(cd $tmp; $OLDPWD/$chibicc -c -MD -I. md2.c md3.c)
grep -q -z '^md2.o:.* md2\.c .* ./out2\.h' $tmp/md2.d
check -MD
grep -q -z '^md3.o:.* md3\.c .* ./out3\.h' $tmp/md3.d
check -MD

$chibicc -c -MD -MF $tmp/md-mf.d -I. $tmp/md2.c
grep -q -z '^md2.o:.*md2\.c .*/out2\.h' $tmp/md-mf.d
check -MD

# -MMD classifies headers by include origin: a -I directory is a user
# directory and must be listed, while -idirafter and system directories
# are omitted.
mkdir -p $tmp/mmd/inc $tmp/mmd/after
echo 'int mmd_local;' > $tmp/mmd/inc/mmd-local.h
echo 'int mmd_after;' > $tmp/mmd/after/mmd-after.h
printf '#include "mmd-local.h"\nint main(void) { return mmd_local; }\n' > $tmp/mmd/local.c
$chibicc -c -MMD -MF $tmp/mmd/local.d -o $tmp/mmd/local.o -I$tmp/mmd/inc $tmp/mmd/local.c
[ -f $tmp/mmd/local.d ] && grep -q 'mmd-local\.h' $tmp/mmd/local.d
check '-MMD lists a -I header'

# The same with a relative -I directory: the recorded dependency keeps the
# spelling it was opened with (inc/mmd-rel.h).
echo 'int mmd_rel;' > $tmp/mmd/inc/mmd-rel.h
printf '#include "mmd-rel.h"\nint main(void) { return mmd_rel; }\n' > $tmp/mmd/rel.c
(cd $tmp/mmd && $OLDPWD/$chibicc -c -MMD -Iinc rel.c)
[ -f $tmp/mmd/rel.d ] && grep -q 'inc/mmd-rel\.h' $tmp/mmd/rel.d
check '-MMD lists a relative -I header'

printf '#include "mmd-after.h"\nint main(void) { return mmd_after; }\n' > $tmp/mmd/after.c
$chibicc -c -MMD -MF $tmp/mmd/after.d -o $tmp/mmd/after.o -idirafter $tmp/mmd/after $tmp/mmd/after.c
[ -f $tmp/mmd/after.d ] && ! grep -q 'mmd-after\.h' $tmp/mmd/after.d
check '-MMD omits a -idirafter header'

# -Iinclude supplies the compiler's own stddef.h so the host system header
# can be preprocessed in both the stage1 and stage2 runs.
printf '#include <stdio.h>\nint main(void) { return 0; }\n' > $tmp/mmd/system.c
$chibicc -Iinclude -c -MMD -MF $tmp/mmd/system.d -o $tmp/mmd/system.o $tmp/mmd/system.c
[ -f $tmp/mmd/system.d ] && ! grep -q '/usr/include' $tmp/mmd/system.d
check '-MMD omits system headers'

echo 'extern int bar; int foo() { return bar; }' | $chibicc -fPIC -xc -c -o $tmp/foo.o -
cc -shared -o $tmp/foo.so $tmp/foo.o
echo 'int foo(); int bar=3; int main() { foo(); }' > $tmp/main.c
$chibicc -o $tmp/foo $tmp/main.c $tmp/foo.so
check -fPIC

# #include_next (issue #24): the continuation belongs to the file that
# contains the directive, not to a global cursor.
mkdir -p $tmp/next1 $tmp/next2 $tmp/next3
printf 'int chain_next1;\n#include_next "chain.h"\n' > $tmp/next1/chain.h
printf 'int chain_next2;\n#include_next "chain.h"\n' > $tmp/next2/chain.h
echo 'int chain_next3;' > $tmp/next3/chain.h

# A same-name chain next1 -> next2 -> next3.
printf '#include "chain.h"\n' > $tmp/next.c
$chibicc -I$tmp/next1 -I$tmp/next2 -I$tmp/next3 -E $tmp/next.c > $tmp/next.out
grep -q chain_next3 $tmp/next.out
check '#include_next chain'

# The target was cached by a plain include at start 0; #include_next from
# a file in the second directory still continues in the third.
echo '#include_next "chain.h"' > $tmp/next2/cached.h
printf '#include <chain.h>\n#include <cached.h>\n' > $tmp/next-cached.c
$chibicc -I$tmp/next1 -I$tmp/next2 -I$tmp/next3 -E $tmp/next-cached.c > $tmp/next-cached.out
grep -q chain_next1 $tmp/next-cached.out && grep -q chain_next3 $tmp/next-cached.out
check '#include_next after a cached include'

# The main file is not in the path table: its #include_next starts at the
# first directory even after a deeper include moved the search.
echo '#include_next "chain.h"' > $tmp/next2/target.h
printf '#include <target.h>\n#include_next <chain.h>\n' > $tmp/next-main.c
$chibicc -I$tmp/next1 -I$tmp/next2 -I$tmp/next3 -E $tmp/next-main.c > $tmp/next-main.out
grep -q chain_next3 $tmp/next-main.out && grep -q chain_next1 $tmp/next-main.out
check '#include_next from the main file'

# A quoted include that hits the current directory is not in the path
# table either; #include_next from it starts at the first directory.
echo '#include_next "chain.h"' > $tmp/local_next.h
printf '#include <target.h>\n#include "local_next.h"\n' > $tmp/next-quoted.c
$chibicc -I$tmp/next1 -I$tmp/next2 -I$tmp/next3 -E $tmp/next-quoted.c > $tmp/next-quoted.out
grep -q chain_next1 $tmp/next-quoted.out
check '#include_next from a quoted current-directory file'

# The path table is exhausted after the only directory: the existing
# cannot-open diagnostic is kept.
echo '#include_next "chain.h"' > $tmp/next1/exhaust.h
printf '#include <exhaust.h>\n' > $tmp/next-exhaust.c
$chibicc -I$tmp/next1 -E $tmp/next-exhaust.c > /dev/null 2> $tmp/next-exhaust.err
[ $? -ne 0 ] && grep -q 'cannot open file' $tmp/next-exhaust.err
check '#include_next table exhausted'

# -static
echo 'extern int bar; int foo() { return bar; }' > $tmp/foo.c
echo 'int foo(); int bar=3; int main() { foo(); }' > $tmp/bar.c
$chibicc -static -o $tmp/foo $tmp/foo.c $tmp/bar.c
check -static
file $tmp/foo | grep -q 'statically linked'
check -static

# -shared
echo 'extern int bar; int foo() { return bar; }' > $tmp/foo.c
echo 'int foo(); int bar=3; int main() { foo(); }' > $tmp/bar.c
$chibicc -fPIC -shared -o $tmp/foo.so $tmp/foo.c $tmp/bar.c
check -shared

# -L
echo 'extern int bar; int foo() { return bar; }' > $tmp/foo.c
$chibicc -fPIC -shared -o $tmp/libfoobar.so $tmp/foo.c
echo 'int foo(); int bar=3; int main() { foo(); }' > $tmp/bar.c
$chibicc -o $tmp/foo $tmp/bar.c -L$tmp -lfoobar
check -L

# -Wl,
echo 'int foo() {}' | $chibicc -c -o $tmp/foo.o -xc -
echo 'int foo() {}' | $chibicc -c -o $tmp/bar.o -xc -
echo 'int main() {}' | $chibicc -c -o $tmp/baz.o -xc -
cc -Wl,-z,muldefs,--gc-sections -o $tmp/foo $tmp/foo.o $tmp/bar.o $tmp/baz.o
check -Wl,

# -Xlinker
echo 'int foo() {}' | $chibicc -c -o $tmp/foo.o -xc -
echo 'int foo() {}' | $chibicc -c -o $tmp/bar.o -xc -
echo 'int main() {}' | $chibicc -c -o $tmp/baz.o -xc -
cc -Xlinker -z -Xlinker muldefs -Xlinker --gc-sections -o $tmp/foo $tmp/foo.o $tmp/bar.o $tmp/baz.o
check -Xlinker

echo OK
