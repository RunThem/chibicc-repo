// 第 4 层 sema: 名字解析, 类型检查与标注, 常量求值, 布局与语义结论.
// 作用于 parse.c 构建的忠实语法树, 为 codegen 提供已标注的语义树.
//
// 本文件承载作用于 parse.c 构建的忠实语法树之上的语义分析 pass.
//
// sema 对每个函数体做两趟遍历 (文件作用域下则逐条声明记录处理):
//
//  - resolve pass (libcp_sema_resolve_node 及其同族函数) 从树结构推导作用域栈,
//    声明解析器的声明记录所指称的对象, 绑定每个 ND_IDENT, 求值并注册
//    枚举常量, 完成解析器留给后续处理的类型记录 (数组维度, typeof
//    操作数, 对齐, 位域宽度, case 值), 并完成聚合类型的布局;
//
//  - 标注 pass (libcp_node_annotate_type 与 type_chain) 为每个节点定型, 插入标准
//    要求的隐式转换, 运行需要已定型树的检查, 把编译期结论记录到节点上
//    (sizeof 值, 泛型选择, 类型内建), 并物化语言规定存在的对象 (字符串
//    字面量的匿名全局对象, 复合字面量的隐藏对象, 块作用域 static 的
//    数据镜像). 它不改写任何树形: 旧代码称为降级的一切 - 指针缩放,
//    复合赋值与自增自减的往返, 调用, 下标, 成员, 字符串, VLA, 初始化器
//    与声明的整形 - 都是 codegen 的 shaping pass (codegen-direct 路线).
//    控制流检查 (游离的 break/continue/case/default,
//    未声明的标签) 作为独立的一趟遍历运行; 标签分配以及这些检查过去
//    附带的控制流改写属于 shaping pass, 每个函数为配对检查收集的
//    goto 与标签值引用通过 LibcpObj.label_gotos 移交.
//
// 常量表达式求值器 (libcp_sema_eval 及其同族) 位于 sema-eval.c, 两个
// pass 都会使用它, 预处理器也通过 libcp_const_expr 用它处理 `#if`.
// 对象创建与节点构造 (A 分区) 位于 sema-objects.c, 两个 pass 经它
// 声明内建, 建立函数变量, 并整形调用. 类型补全与布局 (E 与 F 分区)
// 位于 sema-type.c, resolve pass 经它补全类型记录并放置聚合成员.
// 初始化器解析 (G 分区) 位于 sema-init.c, resolve pass 经
// libcp_sema_resolve_initializer 把花括号记录与指示符链解析成
// 初始化树. 全局数据序列化 (H 分区) 位于 sema-data.c, 两个 pass 经
// libcp_sema_serialize_gvar 与 libcp_sema_gvar_init_data 把已解析的
// 初始化器树写成 .data 数据镜像与重定位记录. 标注 pass (I 分区) 位于
// sema-annotate.c, resolve pass 解析完函数体后经 libcp_sema_analyze_function
// 交接, 由它为每个节点定型并运行接受性与左值检查; 控制流检查仍在本
// 文件, 随工单 #75 迁入 sema-check.c.
//
// 少量类型层工具导出给自行构建节点的消费者 - libcp_node_annotate_type,
// libcp_node_arith, usual_arith_conv, libcp_get_common_type,
// libcp_node_cast 以及节点构造函数 (见 libcp.h). 消费者从 sema 层获得
// 转换, 而不是重新实现它们; 它提供的是形状, 不是语义.

#include "libcp.h"

static void check_control_flow(LibcpContext* ctx, LibcpNode* body);
static void resolve_chain(LibcpContext* ctx, LibcpNode* node);
static void resolve_function(LibcpContext* ctx, LibcpNode* node);

// 为当前正在分析的函数创建的所有局部变量实例都累积到这个链表.

// 类似地, 全局变量累积到这个链表.

// sema 当前正在处理的函数, 在记录对 "static inline" 函数的引用以及把
// return 语句转换为返回类型时都需要它. 与解析器旧的 current_fn 一样,
// 它在 [GNU] 嵌套函数定义分析结束后仍然保留.

// `alloca` 的声明, VLA 的整形会调用它. 它是一个全局对象, 以便调用节点
// 能引用它, 但永远不是定义, 因此 codegen 不会为它发射任何内容.

// 表示一个块作用域.
struct libcp_sema_scope {
  LibcpSemaScope* next;
  LibcpHashMap vars;
};

