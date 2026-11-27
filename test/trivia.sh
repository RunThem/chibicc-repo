#!/bin/bash
# trivia 保留测试: token 流的 trivia 通道与文本级保真.
#
# 本线锁住 -E 的两种输出形态: -P 下的文本归一化(丢注释, 折空白, 续行拼接,
# 补末行换行, 丢 BOM)逐字节保持; 默认 -E 在此之上输出 GCC 形式的行标记.
# 第三段锁 -dump-tokens: 每个 T 行是一个 token, 每个 R 行是它前面被跳过的字节
# (行注释 lc / 块注释 bc / 换行 nl / 空白串 ws), 文本按 C 字面量式转义(空格也
# 转义为 \x20, 行尾无空白, 空文本的 token - 只有 EOF - 省略文本字段).
# 后续段落随各步增量添加:
#   首段   (T0.1) - -E 的归一化锁定样本(样本实测于归档提交 e8c8608, 现用 -P 锁定)
#   次段   (T0.2) - 默认 -E 的行标记
#   第三段 (T1.1) - -dump-tokens 的 token/trivia 流断言
#   第四段 (T1.2) - -reconstruct 的全量 round-trip(重建 == 原文件)与边界样本
#
# 用法: test/trivia.sh ./chibicc (由 make test 与 make test-stage2 调用)

chibicc="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
tmp=`mktemp -d /tmp/chibicc-trivia-XXXXXX`
trap 'rm -rf $tmp' INT TERM HUP EXIT

check() {
    if [ $? -eq 0 ]; then
        echo "testing trivia/$1 ... passed"
    else
        echo "testing trivia/$1 ... failed"
        exit 1
    fi
}

n_e=0

# exp_e <name> <input-printf> <expected-printf>: 输入与期望直接写 printf 转义
# (\n, \xHH, \\), 跑 -E -P 后与期望文件逐字节比对(cmp, 含末行换行).
exp_e() {
    name=$1; shift
    n_e=$((n_e + 1))
    printf "$1" > "$tmp/$name.c"
    printf "$2" > "$tmp/$name.expected"
    $chibicc -P -E "$tmp/$name.c" > "$tmp/$name.out"
    cmp -s "$tmp/$name.out" "$tmp/$name.expected"
    check "-E/$name"
}

# ---- T0.1: -E 的归一化锁定 ----------------------------------------------------

# 注释被丢弃, 连续空白折叠为单个空格.
exp_e comment_ws 'int  a ;  /* c1 */ // c2\n' 'int a ;\n'

# 反斜杠续行直接拼接(`\` 与换行被删除, 不插入空格).
exp_e backslash_cont '1 +\\\n2\n' '1 +2\n'

# 行注释吞掉续行后的文本(行注释扫描不看续行).
exp_e line_comment_cont '// first \\\nstill comment\n' '\n'

# 无末行换行的输入被补出(read_file 的补 \n).
exp_e no_final_newline 'int x;' 'int x;\n'

# BOM 不输出.
exp_e bom '\xef\xbb\xbfint x;\n' 'int x;\n'

# 空文件输出仅一个换行.
exp_e empty '' '\n'

# 空行群折成单个换行(at_bol 只置一次).
exp_e blank_lines 'int\n\na;\n' 'int\na;\n'

# ---- T0.2: 默认 -E 的行标记 ----------------------------------------------------
# 默认 -E 在起始, 文件切换与行号跳变处输出 GCC 形式 `# <line> "<file>"`.
# 样本以相对文件名在 $tmp 里运行, 期望里写稳定的相对路径.

n_lm=0

# exp_lm <name> <input-printf> <expected-printf>: 默认 -E 输出与期望逐字节比对.
exp_lm() {
    name=$1; shift
    n_lm=$((n_lm + 1))
    printf "$1" > "$tmp/lm-$name.c"
    printf "$2" > "$tmp/lm-$name.expected"
    (cd "$tmp" && "$chibicc" -E "lm-$name.c") > "$tmp/lm-$name.out"
    cmp -s "$tmp/lm-$name.out" "$tmp/lm-$name.expected"
    check "-E-lm/$name"
}

