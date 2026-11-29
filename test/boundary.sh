#!/bin/sh
# The error-boundary gate (spec #77). Every public entry (LIBCP_API in the
# public headers) must carry an error boundary or sit on the allowlist
# below with a one-line reason. The boundary family and the single-exit
# rule keep the frame stack in step with the calls; the remaining rules
# lock the places that may touch the unwinding machinery at all.
#
# R1  Public-entry coverage: each entry either opens ENTER_RET /
#     ENTER_VOID / ENTER_VOID_FREE in its definition body or is
#     allowlisted; allowlist entries must exist and must not carry a
#     boundary (a stale entry fails).
# R2  Single exit: no return between the boundary prologue and LEAVE.
# R3  setjmp / jmp_top / LibcpJmpFrame may appear only in the internal
#     umbrella macros, inside raise_error, and in clear_state (the reset
#     path that discards the stack).
# R4  exit( may appear only inside raise_error (the no-frame fallback).
# R5  libcp/src forbids the cleanup attribute: the bootstrap compiler
#     warns and ignores it, so stage2 would silently disagree.
#
# Usage: test/boundary.sh --strict    (the gate)
#        test/boundary.sh --self-test (prove each rule can go red)
#
# LIBCP_ROOT selects the tree to inspect (defaults to the repository).

set -u

if [ "${1:-}" != "--strict" ] && [ "${1:-}" != "--self-test" ]; then
  echo "usage: $0 --strict | --self-test" >&2
  exit 2
fi
mode=$1
root=${LIBCP_ROOT:-$(cd "$(dirname "$0")/.." && pwd)}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Public entries without a boundary, one per line: name<TAB>reason. The
# reason says why the entry can never raise; entries whose throwing work
# sits behind a callee boundary say so.
allowlist() {
  cat <<'EOF'
libcp_version	returns the version string constant
libcp_context_failed	reads the failed flag
libcp_context_predefined_count	reads the predefined macro count
libcp_context_predefined_at	reads one predefined macro entry
libcp_context_input_file_count	reads the input file count
libcp_context_input_file_at	reads one input file entry
libcp_context_include_is_system	reads a resolved path flag
libcp_token_is_synthetic	reads a token flag
libcp_token_provenance	reads the token provenance pointer
libcp_token_logical_coord	reads the token's logical coordinates
libcp_macro_prov_next	walks the provenance list
libcp_macro_prov_expansion	reads the expansion record
libcp_macro_prov_arg_index	reads the argument index
libcp_macro_expansion_name	reads the expansion name token
libcp_macro_expansion_macro	reads the macro name string
libcp_macro_expansion_is_builtin	reads a flag
libcp_macro_expansion_end	reads the end token
libcp_macro_expansion_def	reads the definition token
libcp_macro_expansion_arg	reads one argument token
libcp_macro_expansion_arg_count	reads the argument count
libcp_label_ref_count	reads the label reference count
libcp_label_ref_at	reads one label reference
libcp_node_family	reads the node kind family
libcp_node_child_count	reads the child count
libcp_node_child_at	reads one child
libcp_node_source_range	reads the recorded source range
libcp_type_builtin	returns a builtin type table entry
libcp_type_pointer_to	allocates a type; no diagnostics path
libcp_node_new	builds a node; no diagnostics path
libcp_node_unary	builds a node; no diagnostics path
libcp_node_binary	builds a node; no diagnostics path
libcp_node_num	builds a node; no diagnostics path
libcp_node_long	builds a node; no diagnostics path
libcp_node_arith	builds a node; annotation errors are caught by the annotate entry
libcp_node_var	builds a node; no diagnostics path
libcp_node_vla_ptr	builds a node; no diagnostics path
libcp_node_alloca	builds a node; annotation errors are caught by the annotate entry
libcp_node_cast	builds a node; annotation errors are caught by the annotate entry
libcp_context_set_diagnostic	stores a callback
libcp_context_set_predefined_macros	stores a flag
libcp_context_set_base_file	copies a string into the per-TU chain
libcp_context_add_include_path	appends a path to the configuration
libcp_context_add_include_path_with_origin	appends a path with origin to the configuration
libcp_cst_seed_typedef	appends a seed name to the configuration
libcp_context_take_unique_name	increments the per-TU counter
libcp_context_new	allocates the context; no diagnostics path
libcp_context_free	releases the registered blocks; no error path
libcp_context_reset	replays only macro ops validated when recorded; replay cannot raise
libcp_diagnostic_report	reports through the callback or default printer; never unwinds
libcp_tokenize_buffer	forwards to libcp_tokenize_buffer_len, whose boundary covers the work
EOF
}

