#!/bin/sh
# 归属逻辑坐标查询函数的直接契约测试 (issue #47): 宿主编译的消费者,
# include 公共头, 链接 libcp.a, 对 token 分类学逐类断言
# libcp_token_logical_coord 的返回值. 断言值全部手工推导自输入文本,
# 不经库内任何坐标代码计算. 由 make test, test-stage2 与 check-library
# 调用; LIBCP_LIB 选择归档, stage2 指向自举归档.

set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
cc=${CC:-cc}
lib=${LIBCP_LIB:-$root/libcp.a}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

if [ ! -f "$lib" ]; then
  echo "coord: $lib is missing; run make libcp.a" >&2
  exit 1
fi

# 头文件调用点样本: 头放在独立目录里, 只能经 context include path 找到.
mkdir -p "$tmp/inc"
printf '#define H 7\nint hdr = H;\n' > "$tmp/inc/coordhdr.h"
printf '#include "coordhdr.h"\nint x;\n' > "$tmp/coordmain.c"

cat > "$tmp/consumer.c" <<'EOF'
#include <libcp/libcp.h>
#include <stdio.h>
#include <string.h>

static int failures;

// 断言形态沿用特性测试的 ASSERT: 条件不成立时计数并报出条件文本.
#define ASSERT(cond)                                                  \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      printf("coord: FAILED: %s (consumer line %d)\n", #cond, __LINE__); \
    }                                                                 \
  } while (0)

// 预处理一段内存输入; 输入名固定, 便于断言表观文件名.
static LibcpToken* pp(LibcpContext* ctx, char* src) {
  libcp_context_reset(ctx);
  LibcpToken* tok = libcp_tokenize_buffer(ctx, "<coord>", src);
  return tok ? libcp_preprocess(ctx, tok) : NULL;
}

// 按拼写找到输出流中的第一个 token.
static LibcpToken* find_tok(LibcpToken* tok, const char* spell) {
  int n = (int)strlen(spell);
  for (; tok && tok->kind != TK_EOF; tok = tok->next)
    if (tok->len == n && memcmp(tok->loc, spell, n) == 0)
      return tok;
  return NULL;
}

// 按值找到输出流中的第一个数值 token.
static LibcpToken* find_num(LibcpToken* tok, long val) {
  for (; tok && tok->kind != TK_EOF; tok = tok->next)
    if (tok->kind == TK_NUM && tok->val == val)
      return tok;
  return NULL;
}

// 查询 token 的归属逻辑坐标, 与期望的文件名 (全等) 与行号比对.
static int coord_is(LibcpToken* t, const char* file, int line) {
  char* f = (char*)1;
  int l = -99;
  libcp_token_logical_coord(t, &f, &l);
  return f && strcmp(f, file) == 0 && l == line;
}

// 同上, 但文件名按子串比对 (真实文件输入时 display_name 是完整路径).
static int coord_in(LibcpToken* t, const char* sub, int line) {
  char* f = (char*)1;
  int l = -99;
  libcp_token_logical_coord(t, &f, &l);
  return f && strstr(f, sub) && l == line;
}

