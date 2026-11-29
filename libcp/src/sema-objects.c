// 对象与构造: 节点构造的公共实现 (backend.h 那批) 与 sema 对象的
// 创建, 绑定与物化. resolve 与标注两个 pass 经它声明内建, 建立函数
// 变量, 并整形调用; 两 pass 设计的单一事实来源是 docs/07-layer4-sema.md.

// 启用伞头的 sema 守卫宏区 (ctx 字段速记宏); 见 libcp.h 的
// LIBCP_SEMA_IMPL 分区说明.
#define LIBCP_SEMA_IMPL 1

#include "libcp.h"

// `fn->locals` 是 context 的 `locals` 链表拼接进的那个字段; 这对
// 访问器把字段访问挡在伞头守卫区的速记宏之外, 供其它 sema TU (现在
// 只有 sema.c 的 splice_locals) 跨 TU 读写函数的局部变量链表.
// 速记宏在本 TU 从 include 起生效, 因此这里先 #undef, 访问器之后再
// 以原定义恢复 - 与它们过去位于 sema.c 的宏定义之前完全等价.
#undef locals
LibcpObj* libcp_sema_obj_locals(LibcpObj* fn) {
  return fn->locals;
}

void libcp_sema_set_obj_locals(LibcpObj* fn, LibcpObj* v) {
  fn->locals = v;
}
#define locals (ctx->locals)

// 只有 sema 才会产生的节点形态的构造函数: 已绑定名字 (解析器把名字
// 留作未绑定的 ND_IDENT), VLA 指示符, 以及类型在创建时即确定而不是
// 从 token 读出的数值字面量. 已导出 (见 libcp.h): 构建节点的消费者
// 需要节点一到达就已定型, 而这些是它自己无法构造的形态.
LibcpNode* libcp_node_var(LibcpContext* ctx, LibcpObj* var, LibcpToken* tok) {
  LibcpNode* node = libcp_node_new(ctx, ND_VAR, tok);
  node->decl.var  = var;
  return node;
}

LibcpNode* libcp_node_vla_ptr(LibcpContext* ctx, LibcpObj* var, LibcpToken* tok) {
  LibcpNode* node = libcp_node_new(ctx, ND_VLA_PTR, tok);
  node->decl.var  = var;
  return node;
}

LibcpNode* libcp_node_long(LibcpContext* ctx, int64_t val, LibcpToken* tok) {
  LibcpNode* node = libcp_node_new(ctx, ND_NUM, tok);
  node->value.val = val;
  node->ty        = libcp_ty_long;
  return node;
}

// 隐式转换唯一的构建点: sema 插入的每个转换 - 常规算术转换, 赋值,
// return 或实参转换到目标类型, 整形后的自增恢复操作数类型所用的
// 转换 - 都经过这里, 因此标记节点只需一次赋值. 源码写出的 cast 由
// 解析器以 ND_CAST 节点到达, 其标记保持 false, 由 libcp_node_annotate_type
// 解析而不是构建.
LibcpNode* libcp_node_cast(LibcpContext* ctx, LibcpNode* expr, LibcpType* ty) {
  libcp_node_annotate_type(ctx, expr);

  LibcpNode* node         = libcp_tu_calloc(ctx, 1, sizeof(LibcpNode));
  node->kind              = ND_CAST;
  node->tok               = expr->tok;
  node->lhs               = expr;
  node->ty                = libcp_copy_type(ctx, ty);
  node->value.is_implicit = true;
  return node;
}