# 空文件与只含注释的文件没有可打印 token, 仍然输出起始标记.
exp_lm empty '' '# 1 "lm-empty.c"\n'
exp_lm comment_only '/* only */\n' '# 1 "lm-comment_only.c"\n'

# 第一行就是输出: 起始标记之后不再重复.
exp_lm simple 'int x;\n' '# 1 "lm-simple.c"\nint x;\n'

# 指令行不产出输出, 第一条输出行的行号跳变需要标记.
exp_lm directive '#define X 1\nint x = X;\n' \
'# 1 "lm-directive.c"\n# 2 "lm-directive.c"\nint x = 1;\n'

# 空行被折叠后, 行号跳变同样需要标记.
exp_lm blank_gap 'int\n\na;\n' '# 1 "lm-blank_gap.c"\nint\n# 3 "lm-blank_gap.c"\na;\n'

# include 进入与返回.
printf 'int h;\n' > "$tmp/lm-inc.h"
exp_lm include '#include "lm-inc.h"\nint c;\n' \
'# 1 "lm-include.c"\n# 1 "./lm-inc.h"\nint h;\n# 2 "lm-include.c"\nint c;\n'

# 嵌套 include: 只含 #include 的 a.h 没有输出行, 不出现它的标记.
printf '#include "lm-nest-b.h"\nint a;\n' > "$tmp/lm-nest-a.h"
printf 'int b;\n' > "$tmp/lm-nest-b.h"
exp_lm nested '#include "lm-nest-a.h"\nint m;\n' \
'# 1 "lm-nested.c"\n# 1 "./lm-nest-b.h"\nint b;\n# 2 "./lm-nest-a.h"\nint a;\n# 2 "lm-nested.c"\nint m;\n'

# #line 改文件名与行号; 行号沿用 chibicc 的 line_delta 语义.
exp_lm line_directive '#line 100 "lm-logical.c"\nint d;\n' \
'# 1 "lm-line_directive.c"\n# 101 "lm-logical.c"\nint d;\n'

# GNU 形式 `# 42 "file"` 与 #line 等价, 标记同样改写.
exp_lm gnu_line '# 42 "lm-gnu.c"\nint g;\n' \
'# 1 "lm-gnu_line.c"\n# 43 "lm-gnu.c"\nint g;\n'

# 头文件里的宏在主文件调用: 归属最外层调用点, 不是定义点.
printf '#define OBJ int obj;\n' > "$tmp/lm-obj.h"
exp_lm macro_header '#include "lm-obj.h"\nOBJ\n' \
'# 1 "lm-macro_header.c"\n# 2 "lm-macro_header.c"\nint obj;\n'

# 对象式宏嵌套: 沿 origin 链回溯到最外层调用.
exp_lm macro_nested '#define A B\n#define B 1\nA\n' \
'# 1 "lm-macro_nested.c"\n# 3 "lm-macro_nested.c"\n1\n'

# 函数式宏, 实参本身是宏调用: 同样归属最外层调用.
exp_lm macro_arg '#define ID(x) x\n#define A 1\nID(A)\n' \
'# 1 "lm-macro_arg.c"\n# 3 "lm-macro_arg.c"\n1\n'

# 头文件里的函数式宏, 实参来自主文件的宏: 归属主文件调用点.
printf '#define ID(x) x\n' > "$tmp/lm-fn.h"
exp_lm macro_arg_header '#include "lm-fn.h"\n#define H 7\nID(H)\n' \
'# 1 "lm-macro_arg_header.c"\n# 3 "lm-macro_arg_header.c"\n7\n'

# 内建动态宏没有 origin, 走 provenance 找回调用点.
exp_lm builtin 'int a;\n\n__LINE__\n' \
'# 1 "lm-builtin.c"\nint a;\n# 3 "lm-builtin.c"\n3\n'

