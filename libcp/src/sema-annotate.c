// 标注 pass - 为每个节点定型, 插入标准隐式转换, 运行接受性与左值
// 检查, 成员解析与泛型选择; 供给消费者的类型层工具随本 TU.
// 两 pass 设计的单一事实来源是 docs/07-layer4-sema.md.

// 启用伞头的 sema 守卫宏区 (ctx 字段速记宏); 见 libcp.h 的
// LIBCP_SEMA_IMPL 分区说明.
#define LIBCP_SEMA_IMPL 1

#include "libcp.h"

// 标注实现; 公共入口 libcp_node_annotate_type 的边界包装调用它, 递归
// 与文件内调用也直接走它, 避免在每次下降时重复压 frame.
static void annotate_type(LibcpContext* ctx, LibcpNode* node);

LibcpType* libcp_get_common_type(LibcpContext* ctx, LibcpType* ty1, LibcpType* ty2) {
  // 求两个类型的公共类型: 指针/函数按指针处理, 浮点按最高精度提升,
  // 窄于 int 的整数先提升到 int, 再按宽度与符号选择.
  if (ty1->base)
    return libcp_type_pointer_to(ctx, ty1->base);

  if (ty1->kind == TY_FUNC)
    return libcp_type_pointer_to(ctx, ty1);
  if (ty2->kind == TY_FUNC)
    return libcp_type_pointer_to(ctx, ty2);

  if (ty1->kind == TY_LDOUBLE || ty2->kind == TY_LDOUBLE)
    return libcp_ty_ldouble;
  if (ty1->kind == TY_DOUBLE || ty2->kind == TY_DOUBLE)
    return libcp_ty_double;
  if (ty1->kind == TY_FLOAT || ty2->kind == TY_FLOAT)
    return libcp_ty_float;

  if (ty1->size < 4)
    ty1 = libcp_ty_int;
  if (ty2->size < 4)
    ty2 = libcp_ty_int;

  if (ty1->size != ty2->size)
    return (ty1->size < ty2->size) ? ty2 : ty1;

  if (ty2->is_unsigned)
    return ty2;
  return ty1;
}

// 对许多二元运算符, 隐式提升操作数使两者类型相同. 任何窄于 int 的
// 整数类型总是提升为 int. 若一个操作数的类型更大 (例如 "long" 与
// "int"), 较小的操作数会被提升以与另一个匹配.
//
// 这一操作称为 "常规算术转换".
void libcp_usual_arith_conv(LibcpContext* ctx, LibcpNode** lhs, LibcpNode** rhs) {
  LibcpType* ty = libcp_get_common_type(ctx, (*lhs)->ty, (*rhs)->ty);
  *lhs          = libcp_node_cast(ctx, *lhs, ty);
  *rhs          = libcp_node_cast(ctx, *rhs, ty);
}

// 按名字查找 struct 成员, 并下降进匿名成员.
LibcpMember* libcp_sema_get_struct_member(LibcpType* ty, LibcpToken* tok) {
  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    // 匿名 struct 成员
    if ((mem->ty->kind == TY_STRUCT || mem->ty->kind == TY_UNION) && !mem->name) {
      if (libcp_sema_get_struct_member(mem->ty, tok))
        return mem;
      continue;
    }

    // 无名成员 (例如匿名零宽位域) 参与布局, 但永远不能被命名.
    if (!mem->name)
      continue;

    // 普通 struct 成员
    if (mem->name->len == tok->len && !strncmp(mem->name->loc, tok->loc, tok->len))
      return mem;
  }
  return NULL;
}

// 绑定解析器留下未绑定的成员访问: 对操作数的检查, 名字查找, 以及 `->`
// 蕴含的解引用. 匿名成员并不命名访问所写的类型上的字段, 因此路径上
// 的每个匿名成员都会在操作数与具名成员之间变成自己的 ND_MEMBER 节点.
//
// `node` 就地改写, 因为父节点指向它.
static void resolve_member(LibcpContext* ctx, LibcpNode* node) {
  LibcpNode* operand = node->lhs;
  LibcpType* ty      = operand->ty;
  LibcpToken* arrow  = node->access.arrow_tok;

  // `x->y` 就是 `(*x).y`; 这里是解引用会做的检查, 锚点落在箭头上.
  // 左操作数先经过数组到指针的转换 (6.3.2.1p3), 因此 `arr->m` 是
  // `(&arr[0])->m`, 而不是对数组的非法解引用.
  if (arrow) {
    if (ty->kind == TY_ARRAY || ty->kind == TY_VLA)
      ty = libcp_type_pointer_to(ctx, ty->base);

    if (ty->kind != TY_PTR || !ty->base)
      libcp_error_tok(ctx, arrow, "invalid pointer dereference");
    if (ty->base->kind == TY_VOID)
      libcp_error_tok(ctx, arrow, "dereferencing a void pointer");
    if (ty->base->kind != TY_STRUCT && ty->base->kind != TY_UNION)
      libcp_error_tok(ctx, arrow, "not a struct nor a union");
    ty = ty->base;
  } else if (ty->kind != TY_STRUCT && ty->kind != TY_UNION) {
    libcp_error_tok(ctx, operand->tok, "not a struct nor a union");
  }

  // 访问要求成员已放置. 裸的 `struct S {...};` 定义不携带声明记录,
  // 因此第一个通过指针到达的访问到来时, 还没有任何东西布局过该类型.
  libcp_sema_resolve_type(ctx, ty);

  bool flattened = false;
  LibcpNode* cur = operand;
  for (;;) {
    LibcpMember* mem = libcp_sema_get_struct_member(ty, node->tok);
    if (!mem)
      libcp_error_tok(ctx, node->tok, "no such member");

    LibcpNode* link     = libcp_node_unary(ctx, ND_MEMBER, cur, node->tok);
    link->access.member = mem;
    if (arrow) {
      // 解引用属于最内层的链接. 标记留在它上面: codegen 的 gen_addr 把
      // 它读作 `->` 代表的解引用 (PLAN B1.1b - shaping pass 不再把它
      // 改写掉).
      link->access.arrow_tok = arrow;
      arrow                  = NULL;
    }
    link->ty = mem->ty;
    cur      = link;

    if (mem->name)
      break;
    flattened = true;
    ty        = mem->ty;
  }

  node->lhs           = cur->lhs;
  node->access.member = cur->access.member;
  // 最外层的链接融入了本节点. 发生展平时, 最内层链接保持包裹并携带
  // 标记, 因此本节点自己的标记被清除; 若只融解了一个链接, 本节点
  // 本身就是最内层.
  if (flattened)
    node->access.arrow_tok = NULL;
}

