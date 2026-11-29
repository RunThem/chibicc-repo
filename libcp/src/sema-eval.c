// 常量求值器: 把常量表达式折叠为数, 地址常量或编译期结论.
// sema 的 resolve 与标注两个 pass 共用它; 预处理器经 libcp_const_expr
// 用它处理 `#if`. 两 pass 设计的单一事实来源是 docs/07-layer4-sema.md.

// 启用伞头的 sema 守卫宏区 (ctx 字段速记宏); 见 libcp.h 的
// LIBCP_SEMA_IMPL 分区说明.
#define LIBCP_SEMA_IMPL 1

#include "libcp.h"

static int64_t eval_rval(LibcpContext* ctx, LibcpNode* node, LibcpLabelRef* label);

int64_t libcp_sema_eval(LibcpContext* ctx, LibcpNode* node) {
  // 求值一个常量表达式, 不关心地址常量指向的标签.
  return libcp_sema_eval2(ctx, node, NULL);
}

// 把给定节点作为常量表达式求值.
//
// 常量表达式要么只是一个数, 要么是 ptr+n, 其中 ptr 是指向全局变量的
// 指针, n 是正数或负数. 后一种形式只作为全局变量的初始化表达式接受.
//
// 入口处的 libcp_node_annotate_type 在 switch 运行前为树定型 - 对预处理器来说,
// 这是该表达式唯一会得到的标注. 定型对节点种类的改写只有绑定: STRING
// 以 VAR 到达 (物化形态保留自己的 kind), 其余节点以忠实 kind 到达,
// 下面的 switch 直接识别它们: sizeof 读 val 结论, SUBSCRIPT 的地址由
// eval_rval 处理, elvis 保持 ND_COND 并以非常量退出, DEREF 只在函数
// 指示符时穿过读取.
int64_t libcp_sema_eval2(LibcpContext* ctx, LibcpNode* node, LibcpLabelRef* label) {
  libcp_node_annotate_type(ctx, node);

  if (libcp_is_flonum(node->ty))
    return libcp_sema_eval_double(ctx, node);

  switch (node->kind) {
    case ND_ADD: {
      // 加法的整形现在属于 codegen, 因此忠实形态未缩放就到达这里, 而本
      // 分支是唯一的缩放点: 指针侧是其自身类型带 base 的操作数 (操作数
      // 携带语义类型 - 没有转换 cast 需要穿透, 显式 cast 必须保持目标
      // 类型), 数值侧按元素大小缩放, `num + ptr` 按其书写的源码顺序
      // 接受. VLA 元素大小是运行时值, 不是常量. `ptr + ptr` 会在求值器
      // 运行前被标注 pass 拒绝; 这里的镜像检查与标注走同一接受性谓词,
      // 保证同一结论.
      LibcpType* lt = node->lhs->ty;
      LibcpType* rt = node->rhs->ty;
      if (!libcp_sema_arith_operands_accepted(ctx, ND_ADD, lt, rt))
        libcp_error_tok(ctx, node->tok, "invalid operands");
      if (lt->base && !rt->base) {
        if (lt->base->kind == TY_VLA)
          libcp_error_tok(ctx, node->tok, "not a compile-time constant");
        return libcp_sema_eval2(ctx, node->lhs, label) +
               libcp_sema_eval(ctx, node->rhs) * lt->base->size;
      }
      if (!lt->base && rt->base) {
        if (rt->base->kind == TY_VLA)
          libcp_error_tok(ctx, node->tok, "not a compile-time constant");
        // 指针侧带着调用者的 label 经过 libcp_sema_eval2 且不缩放, 数值侧承载缩放 -
        // 与规范化后整形形态相同的划分, 指针侧仍然先求值.
        return libcp_sema_eval2(ctx, node->rhs, label) +
               libcp_sema_eval2(ctx, node->lhs, label) * rt->base->size;
      }
      return libcp_sema_eval2(ctx, node->lhs, label) + libcp_sema_eval(ctx, node->rhs);
    }
    case ND_SUB: {
      // `ptr - num` 同理: 缩放现在属于本分支. 操作数可接受性走与标注
      // pass 同一接受性谓词 (`num - ptr` 一类在上游就被拒绝, 镜像
      // 保证同一结论). 对 `ptr - ptr`, 整形产物是 `DIV(SUB(...), size)` -
      // 另一种 kind - 因此本分支只处理忠实减法, 并且把两侧都当普通数字
      // 询问 (label == NULL), 与整形后的 DIV 所问的完全一致: 两个地址之差
      // 不是常量表达式.
      LibcpType* lt = node->lhs->ty;
      LibcpType* rt = node->rhs->ty;
      if (lt->base && rt->base) {
        int64_t lhs = libcp_sema_eval2(ctx, node->lhs, NULL);
        int64_t rhs = libcp_sema_eval2(ctx, node->rhs, NULL);
        return (lhs - rhs) / lt->base->size;
      }
      if (!libcp_sema_arith_operands_accepted(ctx, ND_SUB, lt, rt))
        libcp_error_tok(ctx, node->tok, "invalid operands");
      if (lt->base) {
        if (lt->base->kind == TY_VLA)
          libcp_error_tok(ctx, node->tok, "not a compile-time constant");
        return libcp_sema_eval2(ctx, node->lhs, label) -
               libcp_sema_eval(ctx, node->rhs) * lt->base->size;
      }
      return libcp_sema_eval2(ctx, node->lhs, label) - libcp_sema_eval(ctx, node->rhs);
    }
    case ND_MUL: return libcp_sema_eval(ctx, node->lhs) * libcp_sema_eval(ctx, node->rhs);
    case ND_DIV:
      if (node->ty->is_unsigned)
        return (uint64_t)libcp_sema_eval(ctx, node->lhs) / libcp_sema_eval(ctx, node->rhs);
      return libcp_sema_eval(ctx, node->lhs) / libcp_sema_eval(ctx, node->rhs);
    case ND_NEG: return -libcp_sema_eval(ctx, node->lhs);
    case ND_MOD:
      if (node->ty->is_unsigned)
        return (uint64_t)libcp_sema_eval(ctx, node->lhs) % libcp_sema_eval(ctx, node->rhs);
      return libcp_sema_eval(ctx, node->lhs) % libcp_sema_eval(ctx, node->rhs);
    case ND_BITAND: return libcp_sema_eval(ctx, node->lhs) & libcp_sema_eval(ctx, node->rhs);
    case ND_BITOR: return libcp_sema_eval(ctx, node->lhs) | libcp_sema_eval(ctx, node->rhs);
    case ND_BITXOR: return libcp_sema_eval(ctx, node->lhs) ^ libcp_sema_eval(ctx, node->rhs);
    case ND_SHL: return libcp_sema_eval(ctx, node->lhs) << libcp_sema_eval(ctx, node->rhs);
    case ND_SHR:
      if (node->ty->is_unsigned && node->ty->size == 8)
        return (uint64_t)libcp_sema_eval(ctx, node->lhs) >> libcp_sema_eval(ctx, node->rhs);
      return libcp_sema_eval(ctx, node->lhs) >> libcp_sema_eval(ctx, node->rhs);
    case ND_EQ: return libcp_sema_eval(ctx, node->lhs) == libcp_sema_eval(ctx, node->rhs);
    case ND_NE: return libcp_sema_eval(ctx, node->lhs) != libcp_sema_eval(ctx, node->rhs);
    case ND_GT:
      // 忠实形态的 `>`: 比较按交换操作数后的 `<` 进行 (发射器同样在
      // 尾部换序), 因此忠实比较反方向进行, 符号性取自交换后移到左侧
      // 的那个操作数.
      if (node->rhs->ty->is_unsigned)
        return (uint64_t)libcp_sema_eval(ctx, node->rhs) < libcp_sema_eval(ctx, node->lhs);
      return libcp_sema_eval(ctx, node->rhs) < libcp_sema_eval(ctx, node->lhs);
    case ND_GE:
      if (node->rhs->ty->is_unsigned)
        return (uint64_t)libcp_sema_eval(ctx, node->rhs) <= libcp_sema_eval(ctx, node->lhs);
      return libcp_sema_eval(ctx, node->rhs) <= libcp_sema_eval(ctx, node->lhs);
    case ND_LT:
      if (node->lhs->ty->is_unsigned)
        return (uint64_t)libcp_sema_eval(ctx, node->lhs) < libcp_sema_eval(ctx, node->rhs);
      return libcp_sema_eval(ctx, node->lhs) < libcp_sema_eval(ctx, node->rhs);
    case ND_LE:
      if (node->lhs->ty->is_unsigned)
        return (uint64_t)libcp_sema_eval(ctx, node->lhs) <= libcp_sema_eval(ctx, node->rhs);
      return libcp_sema_eval(ctx, node->lhs) <= libcp_sema_eval(ctx, node->rhs);
    case ND_COND:
      // elvis 在这里永远不会变成逗号形态: 它的值是消费者发射的运行时
      // 值 (测试值留在寄存器, B1.1e), 不是常量.
      if (node->ctrl.is_elvis)
        break;
      return libcp_sema_eval(ctx, node->ctrl.cond) ? libcp_sema_eval2(ctx, node->ctrl.then, label) :
                                                     libcp_sema_eval2(ctx, node->ctrl.els, label);
    case ND_COMMA: return libcp_sema_eval2(ctx, node->rhs, label);
    case ND_NOT: return !libcp_sema_eval(ctx, node->lhs);
    case ND_BITNOT: return ~libcp_sema_eval(ctx, node->lhs);
    case ND_LOGAND: return libcp_sema_eval(ctx, node->lhs) && libcp_sema_eval(ctx, node->rhs);
    case ND_LOGOR: return libcp_sema_eval(ctx, node->lhs) || libcp_sema_eval(ctx, node->rhs);
    case ND_CAST: {
      int64_t val = libcp_sema_eval2(ctx, node->lhs, label);
      if (libcp_is_integer(node->ty)) {
        switch (node->ty->size) {
          case 1: return node->ty->is_unsigned ? (uint8_t)val : (int8_t)val;
          case 2: return node->ty->is_unsigned ? (uint16_t)val : (int16_t)val;
          case 4: return node->ty->is_unsigned ? (uint32_t)val : (int32_t)val;
        }
      }
      return val;
    }
    case ND_DEREF:
      // 对函数指示符的 `*foo` 就是函数本身 (6.5.3.2p4): 标注 pass 从
      // A3.1 起不再溶解该节点, 因此求值器在这里穿过它读取, 到达与溶解
      // 形态留在树中相同的操作数. 其他任何解引用都是运行时值, 落入下面
      // 的错误.
      if (node->lhs->ty->kind == TY_FUNC)
        return libcp_sema_eval2(ctx, node->lhs, label);
      break;
    case ND_ADDR: return eval_rval(ctx, node->lhs, label);
    case ND_LABEL_VAL: label->node = node; return 0;
    case ND_MEMBER:
      // `p->arr`, 指针操作数的数组成员: 成员地址是指针值加偏移, 并经过
      // 旧降级成员 (内含 DEREF) 所过的同样两道检查. 普通 `.` 成员改为取
      // 其操作数的地址.
      if (node->access.arrow_tok) {
        if (!label)
          libcp_error_tok(ctx, node->tok, "not a compile-time constant");
        if (node->ty->kind != TY_ARRAY)
          libcp_error_tok(ctx, node->tok, "invalid initializer");
        return libcp_sema_eval2(ctx, node->lhs, label) + node->access.member->offset;
      }
      if (!label)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      if (node->ty->kind != TY_ARRAY)
        libcp_error_tok(ctx, node->tok, "invalid initializer");
      return eval_rval(ctx, node->lhs, label) + node->access.member->offset;
    case ND_VAR:
      if (!label)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      if (node->decl.var->ty->kind != TY_ARRAY && node->decl.var->ty->kind != TY_FUNC)
        libcp_error_tok(ctx, node->tok, "invalid initializer");
      label->name = node->decl.var->name;
      return 0;
    case ND_STRING:
      // 字面量的匿名全局对象, 在字面量被标注的地方物化; 节点保持自己的
      // kind 并指向该对象, 因此地址直接从对象读出.
      if (!label)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      label->name = node->decl.var->name;
      return 0;
    case ND_COMPOUND_LITERAL:
      // 文件作用域复合字面量的隐藏对象, 其数据已由标注 pass 序列化;
      // 消费者直接读取该对象 - 自 A9.2 起节点像字符串一样保持自己的
      // kind.
      if (node->decl.var->is_local)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      label->name = node->decl.var->name;
      return 0;
    case ND_SIZEOF:
    case ND_ALIGNOF: {
      // 标注 pass 记录在 `val` 中的结论 - 与字面量使用的同一个槽.
      // VLA 的 sizeof 是运行时值, 因此不是常量; 对齐则永远是常量.
      LibcpType* ty = node->ty_op ? node->ty_op : node->lhs->ty;
      if (node->kind == ND_SIZEOF && ty->kind == TY_VLA)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      return node->value.val;
    }
    case ND_TYPES_COMPATIBLE:
    case ND_REG_CLASS:
      // 两者都折叠为一个数, 记录在 `val` 中.
      return node->value.val;
    case ND_GENERIC:
      // 选择的结论: 控制表达式所选关联的结果表达式.
      return libcp_sema_eval2(ctx, node->ctrl.generic_sel, label);
    case ND_NUM: return node->value.val;
  }

  libcp_error_tok(ctx, node->tok, "not a compile-time constant");
}

