#!/bin/bash
# 诊断锁定测试 (PLAN R0.1, A0.1 扩): 逐字节锁定拆分线终态时 parse.c 的全部 33 处 error_tok
# (判定表 A-D; 忠实层收尾线后 B/C/D 的 18 处已移入 sema 层, 其中初始化器的 6 处 (c01-c06)
# 随工单 #72 迁入 sema-init.c, 成员解析与泛型选择的 6 处 (c07-c11, d03) 随工单 #74 迁入
# sema-annotate.c, 其余 6 处 (b01-b04, d01, d02) 在 sema.c; parse 现仅剩判定表 A 的 15 处),
# sema 判定表 E 错误路径, 以及夹在降级代码里的 66 处检查的 "stderr 文案 + 插入符位置". 每个用例 = 一个
# 编译失败的独立源码片段 + 期望的 stderr 原文; 运行时在临时目录里以 <用例名>.c 编译,
# stderr 与期望逐字节 diff.
#
# 用途: 忠实层收尾线(R2)把大量检查从 parse 移入 sema, codegen 直连线(A)把降级从 sema
# 移入了 codegen, 两条线均已落地; 搬移时 "文案 + 锚点" 必须保真, 保真时本测试不修改即
# 通过, 若锚点 token 需要重新指定, 须在同一提交内更新期望并记录偏差.
#
# 已锁定的 4.2c 诊断时机规范(拆分线偏差, 由本测试拍板为标准):
#   - "too many arguments" 锚定调用右括号 (ND_FUNCALL.tok);
#   - 块域 "void x;" / "void x = <初始化器>;" 锚定被声明的名字 (ND_DECL.tok, R3.1 的
#     新锚点规范), 块域 static 路径仍锚 "=".
#
# 覆盖清单: 判定表 A 15 处 + B 4 处 + C 11 处 + D 3 处 = 拆分线终态 parse.c 的全部 33 处
# error_tok(B/C/D 18 处此后移入 sema 层, 初始化器的 6 处 (c01-c06) 现于 sema-init.c,
# 成员解析与泛型选择的 6 处 (c07-c11, d03) 现于 sema-annotate.c);
# 判定表 E 10 处中的 9 处, 另加 e11/e12(C2 审计修复的 enum 常量越界诊断:
# 显式值与隐式递增各一例) 与 e13(for-init 链的同名重复声明); f 系列 74 处
# (A0.1 的 9 处, 夹在降级里的检查; 2026-09-29 基线缺陷修复随修锁定的 f10/f11;
# 2026-10-19 审计修复的 f12; 2026-11-25 审计修复的 f13-f16: sema 通用左值检查;
# f17/f18: TY_VLA 与 TY_FUNC 拒绝路径; 2026-11-28 接受性收紧的 f19-f31: 指针
# 算术的整数操作数与对象指针约束, spec #51 工单 #53; 同日下标与裸加减同规的
# f32-f34, 工单 #54; 同日 review 补锁的 f35-f39: 判定已同规但未锁例的
# 复合减 flonum, 函数指针加减与 struct 相加); 2026-12-01 零变化归位的
# f40-f57: `&` 非左值与六个运算符的 flonum 操作数随 spec #55 工单 #84
# 移入 sema; 工单 #86 把六个运算符的文案切为 `invalid operands`; 工单
# #87 按 C11 补全整数操作数约束, f58-f66 逐个锁定 struct, union, 指针,
# 数组, 函数指示符, VLA, void 与移位右侧 flonum 的拒绝; T4 的 review 补锁
# f67-f74: `&` 例外集合的负侧, gen_addr 的 cast 形态限制与零变化归位的
# 有意偏差;
# g 系列 11 处 (2026-10-19 审计修复: u8 拼接与位域宽度
# 校验; 2026-10-20 审计修复: struct/union tag 重定义; 2026-10-21 审计修复: 整数常量
# 溢出诊断). 合计 131 例. 唯一未覆盖: sema.c 的 "redeclared as a different kind of
# symbol" - find_func 只返回 is_function 为真的对象, 该守卫恒假, 当前树中不可达.
# 另: 文件域 "void x;" 当前被接受(无检查), 亦无用例.
#
# 用法: test/diagnostic.sh ./chibicc (由 make test 与 make test-stage2 调用)

