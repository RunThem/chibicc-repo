// 初始化器的解析: 把花括号记录与指示符链解析成初始化树, 求值指示符,
// 绑定成员名, 应用花括号省略, 并确定柔性数组大小. 对外口只有
// libcp_sema_resolve_initializer. 两 pass 设计的单一事实来源是
// docs/07-layer4-sema.md.

// 启用伞头的 sema 守卫宏区 (ctx 字段速记宏); 见 libcp.h 的
// LIBCP_SEMA_IMPL 分区说明.
#define LIBCP_SEMA_IMPL 1

#include "libcp.h"

static LibcpInitTree* new_resolved_init(LibcpContext* ctx, LibcpType* ty, bool is_flexible) {
  // 按目标类型构建初始化的槽位树: 数组与聚合递归展开, 柔性数组/柔性
  // 成员留下可扩展的叶子.
  LibcpInitTree* init = libcp_tu_calloc(ctx, 1, sizeof(LibcpInitTree));
  init->ty            = ty;

  if (ty->kind == TY_ARRAY) {
    if (is_flexible && ty->size < 0) {
      // 柔性数组还没有长度: 消费者按实际元素数扩展, 没有有效子节点.
      init->is_flexible = true;
      return init;
    }

    init->child_count = ty->array_len;
    init->children    = libcp_tu_calloc(ctx, ty->array_len, sizeof(LibcpInitTree*));
    for (int i = 0; i < ty->array_len; i++)
      init->children[i] = new_resolved_init(ctx, ty->base, false);
    return init;
  }

  if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
    // 统计 struct 成员个数, 用于分配子槽位数组.
    int len = 0;
    for (LibcpMember* mem = ty->members; mem; mem = mem->next)
      len++;

    init->child_count = len;
    init->children    = libcp_tu_calloc(ctx, len, sizeof(LibcpInitTree*));

    for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
      if (is_flexible && ty->is_flexible && !mem->next) {
        LibcpInitTree* child     = libcp_tu_calloc(ctx, 1, sizeof(LibcpInitTree));
        child->ty                = mem->ty;
        child->is_flexible       = true;
        child->child_count       = 0;
        init->children[mem->idx] = child;
      } else {
        init->children[mem->idx] = new_resolved_init(ctx, mem->ty, false);
      }
    }
    return init;
  }

  return init;
}

static LibcpType* copy_struct_type(LibcpContext* ctx, LibcpType* ty) {
  // 深拷贝聚合类型及其成员链表, 供柔性数组成员补全后产生新类型.
  ty = libcp_copy_type(ctx, ty);

  LibcpMember head = {};
  LibcpMember* cur = &head;
  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    LibcpMember* m = libcp_tu_calloc(ctx, 1, sizeof(LibcpMember));
    *m             = *mem;
    cur = cur->next = m;
  }

  ty->members = head.next;
  return ty;
}

// 求值记录下来的指示符索引表达式.
static int eval_desig_index(LibcpContext* ctx, LibcpNode* expr) {
  return libcp_sema_eval(ctx, expr);
}

// 求值数组指示符, 并针对被指示的数组做边界检查. 锚点与旧的解析期检查
// 一致: 起始上界在起始表达式之后的 token 处报告, 结束上界与空区间在
// `]` 处报告.
static void
    eval_array_desig(LibcpContext* ctx, LibcpInitDesig* d, LibcpType* ty, int* begin, int* end) {
  *begin = eval_desig_index(ctx, d->begin);
  if (*begin >= ty->array_len)
    libcp_error_tok(ctx, d->after_begin, "array designator index exceeds array bounds");

  if (d->end) {
    *end = eval_desig_index(ctx, d->end);
    if (*end >= ty->array_len)
      libcp_error_tok(ctx, d->rbracket, "array designator index exceeds array bounds");
    if (*end < *begin)
      libcp_error_tok(ctx, d->rbracket, "array designator range [%d, %d] is empty", *begin, *end);
  } else {
    *end = *begin;
  }
}