// 清零 sema 拥有的 context 字段. 它不分配任何内存: context reset 在
// 释放全部 per-TU 分配之后调用它, sema_init 在创建根作用域之前调用它. 把整组
// 字段放在一处, 才能让未 reset 的重复 libcp_sema 与 reset 过的调用
// 从相同状态开始 (审计指出的 label_gotos / unique_name_id 遗漏).
void libcp_sema_state_clear(LibcpContext* ctx) {
  ctx->sema_scope     = NULL;
  ctx->locals         = NULL;
  ctx->globals        = NULL;
  ctx->sema_fn        = NULL;
  ctx->builtin_alloca = NULL;
  ctx->gotos          = (LibcpNodeArray){};
  ctx->labels         = (LibcpNodeArray){};
  ctx->label_gotos    = NULL;
  ctx->loop_depth     = 0;
  ctx->switch_depth   = 0;
  ctx->unique_name_id = 0;
  ctx->resolving_body = false;
}

// resolve pass 从树结构推导这个作用域栈, 因此它完全属于 sema; 解析器
// 为 C 文法所需的 typedef/tag 分类保留自己独立的一个栈. 该栈存放在
// LibcpContext 中 (PLAN L2.5).
//
// 每次运行都从清零的字段和一个新的根作用域开始.
static void sema_init(LibcpContext* ctx) {
  libcp_sema_state_clear(ctx);
  ctx->sema_scope = libcp_tu_calloc(ctx, 1, sizeof(LibcpSemaScope));
}

#define scope          (ctx->sema_scope)
#define locals         (ctx->locals)
#define globals        (ctx->globals)
#define sema_fn        (ctx->sema_fn)
#define builtin_alloca (ctx->builtin_alloca)

static void enter_scope(LibcpContext* ctx) {
  // 压入一个新的块作用域.
  LibcpSemaScope* sc = libcp_tu_calloc(ctx, 1, sizeof(LibcpSemaScope));
  sc->next           = scope;
  scope              = sc;
}

static void leave_scope(LibcpContext* ctx) {
  // 弹出当前块作用域, 回到外层.
  scope = scope->next;
}

// 按名字查找变量.
LibcpVarScope* libcp_sema_find_var(LibcpContext* ctx, LibcpToken* tok) {
  for (LibcpSemaScope* sc = scope; sc; sc = sc->next) {
    LibcpVarScope* sc2 = libcp_hashmap_get2(ctx, &sc->vars, tok->loc, tok->len);
    if (sc2)
      return sc2;
  }
  return NULL;
}

LibcpVarScope* libcp_sema_push_scope(LibcpContext* ctx, char* name) {
  // 在当前作用域登记一个名字, 返回其绑定槽.
  LibcpVarScope* sc = libcp_tu_calloc(ctx, 1, sizeof(LibcpVarScope));
  libcp_hashmap_put(ctx, &scope->vars, name, sc);
  return sc;
}

// 块作用域声明不得声明 void 对象. `tok` 是声明所在的位置, 锚点与解析器
// 过去使用的完全一致.
void libcp_sema_check_declared_void(LibcpContext* ctx, LibcpToken* tok, LibcpType* ty) {
  if (ty->kind == TY_VOID)
    libcp_error_tok(ctx, tok, "variable declared void");
}

// 在文件作用域中查找函数.
static LibcpObj* find_func(LibcpContext* ctx, char* name) {
  LibcpSemaScope* sc = scope;
  while (sc->next)
    sc = sc->next;

  LibcpVarScope* sc2 = libcp_hashmap_get(ctx, &sc->vars, name);
  if (sc2 && sc2->var && sc2->var->is_function)
    return sc2->var;
  return NULL;
}

// 在文件作用域声明函数, 或把重复声明与之前声明的对象做检查. `tok` 是
// 声明符之后的 token, `is_definition` 表示后面是否跟随函数体.
static LibcpObj* declare_function(LibcpContext* ctx,
                                  char* name,
                                  LibcpType* ty,
                                  LibcpVarAttr* attr,
                                  LibcpToken* tok,
                                  bool is_definition) {
  LibcpObj* fn = find_func(ctx, name);

  if (fn) {
    // 重复声明. 第一个检查在当前树中不可达: find_func 只会返回
    // is_function 为真的对象, 因此这里的 fn->is_function 恒为真
    // (诊断行为锁正是因此没有覆盖到它).
    if (!fn->is_function)
      libcp_error_tok(ctx, tok, "redeclared as a different kind of symbol");
    if (fn->is_definition && is_definition)
      libcp_error_tok(ctx, tok, "redefinition of %s", name);
    if (!fn->is_static && attr->is_static)
      libcp_error_tok(ctx, tok, "static declaration follows a non-static declaration");
    fn->is_definition = fn->is_definition || is_definition;
  } else {
    fn                = libcp_sema_new_gvar(ctx, name, ty);
    fn->is_function   = true;
    fn->is_definition = is_definition;
    fn->is_static     = attr->is_static || (attr->is_inline && !attr->is_extern);
    fn->is_inline     = attr->is_inline;
  }

  fn->is_root = !(fn->is_static && fn->is_inline);
  return fn;
}

