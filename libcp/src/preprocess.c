// 本文件实现 C 预处理器 (第 1 层: 预处理): 输入一个 token 列表, 输出
// 一个新的 token 列表. 内容包括宏定义与宏展开 (hideset 与 provenance
// 记录), #include 与 include guard, 条件编译, 行标记, 内建宏与预定义宏.
//
// 预处理语言的设计保证即使存在递归宏也一定会终止. 通俗地说, 每个 token
// 上的宏只应用一次: 若宏 token T 出现在 T 直接或间接展开的结果里, T 就
// 不再继续展开. 例如 T 定义为 U, U 又定义为 T, 则 T 展开为 U 再展开为
// T, 宏展开到此为止.
//
// 为实现上述行为, 每个 token 携带一个宏名集合, 记录它经由哪些宏展开而
// 来, 这个集合称为 "hideset". LibcpHideset 初始为空, 每展开一个宏就把
// 该宏名加入结果 token 的 hideset.
//
// 上述宏展开算法在 Dave Prossor 编写的文档
// (https://github.com/rui314/chibicc/wiki/cpp.algo.pdf) 中有解释,
// 标准的措辞即以它为基础.

#include "libcp.h"

typedef struct libcp_macro_param LibcpMacroParam;
struct libcp_macro_param {
  LibcpMacroParam* next;
  char* name;
};

typedef struct libcp_macro_arg LibcpMacroArg;
struct libcp_macro_arg {
  LibcpMacroArg* next;
  char* name;
  bool is_va_args;
  int index;  // 在实际实参列表中的位置, 下标从 0 开始
  LibcpToken* tok;
};

typedef LibcpToken* LibcpMacroHandlerFn(LibcpContext* ctx, LibcpToken*);

typedef struct libcp_macro LibcpMacro;
struct libcp_macro {
  char* name;
  bool is_objlike;  // 对象式宏还是函数式宏, 前者不带形参
  LibcpMacroParam* params;
  char* va_args_name;
  LibcpToken* body;
  LibcpToken* def;  // #define 处的名字 token; 由 -D 和内建宏创建的宏为 NULL
  LibcpMacroHandlerFn* handler;
};

// provenance 记录: 每次展开生成一个 LibcpMacroExpansion,
// 只建一次, 由该次展开产出的所有 token 只读共享; 每个 token 的每一层
// provenance 是一个 LibcpMacroProv, 前插构造, 因此链从头读起是最内层优先.
// 两者都是 per-TU 对象, 生命周期与 token 相同. 类型是私有的; libcp.h 只
// 对外暴露访问器.
struct libcp_macro_expansion {
  LibcpToken* name;     // 调用点处宏名字的 token
  LibcpToken* rparen;   // 函数式调用结尾的 ')'; 其他情况为 NULL
  LibcpMacro* macro;    // 展开时生效的那条宏定义
  LibcpMacroArg* args;  // 实际实参; 对象式宏与内建宏为 NULL
  int arg_count;
  bool is_builtin;  // 由处理器产生 (__LINE__ 一类动态宏)
};

struct libcp_macro_prov {
  LibcpMacroExpansion* exp;
  int arg_index;         // -1 表示宏体; >= 0 表示实参下标
  LibcpMacroProv* next;  // 本次调用自身所处的上下文链
};

// `#if` 可以嵌套, 因此用一个栈管理嵌套的条件编译块.
struct libcp_cond_incl {
  LibcpCondIncl* next;
  enum {
    IN_THEN,
    IN_ELIF,
    IN_ELSE
  } ctx;
  LibcpToken* tok;
  bool included;
};

struct libcp_hideset {
  LibcpHideset* next;
  char* name;
};

// 宏表, 条件编译栈和 pragma once 集合都放在 LibcpContext 里 (PLAN L2.3).
// 预处理器与其他阶段一样, 通过当前 context 读取它们.
//
// 下面三个宏只是给 context 字段起短名, 使用前提是当前函数有 ctx 形参.
#define macros      (ctx->macros)
#define cond_incl   (ctx->cond_incl)
#define pragma_once (ctx->pragma_once)

static LibcpToken* preprocess2(LibcpContext* ctx, LibcpToken* tok);
static LibcpMacro* find_macro(LibcpContext* ctx, LibcpToken* tok);

static bool is_hash(LibcpToken* tok) {
  return tok->at_bol && libcp_equal(tok, "#");
}

// 某些指令 (如 #include) 允许行尾有多余 token; 本函数对它们给出
// "extra token" 警告.
static LibcpToken* skip_line(LibcpContext* ctx, LibcpToken* tok) {
  if (tok->at_bol)
    return tok;
  libcp_warn_tok(ctx, tok, "extra token");
  while (tok->at_bol)
    tok = tok->next;
  return tok;
}

// 复制 token 结构体本身, 并断开 next, 得到可单独挂到新链上的副本.
static LibcpToken* copy_token(LibcpContext* ctx, LibcpToken* tok) {
  LibcpToken* t = libcp_tu_calloc(ctx, 1, sizeof(LibcpToken));
  *t            = *tok;
  t->next       = NULL;
  return t;
}

static LibcpToken* new_eof(LibcpContext* ctx, LibcpToken* tok) {
  LibcpToken* t = copy_token(ctx, tok);
  t->kind       = TK_EOF;
  t->len        = 0;
  t->prov       = NULL;
  return t;
}

// 前插一层 provenance. 尾部是本次调用自身文本已经携带的链, 所以链只靠
// 前插构造, 共享的尾部从不会被改写.
static LibcpMacroProv*
    new_prov(LibcpContext* ctx, LibcpMacroExpansion* exp, int arg_index, LibcpMacroProv* next) {
  LibcpMacroProv* p = libcp_tu_calloc(ctx, 1, sizeof(LibcpMacroProv));
  p->exp            = exp;
  p->arg_index      = arg_index;
  p->next           = next;
  return p;
}

// 构建一次展开的记录. 返回后即为不可变, 该次展开产出的每个 token 都
// 共享它.
static LibcpMacroExpansion* new_expansion(LibcpContext* ctx,
                                          LibcpToken* name,
                                          LibcpToken* rparen,
                                          LibcpMacro* macro,
                                          LibcpMacroArg* args,
                                          int arg_count,
                                          bool is_builtin) {
  LibcpMacroExpansion* e = libcp_tu_calloc(ctx, 1, sizeof(LibcpMacroExpansion));
  e->name                = name;
  e->rparen              = rparen;
  e->macro               = macro;
  e->args                = args;
  e->arg_count           = arg_count;
  e->is_builtin          = is_builtin;
  return e;
}

static int count_macro_args(LibcpMacroArg* args) {
  int n = 0;
  for (; args; args = args->next)
    n++;
  return n;
}

static LibcpHideset* new_hideset(LibcpContext* ctx, char* name) {
  LibcpHideset* hs = libcp_tu_calloc(ctx, 1, sizeof(LibcpHideset));
  hs->name         = name;
  return hs;
}

// 把 hs1 的节点复制后接到 hs2 之前; hs2 被共享, 不做复制.
static LibcpHideset* hideset_union(LibcpContext* ctx, LibcpHideset* hs1, LibcpHideset* hs2) {
  LibcpHideset head = {};
  LibcpHideset* cur = &head;

  for (; hs1; hs1 = hs1->next)
    cur = cur->next = new_hideset(ctx, hs1->name);
  cur->next = hs2;
  return head.next;
}

static bool hideset_contains(LibcpHideset* hs, char* s, int len) {
  for (; hs; hs = hs->next)
    if (strlen(hs->name) == len && !strncmp(hs->name, s, len))
      return true;
  return false;
}

// 只保留同时出现在两个集合里的宏名; 函数式宏调用用它合并宏名 token 与
// 右括号 token 的 hideset.
static LibcpHideset* hideset_intersection(LibcpContext* ctx, LibcpHideset* hs1, LibcpHideset* hs2) {
  LibcpHideset head = {};
  LibcpHideset* cur = &head;

  for (; hs1; hs1 = hs1->next)
    if (hideset_contains(hs2, hs1->name, strlen(hs1->name)))
      cur = cur->next = new_hideset(ctx, hs1->name);
  return head.next;
}