int main(int argc, char** argv) {
  if (argc != 3) {
    printf("usage: %s <tmpdir> <incdir>\n", argv[0]);
    return 2;
  }
  char path[4096];
  snprintf(path, sizeof path, "%s/coordmain.c", argv[1]);

  LibcpContext* ctx = libcp_context_new();
  ASSERT(ctx != NULL);

  // 分类 1: 普通 token. 无归属链, 读折回后的自身逻辑行与输入名.
  {
    LibcpToken* tok = pp(ctx, "int x;\n");
    ASSERT(tok && coord_is(find_tok(tok, "x"), "<coord>", 1));
  }

  // 分类 2: #line 调整后. 行号折入输出流 token; 无文件名形式的 #line
  // 只改行号, 不改表观文件名.
  {
    LibcpToken* tok = pp(ctx,
                         "int a;\n"
                         "#line 100 \"renamed.c\"\n"
                         "int b;\n"
                         "#line 10\n"
                         "int c;\n");
    ASSERT(tok && coord_is(find_tok(tok, "a"), "<coord>", 1));
    ASSERT(coord_is(find_tok(tok, "b"), "renamed.c", 101));
    ASSERT(coord_is(find_tok(tok, "c"), "renamed.c", 11));
  }

  // 分类 3: origin 宏产物. 宏体 token 自身坐标来自定义处 (行 1), 归属
  // 取调用点 (行 5); 调用点之后同文件的 #line 不得改写归属 — 回溯到的
  // 调用点 token 读展开瞬间的快照, 不读文件级实时值.
  {
    LibcpToken* tok = pp(ctx,
                         "#define M alpha\n"
                         "int x;\n"
                         "int y;\n"
                         "int w;\n"
                         "M;\n"
                         "#line 500 \"late.c\"\n"
                         "int z;\n");
    ASSERT(tok && coord_is(find_tok(tok, "x"), "<coord>", 2));
    ASSERT(coord_is(find_tok(tok, "alpha"), "<coord>", 5));
    ASSERT(coord_is(find_tok(tok, "z"), "late.c", 501));
  }

  // 分类 4a: provenance 内建产物 (直接 __LINE__). 产物无 origin, 经
  // provenance 反查宏名 token 再回溯; 展开值与查询结果同源.
  {
    LibcpToken* tok = pp(ctx, "int a = __LINE__;\n");
    LibcpToken* num = find_num(tok, 1);
    ASSERT(num && coord_is(num, "<coord>", 1));
  }

  // 分类 4b: provenance 内建产物 (嵌套 __LINE__). 经宏 L 间接展开,
  // 双重回溯 (provenance 反查宏名, 再沿 origin 到最外层调用点);
  // 结果必须与 __LINE__ 的展开值一致.
  {
    LibcpToken* tok = pp(ctx,
                         "#define L __LINE__\n"
                         "#line 40 \"via.h\"\n"
                         "int a = L;\n");
    LibcpToken* num = find_num(tok, 41);
    ASSERT(num && num->val == 41);
    ASSERT(coord_is(num, "via.h", 41));
  }

  // 分类 5: 头文件调用点. 宏在头文件里展开, 产物归属头文件内的调用点;
  // 主文件的 token 归属主文件自身.
  {
    libcp_context_reset(ctx);
    libcp_context_add_include_path(ctx, argv[2]);
    LibcpToken* tok = libcp_tokenize_file(ctx, path);
    ASSERT(tok != NULL);
    tok = libcp_preprocess(ctx, tok);
    ASSERT(tok && !libcp_context_failed(ctx));
    ASSERT(coord_in(find_num(tok, 7), "coordhdr.h", 2));
    ASSERT(coord_in(find_tok(tok, "x"), "coordmain.c", 2));
  }

  // 分类 6: GNU 形式 #line 后. 表观行号与文件名按 `# N "file"` 重映射.
  {
    LibcpToken* tok = pp(ctx,
                         "int a;\n"
                         "# 200 \"gnu.c\" 1 3\n"
                         "int b;\n");
    ASSERT(tok && coord_is(find_tok(tok, "a"), "<coord>", 1));
    ASSERT(coord_is(find_tok(tok, "b"), "gnu.c", 201));
  }

  // 契约边界: NULL token 不解引用, 输出参数置空值.
  {
    char* f = (char*)1;
    int l = -99;
    libcp_token_logical_coord(NULL, &f, &l);
    ASSERT(f == NULL && l == 0);
  }

  libcp_context_free(ctx);

  if (failures) {
    printf("coord: %d assertion(s) failed\n", failures);
    return 1;
  }
  printf("coord: ok\n");
  return 0;
}
EOF

"$cc" -std=c11 -Wall -Wextra -I"$root/libcp/include" "$tmp/consumer.c" \
  "$lib" -o "$tmp/coord"
"$tmp/coord" "$tmp" "$tmp/inc"