// 查找 `.name` 指示符所指的成员. 若名字位于匿名 struct 成员内部,
// 则返回那个 (无名的) 成员, 调用者会把指示符重新施加到它的子树上.
static LibcpMember* find_init_member(LibcpContext* ctx, LibcpType* ty, LibcpToken* name) {
  for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
    // 匿名 struct 或 union 成员
    if ((mem->ty->kind == TY_STRUCT || mem->ty->kind == TY_UNION) && !mem->name) {
      if (libcp_sema_get_struct_member(mem->ty, name))
        return mem;
      continue;
    }

    // 无名成员 (例如匿名零宽位域) 参与布局, 但永远不能被指示.
    if (!mem->name)
      continue;

    // 普通 struct 成员
    if (mem->name->len == name->len && !strncmp(mem->name->loc, name->loc, name->len))
      return mem;
  }

  libcp_error_tok(ctx, name, "struct has no such member");
}

// 把记录下来的字符串字面量变成引用其匿名全局对象的表达式节点, 这正是
// 过去非数组目标的字符串初始化器解析出的形态.
static LibcpNode* materialize_str(LibcpContext* ctx, LibcpInitializer* rec) {
  LibcpNode* node = libcp_node_new(ctx, ND_STRING, rec->str_tok);
  libcp_node_annotate_type(ctx, node);
  return node;
}

// 把字符串字面量展开为字符数组的各个元素, 每个元素一个字符 (按元素
// 宽度读取).
static void resolve_string(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitTree* init) {
  LibcpToken* tok = rec->str_tok;
  int len         = MIN(init->ty->array_len, tok->ty->array_len);

  switch (init->ty->base->size) {
    case 1: {
      char* str = tok->str;
      for (int i = 0; i < len; i++)
        init->children[i]->expr = libcp_node_num(ctx, str[i], tok);
      break;
    }
    case 2: {
      uint16_t* str = (uint16_t*)tok->str;
      for (int i = 0; i < len; i++)
        init->children[i]->expr = libcp_node_num(ctx, str[i], tok);
      break;
    }
    case 4: {
      uint32_t* str = (uint32_t*)tok->str;
      for (int i = 0; i < len; i++)
        init->children[i]->expr = libcp_node_num(ctx, str[i], tok);
      break;
    }
    default: unreachable();
  }
}

static void resolve_value(LibcpContext* ctx,
                          LibcpInitializer* rec,
                          LibcpInitTree* init,
                          LibcpInitItem** cursor);
static void resolve_desig(LibcpContext* ctx,
                          LibcpInitTree* init,
                          LibcpInitDesig* d,
                          LibcpInitializer* rec,
                          LibcpInitItem** cursor);
static void resolve_array1(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitTree* init);
static void
    resolve_array_cont(LibcpContext* ctx, LibcpInitTree* init, int i, LibcpInitItem** cursor);
static void resolve_struct1(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitTree* init);
static void resolve_struct_cont(LibcpContext* ctx,
                                LibcpInitTree* init,
                                LibcpMember* mem,
                                LibcpInitItem** cursor);
static void resolve_struct_first(LibcpContext* ctx,
                                 LibcpInitTree* init,
                                 LibcpMember* mem,
                                 LibcpInitializer* rec,
                                 LibcpInitItem** cursor);
static void resolve_union(LibcpContext* ctx,
                          LibcpInitializer* rec,
                          LibcpInitTree* init,
                          LibcpInitItem** cursor);
static int count_flex_list(LibcpContext* ctx, LibcpInitItem* items, LibcpType* ty);
static int
    count_flex(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitItem** cursor, LibcpType* ty);

// 消费一个花括号列表项: 施加其指示符链 (若有) 并解析其值. *cursor 越过
// 该项以及该值通过花括号省略消费掉的兄弟项.
static void resolve_item(LibcpContext* ctx, LibcpInitItem** cursor, LibcpInitTree* init) {
  LibcpInitItem* it = *cursor;
  *cursor           = it->next;
  resolve_desig(ctx, init, it->desigs, it->init, cursor);
}

