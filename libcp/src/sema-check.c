// 第 4 层 sema 的控制流检查: 独立的一趟遍历, 检查游离的 break/continue/
// case/default 与未声明的标签. 只被 resolve pass 的 analyze_function 调用,
// 是卫星 TU (允许出边为空, 见 test/sema-boundary.sh).

#define LIBCP_SEMA_IMPL
#include "libcp.h"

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

void libcp_sema_check_control_flow(LibcpContext* ctx, LibcpNode* body) {
  check_chain(ctx, body);
  check_labels(ctx);
}