// 绑定未解析的名字. 变量或函数引用变成 ND_VAR; 枚举常量变成 ND_NUM.
void libcp_sema_bind_ident(LibcpContext* ctx, LibcpNode* node) {
  LibcpToken* tok   = node->tok;
  LibcpVarScope* sc = libcp_sema_find_var(ctx, tok);
  LibcpObj* var     = sc ? sc->var : NULL;

  if (var) {
    // 对 "static inline" 函数记录引用, 使存活分析能分辨哪些真正被需要.
    if (var->is_function) {
      if (sema_fn)
        libcp_strarray_push(ctx, &sema_fn->refs, var->name);
      else
        var->is_root = true;
    }

    node->kind     = ND_VAR;
    node->decl.var = var;
    node->ty       = var->ty;
    return;
  }

  if (sc && sc->enum_ty) {
    node->kind      = ND_NUM;
    node->value.val = sc->enum_val;
    node->ty        = libcp_ty_int;
    return;
  }

  if (libcp_equal(tok->next, "("))
    libcp_error_tok(ctx, tok, "implicit declaration of a function");
  libcp_error_tok(ctx, tok, "undefined variable");
}

static LibcpObj* new_var(LibcpContext* ctx, char* name, LibcpType* ty) {
  // 创建一个对象, 完成其类型, 并在当前作用域登记名字.
  LibcpObj* var = libcp_tu_calloc(ctx, 1, sizeof(LibcpObj));
  var->name     = name;
  var->ty       = ty;
  libcp_sema_resolve_type(ctx, ty);
  var->align                            = ty->align;
  libcp_sema_push_scope(ctx, name)->var = var;
  return var;
}

LibcpObj* libcp_sema_new_lvar(LibcpContext* ctx, char* name, LibcpType* ty) {
  // 创建局部变量, 并挂到当前函数的局部变量链表头部.
  LibcpObj* var = new_var(ctx, name, ty);
  var->is_local = true;
  var->next     = locals;
  locals        = var;
  return var;
}

// 具名对象的类型: 携带其名字的逐对象副本, 在 libcp_sema_resolve_type
// 完成类型之后制作, 此时柔性数组与数组补全标志已最终确定. 共享的内建,
// tag 与 typedef 记录永不被写入 (F1). VLA 记录是 codegen 用来索引运行
// 时大小的身份, typedef 的 VLA 被使用它的声明有意共享 (A10.2), 因此
// 原样返回; 其名字槽保持未设置.
LibcpType* libcp_sema_named_type(LibcpContext* ctx, LibcpType* ty, LibcpToken* name_tok) {
  if (ty->kind == TY_VLA)
    return ty;

  LibcpType* copy = libcp_copy_type(ctx, ty);
  copy->name      = name_tok;
  return copy;
}

LibcpObj* libcp_sema_new_gvar(LibcpContext* ctx, char* name, LibcpType* ty) {
  // 创建全局变量, 并挂到全局变量链表头部; 默认是 static 定义.
  LibcpObj* var      = new_var(ctx, name, ty);
  var->next          = globals;
  var->is_static     = true;
  var->is_definition = true;
  globals            = var;
  return var;
}

// 内建声明像其他对象一样登记在文件作用域, 但不接入 globals 链表:
// codegen 从不发射它, 把它排除在外可以让该链表保持为当前翻译单元的
// 纯粹结果, 而不需要 libcp_sema() 事后摘除.
static LibcpObj* new_builtin_gvar(LibcpContext* ctx, char* name, LibcpType* ty) {
  LibcpObj* var      = new_var(ctx, name, ty);
  var->is_static     = true;
  var->is_definition = true;
  return var;
}

// 隐藏对象的匿名名字 - 字符串字面量全局对象, static 局部变量以及
// sema 分配的控制流标签 - 都来自这一个计数器.
// 编译器自行命名的对象只有一个名字工厂: 字符串字面量全局对象,
// 块作用域 static, 复合字面量与控件流标签都从这个计数器取值, 因此
// 它们的编号按创建顺序交错 - 而 .data 块顺序就是创建顺序, 这也是
// 即使标签分配搬走, 这些分配仍留在 sema 一侧的原因. 格式是关键:
// 快照规范化器只重新编号后缀恰好为 ".<digits>" 的标签, 因此前缀变化
// 即使编号没动也会表现为 diff. A2.1 把标签分配移到 codegen, 但使用
// 同一个命名空间 (同一个计数器), 而不是并行的另一个.

static char* new_unique_name(LibcpContext* ctx) {
  return libcp_format(ctx, ".L..%d", unique_name_id++);
}