// 复制整条 token 链, 把 hs 并入每个 token 已有的 hideset.
static LibcpToken* add_hideset(LibcpContext* ctx, LibcpToken* tok, LibcpHideset* hs) {
  LibcpToken head = {};
  LibcpToken* cur = &head;

  for (; tok; tok = tok->next) {
    LibcpToken* t = copy_token(ctx, tok);
    t->hideset    = hideset_union(ctx, t->hideset, hs);
    cur = cur->next = t;
  }
  return head.next;
}

// 把 tok2 接到 tok1 末尾并返回新链的头; tok1 逐个复制, 原链不被改写.
static LibcpToken* append(LibcpContext* ctx, LibcpToken* tok1, LibcpToken* tok2) {
  if (tok1->kind == TK_EOF)
    return tok2;

  LibcpToken head = {};
  LibcpToken* cur = &head;

  for (; tok1->kind != TK_EOF; tok1 = tok1->next)
    cur = cur->next = copy_token(ctx, tok1);
  cur->next = tok2;
  return head.next;
}

// 递归跳过嵌套的 #if / #ifdef / #ifndef 块, 返回匹配的 #endif 之后.
static LibcpToken* skip_cond_incl2(LibcpToken* tok) {
  while (tok->kind != TK_EOF) {
    if (is_hash(tok) && (libcp_equal(tok->next, "if") || libcp_equal(tok->next, "ifdef") ||
                         libcp_equal(tok->next, "ifndef"))) {
      tok = skip_cond_incl2(tok->next->next);
      continue;
    }
    if (is_hash(tok) && libcp_equal(tok->next, "endif"))
      return tok->next->next;
    tok = tok->next;
  }
  return tok;
}

// 跳到下一个 `#else`, `#elif` 或 `#endif`; 中间的嵌套 `#if` 块整体跳过.
static LibcpToken* skip_cond_incl(LibcpToken* tok) {
  while (tok->kind != TK_EOF) {
    if (is_hash(tok) && (libcp_equal(tok->next, "if") || libcp_equal(tok->next, "ifdef") ||
                         libcp_equal(tok->next, "ifndef"))) {
      tok = skip_cond_incl2(tok->next->next);
      continue;
    }

    if (is_hash(tok) && (libcp_equal(tok->next, "elif") || libcp_equal(tok->next, "else") ||
                         libcp_equal(tok->next, "endif")))
      break;
    tok = tok->next;
  }
  return tok;
}

// 给字符串加双引号 (转义其中的反斜杠与双引号), 返回 per-TU 分配中的新串.
static char* quote_string(LibcpContext* ctx, char* str) {
  int bufsize = 3;
  for (int i = 0; str[i]; i++) {
    if (str[i] == '\\' || str[i] == '"')
      bufsize++;
    bufsize++;
  }

  char* buf = libcp_tu_calloc(ctx, 1, bufsize);
  char* p   = buf;
  *p++      = '"';
  for (int i = 0; str[i]; i++) {
    if (str[i] == '\\' || str[i] == '"')
      *p++ = '\\';
    *p++ = str[i];
  }
  *p++ = '"';
  *p++ = '\0';
  return buf;
}

// libcp_tokenize() 结束后 current_file 会指向被切词的文件; 这里恢复调用者
// 的文件, 使 libcp_error_at 的隐式 current_file 仍与传入的 loc 匹配.
static LibcpToken* tokenize_nested(LibcpContext* ctx, LibcpFile* file) {
  LibcpFile* save   = ctx->current_file;
  LibcpToken* tok   = libcp_tokenize(ctx, file);
  ctx->current_file = save;
  return tok;
}

// 同上, 但按路径打开文件并切词; #include 打开的嵌套文件走这里.
static LibcpToken* tokenize_file_nested(LibcpContext* ctx, char* path) {
  LibcpFile* save   = ctx->current_file;
  LibcpToken* tok   = libcp_tokenize_file_impl(ctx, path);
  ctx->current_file = save;
  return tok;
}

// 把字符串内容做成一个字符串字面量 token, 位置信息取自模板 token.
static LibcpToken* new_str_token(LibcpContext* ctx, char* str, const LibcpToken* tmpl) {
  char* buf = quote_string(ctx, str);
  return tokenize_nested(ctx, libcp_new_file(ctx, tmpl->file->name, tmpl->file->file_no, buf));
}

// 复制到下一个换行为止的所有 token, 末尾补一个 EOF 后返回; 用于给 `#if`
// 的参数构造一份独立的 token 列表.
static LibcpToken* copy_line(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  LibcpToken head = {};
  LibcpToken* cur = &head;

  for (; !tok->at_bol; tok = tok->next)
    cur = cur->next = copy_token(ctx, tok);

  cur->next = new_eof(ctx, tok);
  *rest     = tok;
  return head.next;
}

// 把整数格式化成文本再切词, 得到一个带位置信息的数值 token.
static LibcpToken* new_num_token(LibcpContext* ctx, int val, const LibcpToken* tmpl) {
  char* buf = libcp_format(ctx, "%d\n", val);
  return tokenize_nested(ctx, libcp_new_file(ctx, tmpl->file->name, tmpl->file->file_no, buf));
}

#ifdef LIBCP_TEST_BUILTINS
// B8 回归钩子: 一个产出两个 token 的内建宏; 只有 test/library.sh 的
// ASan 轮构建它 (需定义 LIBCP_TEST_BUILTINS).
static LibcpToken* multi_macro(LibcpContext* ctx, LibcpToken* tmpl) {
  LibcpToken* t1 = new_num_token(ctx, 1, tmpl);
  LibcpToken* t2 = new_num_token(ctx, 2, tmpl);
  t1->next       = t2;
  return t1;
}
#endif

// 读取 #if 的整行 token, 并把 defined 运算符就地替换成 1 / 0.
static LibcpToken* read_const_expr(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  tok = copy_line(ctx, rest, tok);

  LibcpToken head = {};
  LibcpToken* cur = &head;

  while (tok->kind != TK_EOF) {
    // "defined(foo)" 或 "defined foo" 在宏 "foo" 已定义时变成 "1",
    // 否则变成 "0".
    if (libcp_equal(tok, "defined")) {
      LibcpToken* start = tok;
      bool has_paren    = libcp_consume(&tok, tok->next, "(");

      if (tok->kind != TK_IDENT)
        libcp_error_tok(ctx, start, "macro name must be an identifier");
      LibcpMacro* m = find_macro(ctx, tok);
      tok           = tok->next;

      if (has_paren)
        tok = libcp_skip(ctx, tok, ")");

      cur = cur->next = new_num_token(ctx, m ? 1 : 0, start);
      continue;
    }

    cur = cur->next = tok;
    tok             = tok->next;
  }

  cur->next = tok;
  return head.next;
}

// 读取并求值一个常量表达式 (#if / #elif 的条件), 返回其整数值.
static long eval_const_expr(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  LibcpToken* start = tok;
  LibcpToken* expr  = read_const_expr(ctx, rest, tok->next);
  expr              = preprocess2(ctx, expr);

  if (expr->kind == TK_EOF)
    libcp_error_tok(ctx, start, "no expression");

  // [https://www.sigbus.info/n1570#6.10.1p4] 标准要求在求值常量表达式
  // 之前, 把剩余的非宏标识符替换为 "0". 例如 foo 未定义时, `#if foo`
  // 等价于 `#if 0`.
  for (LibcpToken* t = expr; t->kind != TK_EOF; t = t->next) {
    if (t->kind == TK_IDENT) {
      LibcpToken* next = t->next;
      *t               = *new_num_token(ctx, 0, t);
      t->next          = next;
    }
  }

  // 把预处理数字转换为普通数值 token.
  libcp_convert_pp_tokens(ctx, expr);

  LibcpToken* rest2;
  long val = libcp_const_expr(ctx, &rest2, expr);
  if (rest2->kind != TK_EOF)
    libcp_error_tok(ctx, rest2, "extra token");
  return val;
}

// 压入一个条件编译栈帧, 初始状态为 IN_THEN.
static LibcpCondIncl* push_cond_incl(LibcpContext* ctx, LibcpToken* tok, bool included) {
  LibcpCondIncl* ci = libcp_tu_calloc(ctx, 1, sizeof(LibcpCondIncl));
  ci->next          = cond_incl;
  ci->ctx           = IN_THEN;
  ci->tok           = tok;
  ci->included      = included;
  cond_incl         = ci;
  return ci;
}