# entries_of <root>: public entry names, one per line.
entries_of() {
  awk '
    /^LIBCP_API[[:space:]]/ {
      buf = $0
      while (buf !~ /;/) {
        if ((getline nxt) <= 0)
          break
        buf = buf " " nxt
      }
      sub(/^LIBCP_API[[:space:]]+/, "", buf)
      if (match(buf, /[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\(/)) {
        name = substr(buf, RSTART, RLENGTH)
        sub(/[[:space:]]*\($/, "", name)
        print name
      }
    }
  ' "$1"/libcp/include/libcp/*.h
}

# def_lines <file> <name>: print the definition's first and last line
# numbers, space separated. A candidate line starts the declaration (the
# name at column zero behind its return type, or the name alone on a
# wrapped-signature line); it is a definition when the signature's last
# line ends with '{' before any line ends with ';'. clang-format puts the
# closing brace of a function at column zero.
def_lines() {
  awk -v name="$2" '
    { line[NR] = $0 }
    END {
      pat1 = "^[A-Za-z_].*[[:space:]]" name "[[:space:]]*\\("
      pat2 = "^[[:space:]]*" name "[[:space:]]*\\("
      for (i = 1; i <= NR; i++) {
        if (!(line[i] ~ pat1 || line[i] ~ pat2))
          continue
        j = i
        is_def = 0
        while (j <= NR) {
          if (line[j] ~ /\{[[:space:]]*$/) { is_def = 1; break }
          if (line[j] ~ /;[[:space:]]*$/) break
          j++
        }
        if (!is_def)
          continue
        for (k = i; k <= NR; k++)
          if (line[k] ~ /^}/) { print i, k; exit 0 }
        exit 1
      }
      exit 1
    }
  ' "$1"
}

# find_def_file <root> <name>: the .c file defining the entry, if any.
find_def_file() {
  for f in "$1"/libcp/src/*.c; do
    if def_lines "$f" "$2" > /dev/null 2>&1; then
      echo "$f"
      return 0
    fi
  done
  return 1
}

# def_body <file> <name>: definition lines, signature through closing brace.
def_body() {
  r=$(def_lines "$1" "$2") || return 1
  start=${r% *}
  end=${r#* }
  awk -v s="$start" -v e="$end" 'NR >= s && NR <= e' "$1"
}

body_has_boundary() {
  printf '%s\n' "$1" | grep -Eq 'ENTER_(RET|VOID|VOID_FREE)[[:space:]]*\('
}

allow_has() {
  awk -F'\t' -v n="$2" '$1 == n && $2 != "" { found = 1 } END { exit !found }' "$1"
}

# in_def <file> <name> <line>: the line belongs to that definition.
in_def() {
  ir_r=$(def_lines "$1" "$2") || return 1
  ir_start=${ir_r% *}
  ir_end=${ir_r#* }
  [ "$3" -ge "$ir_start" ] && [ "$3" -le "$ir_end" ]
}

# report <rule> <message>: one finding, and the gate goes red.
report() {
  echo "$1: $2" >&2
  rc=1
}

# check_r1 <root> <allowfile>
check_r1() {
  entries=$(entries_of "$1")
  bounded=0
  allowed=0
  for name in $entries; do
    f=$(find_def_file "$1" "$name")
    if [ -z "$f" ]; then
      report R1 "public entry $name has no definition under libcp/src"
      continue
    fi
    if body_has_boundary "$(def_body "$f" "$name")"; then
      bounded=$((bounded + 1))
      if allow_has "$2" "$name"; then
        report R1 "allowlist entry $name is stale: the entry now has a boundary"
      fi
      continue
    fi
    if allow_has "$2" "$name"; then
      allowed=$((allowed + 1))
      continue
    fi
    report R1 "public entry $name has no error boundary and no allowlist entry"
  done
  for name in $(cut -f1 "$2"); do
    case $name in '#'*) continue ;; esac
    if ! printf '%s\n' "$entries" | grep -qx "$name"; then
      report R1 "allowlist entry $name is stale: no such public entry"
    fi
  done
  for name in $(awk -F'\t' '$1 !~ /^#/ && $2 == "" { print $1 }' "$2"); do
    report R1 "allowlist entry $name has an empty reason"
  done
  echo "R1: entries $(printf '%s\n' $entries | wc -l | tr -d ' ') (bounded $bounded, allowlisted $allowed)"
}

# defnames_of <file>: names of the function definitions in the file. A
# definition is a line ending with '{' whose signature carries a name;
# the return type may sit on its own preceding line, so a wrapped
# signature's name line is indented. Keywords that can head a braced
# block are skipped.
defnames_of() {
  awk '
    function emit(s) {
      if (match(s, /[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\(/)) {
        n = substr(s, RSTART, RLENGTH)
        sub(/[[:space:]]*\($/, "", n)
        if (n !~ /^(if|for|while|switch|do|else|return)$/)
          print n
      }
    }
    /^[A-Za-z_].*\(/ && /\{[[:space:]]*$/ { emit($0); next }
    /^[[:space:]]+[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\(/ && /\{[[:space:]]*$/ {
      s = $0
      sub(/^[[:space:]]+/, "", s)
      emit(s)
      next
    }
  ' "$1"
}

# check_r2 <root>
check_r2() {
  for f in "$1"/libcp/src/*.c; do
    for name in $(defnames_of "$f"); do
      body=$(def_body "$f" "$name") || continue
      printf '%s\n' "$body" | grep -q 'ENTER_' || continue
      printf '%s\n' "$body" | awk -v file="$(basename "$f")" -v name="$name" '
        { line[NR] = $0 }
        END {
          enter = 0
          leave = 0
          for (i = 1; i <= NR; i++) {
            if (!enter && line[i] ~ /ENTER_(RET|VOID|VOID_FREE)[[:space:]]*\(/)
              enter = i
            if (line[i] ~ /LEAVE[[:space:]]*\(/)
              leave = i
          }
          if (!enter)
            exit 0
          if (leave <= enter) {
            printf "R2: %s: %s: boundary without a following LEAVE\n", file, name
            exit 1
          }
          bad = 0
          for (i = enter + 1; i < leave; i++) {
            t = line[i]
            sub(/\/\/.*/, "", t)
            if (t ~ /^[[:space:]]*\/\*/ || t ~ /^[[:space:]]*\*/)
              continue
            if (t ~ /(^|[^A-Za-z_0-9])return([^A-Za-z_0-9]|$)/) {
              printf "R2: %s: %s: return inside the boundary\n", file, name
              bad = 1
            }
          }
          exit bad
        }
      ' || rc=1
    done
  done
  echo "R2: single exit checked"
}