// 正在检查的函数的 goto 与标签集合: 在其函数体被标注和检查期间收集的
// goto 与 [GNU] 标签值节点 (标签值可以位于语句树之外, 例如块作用域
// static 初始化器中, 只有标注 pass 能到达那里 - 见 libcp_node_annotate_type 的
// ND_LABEL_VAL 分支).
#define gotos  (ctx->gotos)
#define labels (ctx->labels)

// 配对检查: 每个 goto 与标签值都必须指向同一函数内的标签. goto 可以
// 引用稍后才出现的标签, 因此这一步在整个函数体检查完毕后运行. 匹配的
// 名字由 codegen 的 shaping pass 写入, 名字分配也在那里.
static void check_labels(LibcpContext* ctx) {
  for (int i = 0; i < gotos.len; i++) {
    LibcpNode* x = gotos.data[i];
    bool found   = false;
    for (int j = 0; j < labels.len; j++)
      if (!strcmp(x->jump.label, labels.data[j]->jump.label)) {
        found = true;
        break;
      }
    if (!found)
      libcp_error_tok(ctx, x->tok->next, "use of undeclared label");
  }
}

// 随遍历执行的控制流检查: 游离的 break/continue/case/default 诊断,
// 以及为上面的配对检查收集节点. 旧遍历中干活的那一半 - 标签分配,
// case 链, `while`/`break`/`continue` 改写 - 现在属于 codegen 的
// shaping pass; 这一侧只跟踪检查所需的嵌套层级 (break 绑定到最内层
// 循环或 switch, continue 绑定到最内层循环, case 绑定到最内层 switch -
// 每个检查只问存在性). 它不写入任何名字.
#define loop_depth   (ctx->loop_depth)
#define switch_depth (ctx->switch_depth)

static void check_node(LibcpContext* ctx, LibcpNode* node);

static void check_chain(LibcpContext* ctx, LibcpNode* node) {
  for (LibcpNode* n = node; n; n = n->next)
    check_node(ctx, n);
}

// 下降节点拥有的每个子树, 语句与表达式一视同仁: break 可以出现在
// 语句表达式里, 而语句表达式是持有语句链的表达式节点. 列表字段沿
// next 走链, 单个字段只检查一个节点.
static void check_children(LibcpContext* ctx, LibcpNode* node) {
  for (int i = 0, count = libcp_node_child_count(node); i < count; i++) {
    LibcpNodeChild child = libcp_node_child_at(node, i);
    if (child.is_list)
      check_chain(ctx, (LibcpNode*)child.node);
    else
      check_node(ctx, (LibcpNode*)child.node);
  }
}

// for-init 的多条声明记录共享一个作用域, 同名重复声明违反 C 的约束.
// 只有 init 链做这项检查: 普通块链上的声明记录仍不在本 pass 的范围.
static void check_for_init_redeclaration(LibcpContext* ctx, LibcpNode* init) {
  for (LibcpNode* n = init; n; n = n->next) {
    if (n->kind != ND_DECL || !n->decl.name_tok)
      continue;

    for (LibcpNode* prev = init; prev != n; prev = prev->next)
      if (prev->kind == ND_DECL && prev->decl.name_tok &&
          prev->decl.name_tok->len == n->decl.name_tok->len &&
          !memcmp(prev->decl.name_tok->loc, n->decl.name_tok->loc, n->decl.name_tok->len))
        libcp_error_tok(ctx,
                        n->decl.name_tok,
                        "redefinition of %s",
                        libcp_get_ident(ctx, n->decl.name_tok));
  }
}