// 对计数器的消耗式读取 (公共后端支持面, issue #18): 返回的号不会再
// 发出, 因此消费者用它构造的名字与库的匿名对象不会冲突.
int libcp_context_take_unique_name(LibcpContext* ctx) {
  return unique_name_id++;
}

LibcpObj* libcp_sema_new_anon_gvar(LibcpContext* ctx, LibcpType* ty) {
  // 为隐藏对象创建一个匿名全局对象.
  return libcp_sema_new_gvar(ctx, new_unique_name(ctx), ty);
}

LibcpObj* libcp_sema_new_string_literal(LibcpContext* ctx, char* p, LibcpType* ty) {
  // 为字符串字面量创建一个匿名全局对象, 数据直接指向字面量内容.
  LibcpObj* var  = libcp_sema_new_anon_gvar(ctx, ty);
  var->init_data = p;
  return var;
}

static void create_param_lvars(LibcpContext* ctx, LibcpType* param) {
  // 递归到参数链表末尾, 再依次创建局部变量, 保持参数顺序; 参数名缺失
  // 时报错.
  if (param) {
    create_param_lvars(ctx, param->next);
    if (!param->name)
      libcp_error_tok(ctx, param->name_pos, "parameter name omitted");
    libcp_sema_new_lvar(ctx, libcp_get_ident(ctx, param->name), param);
  }
}

// 建立函数定义拥有的变量: 参数 (包括大 struct/union 返回值所用的隐藏
// 缓冲区), __va_area__ 与 __alloca_size__ 辅助变量, 以及 __func__ /
// __FUNCTION__ 字符串. resolve pass 在到达函数体时调用一次, 使所有
// 内容的创建顺序与过去一致.
void libcp_sema_begin_function(LibcpContext* ctx, LibcpObj* fn, LibcpType* ty) {
  locals = NULL;
  create_param_lvars(ctx, ty->params);

  // 大 struct/union 返回值的缓冲区作为隐藏的第一个参数传入.
  LibcpType* rty = ty->return_ty;
  if ((rty->kind == TY_STRUCT || rty->kind == TY_UNION) && rty->size > 16)
    libcp_sema_new_lvar(ctx, "", libcp_type_pointer_to(ctx, rty));

  fn->params = locals;

  if (ty->is_variadic)
    fn->va_area = libcp_sema_new_lvar(ctx, "__va_area__", libcp_array_of(ctx, libcp_ty_char, 136));
  fn->alloca_bottom =
      libcp_sema_new_lvar(ctx, "__alloca_size__", libcp_type_pointer_to(ctx, libcp_ty_char));

  // [https://www.sigbus.info/n1570#6.4.2.2p1] "__func__" 被自动定义为
  // 包含当前函数名的局部变量.
  libcp_sema_push_scope(ctx, "__func__")->var =
      libcp_sema_new_string_literal(ctx,
                                    fn->name,
                                    libcp_array_of(ctx, libcp_ty_char, strlen(fn->name) + 1));

  // [GNU] __FUNCTION__ 是 __func__ 的另一个名字.
  libcp_sema_push_scope(ctx, "__FUNCTION__")->var =
      libcp_sema_new_string_literal(ctx,
                                    fn->name,
                                    libcp_array_of(ctx, libcp_ty_char, strlen(fn->name) + 1));
}

void libcp_sema_declare_builtin_functions(LibcpContext* ctx) {
  // 声明内建 alloca: 它是只有声明没有定义的对象, 供 VLA 的整形调用.
  LibcpType* ty                 = libcp_func_type(ctx, libcp_type_pointer_to(ctx, libcp_ty_void));
  ty->params                    = libcp_copy_type(ctx, libcp_ty_int);
  builtin_alloca                = new_builtin_gvar(ctx, "alloca", ty);
  builtin_alloca->is_definition = false;
}