static int64_t eval_rval(LibcpContext* ctx, LibcpNode* node, LibcpLabelRef* label) {
  // 求值一个左值表达式在常量上下文中的地址: 只接受全局对象, 解引用,
  // 字符串, 复合字面量与相对地址计算.
  switch (node->kind) {
    case ND_VAR:
      if (node->decl.var->is_local)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      label->name = node->decl.var->name;
      return 0;
    case ND_DEREF: return libcp_sema_eval2(ctx, node->lhs, label);
    case ND_STRING:
      // 字面量的匿名全局对象, 同上.
      label->name = node->decl.var->name;
      return 0;
    case ND_COMPOUND_LITERAL:
      // 文件作用域字面量的隐藏全局对象, 同上: 其地址就是该对象的地址,
      // 而块作用域的不算常量.
      if (node->decl.var->is_local)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      label->name = node->decl.var->name;
      return 0;
    case ND_SUBSCRIPT: {
      // `x[y]` 的地址: 基址加上按元素大小缩放的索引. VLA 元素大小是
      // 运行时值; 不缩放的求和 (两侧都是数字) 镜像旧降级形态 `*(x+y)`
      // 在该情形下的求值结果.
      LibcpType* base = node->lhs->ty->base;
      if (base && base->kind == TY_VLA)
        libcp_error_tok(ctx, node->tok, "not a compile-time constant");
      if (!base)
        return libcp_sema_eval2(ctx, node->lhs, label) + libcp_sema_eval(ctx, node->rhs);
      return libcp_sema_eval2(ctx, node->lhs, label) + libcp_sema_eval(ctx, node->rhs) * base->size;
    }
    case ND_MEMBER:
      // `p->x`: 操作数就是指针本身, 因此成员地址是指针值加偏移; `.`
      // 成员改为取其操作数的地址. 这里不加检查, 与旧降级形态一致:
      // 操作数自身的求值会产生应有的报错.
      if (node->access.arrow_tok)
        return libcp_sema_eval2(ctx, node->lhs, label) + node->access.member->offset;
      return eval_rval(ctx, node->lhs, label) + node->access.member->offset;
  }

  libcp_error_tok(ctx, node->tok, "invalid initializer");
}