// 对已解析的节点施加指示符链, 再处理其值. 这是旧 designation() 的记录
// 驱动形式: `[n]` 在数组内移动, `.name` 在 struct 或 union 内移动,
// 处理完一个 struct 成员后, 后续兄弟项接着下一个成员继续.
static void resolve_desig(LibcpContext* ctx,
                          LibcpInitTree* init,
                          LibcpInitDesig* d,
                          LibcpInitializer* rec,
                          LibcpInitItem** cursor) {
  if (!d) {
    resolve_value(ctx, rec, init, cursor);
    return;
  }

  if (!d->name) {
    if (init->ty->kind != TY_ARRAY)
      libcp_error_tok(ctx, d->tok, "array index in non-array initializer");

    int begin, end;
    eval_array_desig(ctx, d, init->ty, &begin, &end);

    for (int j = begin; j <= end; j++)
      resolve_desig(ctx, init->children[j], d->next, rec, cursor);
    resolve_array_cont(ctx, init, begin + 1, cursor);
    return;
  }

  if (init->ty->kind == TY_STRUCT) {
    LibcpMember* mem = find_init_member(ctx, init->ty, d->name);
    if (!mem->name) {
      // 匿名 struct 成员: 把指示符重新施加到它的子树上.
      resolve_desig(ctx, init->children[mem->idx], d, rec, cursor);
      return;
    }
    resolve_desig(ctx, init->children[mem->idx], d->next, rec, cursor);
    init->expr = NULL;
    resolve_struct_cont(ctx, init, mem->next, cursor);
    return;
  }

  if (init->ty->kind == TY_UNION) {
    LibcpMember* mem = find_init_member(ctx, init->ty, d->name);
    init->mem        = mem;
    if (!mem->name) {
      resolve_desig(ctx, init->children[mem->idx], d, rec, cursor);
      return;
    }
    resolve_desig(ctx, init->children[mem->idx], d->next, rec, cursor);
    return;
  }

  libcp_error_tok(ctx, d->tok, "field name not in struct or union initializer");
}

// 用兄弟项填充数组元素 (花括号省略的延续, 或指示符之后的延续), 遇到
// 带指示符的项或项耗尽时停止.
static void
    resolve_array_cont(LibcpContext* ctx, LibcpInitTree* init, int i, LibcpInitItem** cursor) {
  for (; i < init->ty->array_len && *cursor && !(*cursor)->desigs; i++)
    resolve_item(ctx, cursor, init->children[i]);
}

// 解析带花括号的数组初始化器, 包括带指示符的项. 超出数组末尾的元素
// 没有目标; 每一个都会被诊断并丢弃 (C11 6.7.9 限制多余项).
static void resolve_array1(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitTree* init) {
  int i                 = 0;
  LibcpInitItem* cursor = rec->items;

  while (cursor) {
    LibcpInitItem* it = cursor;

    if (it->desigs && !it->desigs->name) {
      int begin, end;
      eval_array_desig(ctx, it->desigs, init->ty, &begin, &end);
      cursor = it->next;
      for (int j = begin; j <= end; j++)
        resolve_desig(ctx, init->children[j], it->desigs->next, it->init, &cursor);
      i = end + 1;
      continue;
    }

    if (i < init->ty->array_len) {
      resolve_item(ctx, &cursor, init->children[i]);
    } else {
      libcp_warn_tok(ctx, it->init->tok, "excess elements in array initializer");
      cursor = it->next;
    }
    i++;
  }
}

// 用兄弟项填充 struct 成员, 遇到带指示符的项或项耗尽时停止.
static void resolve_struct_cont(LibcpContext* ctx,
                                LibcpInitTree* init,
                                LibcpMember* mem,
                                LibcpInitItem** cursor) {
  for (; mem && *cursor && !(*cursor)->desigs; mem = mem->next)
    resolve_item(ctx, cursor, init->children[mem->idx]);
}

// struct 的花括号省略入口: 用来 "初始化" struct 的表达式成为第一个
// 成员的初始化器, 兄弟项接着后续成员继续.
static void resolve_struct_first(LibcpContext* ctx,
                                 LibcpInitTree* init,
                                 LibcpMember* mem,
                                 LibcpInitializer* rec,
                                 LibcpInitItem** cursor) {
  if (mem) {
    resolve_value(ctx, rec, init->children[mem->idx], cursor);
    mem = mem->next;
  }
  resolve_struct_cont(ctx, init, mem, cursor);
}

// 解析带花括号的 struct 初始化器.
static void resolve_struct1(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitTree* init) {
  LibcpMember* mem      = init->ty->members;
  LibcpInitItem* cursor = rec->items;

  while (cursor) {
    LibcpInitItem* it = cursor;

    if (it->desigs && it->desigs->name) {
      LibcpMember* m = find_init_member(ctx, init->ty, it->desigs->name);
      cursor         = it->next;
      if (m->name)
        resolve_desig(ctx, init->children[m->idx], it->desigs->next, it->init, &cursor);
      else
        resolve_desig(ctx, init->children[m->idx], it->desigs, it->init, &cursor);
      mem = m->next;
      continue;
    }

    if (mem) {
      resolve_item(ctx, &cursor, init->children[mem->idx]);
      mem = mem->next;
    } else {
      cursor = it->next;
    }
  }
}