// 先序遍历, 与它镜像的 shaping pass 一致: 循环的检查在其内部触发,
// case 的游离检查在其 switch 内部触发.
static void check_node(LibcpContext* ctx, LibcpNode* node) {
  if (!node)
    return;

  switch (node->kind) {
    case ND_WHILE:
    case ND_DO:
      loop_depth++;
      check_children(ctx, node);
      loop_depth--;
      return;
    case ND_FOR:
      check_for_init_redeclaration(ctx, node->ctrl.init);
      loop_depth++;
      check_children(ctx, node);
      loop_depth--;
      return;
    case ND_SWITCH:
      switch_depth++;
      check_children(ctx, node);
      switch_depth--;
      return;
    case ND_CASE:
      if (!switch_depth)
        libcp_error_tok(ctx, node->tok, node->case_.is_default ? "stray default" : "stray case");
      check_node(ctx, node->lhs);
      return;
    case ND_BREAK:
      if (!loop_depth && !switch_depth)
        libcp_error_tok(ctx, node->tok, "stray break");
      return;
    case ND_CONTINUE:
      if (!loop_depth)
        libcp_error_tok(ctx, node->tok, "stray continue");
      return;
    case ND_GOTO: libcp_nodearray_push(ctx, &gotos, node); return;
    case ND_LABEL:
      libcp_nodearray_push(ctx, &labels, node);
      check_node(ctx, node->lhs);
      return;
    case ND_FUNCDEF:
      // [GNU] 嵌套定义: 到达该记录时它自己的分析已经运行 - 包括检查与
      // 标签配对 - 它的函数体不归本函数下降. 在这里遍历会把嵌套函数的
      // goto 与标签节点收集进本函数的集合, 而它自己的 resolve 已经把
      // 这些交给了 codegen.
      return;
    default: check_children(ctx, node); return;
  }
}

static void check_control_flow(LibcpContext* ctx, LibcpNode* body) {
  check_chain(ctx, body);
  check_labels(ctx);
}

static void mark_live(LibcpContext* ctx, LibcpObj* var) {
  // 把可静态内联的函数从调用者出发递归标记为已使用; 只有一个函数
  // 引用过它, 它才需要被发射.
  if (!var->is_function || var->is_live)
    return;
  var->is_live = true;

  for (int i = 0; i < var->refs.len; i++) {
    LibcpObj* fn = find_func(ctx, var->refs.data[i]);
    if (fn)
      mark_live(ctx, fn);
  }
}

// 删除多余的暂定定义. 同一名字的两条无初始化器声明属于同一个定义,
// 因此只有其中一个保留; 已有真实定义可依附的暂定定义被丢弃. 查找
// 使用哈希表 - 过去每条暂定声明都扫描整个链表, 使复杂度变成平方
// (C6).
static void scan_globals(LibcpContext* ctx) {
  char real_tag, kept_tag;
  LibcpHashMap reals = {};
  LibcpHashMap kept  = {};

  for (LibcpObj* var = globals; var; var = var->next)
    if (var->is_definition && !var->is_tentative)
      libcp_hashmap_put(ctx, &reals, var->name, &real_tag);

  LibcpObj head;
  LibcpObj* cur = &head;

  for (LibcpObj* var = globals; var; var = var->next) {
    if (!var->is_tentative) {
      cur = cur->next = var;
      continue;
    }

    // 该名字已有真实定义, 或已有一个暂定定义被保留.
    if (libcp_hashmap_get(ctx, &reals, var->name) || libcp_hashmap_get(ctx, &kept, var->name))
      continue;

    libcp_hashmap_put(ctx, &kept, var->name, &kept_tag);
    cur = cur->next = var;
  }

  cur->next = NULL;
  globals   = head.next;
}

// 完成翻译单元: 从根出发把可达函数标记为存活, 并删除多余的暂定定义.
static void finalize_globals(LibcpContext* ctx) {
  for (LibcpObj* var = globals; var; var = var->next)
    if (var->is_root)
      mark_live(ctx, var);

  scan_globals(ctx);
}

// 求值并注册一串枚举常量声明记录. 解析器记录每个成员的名字, 可选的
// 显式值表达式以及枚举类型; 没有显式值的成员延续列表当前的递增值,
// 与过去就地求值的做法完全一致. 每条记录都会被消费 (ty_op 清零),
// 以便后续遍历跳过它.
void libcp_sema_resolve_enum_records(LibcpContext* ctx, LibcpNode* recs) {
  // 遍历在遇到第一条不是枚举常量的记录时停止: 在顶层链与块链上,
  // 这串记录之后是下一条声明记录, 那一条自带类型载荷.
  while (recs && recs->kind == ND_ENUM_CONST) {
    LibcpType* ety = recs->ty_op;
    if (!ety) {
      recs = recs->next;
      continue;
    }

    // C11 6.7.2.2 要求每个枚举常量都能用 int 表示. 累加器使用 int64_t,
    // 使得超出范围的值被诊断而不是静默截断 - 显式表达式与隐式递增
    // 一视同仁.
    int64_t val = 0;
    while (recs && recs->kind == ND_ENUM_CONST && recs->ty_op == ety) {
      if (recs->lhs) {
        libcp_sema_resolve_node(ctx, recs->lhs);
        val = libcp_sema_eval(ctx, recs->lhs);
      }
      if (val < INT32_MIN || val > INT32_MAX)
        libcp_error_tok(ctx,
                        recs->lhs ? recs->lhs->tok : recs->tok,
                        "enum constant value is out of range for int");
      recs->value.val = val++;
      recs->ty_op     = NULL;

      LibcpVarScope* sc = libcp_sema_push_scope(ctx, libcp_get_ident(ctx, recs->tok));
      sc->enum_ty       = ety;
      sc->enum_val      = recs->value.val;
      recs              = recs->next;
    }
  }
}