# 宏体里的 __LINE__: provenance 链头的宏名 token 自身还有 origin, 继续回溯.
exp_lm builtin_nested '#define L __LINE__\nint a;\n\nL\n' \
'# 1 "lm-builtin_nested.c"\n# 2 "lm-builtin_nested.c"\nint a;\n# 4 "lm-builtin_nested.c"\n4\n'

# 宏调用之后再有 #line: 标记停在调用点, 不被后面的 #line 改写.
exp_lm macro_before_line '#define M 1\nM\n#line 100 "lm-gen.c"\n' \
'# 1 "lm-macro_before_line.c"\n# 2 "lm-macro_before_line.c"\n1\n'

# 内建动态宏同样停在调用点; __FILE__ 的值与标记必须一致.
exp_lm file_before_line 'int a;\n\n__FILE__\n#line 100 "lm-logical.c"\n' \
'# 1 "lm-file_before_line.c"\nint a;\n# 3 "lm-file_before_line.c"\n"lm-file_before_line.c"\n'

# ---- 分支不变式边界样本 (issue #48) ----------------------------------------------
# 坐标推导已归库 (libcp_token_logical_coord), 以下样本锁死两条取数路径的
# 交界: 输出流 token 读尾声折回后的自身逻辑行, 回溯到的调用点 token 读物理
# 行号加展开瞬间快照的偏移 (未折回). 双计或漏计都会打破 +1 节奏, 使标记
# 多出, 缺失或错位. 期望值全部手工推导自输入文本.

# 调用点快照与尾声折回交错: #line 后宏产物 (快照: 4+98) 与普通 token (折回:
# 3+98, 5+98) 交替, 连续输出只允许开头一个重同步标记.
exp_lm snapshot_vs_fold '#define M m\n#line 100 "lm-fold.c"\nint a;\nM\nint b;\n' \
'# 1 "lm-snapshot_vs_fold.c"\n# 101 "lm-fold.c"\nint a;\nm\nint b;\n'

# 宏调用后同文件 #line (无文件名形式): 产物停在调用点 (行 2), 其后 #line 只
# 改行号; 后续 token 读折回值 (51), 表观文件名不变.
exp_lm macro_then_bare_line '#define M m\nM\n#line 50\nint c;\n' \
'# 1 "lm-macro_then_bare_line.c"\n# 2 "lm-macro_then_bare_line.c"\nm\n# 51 "lm-macro_then_bare_line.c"\nint c;\n'

# 嵌套内建宏双重回溯: __LINE__ 产物无 origin, 先经 provenance 反查 L1 的
# 宏名 token, 它自身还有 origin (来自 L2 的宏体), 再回溯到最外层调用点 (行 5).
exp_lm builtin_double_nested '#define L1 __LINE__\n#define L2 L1\nint a;\n\nL2\n' \
'# 1 "lm-builtin_double_nested.c"\n# 3 "lm-builtin_double_nested.c"\nint a;\n# 5 "lm-builtin_double_nested.c"\n5\n'

# 嵌套内建宏调用后再 #line: 产物停在展开瞬间 (行 2, 原文件名), 打印时读文
# 件级实时值会错报 lm-late.c; 其后 token 读折回值 (101).
exp_lm builtin_nested_before_line '#define L __LINE__\nL\n#line 100 "lm-late.c"\nint z;\n' \
'# 1 "lm-builtin_nested_before_line.c"\n# 2 "lm-builtin_nested_before_line.c"\n2\n# 101 "lm-late.c"\nint z;\n'

# 头文件函数式宏, 调用点在头文件: 产物归属头文件内的调用点 (行 2), 标记切
# 到头文件; 返回主文件后切回.
printf '#define TWICE(x) x x\nTWICE(9)\n' > "$tmp/lm-fncall.h"
exp_lm macro_fn_header '#include "lm-fncall.h"\nint c;\n' \
'# 1 "lm-macro_fn_header.c"\n# 2 "./lm-fncall.h"\n9 9\n# 2 "lm-macro_fn_header.c"\nint c;\n'

