// 第 1 层: token 流 (PLAN L3.1b). token 在原始文件坐标中保留 trivia,
// 因此该流可以逐字节重建输入文件.

#ifndef LIBCP_TOKEN_H
#define LIBCP_TOKEN_H

#include <libcp/context.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct libcp_type LibcpType;

// preprocess.c / tokenize.c 私有; token 只携带指针.
typedef struct libcp_hideset LibcpHideset;
typedef struct libcp_macro_prov LibcpMacroProv;

// LibcpToken 种类
typedef enum {
  TK_IDENT,    // 标识符
  TK_PUNCT,    // 标点
  TK_KEYWORD,  // 关键字
  TK_STR,      // 字符串字面量
  TK_NUM,      // 数值字面量
  TK_PP_NUM,   // 预处理数字
  TK_EOF,      // 文件结束标记
} LibcpTokenKind;

typedef struct libcp_file {
  char* name;
  int file_no;

  // 顶层文件或缓冲区为 0; 由 #include 打开的文件比包含它的文件大 1.
  int include_depth;

  // `raw` 是按原样读入的文本. `contents` 是词法分析器扫描的缓冲区:
  // 它是 `raw` 的派生文本, 其中换行被规范化为 '\n', 换行前的反斜杠
  // 连同换行一起删除, universal character name 被改写, 开头的 BOM 被
  // 跳过, 并保证末尾有换行 (这些是 T1 时期预处理的改写, 保留下来是为了
  // 让每个消费者看到的文本与以前一致). `map` 把扫描偏移转换为 `raw`
  // 中的偏移, `lines` 给出 `raw` 偏移对应的行号; 两者都是每字节一个
  // 条目, 末尾再加一个. 对于合成缓冲区 (拼接, 字符串 token), 两份文本
  // 相同: `map` 是恒等映射, `lines` 统计换行数.
  char* contents;
  char* raw;
  int* map;
  int* lines;

  // 用于 #line 指令
  char* display_name;
  int line_delta;
} LibcpFile;

// LibcpToken 类型
typedef struct libcp_token LibcpToken;
struct libcp_token {
  LibcpTokenKind kind;  // LibcpToken 种类
  LibcpToken* next;     // 下一个 token
  int64_t val;          // 若 kind 为 TK_NUM, 则为其值
  long double fval;     // 若 kind 为 TK_NUM, 则为其值
  char* loc;            // token 位置 (位于文件的扫描缓冲区)
  int len;              // token 长度

  // 这两个字段存放前一个 token 与本 token 之间被词法分析器跳过,
  // 未做 tokenize 的字节 (空白, 换行, 注释, 反斜杠续行) 以及 token
  // 自身的拼写, 都使用原始文件坐标: 各 token 的 trivia 加上它们的拼写
  // 逐字节覆盖原始文本, 因此该流可以重建文件 (第一个 token 的前导
  // trivia 包含 BOM, 如果有; read_file 合成的末尾换行不属于文件,
  // 不会出现在这里). 在 tokenize() 的跳过循环之外创建的 token
  // (拼接, tokenize_string_literal) 携带其来源 token 的坐标.
  char* trivia;    // 本 token 之前被跳过字节的起点
  int trivia_len;  // 本 token 之前被跳过的字节数
  char* raw_loc;   // token 拼写在原始文本中的起点
  int raw_len;     // token 拼写在原始文本中的长度

  LibcpType* ty;  // kind 为 TK_NUM 或 TK_STR 时使用
  char* str;      // 字符串字面量内容, 含结尾 '\0'

