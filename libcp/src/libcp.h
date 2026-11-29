// 内部总头文件 (PLAN L3.1). 公共类型与声明位于 libcp/include/libcp/ 下;
// 实现包含的是本头文件. 公共 include 之下的一切都是库内部内容:
// context 布局, per-TU 分配, 辅助容器, 以及 facade 封装的阶段函数.
#define LIBCP_INTERNAL 1

#define _POSIX_C_SOURCE 200809L
#include "libcp/libcp.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <glob.h>
#include <libgen.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdnoreturn.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// 库定义的每个类型都带有 Libcp 前缀 (2026-11-01); 实现直接使用这些名字,
// 不使用短别名.

#define MAX(x, y) ((x) < (y) ? (y) : (x))
#define MIN(x, y) ((x) < (y) ? (x) : (y))

#ifndef __GNUC__
#  define __attribute__(x)
#endif

// strings.c: 字符串, 数组与格式化工具

typedef struct {
  LibcpNode** data;
  int capacity;
  int len;
} LibcpNodeArray;

void libcp_strarray_push(LibcpContext* ctx, LibcpStringArray* arr, char* s);
void libcp_nodearray_push(LibcpContext* ctx, LibcpNodeArray* arr, LibcpNode* node);
char* libcp_format(LibcpContext* ctx, char* fmt, ...) __attribute__((format(printf, 2, 3)));

// tokenize.c: 词法分析, 诊断与 token 辅助