// 只有标识符才可能是宏; 以 token 的拼写 (loc, len) 查表, 不要求 NUL 结尾.
static LibcpMacro* find_macro(LibcpContext* ctx, LibcpToken* tok) {
  if (tok->kind != TK_IDENT)
    return NULL;
  return libcp_hashmap_get2(ctx, &macros, tok->loc, tok->len);
}

// 新建宏记录并登记进宏表; 同名旧宏被覆盖.
static LibcpMacro* add_macro(LibcpContext* ctx, char* name, bool is_objlike, LibcpToken* body) {
  LibcpMacro* m = libcp_tu_calloc(ctx, 1, sizeof(LibcpMacro));
  m->name       = name;
  m->is_objlike = is_objlike;
  m->body       = body;
  libcp_hashmap_put(ctx, &macros, name, m);
  return m;
}

// 读函数式宏的形参表; 处理 `...` 与 GNU 具名可变参数 (name...).
static LibcpMacroParam*
    read_macro_params(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok, char** va_args_name) {
  LibcpMacroParam head = {};
  LibcpMacroParam* cur = &head;

  while (!libcp_equal(tok, ")")) {
    if (cur != &head)
      tok = libcp_skip(ctx, tok, ",");

    if (libcp_equal(tok, "...")) {
      *va_args_name = "__VA_ARGS__";
      *rest         = libcp_skip(ctx, tok->next, ")");
      return head.next;
    }

    if (tok->kind != TK_IDENT)
      libcp_error_tok(ctx, tok, "expected an identifier");

    if (libcp_equal(tok->next, "...")) {
      *va_args_name = libcp_tu_strndup(ctx, tok->loc, tok->len);
      *rest         = libcp_skip(ctx, tok->next->next, ")");
      return head.next;
    }

    LibcpMacroParam* m = libcp_tu_calloc(ctx, 1, sizeof(LibcpMacroParam));
    m->name            = libcp_tu_strndup(ctx, tok->loc, tok->len);
    cur = cur->next = m;
    tok             = tok->next;
  }

  *rest = tok->next;
  return head.next;
}

// 处理 #define: 名字后紧跟 `(` (中间没有空格) 才是函数式宏.
static void read_macro_definition(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  if (tok->kind != TK_IDENT)
    libcp_error_tok(ctx, tok, "macro name must be an identifier");
  LibcpToken* name_tok = tok;
  char* name           = libcp_tu_strndup(ctx, tok->loc, tok->len);
  tok                  = tok->next;

  if (!tok->has_space && libcp_equal(tok, "(")) {
    // 函数式宏: 读形参表, 宏体是右括号之后到行尾的 token.
    char* va_args_name      = NULL;
    LibcpMacroParam* params = read_macro_params(ctx, &tok, tok->next, &va_args_name);

    LibcpMacro* m   = add_macro(ctx, name, false, copy_line(ctx, rest, tok));
    m->params       = params;
    m->va_args_name = va_args_name;
    m->def          = name_tok;
  } else {
    // 对象式宏: 没有形参, 整个定义体原样保存.
    LibcpMacro* m = add_macro(ctx, name, true, copy_line(ctx, rest, tok));
    m->def        = name_tok;
  }
}

// 读一个实参: 按括号深度配对逗号; read_rest 为真时一直读到右括号.
static LibcpMacroArg*
    read_macro_arg_one(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok, bool read_rest) {
  LibcpToken head = {};
  LibcpToken* cur = &head;
  int level       = 0;

  for (;;) {
    if (level == 0 && libcp_equal(tok, ")"))
      break;
    if (level == 0 && !read_rest && libcp_equal(tok, ","))
      break;

    if (tok->kind == TK_EOF)
      libcp_error_tok(ctx, tok, "premature end of input");

    if (libcp_equal(tok, "("))
      level++;
    else if (libcp_equal(tok, ")"))
      level--;

    cur = cur->next = copy_token(ctx, tok);
    tok             = tok->next;
  }

  cur->next = new_eof(ctx, tok);

  LibcpMacroArg* arg = libcp_tu_calloc(ctx, 1, sizeof(LibcpMacroArg));
  arg->tok           = head.next;
  *rest              = tok;
  return arg;
}

// 依次读入各形参对应的实参, 再处理可变参数部分 (可以一个 token 都没有).
static LibcpMacroArg* read_macro_args(LibcpContext* ctx,
                                      LibcpToken** rest,
                                      LibcpToken* tok,
                                      LibcpMacroParam* params,
                                      char* va_args_name) {
  LibcpToken* start = tok;
  tok               = tok->next->next;

  LibcpMacroArg head = {};
  LibcpMacroArg* cur = &head;

  LibcpMacroParam* pp = params;
  int index           = 0;
  for (; pp; pp = pp->next) {
    if (cur != &head)
      tok = libcp_skip(ctx, tok, ",");
    cur = cur->next = read_macro_arg_one(ctx, &tok, tok, false);
    cur->name       = pp->name;
    cur->index      = index++;
  }

  if (va_args_name) {
    LibcpMacroArg* arg;
    if (libcp_equal(tok, ")")) {
      arg      = libcp_tu_calloc(ctx, 1, sizeof(LibcpMacroArg));
      arg->tok = new_eof(ctx, tok);
    } else {
      if (pp != params)
        tok = libcp_skip(ctx, tok, ",");
      arg = read_macro_arg_one(ctx, &tok, tok, true);
    }
    arg->name = va_args_name;
    ;
    arg->is_va_args = true;
    arg->index      = index;
    cur = cur->next = arg;
  } else if (pp) {
    libcp_error_tok(ctx, start, "too many arguments");
  }

  libcp_skip(ctx, tok, ")");
  *rest = tok;
  return head.next;
}

// 按拼写查找实参; 未命中说明该标识符不是这个宏的形参.
static LibcpMacroArg* find_arg(LibcpMacroArg* args, LibcpToken* tok) {
  for (LibcpMacroArg* ap = args; ap; ap = ap->next)
    if (tok->len == strlen(ap->name) && !strncmp(tok->loc, ap->name, tok->len))
      return ap;
  return NULL;
}

// 把 `tok` 到 `end` 之间的 token 拼成一个字符串返回.
static char* join_tokens(LibcpContext* ctx, LibcpToken* tok, LibcpToken* end) {
  // 先算长度: 各 token 文本之和, 加上 token 之间需要的空格, 再留出结尾 NUL.
  int len = 1;
  for (LibcpToken* t = tok; t != end && t->kind != TK_EOF; t = t->next) {
    if (t != tok && t->has_space)
      len++;
    len += t->len;
  }

  char* buf = libcp_tu_calloc(ctx, 1, len);

  // 再按同样规则拼接文本; 原 token 之间有空格时补一个空格.
  int pos = 0;
  for (LibcpToken* t = tok; t != end && t->kind != TK_EOF; t = t->next) {
    if (t != tok && t->has_space)
      buf[pos++] = ' ';
    strncpy(buf + pos, t->loc, t->len);
    pos += t->len;
  }
  buf[pos] = '\0';
  return buf;
}

// 把 `arg` 里的 token 拼接并做成一个字符串字面量 token, 供字符串化
// 运算符 (#) 使用.
static LibcpToken* stringize(LibcpContext* ctx, LibcpToken* hash, LibcpToken* arg) {
  // 新建一个字符串 token. 诊断需要 token 有源码位置, 因此用宏名 token
  // 作为位置模板.
  char* s = join_tokens(ctx, arg, NULL);
  return new_str_token(ctx, s, hash);
}

// 把两个 token 的拼写拼接起来, 再重新切词, 得到 `##` 的结果 token.
static LibcpToken* paste(LibcpContext* ctx, LibcpToken* lhs, LibcpToken* rhs) {
  // 先直接拼接两个 token 的拼写文本.
  char* buf = libcp_format(ctx, "%.*s%.*s", lhs->len, lhs->loc, rhs->len, rhs->loc);

  // 再对结果串切词; 若得到不止一个 token, 说明拼接结果不是合法 token.
  LibcpToken* tok =
      tokenize_nested(ctx, libcp_new_file(ctx, lhs->file->name, lhs->file->file_no, buf));
  if (tok->next->kind != TK_EOF)
    libcp_error_tok(ctx, lhs, "pasting forms '%s', an invalid token", buf);
  return tok;
}