// 解析 union 初始化器. 与 struct 不同, union 初始化器只接受一个
// 初始化器, 默认初始化第一个 union 成员. 可以用指示符初始化另一个
// 成员.
static void resolve_union(LibcpContext* ctx,
                          LibcpInitializer* rec,
                          LibcpInitTree* init,
                          LibcpInitItem** cursor) {
  if (rec->kind == INIT_LIST) {
    LibcpInitItem* it = rec->items;

    if (it && it->desigs && it->desigs->name) {
      LibcpMember* mem    = find_init_member(ctx, init->ty, it->desigs->name);
      init->mem           = mem;
      LibcpInitItem* next = it->next;
      if (mem->name)
        resolve_desig(ctx, init->children[mem->idx], it->desigs->next, it->init, &next);
      else
        resolve_desig(ctx, init->children[mem->idx], it->desigs, it->init, &next);
      if (next)
        libcp_error_tok(ctx, next->comma_tok, "expected '}'");
      return;
    }

    init->mem = init->ty->members;
    if (!it) {
      // 旧解析器在这里根据右花括号分派; 只有首成员为数组的情况下
      // `{}` 才不会报错.
      if (init->ty->members->ty->kind != TY_ARRAY)
        libcp_error_tok(ctx, rec->tok->next, "expected an expression");
      return;
    }

    LibcpInitItem* next = it->next;
    resolve_desig(ctx, init->children[0], it->desigs, it->init, &next);
    if (next)
      libcp_error_tok(ctx, next->desigs ? next->desigs->tok : next->init->tok, "expected '}'");
    return;
  }

  init->mem = init->ty->members;
  resolve_value(ctx, rec, init->children[0], cursor);
}

// 统计柔性数组初始化器将有多少个元素, 以便在构建树之前补全数组类型.
// 各项针对一棵一次性的树解析, 与旧解析器的计数 pass 完全一致;
// 这里不检查指示符边界 (构建 pass 会针对补全后的长度检查).
static int count_flex_list(LibcpContext* ctx, LibcpInitItem* items, LibcpType* ty) {
  LibcpInitTree* dummy = new_resolved_init(ctx, ty->base, true);
  int i = 0, max = 0;
  LibcpInitItem* cursor = items;

  while (cursor) {
    LibcpInitItem* it = cursor;
    if (it->desigs && !it->desigs->name) {
      i = eval_desig_index(ctx, it->desigs->begin);
      if (it->desigs->end)
        i = eval_desig_index(ctx, it->desigs->end);
      cursor = it->next;
      resolve_desig(ctx, dummy, it->desigs->next, it->init, &cursor);
    } else {
      resolve_item(ctx, &cursor, dummy);
    }
    i++;
    max = MAX(max, i);
  }
  return max;
}

// count_flex_list 的花括号省略形式: 第一个值就是记录本身, 兄弟项在其后.
static int
    count_flex(LibcpContext* ctx, LibcpInitializer* rec, LibcpInitItem** cursor, LibcpType* ty) {
  LibcpInitTree* dummy = new_resolved_init(ctx, ty->base, true);
  int i = 0, max = 0;

  resolve_value(ctx, rec, dummy, cursor);
  i++;
  max = MAX(max, i);

  while (*cursor) {
    LibcpInitItem* it = *cursor;
    if (it->desigs && !it->desigs->name) {
      i = eval_desig_index(ctx, it->desigs->begin);
      if (it->desigs->end)
        i = eval_desig_index(ctx, it->desigs->end);
      *cursor = it->next;
      resolve_desig(ctx, dummy, it->desigs->next, it->init, cursor);
    } else {
      resolve_item(ctx, cursor, dummy);
    }
    i++;
    max = MAX(max, i);
  }
  return max;
}

