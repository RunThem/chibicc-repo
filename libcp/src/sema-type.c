// 类型补全与布局: 完成解析器 declarator 层无法决定而留下的类型记录
// (数组维度, typeof 操作数, 对齐, 位域宽度), 并放置聚合类型的成员.
// resolve pass 跨 TU 调用这里的入口; 两 pass 设计的单一事实来源是
// docs/07-layer4-sema.md.

// 启用伞头的 sema 守卫宏区 (ctx 字段速记宏); 见 libcp.h 的
// LIBCP_SEMA_IMPL 分区说明.
#define LIBCP_SEMA_IMPL 1

#include "libcp.h"

static void layout_struct(LibcpContext* ctx, LibcpType* ty);
static void layout_union(LibcpContext* ctx, LibcpType* ty);

// 完成解析器声明符层无法决定的类型记录. 它遍历声明符构建的类型, 使内层
// 维度或操作数先于包住它的外层确定 - 与解析器自身递归的顺序一致.
// 记录一旦被消费就清零, 因此再次调用没有代价.
void libcp_sema_resolve_type(LibcpContext* ctx, LibcpType* ty) {
  if (!ty)
    return;

  switch (ty->kind) {
    case TY_PTR:
      // 指针自身的布局独立: 大小与对齐不依赖目标类型, 而且 C 允许目标
      // 类型保持不完整. 有意不从这里布局聚合目标: 那样会在拥有该指针的
      // 聚合仍处于布局中途时放置目标, 而按值持有该聚合的目标会用它尚未
      // 放置的成员来定大小; 改由使用点解析目标 (resolve_member,
      // sizeof/alignof 操作数, 解引用). 数组或函数目标仍须确定: 它自带
      // 元素大小以及待定的维度或参数类型.
      if (ty->base && ty->base->kind != TY_STRUCT && ty->base->kind != TY_UNION)
        libcp_sema_resolve_type(ctx, ty->base);
      break;
    case TY_VLA: libcp_sema_resolve_type(ctx, ty->base); break;
    case TY_ARRAY:
      libcp_sema_resolve_type(ctx, ty->base);
      // 解析器在尚未布局的聚合之上构建的数组曾用占位值定大小;
      // 元素类型已完整, 现在重新计算. (待定维度在下面重算.)
      if (!ty->dim_len && ty->array_len >= 0) {
        ty->size  = (ty->base->size < 0) ? -1 : ty->base->size * ty->array_len;
        ty->align = ty->base->align;
      }
      break;
    case TY_STRUCT:
    case TY_UNION:
      // 解析器记录成员链表; 放置成员是 sema 的工作, 在首次见到完整类型时
      // 完成. 聚合自身的成员先于外层消费它们的大小而放置, 因为成员类型
      // 先被解析.
      //
      // 仍在等待放置成员的完整定义大小为 0; 仅前向声明的类型大小为 -1,
      // 没有可放置的成员. 后一种情况下标志保持置位, 以便稍后的定义
      // 补全该 tag 时仍能获得布局.
      if (ty->layout_pending && ty->size >= 0) {
        ty->layout_pending = false;
        if (ty->kind == TY_STRUCT)
          layout_struct(ctx, ty);
        else
          layout_union(ctx, ty);
      }
      break;
    case TY_FUNC:
      // 参数声明说明符中定义的枚举常量附着在函数类型上; 它们在类型
      // 完成时变为可见.
      if (ty->spec_decls) {
        libcp_sema_resolve_enum_records(ctx, ty->spec_decls);
        ty->spec_decls = NULL;
      }
      libcp_sema_resolve_type(ctx, ty->return_ty);
      for (LibcpType* param = ty->params; param; param = param->next)
        libcp_sema_resolve_type(ctx, param);
      break;
    default: break;
  }

  if (ty->align_expr) {
    ty->align      = (int)libcp_sema_eval(ctx, ty->align_expr);
    ty->align_expr = NULL;
  }

  if (ty->typeof_expr) {
    LibcpNode* expr = ty->typeof_expr;
    ty->typeof_expr = NULL;

    // 操作数的类型填充这条记录, 而不是替换它: 解析器已经在其上构建了
    // 声明符其余的类型, 而且已经附加到该记录上的参数名必须在替换后
    // 保留 (F1).
    libcp_node_annotate_type(ctx, expr);
    libcp_sema_resolve_type(ctx, expr->ty);

    LibcpToken* name     = ty->name;
    LibcpToken* name_pos = ty->name_pos;
    *ty                  = *expr->ty;
    ty->name             = name;
    ty->name_pos         = name_pos;
  }

  if (ty->dim_len) {
    LibcpNode* dim = ty->dim_len;
    ty->dim_len    = NULL;

    // 不是常量表达式的维度 (与 VLA 的基础类型一样) 产生变长数组.
    if (ty->base->kind == TY_VLA || !libcp_sema_is_const_expr(ctx, dim)) {
      ty->kind    = TY_VLA;
      ty->vla_len = dim;
      ty->size    = 8;
      ty->align   = 8;
    } else {
      ty->array_len = (int)libcp_sema_eval(ctx, dim);
      ty->size      = ty->base->size * ty->array_len;
      ty->align     = ty->base->align;
    }
  }
}