// 作用域栈从树结构推导: 复合语句块压入并弹出作用域, 语句表达式对其
// 函数体做同样的事, `for` 语句的 init 声明与其条件, 递增和函数体共享
// 一个作用域 - 与解析器过去在解析时驱动的作用域完全一致.

// resolve pass 位于函数体内时为真. 复合字面量在函数体内拥有隐藏局部
// 变量, 在文件作用域拥有匿名全局对象, 这个标志决定是哪种: 存储类
// 跟随 resolve pass 所处的位置, 而不是作用域栈的深度.
#define resolving_body (ctx->resolving_body)

// 遍历忠实初始化器记录, 解析它携带的表达式 (值与指示符边界);
// 该记录到 LibcpInitTree 的解析稍后针对声明类型进行.
static void resolve_init_record(LibcpContext* ctx, LibcpInitializer* rec) {
  if (!rec)
    return;

  if (rec->kind == INIT_EXPR)
    libcp_sema_resolve_node(ctx, rec->expr);

  for (LibcpInitItem* it = rec->items; it; it = it->next) {
    for (LibcpInitDesig* d = it->desigs; d; d = d->next) {
      libcp_sema_resolve_node(ctx, d->begin);
      libcp_sema_resolve_node(ctx, d->end);
    }
    resolve_init_record(ctx, it->init);
  }
}

static void resolve_children(LibcpContext* ctx, LibcpNode* node) {
  // 递归解析节点拥有的全部子树, 覆盖语句与表达式两类字段. 列表字段
  // 沿 next 走链, 单个字段只解析一个节点.
  for (int i = 0, count = libcp_node_child_count(node); i < count; i++) {
    LibcpNodeChild child = libcp_node_child_at(node, i);
    if (child.is_list)
      resolve_chain(ctx, (LibcpNode*)child.node);
    else
      libcp_sema_resolve_node(ctx, (LibcpNode*)child.node);
  }
}

