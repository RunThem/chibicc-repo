#!/bin/sh
# The allocator-replacement gate: libcp obtains every block it owns
# through the public LIBCP_MALLOC / LIBCP_CALLOC / LIBCP_REALLOC
# macros and releases it through LIBCP_FREE (libcp/allocator.h). The
# library is rebuilt here without LIBCP_DEFAULT_ALLOCATOR and with
# replacement macros that count, so the test proves two things: the
# replacement is actually used for the context, its configuration and every
# per-TU allocation, and libcp_context_free returns every block to it (live
# blocks reach zero). A leaked per-TU block or a config string freed with the
# wrong allocator fails the count.

set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
cc=${CC:-cc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/alloc_shim.h" <<'EOF'
#include <stddef.h>

/* No LIBCP_DEFAULT_ALLOCATOR: allocator.h leaves the four macros to
 * us and checks that all of them are present. */
void *alloc_test_malloc(size_t size);
void *alloc_test_calloc(size_t count, size_t size);
void *alloc_test_realloc(void *ptr, size_t size);
void alloc_test_free(void *ptr);

#define LIBCP_MALLOC(size) alloc_test_malloc(size)
#define LIBCP_CALLOC(count, size) alloc_test_calloc(count, size)
#define LIBCP_REALLOC(ptr, size) alloc_test_realloc(ptr, size)
#define LIBCP_FREE(ptr) alloc_test_free(ptr)
EOF

cat > "$tmp/alloc_shim.c" <<'EOF'
#include <stdlib.h>

#include "alloc_shim.h"

static long live;
static long allocs;

void *alloc_test_malloc(size_t size) {
  void *p = malloc(size);
  if (!p)
    return NULL;
  live++;
  allocs++;
  return p;
}

void *alloc_test_calloc(size_t count, size_t size) {
  void *p = calloc(count, size);
  if (!p)
    return NULL;
  live++;
  allocs++;
  return p;
}

void *alloc_test_realloc(void *ptr, size_t size) {
  void *p = realloc(ptr, size);
  if (!p)
    return NULL;
  if (!ptr) {
    live++;
    allocs++;
  }
  return p;
}

void alloc_test_free(void *ptr) {
  if (!ptr)
    return;
  live--;
  free(ptr);
}

long alloc_test_live(void) {
  return live;
}

long alloc_test_allocs(void) {
  return allocs;
}
EOF

cat > "$tmp/consumer.c" <<'EOF'
#include <stdio.h>
#include <string.h>

#include <libcp/libcp.h>

long alloc_test_live(void);
long alloc_test_allocs(void);

/* The malformed-body case in define_fail_check must reach the diagnostic
 * callback; counting it keeps the default stderr reporting out of the
 * way and locks that the failure really went through the boundary. */
static long diag_errors;

static void swallow_diag(void *user, const LibcpDiagnostic *d) {
  (void)user;
  if (d->severity == LIBCP_DIAG_ERROR)
    diag_errors++;
}

/* The library must not pool per-TU objects behind the allocator: one
 * independent block per object means tokenizing 200 declarations raises
 * the live count by at least 200. An internal 64 KiB arena would add
 * only a handful of blocks. */
static int per_object_check(void) {
  char src[8192];
  size_t n = 0;
  for (int i = 0; i < 200; i++)
    n += (size_t)snprintf(src + n, sizeof(src) - n, "int v%d;\n", i);

  LibcpContext *ctx = libcp_context_new();
  if (!ctx)
    return 1;

  long before = alloc_test_live();
  LibcpToken *tok = libcp_tokenize_buffer(ctx, "<per-object>", src);
  long after = alloc_test_live();
  if (!tok)
    return 1;
  if (after - before < 200) {
    fprintf(stderr, "allocator: tokenize added only %ld blocks\n", after - before);
    return 1;
  }

  libcp_context_reset(ctx);
  if (alloc_test_live() != before) {
    fprintf(stderr, "allocator: reset left %ld blocks (baseline %ld)\n",
            alloc_test_live(), before);
    return 1;
  }

  libcp_context_free(ctx);
  return 0;
}

/* Tokenize to sema, build a CST, reset (which must free every per-TU
 * allocation) and free the context (which must free the context object and
 * its configuration). */
static int one_round(void) {
  char *src = "int g = 1; int f(int a) { return a + g; }\n";

  LibcpContext *ctx = libcp_context_new();
  if (!ctx)
    return 1;

  libcp_context_add_include_path(ctx, "inc");
  libcp_context_define(ctx, "ALLOC_TEST", "1");

  LibcpToken *tok = libcp_tokenize_buffer(ctx, "<allocator>", src);
  if (!tok)
    return 1;
  tok = libcp_preprocess(ctx, tok);
  if (!tok)
    return 1;
  LibcpNode *ast = libcp_parse(ctx, tok);
  if (!ast)
    return 1;
  LibcpObj *prog = libcp_sema(ctx, ast);
  if (!prog || libcp_context_failed(ctx))
    return 1;

  LibcpToken *raw = libcp_tokenize_buffer(ctx, "<allocator>", src);
  LibcpCstNode *root = libcp_cst_parse(ctx, raw);
  if (!root || !libcp_cst_verify(ctx, root, raw))
    return 1;

  libcp_context_reset(ctx);
  if (alloc_test_live() <= 0) {
    fprintf(stderr, "allocator: reset released the context itself\n");
    return 1;
  }

  libcp_context_free(ctx);
  return 0;
}

/* The define failure path: a malformed body raises through the error
 * boundary inside libcp_context_define, the callback sees one error, and
 * the failed op string is returned before the entry returns. The failed
 * op is neither per-TU (LIBCP_CALLOC'd directly, never linked into the
 * chain) nor configuration (never pushed), so once reset has released the
 * per-TU blocks touched before the raise, the live count must land back
 * on exactly the baseline the successful define established: a missed
 * free would show up as a permanent +1. The success path is the control:
 * its retained count after reset must not change across the failure. */
static int define_fail_check(void) {
  LibcpContext *ctx = libcp_context_new();
  if (!ctx)
    return 1;
  libcp_context_set_diagnostic(ctx, swallow_diag, NULL);

  long base = alloc_test_live();

  libcp_context_define(ctx, "ALLOC_OK", "1");
  if (libcp_context_failed(ctx))
    return 1;
  libcp_context_reset(ctx);
  long kept = alloc_test_live() - base;
  if (kept < 1) {
    fprintf(stderr, "allocator: a successful define kept %ld config blocks\n", kept);
    return 1;
  }

  long errors = diag_errors;
  libcp_context_define(ctx, "ALLOC_BAD", "\"oops");
  if (!libcp_context_failed(ctx) || diag_errors != errors + 1)
    return 1;
  libcp_context_reset(ctx);
  if (alloc_test_live() != base + kept) {
    fprintf(stderr, "allocator: the failed define left %ld extra blocks\n",
            alloc_test_live() - base - kept);
    return 1;
  }

  libcp_context_free(ctx);
  return 0;
}

int main(void) {
  if (per_object_check())
    return 1;

  for (int i = 0; i < 3; i++)
    if (one_round())
      return 1;

  if (define_fail_check())
    return 1;

  if (alloc_test_allocs() == 0) {
    fprintf(stderr, "allocator: the replacement was never called\n");
    return 1;
  }
  if (alloc_test_live() != 0) {
    fprintf(stderr, "allocator: %ld blocks still live after context_free\n",
            alloc_test_live());
    return 1;
  }

  return 0;
}
EOF

# The master switch also guards against a silent fallback: when the
# library is built without LIBCP_DEFAULT_ALLOCATOR and a macro is
# missing, the header must fail right here.
cat > "$tmp/missing.c" <<'EOF'
#define LIBCP_INTERNAL
#include <libcp/allocator.h>
EOF
if "$cc" -std=c11 -I"$root/libcp/include" -fsyntax-only "$tmp/missing.c" \
    >/dev/null 2>&1; then
  echo "allocator: the missing-macro check did not fail" >&2
  exit 1
fi

objs=
for src in "$root"/libcp/src/*.c; do
  base=$(basename "$src" .c)
  "$cc" -std=c11 -g -Wall -Wno-switch \
    -I"$root/libcp/include" -I"$root/libcp/src" \
    -include "$tmp/alloc_shim.h" -c "$src" -o "$tmp/$base.o"
  objs="$objs $tmp/$base.o"
done
ar rcs "$tmp/libcp-alloc.a" $objs

"$cc" -std=c11 -g -Wall -I"$root/libcp/include" \
  "$tmp/consumer.c" "$tmp/alloc_shim.c" "$tmp/libcp-alloc.a" \
  -o "$tmp/consumer"
"$tmp/consumer"

echo "allocator: ok"