// 选出控制表达式所选择的 ND_GENERIC 关联, 并让该节点成为该关联的结果
// 表达式. 比较针对控制表达式退化后的类型书写; "default:" 关联 (不带
// 类型名的那一个) 是后备, 会被之后的匹配覆盖, 而多个匹配类型中最后一个
// 胜出, 与过去解析器的循环判断完全一致.
//
// 结果表达式有意保持未定型: 调用者会重新为该节点定型. 其余关联只为
// 检查而定型 - 它们也是源码中的表达式, 真正的编译器同样会报告它们的
// 错误.
static void select_generic(LibcpContext* ctx, LibcpNode* node) {
  annotate_type(ctx, node->ctrl.cond);

  LibcpType* ty = node->ctrl.cond->ty;
  if (ty->kind == TY_FUNC)
    ty = libcp_type_pointer_to(ctx, ty);
  else if (ty->kind == TY_ARRAY)
    ty = libcp_type_pointer_to(ctx, ty->base);

  LibcpNode* sel = NULL;
  for (LibcpNode* assoc = node->ctrl.args; assoc; assoc = assoc->next) {
    if (!assoc->ty_op) {
      if (!sel)
        sel = assoc->lhs;
    } else {
      libcp_sema_resolve_type(ctx, assoc->ty_op);
      if (libcp_is_compatible(ty, assoc->ty_op))
        sel = assoc->lhs;
    }
  }

  if (!sel)
    libcp_error_tok(ctx,
                    node->tok,
                    "controlling expression type not compatible with"
                    " any generic association type");

  for (LibcpNode* assoc = node->ctrl.args; assoc; assoc = assoc->next)
    if (assoc->lhs != sel)
      annotate_type(ctx, assoc->lhs);

  // 选择的结论: 控制表达式所选关联的结果表达式, 记录在发问的节点上 -
  // 节点保持自己的 kind, 因此消费者读字段而不是读被替换的树
  // (PLAN A9.1). 选中的表达式在这里定型, 理由与上面未选中的那些相同.
  annotate_type(ctx, sel);
  node->ctrl.generic_sel = sel;
  node->ty               = sel->ty;
}

// 遍历语句链, 为每个节点定型. 声明记录留在链中 (PLAN A8.2): 想要
// 源码结构的消费者能看到它, 消费者的展开才把记录变成语句或什么都不
// 产生. 留在这里的是必须在记录所在位置完成的工作: 枚举常量与 typedef
// 已由 resolve pass 解析 (无需再做), 被序列化的全局数据保持在发射中
// 的位置 (契约 4), [GNU] 嵌套函数定义的函数体在外层函数体的这个位置
// 分析, 与解析器过去的做法一致.
static void type_chain(LibcpContext* ctx, LibcpNode* head) {
  for (LibcpNode* n = head; n; n = n->next) {
    switch (n->kind) {
      case ND_TYPEDEF:
      case ND_ENUM_CONST: continue;
      case ND_GVAR_DECL: libcp_sema_serialize_gvar(ctx, n); continue;
      case ND_FUNCDEF:
        if (n->decl.body)
          libcp_sema_analyze_function(ctx, n->decl.var);
        continue;
      default: break;
    }

    annotate_type(ctx, n);
  }
}

// 为已解析记录持有的每个初始化器表达式定型 (PLAN A8.1, 契约 5).
// 下降遍历永远不会到达它们 - 它们位于已解析树上, 而不是父节点拥有的
// 任何子树上 - 而过去为它们定型的展开现在属于消费者, 因此这里显式
// 标注, 位置与旧展开运行时相同.
static void annotate_init_exprs(LibcpContext* ctx, LibcpInitTree* init) {
  if (!init)
    return;

  if (init->expr) {
    annotate_type(ctx, init->expr);
    return;
  }

  if (!init->children)
    return;

  if (init->ty->kind == TY_ARRAY) {
    for (int i = 0; i < init->ty->array_len; i++)
      annotate_init_exprs(ctx, init->children[i]);
    return;
  }

  for (LibcpMember* mem = init->ty->members; mem; mem = mem->next)
    annotate_init_exprs(ctx, init->children[mem->idx]);
}

