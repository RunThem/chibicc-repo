#!/usr/bin/env bash
# sema 依赖边界锁 (spec #67, ADR 0005): sema 切分后的跨 TU 依赖纪律固化为
# 两张内置表, 机械校验, 卫星回连的苗头当场红:
#   - owner 表: 每个 libcp_sema_ 前缀符号 -> 定义文件. 校验定义就在
#     owner 文件, 且不在任何其它 src TU (单一 owner).
#   - 卫星允许表: 卫星文件 -> 它可引用的, 定义在别的 sema TU 的
#     libcp_sema_ 符号清单, 无出边记 `-`. 表外的引用一律红. 核心环
#     (sema.c, sema-objects.c, sema-type.c, sema-annotate.c) 互调自由,
#     不入允许表.
# 两张表随工单逐票一行扩展, 本文件锁的是工单 #74 后的状态; 终态矩阵与
# 命名约定见 docs/adr/0005-sema-tu-split.md.
# 用法: test/sema-boundary.sh (由 make test 调用)
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"

fail=0
note() {
  printf 'sema-boundary: %s\n' "$*" >&2
  fail=1
}

# owner 表: "符号 定义文件". 工单 #69: 求值器四符号随迁 sema-eval.c;
# 接受性谓词加前缀转 extern, 定义暂驻 sema.c, 工单 #74 翻转 owner.
# 工单 #70: 对象构造 11 符号随迁 sema-objects.c; find_var 与 push_scope
# 加前缀转 extern 暂驻 sema.c (作用域分区, 常驻).
# 工单 #71: 类型补全三符号随迁 sema-type.c (resolve_type 自 #70 起暂驻
# sema.c, 本票翻转 owner); resolve_node 与 resolve_enum_records 加前缀
# 转 extern 暂驻 sema.c (常驻).
# 工单 #72: 初始化器解析入口随迁 sema-init.c; get_struct_member 加前缀
# 转 extern 暂驻 sema.c (标注分区, 工单 #74 翻转 owner).
# 工单 #73: 全局数据序列化两符号随迁 sema-data.c.
# 工单 #74: 标注 pass 随迁 sema-annotate.c, get_struct_member 与
# arith_operands_accepted 翻转 owner 至本 TU; check_declared_void 与
# analyze_function 加前缀转 extern 暂驻 sema.c (常驻).
owners=(
  "libcp_sema_eval sema-eval.c"
  "libcp_sema_eval2 sema-eval.c"
  "libcp_sema_eval_double sema-eval.c"
  "libcp_sema_is_const_expr sema-eval.c"
  "libcp_sema_arith_operands_accepted sema-annotate.c"
  "libcp_sema_find_var sema.c"
  "libcp_sema_push_scope sema.c"
  "libcp_sema_resolve_node sema.c"
  "libcp_sema_resolve_enum_records sema.c"
  "libcp_sema_new_gvar sema-objects.c"
  "libcp_sema_new_lvar sema-objects.c"
  "libcp_sema_named_type sema-objects.c"
  "libcp_sema_new_anon_gvar sema-objects.c"
  "libcp_sema_new_string_literal sema-objects.c"
  "libcp_sema_bind_ident sema-objects.c"
  "libcp_sema_begin_function sema-objects.c"
  "libcp_sema_declare_builtin_functions sema-objects.c"
  "libcp_sema_lower_funcall sema-objects.c"
  "libcp_sema_obj_locals sema-objects.c"
  "libcp_sema_set_obj_locals sema-objects.c"
  "libcp_sema_resolve_type sema-type.c"
  "libcp_sema_resolve_type_exprs sema-type.c"
  "libcp_sema_attr_align sema-type.c"
  "libcp_sema_resolve_initializer sema-init.c"
  "libcp_sema_get_struct_member sema-annotate.c"
  "libcp_sema_serialize_gvar sema-data.c"
  "libcp_sema_gvar_init_data sema-data.c"
  "libcp_sema_check_declared_void sema.c"
  "libcp_sema_analyze_function sema.c"
# 工单 #75: 控制流检查入口随迁 sema-check.c.
  "libcp_sema_check_control_flow sema-check.c"
)

# 卫星允许表: "卫星文件 允许符号...". 工单 #69: sema-eval.c 的唯一
# libcp_sema_ 出边是接受性谓词 (按符号记录, owner 翻转后不变).
# 工单 #72: sema-init.c 的出边是求值器入口与成员查找 (按符号记录,
# 后者 owner 在 #74 翻转后允许集不变).
# 工单 #73: sema-data.c 的出边是求值器三入口 (矩阵 data -> eval).
# 工单 #74: 允许表不动 - 按符号记录, 接受性谓词与成员查找的 owner
# 翻转不改变卫星出边, 恰好落在矩阵终态上.
satellites=(
  "sema-eval.c libcp_sema_arith_operands_accepted"
  "sema-init.c libcp_sema_eval libcp_sema_get_struct_member"
  "sema-data.c libcp_sema_eval libcp_sema_eval2 libcp_sema_eval_double"
# 工单 #75: sema-check.c 是纯叶子, 允许集为空.
  "sema-check.c"
)

# 1. 每个 owner 表符号的定义在 owner 文件, 且只在 owner 文件.
#    定义形如 "返回类型 名字(" 或 "返回类型* 名字(" 顶格开头; 调用点总有
#    缩进或前缀, 不会顶格.
owner_bad=0
for entry in "${owners[@]}"; do
  sym=${entry%% *}
  owner=${entry#* }
  hits=$(grep -lE "^[[:alpha:]][[:alnum:]_]*([[:space:]]+|[[:space:]]*\*[[:space:]]*)${sym}\(" libcp/src/*.c || true)
  if [ -z "$hits" ]; then
    note "owner table: ${sym} has no definition (want ${owner})"
    owner_bad=1
    continue
  fi
  for f in $hits; do
    if [ "$(basename "$f")" != "$owner" ]; then
      echo "$f"
      note "owner table: ${sym} also defined in $(basename "$f") (owner is ${owner})"
      owner_bad=1
    fi
  done
done
if [ "$owner_bad" -eq 0 ]; then
  echo "sema-boundary: owner table: ${#owners[@]} symbol(s), each defined in its owner file"
fi

# 2. 卫星文件引用的 libcp_sema_ 符号, 减去自己在 owner 表里拥有的,
#    必须全部落在允许表内.
for entry in "${satellites[@]}"; do
  file=${entry%% *}
  allow=" ${entry#* } "
  path="libcp/src/$file"
  if [ ! -f "$path" ]; then
    note "satellite missing: $file"
    continue
  fi
  own=" "
  for oe in "${owners[@]}"; do
    if [ "${oe#* }" = "$file" ]; then
      own="$own${oe%% *} "
    fi
  done
  bad=0
  for sym in $(grep -oE 'libcp_sema_[a-z_0-9]+' "$path" | sort -u || true); do
    case "$own" in
      *" $sym "*) continue ;;
    esac
    case "$allow" in
      *" $sym "*) continue ;;
    esac
    note "satellite $file references $sym outside its allowed list"
    bad=1
  done
  if [ "$bad" -eq 0 ]; then
    echo "sema-boundary: satellite $file: references within allowed list"
  fi
done

exit $fail