noreturn void libcp_error(LibcpContext* ctx, char* fmt, ...) __attribute__((format(printf, 2, 3)));
noreturn void libcp_error_at(LibcpContext* ctx, char* loc, char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
noreturn void libcp_error_tok(LibcpContext* ctx, LibcpToken* tok, char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
void libcp_warn_tok(LibcpContext* ctx, LibcpToken* tok, char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
// 公共 libcp_diagnostic_report 与上面的内部入口共用的报告核心: 只交付
// 诊断, 不 longjmp, 不改 context 状态.
void libcp_diagnostic_vreport(LibcpContext* ctx,
                              LibcpToken* tok,
                              LibcpDiagnosticSeverity severity,
                              const char* fmt,
                              va_list ap);
bool libcp_equal(LibcpToken* tok, char* op);
LibcpToken* libcp_skip(LibcpContext* ctx, LibcpToken* tok, char* op);
bool libcp_consume(LibcpToken** rest, LibcpToken* tok, char* str);
void libcp_convert_pp_tokens(LibcpContext* ctx, LibcpToken* tok);
void libcp_tokenize_string_literal(LibcpContext* ctx, LibcpToken* tok, LibcpType* basety);
LibcpToken* libcp_tokenize(LibcpContext* ctx, LibcpFile* file);
LibcpToken* libcp_tokenize_file_impl(LibcpContext* ctx, char* filename);

// source.c: 源坐标模块. LibcpFile 构造, 扫描缓冲构造, raw / 扫描偏移 /
// 物理行换算, file 级 synthetic 判定与 input file 表登记都由它独占.
// 公共的 input file 枚举与 libcp_token_is_synthetic 也在这里实现.

typedef struct {
  LibcpFile* file;
  long offset;
} LibcpSourcePos;

LibcpFile* libcp_new_file(LibcpContext* ctx, char* name, int file_no, char* contents);
LibcpFile* libcp_new_file_len(LibcpContext* ctx, char* name, int file_no, char* contents, int len);
LibcpFile* libcp_new_file_from_raw(LibcpContext* ctx, char* name, char* raw, int len);
void libcp_source_register_input_file(LibcpContext* ctx, LibcpFile* file);
bool libcp_is_line_break(const char* p);
int libcp_line_break_len(const char* p);
int libcp_file_raw_offset(const LibcpFile* file, const char* p);
int libcp_file_raw_end_of(const LibcpFile* file, int scan_off);
int libcp_file_physical_line(const LibcpFile* file, int raw_offset);
int libcp_token_raw_end(const LibcpToken* tok);
int libcp_token_physical_line(const LibcpToken* tok);
LibcpSourcePos libcp_token_source_pos(const LibcpToken* tok);
bool libcp_file_is_synthetic(const LibcpFile* file);

#define unreachable() libcp_error(ctx, "internal error at %s:%d", __FILE__, __LINE__)

// CST 通道入口 (libcp_cst_parse / _reconstruct / _dump / _verify),
// 流水线入口 (libcp_preprocess / libcp_parse / libcp_sema), 展开通道
// (libcp_expansion_dump / _verify) 以及 provenance 访问器直接使用其公共
// 名字, 并在公共头文件中声明 (PLAN-pratt-default S2: facade 包装已合并
// 进实现).
//

// include.c: include 搜索的单一 owner. 路径表 (path + origin), 搜索顺序,
// 搜索缓存, 系统目录判定, per-file 续查与 reset / free 语义都由它独占.
// preprocess.c 只提交 include 请求; 驱动器只按 origin 注册路径并做
// -MMD 分类.

// 一次 include 解析的结果. path 为 NULL 表示未命中; index 是路径表中的
// 命中下标, -1 表示不是从路径表命中 (引号当前目录, 绝对路径, 主文件).
typedef struct {
  char* path;
  int index;
} LibcpIncludeHit;

// per-file 续查位置: file 是 LibcpFile.name, index 是它自己的命中下标.
// #include_next 从 index + 1 开始; 没有记录时从 0 开始.
typedef struct {
  char* file;
  int index;
} LibcpIncludeFileIndex;

void libcp_include_add_path(LibcpContext* ctx, char* path, LibcpIncludeOrigin origin);
LibcpIncludeHit libcp_include_resolve_quoted(LibcpContext* ctx, LibcpFile* current, char* filename);
LibcpIncludeHit libcp_include_resolve_angled(LibcpContext* ctx, char* filename);
LibcpIncludeHit libcp_include_resolve_next(LibcpContext* ctx, LibcpFile* current, char* filename);
void libcp_include_reset(LibcpContext* ctx);
void libcp_include_free(LibcpContext* ctx);

void libcp_init_macros(LibcpContext* ctx);
void libcp_define_macro(LibcpContext* ctx, char* name, char* buf);
void libcp_undef_macro(LibcpContext* ctx, char* name);

// parse.c: 解析器状态

// 忠实树节点的构造函数属于公共后端支持面 (<libcp/backend.h>):
// libcp_node_new / _binary / _unary / _num. 这里不重复声明.

// 标识符拼写, sema 在声明解析器声明记录所指称的对象时使用.
char* libcp_get_ident(LibcpContext* ctx, LibcpToken* tok);

void libcp_parse_init(LibcpContext* ctx);
void libcp_sema_store_label_gotos(LibcpContext* ctx, LibcpObj* fn, LibcpNodeArray gotos);
LibcpNodeArray* libcp_sema_label_gotos(LibcpContext* ctx, LibcpObj* fn);
void libcp_sema_state_clear(LibcpContext* ctx);

// sema.c, sema-eval.c, sema-objects.c, sema-type.c, sema-init.c,
// sema-data.c, sema-annotate.c 与 sema-check.c: 类型层工具, 常量求值,
// 对象构造, 类型补全, 初始化器解析, 全局数据序列化, 标注 pass 与控制流检查
//
// 常量求值器 (libcp_sema_eval 及其同族与 libcp_const_expr) 已迁入
// sema-eval.c, resolve 与标注两个 pass 及预处理器共用; 对象创建与
// 节点构造 (A 分区) 已迁入 sema-objects.c; 类型补全与布局 (E 与
// F 分区) 已迁入 sema-type.c; 初始化器解析 (G 分区) 已迁入
// sema-init.c; 全局数据序列化 (H 分区) 已迁入 sema-data.c; 标注
// pass (I 分区) 已迁入 sema-annotate.c; 控制流检查 (C 分区) 已迁入
// sema-check.c; resolve pass 与作用域声明留在 sema.c.
// 仍在 sema.c, 前者随工单 #75 迁入 sema-check.c.

// 地址常量解析得到的目标. `name` 是序列化器现在就能写下的符号;
// `node` 是 [GNU] 的 `&&label`, 它的 `.L` 名字由 codegen 稍后分配.
// 求值器 (sema-eval.c) 与全局数据序列化 (sema-data.c) 共用.
typedef struct {
  char* name;
  LibcpNode* node;
} LibcpLabelRef;

// 解析并求值常量表达式. 供预处理器处理 `#if` 时使用; 不属于下面的
// parse/sema 流水线.
int64_t libcp_const_expr(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok);

// 常量求值器 (sema-eval.c) 的入口: eval 不关心地址常量指向的标签,
// eval2 把它记录到 LibcpLabelRef 出参, eval_double 走浮点路径,
// is_const_expr 只判定表达式是否为常量 (resolve pass 用它分类数组
// 维度).
int64_t libcp_sema_eval(LibcpContext* ctx, LibcpNode* node);
int64_t libcp_sema_eval2(LibcpContext* ctx, LibcpNode* node, LibcpLabelRef* label);
double libcp_sema_eval_double(LibcpContext* ctx, LibcpNode* node);
bool libcp_sema_is_const_expr(LibcpContext* ctx, LibcpNode* node);

// 标注 pass (sema-annotate.c) 的操作数可接受性谓词, 求值器的镜像
// 检查共用同一结论.
bool libcp_sema_arith_operands_accepted(LibcpContext* ctx,
                                        LibcpNodeKind kind,
                                        LibcpType* lt,
                                        LibcpType* rt);

// resolve pass 已声明的对象或枚举常量. 作用域分区 (sema.c) 与对象
// 构造分区 (sema-objects.c) 经 find_var / push_scope 共用这个绑定槽;
// 随 A 分区从 sema.c 迁入.
typedef struct {
  LibcpObj* var;
  LibcpType* enum_ty;
  int enum_val;
} LibcpVarScope;

// 对象创建, 绑定与调用整形 (sema-objects.c, 工单 #70 从 sema.c 迁入).
// 其中 obj_locals / set_obj_locals 是 `fn->locals` 字段的跨 TU 访问器,
// 把字段访问挡在速记宏之外 (模式说明见定义处). 两个入口的定义暂驻
// sema.c: find_var 与 push_scope 属作用域分区 (常驻).
LibcpVarScope* libcp_sema_find_var(LibcpContext* ctx, LibcpToken* tok);
LibcpVarScope* libcp_sema_push_scope(LibcpContext* ctx, char* name);

// 块作用域声明不得声明 void 对象; 作用域分区 (常驻 sema.c), resolve
// pass 与标注 pass (sema-annotate.c) 跨 TU 共用这一检查.
void libcp_sema_check_declared_void(LibcpContext* ctx, LibcpToken* tok, LibcpType* ty);
void libcp_sema_check_control_flow(LibcpContext* ctx, LibcpNode* body);
LibcpObj* libcp_sema_new_gvar(LibcpContext* ctx, char* name, LibcpType* ty);
LibcpObj* libcp_sema_new_lvar(LibcpContext* ctx, char* name, LibcpType* ty);
LibcpType* libcp_sema_named_type(LibcpContext* ctx, LibcpType* ty, LibcpToken* name_tok);
LibcpObj* libcp_sema_new_anon_gvar(LibcpContext* ctx, LibcpType* ty);
LibcpObj* libcp_sema_new_string_literal(LibcpContext* ctx, char* p, LibcpType* ty);
void libcp_sema_bind_ident(LibcpContext* ctx, LibcpNode* node);
void libcp_sema_begin_function(LibcpContext* ctx, LibcpObj* fn, LibcpType* ty);
void libcp_sema_declare_builtin_functions(LibcpContext* ctx);
void libcp_sema_lower_funcall(LibcpContext* ctx, LibcpNode* node, LibcpToken* tok);
LibcpObj* libcp_sema_obj_locals(LibcpObj* fn);
void libcp_sema_set_obj_locals(LibcpObj* fn, LibcpObj* v);

// 类型补全与布局 (sema-type.c, 工单 #71 从 sema.c 迁入). resolve
// pass 对每条声明先经 resolve_type_exprs 绑定类型记录上挂的表达式,
// 再经 resolve_type 补全类型并放置聚合成员; attr_align 读取声明的
// `_Alignas`.
void libcp_sema_resolve_type(LibcpContext* ctx, LibcpType* ty);
void libcp_sema_resolve_type_exprs(LibcpContext* ctx, LibcpType* ty);
int libcp_sema_attr_align(LibcpContext* ctx, LibcpVarAttr* attr);

// resolve pass 的入口与枚举常量记录的解析, 定义常驻 sema.c; 类型
// 补全分区 (sema-type.c) 跨 TU 调用它们绑定类型记录上挂的表达式,
// 并注册参数声明说明符中定义的枚举常量.
void libcp_sema_resolve_node(LibcpContext* ctx, LibcpNode* node);
void libcp_sema_resolve_enum_records(LibcpContext* ctx, LibcpNode* recs);

// 对已解析的函数体运行标注 pass 与控制流检查并交接标签引用; 定义
// 常驻 sema.c (resolve 家族), 标注 pass (sema-annotate.c) 遍历语句链
// 时跨 TU 调用它分析 [GNU] 嵌套函数定义.
void libcp_sema_analyze_function(LibcpContext* ctx, LibcpObj* fn);

// 初始化器解析 (sema-init.c, 工单 #72 从 sema.c 迁入) 的唯一入口:
// resolve pass 对每条带初始化器的声明经它把花括号记录与指示符链
// 解析成 LibcpInitTree; 柔性数组与柔性成员在这里定尺寸, *new_ty
// 接收补全后的类型.
LibcpInitTree* libcp_sema_resolve_initializer(LibcpContext* ctx,
                                              LibcpInitializer* rec,
                                              LibcpType* ty,
                                              LibcpType** new_ty);

// 按名字查找 struct 成员并下降进匿名成员. 标注 pass (sema-annotate.c)
// 的成员访问与初始化器解析的成员指示共用.
LibcpMember* libcp_sema_get_struct_member(LibcpType* ty, LibcpToken* tok);

// 全局数据序列化 (sema-data.c, 工单 #73 从 sema.c 迁入): 把已解析的
// 初始化器树写成全局对象的 .data 数据镜像与重定位记录. resolve 与
// 标注两个 pass 对 ND_GVAR_DECL 记录经 serialize_gvar 序列化; 标注
// pass 对块作用域 static 与文件作用域复合字面量直接经 gvar_init_data
// 序列化.
void libcp_sema_serialize_gvar(LibcpContext* ctx, LibcpNode* node);
void libcp_sema_gvar_init_data(LibcpContext* ctx, LibcpObj* var, LibcpInitTree* init);

// 解析器的条件表达式入口 (parse.c), libcp_const_expr 用它读取要
// 求值的表达式.
LibcpNode* libcp_conditional(LibcpContext* ctx, LibcpToken** rest, LibcpToken* tok);

// 只有 sema 才会产生的形态的构造函数与类型工具属于公共后端支持面
// (<libcp/backend.h>): libcp_node_annotate_type, _arith, _cast, _long,
// _var, _vla_ptr, _alloca. 这里只声明库内部共用, 不对外承诺的辅助.
void libcp_usual_arith_conv(LibcpContext* ctx, LibcpNode** lhs, LibcpNode** rhs);
LibcpType* libcp_get_common_type(LibcpContext* ctx, LibcpType* ty1, LibcpType* ty2);

// type.c: 内建类型与类型构造

extern LibcpType* libcp_ty_void;
extern LibcpType* libcp_ty_bool;

extern LibcpType* libcp_ty_char;
extern LibcpType* libcp_ty_short;
extern LibcpType* libcp_ty_int;
extern LibcpType* libcp_ty_long;

extern LibcpType* libcp_ty_uchar;
extern LibcpType* libcp_ty_ushort;
extern LibcpType* libcp_ty_uint;
extern LibcpType* libcp_ty_ulong;

extern LibcpType* libcp_ty_float;
extern LibcpType* libcp_ty_double;
extern LibcpType* libcp_ty_ldouble;

bool libcp_is_integer(LibcpType* ty);
bool libcp_is_flonum(LibcpType* ty);
bool libcp_is_numeric(LibcpType* ty);
bool libcp_is_compatible(LibcpType* t1, LibcpType* t2);
LibcpType* libcp_copy_type(LibcpContext* ctx, LibcpType* ty);
LibcpType* libcp_func_type(LibcpContext* ctx, LibcpType* return_ty);
LibcpType* libcp_array_of(LibcpContext* ctx, LibcpType* base, int size);
LibcpType* libcp_array_of_dim(LibcpContext* ctx, LibcpType* base, LibcpNode* dim);
LibcpType* libcp_typeof_placeholder(LibcpContext* ctx);
LibcpType* libcp_enum_type(LibcpContext* ctx);
LibcpType* libcp_struct_type(LibcpContext* ctx);

// strings.c: 对齐工具

int libcp_align_to(int n, int align);

// unicode.c: UTF-8 与显示宽度

int libcp_encode_utf8(char* buf, uint32_t c);
uint32_t libcp_decode_utf8(LibcpContext* ctx, char** new_pos, char* p);
bool libcp_is_ident1(uint32_t c);
bool libcp_is_ident2(uint32_t c);
int libcp_display_width(LibcpContext* ctx, char* p, int len);

// hashmap.c: 哈希表

typedef struct {
  char* key;
  int keylen;
  void* val;
} LibcpHashEntry;

typedef struct {
  LibcpHashEntry* buckets;
  int capacity;
  int used;      // 存活条目加上 tombstones
  int ndeleted;  // 已删除但仍计入 used 的条目
} LibcpHashMap;

void* libcp_hashmap_get(LibcpContext* ctx, LibcpHashMap* map, char* key);
void* libcp_hashmap_get2(LibcpContext* ctx, LibcpHashMap* map, char* key, int keylen);
void libcp_hashmap_put(LibcpContext* ctx, LibcpHashMap* map, char* key, void* val);
void libcp_hashmap_put2(LibcpContext* ctx, LibcpHashMap* map, char* key, int keylen, void* val);
void libcp_hashmap_delete(LibcpContext* ctx, LibcpHashMap* map, char* key);
void libcp_hashmap_delete2(LibcpContext* ctx, LibcpHashMap* map, char* key, int keylen);

// 共享辅助函数 (strings.c / tokenize.c)
//

bool libcp_file_exists(char* path);
void libcp_print_escaped(FILE* out, const char* p, int len);
char* libcp_token_kind_name(LibcpContext* ctx, LibcpTokenKind kind);

// context / per-TU 分配 / 诊断 (PLAN L2)
//

typedef struct libcp_jmp_frame LibcpJmpFrame;
typedef struct libcp_tu_alloc LibcpTuAlloc;

// 错误边界: 会抛错的公共入口压入一个; 不抛错的纯入口经闸门白名单豁免.
// error_* 会 longjmp 到最内层 frame; 嵌套的公共入口只弹掉自己的 frame,
// 错误继续外抛到消费者发起调用的那层入口, 由它返回失败值. 驱动器不压
// frame (它的错误走 driver_error 报告后结束进程); 失败回退到 exit 只
// 发生在公共入口漏配边界的 bug 路径上.
struct libcp_jmp_frame {
  LibcpJmpFrame* prev;
  jmp_buf buf;
};

// 公共入口的边界序言/尾声. 出错时最外层边界从所在函数返回: ENTER_RET
// 返回 `fail`, ENTER_VOID 与 ENTER_VOID_FREE 返回 void (后者先归还一个
// LIBCP_* 指针). 嵌套的公共入口不拦截错误: 内层边界弹掉自己的 frame 后
// 继续向外交给外层边界, 因此错误总是从消费者发起调用的那层入口返回.
// frame 属于当前 context; 不保存或恢复任何其他状态. lib.c 的 facade
// 入口以及直接使用公共名的阶段函数会使用它们
#define ENTER_RET(ctx, fail)                                                                       \
  LibcpJmpFrame _jf;                                                                               \
  _jf.prev       = (ctx)->jmp_top;                                                                 \
  (ctx)->jmp_top = &_jf;                                                                           \
  if (setjmp(_jf.buf)) {                                                                           \
    (ctx)->jmp_top = _jf.prev;                                                                     \
    if (_jf.prev)                                                                                  \
      longjmp(_jf.prev->buf, 1);                                                                   \
    return fail;                                                                                   \
  }

#define ENTER_VOID(ctx)                                                                            \
  LibcpJmpFrame _jf;                                                                               \
  _jf.prev       = (ctx)->jmp_top;                                                                 \
  (ctx)->jmp_top = &_jf;                                                                           \
  if (setjmp(_jf.buf)) {                                                                           \
    (ctx)->jmp_top = _jf.prev;                                                                     \
    if (_jf.prev)                                                                                  \
      longjmp(_jf.prev->buf, 1);                                                                   \
    return;                                                                                        \
  }

// 与 ENTER_VOID 相同, 但失败时先归还一个 LIBCP_* 指针. 清理只在错误
// 折返到本 frame 时发生; 成功路径的所有权归调用方. 嵌套时归还后继续
// 外抛.
#define ENTER_VOID_FREE(ctx, ptr)                                                                  \
  LibcpJmpFrame _jf;                                                                               \
  _jf.prev       = (ctx)->jmp_top;                                                                 \
  (ctx)->jmp_top = &_jf;                                                                           \
  if (setjmp(_jf.buf)) {                                                                           \
    (ctx)->jmp_top = _jf.prev;                                                                     \
    LIBCP_FREE(ptr);                                                                               \
    if (_jf.prev)                                                                                  \
      longjmp(_jf.prev->buf, 1);                                                                   \
    return;                                                                                        \
  }

#define LEAVE(ctx)                                                                                 \
  do {                                                                                             \
    assert((ctx)->jmp_top == &_jf);                                                                \
    (ctx)->jmp_top = _jf.prev;                                                                     \
  } while (0)

// 每个 per-TU 对象是一次独立的 LIBCP_* 分配, 前面带一个只含链指针的
// 头部. reset / free 沿链逐块归还; 解析路径不做任何释放. 这不是
// 池化: 库不做块切分, 嵌入方提供的分配器 (包括 arena) 仍是唯一的
// 分配策略层.
struct libcp_tu_alloc {
  LibcpTuAlloc* next;
  LibcpTuAlloc* prev;
};

// sema 的检查 pass 收集的 goto / 标签值引用, 按其所属函数索引.
// 这份交接数据存放在 context 中, 而不是公共的 LibcpObj 上
// (PLAN L3.1b).
typedef struct libcp_label_goto_list LibcpLabelGotoList;
struct libcp_label_goto_list {
  LibcpLabelGotoList* next;
  LibcpObj* fn;
  LibcpNodeArray refs;
};

typedef struct libcp_cond_incl LibcpCondIncl;
typedef struct libcp_parse_scope LibcpParseScope;
typedef struct libcp_sema_scope LibcpSemaScope;

// include 搜索的路径项. 路径表按 origin 分桶连续存放, 所以数组顺序
// 就是搜索顺序: USER 桶在前, AFTER 其次, SYSTEM 最后.
typedef struct {
  char* path;
  LibcpIncludeOrigin origin;
} LibcpIncludePath;

// include 搜索状态. 路径表是配置, 跨 reset 保留; 搜索缓存与 per-file
// 续查表是 per-TU 状态, reset 清空. module 独占全部字段的读写.
typedef struct {
  LibcpIncludePath* paths;
  int len;
  int cap;
  LibcpHashMap cache;
  LibcpIncludeFileIndex* files;
  int files_len;
  int files_cap;
} LibcpIncludeSearch;

struct LibcpContext {
  // 本翻译单元所有分配组成的登记链. 链只保存 free 需要的地址.
  LibcpTuAlloc* tu_allocs;

  // 配置. 跨 reset 保留, 由 LIBCP_* 拥有, 由 libcp_context_free 释放.
  LibcpIncludeSearch include_search;
  // 按顺序记录的命令行宏操作: "D:name=body" 或 "U:name".
  char** macro_ops;
  int macro_ops_len;
  int macro_ops_cap;
  // 消费者为 CST oracle 预置的 typedef 名 (PLAN-l5 W2): 这些名字来自
  // 被包含的头文件, 预处理前的 typedef 扫描看不到它们. 与其他配置一样
  // 跨 reset 保留.
  char** cst_seeds;
  int cst_seeds_len;
  int cst_seeds_cap;
  bool predefined_macros;
  LibcpDiagnosticFn diag_fn;
  void* diag_user;
  LibcpJmpFrame* jmp_top;
  bool failed;

  // per-TU 状态 (PLAN L2.2-L2.5). 它们以前是文件作用域的 static 变量.
  char* base_file;
  LibcpFile* current_file;
  LibcpFile** input_files;
  int input_files_len;
  int input_files_cap;
  int next_file_no;

  // 第一次读取 "-" 时的文本, 使第二次 tokenize stdin 时看到相同的输入,
  // 而不是粘住的 EOF 带来的空流 (C12).
  char* stdin_text;
  size_t stdin_len;
  bool at_bol;
  bool has_space;

  LibcpHashMap macros;
  LibcpPredefinedMacro* predefined;
  int predefined_len;
  LibcpCondIncl* cond_incl;
  LibcpHashMap pragma_once;
  LibcpHashMap include_guards;
  LibcpHashMap keyword_map;
  LibcpHashMap typename_map;
  int counter;
  int include_count;
  int parse_depth;

  LibcpParseScope* scope;
  LibcpSemaScope* sema_scope;

  LibcpObj* locals;
  LibcpObj* globals;
  LibcpObj* sema_fn;
  LibcpObj* builtin_alloca;
  LibcpNodeArray gotos;
  LibcpNodeArray labels;
  LibcpLabelGotoList* label_gotos;
  int loop_depth;
  int switch_depth;
  int unique_name_id;
  bool resolving_body;
};

void* libcp_tu_alloc(LibcpContext* ctx, size_t size);
void* libcp_tu_calloc(LibcpContext* ctx, size_t count, size_t size);
char* libcp_tu_strdup(LibcpContext* ctx, char* s);
char* libcp_tu_strndup(LibcpContext* ctx, char* s, size_t n);
void* libcp_tu_realloc(LibcpContext* ctx, void* old, size_t old_size, size_t new_size);

// sema TU 专用: LIBCP_SEMA_IMPL 守卫宏区 (spec #67 / ADR 0005).
//
// 区内是 ctx 字段的速记宏, 形如 #define X (ctx->X), 宏拼写与字段同名,
// 因而与公共头 (ast.h 的 LibcpNode 字段) 及 parse.c 的同名标识符撞名,
// 只能守在这里: sema 的 TU 在 include 本头之前定义 LIBCP_SEMA_IMPL
// 启用本区, 其余 TU 不定义它, 完全看不见这些宏. 逐票只收已迁 TU 实际
// 用到的宏; 工单 #70 的 sema-objects.c 用到 locals 一组五个, 工单
// #74 的 sema-annotate.c 另需 gotos (标签值收集), 其余 sema TU 仍以
// 文件内 #define 自给, 随后续工单迁入. 把字段访问挡在宏外的访问器
// 模式见 sema-objects.c 的 libcp_sema_obj_locals / libcp_sema_set_obj_locals.
#ifdef LIBCP_SEMA_IMPL

#  define locals         (ctx->locals)
#  define globals        (ctx->globals)
#  define sema_fn        (ctx->sema_fn)
#  define builtin_alloca (ctx->builtin_alloca)
#  define unique_name_id (ctx->unique_name_id)
#  define gotos          (ctx->gotos)

#endif