  LibcpFile* file;        // 源码位置
  char* filename;         // 文件名
  int line_no;            // 行号
  int line_delta;         // #line 行偏移快照; 折回并入 line_no 后清零
  bool at_bol;            // 若本 token 位于行首则为 true
  bool has_space;         // 若本 token 前有空格则为 true
  LibcpHideset* hideset;  // 用于宏展开
  LibcpToken* origin;     // 最近一层宏调用的宏名 token; 最外层需沿它回溯
  LibcpMacroProv* prov;   // 本 token 的来源: 产生它的宏展开链, 链头是最近
                          // 一层; 宏体层向更外层走, 实参层的下一层是该实参
                          // 自身的展开链. 从源码读入的 token 为 NULL (链由
                          // preprocess.c 拥有; 下面的访问器是公共接口)
};

// 枚举当前翻译单元已读入的文件, 顺序是首次读取顺序; 主文件通常是
// 索引 0. count 在 ctx 为 NULL 时为 0; at 在 index 越界或 ctx 为 NULL
// 时返回 NULL. 返回的 LibcpFile 归 context 所有, 消费者只读.
LIBCP_API int libcp_context_input_file_count(LibcpContext* ctx);
LIBCP_API LibcpFile* libcp_context_input_file_at(LibcpContext* ctx, int index);

// token 是否来自合成文件 (内存输入或宏展开产生的缓冲区): 文件的
// raw == contents. 这是 file 级判定, 内存输入也满足它; 宏展开产物的
// @synth 标记按 token 的 provenance 判断, 是另一回事. tok 为 NULL 时
// 返回 false.
LIBCP_API bool libcp_token_is_synthetic(const LibcpToken* tok);

// 查询 token 的归属逻辑坐标: 按调用点归属的表观文件名与行号 (经 #line
// 重映射). 宏展开产物取最外层调用点的位置; 无 origin 的内建动态宏产物
// (`__LINE__`, `__FILE__` 等) 经 provenance 反查本次展开的宏名 token 再
// 回溯; 其余 token 读自身坐标. 取数与 `__LINE__` 求值同源. 输入须来自
// libcp_preprocess 的输出流 (其行号已含尾声折回); 对未经预处理的 token
// 行为未定义. 返回的 filename 归库所有, 消费者只读. tok 为 NULL 时写
// *filename = NULL, *line = 0.
LIBCP_API void libcp_token_logical_coord(const LibcpToken* tok, char** filename, int* line);

LIBCP_API LibcpToken* libcp_tokenize_file(LibcpContext* ctx, char* path);
LIBCP_API LibcpToken* libcp_tokenize_buffer(LibcpContext* ctx, char* name, char* contents);

// 与 libcp_tokenize_buffer 类似, 但精确读取 `len` 个字节. 内嵌的 NUL
// 会产生诊断, 而不是被静默截断.
LIBCP_API LibcpToken*
    libcp_tokenize_buffer_len(LibcpContext* ctx, char* name, char* contents, int len);

// 打印 token 流进行 tokenize 时所依据的字节: 每个 token 前面的 trivia
// 加上 token 拼写, 使用原始坐标 (末尾的 trivia 挂在 EOF 上). 对于文件
// 输入与已处于扫描缓冲形态的内存输入, 两者逐字节覆盖输入文本, 因此这里
// 可以重建输入文本. 原始 `\uXXXX` 的内存输入是例外: 内存路径不改写它,
// 但 raw 坐标按 universal character name 计算, 重建会错位.
LIBCP_API void libcp_reconstruct(LibcpContext* ctx, LibcpToken* tok, FILE* out);

// 只读的 token dump 通道: 打印 token 流, 以及 token 之间被跳过的字节.
// 每个 "T" 行是一个 token, 每个 "R" 行是它前面的一段原始字节, 按词法
// 分析器跳过的片段拆分 (行注释 lc, 块注释 bc, 换行 nl, 空白 ws, 反斜杠
// 续行 cont 或文件开头的 BOM bom); 文本按 C 字面量风格转义. 输出格式
// 是公共契约, 由 test/trivia.sh 逐字节锁定. dump 只写到 `out`, 不分配
// 对象, 不选择处理阶段, 也不退出.
LIBCP_API void libcp_token_dump(LibcpContext* ctx, const LibcpToken* tok, FILE* out);

#endif