// 判断 __VA_ARGS__ 是否非空, 供 __VA_OPT__ 决定是否产出内容.
static bool has_varargs(LibcpMacroArg* args) {
  for (LibcpMacroArg* ap = args; ap; ap = ap->next)
    if (!strcmp(ap->name, "__VA_ARGS__"))
      return ap->tok->kind != TK_EOF;
  return false;
}

// 用给定的实参替换函数式宏的形参. 产出的每个 token 都带上展开记录 `e`:
// 宏体 token 与 `#` / `##` 合成的 token 记为宏体层, 实参 token 记下它来自
// 第几个实参. 紧邻 `#` 或 `##` 的实参不做宏展开, 因此它们的 provenance
// 就是调用点自身的链; 普通实参进来时已经展开过, 所以本函数前插的那一层
// 位于该 token 展开产出的链之前.
static LibcpToken*
    subst(LibcpContext* ctx, LibcpToken* tok, LibcpMacroArg* args, LibcpMacroExpansion* e) {
  LibcpToken head           = {};
  LibcpToken* cur           = &head;
  LibcpMacroProv* body_base = e->name->prov;

  while (tok->kind != TK_EOF) {
    // "#" 后面跟形参时, 替换为字符串化后的实际参数.
    if (libcp_equal(tok, "#")) {
      LibcpMacroArg* arg = find_arg(args, tok->next);
      if (!arg)
        libcp_error_tok(ctx, tok->next, "'#' is not followed by a macro parameter");
      cur = cur->next = stringize(ctx, tok, arg->tok);
      cur->prov       = new_prov(ctx, e, -1, body_base);
      tok             = tok->next->next;
      continue;
    }

    // [GNU] 若 __VA_ARGS__ 为空, `,##__VA_ARGS__` 展开为空 token 列表;
    // 否则展开为 `,` 与 __VA_ARGS__.
    if (libcp_equal(tok, ",") && libcp_equal(tok->next, "##")) {
      LibcpMacroArg* arg = find_arg(args, tok->next->next);
      if (arg && arg->is_va_args) {
        if (arg->tok->kind == TK_EOF) {
          tok = tok->next->next->next;
        } else {
          cur = cur->next = copy_token(ctx, tok);
          cur->prov       = new_prov(ctx, e, -1, body_base);
          tok             = tok->next->next;
        }
        continue;
      }
    }

    if (libcp_equal(tok, "##")) {
      if (cur == &head)
        libcp_error_tok(ctx, tok, "'##' cannot appear at start of macro expansion");

      if (tok->next->kind == TK_EOF)
        libcp_error_tok(ctx, tok, "'##' cannot appear at end of macro expansion");

      LibcpMacroArg* arg = find_arg(args, tok->next);
      if (arg) {
        if (arg->tok->kind != TK_EOF) {
          *cur      = *paste(ctx, cur, arg->tok);
          cur->prov = new_prov(ctx, e, -1, body_base);
          for (LibcpToken* t = arg->tok->next; t->kind != TK_EOF; t = t->next) {
            cur = cur->next = copy_token(ctx, t);
            cur->prov       = new_prov(ctx, e, arg->index, t->prov);
          }
        }
        tok = tok->next->next;
        continue;
      }

      *cur      = *paste(ctx, cur, tok->next);
      cur->prov = new_prov(ctx, e, -1, body_base);
      tok       = tok->next->next;
      continue;
    }

    LibcpMacroArg* arg = find_arg(args, tok);

    if (arg && libcp_equal(tok->next, "##")) {
      LibcpToken* rhs = tok->next->next;

      if (arg->tok->kind == TK_EOF) {
        LibcpMacroArg* arg2 = find_arg(args, rhs);
        if (arg2) {
          for (LibcpToken* t = arg2->tok; t->kind != TK_EOF; t = t->next) {
            cur = cur->next = copy_token(ctx, t);
            cur->prov       = new_prov(ctx, e, arg2->index, t->prov);
          }
        } else {
          cur = cur->next = copy_token(ctx, rhs);
          cur->prov       = new_prov(ctx, e, -1, body_base);
        }
        tok = rhs->next;
        continue;
      }

      for (LibcpToken* t = arg->tok; t->kind != TK_EOF; t = t->next) {
        cur = cur->next = copy_token(ctx, t);
        cur->prov       = new_prov(ctx, e, arg->index, t->prov);
      }
      tok = tok->next;
      continue;
    }

    // 若可变参数为空, __VA_OPT__(x) 展开为空 token 列表; 否则展开为 x.
    if (libcp_equal(tok, "__VA_OPT__") && libcp_equal(tok->next, "(")) {
      LibcpMacroArg* arg = read_macro_arg_one(ctx, &tok, tok->next->next, true);
      if (has_varargs(args))
        for (LibcpToken* t = arg->tok; t->kind != TK_EOF; t = t->next) {
          cur = cur->next = t;
          cur->prov       = new_prov(ctx, e, -1, body_base);
        }
      tok = libcp_skip(ctx, tok, ")");
      continue;
    }

    // 处理宏形参: 实参在替换进宏体之前先完整展开一次.
    if (arg) {
      LibcpToken* t = preprocess2(ctx, arg->tok);
      t->at_bol     = tok->at_bol;
      t->has_space  = tok->has_space;
      for (; t->kind != TK_EOF; t = t->next) {
        cur = cur->next = copy_token(ctx, t);
        cur->prov       = new_prov(ctx, e, arg->index, t->prov);
      }
      tok = tok->next;
      continue;
    }

    // 非宏 token: 原样复制, provenance 记为宏体层.
    cur = cur->next = copy_token(ctx, tok);
    cur->prov       = new_prov(ctx, e, -1, body_base);
    tok             = tok->next;
    continue;
  }

  cur->next = tok;
  return head.next;
}

// tok 是宏就展开它并返回 true; 否则什么也不做, 返回 false.
static bool expand_macro(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  if (hideset_contains(tok->hideset, tok->loc, tok->len))
    return false;

  LibcpMacro* m = find_macro(ctx, tok);
  if (!m)
    return false;

  // 冻结调用点的逻辑坐标. 这个 token 会被展开消费, 之后只能通过 origin
  // 找回; 若等到消费后读文件字段, 同一文件里更靠后的 #line 会改写它们.
  tok->filename   = tok->file->display_name;
  tok->line_delta = tok->file->line_delta;

  // 内建动态宏的应用, 例如 __LINE__: 由处理器现场生成 token.
  if (m->handler) {
    LibcpMacroExpansion* e = new_expansion(ctx, tok, NULL, m, NULL, 0, true);
    LibcpToken* body       = m->handler(ctx, tok);
    for (LibcpToken* t = body; t->kind != TK_EOF; t = t->next)
      t->prov = new_prov(ctx, e, -1, tok->prov);

    // 处理器可能产出多个 token; 要接在最后一个之后而不是头部, 这样才
    // 一个都不丢. 空的宏体展开为什么都没有 (B8).
    if (body->kind == TK_EOF) {
      *rest = tok->next;
      return true;
    }

    LibcpToken* tail = body;
    while (tail->next->kind != TK_EOF)
      tail = tail->next;
    tail->next = tok->next;
    *rest      = body;
    return true;
  }

  // 对象式宏的应用: 用展开后的宏体替换原 token.
  if (m->is_objlike) {
    LibcpMacroExpansion* e = new_expansion(ctx, tok, NULL, m, NULL, 0, false);
    LibcpHideset* hs       = hideset_union(ctx, tok->hideset, new_hideset(ctx, m->name));
    LibcpToken* body       = add_hideset(ctx, m->body, hs);
    for (LibcpToken* t = body; t->kind != TK_EOF; t = t->next) {
      t->origin = tok;
      t->prov   = new_prov(ctx, e, -1, tok->prov);
    }
    *rest              = append(ctx, body, tok->next);
    (*rest)->at_bol    = tok->at_bol;
    (*rest)->has_space = tok->has_space;
    return true;
  }

  // 函数式宏的名字后面若没有实参列表, 就把它当作普通标识符.
  if (!libcp_equal(tok->next, "("))
    return false;

  // 函数式宏的应用: 先读实参, 再把实参代入宏体.
  LibcpToken* macro_token = tok;
  LibcpMacroArg* args     = read_macro_args(ctx, &tok, tok, m->params, m->va_args_name);
  LibcpToken* rparen      = tok;
  LibcpMacroExpansion* e =
      new_expansion(ctx, macro_token, rparen, m, args, count_macro_args(args), false);

  // 组成一次函数式宏调用的 token 可能带有不同的 hideset, 此时新 token 该
  // 用哪个 hideset 并不明确. 按 Dave Prossor 算法, 取宏名 token 与右括号
  // token 的 hideset 交集作为新的 hideset.
  LibcpHideset* hs = hideset_intersection(ctx, macro_token->hideset, rparen->hideset);
  hs               = hideset_union(ctx, hs, new_hideset(ctx, m->name));

  LibcpToken* body = subst(ctx, m->body, args, e);
  body             = add_hideset(ctx, body, hs);
  for (LibcpToken* t = body; t->kind != TK_EOF; t = t->next)
    t->origin = macro_token;
  *rest              = append(ctx, body, tok->next);
  (*rest)->at_bol    = macro_token->at_bol;
  (*rest)->has_space = macro_token->has_space;
  return true;
}