# 头文件里的内建动态宏调用点: __LINE__ 经 provenance 反查到头文件行 2 的
# 调用点, 不是合成缓冲, 也不是主文件.
printf '#define AT __LINE__\nAT\n' > "$tmp/lm-atline.h"
exp_lm macro_at_header '#include "lm-atline.h"\nint m;\n' \
'# 1 "lm-macro_at_header.c"\n# 2 "./lm-atline.h"\n2\n# 2 "lm-macro_at_header.c"\nint m;\n'

# GNU 形式带 flag (`# N "file" 1 3`): flag 被忽略, 行号与文件名照常重映射.
exp_lm gnu_line_flags '# 200 "lm-gnuf.c" 1 3\nint b;\n' \
'# 1 "lm-gnu_line_flags.c"\n# 201 "lm-gnuf.c"\nint b;\n'

# GNU 形式无文件名 (`# N`): 只改行号, 表观文件名不变.
exp_lm gnu_line_bare '# 60\nint b;\n' \
'# 1 "lm-gnu_line_bare.c"\n# 61 "lm-gnu_line_bare.c"\nint b;\n'

# GNU 形式与宏调用交错: 产物停在调用点 (行 2, 原文件名), 其后 GNU 形式只
# 影响后续 token (折回 71).
exp_lm gnu_line_after_macro '#define M m\nM\n# 70 "lm-gnumove.c"\nint t;\n' \
'# 1 "lm-gnu_line_after_macro.c"\n# 2 "lm-gnu_line_after_macro.c"\nm\n# 71 "lm-gnumove.c"\nint t;\n'

# -include: 主文件锚点, 被包含文件切换, 返回主文件.
printf 'int pre;\n' > "$tmp/lm-pre.h"
printf 'int m;\n' > "$tmp/lm-include_opt.c"
n_lm=$((n_lm + 1))
(cd "$tmp" && "$chibicc" -include lm-pre.h -E lm-include_opt.c) > "$tmp/lm-include_opt.out"
printf '# 1 "lm-include_opt.c"\n# 1 "lm-pre.h"\nint pre;\n# 1 "lm-include_opt.c"\nint m;\n' \
> "$tmp/lm-include_opt.expected"
cmp -s "$tmp/lm-include_opt.out" "$tmp/lm-include_opt.expected"
check "-E-lm/include_opt"

# 多输入到 stdout: 每个翻译单元各自输出起始标记.
printf 'int a;\n' > "$tmp/lm-multi1.c"
printf 'int b;\n' > "$tmp/lm-multi2.c"
n_lm=$((n_lm + 1))
(cd "$tmp" && "$chibicc" -E lm-multi1.c lm-multi2.c) > "$tmp/lm-multi.out"
printf '# 1 "lm-multi1.c"\nint a;\n# 1 "lm-multi2.c"\nint b;\n' > "$tmp/lm-multi.expected"
cmp -s "$tmp/lm-multi.out" "$tmp/lm-multi.expected"
check "-E-lm/multi"

# 文件名里的引号与反斜杠按 GCC 习惯转义.
n_lm=$((n_lm + 1))
fname='lm-esc"a\b.c'
printf 'int e;\n' > "$tmp/$fname"
(cd "$tmp" && "$chibicc" -E "$fname") > "$tmp/lm-escape.out"
printf '%s\n' '# 1 "lm-esc\"a\\b.c"' 'int e;' > "$tmp/lm-escape.expected"
cmp -s "$tmp/lm-escape.out" "$tmp/lm-escape.expected"
check "-E-lm/escape"

# ---- T1.1: -dump-tokens 的 trivia 通道 -----------------------------------------

n_d=0

# exp_dump <name> <input-printf> <expected-printf>: 输入与期望直接写 printf 转义,
# 期望文件里 dump 的转义文本要再转义一层(\x20 写成 \\x20, \n 写成 \\n).
exp_dump() {
    name=$1; shift
    n_d=$((n_d + 1))
    printf "$1" > "$tmp/d-$name.c"
    printf "$2" > "$tmp/d-$name.expected"
    $chibicc -dump-tokens "$tmp/d-$name.c" > "$tmp/d-$name.out"
    cmp -s "$tmp/d-$name.out" "$tmp/d-$name.expected"
    check "-dump/$name"
}