// 像 libcp_sema_eval2 一样先标注, 因此它遍历的是标注 pass 当前产生的形态; 见那里.
// 它唯一真正的调用者是 sema-type.c 的类型补全分区, 用于把数组维度分类为
// 固定或可变. (调用方名字不在此拼写: 卫星文件对 sema 符号的任何文本
// 引用都会被边界锁计为出边.)
// 一旦折叠不再重写 sizeof 节点 (A9.1), 下面的 sizeof 分支就必须根据
// VLA 操作数自身的 kind 返回 false, 而不是因为折叠隐藏了它 - 否则
// VLA 会静默变成固定数组.
bool libcp_sema_is_const_expr(LibcpContext* ctx, LibcpNode* node) {
  libcp_node_annotate_type(ctx, node);

  switch (node->kind) {
    case ND_ADD:
    case ND_SUB:
    case ND_MUL:
    case ND_DIV:
    case ND_BITAND:
    case ND_BITOR:
    case ND_BITXOR:
    case ND_SHL:
    case ND_SHR:
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE:
    case ND_GT:
    case ND_GE:
    case ND_LOGAND:
    case ND_LOGOR:
      return libcp_sema_is_const_expr(ctx, node->lhs) && libcp_sema_is_const_expr(ctx, node->rhs);
    case ND_COND:
      // elvis 是运行时值: 消费者发射它, 测试值留在寄存器 (B1.1e).
      if (node->ctrl.is_elvis)
        return false;
      if (!libcp_sema_is_const_expr(ctx, node->ctrl.cond))
        return false;
      return libcp_sema_is_const_expr(ctx,
                                      libcp_sema_eval(ctx, node->ctrl.cond) ? node->ctrl.then :
                                                                              node->ctrl.els);
    case ND_COMMA: return libcp_sema_is_const_expr(ctx, node->rhs);
    case ND_NEG:
    case ND_NOT:
    case ND_BITNOT:
    case ND_CAST: return libcp_sema_is_const_expr(ctx, node->lhs);
    case ND_SIZEOF:
    case ND_ALIGNOF: {
      // VLA 的对齐是常量; 其大小不是.
      LibcpType* ty = node->ty_op ? node->ty_op : node->lhs->ty;
      return node->kind == ND_ALIGNOF || ty->kind != TY_VLA;
    }
    case ND_TYPES_COMPATIBLE:
    case ND_REG_CLASS: return true;
    case ND_GENERIC: return libcp_sema_is_const_expr(ctx, node->ctrl.generic_sel);
    case ND_NUM: return true;
  }

  return false;
}