// 读取 #include 的参数, 返回文件名; *is_dquote 表示是否用了双引号形式.
static char*
    read_include_filename(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok, bool* is_dquote) {
  // 形式 1: 双引号文件名, 先在当前文件所在目录找, 再走 include 路径.
  if (tok->kind == TK_STR) {
    // 双引号里的 #include 文件名是一种特殊 token, 不解释其中的转义序列.
    // 例如 "C:\foo" 里的 "\f" 不是换页符, 而就是反斜杠和 f 两个普通字符,
    // 因此不能使用 token->str.
    *is_dquote = true;
    *rest      = skip_line(ctx, tok->next);
    return libcp_tu_strndup(ctx, tok->loc + 1, tok->len - 2);
  }

  // 形式 2: 尖括号文件名, 只走 include 路径.
  if (libcp_equal(tok, "<")) {
    // 把 "<" 与 ">" 之间的 token 序列重新拼成文件名.
    LibcpToken* start = tok;

    // 找到配对的 ">"; 中途遇到行首或文件尾即为语法错误.
    for (; !libcp_equal(tok, ">"); tok = tok->next)
      if (tok->at_bol || tok->kind == TK_EOF)
        libcp_error_tok(ctx, tok, "expected '>'");

    *is_dquote = false;
    *rest      = skip_line(ctx, tok->next);
    return join_tokens(ctx, start->next, tok);
  }

  // 形式 3: #include FOO. 这里 FOO 必须先宏展开, 结果是单个字符串 token
  // 或一段 "<" ... ">" 序列, 然后递归按前两种形式处理.
  if (tok->kind == TK_IDENT) {
    LibcpToken* tok2 = preprocess2(ctx, copy_line(ctx, rest, tok));
    return read_include_filename(ctx, &tok2, tok2, is_dquote);
  }

  libcp_error_tok(ctx, tok, "expected a filename");
}

// 识别下面这种 include guard 写法:
//
//   #ifndef FOO_H
//   #define FOO_H
//   ...
//   #endif
//
// 文件以 #ifndef FOO_H / #define FOO_H 开头, 并以匹配的 #endif 结尾.
// 命中时返回宏名, 供 include_file 跳过重复打开.
static char* detect_include_guard(LibcpContext* ctx, LibcpToken* tok) {
  // 先检查头两行: #ifndef 与紧随其后的同名 #define.
  if (!is_hash(tok) || !libcp_equal(tok->next, "ifndef"))
    return NULL;
  tok = tok->next->next;

  if (tok->kind != TK_IDENT)
    return NULL;

  char* macro = libcp_tu_strndup(ctx, tok->loc, tok->len);
  tok         = tok->next;

  if (!is_hash(tok) || !libcp_equal(tok->next, "define") || !libcp_equal(tok->next->next, macro))
    return NULL;

  // 一直扫描到文件尾, 只有最后一条指令是 #endif 时才认定命中.
  while (tok->kind != TK_EOF) {
    if (!is_hash(tok)) {
      tok = tok->next;
      continue;
    }

    if (libcp_equal(tok->next, "endif") && tok->next->next->kind == TK_EOF)
      return macro;

    if (libcp_equal(tok, "if") || libcp_equal(tok, "ifdef") || libcp_equal(tok, "ifndef"))
      tok = skip_cond_incl(tok->next);
    else
      tok = tok->next;
  }
  return NULL;
}

// 通过不同拼写的路径自我包含的文件, guard 与 pragma once 两张表都拦不住;
// 一个文件还可能拉进数量不受限的头文件. 因此给两者都设上限; 真实的翻译
// 单元远低于这两个值.
//
// MAX_INCLUDE_DEPTH 是包含深度上限, MAX_INCLUDE_COUNT 是一次预处理中
// 打开文件的总数上限.
#define MAX_INCLUDE_DEPTH 200
#define MAX_INCLUDE_COUNT 10000

static LibcpToken* include_file(LibcpContext* ctx,
                                LibcpToken* tok,
                                char* path,
                                LibcpToken* filename_tok,
                                LibcpFile* parent) {
  // 先看 #pragma once: 这个路径已经包含过就直接跳过.
  if (libcp_hashmap_get(ctx, &pragma_once, path))
    return tok;

  // 若这个文件以前读过, 且是常见的 #ifndef ... #endif 保护写法, 那么
  // 连打开文件都可以省掉, 直接看 guard 宏是否已定义.
  char* guard_name = libcp_hashmap_get(ctx, &ctx->include_guards, path);
  if (guard_name && libcp_hashmap_get(ctx, &macros, guard_name))
    return tok;

  if (parent->include_depth >= MAX_INCLUDE_DEPTH)
    libcp_error_tok(ctx, filename_tok, "include depth exceeded");
  if (++ctx->include_count > MAX_INCLUDE_COUNT)
    libcp_error_tok(ctx, filename_tok, "too many includes");

  LibcpToken* tok2 = tokenize_file_nested(ctx, path);
  if (!tok2)
    libcp_error_tok(ctx, filename_tok, "%s: cannot open file: %s", path, strerror(errno));
  tok2->file->include_depth = parent->include_depth + 1;

  guard_name = detect_include_guard(ctx, tok2);
  if (guard_name)
    libcp_hashmap_put(ctx, &ctx->include_guards, path, guard_name);

  return append(ctx, tok2, tok);
}

// 读取 #line 的参数: 行号, 以及可选的文件名; 行号差值记在文件的
// line_delta 上, 文件名覆盖显示名.
static void read_line_marker(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok) {
  LibcpToken* start = tok;
  tok               = libcp_preprocess(ctx, copy_line(ctx, rest, tok));

  if (tok->kind != TK_NUM || tok->ty->kind != TY_INT)
    libcp_error_tok(ctx, tok, "invalid line marker");
  start->file->line_delta = tok->val - start->line_no;

  tok = tok->next;
  if (tok->kind == TK_EOF)
    return;

  if (tok->kind != TK_STR)
    libcp_error_tok(ctx, tok, "filename expected");
  start->file->display_name = tok->str;
}