# 行注释与行尾 trivia: 注释与它前面的空白都是 R 行, EOF 收尾部的换行.
exp_dump line_comment 'int a; // x\n' \
'T 1 0 ident int\nR 1 3 ws \\x20\nT 1 4 ident a\nT 1 5 punct ;\nR 1 6 ws \\x20\nR 1 7 lc //\\x20x\nR 1 11 nl \\n\nT 2 12 eof\n'

# 跨行块注释: 一个 bc piece 跨两行, R 行的行号是注释的起始行, 之后的 token 在第二行.
exp_dump block_comment 'a /* one\ntwo */ b\n' \
'T 1 0 ident a\nR 1 1 ws \\x20\nR 1 2 bc /*\\x20one\\ntwo\\x20*/\nR 2 15 ws \\x20\nT 2 16 ident b\nR 2 17 nl \\n\nT 3 18 eof\n'

# 空白与制表符: 行首是 \t, 词间是两个空格(空格转义为 \x20, 制表符为 \t).
exp_dump ws_tabs '\tint  x;\n' \
'R 1 0 ws \\t\nT 1 1 ident int\nR 1 4 ws \\x20\\x20\nT 1 6 ident x\nT 1 7 punct ;\nR 1 8 nl \\n\nT 2 9 eof\n'

# 空行群: 每个换行是独立的 nl piece, R 行的行号逐行递增.
exp_dump blank_lines 'a\n\n\nb\n' \
'T 1 0 ident a\nR 1 1 nl \\n\nR 2 2 nl \\n\nR 3 3 nl \\n\nT 4 4 ident b\nR 4 5 nl \\n\nT 5 6 eof\n'

# 注释与空白混合: ws / bc / ws / lc / nl 五连.
exp_dump mixed 'a /* c */ // d\nb\n' \
'T 1 0 ident a\nR 1 1 ws \\x20\nR 1 2 bc /*\\x20c\\x20*/\nR 1 9 ws \\x20\nR 1 10 lc //\\x20d\nR 1 14 nl \\n\nT 2 15 ident b\nR 2 16 nl \\n\nT 3 17 eof\n'

# 行首 trivia: 文件头两行空行加缩进都挂在第一个 token 上.
exp_dump bol_trivia '  \n\n  int x;\n' \
'R 1 0 ws \\x20\\x20\nR 1 2 nl \\n\nR 2 3 nl \\n\nR 3 4 ws \\x20\\x20\nT 3 6 ident int\nR 3 9 ws \\x20\nT 3 10 ident x\nT 3 11 punct ;\nR 3 12 nl \\n\nT 4 13 eof\n'

# 无末行换行: read_file 补出的 \n 不属于 raw 文本, 所以 dump 里没有它(EOF 行号仍是 2).
exp_dump no_final_newline 'int x;' \
'T 1 0 ident int\nR 1 3 ws \\x20\nT 1 4 ident x\nT 1 5 punct ;\nT 2 6 eof\n'

# 字符串字面量: token 文本里的 \ 与 t 是源码的两个字节, 转义后成 \\t.
exp_dump string_escape 'x = "a\\tb";\n' \
'T 1 0 ident x\nR 1 1 ws \\x20\nT 1 2 punct =\nR 1 3 ws \\x20\nT 1 4 str "a\\\\tb"\nT 1 10 punct ;\nR 1 11 nl \\n\nT 2 12 eof\n'

# 空文件: raw 里没有任何字节, 只剩 EOF(行号 2 来自补出的 \n).
exp_dump empty '' \
'T 2 0 eof\n'

# 只含注释的文件.
exp_dump comment_only '/* only */\n' \
'R 1 0 bc /*\\x20only\\x20*/\nR 1 10 nl \\n\nT 2 11 eof\n'