// 遍历类型的待定记录, 解析挂在它们上面的表达式节点 (数组维度, typeof
// 操作数, 对齐, 位域宽度) 但不求值: 其中的名字被绑定, 其中的声明记录
// (常量上下文中可以出现语句表达式) 被声明, 使 libcp_sema_resolve_type
// 随后执行的求值面对完整的信息.
void libcp_sema_resolve_type_exprs(LibcpContext* ctx, LibcpType* ty) {
  if (!ty)
    return;

  switch (ty->kind) {
    case TY_PTR:
      // 指针的目标在使用点确定, 与 libcp_sema_resolve_type 的规则完全
      // 一致. 在这里下钻到聚合目标会让其成员的维度在最早提及该指针的
      // 那条声明的位置解析, 早于它们命名的常量进入作用域.
      if (ty->base && ty->base->kind != TY_STRUCT && ty->base->kind != TY_UNION)
        libcp_sema_resolve_type_exprs(ctx, ty->base);
      break;
    case TY_VLA: libcp_sema_resolve_type_exprs(ctx, ty->base); break;
    case TY_ARRAY:
      libcp_sema_resolve_type_exprs(ctx, ty->base);
      libcp_sema_resolve_node(ctx, ty->dim_len);
      break;
    case TY_FUNC:
      libcp_sema_resolve_type_exprs(ctx, ty->return_ty);
      for (LibcpType* param = ty->params; param; param = param->next)
        libcp_sema_resolve_type_exprs(ctx, param);
      break;
    case TY_STRUCT:
    case TY_UNION:
      // 布局会自行解析成员类型; 在这里遍历它们会在自引用成员上无限递归.
      // 待定标志为递归设界, 与布局时的做法完全相同.
      if (ty->layout_pending) {
        ty->layout_pending = false;
        for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
          libcp_sema_resolve_type_exprs(ctx, mem->ty);
          libcp_sema_resolve_node(ctx, mem->width_expr);
          libcp_sema_resolve_node(ctx, mem->align_expr);
          libcp_sema_resolve_type_exprs(ctx, mem->align_ty);
        }
        ty->layout_pending = true;
      }
      break;
    default: break;
  }

  libcp_sema_resolve_node(ctx, ty->align_expr);
  libcp_sema_resolve_node(ctx, ty->typeof_expr);
}

// 声明的 `_Alignas` 所要求的对齐. 解析器记录两种形式: `_Alignas(type)`
// 记录为类型, 在类型完整后读取其对齐; `_Alignas(expr)` 记录为待求值的
// 常量表达式. 值会被缓存, 因为一条声明会声明多个对象, 每个对象都会问.
int libcp_sema_attr_align(LibcpContext* ctx, LibcpVarAttr* attr) {
  if (!attr)
    return 0;
  if (attr->align_expr) {
    attr->align      = (int)libcp_sema_eval(ctx, attr->align_expr);
    attr->align_expr = NULL;
    return attr->align;
  }
  if (attr->align_ty) {
    libcp_sema_resolve_type(ctx, attr->align_ty);
    attr->align    = attr->align_ty->align;
    attr->align_ty = NULL;
    return attr->align;
  }
  return attr->align;
}

static int align_down(int n, int align) {
  // 把 n 向下取整到 align 的倍数 (位域偏移按字节对齐时使用).
  return libcp_align_to(n - align + 1, align);
}