// 赋值目标的类型条件: 数组与变长数组不是可修改左值 (C11 6.3.2.1p1).
// 函数标识符本身不是左值 (6.3.2.1p1 要求对象类型), 这里按类型一并拒绝.
// 不完整类型由标注遍的专门检查负责, const 限定也未跟踪, 因此这里只是
// 可修改性的一个子集, 不是完整的 6.3.2.1p1 判定.
static bool is_modifiable_type(LibcpType* ty) {
  return ty->kind != TY_ARRAY && ty->kind != TY_VLA && ty->kind != TY_FUNC;
}

// 左值分类. 一次判定同时回答两件事: 能否作为赋值目标, 以及类型不可
// 修改时是否仍是 gen_addr 能走到的形态 (复合形式的锚点需要后者).
typedef enum {
  LV_NONE,         // 不是左值
  LV_ADDRESSABLE,  // 可寻址, 但类型不可修改
  LV_MODIFIABLE,   // 可修改左值
} LibcpLvalueClass;

// 变量, 解引用, 成员访问, 下标, 复合字面量与字符串字面量的匿名对象都是
// 左值 (复合字面量的对象由 resolve pass 物化); 类型不可修改时降为
// LV_ADDRESSABLE. 逗号表达式与 _Generic 继承结果表达式的分类: 逗号是
// GNU 扩展的兼容例外 (C11 不把逗号结果当左值, test/control.c 锁定 gcc
// 行为); _Generic 的继承是 C11 6.5.1.1p5 的规定. VLA 指示符代表对象
// 自身的栈槽. 其余节点 - 字面量, 算术与比较结果, 调用, cast 等 - 都不是
// 左值.
static LibcpLvalueClass classify_lvalue(LibcpNode* node) {
  switch (node->kind) {
    case ND_VLA_PTR: return LV_MODIFIABLE;
    case ND_STRING:
    case ND_VAR:
    case ND_DEREF:
    case ND_MEMBER:
    case ND_SUBSCRIPT:
    case ND_COMPOUND_LITERAL: return is_modifiable_type(node->ty) ? LV_MODIFIABLE : LV_ADDRESSABLE;
    case ND_COMMA: return classify_lvalue(node->rhs);
    case ND_GENERIC: return classify_lvalue(node->ctrl.generic_sel);
    default: return LV_NONE;
  }
}

// 检查形式, 决定诊断锚点. 普通赋值锚左操作数. 复合赋值与 ++/-- 在左
// 操作数可寻址但类型不可修改 (数组, VLA, 函数) 时, 旧诊断来自整形后的
// 临时量解引用节点, 其 token 是运算符本身; 其余情形旧诊断也锚在原左
// 操作数上. 这条分流让既有 diagnostic 金样逐字节不变.
typedef enum {
  LV_PLAIN,
  LV_COMPOUND,
} LibcpLvalueForm;

// 普通赋值, 复合赋值与 ++/-- 共用的左值检查.
static void
    check_lvalue(LibcpContext* ctx, LibcpNode* lhs, LibcpToken* op_tok, LibcpLvalueForm form) {
  LibcpLvalueClass class = classify_lvalue(lhs);
  if (class == LV_MODIFIABLE)
    return;

  if (form == LV_COMPOUND && class == LV_ADDRESSABLE)
    libcp_error_tok(ctx, op_tok, "not an lvalue");
  else
    libcp_error_tok(ctx, lhs->tok, "not an lvalue");
}

// `&` 操作数的失败叶子. gen_addr 沿逗号右式与 _Generic 的选择结果下降,
// 标注期走同一条路径定位要锚的 token, 使 sema 期的诊断与旧 codegen 兜底
// 逐字节一致 (spec #55 工单 #84).
static LibcpNode* lvalue_leaf(LibcpNode* node) {
  while (classify_lvalue(node) == LV_NONE) {
    if (node->kind == ND_COMMA)
      node = node->rhs;
    else if (node->kind == ND_GENERIC)
      node = node->ctrl.generic_sel;
    else
      break;
  }
  return node;
}

// 过渡态例外 (spec #55 工单 #84): gen_addr 今天能物化三种非左值形态的
// struct/union 结果 - 返回 struct/union 的调用, struct/union 赋值的值
// 与 struct/union 条件表达式. 地址物化与左值保真由 #82 收线, 届时删除
// 本例外; 期间它只是零变化归位的兼容, 不是语言规则.
static bool is_legacy_addr_value(LibcpNode* node) {
  return (node->kind == ND_FUNCALL || node->kind == ND_ASSIGN || node->kind == ND_COND) &&
         (node->ty->kind == TY_STRUCT || node->ty->kind == TY_UNION);
}

// 与指针配对的算术操作数必须是整数, 且指针必须指向对象类型 (C11 6.5.6):
// 函数指针不得参与算术, 函数指示符 (TY_FUNC, 无 base) 落在两侧皆非数值的
// 组合里一并被拒. void* 与数组按 GNU 习惯照旧接受 (缩放大小 1 / 元素大小).
static bool ptr_arith_accepted(LibcpType* pt, LibcpType* ot) {
  return pt->base && pt->base->kind != TY_FUNC && libcp_is_integer(ot);
}