int64_t libcp_const_expr(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  // 供预处理器 `#if` 使用: 解析一个条件表达式并求值.
  LibcpNode* node = libcp_conditional(ctx, rest, tok);
  return libcp_sema_eval(ctx, node);
}

// 像 libcp_sema_eval2 一样先标注 (见那里): 这个 switch 以忠实 kind 识别节点,
// 泛型选择读标注记录的选中关联.
double libcp_sema_eval_double(LibcpContext* ctx, LibcpNode* node) {
  libcp_node_annotate_type(ctx, node);

  if (libcp_is_integer(node->ty)) {
    if (node->ty->is_unsigned)
      return (unsigned long)libcp_sema_eval(ctx, node);
    return libcp_sema_eval(ctx, node);
  }

  switch (node->kind) {
    case ND_ADD:
      return libcp_sema_eval_double(ctx, node->lhs) + libcp_sema_eval_double(ctx, node->rhs);
    case ND_SUB:
      return libcp_sema_eval_double(ctx, node->lhs) - libcp_sema_eval_double(ctx, node->rhs);
    case ND_MUL:
      return libcp_sema_eval_double(ctx, node->lhs) * libcp_sema_eval_double(ctx, node->rhs);
    case ND_DIV:
      return libcp_sema_eval_double(ctx, node->lhs) / libcp_sema_eval_double(ctx, node->rhs);
    case ND_NEG: return -libcp_sema_eval_double(ctx, node->lhs);
    case ND_COND:
      // elvis 是运行时值; 见 libcp_sema_eval2.
      if (node->ctrl.is_elvis)
        break;
      return libcp_sema_eval_double(ctx, node->ctrl.cond) ?
                 libcp_sema_eval_double(ctx, node->ctrl.then) :
                 libcp_sema_eval_double(ctx, node->ctrl.els);
    case ND_COMMA: return libcp_sema_eval_double(ctx, node->rhs);
    case ND_GENERIC:
      // 选中关联的表达式.
      return libcp_sema_eval_double(ctx, node->ctrl.generic_sel);
    case ND_CAST:
      if (libcp_is_flonum(node->lhs->ty))
        return libcp_sema_eval_double(ctx, node->lhs);
      return libcp_sema_eval(ctx, node->lhs);
    case ND_NUM: return node->value.fval;
  }

  libcp_error_tok(ctx, node->tok, "not a compile-time constant");
}