// 在放置成员之前补全成员记录: 成员类型可能仍带有解析器的暂存内容
// (维度, typeof 操作数), `_Alignas` 的各种形式也在这里确定. 末尾的
// 不完整数组成员变成零大小的柔性数组成员.
static void finalize_members(LibcpContext* ctx, LibcpType* ty) {
  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    libcp_sema_resolve_type_exprs(ctx, mem->ty);
    libcp_sema_resolve_type(ctx, mem->ty);

    if (mem->align_ty) {
      libcp_sema_resolve_type(ctx, mem->align_ty);
      mem->align    = mem->align_ty->align;
      mem->align_ty = NULL;
    }
    if (mem->align_expr) {
      mem->align      = (int)libcp_sema_eval(ctx, mem->align_expr);
      mem->align_expr = NULL;
    }
    if (!mem->align)
      mem->align = mem->ty->align;
  }

  // 若最后一个成员是不完整类型的数组, 它被称为 "柔性数组成员".
  // 它的行为应等同于零大小数组.
  LibcpMember* last = NULL;
  for (LibcpMember* mem = ty->members; mem; mem = mem->next)
    last = mem;
  if (last && last->ty->kind == TY_ARRAY && last->ty->array_len < 0) {
    last->ty        = libcp_array_of(ctx, last->ty->base, 0);
    ty->is_flexible = true;
  }
}

// 求值成员链表中记录的位域宽度表达式. 解析器记录未求值的宽度;
// 布局是首次需要该值的地方.
static void eval_bitfield_widths(LibcpContext* ctx, LibcpType* ty) {
  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    if (mem->width_expr) {
      // C11 6.7.2.1p4: 宽度是不超过成员类型位宽的非负整数常量表达式.
      // 下面的掩码构建会按该值移位, 因此未检查的宽度既会引发 UB,
      // 也会造成静默的错误编译.
      if (!libcp_is_integer(mem->ty))
        libcp_error_tok(ctx, mem->tok, "bit-field has non-integer type");

      int64_t width = libcp_sema_eval(ctx, mem->width_expr);
      if (width < 0)
        libcp_error_tok(ctx, mem->width_expr->tok, "negative width in bit-field");
      if (width > mem->ty->size * 8)
        libcp_error_tok(ctx, mem->width_expr->tok, "width of bit-field exceeds its type");

      mem->bit_width  = width;
      mem->width_expr = NULL;
    }
  }
}

// 为 struct 的每个成员分配偏移, 并计算其大小与对齐. 解析器构建成员链表
// (语法形状) 并标记完成; libcp_sema_resolve_type 在首次见到时调用这里,
// 嵌套聚合按 resolve 顺序由内向外完成布局.
static void layout_struct(LibcpContext* ctx, LibcpType* ty) {
  // 类型上的 `aligned` 属性是解析器记录的常量表达式; 必须在计算偏移
  // 之前确定.
  libcp_sema_resolve_type(ctx, ty);

  // 防御性检查: 不完整类型没有可放置的成员.
  if (ty->size < 0)
    return;

  finalize_members(ctx, ty);
  eval_bitfield_widths(ctx, ty);

  int bits = 0;

  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    if (mem->is_bitfield && mem->bit_width == 0) {
      // 零宽匿名位域有特殊含义: 它只影响对齐.
      bits = libcp_align_to(bits, mem->ty->size * 8);
    } else if (mem->is_bitfield) {
      int sz = mem->ty->size;
      if (bits / (sz * 8) != (bits + mem->bit_width - 1) / (sz * 8))
        bits = libcp_align_to(bits, sz * 8);

      mem->offset     = align_down(bits / 8, sz);
      mem->bit_offset = bits % (sz * 8);
      bits += mem->bit_width;
    } else {
      if (!ty->is_packed)
        bits = libcp_align_to(bits, mem->align * 8);
      mem->offset = bits / 8;
      bits += mem->ty->size * 8;
    }

    if (!ty->is_packed && ty->align < mem->align)
      ty->align = mem->align;
  }

  ty->size = libcp_align_to(bits, ty->align * 8) / 8;
}

// union 不需要成员偏移 (它们全为零), 只需要成员大小的最大值与最大的
// 成员对齐.
static void layout_union(LibcpContext* ctx, LibcpType* ty) {
  libcp_sema_resolve_type(ctx, ty);

  if (ty->size < 0)
    return;

  finalize_members(ctx, ty);
  eval_bitfield_widths(ctx, ty);

  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    if (ty->align < mem->align)
      ty->align = mem->align;
    if (ty->size < mem->ty->size)
      ty->size = mem->ty->size;
  }
  ty->size = libcp_align_to(ty->size, ty->align);
}