# ---- T2.1: 原始文本的 trivia(CRLF / 孤立 CR / BOM / 续行) ----------------------
# 坐标从"扫描缓冲"换成"原始文本"后, 这四类字节以原样出现在 R/T 行里.

# CRLF 是一个 nl piece, 文本保留 \r\n.
exp_dump crlf 'a\r\nb\r\n' \
'T 1 0 ident a\nR 1 1 nl \\r\\n\nT 2 3 ident b\nR 2 4 nl \\r\\n\nT 3 6 eof\n'

# 孤立 CR 也是一个换行(与 canonicalize 的旧行为一致).
exp_dump lone_cr 'a\rb\n' \
'T 1 0 ident a\nR 1 1 nl \\r\nT 2 2 ident b\nR 2 3 nl \\n\nT 3 4 eof\n'

# BOM 成为首 token 的前置 trivia, 原样可见.
exp_dump bom '\xef\xbb\xbfint x;\n' \
'R 1 0 bom \\xef\\xbb\\xbf\nT 1 3 ident int\nR 1 6 ws \\x20\nT 1 7 ident x\nT 1 8 punct ;\nR 1 9 nl \\n\nT 2 10 eof\n'

# 两 token 之间的续行是 cont piece(行号不因它改变).
exp_dump cont_between '1 +\\\n2\n' \
'T 1 0 pp-num 1\nR 1 1 ws \\x20\nT 1 2 punct +\nR 1 3 cont \\\\\\n\nT 1 5 pp-num 2\nR 1 6 nl \\n\nT 3 7 eof\n'

# 七类扫描点里的续行: 标识符 / pp-number / 字符串 / 字符 里的是拼写的一部分.
exp_dump cont_ident 'in\\\nt x;\n' \
'T 1 0 ident in\\\\\\nt\nR 1 5 ws \\x20\nT 1 6 ident x\nT 1 7 punct ;\nR 1 8 nl \\n\nT 3 9 eof\n'

exp_dump cont_ppnum '12\\\n3\n' \
'T 1 0 pp-num 12\\\\\\n3\nR 1 5 nl \\n\nT 3 6 eof\n'

exp_dump cont_string 'char *s = "ab\\\ncd";\n' \
'T 1 0 ident char\nR 1 4 ws \\x20\nT 1 5 punct *\nT 1 6 ident s\nR 1 7 ws \\x20\nT 1 8 punct =\nR 1 9 ws \\x20\nT 1 10 str "ab\\\\\\ncd"\nT 1 18 punct ;\nR 1 19 nl \\n\nT 3 20 eof\n'

exp_dump cont_char "char c = '\\\\\nx';\n" \
'T 1 0 ident char\nR 1 4 ws \\x20\nT 1 5 ident c\nR 1 6 ws \\x20\nT 1 7 punct =\nR 1 8 ws \\x20\nT 1 9 num \x27\\\\\\nx\x27\nT 1 14 punct ;\nR 1 15 nl \\n\nT 3 16 eof\n'

# 行注释与块注释里的续行把注释延续到下一行(lc 到下一个真实换行, bc 到闭合).
exp_dump cont_lc '// c1 \\\nstill\nint x;\n' \
'R 1 0 lc //\\x20c1\\x20\\\\\\nstill\nR 1 13 nl \\n\nT 3 14 ident int\nR 3 17 ws \\x20\nT 3 18 ident x\nT 3 19 punct ;\nR 3 20 nl \\n\nT 4 21 eof\n'

exp_dump cont_bc 'a /* x\\\ny */ b\n' \
'T 1 0 ident a\nR 1 1 ws \\x20\nR 1 2 bc /*\\x20x\\\\\\ny\\x20*/\nR 1 12 ws \\x20\nT 1 13 ident b\nR 1 14 nl \\n\nT 3 15 eof\n'