// 遍历 `tok` 中的所有 token, 边遍历边求值预处理宏与指令, 返回新的 token 链.
static LibcpToken* preprocess2(LibcpContext* ctx, LibcpToken* tok) {
  LibcpToken head = {};
  LibcpToken* cur = &head;

  while (tok->kind != TK_EOF) {
    // 是宏就展开; 展开结果继续在同一循环里处理.
    if (expand_macro(ctx, &tok, tok))
      continue;

    // 不是 "#" 就原样放行, 同时记下行号偏移与显示文件名, 供诊断与
    // __LINE__ / __FILE__ 使用.
    if (!is_hash(tok)) {
      tok->line_delta = tok->file->line_delta;
      tok->filename   = tok->file->display_name;
      cur = cur->next = tok;
      tok             = tok->next;
      continue;
    }

    LibcpToken* start = tok;
    tok               = tok->next;

    if (libcp_equal(tok, "include")) {
      bool is_dquote;
      char* filename = read_include_filename(ctx, &tok, tok->next, &is_dquote);

      // 搜索归 include 模块所有; 这里只提交请求. 引号形式先查当前
      // 文件目录的规则, 以及命中下标与 per-file 续查位置, 都在模块里.
      LibcpIncludeHit hit = is_dquote ? libcp_include_resolve_quoted(ctx, start->file, filename) :
                                        libcp_include_resolve_angled(ctx, filename);
      tok = include_file(ctx, tok, hit.path ? hit.path : filename, start->next->next, start->file);
      continue;
    }

    if (libcp_equal(tok, "include_next")) {
      bool ignore;
      char* filename      = read_include_filename(ctx, &tok, tok->next, &ignore);
      // 续查位置来自包含这条指令的文件自身, 不是全局游标.
      LibcpIncludeHit hit = libcp_include_resolve_next(ctx, start->file, filename);
      tok = include_file(ctx, tok, hit.path ? hit.path : filename, start->next->next, start->file);
      continue;
    }

    if (libcp_equal(tok, "define")) {
      read_macro_definition(ctx, &tok, tok->next);
      continue;
    }

    if (libcp_equal(tok, "undef")) {
      tok = tok->next;
      if (tok->kind != TK_IDENT)
        libcp_error_tok(ctx, tok, "macro name must be an identifier");
      libcp_undef_macro(ctx, libcp_tu_strndup(ctx, tok->loc, tok->len));
      tok = skip_line(ctx, tok->next);
      continue;
    }

    if (libcp_equal(tok, "if")) {
      long val = eval_const_expr(ctx, &tok, tok);
      push_cond_incl(ctx, start, val);
      if (!val)
        tok = skip_cond_incl(tok);
      continue;
    }

    if (libcp_equal(tok, "ifdef")) {
      bool defined = find_macro(ctx, tok->next);
      push_cond_incl(ctx, tok, defined);
      tok = skip_line(ctx, tok->next->next);
      if (!defined)
        tok = skip_cond_incl(tok);
      continue;
    }

    if (libcp_equal(tok, "ifndef")) {
      bool defined = find_macro(ctx, tok->next);
      push_cond_incl(ctx, tok, !defined);
      tok = skip_line(ctx, tok->next->next);
      if (defined)
        tok = skip_cond_incl(tok);
      continue;
    }

    if (libcp_equal(tok, "elif")) {
      if (!cond_incl || cond_incl->ctx == IN_ELSE)
        libcp_error_tok(ctx, start, "stray #elif");
      cond_incl->ctx = IN_ELIF;

      if (!cond_incl->included && eval_const_expr(ctx, &tok, tok))
        cond_incl->included = true;
      else
        tok = skip_cond_incl(tok);
      continue;
    }

    if (libcp_equal(tok, "else")) {
      if (!cond_incl || cond_incl->ctx == IN_ELSE)
        libcp_error_tok(ctx, start, "stray #else");
      cond_incl->ctx = IN_ELSE;
      tok            = skip_line(ctx, tok->next);

      if (cond_incl->included)
        tok = skip_cond_incl(tok);
      continue;
    }

    if (libcp_equal(tok, "endif")) {
      if (!cond_incl)
        libcp_error_tok(ctx, start, "stray #endif");
      cond_incl = cond_incl->next;
      tok       = skip_line(ctx, tok->next);
      continue;
    }

    if (libcp_equal(tok, "line")) {
      read_line_marker(ctx, &tok, tok->next);
      continue;
    }

    if (tok->kind == TK_PP_NUM) {
      read_line_marker(ctx, &tok, tok);
      continue;
    }

    if (libcp_equal(tok, "pragma") && libcp_equal(tok->next, "once")) {
      libcp_hashmap_put(ctx, &pragma_once, tok->file->name, (void*)1);
      tok = skip_line(ctx, tok->next->next);
      continue;
    }

    if (libcp_equal(tok, "pragma")) {
      do {
        tok = tok->next;
      } while (!tok->at_bol);
      continue;
    }

    if (libcp_equal(tok, "error"))
      libcp_error_tok(ctx, tok, "error");

    // 一行只有 `#` 是合法的, 这称为空指令 (null directive).
    if (tok->at_bol)
      continue;

    libcp_error_tok(ctx, tok, "invalid preprocessor directive");
  }

  cur->next = tok;
  return head.next;
}

// 把一段文本 (来自 -D 或预定义宏) 定义成对象式宏; token 来自 <built-in>
// 这个合成文件.
void libcp_define_macro(LibcpContext* ctx, char* name, char* buf) {
  LibcpToken* tok = tokenize_nested(ctx, libcp_new_file(ctx, "<built-in>", 1, buf));
  add_macro(ctx, name, true, tok);
}

// 从宏表中删除一条定义; 名字本来就不存在时静默忽略.
void libcp_undef_macro(LibcpContext* ctx, char* name) {
  libcp_hashmap_delete(ctx, &macros, name);
}

// 登记一个由处理器现场求值的内建宏 (__LINE__, __FILE__ 等).
static LibcpMacro* add_builtin(LibcpContext* ctx, char* name, LibcpMacroHandlerFn* fn) {
  LibcpMacro* m = add_macro(ctx, name, true, NULL);
  m->handler    = fn;
  return m;
}

// 调用点归属的推导核心: 沿 origin 回溯到最外层调用点, 写出快照坐标并
// 返回终点 token. __LINE__ 与 __FILE__ 的处理器 (展开瞬间求值) 与
// libcp_token_logical_coord (事后查询) 三路共用这一段, 展开值与查询结果
// 由此同源 (issue #49); 处理器还把返回的终点作为产物的位置模板, 产物
// 的 file 字段因此归属调用点文件, 与各自拼装时的行为一致.
//
// 两个入口的分支判定语义不同, 各自持有, 不在对方复刻:
// - 处理器收到的宏名 token 已被展开消费, 不在输出流, 从未被折回,
//   恒走本核心 (line_macro 与 file_macro 直接调用);
// - 公共查询的对象可能是折回后的输出流 token (读自身 line_no, 见
//   libcp_token_logical_coord 的分支不变式注释) 或内建动态宏产物
//   (无 origin, 经 provenance 反查宏名后再进本核心).
//
// 终点公式读物理行号加快照偏移: 快照在 expand_macro 消费宏名前冻结,
// 之后同文件的 #line 改写文件级字段, 不影响这里.
static const LibcpToken* call_site_coord(const LibcpToken* tok, char** filename, int* line) {
  const LibcpToken* t = tok;
  while (t->origin)
    t = t->origin;
  *filename = t->filename ? t->filename : t->file->display_name;
  *line     = t->line_no + t->line_delta;
  return t;
}

// __FILE__: 调用点归属逻辑坐标 (推导核心 call_site_coord).
static LibcpToken* file_macro(LibcpContext* ctx, LibcpToken* tmpl) {
  char* file;
  int line;
  const LibcpToken* anchor = call_site_coord(tmpl, &file, &line);
  return new_str_token(ctx, file, anchor);
}

// __LINE__: 调用点归属逻辑坐标, 与 __FILE__ 及公共查询同一推导.
static LibcpToken* line_macro(LibcpContext* ctx, LibcpToken* tmpl) {
  char* file;
  int line;
  const LibcpToken* anchor = call_site_coord(tmpl, &file, &line);
  return new_num_token(ctx, line, anchor);
}

// __COUNTER__ 展开为从 0 开始的递增序号; 计数器保存在 context 里.
static LibcpToken* counter_macro(LibcpContext* ctx, LibcpToken* tmpl) {
  return new_num_token(ctx, ctx->counter++, tmpl);
}

// __TIMESTAMP__ 展开为一个字符串, 描述当前文件的最后修改时间; 取不到
// 文件信息时用固定的问号串占位.
static LibcpToken* timestamp_macro(LibcpContext* ctx, LibcpToken* tmpl) {
  struct stat st;
  if (stat(tmpl->file->name, &st) != 0)
    return new_str_token(ctx, "??? ??? ?? ??:??:?? ????", tmpl);

  char buf[30];
  ctime_r(&st.st_mtime, buf);
  buf[24] = '\0';
  return new_str_token(ctx, buf, tmpl);
}