void libcp_sema_resolve_node(LibcpContext* ctx, LibcpNode* node) {
  if (!node)
    return;

  // 表达式上下文中的类型所定义的枚举常量, 在这个节点的位置变为可见.
  if (node->spec_decls) {
    libcp_sema_resolve_enum_records(ctx, node->spec_decls);
    node->spec_decls = NULL;
  }

  switch (node->kind) {
    case ND_TYPEDEF:
      libcp_sema_resolve_type_exprs(ctx, node->ty);
      libcp_sema_resolve_type(ctx, node->ty);
      return;
    case ND_ENUM_CONST:
      if (node->ty_op)
        libcp_sema_resolve_enum_records(ctx, node);
      return;
    case ND_BLOCK:
      if (node->decl.is_scope_block)
        enter_scope(ctx);
      resolve_chain(ctx, node->decl.body);
      if (node->decl.is_scope_block)
        leave_scope(ctx);
      return;
    case ND_STMT_EXPR:
      enter_scope(ctx);
      resolve_chain(ctx, node->decl.body);
      leave_scope(ctx);
      return;
    case ND_FOR:
      // init 声明与语句的其余部分共享作用域, init 链开头可能出现的记录
      // 也在该作用域内登记.
      enter_scope(ctx);
      resolve_chain(ctx, node->ctrl.init);
      libcp_sema_resolve_node(ctx, node->ctrl.cond);
      libcp_sema_resolve_node(ctx, node->ctrl.inc);
      libcp_sema_resolve_node(ctx, node->ctrl.then);
      leave_scope(ctx);
      return;
    case ND_DECL: {
      libcp_sema_resolve_type_exprs(ctx, node->ty_op);
      libcp_sema_resolve_type(ctx, node->ty_op);

      if (node->decl.attr.is_static) {
        // 块作用域 static 变量以匿名名字存放在全局数据段, 但它的名字像
        // 其他局部变量一样被登记. void 检查的锚点与旧声明点一致: 有
        // 初始化器时在 `=` 处, 否则在声明位置.
        LibcpToken* anchor = node->decl.decl_init ? node->decl.decl_init->eq_tok : node->tok;
        libcp_sema_check_declared_void(ctx, anchor, node->ty_op);
        node->decl.var = libcp_sema_new_anon_gvar(ctx, node->ty_op);
        libcp_sema_push_scope(ctx, libcp_get_ident(ctx, node->decl.name_tok))->var = node->decl.var;
      } else {
        node->decl.var =
            libcp_sema_new_lvar(ctx,
                                libcp_get_ident(ctx, node->decl.name_tok),
                                libcp_sema_named_type(ctx, node->ty_op, node->decl.name_tok));
        int align = libcp_sema_attr_align(ctx, &node->decl.attr);
        if (align)
          node->decl.var->align = align;
      }

      // 被声明的名字对其自身初始化器可见, 与解析器在解析 `=` 之前创建
      // 变量时的行为一致.
      resolve_init_record(ctx, node->decl.decl_init);

      // 初始化器在这里解析, 就在声明所在的位置: 解析会补全声明类型
      // (由初始化器确定大小的数组, 柔性成员), 而 resolve 顺序中稍后的
      // 引用必须看到补全后的类型.
      if (node->decl.decl_init) {
        LibcpType* new_ty;
        node->decl.init_resolved =
            libcp_sema_resolve_initializer(ctx, node->decl.decl_init, node->decl.var->ty, &new_ty);
        node->decl.var->ty = new_ty;

        // 变长对象不得初始化. 锚点仍是引入初始化器的 `=`; 这个检查放在
        // 记录被清空之前, 解析顺序与旧标注 pass 一致.
        if (!node->decl.attr.is_static && node->decl.var->ty->kind == TY_VLA)
          libcp_error_tok(ctx,
                          node->decl.decl_init->eq_tok,
                          "variable-sized object may not be initialized");

        // decl_init 是第 3 层的忠实记录; 树已建好, 不再保留.
        node->decl.decl_init = NULL;
      }
      return;
    }
    case ND_GVAR_DECL: {
      // 全局声明记录: 声明对象, 记录链接属性与对齐, 并解析初始化器.
      libcp_sema_resolve_type_exprs(ctx, node->ty_op);
      libcp_sema_resolve_type(ctx, node->ty_op);

      LibcpObj* var =
          libcp_sema_new_gvar(ctx,
                              libcp_get_ident(ctx, node->decl.name_tok),
                              libcp_sema_named_type(ctx, node->ty_op, node->decl.name_tok));
      var->is_definition = !node->decl.attr.is_extern;
      var->is_static     = node->decl.attr.is_static;
      var->is_tls        = node->decl.attr.is_tls;
      int align          = libcp_sema_attr_align(ctx, &node->decl.attr);
      if (align)
        var->align = align;
      if (!node->decl.decl_init && !node->decl.attr.is_extern && !node->decl.attr.is_tls)
        var->is_tentative = true;
      node->decl.var = var;

      resolve_init_record(ctx, node->decl.decl_init);
      if (node->decl.decl_init) {
        LibcpType* new_ty;
        node->decl.init_resolved =
            libcp_sema_resolve_initializer(ctx, node->decl.decl_init, var->ty, &new_ty);
        var->ty              = new_ty;
        node->decl.decl_init = NULL;
      }
      return;
    }
    case ND_FUNCDEF: resolve_function(ctx, node); return;
    case ND_COMPOUND_LITERAL:
      // 隐藏变量在这里创建, 此时 resolve 上下文能判定字面量位于匿名
      // 全局对象还是栈上, 而且创建发生在遍历初始化器记录之前.
      libcp_sema_resolve_type_exprs(ctx, node->ty_op);
      libcp_sema_resolve_type(ctx, node->ty_op);
      node->decl.var = resolving_body ? libcp_sema_new_lvar(ctx, "", node->ty_op) :
                                        libcp_sema_new_anon_gvar(ctx, node->ty_op);
      resolve_init_record(ctx, node->decl.decl_init);
      if (node->decl.decl_init) {
        LibcpType* new_ty;
        node->decl.init_resolved =
            libcp_sema_resolve_initializer(ctx, node->decl.decl_init, node->decl.var->ty, &new_ty);
        node->decl.var->ty   = new_ty;
        node->decl.decl_init = NULL;
      }
      return;
    case ND_STRING: {
      // 字面量在这里, 就在其源码位置, 变成对其匿名全局对象的引用, 使
      // globals 链表保持单遍解析器产生的声明顺序.
      LibcpObj* var  = libcp_sema_new_string_literal(ctx, node->tok->str, node->tok->ty);
      node->kind     = ND_VAR;
      node->decl.var = var;
      node->ty       = var->ty;
      return;
    }
    case ND_CASE:
      // case 标签代表的值: 解析器记录未求值的操作数, 因为表达式是否
      // 为常量不是语法问题. 它们保留完整取值, 由 codegen 按控制表达式的
      // 宽度收窄. 范围检查的锚点在 `:` 处.
      libcp_sema_resolve_node(ctx, node->case_.begin_expr);
      libcp_sema_resolve_node(ctx, node->case_.end_expr);
      if (node->case_.begin_expr) {
        long begin = libcp_sema_eval(ctx, node->case_.begin_expr);
        long end   = begin;

        if (node->case_.end_expr) {
          end = libcp_sema_eval(ctx, node->case_.end_expr);
          if (end < begin)
            libcp_error_tok(ctx, node->case_.colon_tok, "empty case range specified");
        }

        node->case_.begin      = begin;
        node->case_.end        = end;
        node->case_.begin_expr = NULL;
        node->case_.end_expr   = NULL;
      }
      libcp_sema_resolve_node(ctx, node->lhs);
      return;
    case ND_IDENT:
      // 绑定名字 (变量, 函数或枚举常量), 把节点改写成 codegen 理解的
      // 形态.
      libcp_sema_bind_ident(ctx, node);
      return;
    case ND_CAST:
      libcp_sema_resolve_type_exprs(ctx, node->ty_op);
      libcp_sema_resolve_type(ctx, node->ty_op);
      break;
    case ND_SIZEOF:
    case ND_ALIGNOF:
    case ND_REG_CLASS:
    case ND_GENERIC_ASSOC:
      if (node->ty_op) {
        libcp_sema_resolve_type_exprs(ctx, node->ty_op);
        libcp_sema_resolve_type(ctx, node->ty_op);
      }
      break;
    case ND_TYPES_COMPATIBLE:
      libcp_sema_resolve_type_exprs(ctx, node->ty_op);
      libcp_sema_resolve_type(ctx, node->ty_op);
      libcp_sema_resolve_type_exprs(ctx, node->value.ty_op2);
      libcp_sema_resolve_type(ctx, node->value.ty_op2);
      break;
    default: break;
  }

  resolve_children(ctx, node);
}