# 预处理指令行里的续行: 指令名被拼成一个标识符, 展开照旧.
exp_dump cont_directive '#def\\\nine M 1\nint x = M;\n' \
'T 1 0 punct #\nT 1 1 ident def\\\\\\nine\nR 1 9 ws \\x20\nT 1 10 ident M\nR 1 11 ws \\x20\nT 1 12 pp-num 1\nR 1 13 nl \\n\nT 3 14 ident int\nR 3 17 ws \\x20\nT 3 18 ident x\nR 3 19 ws \\x20\nT 3 20 punct =\nR 3 21 ws \\x20\nT 3 22 ident M\nT 3 23 punct ;\nR 3 24 nl \\n\nT 4 25 eof\n'

# 续行 + universal chars 在同一标识符里: 拼写含 `\`+换行和 \u00e9 原样.
exp_dump cont_unicode 'int caf\\\n\\u00e9 = 1;\n' \
'T 1 0 ident int\nR 1 3 ws \\x20\nT 1 4 ident caf\\\\\\n\\\\u00e9\nR 1 15 ws \\x20\nT 1 16 punct =\nR 1 17 ws \\x20\nT 1 18 pp-num 1\nT 1 19 punct ;\nR 1 20 nl \\n\nT 3 21 eof\n'

# 深层混合: BOM + 块注释内续行(跨 CRLF) + CRLF + 词间续行 + 行注释, 且无末行换行.
exp_dump mixed_deep '\xef\xbb\xbf/* a \\\r\n b */ int x\r\n = 1 +\\\n2 ;  // tail' \
'R 1 0 bom \\xef\\xbb\\xbf\nR 1 3 bc /*\\x20a\\x20\\\\\\r\\n\\x20b\\x20*/\nR 1 16 ws \\x20\nT 1 17 ident int\nR 1 20 ws \\x20\nT 1 21 ident x\nR 1 22 nl \\r\\n\nR 3 24 ws \\x20\nT 3 25 punct =\nR 3 26 ws \\x20\nT 3 27 pp-num 1\nR 3 28 ws \\x20\nT 3 29 punct +\nR 3 30 cont \\\\\\n\nT 3 32 pp-num 2\nR 3 33 ws \\x20\nT 3 34 punct ;\nR 3 35 ws \\x20\\x20\nR 3 37 lc //\\x20tail\nT 5 44 eof\n'

# ---- T1.2/T2.1: -reconstruct 的重建合同(重建 == 原文件) ------------------------

# 全量: test/*.c 与 include/*.h 的每个文件重建后与原文件逐字节相同. T1.2 的例外
# 清单(三处续行文件与 test/unicode.c)随 T2.1 清零: 坐标换到原始文本后, CRLF /
# 孤立 CR / BOM / 末行换行 / 续行 / universal chars 都按原样重建, 这里不再有 skip;
# 若将来出现例外, 必须逐条记录并说明.
n_rt=0