// __BASE_FILE__: 顶层源文件名, 由驱动器设置; 未设置时为空串.
static LibcpToken* base_file_macro(LibcpContext* ctx, LibcpToken* tmpl) {
  char* file = ctx->base_file;
  return new_str_token(ctx, file ? file : "", tmpl);
}

// 把日期格式化成 __DATE__ 的字符串形式, 例如 "May 17 2020".
static char* format_date(LibcpContext* ctx, struct tm* tm) {
  static char mon[][4] = {
      "Jan",
      "Feb",
      "Mar",
      "Apr",
      "May",
      "Jun",
      "Jul",
      "Aug",
      "Sep",
      "Oct",
      "Nov",
      "Dec",
  };

  return libcp_format(ctx, "\"%s %2d %d\"", mon[tm->tm_mon], tm->tm_mday, tm->tm_year + 1900);
}

// 把时间格式化成 __TIME__ 的字符串形式, 例如 "13:34:03".
static char* format_time(LibcpContext* ctx, struct tm* tm) {
  return libcp_format(ctx, "\"%02d:%02d:%02d\"", tm->tm_hour, tm->tm_min, tm->tm_sec);
}

// __SIZEOF_* 宏要报告的字节数来自哪种内建类型.
typedef enum {
  SZ_NONE,
  SZ_DOUBLE,
  SZ_FLOAT,
  SZ_INT,
  SZ_LDOUBLE,
  SZ_LONG_LONG,
  SZ_LONG,
  SZ_POINTER,
  SZ_PTRDIFF,
  SZ_SHORT,
  SZ_SIZE,
} LibcpSizeKind;

// 预定义宏的四种来源: 固定文本, 内建类型大小, 动态处理器, 运行期日期时间.
typedef enum {
  PREDEF_MACRO,
  PREDEF_SIZEOF,
  PREDEF_BUILTIN,
  PREDEF_DYNAMIC,
} LibcpPredefKind;

// 预定义宏表的一项: 名字, 替换文本, 大小类, 来源与处理器.
typedef struct {
  char* name;
  char* value;
  LibcpSizeKind size;
  LibcpPredefKind kind;
  LibcpMacroHandlerFn* handler;
} LibcpPredefinedDef;

// 按大小类查对应内建类型的字节数; SZ_NONE 返回 0.
static int predefined_size(LibcpSizeKind size) {
  switch (size) {
    case SZ_DOUBLE: return libcp_ty_double->size;
    case SZ_FLOAT: return libcp_ty_float->size;
    case SZ_INT: return libcp_ty_int->size;
    case SZ_LDOUBLE: return libcp_ty_ldouble->size;
    case SZ_LONG_LONG: return libcp_ty_long->size;
    case SZ_LONG: return libcp_ty_long->size;
    case SZ_POINTER: return libcp_ty_ulong->size;
    case SZ_PTRDIFF: return libcp_ty_long->size;
    case SZ_SHORT: return libcp_ty_short->size;
    case SZ_SIZE: return libcp_ty_ulong->size;
    case SZ_NONE: break;
  }
  return 0;
}