static void resolve_chain(LibcpContext* ctx, LibcpNode* node) {
  // 沿 next 链逐个解析节点.
  for (; node; node = node->next)
    libcp_sema_resolve_node(ctx, node);
}

// 声明记录所指的函数 (与先前的声明做检查), 然后解析其函数体: 先参数与
// 辅助变量, 再语句, 作用域栈由块结构给出. 变量链表在标注 pass 添加
// 临时变量之前捕获; libcp_sema_analyze_function 随后把这些临时变量拼接进来.
static void resolve_function(LibcpContext* ctx, LibcpNode* node) {
  LibcpType* ty = node->ty_op;
  libcp_sema_resolve_type_exprs(ctx, ty);
  libcp_sema_resolve_type(ctx, ty);

  LibcpObj* fn   = declare_function(ctx,
                                    libcp_get_ident(ctx, node->decl.name_tok),
                                    libcp_sema_named_type(ctx, ty, node->decl.name_tok),
                                    &node->decl.attr,
                                    node->tok,
                                    node->decl.body != NULL);
  node->decl.var = fn;

  if (!node->decl.body)
    return;

  fn->body = node->decl.body;

  // [GNU] 嵌套函数定义会从外层函数体的 resolve 过程中到达这里, 而
  // libcp_sema_begin_function 会从零开始局部变量链表 - 因此在外层函数
  // 上下文中保存并在之后恢复, 这里与标注 pass (libcp_sema_analyze_function) 都要做,
  // 后者会读取 sema_fn 来完成返回转换. 标志同样因为这一到达路径而保存.
  LibcpObj* save_locals = locals;
  LibcpObj* save_fn     = sema_fn;
  bool save_body        = resolving_body;

  sema_fn        = fn;
  resolving_body = true;

  enter_scope(ctx);
  libcp_sema_begin_function(ctx, fn, ty);
  libcp_sema_resolve_node(ctx, node->decl.body);
  libcp_sema_set_obj_locals(fn, locals);
  leave_scope(ctx);

  resolving_body = save_body;
  sema_fn        = save_fn;
  locals         = save_locals;
}