for f in test/*.c include/*.h; do
    $chibicc -xc -reconstruct "$f" > "$tmp/rec.out"
    cmp -s "$tmp/rec.out" "$f"
    n_rt=$((n_rt + 1))
    check "-reconstruct/$f"
done

n_rb=0

# exp_rec <name> <input-printf> <expected-printf>: 边界样本. T2.1 之后期望一律
# 等于输入(这些正是 T1.2 锁过, 当时期望小于输入的偏差样本, 现在全部转正).
exp_rec() {
    name=$1; shift
    n_rb=$((n_rb + 1))
    printf "$1" > "$tmp/r-$name.c"
    printf "$2" > "$tmp/r-$name.expected"
    $chibicc -reconstruct "$tmp/r-$name.c" > "$tmp/r-$name.out"
    cmp -s "$tmp/r-$name.out" "$tmp/r-$name.expected"
    check "-reconstruct/$name"
}

# CRLF 保原样.
exp_rec crlf 'a\r\nb\r\n' 'a\r\nb\r\n'

# 孤立 CR 保原样.
exp_rec lone_cr 'a\rb\n' 'a\rb\n'

# 无末行换行保原样(不再补出).
exp_rec no_final_newline 'int x;' 'int x;'

# BOM 保原样(成为首 token 的前置 trivia).
exp_rec bom '\xef\xbb\xbfint x;\n' '\xef\xbb\xbfint x;\n'

# 续行保原样(含反斜杠与换行).
exp_rec continuation '1 +\\\n2\n' '1 +\\\n2\n'

# 续行落在标识符与字符串里(拼写的一部分).
exp_rec cont_ident 'in\\\nt x;\n' 'in\\\nt x;\n'
exp_rec cont_string 'char *s = "ab\\\ncd";\n' 'char *s = "ab\\\ncd";\n'

# universal chars 保原拼写(raw 保留转义, 扫描缓冲里才是 UTF-8).
exp_rec universal_chars 'char *s = "\\u00e9";\n' 'char *s = "\\u00e9";\n'

# 续行 + universal chars 在同一标识符里.
exp_rec cont_unicode 'int caf\\\n\\u00e9 = 1;\n' 'int caf\\\n\\u00e9 = 1;\n'

# CRLF + 续行 + 末尾无换行.
exp_rec mixed 'a\r\nb\\\r\nc' 'a\r\nb\\\r\nc'

# 深层混合: BOM + 块注释内续行(跨 CRLF) + CRLF + 词间续行 + 行注释, 且无末行换行.
exp_rec mixed_deep '\xef\xbb\xbf/* a \\\r\n b */ int x\r\n = 1 +\\\n2 ;  // tail' \
'\xef\xbb\xbf/* a \\\r\n b */ int x\r\n = 1 +\\\n2 ;  // tail'

# 空文件.
exp_rec empty '' ''

# ---- T2.1: 行号与插入符锚点(旧行为逐字节保持) ---------------------------------
# 续行的行号语义来自被退役的 remove_backslash_newline 的"挪换行"技巧, 由
# make_scan_buffer 的 lines 表复现: 续行内的 token 报逻辑行起始的物理行号且插入
# 符行显示拼接后的文本, 续行之后的 token 报物理行号. 期望是在 T1.2 二进制(与归档
# 提交 e8c8608 行为逐字节相同)上实测并逐字节对照过的.

n_dg=0

# exp_diag <name> <input-printf> <expected-stderr-printf>: 在 $tmp 里以相对文件
# 名跑 -S(诊断里出现稳定文件名), 与期望 stderr 逐字节比对.
exp_diag() {
    name=$1; shift
    n_dg=$((n_dg + 1))
    printf "$1" > "$tmp/$name.c"
    printf "$2" > "$tmp/$name.expected"
    (cd "$tmp" && "$chibicc" -S -o /dev/null "$name.c" > /dev/null 2> "$name.out")
    cmp -s "$tmp/$name.out" "$tmp/$name.expected"
    check "diag/$name"
}

# 续行内的 token 报逻辑行起始的物理行号, 插入符行显示拼接后的文本.
exp_diag p2b 'int y;\nint x = 1 +\\\n@;\n' \
'p2b.c:2: int x = 1 +@;\n                    ^ expected an expression\n'

# 续行之后的 token 报物理行号.
exp_diag p2 'int y;\nint x = 1 +\\\n2;\n@\n' \
'p2.c:4: @\n        ^ variable name omitted\n'

# CRLF 的行号与显示(\r 不进入打印行).
exp_diag p3 'int x = ;\r\nint y;\r\n' \
'p3.c:1: int x = ;\n                ^ expected an expression\n'

# .loc 同源: 续行合并处的全部 .loc 落在逻辑行起始号(1).
n_dg=$((n_dg + 1))
printf 'int f(void) { int x = 1 +\\\n2; return x; }\n' > "$tmp/p2c.c"
p2c_loc=$(cd "$tmp" && "$chibicc" -S -o - p2c.c | grep '^  \.loc ' | sort -u)
[ "$p2c_loc" = "  .loc 1 1" ]
check "diag/p2c_loc"

echo "trivia lock: $n_e -E -P samples, $n_lm -E linemarker samples, $n_d dump samples, $n_rt round-trip files, $n_rb boundary samples, $n_dg anchor cases"