# check_hits <rule> <root> <pattern> <site-file> <site-name> [<site-file> <site-name> ...]
#   Allowed sites: the named definitions in the named files. Anything
#   else fails. Lines are file:line:text from grep -n.
check_hits() {
  ch_rule=$1
  ch_root=$2
  ch_pat=$3
  shift 3
  check_hits_seq=$(( ${check_hits_seq:-0} + 1 ))
  ch_key=$ch_rule.$check_hits_seq
  ch_sites=$tmp/sites.$ch_key
  : > "$ch_sites"
  while [ $# -ge 2 ]; do
    printf '%s|%s\n' "$1" "$2" >> "$ch_sites"
    shift 2
  done
  ch_hits=$(grep -nE "$ch_pat" "$ch_root"/libcp/src/*.c 2>/dev/null || true)
  if [ -n "$ch_hits" ]; then
    printf '%s\n' "$ch_hits" | while IFS= read -r ch_hit; do
      ch_f=${ch_hit%%:*}
      ch_rest=${ch_hit#*:}
      ch_line=${ch_rest%%:*}
      ch_ok=0
      while IFS='|' read -r ch_sf ch_sn; do
        if [ "$ch_f" = "$ch_sf" ] && in_def "$ch_f" "$ch_sn" "$ch_line"; then
          ch_ok=1
          break
        fi
      done < "$ch_sites"
      if [ "$ch_ok" -eq 1 ]; then
        continue
      fi
      echo "$ch_rule: ${ch_f#"$ch_root"/}:$ch_line: outside the allowed sites" >&2
      echo red >> "$tmp/$ch_key"
    done
    if [ -f "$tmp/$ch_key" ]; then
      return 1
    fi
  fi
  return 0
}

# check_r3 <root>: unwinding state must sit in the machinery only.
check_r3() {
  check_hits R3 "$1" 'setjmp|jmp_top|LibcpJmpFrame' \
    "$1/libcp/src/tokenize.c" raise_error \
    "$1/libcp/src/lib.c" clear_state || rc=1
  echo "R3: unwinding state confined to the machinery"
}

# check_r4 <root>: exit( only at the no-frame fallback.
check_r4() {
  check_hits R4 "$1" '(^|[^_A-Za-z])exit[[:space:]]*\(' \
    "$1/libcp/src/tokenize.c" raise_error || rc=1
  echo "R4: exit( confined to the raise_error fallback"
}

# check_r5 <root>
check_r5() {
  hits=$(grep -nE '__attribute__[[:space:]]*\(\([[:space:]]*cleanup' \
    "$1"/libcp/src/*.c "$1"/libcp/src/libcp.h 2>/dev/null || true)
  if [ -n "$hits" ]; then
    printf '%s\n' "$hits" | while IFS= read -r hit; do
      echo "R5: ${hit#"$1"/}: cleanup attribute is ignored by the bootstrap compiler" >&2
    done
    rc=1
  fi
  echo "R5: no cleanup attribute in libcp/src"
}

# run_checks <root> <allowfile>
run_checks() {
  rc=0
  check_r1 "$1" "$2"
  check_r2 "$1"
  check_r3 "$1"
  check_r4 "$1"
  check_r5 "$1"
  return $rc
}

# --- self-test fixtures -----------------------------------------------------

mk_fixture() {
  mkdir -p "$1/libcp/include/libcp" "$1/libcp/src"
  cat > "$1/libcp/include/libcp/libcp.h" <<'EOF'
LIBCP_API int libcp_bounded(int x);
LIBCP_API int libcp_allowed(int x);
EOF
  cat > "$1/libcp/src/good.c" <<'EOF'
int libcp_bounded(int x) {
  ENTER_RET(0, 0);
  LEAVE(0);
  return x;
}

int libcp_allowed(int x) {
  return x;
}
EOF
  cat > "$1/libcp/src/tokenize.c" <<'EOF'
static noreturn void raise_error(void) {
  exit(1);
}
EOF
  cat > "$1/libcp/src/lib.c" <<'EOF'
static void clear_state(void) {
  top = NULL;
}
EOF
  printf 'libcp_allowed\tgetter; no error path\n' > "$1/allowlist"
}

add_entry() { # dir decl body
  printf 'LIBCP_API %s\n' "$2" >> "$1/libcp/include/libcp/libcp.h"
  printf '%s\n' "$3" >> "$1/libcp/src/good.c"
}

self_test() {
  failed=0

  # The clean fixture must stay green.
  mk_fixture "$tmp/clean"
  if out=$(run_checks "$tmp/clean" "$tmp/clean/allowlist" 2>&1); then
    :
  else
    echo "self-test: clean fixture went red:" >&2
    printf '%s\n' "$out" >&2
    failed=1
  fi

  for case in r1 r2 r3 r4 r5; do
    dir=$tmp/$case
    mk_fixture "$dir"
    case $case in
      r1)
        add_entry "$dir" "int libcp_noboundary(int x);" \
'int libcp_noboundary(int x) {
  return x;
}'
        printf 'libcp_allowed\t\n' >> "$dir/allowlist"
        ;;
      r2)
        add_entry "$dir" "int libcp_tworet(int x);" \
'int libcp_tworet(int x) {
  ENTER_VOID(0);
  if (x)
    return;
  LEAVE(0);
}'
        printf 'static int tworet_internal(int x) {\n  ENTER_VOID(0);\n  if (x)\n    return 1;\n  LEAVE(0);\n  return 0;\n}\n' >> "$dir/libcp/src/good.c"
        ;;
      r3)
        cat > "$dir/libcp/src/leak.c" <<'EOF'
int leak_context(void) {
  ctx->jmp_top = 0;
  return 0;
}
EOF
        ;;
      r4)
        cat > "$dir/libcp/src/leak.c" <<'EOF'
int leak_exit(void) {
  exit(1);
}
EOF
        ;;
      r5)
        cat > "$dir/libcp/src/leak.c" <<'EOF'
int leak_attr(void) {
  int x __attribute__((cleanup(leak_drop)));
  return x;
}
EOF
        ;;
    esac
    out=$(run_checks "$dir" "$dir/allowlist" 2>&1)
    st=$?
    tag=$(printf '%s' "$case" | tr 'a-z' 'A-Z')
    if [ $st -eq 0 ]; then
      echo "self-test: $case fixture stayed green" >&2
      failed=1
      continue
    fi
    if ! printf '%s\n' "$out" | grep -q "^$tag:"; then
      echo "self-test: $case fixture went red without an $tag finding" >&2
      printf '%s\n' "$out" >&2
      failed=1
    fi
  done

  if [ $failed -ne 0 ]; then
    return 1
  fi
  echo "self-test: clean fixture green, five rules each went red"
}

if [ "$mode" = "--self-test" ]; then
  self_test
  exit $?
fi

allowlist > "$tmp/allowlist"
if run_checks "$root" "$tmp/allowlist"; then
  echo "boundary: ok"
else
  echo "boundary: failed" >&2
  exit 1
fi