// 指针加减的操作数可接受性 (GLOSSARY: 接受性检查): 判定一对已定型操作数在
// 给定加减运算下能否接受. 加减形态的判定汇到这里, 五处消费 - 裸 `+`/`-`
// 与下标的标注 (下标按 `*(x+y)` 的等价性以 ND_ADD 接入, #54), 复合赋值
// `+=`/`-=` 与自增自减的 sema 期检查, 常量求值器的镜像. 语义按 C11 6.5.6
// 收紧 (#53, ADR 0003): 数值对任意;
// 一侧是指向对象类型的指针时, 另一侧必须是整数 (flonum 与 struct 拒绝,
// void* 与整数的 GNU 扩展保持合法, VLA 指针同规); `ptr - ptr` 接受, 差值
// 本身就是元素计数. 它只回答"能不能算", 结果类型, 缩放与读改写整形都
// 留在各自的家.
bool libcp_sema_arith_operands_accepted(LibcpContext* ctx,
                                        LibcpNodeKind kind,
                                        LibcpType* lt,
                                        LibcpType* rt) {
  if (libcp_is_numeric(lt) && libcp_is_numeric(rt))
    return true;

  // `ptr + int` / `int + ptr` / `ptr - int`: 指针侧须指向对象类型. 减法
  // 不接受镜像的 `int - ptr`, 因此交换形态只对加法开放.
  if (ptr_arith_accepted(lt, rt) || (kind == ND_ADD && ptr_arith_accepted(rt, lt)))
    return true;

  // `ptr - ptr`: 接受 (函数指针在两侧皆被上一个分支拒绝).
  return kind == ND_SUB && lt->base && rt->base && lt->base->kind != TY_FUNC &&
         rt->base->kind != TY_FUNC;
}

// `% & | ^ << >>` 的操作数被 C11 约束为整数类型 (6.5.5p2, 6.5.6p2,
// 6.5.7p3, 6.5.10p2, 6.5.11p3, 6.5.12). 判定在常规算术转换之前, 针对
// 原始操作数类型; 非法时锚运算符 token, 文案与其他接受性检查一致.
// spec #55 工单 #87 按操作数族逐项收紧: 当前拒绝 flonum, struct, union,
// 指针, void, 以及会在表达式中转换成指针的数组与函数指示符. 移位右侧
// 的 flonum 洞 (`1 << 2.0` 静默编译) 由本工单的收尾提交关闭, 因此
// `check_rhs_flonum` 只在位运算上为真.
static bool rejected_bitwise_operand(LibcpType* ty) {
  LibcpTypeKind k = ty->kind;
  return k == TY_STRUCT || k == TY_UNION || k == TY_PTR || k == TY_ARRAY || k == TY_VLA ||
         k == TY_FUNC || k == TY_VOID;
}

static void check_bitwise_operands(LibcpContext* ctx, LibcpNode* node, bool check_rhs_flonum) {
  if (rejected_bitwise_operand(node->lhs->ty) || rejected_bitwise_operand(node->rhs->ty) ||
      libcp_is_flonum(node->lhs->ty) || (check_rhs_flonum && libcp_is_flonum(node->rhs->ty)))
    libcp_error_tok(ctx, node->tok, "invalid operands");
}

// 标注 pass: 为节点及其拥有的每棵子树定型, 插入标准要求的隐式转换,
// 运行需要已定型树的检查, 物化语言规定存在的对象, 并把编译期结论
// 记录到节点上.
//
// 已导出, 且有意可重入: 构建节点的消费者调用它, 让节点按 sema 的规则
// 定型, 而不是按这些规则的副本; sema 自己的构建函数与求值入口也这样
// 调用. `node->ty` 判断使它幂等, 因此每棵子树恰好被标注一次 - 这也是
// 消费者不得对同一子树运行两次自己的整形的原因: 这道防线只阻止第二次
// *标注*, 不阻止第二次 *降级* (不变量 4 no-reentry).
// 公共入口的错误边界: 标注可以抛诊断 (例如非法操作数), 边界把它转为
// failed 置位后返回. 递归与文件内调用走 static 实现, 所以一次公共调用
// 只压一个 frame, longjmp 从最深处一路折返到真正的入口.
void libcp_node_annotate_type(LibcpContext* ctx, LibcpNode* node) {
  ENTER_VOID(ctx);
  annotate_type(ctx, node);
  LEAVE(ctx);
}