// 为 VLA 声明构建 `alloca(<size>)` 调用节点. 该调用到达时已完全定型,
// 因此 libcp_node_annotate_type 会跳过它, codegen 按名字识别这个内建.
LibcpNode* libcp_node_alloca(LibcpContext* ctx, LibcpNode* sz) {
  LibcpNode* node =
      libcp_node_unary(ctx, ND_FUNCALL, libcp_node_var(ctx, builtin_alloca, sz->tok), sz->tok);
  node->ctrl.func_ty = builtin_alloca->ty;
  node->ty           = builtin_alloca->ty->return_ty;
  node->ctrl.args    = sz;
  libcp_node_annotate_type(ctx, sz);
  return node;
}

// 用已定型的操作数构建二元算术节点: 施加常规算术转换后节点返回时已
// 完全定型, libcp_node_annotate_type 对它无事可做. 操作数已过接受性
// 检查 - 裸 `+`/`-`, 下标, 复合赋值与自增自减在 sema 期经接受性谓词
// 判定, 消费者的缩放 helpers 只把已接受的操作数送进来 - 本函数因此不做检查.
// 忠实树里的 `+`/`-` 与消费者重建的节点靠 is_lowered 标记区分: 后者带着
// 应有的字节偏移, 发射时按普通机器算术处理, 不会被缩放第二次.
//
// 已导出: 消费者由此获得已定型的二元节点, 以及 sema 的转换决策,
// 无需重新实现其中任何一项.
LibcpNode* libcp_node_arith(LibcpContext* ctx,
                            LibcpNodeKind kind,
                            LibcpNode* lhs,
                            LibcpNode* rhs,
                            LibcpToken* tok) {
  libcp_node_annotate_type(ctx, lhs);
  libcp_node_annotate_type(ctx, rhs);
  libcp_usual_arith_conv(ctx, &lhs, &rhs);

  LibcpNode* node = libcp_node_binary(ctx, kind, lhs, rhs, tok);
  node->ty        = lhs->ty;
  return node;
}

// 把忠实调用节点变成 codegen 期望的形状: 被调者必须是函数或指向函数的
// 指针, 每个实参转换到其参数类型 (超出参数列表的实参改为提升, 因为它
// 属于可变参数尾部), 并记录结果类型 - struct 或 union 结果类型告诉
// 消费者要分配调用写入的缓冲区. `tok` 是调用的右括号, 实参个数诊断
// 锚定在那里.
void libcp_sema_lower_funcall(LibcpContext* ctx, LibcpNode* node, LibcpToken* tok) {
  LibcpNode* fn = node->lhs;
  LibcpType* ty = fn->ty;

  if (ty->kind != TY_FUNC && (ty->kind != TY_PTR || ty->base->kind != TY_FUNC))
    libcp_error_tok(ctx, fn->tok, "not a function");

  if (ty->kind != TY_FUNC)
    ty = ty->base;

  node->ctrl.func_ty = ty;

  LibcpType* param_ty = ty->params;
  LibcpNode head      = {};
  LibcpNode* cur      = &head;

  for (LibcpNode* arg = node->ctrl.args; arg;) {
    LibcpNode* next = arg->next;
    libcp_node_annotate_type(ctx, arg);

    if (!param_ty && !ty->is_variadic)
      libcp_error_tok(ctx, tok, "too many arguments");

    if (param_ty) {
      if (param_ty->kind != TY_STRUCT && param_ty->kind != TY_UNION)
        arg = libcp_node_cast(ctx, arg, param_ty);
      param_ty = param_ty->next;
    } else if (arg->ty->kind == TY_FLOAT) {
      // 若省略参数类型 (例如在 "..." 中), float 实参提升为 double.
      arg = libcp_node_cast(ctx, arg, libcp_ty_double);
    }

    arg->next = NULL;
    cur = cur->next = arg;
    arg             = next;
  }

  if (param_ty)
    libcp_error_tok(ctx, tok, "too few arguments");

  node->ctrl.args = head.next;
  node->ty        = ty->return_ty;

  // struct 或 union 返回值使用调用者拥有的缓冲区, 但槽位本身属于消费者
  // (PLAN A6.1): codegen 的 shaping pass 在分配栈帧布局之前创建它.
  // 留在这里的是结论 - 返回类型 - 供该 pass 读取.
}