// 针对目标槽位解析一条初始化器记录.
static void resolve_value(LibcpContext* ctx,
                          LibcpInitializer* rec,
                          LibcpInitTree* init,
                          LibcpInitItem** cursor) {
  LibcpType* ty = init->ty;

  // 本槽位的锚点 token 来自解析它的记录; 没有记录的零值骨架保持 NULL.
  init->tok = rec->tok;

  if (ty->kind == TY_ARRAY && rec->kind == INIT_STR) {
    if (init->is_flexible) {
      *init     = *new_resolved_init(ctx,
                                     libcp_array_of(ctx, ty->base, rec->str_tok->ty->array_len),
                                     false);
      init->tok = rec->tok;
    }
    resolve_string(ctx, rec, init);
    return;
  }

  if (ty->kind == TY_ARRAY) {
    if (init->is_flexible) {
      // 计数 pass 遍历兄弟项但不消费它们; 下面的构建 pass 才真正解析.
      LibcpInitItem* save = *cursor;
      int len             = (rec->kind == INIT_LIST) ? count_flex_list(ctx, rec->items, ty) :
                                                       count_flex(ctx, rec, cursor, ty);
      *cursor             = save;
      *init               = *new_resolved_init(ctx, libcp_array_of(ctx, ty->base, len), false);
      init->tok           = rec->tok;
    }

    if (rec->kind == INIT_LIST) {
      resolve_array1(ctx, rec, init);
    } else {
      resolve_value(ctx, rec, init->children[0], cursor);
      resolve_array_cont(ctx, init, 1, cursor);
    }
    return;
  }

  if (ty->kind == TY_STRUCT) {
    if (rec->kind == INIT_LIST) {
      resolve_struct1(ctx, rec, init);
      return;
    }

    // struct 可以用另一个 struct 初始化, 例如 `struct T x = y;`,
    // 其中 y 是 `struct T` 类型的变量. 先处理这种情况.
    LibcpNode* expr = (rec->kind == INIT_STR) ? materialize_str(ctx, rec) : rec->expr;
    libcp_node_annotate_type(ctx, expr);
    if (expr->ty->kind == TY_STRUCT) {
      init->expr = expr;
      return;
    }

    resolve_struct_first(ctx, init, ty->members, rec, cursor);
    return;
  }

  if (ty->kind == TY_UNION) {
    resolve_union(ctx, rec, init, cursor);
    return;
  }

  if (rec->kind == INIT_LIST) {
    // 标量变量的初始化器可以用花括号包围, 例如 `int x = {3};`.
    // 处理这种情况: 恰好一个元素, 不带指示符.
    LibcpInitItem* it = rec->items;
    if (!it)
      libcp_error_tok(ctx, rec->tok->next, "expected an expression");
    if (it->desigs)
      libcp_error_tok(ctx, it->desigs->tok, "expected an expression");
    LibcpInitItem* next = it->next;
    resolve_value(ctx, it->init, init, &next);
    if (next)
      libcp_error_tok(ctx, next->comma_tok, "expected '}'");
    return;
  }

  init->expr = (rec->kind == INIT_STR) ? materialize_str(ctx, rec) : rec->expr;
}

// 针对声明类型解析忠实初始化器记录: 求值指示符, 绑定成员名, 应用
// 花括号省略, 确定柔性数组大小, 补全柔性 struct/union 成员. *new_ty
// 接收补全后的类型 (对于柔性数组与柔性成员, 它可能与 ty 不同).
LibcpInitTree* libcp_sema_resolve_initializer(LibcpContext* ctx,
                                              LibcpInitializer* rec,
                                              LibcpType* ty,
                                              LibcpType** new_ty) {
  LibcpInitItem* cursor = NULL;
  LibcpInitTree* init   = new_resolved_init(ctx, ty, true);
  resolve_value(ctx, rec, init, &cursor);

  if ((ty->kind == TY_STRUCT || ty->kind == TY_UNION) && ty->is_flexible) {
    LibcpMember* last = ty->members;
    while (last->next)
      last = last->next;

    // 只有柔性成员确实被初始化时, 它的子槽才不再是 is_flexible 骨架.
    // 骨架的 ty 只是"按实际大小处理"的占位 (仍可能是不完整数组), 用它
    // 改写声明类型会连大小一起改写; 未初始化时保持原类型与原大小.
    if (!init->children[last->idx]->is_flexible) {
      ty = copy_struct_type(ctx, ty);

      LibcpMember* mem = ty->members;
      while (mem->next)
        mem = mem->next;
      mem->ty = init->children[mem->idx]->ty;
      ty->size += mem->ty->size;
    }

    *new_ty = ty;
    return init;
  }

  *new_ty = init->ty;
  return init;
}