static void annotate_type(LibcpContext* ctx, LibcpNode* node) {
  if (!node || node->ty)
    return;

  // 泛型选择先于一切解析: 解析过程为控制表达式, 各关联与选中的结果
  // 定型 - 并把结论记录在本节点上, 节点保持原 kind (PLAN A9.1). 顺序
  // 很重要: 各关联在解析中定型, 绝不由下面的通用下降定型, 这样在定型
  // 时按身份自我登记的子树 - 例如加入 gotos 链表的 `&&label` - 恰好
  // 登记一次.
  if (node->kind == ND_GENERIC) {
    select_generic(ctx, node);
    return;
  }

  // 语句表达式的值来自它的最后一条语句, 而且只有写成表达式语句的
  // 那一条才有值: 声明记录在这里仍是记录 - 消费者稍后展开它, 展开
  // 不产生值 (PLAN A8.1) - 因此由忠实形态决定. 没有这样的末尾语句时,
  // 该构造的类型为 void, gcc 接受这一点 (C5 审计); void 表达式可以用
  // 在任何不需要值的地方.
  LibcpNode* stmt_expr_value = NULL;
  if (node->kind == ND_STMT_EXPR) {
    stmt_expr_value = node->decl.body;
    while (stmt_expr_value && stmt_expr_value->next)
      stmt_expr_value = stmt_expr_value->next;
    if (stmt_expr_value && stmt_expr_value->kind != ND_EXPR_STMT)
      stmt_expr_value = NULL;
  }

  // 子节点顺序由公共枚举决定; 列表字段沿 next 走链, 单个字段只标注
  // 一个节点. ND_CAS 的三个操作数也在这里下降, 下面的分支只做结论与
  // 检查; 重复调用因 node->ty 守卫而幂等.
  for (int i = 0, count = libcp_node_child_count(node); i < count; i++) {
    LibcpNodeChild child = libcp_node_child_at(node, i);
    if (child.is_list)
      type_chain(ctx, (LibcpNode*)child.node);
    else
      annotate_type(ctx, (LibcpNode*)child.node);
  }

  switch (node->kind) {
    case ND_NUM: node->ty = libcp_ty_int; return;
    case ND_ADD:
    case ND_SUB: {
      // 解析器给出的原始 `+`/`-`: 各项整形 (指针缩放, `num + ptr` 的
      // 规范化, ptr-ptr 的元素计数) 现在属于消费者 (PLAN A4.1). 留在这里
      // 的是操作数可接受性 - 接受性谓词 libcp_sema_arith_operands_accepted, 裸
      // `+`/`-`, 复合赋值与常量求值器共用同一判定 - 与结果类型. 不插入
      // 转换 cast: 重建的 libcp_node_arith 会执行它一贯执行的
      // usual_arith_conv, 重复执行会堆叠 cast 节点.
      LibcpType* lt = node->lhs->ty;
      LibcpType* rt = node->rhs->ty;

      // 指针算术要消费指向类型的大小: codegen 用它缩放整数操作数, 并把
      // `ptr - ptr` 的差值除以它. libcp_sema_resolve_type 的指针规则有意
      // 不碰 struct/union 目标, 因此必须在这里的使用点触发布局; 否则
      // codegen 会用占位大小 0 缩放.
      if (lt->base)
        libcp_sema_resolve_type(ctx, lt->base);
      if (rt->base)
        libcp_sema_resolve_type(ctx, rt->base);

      if (!libcp_sema_arith_operands_accepted(ctx, node->kind, lt, rt))
        libcp_error_tok(ctx, node->tok, "invalid operands");
      if (node->kind == ND_SUB && lt->base && rt->base) {
        // 差值本身就是元素计数, 因此类型为 long; 把它缩小的除法
        // 构建在其上.
        node->ty = libcp_ty_long;
        return;
      }
      node->ty = libcp_get_common_type(ctx, lt, rt);
      return;
    }
    case ND_MUL:
    case ND_DIV:
      libcp_usual_arith_conv(ctx, &node->lhs, &node->rhs);
      node->ty = node->lhs->ty;
      return;
    case ND_MOD:
    case ND_BITAND:
    case ND_BITOR:
    case ND_BITXOR:
      // C11 6.5.5p2 / 6.5.6p2 / 6.5.10p2 / 6.5.12: 两侧都必须是整数
      // 类型. 检查在常规算术转换之前完成, 锚运算符 token (spec #55
      // 工单 #84 归位, #86 统一切换为 `invalid operands`, #87 补全
      // struct 等非整数类).
      check_bitwise_operands(ctx, node, true);
      libcp_usual_arith_conv(ctx, &node->lhs, &node->rhs);
      node->ty = node->lhs->ty;
      return;
    case ND_NEG: {
      LibcpType* ty = libcp_get_common_type(ctx, libcp_ty_int, node->lhs->ty);
      node->lhs     = libcp_node_cast(ctx, node->lhs, ty);
      node->ty      = ty;
      return;
    }
    case ND_ASSIGN:
      check_lvalue(ctx, node->lhs, node->tok, node->assign.op ? LV_COMPOUND : LV_PLAIN);
      if (node->assign.op) {
        // 复合赋值保持解析器记录的样子: 读改写重写属于消费者的整形
        // pass (PLAN A5.1). 左值性由上面的通用检查锁定; 该重写产生的
        // 每种形态都取左操作数的类型, 因此标注在这里记录它. `+=`/`-=` 的
        // 操作数可接受性在这里与裸 `+`/`-` 同判 (接受性谓词): 非法
        // 组合在 sema 期报出, 锚点是复合赋值运算符 token, 文案与锚点与
        // 旧后端分支一字不差; 消费者由此可假定重写后的操作数已过接受性
        // 检查 (docs/02-architecture.md 2.4.5).
        if ((node->assign.op == ND_ADD || node->assign.op == ND_SUB) &&
            !libcp_sema_arith_operands_accepted(ctx, node->assign.op, node->lhs->ty, node->rhs->ty))
          libcp_error_tok(ctx, node->tok, "invalid operands");
        node->ty = node->lhs->ty;
        return;
      }
      if (node->lhs->ty->kind != TY_STRUCT)
        node->rhs = libcp_node_cast(ctx, node->rhs, node->lhs->ty);
      node->ty = node->lhs->ty;
      return;
    case ND_INCDEC:
      // 保持解析器记录的样子; 复合赋值重写属于消费者的整形 pass (PLAN A5.1).
      // 左值性由上面的通用检查锁定. 前置与后置形态都携带操作数的类型 - 后置
      // 形态转回该类型的 cast 在那里构建. ++/-- 的读改写等价于与整数 1 的
      // 加减, 操作数可接受性在这里与裸 `+`/`-` 同判 (接受性谓词): struct
      // 与函数指针一类在 sema 期报出, 锚点即 ++/-- 运算符 token.
      check_lvalue(ctx, node->lhs, node->tok, LV_COMPOUND);
      if (!libcp_sema_arith_operands_accepted(ctx,
                                              node->incdec.addend > 0 ? ND_ADD : ND_SUB,
                                              node->lhs->ty,
                                              libcp_ty_int))
        libcp_error_tok(ctx, node->tok, "invalid operands");
      node->ty = node->lhs->ty;
      return;
    case ND_GT:
    case ND_GE:
    case ND_LT:
    case ND_LE:
      // 忠实形态的 `>`/`>=` 在这里保留其操作数与 kind; 把它们交换成
      // gen_expr 读取的 `<`/`<=` 形态是消费者的事 (PLAN A4.1). 转换
      // 不关心操作数的朝向 - 公共类型是对称的 - 因此无论哪种方式,
      // cast 节点都落在相同的操作数上.
      libcp_usual_arith_conv(ctx, &node->lhs, &node->rhs);
      node->ty = libcp_ty_int;
      return;
    case ND_EQ:
    case ND_NE:
      libcp_usual_arith_conv(ctx, &node->lhs, &node->rhs);
      node->ty = libcp_ty_int;
      return;
    case ND_FUNCALL:
      // 标注忠实调用节点: 被调者检查, 实参转换与返回缓冲区.
      libcp_sema_lower_funcall(ctx, node, node->tok);
      return;
    case ND_NOT:
    case ND_LOGOR:
    case ND_LOGAND: node->ty = libcp_ty_int; return;
    case ND_BITNOT:
      // 一元 `~` 的操作数约束属于接受性余项 #83; 这里只保留整数提升
      // 后的结果类型.
      node->ty = libcp_get_common_type(ctx, libcp_ty_int, node->lhs->ty);
      return;
    case ND_SHL:
    case ND_SHR:
      // C11 6.5.7p3: 两侧都必须是整数类型. 与位运算共用判定, 检查在
      // 常规算术转换之前, 锚运算符 token. 右侧的 flonum 洞
      // (`1 << 2.0` 静默编译) 由本工单的收尾提交关闭, 当前只查左侧.
      check_bitwise_operands(ctx, node, false);
      // C11 6.5.3.3p3 与 6.5.7p3: 这些操作数适用整数提升, 因此较窄的
      // 左操作数使结果为 `int`. 结果类型是消费者会读取的结论 (`sizeof`,
      // `_Generic`), 而不仅仅是指令选择提示.
      node->ty = libcp_get_common_type(ctx, libcp_ty_int, node->lhs->ty);
      return;
    case ND_STRING: {
      // 物化字面量的匿名全局对象, 就在字面量定型的这里创建 (PLAN
      // 契约 4). 节点保持自己的 kind 并指向该对象: 消费者 - 求值器与
      // codegen 的地址生成 - 读取 `node->decl.var`.
      LibcpObj* var  = libcp_sema_new_string_literal(ctx, node->tok->str, node->tok->ty);
      node->decl.var = var;
      node->ty       = var->ty;
      return;
    }
    case ND_IDENT:
      // resolve pass 在重建名字书写时所在的作用域时绑定每个名字; 这里是
      // 为求值器直接到达的节点准备的安全网.
      libcp_sema_bind_ident(ctx, node);
      return;
    case ND_VAR:
    case ND_VLA_PTR: node->ty = node->decl.var->ty; return;
    case ND_SIZEOF:
    case ND_ALIGNOF: {
      // 结论是一个数: 已解析类型的大小或对齐, 记录在字面量所用的同一个
      // `val` 槽中. `sizeof expr` 的操作数只定型不求值, 因此其节点不在
      // 消费者发射的内容中. VLA 的 sizeof 是运行时值, 不是常量: 消费者
      // 的 shaping pass 把这种情形重建为计算并读取大小变量的逗号表达式
      // (PLAN A9.1; 构建器本身在 A7.1 之前仍属于 sema). 该情形下操作数
      // 留在节点上 - 它正是类型的标识.
      LibcpType* ty = node->ty_op;
      if (!ty) {
        annotate_type(ctx, node->lhs);
        ty = node->lhs->ty;
      }
      // 读取操作数类型是为了取大小, 因此布局必须完整; 通过解引用到达的
      // struct 单靠指针规则不会被放置.
      libcp_sema_resolve_type(ctx, ty);

      node->ty = libcp_ty_ulong;
      if (node->kind == ND_SIZEOF && ty->kind == TY_VLA)
        return;

      node->value.val = node->kind == ND_SIZEOF ? ty->size : ty->align;
      return;
    }
    case ND_TYPES_COMPATIBLE:
      // `__builtin_types_compatible_p(T1, T2)`: 在 `val` 中给出 0/1
      // 结论, 类型与它一贯折叠成的字面量相同.
      libcp_sema_resolve_type(ctx, node->ty_op);
      libcp_sema_resolve_type(ctx, node->value.ty_op2);
      node->value.val    = libcp_is_compatible(node->ty_op, node->value.ty_op2);
      node->ty_op        = NULL;
      node->value.ty_op2 = NULL;
      node->ty           = libcp_ty_int;
      return;
    case ND_REG_CLASS: {
      // `__builtin_reg_class(T)`: 整数或指针, 浮点, 或其他, 在 `val` 中
      // 给出 0/1/2 结论.
      libcp_sema_resolve_type(ctx, node->ty_op);
      LibcpType* ty = node->ty_op;
      int64_t val   = 2;
      if (libcp_is_integer(ty) || ty->kind == TY_PTR)
        val = 0;
      else if (libcp_is_flonum(ty))
        val = 1;

      node->ty_op     = NULL;
      node->value.val = val;
      node->ty        = libcp_ty_int;
      return;
    }
    case ND_COND:
      if (node->ctrl.is_elvis) {
        // GNU 的 `a ?: b` 在这里保持原形; 它的发射由消费者在发射点
        // 就地处理 (PLAN A9.1; B1.1e 起测试值留在寄存器, 无临时槽).
        // 留在这里的是结论: 条件表达式会有的类型 - 操作数与 else
        // 分支的公共类型, 任一方为 void 时则为 void - 消费者按它
        // 转换两个分支.
        LibcpType* ty = node->ctrl.cond->ty;
        if (ty->kind == TY_VOID || node->ctrl.els->ty->kind == TY_VOID)
          node->ty = libcp_ty_void;
        else
          node->ty = libcp_get_common_type(ctx, ty, node->ctrl.els->ty);
        return;
      }
      if (node->ctrl.then->ty->kind == TY_VOID || node->ctrl.els->ty->kind == TY_VOID) {
        node->ty = libcp_ty_void;
      } else {
        libcp_usual_arith_conv(ctx, &node->ctrl.then, &node->ctrl.els);
        node->ty = node->ctrl.then->ty;
      }
      return;
    case ND_COMMA: node->ty = node->rhs->ty; return;
    case ND_MEMBER:
      // 绑定解析器留下未解析的成员名. sema 自己构建的节点 (复合赋值,
      // 初始化器指示符) 已经携带成员.
      if (!node->access.member)
        resolve_member(ctx, node);
      node->ty = node->access.member->ty;
      return;
    case ND_ADDR: {
      if (node->lhs->kind == ND_MEMBER && node->lhs->access.member->is_bitfield)
        libcp_error_tok(ctx, node->tok, "cannot take address of bitfield");

      // C11 6.5.3.2p1: `&` 的操作数必须是左值 (或函数指示符). 判定归第
      // 4 层, 沿逗号右式与 _Generic 选择结果找到失败叶子, 锚点是叶子
      // 自身的 token - 与旧 codegen 的 gen_addr 兜底逐字节一致.
      LibcpNode* leaf = lvalue_leaf(node->lhs);
      if (classify_lvalue(leaf) == LV_NONE && !is_legacy_addr_value(leaf))
        libcp_error_tok(ctx, leaf->tok, "not an lvalue");

      LibcpType* ty = node->lhs->ty;
      if (ty->kind == TY_ARRAY)
        node->ty = libcp_type_pointer_to(ctx, ty->base);
      else
        node->ty = libcp_type_pointer_to(ctx, ty);
      return;
    }
    case ND_SUBSCRIPT: {
      // `x[y]` 保持自身, 以指向类型为结论. 下标是 `*(x + y)`, 操作数对
      // 按加法走接受性谓词, 与裸 `+`/`-` 同规 (#54): 指针侧须为
      // 指向对象类型的指针, 配对操作数须为整数. 指向类型随后的解引用 /
      // void 检查留在原位. 带缩放的 `*(x+y)` 重写属于 codegen (A3.1).
      LibcpType* lt = node->lhs->ty;
      LibcpType* rt = node->rhs->ty;

      if (!libcp_sema_arith_operands_accepted(ctx, ND_ADD, lt, rt))
        libcp_error_tok(ctx, node->tok, "invalid operands");

      LibcpType* base = lt->base ? lt->base : rt->base;
      if (!base)
        libcp_error_tok(ctx, node->tok, "invalid pointer dereference");
      if (base->kind == TY_VOID)
        libcp_error_tok(ctx, node->tok, "dereferencing a void pointer");
      // 下标同样是一次解引用: struct/union 指向类型必须先布局, 否则
      // codegen 会用 0 作为元素大小缩放索引. libcp_sema_resolve_type
      // 的指针规则有意不碰目标类型.
      libcp_sema_resolve_type(ctx, base);
      node->ty = base;
      return;
    }
    case ND_DEREF:
      if (node->lhs->ty->kind == TY_FUNC) {
        // [https://www.sigbus.info/n1570#6.5.3.2p4] 对函数解引用不应
        // 做任何事: `*foo` 就是 `foo`. 解析器在未定型操作数时无法检查
        // 这一点, 因此该节点存活到这里; 结论是函数类型, 节点保持自身 -
        // 常量表达式中求值器会穿过它读取, codegen 不会为它加载任何东西.
        node->ty = node->lhs->ty;
        return;
      }
      if (!node->lhs->ty->base)
        libcp_error_tok(ctx, node->tok, "invalid pointer dereference");
      if (node->lhs->ty->base->kind == TY_VOID)
        libcp_error_tok(ctx, node->tok, "dereferencing a void pointer");

      node->ty = node->lhs->ty->base;
      // 通过指针读取的 struct 或 union 从此按值使用 (`*p = x`, struct
      // 实参), 这要求其成员已放置; 指针规则有意不碰目标类型.
      libcp_sema_resolve_type(ctx, node->ty);
      return;
    case ND_STMT_EXPR:
      if (stmt_expr_value) {
        node->ty = stmt_expr_value->lhs->ty;
        return;
      }
      // [GNU] 最后一条语句不是表达式语句的语句表达式类型为 void; gcc
      // 接受这一点, 该表达式可以用在任何不需要值的地方.
      node->ty = libcp_ty_void;
      return;
    case ND_LABEL_VAL:
      // [GNU] `&&lbl` 由 analyze 与函数的标签配对. 在这里而不是那里收集,
      // 是因为这种表达式可以位于语句树之外 - 块作用域 static 初始化器
      // 就可能持有它, 只有求值器能到达. 类型标注保证每个节点只运行一次.
      libcp_nodearray_push(ctx, &gotos, node);
      node->ty = libcp_type_pointer_to(ctx, libcp_ty_void);
      return;
    case ND_CAS:
      annotate_type(ctx, node->cas.cas_addr);
      annotate_type(ctx, node->cas.cas_old);
      annotate_type(ctx, node->cas.cas_new);
      node->ty = libcp_ty_bool;

      if (node->cas.cas_addr->ty->kind != TY_PTR)
        libcp_error_tok(ctx, node->cas.cas_addr->tok, "pointer expected");
      if (node->cas.cas_old->ty->kind != TY_PTR)
        libcp_error_tok(ctx, node->cas.cas_old->tok, "pointer expected");
      return;
    case ND_EXCH:
      if (node->lhs->ty->kind != TY_PTR)
        libcp_error_tok(ctx, node->lhs->tok, "pointer expected");
      node->ty = node->lhs->ty->base;
      return;
    case ND_CAST:
      // 解析器给出的显式 cast: 目标类型是 ty_op 中的记录, 操作数已被上面
      // 的递归定型. sema 自己构建的 cast 到达时已完全定型, 不会进入这里.
      libcp_sema_resolve_type(ctx, node->ty_op);
      node->ty = node->ty_op;
      return;
    case ND_RETURN:
      // 到返回类型的隐式转换. struct 与 union 返回值按解析器留下的样子
      // 直接通过.
      if (node->lhs) {
        LibcpType* ty = sema_fn->ty->return_ty;
        if (ty->kind != TY_STRUCT && ty->kind != TY_UNION)
          node->lhs = libcp_node_cast(ctx, node->lhs, ty);
      }
      return;
    case ND_DECL: {
      // 声明记录保持其形状 (PLAN A8.1): 检查在这里运行, 块作用域 static
      // 初始化器在这里序列化 (数据镜像在发射中的位置是契约 4), 初始化器
      // 表达式在这里标注 - 而且是显式的, 因为没有其他东西能到达它们:
      // 过去为它们定型的展开现在属于消费者 (契约 5). 消费者的 shaping
      // pass 把剩余部分展开为 0..n 条语句, 没有语句时把记录从链中移除.
      LibcpObj* var   = node->decl.var;
      LibcpToken* tok = node->tok;

      if (node->decl.attr.is_static) {
        // 数据镜像在这里序列化; init_resolved 保留到 reset, 消费者读它
        // 也不会再次生成代码.
        if (node->decl.init_resolved)
          libcp_sema_gvar_init_data(ctx, var, node->decl.init_resolved);
        return;
      }

      if (var->ty->kind != TY_VLA) {
        // 声明的对象必须具有完整的, 非 void 的类型.
        libcp_sema_check_declared_void(ctx, tok, var->ty);
        if (var->ty->size < 0)
          libcp_error_tok(ctx, node->decl.name_tok, "variable has incomplete type");
      }

      annotate_init_exprs(ctx, node->decl.init_resolved);
      return;
    }
    case ND_COMPOUND_LITERAL: {
      // 物化复合字面量. resolve pass 创建了它拥有的隐藏变量 - 块作用域
      // 中是隐藏局部变量 - 并针对该变量的类型解析了初始化器记录. 在文件
      // 作用域, 该变量是匿名全局对象, 其数据在这里序列化, 节点变成对它的
      // 引用; 在块作用域, 消费者构建初始化逗号表达式与引用 (PLAN A8.1).
      // 无论哪种情形, 初始化器表达式都在这里标注 - 没有其他东西能到达
      // 它们.
      LibcpObj* var = node->decl.var;

      annotate_init_exprs(ctx, node->decl.init_resolved);

      // 文件作用域的数据在这里序列化; init_resolved 保留到 reset.
      if (!var->is_local)
        libcp_sema_gvar_init_data(ctx, var, node->decl.init_resolved);
      node->ty = var->ty;
      return;
    }
  }
}