[ $# -ne 1 ] && { echo "usage: $0 <compiler>  (例: ./chibicc)" >&2; exit 2; }

chibicc="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
tmp=`mktemp -d /tmp/chibicc-diag-XXXXXX`
trap 'rm -rf $tmp' INT TERM HUP EXIT

names=""

# snippet <name>: 后随 heredoc 为触发该诊断的源码片段.
snippet() {
    names="$names $1"
    cat > "$tmp/$1.c"
}

# expect <name>: 后随 heredoc 为期望的 stderr 原文(逐字节).
expect() {
    cat > "$tmp/$1.expected"
}

# ---- 判定表 A: parse.c 文法/词法可判 (15 处) ----

snippet a01_expected_identifier <<'SNIP'
int main() { goto; }
SNIP

expect a01_expected_identifier <<'WANT'
a01_expected_identifier.c:1: int main() { goto; }
                                              ^ expected an identifier
WANT

snippet a02_storage_class_not_allowed <<'SNIP'
int x = (static int)3;
SNIP

expect a02_storage_class_not_allowed <<'WANT'
a02_storage_class_not_allowed.c:1: int x = (static int)3;
                                            ^ storage class specifier is not allowed in this context
WANT

snippet a03_typedef_with_static <<'SNIP'
typedef static extern int x;
SNIP

expect a03_typedef_with_static <<'WANT'
a03_typedef_with_static.c:1: typedef static extern int x;
                                            ^ typedef may not be used together with static, extern, inline, __thread or _Thread_local
WANT

snippet a04_alignas_not_allowed <<'SNIP'
int x = (_Alignas(8) int)3;
SNIP

expect a04_alignas_not_allowed <<'WANT'
a04_alignas_not_allowed.c:1: int x = (_Alignas(8) int)3;
                                      ^ _Alignas is not allowed in this context
WANT

snippet a05_invalid_type <<'SNIP'
char float x;
SNIP

expect a05_invalid_type <<'WANT'
a05_invalid_type.c:1: char float x;
                           ^ invalid type
WANT

snippet a06_unknown_enum_type <<'SNIP'
enum Undeclared x;
SNIP

expect a06_unknown_enum_type <<'WANT'
a06_unknown_enum_type.c:1: enum Undeclared x;
                                ^ unknown enum type
WANT

snippet a07_not_an_enum_tag <<'SNIP'
struct S { int a; };
enum S x;
SNIP

expect a07_not_an_enum_tag <<'WANT'
a07_not_an_enum_tag.c:2: enum S x;
                              ^ not an enum tag
WANT

snippet a08_variable_name_omitted_block <<'SNIP'
int main() { int 5; }
SNIP

expect a08_variable_name_omitted_block <<'WANT'
a08_variable_name_omitted_block.c:1: int main() { int 5; }
                                                      ^ variable name omitted
WANT

snippet a09_expected_field_designator <<'SNIP'
struct S { int a; };
struct S s = {.+ = 1};
SNIP

expect a09_expected_field_designator <<'WANT'
a09_expected_field_designator.c:2: struct S s = {.+ = 1};
                                                  ^ expected a field designator
WANT

snippet a10_expected_string_literal <<'SNIP'
int main() { asm(1); }
SNIP

expect a10_expected_string_literal <<'WANT'
a10_expected_string_literal.c:1: int main() { asm(1); }
                                                  ^ expected string literal
WANT

snippet a11_unknown_attribute <<'SNIP'
struct __attribute__((nonsense)) S { int a; };
SNIP

expect a11_unknown_attribute <<'WANT'
a11_unknown_attribute.c:1: struct __attribute__((nonsense)) S { int a; };
                                                 ^ unknown attribute
WANT

snippet a12_expected_an_expression <<'SNIP'
int main() { int x = ; }
SNIP

expect a12_expected_an_expression <<'WANT'
a12_expected_an_expression.c:1: int main() { int x = ; }
                                                     ^ expected an expression
WANT

snippet a13_typedef_name_omitted <<'SNIP'
typedef int 5;
SNIP

expect a13_typedef_name_omitted <<'WANT'
a13_typedef_name_omitted.c:1: typedef int 5;
                                          ^ typedef name omitted
WANT

snippet a14_function_name_omitted <<'SNIP'
int ()() { return 0; }
SNIP

expect a14_function_name_omitted <<'WANT'
a14_function_name_omitted.c:1: int ()() { return 0; }
                                    ^ function name omitted
WANT

snippet a15_variable_name_omitted_global <<'SNIP'
int 5;
SNIP

expect a15_variable_name_omitted_global <<'WANT'
a15_variable_name_omitted_global.c:1: int 5;
                                          ^ variable name omitted
WANT

# ---- 判定表 B: 解析器上下文状态 (4 处) ----

snippet b01_stray_case <<'SNIP'
int main() { case 1: return 0; }
SNIP

expect b01_stray_case <<'WANT'
b01_stray_case.c:1: int main() { case 1: return 0; }
                                 ^ stray case
WANT

snippet b02_stray_default <<'SNIP'
int main() { default: return 0; }
SNIP

expect b02_stray_default <<'WANT'
b02_stray_default.c:1: int main() { default: return 0; }
                                    ^ stray default
WANT

snippet b03_stray_break <<'SNIP'
int main() { break; }
SNIP

expect b03_stray_break <<'WANT'
b03_stray_break.c:1: int main() { break; }
                                  ^ stray break
WANT

snippet b04_stray_continue <<'SNIP'
int main() { continue; }
SNIP

expect b04_stray_continue <<'WANT'
b04_stray_continue.c:1: int main() { continue; }
                                     ^ stray continue
WANT

# ---- 判定表 C: 建树必需 (11 处) ----

snippet c01_designator_exceeds_begin <<'SNIP'
int x[2] = {[5] = 1};
SNIP

expect c01_designator_exceeds_begin <<'WANT'
c01_designator_exceeds_begin.c:1: int x[2] = {[5] = 1};
                                                ^ array designator index exceeds array bounds
WANT

snippet c02_designator_exceeds_end <<'SNIP'
int x[2] = {[1 ... 5] = 1};
SNIP

expect c02_designator_exceeds_end <<'WANT'
c02_designator_exceeds_end.c:1: int x[2] = {[1 ... 5] = 1};
                                                    ^ array designator index exceeds array bounds
WANT

snippet c03_designator_range_empty <<'SNIP'
int x[4] = {[2 ... 1] = 1};
SNIP

expect c03_designator_range_empty <<'WANT'
c03_designator_range_empty.c:1: int x[4] = {[2 ... 1] = 1};
                                                    ^ array designator range [2, 1] is empty
WANT

snippet c04_struct_no_such_member_init <<'SNIP'
struct S { int a; };
struct S s = {.b = 1};
SNIP

expect c04_struct_no_such_member_init <<'WANT'
c04_struct_no_such_member_init.c:2: struct S s = {.b = 1};
                                                   ^ struct has no such member
WANT

snippet c05_array_index_non_array <<'SNIP'
struct S { int a; };
struct S s = {.a[0] = 1};
SNIP

expect c05_array_index_non_array <<'WANT'
c05_array_index_non_array.c:2: struct S s = {.a[0] = 1};
                                               ^ array index in non-array initializer
WANT

snippet c06_field_name_not_in_struct <<'SNIP'
int x[2] = {[0].a = 1};
SNIP

expect c06_field_name_not_in_struct <<'WANT'
c06_field_name_not_in_struct.c:1: int x[2] = {[0].a = 1};
                                                 ^ field name not in struct or union initializer
WANT

snippet c07_invalid_ptr_deref <<'SNIP'
struct S { int a; };
void f(struct S s) { s->a; }
SNIP

expect c07_invalid_ptr_deref <<'WANT'
c07_invalid_ptr_deref.c:2: void f(struct S s) { s->a; }
                                                 ^ invalid pointer dereference
WANT

snippet c08_void_ptr_deref <<'SNIP'
void f(void *p) { p->a; }
SNIP

expect c08_void_ptr_deref <<'WANT'
c08_void_ptr_deref.c:1: void f(void *p) { p->a; }
                                           ^ dereferencing a void pointer
WANT

snippet c09_not_struct_arrow <<'SNIP'
void f(int *p) { p->a; }
SNIP

expect c09_not_struct_arrow <<'WANT'
c09_not_struct_arrow.c:1: void f(int *p) { p->a; }
                                            ^ not a struct nor a union
WANT

snippet c10_not_struct_dot <<'SNIP'
void f(int x) { x.a; }
SNIP

expect c10_not_struct_dot <<'WANT'
c10_not_struct_dot.c:1: void f(int x) { x.a; }
                                        ^ not a struct nor a union
WANT

snippet c11_no_such_member <<'SNIP'
struct S { int a; };
void f(struct S *s) { s->b; }
SNIP

expect c11_no_such_member <<'WANT'
c11_no_such_member.c:2: void f(struct S *s) { s->b; }
                                                 ^ no such member
WANT

# ---- 判定表 D: 常量求值/语法选择顺带 (3 处) ----

snippet d01_vla_initialized <<'SNIP'
void f(int n) { int x[n] = {1}; }
SNIP

expect d01_vla_initialized <<'WANT'
d01_vla_initialized.c:1: void f(int n) { int x[n] = {1}; }
                                                  ^ variable-sized object may not be initialized
WANT

snippet d02_empty_case_range <<'SNIP'
int main() { int x; switch (x) { case 2 ... 1: return 0; } }
SNIP

expect d02_empty_case_range <<'WANT'
d02_empty_case_range.c:1: int main() { int x; switch (x) { case 2 ... 1: return 0; } }
                                                                       ^ empty case range specified
WANT

snippet d03_generic_not_compatible <<'SNIP'
int main() { int x = _Generic(1, double: 0); return x; }
SNIP

expect d03_generic_not_compatible <<'WANT'
d03_generic_not_compatible.c:1: int main() { int x = _Generic(1, double: 0); return x; }
                                                             ^ controlling expression type not compatible with any generic association type
WANT

# ---- 判定表 E: sema (9 处; redeclared-kind 不可达, 见文件头) ----

snippet e01_not_a_function <<'SNIP'
int main() { int x; x(); }
SNIP

expect e01_not_a_function <<'WANT'
e01_not_a_function.c:1: int main() { int x; x(); }
                                            ^ not a function
WANT

snippet e02_too_many_args <<'SNIP'
int f(int a);
int main() { f(1, 2); }
SNIP

expect e02_too_many_args <<'WANT'
e02_too_many_args.c:2: int main() { f(1, 2); }
                                          ^ too many arguments
WANT

snippet e03_too_few_args <<'SNIP'
int f(int a);
int main() { f(); }
SNIP

expect e03_too_few_args <<'WANT'
e03_too_few_args.c:2: int main() { f(); }
                                     ^ too few arguments
WANT

snippet e04_bitfield_addr <<'SNIP'
struct S { int a : 4; };
int main() { struct S s; int *p = &s.a; }
SNIP

expect e04_bitfield_addr <<'WANT'
e04_bitfield_addr.c:2: int main() { struct S s; int *p = &s.a; }
                                                         ^ cannot take address of bitfield
WANT

snippet e05_void_decl_block <<'SNIP'
int main() { void x; }
SNIP

expect e05_void_decl_block <<'WANT'
e05_void_decl_block.c:1: int main() { void x; }
                                           ^ variable declared void
WANT

snippet e06_void_decl_block_init <<'SNIP'
int main() { void x = 1; }
SNIP

expect e06_void_decl_block_init <<'WANT'
e06_void_decl_block_init.c:1: int main() { void x = 1; }
                                                ^ variable declared void
WANT

snippet e07_void_decl_static <<'SNIP'
int main() { static void x = 1; }
SNIP

expect e07_void_decl_static <<'WANT'
e07_void_decl_static.c:1: int main() { static void x = 1; }
                                                     ^ variable declared void
WANT

snippet e08_incomplete_type <<'SNIP'
struct S;
int main() { struct S x; }
SNIP

expect e08_incomplete_type <<'WANT'
e08_incomplete_type.c:2: int main() { struct S x; }
                                               ^ variable has incomplete type
WANT

snippet e09_redefinition <<'SNIP'
void f() {}
void f() {}
SNIP

expect e09_redefinition <<'WANT'
e09_redefinition.c:2: void f() {}
                               ^ redefinition of f
WANT

snippet e10_static_follows_nonstatic <<'SNIP'
int x();
static int x();
SNIP

expect e10_static_follows_nonstatic <<'WANT'
e10_static_follows_nonstatic.c:2: static int x();
                                                ^ static declaration follows a non-static declaration
WANT

snippet e11_enum_value_out_of_range <<'SNIP'
enum E { X = 0x100000000 };
SNIP

expect e11_enum_value_out_of_range <<'WANT'
e11_enum_value_out_of_range.c:1: enum E { X = 0x100000000 };
                                              ^ enum constant value is out of range for int
WANT

snippet e12_enum_implicit_overflow <<'SNIP'
enum E { X = 2147483647, Y };
SNIP

expect e12_enum_implicit_overflow <<'WANT'
e12_enum_implicit_overflow.c:1: enum E { X = 2147483647, Y };
                                                         ^ enum constant value is out of range for int
WANT

snippet e13_for_init_redefinition <<'SNIP'
int main() { for (int i = 0, i = 1; ; ) ; }
SNIP

expect e13_for_init_redefinition <<'WANT'
e13_for_init_redefinition.c:1: int main() { for (int i = 0, i = 1; ; ) ; }
                                                            ^ redefinition of i
WANT

# ---- f 系列: 夹在降级代码里的检查 (66 处, PLAN A0.1 + 基线缺陷与审计修复 + spec #55 零变化归位) ----
# 这些诊断的 error_tok 今天位于本线要搬进 codegen 的降级路径上或紧挨着它, 而检查本身
# 按判据 2 必须留在 sema. 搬运前先把 "文案 + 锚点" 锁住, 否则丢掉或漂移都不会被任何
# 闸门看见(语料里只有合法 C). 对应关系:
#   f01 add_type 的 ND_ASSIGN 数组左值检查(留 sema);
#   f02/f03 同一检查, 但只有经 to_assign / new_inc_dec 降级后才到达(A5.1 搬走降级);
#   f04 裸 `p + q` 的 invalid operands: sema 标注 pass 的 canonical 接受性谓词
#       (A4.1 搬走 new_add, 检查留 sema; #52 起裸形态, 复合赋值与常量求值器
#       共用该谓词, #53 起自增自减同判, #54 起下标同判);
#   f05 resolve_labels 的配对检查(A2.1 搬走标签分配, 检查留 sema);
#   f06 常量表达式里的下标 - 今天 add_type 已把它降成 DEREF, eval2 没有 DEREF 的 case,
#       落到函数末尾的 error_tok; A1.1 给 eval 补上忠实的 ND_SUBSCRIPT 之后, 这条路径必须
#       报同一文案同一锚点(下标节点自己的 tok);
#   f07 求值器对函数调用的 not a compile-time constant;
#   f08/f09 add_type 的 ND_DEREF 两检查(A3.1 改 ND_DEREF 的函数消解分支);
#   f10/f11 裸 `1 - p` 与复合 `i -= p` 的 invalid operands: 同一谓词, f10 在标注 pass,
#       f11 在复合赋值的 sema 期检查, 锚点同为运算符 token - f11 原先由 compound_op 路由
#       进 codegen new_sub 报出, #52 把它平移到 sema 期, 文案, 锚点与退出码一字不动
#       (A4.1 搬走 new_sub, 检查留 sema). 2026-09-29 给 new_sub 该分支补上
#       `lhs->ty->base &&` 守卫后, 这条路径由段错误转为诊断, 两例随修复锁定.
# 刻意不锁: ptr-ptr 的常量表达式(`int a[2]; long d = a - a;`). 它的两个操作数都会报错, 报哪一个
# 取决于 `eval2(lhs) - eval(rhs)` 的求值顺序, 而 C 不规定它: clang 编出的 chibicc 先求 lhs
# (锚第一个 a), chibicc 自举出的 stage2 先求 rhs(锚第二个 a) - 因为 codegen 的整数二元运算
# 是 `gen_expr(rhs); push; gen_expr(lhs); pop`(rhs 先). 于是同一份期望在 make test 与
# make test-stage2 里必然有一个失败. 该路径改用正向锁: `int *q = &s.x + 1;` 发 `.quad s+4`,
# 由汇编快照闸门看住(A10.2 补用例).
# 曾不可锁(2026-09-29 修复): f10/f11 的路径在守卫补上之前是崩溃而非诊断 - "1 - p" 在
# new_sub 的 VLA 分支上解引用 NULL 直接段错误(上游 07f9010 起), 用户拍板后单起提交修复.

snippet f01_assign_to_array <<'SNIP'
int main() { int a[2]; a = 0; }
SNIP

expect f01_assign_to_array <<'WANT'
f01_assign_to_array.c:1: int main() { int a[2]; a = 0; }
                                                ^ not an lvalue
WANT

snippet f02_compound_assign_to_array <<'SNIP'
int main() { int a[2]; a += 1; }
SNIP

expect f02_compound_assign_to_array <<'WANT'
f02_compound_assign_to_array.c:1: int main() { int a[2]; a += 1; }
                                                           ^ not an lvalue
WANT

snippet f03_incdec_array <<'SNIP'
int main() { int x[2]; x++; }
SNIP

expect f03_incdec_array <<'WANT'
f03_incdec_array.c:1: int main() { int x[2]; x++; }
                                              ^ not an lvalue
WANT

snippet f04_invalid_operands_add <<'SNIP'
void f(int *p, int *q) { p + q; }
SNIP

expect f04_invalid_operands_add <<'WANT'
f04_invalid_operands_add.c:1: void f(int *p, int *q) { p + q; }
                                                         ^ invalid operands
WANT

snippet f05_undeclared_label <<'SNIP'
int main() { goto L; }
SNIP

expect f05_undeclared_label <<'WANT'
f05_undeclared_label.c:1: int main() { goto L; }
                                            ^ use of undeclared label
WANT

snippet f06_subscript_not_constant <<'SNIP'
int a[2]; int x = a[0];
SNIP

expect f06_subscript_not_constant <<'WANT'
f06_subscript_not_constant.c:1: int a[2]; int x = a[0];
                                                   ^ not a compile-time constant
WANT

snippet f07_call_not_constant <<'SNIP'
int g(void); int x = g();
SNIP

expect f07_call_not_constant <<'WANT'
f07_call_not_constant.c:1: int g(void); int x = g();
                                                  ^ not a compile-time constant
WANT

snippet f08_void_deref_star <<'SNIP'
void f(void *p) { *p; }
SNIP

expect f08_void_deref_star <<'WANT'
f08_void_deref_star.c:1: void f(void *p) { *p; }
                                           ^ dereferencing a void pointer
WANT

snippet f09_nonptr_deref_star <<'SNIP'
void f(int x) { *x; }
SNIP

expect f09_nonptr_deref_star <<'WANT'
f09_nonptr_deref_star.c:1: void f(int x) { *x; }
                                           ^ invalid pointer dereference
WANT

snippet f10_sub_invalid_operands <<'SNIP'
void f(int *p) { 1 - p; }
SNIP

expect f10_sub_invalid_operands <<'WANT'
f10_sub_invalid_operands.c:1: void f(int *p) { 1 - p; }
                                                 ^ invalid operands
WANT

snippet f11_compound_sub_invalid_operands <<'SNIP'
void f(int *p) { int i; i -= p; }
SNIP

expect f11_compound_sub_invalid_operands <<'WANT'
f11_compound_sub_invalid_operands.c:1: void f(int *p) { int i; i -= p; }
                                                                 ^ invalid operands
WANT

# f12: ND_EXCH's type check used the ND_CAS-only `cas_addr` field as its
# anchor; the field is NULL for ND_EXCH, so the diagnostic was a crash.
# The anchor is the left operand.
snippet f12_exchange_pointer_expected <<'SNIP'
int f(int a, int b) { return __builtin_atomic_exchange(a, b); }
SNIP

expect f12_exchange_pointer_expected <<'WANT'
f12_exchange_pointer_expected.c:1: int f(int a, int b) { return __builtin_atomic_exchange(a, b); }
                                                                                          ^ pointer expected
WANT

# f13-f16: 2026-11-25 审计修复 (issue #32): 普通赋值, 复合赋值与自增
# 自减共用 sema 的通用左值检查; 锚点是左操作数 (四个片段中的 `1`).
snippet f13_assign_to_literal <<'SNIP'
int main() { 1 = 2; }
SNIP

expect f13_assign_to_literal <<'WANT'
f13_assign_to_literal.c:1: int main() { 1 = 2; }
                                        ^ not an lvalue
WANT

snippet f14_compound_assign_to_literal <<'SNIP'
int main() { 1 += 2; }
SNIP

expect f14_compound_assign_to_literal <<'WANT'
f14_compound_assign_to_literal.c:1: int main() { 1 += 2; }
                                                 ^ not an lvalue
WANT

snippet f15_post_increment_literal <<'SNIP'
int main() { 1++; }
SNIP

expect f15_post_increment_literal <<'WANT'
f15_post_increment_literal.c:1: int main() { 1++; }
                                             ^ not an lvalue
WANT

snippet f16_post_decrement_literal <<'SNIP'
int main() { 1--; }
SNIP

expect f16_post_decrement_literal <<'WANT'
f16_post_decrement_literal.c:1: int main() { 1--; }
                                             ^ not an lvalue
WANT

# f17/f18: 2026-11-26 review 补锁的 TY_VLA 与 TY_FUNC 拒绝路径 (issue #31).
# 数组目标已由 f01 锁定; 这里覆盖类型不可修改但不是数组的两种目标:
# 变长数组 (ND_VAR 的类型为 TY_VLA) 与函数标识符 (TY_FUNC).
snippet f17_vla_assign <<'SNIP'
int main(int n) { int a[n]; a = 0; }
SNIP

expect f17_vla_assign <<'WANT'
f17_vla_assign.c:1: int main(int n) { int a[n]; a = 0; }
                                                ^ not an lvalue
WANT

snippet f18_function_assign <<'SNIP'
int f(void); int main() { f = 0; }
SNIP

expect f18_function_assign <<'WANT'
f18_function_assign.c:1: int f(void); int main() { f = 0; }
                                                   ^ not an lvalue
WANT

# f19-f31: 2026-11-28 接受性收紧 (#53, ADR 0003): 指针侧的加减操作数必须是
# 整数, 且指针必须指向对象类型 - flonum, struct 与函数指针 (含函数指示符)
# 参与算术一律拒绝, ++/-- 以 (左值, 整数 1) 接入同一判定, 细则对照系统 gcc
# 核定. 其中 f25/f28/f31 是 #52 后现行已拒但未锁的组合, 随本组补锁; 其余
# 各例此前被静默错发射或令编译器崩溃 (scale_rhs 解引用 NULL base, 上游
# 继承的 add 侧洞, 减法侧同型洞已由 2026-09-29 守卫单独修过). gcc 对函数
# 指针算术默认仅 -Wpointer-arith 警告, 按 ADR 0003 拒绝是有意偏离.
snippet f19_add_ptr_flonum <<'SNIP'
void f(int *p) { p + 3.0; }
SNIP

expect f19_add_ptr_flonum <<'WANT'
f19_add_ptr_flonum.c:1: void f(int *p) { p + 3.0; }
                                           ^ invalid operands
WANT

snippet f20_add_flonum_ptr <<'SNIP'
void f(int *p) { 3.0 + p; }
SNIP

expect f20_add_flonum_ptr <<'WANT'
f20_add_flonum_ptr.c:1: void f(int *p) { 3.0 + p; }
                                             ^ invalid operands
WANT

snippet f21_add_ptr_struct <<'SNIP'
struct S { int x; };
void f(int *p, struct S s) { p + s; }
SNIP

expect f21_add_ptr_struct <<'WANT'
f21_add_ptr_struct.c:2: void f(int *p, struct S s) { p + s; }
                                                       ^ invalid operands
WANT

snippet f22_add_struct_int <<'SNIP'
struct S { int x; };
void f(struct S s) { s + 1; }
SNIP

expect f22_add_struct_int <<'WANT'
f22_add_struct_int.c:2: void f(struct S s) { s + 1; }
                                               ^ invalid operands
WANT

snippet f23_add_func_designator <<'SNIP'
void foo(void);
void f(void) { foo + 1; }
SNIP

expect f23_add_func_designator <<'WANT'
f23_add_func_designator.c:2: void f(void) { foo + 1; }
                                                ^ invalid operands
WANT

snippet f24_sub_vla_ptr_flonum <<'SNIP'
void f(int n) { int v[n]; int (*vp)[n] = &v; vp - 3.0; }
SNIP

expect f24_sub_vla_ptr_flonum <<'WANT'
f24_sub_vla_ptr_flonum.c:1: void f(int n) { int v[n]; int (*vp)[n] = &v; vp - 3.0; }
                                                                            ^ invalid operands
WANT

snippet f25_compound_add_ptr_ptr <<'SNIP'
void f(int *p, int *q) { p += q; }
SNIP

expect f25_compound_add_ptr_ptr <<'WANT'
f25_compound_add_ptr_ptr.c:1: void f(int *p, int *q) { p += q; }
                                                         ^ invalid operands
WANT

snippet f26_compound_add_ptr_flonum <<'SNIP'
void f(int *p) { p += 3.0; }
SNIP

expect f26_compound_add_ptr_flonum <<'WANT'
f26_compound_add_ptr_flonum.c:1: void f(int *p) { p += 3.0; }
                                                    ^ invalid operands
WANT

snippet f27_compound_add_struct_int <<'SNIP'
struct S { int x; };
void f(struct S s) { s += 1; }
SNIP

expect f27_compound_add_struct_int <<'WANT'
f27_compound_add_struct_int.c:2: void f(struct S s) { s += 1; }
                                                        ^ invalid operands
WANT

snippet f28_compound_sub_struct_int <<'SNIP'
struct S { int x; };
void f(struct S s) { s -= 1; }
SNIP

expect f28_compound_sub_struct_int <<'WANT'
f28_compound_sub_struct_int.c:2: void f(struct S s) { s -= 1; }
                                                        ^ invalid operands
WANT

snippet f29_incdec_struct <<'SNIP'
struct S { int x; };
void f(struct S s) { s++; }
SNIP

expect f29_incdec_struct <<'WANT'
f29_incdec_struct.c:2: void f(struct S s) { s++; }
                                             ^ invalid operands
WANT

snippet f30_incdec_func_ptr <<'SNIP'
void foo(void);
void f(void) { void (*fp)(void) = foo; fp++; }
SNIP

expect f30_incdec_func_ptr <<'WANT'
f30_incdec_func_ptr.c:2: void f(void) { void (*fp)(void) = foo; fp++; }
                                                                  ^ invalid operands
WANT

snippet f31_sub_ptr_flonum <<'SNIP'
void f(int *p) { p - 3.0; }
SNIP

expect f31_sub_ptr_flonum <<'WANT'
f31_sub_ptr_flonum.c:1: void f(int *p) { p - 3.0; }
                                           ^ invalid operands
WANT

# f32-f34: 2026-11-28 下标同规 (#54, ADR 0003): 下标的操作数接受性改调 canonical
# 谓词 - 下标是 `*(x + y)`, 与裸加减同一判定, 指针侧须为指向对象类型的指针,
# 配对操作数须为整数. p[s] / 3.0[p] / p[3.0] 此前被 sema 放行, 由 codegen 的
# 缩放静默错发射; s[1] 的既有拒绝与下标的解引用 / void 检查留在原位不变.
snippet f32_subscript_ptr_struct <<'SNIP'
struct S { int x; };
void f(int *p, struct S s) { p[s]; }
SNIP

expect f32_subscript_ptr_struct <<'WANT'
f32_subscript_ptr_struct.c:2: void f(int *p, struct S s) { p[s]; }
                                                            ^ invalid operands
WANT

snippet f33_subscript_flonum_ptr <<'SNIP'
void f(int *p) { 3.0[p]; }
SNIP

expect f33_subscript_flonum_ptr <<'WANT'
f33_subscript_flonum_ptr.c:1: void f(int *p) { 3.0[p]; }
                                                  ^ invalid operands
WANT

snippet f34_subscript_ptr_flonum <<'SNIP'
void f(int *p) { p[3.0]; }
SNIP

expect f34_subscript_ptr_flonum <<'WANT'
f34_subscript_ptr_flonum.c:1: void f(int *p) { p[3.0]; }
                                                ^ invalid operands
WANT

# f35-f39: 2026-11-28 review 补锁 (spec #51): 这些组合的判定在 #53/#54 已
# 同规, 此前无用例 - 复合减的 flonum (`p -= 3.0`, 故事 7 点名), 函数指针的
# 裸加与差 (`fp + 1`, `p + fp`, `fp - fp`), struct 相加 (`s + s`).
snippet f35_compound_sub_ptr_flonum <<'SNIP'
void f(int *p) { p -= 3.0; }
SNIP

expect f35_compound_sub_ptr_flonum <<'WANT'
f35_compound_sub_ptr_flonum.c:1: void f(int *p) { p -= 3.0; }
                                                    ^ invalid operands
WANT

snippet f36_add_func_ptr_int <<'SNIP'
void foo(void);
void f(void) { void (*fp)(void) = foo; fp + 1; }
SNIP

expect f36_add_func_ptr_int <<'WANT'
f36_add_func_ptr_int.c:2: void f(void) { void (*fp)(void) = foo; fp + 1; }
                                                                    ^ invalid operands
WANT

snippet f37_add_struct_struct <<'SNIP'
struct S { int x; };
void f(struct S s) { s + s; }
SNIP

expect f37_add_struct_struct <<'WANT'
f37_add_struct_struct.c:2: void f(struct S s) { s + s; }
                                                  ^ invalid operands
WANT

snippet f38_add_ptr_func_ptr <<'SNIP'
void foo(void);
void f(int *p) { void (*fp)(void) = foo; p + fp; }
SNIP

expect f38_add_ptr_func_ptr <<'WANT'
f38_add_ptr_func_ptr.c:2: void f(int *p) { void (*fp)(void) = foo; p + fp; }
                                                                     ^ invalid operands
WANT

snippet f39_sub_func_ptr_func_ptr <<'SNIP'
void foo(void);
void f(void) { void (*fp)(void) = foo; void (*fq)(void) = foo; fp - fq; }
SNIP

expect f39_sub_func_ptr_func_ptr <<'WANT'
f39_sub_func_ptr_func_ptr.c:2: void f(void) { void (*fp)(void) = foo; void (*fq)(void) = foo; fp - fq; }
                                                                                                 ^ invalid operands
WANT

# f40-f57: 2026-12-01 零变化归位 (spec #55 工单 #84): `&` 非左值与
# `% & | ^ << >>` 的 flonum 操作数改由 sema 在标注期拒绝, 锚点与退出码与
# 旧 codegen 兜底逐字节一致. f40-f45 覆盖字面量, 二元式, 条件式,
# 赋值, 调用与 cast, 锚点是失败叶子自身的 token (`+`, `?`, `=` 与调用的
# `)`, cast 的 `(`); f46-f57 是六个运算符的 double / long double 代表
# 形态, 锚点为运算符 token, 文案随工单 #86 从旧兜底的 `invalid expression`
# 切为接受性检查的规范文案 `invalid operands` (接受集合不变). 移位右侧的
# flonum 洞 (`1 << 2.0`) 由 #87 的 f66 锁定, 不在本组.
snippet f40_addr_of_literal <<'SNIP'
int main() { int *p = &1; }
SNIP

expect f40_addr_of_literal <<'WANT'
f40_addr_of_literal.c:1: int main() { int *p = &1; }
                                                ^ not an lvalue
WANT

snippet f41_addr_of_binary <<'SNIP'
int main() { int a, b; int *p = &(a + b); }
SNIP

expect f41_addr_of_binary <<'WANT'
f41_addr_of_binary.c:1: int main() { int a, b; int *p = &(a + b); }
                                                            ^ not an lvalue
WANT

snippet f42_addr_of_conditional <<'SNIP'
int main() { int a, b, c; int *p = &(a ? b : c); }
SNIP

expect f42_addr_of_conditional <<'WANT'
f42_addr_of_conditional.c:1: int main() { int a, b, c; int *p = &(a ? b : c); }
                                                                    ^ not an lvalue
WANT

snippet f43_addr_of_assignment <<'SNIP'
int main() { int a; int *p = &(a = 1); }
SNIP

expect f43_addr_of_assignment <<'WANT'
f43_addr_of_assignment.c:1: int main() { int a; int *p = &(a = 1); }
                                                             ^ not an lvalue
WANT

snippet f44_addr_of_call <<'SNIP'
int f(void);
int main() { int *p = &f(); }
SNIP

expect f44_addr_of_call <<'WANT'
f44_addr_of_call.c:2: int main() { int *p = &f(); }
                                               ^ not an lvalue
WANT

snippet f45_addr_of_cast <<'SNIP'
int main() { int a; int *p = &(int)a; }
SNIP

expect f45_addr_of_cast <<'WANT'
f45_addr_of_cast.c:1: int main() { int a; int *p = &(int)a; }
                                                    ^ not an lvalue
WANT

snippet f46_mod_double <<'SNIP'
void f(void) { 1.0 % 2; }
SNIP

expect f46_mod_double <<'WANT'
f46_mod_double.c:1: void f(void) { 1.0 % 2; }
                                       ^ invalid operands
WANT

snippet f47_bitand_double <<'SNIP'
void f(void) { 1.0 & 2; }
SNIP

expect f47_bitand_double <<'WANT'
f47_bitand_double.c:1: void f(void) { 1.0 & 2; }
                                          ^ invalid operands
WANT

snippet f48_bitor_double <<'SNIP'
void f(void) { 1.0 | 2; }
SNIP

expect f48_bitor_double <<'WANT'
f48_bitor_double.c:1: void f(void) { 1.0 | 2; }
                                         ^ invalid operands
WANT

snippet f49_bitxor_double <<'SNIP'
void f(void) { 1.0 ^ 2; }
SNIP

expect f49_bitxor_double <<'WANT'
f49_bitxor_double.c:1: void f(void) { 1.0 ^ 2; }
                                          ^ invalid operands
WANT

snippet f50_shl_double <<'SNIP'
void f(void) { 1.0 << 2; }
SNIP

expect f50_shl_double <<'WANT'
f50_shl_double.c:1: void f(void) { 1.0 << 2; }
                                       ^ invalid operands
WANT

snippet f51_shr_double <<'SNIP'
void f(void) { 1.0 >> 2; }
SNIP

expect f51_shr_double <<'WANT'
f51_shr_double.c:1: void f(void) { 1.0 >> 2; }
                                       ^ invalid operands
WANT

snippet f52_mod_ldouble <<'SNIP'
void f(void) { 1.0L % 2; }
SNIP

expect f52_mod_ldouble <<'WANT'
f52_mod_ldouble.c:1: void f(void) { 1.0L % 2; }
                                         ^ invalid operands
WANT

snippet f53_bitand_ldouble <<'SNIP'
void f(void) { 1.0L & 2; }
SNIP

expect f53_bitand_ldouble <<'WANT'
f53_bitand_ldouble.c:1: void f(void) { 1.0L & 2; }
                                            ^ invalid operands
WANT

snippet f54_bitor_ldouble <<'SNIP'
void f(void) { 1.0L | 2; }
SNIP

expect f54_bitor_ldouble <<'WANT'
f54_bitor_ldouble.c:1: void f(void) { 1.0L | 2; }
                                           ^ invalid operands
WANT

snippet f55_bitxor_ldouble <<'SNIP'
void f(void) { 1.0L ^ 2; }
SNIP

expect f55_bitxor_ldouble <<'WANT'
f55_bitxor_ldouble.c:1: void f(void) { 1.0L ^ 2; }
                                            ^ invalid operands
WANT

snippet f56_shl_ldouble <<'SNIP'
void f(void) { 1.0L << 2; }
SNIP

expect f56_shl_ldouble <<'WANT'
f56_shl_ldouble.c:1: void f(void) { 1.0L << 2; }
                                         ^ invalid operands
WANT

snippet f57_shr_ldouble <<'SNIP'
void f(void) { 1.0L >> 2; }
SNIP

expect f57_shr_ldouble <<'WANT'
f57_shr_ldouble.c:1: void f(void) { 1.0L >> 2; }
                                         ^ invalid operands
WANT

# f58 起: 工单 #87 按 C11 6.5.5p2 / 6.5.6p2 / 6.5.7p3 / 6.5.10p2 /
# 6.5.11p3 / 6.5.12 收紧 `% & | ^ << >>` 的操作数: 两侧都必须是整数
# 类型. 每个被拒的操作数族一条用例, 锚点仍是运算符 token, 文案沿用
# `invalid operands`. f58/f59 锁 struct 的左右两侧, f60 锁 union 的
# 右操作数, f61-f64 锁指针, 数组, 函数指示符与 VLA 的左操作数, f65 锁
# void 的左操作数, f66 锁移位的 flonum 右操作数.
snippet f58_struct_mod_lhs <<'SNIP'
struct S { int a; }; void f(void) { struct S s; s % 2; }
SNIP

expect f58_struct_mod_lhs <<'WANT'
f58_struct_mod_lhs.c:1: struct S { int a; }; void f(void) { struct S s; s % 2; }
                                                                          ^ invalid operands
WANT

snippet f59_struct_bitand_rhs <<'SNIP'
struct S { int a; }; void f(void) { struct S s; 1 & s; }
SNIP

expect f59_struct_bitand_rhs <<'WANT'
f59_struct_bitand_rhs.c:1: struct S { int a; }; void f(void) { struct S s; 1 & s; }
                                                                             ^ invalid operands
WANT

snippet f60_union_bitor_rhs <<'SNIP'
union U { int a; }; void f(void) { union U u; 1 | u; }
SNIP

expect f60_union_bitor_rhs <<'WANT'
f60_union_bitor_rhs.c:1: union U { int a; }; void f(void) { union U u; 1 | u; }
                                                                         ^ invalid operands
WANT

snippet f61_pointer_bitxor <<'SNIP'
void f(void) { int *p; p ^ 1; }
SNIP

expect f61_pointer_bitxor <<'WANT'
f61_pointer_bitxor.c:1: void f(void) { int *p; p ^ 1; }
                                                 ^ invalid operands
WANT

snippet f62_array_bitand <<'SNIP'
int a[2]; void f(void) { a & 1; }
SNIP

expect f62_array_bitand <<'WANT'
f62_array_bitand.c:1: int a[2]; void f(void) { a & 1; }
                                                 ^ invalid operands
WANT

snippet f63_function_bitand <<'SNIP'
int g(void); void f(void) { g & 1; }
SNIP

expect f63_function_bitand <<'WANT'
f63_function_bitand.c:1: int g(void); void f(void) { g & 1; }
                                                       ^ invalid operands
WANT

snippet f64_vla_bitor <<'SNIP'
void f(int n) { int a[n]; a | 1; }
SNIP

expect f64_vla_bitor <<'WANT'
f64_vla_bitor.c:1: void f(int n) { int a[n]; a | 1; }
                                               ^ invalid operands
WANT

snippet f65_void_mod <<'SNIP'
void f(void) { (void)1 % 2; }
SNIP

expect f65_void_mod <<'WANT'
f65_void_mod.c:1: void f(void) { (void)1 % 2; }
                                         ^ invalid operands
WANT

snippet f66_shift_rhs_double <<'SNIP'
void f(void) { 1 << 2.0; }
SNIP

expect f66_shift_rhs_double <<'WANT'
f66_shift_rhs_double.c:1: void f(void) { 1 << 2.0; }
                                           ^ invalid operands
WANT

# f67-f74: 2026-12-01 T4 code-review 补锁 (spec #55 工单 #85). f67-f69
# 锁定 #84 声明的 `&` 例外集合的负侧: 语句表达式与同型 struct cast 不是
# C11 左值, 归 #82; f70-f71 锁定 gen_addr 的 cast 形态限制, 整数与跨
# struct 转换的成员访问回到用户诊断, 转换本身的检查归 #91; f72-f74 锁定
# 零变化归位的有意偏差, `&` 检查在未求值上下文与初始化器中也更早报
# `not an lvalue`.
snippet f67_addr_of_stmt_expr <<'SNIP'
int main() { int a; void *p = &({ a; }); }
SNIP

expect f67_addr_of_stmt_expr <<'WANT'
f67_addr_of_stmt_expr.c:1: int main() { int a; void *p = &({ a; }); }
                                                          ^ not an lvalue
WANT

snippet f68_addr_of_same_struct_cast <<'SNIP'
struct S { int a; }; int main(void) { struct S s; void *p = &((struct S)s); }
SNIP

expect f68_addr_of_same_struct_cast <<'WANT'
f68_addr_of_same_struct_cast.c:1: struct S { int a; }; int main(void) { struct S s; void *p = &((struct S)s); }
                                                                                                ^ not an lvalue
WANT

snippet f69_addr_of_struct_stmt_expr <<'SNIP'
struct S { int a; }; int main(void) { struct S s; void *p = &({ s; }); }
SNIP

expect f69_addr_of_struct_stmt_expr <<'WANT'
f69_addr_of_struct_stmt_expr.c:1: struct S { int a; }; int main(void) { struct S s; void *p = &({ s; }); }
                                                                                               ^ not an lvalue
WANT

snippet f70_member_of_int_cast <<'SNIP'
struct S { int a; }; int main(void) { return ((struct S)1).a; }
SNIP

expect f70_member_of_int_cast <<'WANT'
f70_member_of_int_cast.c:1: struct S { int a; }; int main(void) { return ((struct S)1).a; }
                                                                          ^ not an lvalue
WANT

snippet f71_member_of_other_struct_cast <<'SNIP'
struct A { int a; int b; }; struct B { int x; int y; }; int main(void) { struct A v = {0}; return ((struct B)v).y; }
SNIP

expect f71_member_of_other_struct_cast <<'WANT'
f71_member_of_other_struct_cast.c:1: struct A { int a; int b; }; struct B { int x; int y; }; int main(void) { struct A v = {0}; return ((struct B)v).y; }
                                                                                                                                        ^ not an lvalue
WANT

snippet f72_addr_of_binary_in_sizeof <<'SNIP'
int a; long s = sizeof(&(a + a));
SNIP

expect f72_addr_of_binary_in_sizeof <<'WANT'
f72_addr_of_binary_in_sizeof.c:1: int a; long s = sizeof(&(a + a));
                                                             ^ not an lvalue
WANT

snippet f73_addr_of_binary_in_generic <<'SNIP'
int a; int g = _Generic(&(a + a), int *: 1, default: 2);
SNIP

expect f73_addr_of_binary_in_generic <<'WANT'
f73_addr_of_binary_in_generic.c:1: int a; int g = _Generic(&(a + a), int *: 1, default: 2);
                                                               ^ not an lvalue
WANT

snippet f74_addr_of_binary_in_initializer <<'SNIP'
int x, y; int *p = &(x + y);
SNIP

expect f74_addr_of_binary_in_initializer <<'WANT'
f74_addr_of_binary_in_initializer.c:1: int x, y; int *p = &(x + y);
                                                              ^ not an lvalue
WANT

# ---- g 系列: 2026-10-19 审计修复的新检查 (11 处) ----
# g01-g04: C11 6.4.5 的字符串字面量拼接约束, u8 不能与 u/U/L 拼接;
# g05-g08: C11 6.7.2.1p4 的位域宽度约束 (非负, 不超承载类型宽度, 整型);
# g09-g10: C11 6.7.2.3p1 的 tag 重定义 (同一作用域只能定义一次);
# g11: 整数常量超出 strtoul 的可表示范围.

snippet g01_u8_utf16_concat <<'SNIP'
char *p = u8"a" u"b";
SNIP

expect g01_u8_utf16_concat <<'WANT'
g01_u8_utf16_concat.c:1: char *p = u8"a" u"b";
                                         ^ unsupported non-standard concatenation of string literals
WANT

snippet g02_u8_utf32_concat <<'SNIP'
char *p = u8"a" U"b";
SNIP

expect g02_u8_utf32_concat <<'WANT'
g02_u8_utf32_concat.c:1: char *p = u8"a" U"b";
                                         ^ unsupported non-standard concatenation of string literals
WANT

snippet g03_u8_wide_concat <<'SNIP'
char *p = u8"a" L"b";
SNIP

expect g03_u8_wide_concat <<'WANT'
g03_u8_wide_concat.c:1: char *p = u8"a" L"b";
                                        ^ unsupported non-standard concatenation of string literals
WANT

snippet g04_utf16_u8_concat <<'SNIP'
char *p = u"a" u8"b";
SNIP

expect g04_utf16_u8_concat <<'WANT'
g04_utf16_u8_concat.c:1: char *p = u"a" u8"b";
                                        ^ unsupported non-standard concatenation of string literals
WANT

snippet g05_negative_bitfield_width <<'SNIP'
struct S { int x : -1; }; struct S s;
SNIP

expect g05_negative_bitfield_width <<'WANT'
g05_negative_bitfield_width.c:1: struct S { int x : -1; }; struct S s;
                                                    ^ negative width in bit-field
WANT

snippet g06_oversized_bitfield_width <<'SNIP'
struct S { int x : 33; }; struct S s;
SNIP

expect g06_oversized_bitfield_width <<'WANT'
g06_oversized_bitfield_width.c:1: struct S { int x : 33; }; struct S s;
                                                     ^ width of bit-field exceeds its type
WANT

snippet g07_float_bitfield <<'SNIP'
struct S { float x : 3; }; struct S s;
SNIP

expect g07_float_bitfield <<'WANT'
g07_float_bitfield.c:1: struct S { float x : 3; }; struct S s;
                                         ^ bit-field has non-integer type
WANT

snippet g08_pointer_bitfield <<'SNIP'
struct S { int *x : 3; }; struct S s;
SNIP

expect g08_pointer_bitfield <<'WANT'
g08_pointer_bitfield.c:1: struct S { int *x : 3; }; struct S s;
                                         ^ bit-field has non-integer type
WANT

snippet g09_struct_redefinition <<'SNIP'
struct S { int a; };
struct S { float b; };
SNIP

expect g09_struct_redefinition <<'WANT'
g09_struct_redefinition.c:2: struct S { float b; };
                                    ^ redefinition of tag
WANT

snippet g10_tag_kind_mismatch <<'SNIP'
struct S { int a; };
union S { int a; };
SNIP

expect g10_tag_kind_mismatch <<'WANT'
g10_tag_kind_mismatch.c:2: union S { int a; };
                                 ^ redefinition of tag
WANT

snippet g11_integer_literal_too_large <<'SNIP'
int x = 18446744073709551616;
SNIP

expect g11_integer_literal_too_large <<'WANT'
g11_integer_literal_too_large.c:1: int x = 18446744073709551616;
                                           ^ integer literal is too large
WANT

fail=""
count=0
for n in $names; do
    count=$((count + 1))
    if (cd "$tmp" && "$chibicc" -c "$n.c") 2> "$tmp/$n.actual"; then
        echo "diag $n ... failed (expected an error, got success)"
        fail="y"
        continue
    fi
    if diff -u "$tmp/$n.expected" "$tmp/$n.actual" > "$tmp/$n.diff" 2>&1; then
        echo "diag $n ... passed"
    else
        echo "diag $n ... failed (stderr drift)"
        cat "$tmp/$n.diff"
        fail="y"
    fi
done

if [ -n "$fail" ]; then
    echo "diagnostic lock: FAILED"
    exit 1
fi
echo "diagnostic lock: $count cases byte-exact"