// 对已解析的函数体运行标注 pass 以及控制流遍历. 标注 pass 创建的临时
// 变量收集在一个新的变量链表上, 并拼接到 resolve pass 捕获的变量链表
// 之前, 使函数的栈帧完整, 且不污染其他函数的链表.
static void splice_locals(LibcpContext* ctx, LibcpObj* fn) {
  LibcpObj* pass2 = locals;
  if (pass2) {
    LibcpObj* tail = pass2;
    while (tail->next)
      tail = tail->next;
    tail->next = libcp_sema_obj_locals(fn);
    libcp_sema_set_obj_locals(fn, pass2);
  }
}

// 为一个函数收集的 goto 与标签值引用存放在 context 中 (PLAN L3.1b):
// 它们是 sema 到 codegen 的交接数据, 不是 LibcpObj 的第 3/4 层字段.
// 参数不命名为 `gotos`, 因为 sema.c 把该名字别名到了 context 槽位.
void libcp_sema_store_label_gotos(LibcpContext* ctx, LibcpObj* fn, LibcpNodeArray refs) {
  LibcpLabelGotoList* l = libcp_tu_calloc(ctx, 1, sizeof(LibcpLabelGotoList));
  l->fn                 = fn;
  l->refs               = refs;
  l->next               = ctx->label_gotos;
  ctx->label_gotos      = l;
}

LibcpNodeArray* libcp_sema_label_gotos(LibcpContext* ctx, LibcpObj* fn) {
  // 取回某个函数交给 codegen 的 goto 与标签值引用; 没有则返回 NULL.
  for (LibcpLabelGotoList* l = ctx->label_gotos; l; l = l->next)
    if (l->fn == fn)
      return &l->refs;
  return NULL;
}

// 公共的标签引用读取 (issue #18): 与 libcp_sema_label_gotos 是同一份
// 数据, 但只按 count / at 暴露, 不把内部的 LibcpNodeArray 交给消费者.
int libcp_label_ref_count(LibcpContext* ctx, LibcpObj* fn) {
  LibcpNodeArray* refs = libcp_sema_label_gotos(ctx, fn);
  return refs ? refs->len : 0;
}

LibcpNode* libcp_label_ref_at(LibcpContext* ctx, LibcpObj* fn, int index) {
  LibcpNodeArray* refs = libcp_sema_label_gotos(ctx, fn);
  if (!refs || index < 0 || index >= refs->len)
    return NULL;
  return refs->data[index];
}

void libcp_sema_analyze_function(LibcpContext* ctx, LibcpObj* fn) {
  // 返回转换会读取正在标注的函数, 而嵌套定义的分析会在其宿主函数内部
  // 运行, 因此上下文像局部变量链表一样被保存并恢复.
  //
  // 对已解析的函数体做标注与控制流检查, 然后交接标签引用并拼接局部
  // 变量.
  LibcpObj* save_fn = sema_fn;
  sema_fn           = fn;
  LibcpObj* save    = locals;
  locals            = NULL;
  libcp_node_annotate_type(ctx, fn->body);
  check_control_flow(ctx, fn->body);

  // 把收集到的 goto 与标签值引用交给 codegen 的 shaping pass, 由它
  // 与分配的标签配对. 位于语句树之外的标签值 (块作用域 static
  // 初始化器) 使这条链成为唯一能到达全部引用的链.
  libcp_sema_store_label_gotos(ctx, fn, gotos);
  gotos = labels = (LibcpNodeArray){};

  splice_locals(ctx, fn);
  locals  = save;
  sema_fn = save_fn;
}

// 按源码顺序对解析器的顶层声明记录链运行语义分析, 并返回给 codegen 的
// 全局对象链表. 函数记录先解析, 使后续记录能看到它的名字, 其函数体
// 紧接着标注并遍历 - 与解析器过去交错声明与分析时的顺序一致.
LibcpObj* libcp_sema(LibcpContext* ctx, LibcpNode* toplevel) {
  ENTER_RET(ctx, NULL);
  sema_init(ctx);
  libcp_sema_declare_builtin_functions(ctx);

  for (LibcpNode* n = toplevel; n; n = n->next) {
    switch (n->kind) {
      case ND_TYPEDEF:
      case ND_ENUM_CONST: libcp_sema_resolve_node(ctx, n); break;
      case ND_GVAR_DECL:
        libcp_sema_resolve_node(ctx, n);
        libcp_sema_serialize_gvar(ctx, n);
        break;
      case ND_FUNCDEF:
        resolve_function(ctx, n);
        if (n->decl.body)
          libcp_sema_analyze_function(ctx, n->decl.var);
        break;
      default: unreachable();
    }
  }

  // 把可达函数标记为存活, 并删除多余的暂定定义.
  finalize_globals(ctx);
  LEAVE(ctx);
  return globals;
}