// 预定义集合. `value` 是替换文本; __SIZEOF_* 项由内建类型推导出替换文本,
// builtin / dynamic 项没有自己的替换文本.
static const LibcpPredefinedDef predefined_defs[] = {
    {"_LP64",                    "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__C99_MACRO_WITH_VA_ARGS", "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__ELF__",                  "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__LP64__",                 "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__SIZEOF_DOUBLE__",        NULL,            SZ_DOUBLE,    PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_FLOAT__",         NULL,            SZ_FLOAT,     PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_INT__",           NULL,            SZ_INT,       PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_LONG_DOUBLE__",   NULL,            SZ_LDOUBLE,   PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_LONG_LONG__",     NULL,            SZ_LONG_LONG, PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_LONG__",          NULL,            SZ_LONG,      PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_POINTER__",       NULL,            SZ_POINTER,   PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_PTRDIFF_T__",     NULL,            SZ_PTRDIFF,   PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_SHORT__",         NULL,            SZ_SHORT,     PREDEF_SIZEOF,  NULL           },
    {"__SIZEOF_SIZE_T__",        NULL,            SZ_SIZE,      PREDEF_SIZEOF,  NULL           },
    {"__SIZE_TYPE__",            "unsigned long", SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__STDC_HOSTED__",          "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__STDC_NO_COMPLEX__",      "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__STDC_UTF_16__",          "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__STDC_UTF_32__",          "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__STDC_VERSION__",         "201112L",       SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__STDC__",                 "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__USER_LABEL_PREFIX__",    "",              SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__alignof__",              "_Alignof",      SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__amd64",                  "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__amd64__",                "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__chibicc__",              "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__const__",                "const",         SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__gnu_linux__",            "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__inline__",               "inline",        SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__linux",                  "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__linux__",                "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__signed__",               "signed",        SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__typeof__",               "typeof",        SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__unix",                   "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__unix__",                 "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__volatile__",             "volatile",      SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__x86_64",                 "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__x86_64__",               "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"linux",                    "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"unix",                     "1",             SZ_NONE,      PREDEF_MACRO,   NULL           },
    {"__FILE__",                 NULL,            SZ_NONE,      PREDEF_BUILTIN, file_macro     },
    {"__LINE__",                 NULL,            SZ_NONE,      PREDEF_BUILTIN, line_macro     },
    {"__COUNTER__",              NULL,            SZ_NONE,      PREDEF_BUILTIN, counter_macro  },
    {"__TIMESTAMP__",            NULL,            SZ_NONE,      PREDEF_BUILTIN, timestamp_macro},
    {"__BASE_FILE__",            NULL,            SZ_NONE,      PREDEF_BUILTIN, base_file_macro},
    {"__DATE__",                 NULL,            SZ_NONE,      PREDEF_DYNAMIC, NULL           },
    {"__TIME__",                 NULL,            SZ_NONE,      PREDEF_DYNAMIC, NULL           },
};

// 把预定义表安装进宏表; 同时把表本身挂在 context 上供只读查询.
void libcp_init_macros(LibcpContext* ctx) {
  if (!ctx || !ctx->predefined_macros)
    return;

  int n               = sizeof(predefined_defs) / sizeof(*predefined_defs);
  ctx->predefined_len = n;
  ctx->predefined     = libcp_tu_calloc(ctx, n, sizeof(LibcpPredefinedMacro));

  for (int i = 0; i < n; i++) {
    const LibcpPredefinedDef* d = &predefined_defs[i];
    LibcpPredefinedMacro* e     = &ctx->predefined[i];
    e->name                     = d->name;

    if (d->kind == PREDEF_SIZEOF) {
      char* value = libcp_format(ctx, "%d", predefined_size(d->size));
      e->value    = value;
      libcp_define_macro(ctx, d->name, value);
    } else if (d->kind == PREDEF_MACRO) {
      e->value = d->value;
      libcp_define_macro(ctx, d->name, d->value);
    } else if (d->kind == PREDEF_BUILTIN) {
      add_builtin(ctx, d->name, d->handler);
    }
  }
#ifdef LIBCP_TEST_BUILTINS
  add_builtin(ctx, "__LIBCP_MULTI__", multi_macro);
#endif

  // localtime 返回进程级共享缓冲区; context 可能在不同线程里创建
  // (见 context.h), 因此使用可重入版本. __DATE__ / __TIME__ 是
  // PREDEF_DYNAMIC 项, 在这里按当前时间定义.
  time_t now = time(NULL);
  struct tm tm_buf;
  localtime_r(&now, &tm_buf);
  libcp_define_macro(ctx, "__DATE__", format_date(ctx, &tm_buf));
  libcp_define_macro(ctx, "__TIME__", format_time(ctx, &tm_buf));
}

// 预定义宏表的只读访问器: count 返回条目数, at 返回第 index 项.
int libcp_context_predefined_count(LibcpContext* ctx) {
  return ctx ? ctx->predefined_len : 0;
}

LibcpPredefinedMacro libcp_context_predefined_at(LibcpContext* ctx, int index) {
  LibcpPredefinedMacro none = {NULL, NULL};
  if (!ctx || index < 0 || index >= ctx->predefined_len)
    return none;
  return ctx->predefined[index];
}

typedef enum {
  STR_NONE,
  STR_UTF8,
  STR_UTF16,
  STR_UTF32,
  STR_WIDE,
} LibcpStringKind;

// 按拼写前缀判断字符串字面量的种类: 普通 / u8 / u / U / L.
static LibcpStringKind getStringKind(LibcpContext* ctx, LibcpToken* tok) {
  // `loc` 指向拼写的第一个字节, 不是以 NUL 结尾的前缀: `u8"..."` 后面紧跟
  // 引号, 所以用 strcmp 比较 "u8" 永远不匹配. 这里直接检查构成前缀的
  // 三个字节.
  if (tok->len >= 3 && tok->loc[0] == 'u' && tok->loc[1] == '8' && tok->loc[2] == '"')
    return STR_UTF8;

  switch (tok->loc[0]) {
    case '"': return STR_NONE;
    case 'u': return STR_UTF16;
    case 'U': return STR_UTF32;
    case 'L': return STR_WIDE;
  }
  unreachable();
}

// 按 C 标准把相邻的字符串字面量拼接成一个.
static void join_adjacent_string_literals(LibcpContext* ctx, LibcpToken* tok) {
  // 第一遍: 普通字符串字面量若与宽字符串字面量相邻, 要在拼接前先转成
  // 宽类型; 这一遍负责该转换.
  // 相邻字面量种类不一致且都不是普通串时报错.
  for (LibcpToken* tok1 = tok; tok1->kind != TK_EOF;) {
    if (tok1->kind != TK_STR || tok1->next->kind != TK_STR) {
      tok1 = tok1->next;
      continue;
    }

    LibcpStringKind kind = getStringKind(ctx, tok1);
    LibcpType* basety    = tok1->ty->base;

    for (LibcpToken* t = tok1->next; t->kind == TK_STR; t = t->next) {
      LibcpStringKind k = getStringKind(ctx, t);
      if (kind == STR_NONE) {
        kind   = k;
        basety = t->ty->base;
      } else if (k != STR_NONE && kind != k) {
        libcp_error_tok(ctx, t, "unsupported non-standard concatenation of string literals");
      }
    }

    if (basety->size > 1)
      for (LibcpToken* t = tok1; t->kind == TK_STR; t = t->next)
        if (t->ty->base->size == 1)
          libcp_tokenize_string_literal(ctx, t, basety);

    while (tok1->kind == TK_STR)
      tok1 = tok1->next;
  }

  // 第二遍: 把相邻的字面量真正拼成一个 token; 长度按各段元素数累计,
  // 只保留最后一个 NUL.
  for (LibcpToken* tok1 = tok; tok1->kind != TK_EOF;) {
    if (tok1->kind != TK_STR || tok1->next->kind != TK_STR) {
      tok1 = tok1->next;
      continue;
    }

    LibcpToken* tok2 = tok1->next;
    while (tok2->kind == TK_STR)
      tok2 = tok2->next;

    int len = tok1->ty->array_len;
    for (LibcpToken* t = tok1->next; t != tok2; t = t->next)
      len = len + t->ty->array_len - 1;

    char* buf = libcp_tu_calloc(ctx, tok1->ty->base->size, len);

    int i = 0;
    for (LibcpToken* t = tok1; t != tok2; t = t->next) {
      memcpy(buf + i, t->str, t->ty->size);
      i = i + t->ty->size - t->ty->base->size;
    }

    // 只写回类型与载荷: 第一个 token 的坐标, 行号与 provenance 保持不变,
    // 后续 token 从链上摘除.
    tok1->ty   = libcp_array_of(ctx, tok1->ty->base, len);
    tok1->str  = buf;
    tok1->next = tok2;
    tok1       = tok2;
  }
}

// 预处理器的入口: 展开宏与指令, 检查条件编译是否闭合, 转换 pp-number,
// 拼接相邻字符串字面量, 最后把 #line 的行号偏移并回每个 token 并清零
// 偏移字段.
LibcpToken* libcp_preprocess(LibcpContext* ctx, LibcpToken* tok) {
  ENTER_RET(ctx, NULL);
  tok = preprocess2(ctx, tok);
  if (cond_incl)
    libcp_error_tok(ctx, cond_incl->tok, "unterminated conditional directive");
  libcp_convert_pp_tokens(ctx, tok);
  join_adjacent_string_literals(ctx, tok);

  // 并回后清零 line_delta (issue #50): 审计确认折回后无人再读该字段 —
  // 被回溯到的调用点 token 不在输出流, 不经过这里; 清零后输出流的
  // line_no 自身即逻辑行.
  for (LibcpToken* t = tok; t; t = t->next) {
    t->line_no += t->line_delta;
    t->line_delta = 0;
  }
  LEAVE(ctx);
  return tok;
}

// token 的归属逻辑坐标: 三机制的单点推导 (issue #47), 回溯与终点公式
// 由 call_site_coord 持有, 与 __LINE__ / __FILE__ 处理器同源 (issue #49).
//
// 分支不变式 (折回与快照的交界, 见上方尾声折回): 折回只遍历输出流,
// 被宏展开消费的宏名 token 不在输出流, 从未被折回. 因此两条取数路径
// 不得混用:
// - 无归属链 (origin 与 provenance 均为空) 的输出流 token 读折回后的
//   自身 `line_no` (折回已把 `line_delta` 并入并清零), 不得再加一次
//   delta.
// - 其余 token 经 call_site_coord 回溯, 读物理 `line_no` 加展开瞬间
//   快照的 `line_delta`, 不得再折一次.
// 不知情的写法会对回溯 token 再折一次或对输出 token 再加 delta, 双计
// 偏移. 分支判定在本入口单点持有, 任何取数改动都应发生在这里或核心.
void libcp_token_logical_coord(const LibcpToken* tok, char** filename, int* line) {
  if (!tok) {
    *filename = NULL;
    *line     = 0;
    return;
  }

  if (!tok->origin && !tok->prov) {
    *filename = tok->filename ? tok->filename : tok->file->display_name;
    *line     = tok->line_no;
    return;
  }

  // 内建动态宏产物 (无 origin): 经 provenance 反查本次展开的宏名
  // token, 归属改从宏名起算.
  if (!tok->origin && tok->prov) {
    LibcpToken* name = tok->prov->exp ? tok->prov->exp->name : NULL;
    if (name) {
      call_site_coord(name, filename, line);
      return;
    }
  }

  call_site_coord(tok, filename, line);
}

// provenance 访问器. 函数体刻意保持简单: 链的布局是 preprocess.c 的内部
// 事务, 消费者 (今天的 provenance.c, 以后的库 API) 只看到这些函数.

LibcpMacroProv* libcp_token_provenance(LibcpToken* tok) {
  return tok->prov;
}

LibcpMacroProv* libcp_macro_prov_next(LibcpMacroProv* p) {
  return p->next;
}

LibcpMacroExpansion* libcp_macro_prov_expansion(LibcpMacroProv* p) {
  return p->exp;
}

int libcp_macro_prov_arg_index(LibcpMacroProv* p) {
  return p->arg_index;
}

LibcpToken* libcp_macro_expansion_name(LibcpMacroExpansion* e) {
  return e->name;
}

LibcpToken* libcp_macro_expansion_end(LibcpMacroExpansion* e) {
  return e->rparen ? e->rparen : e->name;
}

char* libcp_macro_expansion_macro(LibcpMacroExpansion* e) {
  return e->macro->name;
}

LibcpToken* libcp_macro_expansion_def(LibcpMacroExpansion* e) {
  return e->macro->def;
}

LibcpToken* libcp_macro_expansion_arg(LibcpMacroExpansion* e, int i) {
  if (i < 0 || i >= e->arg_count)
    return NULL;

  LibcpMacroArg* arg = e->args;
  for (; i > 0 && arg; i--)
    arg = arg->next;
  return arg ? arg->tok : NULL;
}

int libcp_macro_expansion_arg_count(LibcpMacroExpansion* e) {
  return e->arg_count;
}

bool libcp_macro_expansion_is_builtin(LibcpMacroExpansion* e) {
  return e->is_builtin;
}
