# 11 缺陷, 限制与坑

本章列出使用 `libcp` 时必须知道的边界. 这些大多是设计限制, 不是未修复的崩溃缺陷. 已修复的历史缺陷记录在第 12 章.

## 11.1 先看清承诺

- 版本 `0.3.0`.
- **只承诺源码兼容, 不承诺 ABI**.
- 阶段 5 的闸门全绿, 但这不等于"生产级成熟".
- 阶段 6 (L5) 已于 2026-10-25 完成: 仓库有真实 formatter 消费者 (`tools/fmt.c`), AST 源码范围 (`libcp_node_source_range`) 与诊断展开点 (`LibcpDiagnostic.tok` / `.prov`). 仍缺的是第三方真实消费者验证; 随 `make install` 发布的仍然只有库本身.

如果你的项目需要稳定的二进制接口, 成熟的诊断恢复, 或完整的 C11 覆盖, 这个库目前不合适.

本章列的是已知边界, 不是"库没有缺陷"的声明. 发现新缺陷时按 11.15 的方式整理复现.

## 11.2 生命周期与内存

### 11.2.1 reset 后 per-TU 指针失效

这不是"可能失效", 是契约. `libcp_context_reset` 归还全部 per-TU 分配. token, AST, Obj, 类型, CST, 诊断字符串全部失效. 例外是 `libcp_version` 的字符串字面量与预定义宏表的静态 `name` / 固定 `value`, 它们不属于 per-TU 分配.

规避:

- 在 reset 前复制需要保留的数据.
- 不要把库指针存进长期数据结构.
- 不要在多线程间共享一个 context 的指针.

### 11.2.2 没有逐对象释放

- 不能只释放一棵子树.
- 不能只保留 CST 丢掉 AST.
- 一个 TU 的所有对象一起活, 一起死; 实际归还在 reset / free 边界发生, 逐块进行.

规避: 只需要 CST 时用第二个 context, 或先完成 CST 工作再 reset.

### 11.2.3 内存峰值取决于分配器

`libcp_tu_realloc` 使用 `LIBCP_REALLOC`. 默认 libc 分配器可以原地扩展, 或搬移并归还旧块; arena 型分配器通常保留旧块, 扩容的数组 (children, token 数组, 字符串) 会留下死容量. 每个 per-TU 对象另有一个两指针的链头部.

规避:

- 对大文件预留容量.
- 分批处理, 及时 reset.
- 需要低峰值时提供支持 `realloc` 的分配器; 不要指望库做内存优化.

### 11.2.4 一个 context 一个 TU

没有增量 API, 没有多 TU 共享符号表.

规避: 每个文件一个 context, 或每个文件之间 reset. 跨 TU 分析要自己做.

### 11.2.5 内存不足没有优雅处理

per-TU 分配失败时, 库没有完整的 OOM 恢复策略. 部分路径可能返回 NULL, 部分路径可能崩溃.

规避: 在受控环境中使用, 给进程足够内存.

## 11.3 错误处理

### 11.3.1 第一个错误就停止

- 没有错误恢复.
- 没有部分树.
- 不能一次报告多个错误.

规避:

- 对每个文件独立调用, 收集单条诊断.
- 需要多错误时, 自己在语句或声明边界分段调用.
- 用 CST 做纯语法检查, 它不报错, 但也不告诉你哪里错.

### 11.3.2 返回 NULL 不一定是错误

空翻译单元:

```c
LibcpNode *ast = libcp_parse(ctx, tok);   /* NULL */
bool failed = libcp_context_failed(ctx);    /* false */
```

必须用 `libcp_context_failed` 区分.

### 11.3.3 failed 是粘性的

一旦置位, 直到 reset 才清除. 后续调用即使成功, `failed` 仍为 true.

规避: 出错后立即 reset, 再复用.

### 11.3.4 警告不置位 failed

警告走回调, 流程继续. 不要用 `failed` 判断"有没有警告". 需要自己统计 `severity == LIBCP_DIAG_WARNING`.

### 11.3.5 错误后 context 不一致

库不保证部分树可用. 不要在失败后继续遍历.

## 11.4 线程

- 一个 context 不能跨线程并发.
- 不同 context 可以在不同线程并存: 内部函数只看见参数里收到的 context.
- 库层没有线程局部存储, 也没有 `libcp_ctx()` 访问器; 同一线程的嵌套调用各用各的指针.
- `libcp_context_new` / `reset` / `free` 只操作自己的 context, 不修改全局状态.

规避:

- 每个线程一个 context.
- 不要共享 context.
- 不要在一个 context 上开线程.

## 11.5 输入与 include

### 11.5.1 没有默认 include 路径

`libcp_context_new` 不添加 `/usr/include` 或任何系统路径. 库不知道目标平台.

规避:

```c
libcp_context_add_include_path_with_origin(ctx, "/usr/local/include",
                                           LIBCP_INCLUDE_SYSTEM);
libcp_context_add_include_path_with_origin(ctx, "/usr/include/x86_64-linux-gnu",
                                           LIBCP_INCLUDE_SYSTEM);
libcp_context_add_include_path_with_origin(ctx, "/usr/include",
                                           LIBCP_INCLUDE_SYSTEM);
```

搜索顺序固定为 `USER` -> `AFTER` -> `SYSTEM`, 桶内保持注册顺序, 因此注册这些系统路径的先后不影响结果. 这与 GCC 不同: GCC 把 `-idirafter` 排在系统目录之后, 本库排在系统目录之前. 既有 `libcp_context_add_include_path` 等价于 `LIBCP_INCLUDE_USER`. 参考 `main.c` 的 `add_default_include_paths`.

### 11.5.2 没有虚拟文件系统

`#include` 只走文件系统. 不能注册内存中的头文件, 不能拦截读取.

规避:

- 把内存头写到临时文件, 再加路径.
- 自己预处理, 只把库当词法 / 语法 / 语义分析器.

### 11.5.3 内存输入不经过扫描缓冲改写

`libcp_tokenize_file` 在扫描前做五项改写:

1. 跳过 BOM.
2. CRLF 和孤立 CR 归一成 `\n`.
3. 删除反斜杠续行.
4. 把 `\uXXXX` / `\UXXXXXXXX` 改写成 UTF-8.
5. 保证末尾有换行.

`libcp_tokenize_buffer*` 一项都不做, 按字节扫描. 后果:

- BOM 留在第一个 token 的拼写里, 可能让 `int` 变成标识符 `\xEF\xBB\xBFint`.
- 反斜杠续行会生成一个 `\` 标点 token, 而不是把两行连起来.
- `\u00e9` 会变成 `\` 加 `u00e9`, 不是一个标识符字符.
- 孤立 CR 不增加行号.

规避:

- 真实源码优先用 `libcp_tokenize_file`.
- 必须用内存输入时, 自己先做这五项改写, 或至少剥离 BOM 和续行.
- 或者把内容写进临时文件再 tokenize.

### 11.5.4 内存中的输入被标记为 `@synth`

`libcp_tokenize_buffer` 的 `raw == contents`, 公共的 `libcp_token_is_synthetic` 对所有 token (包括 EOF) 返回 true, provenance dump 会把它当成合成缓冲, 位置显示 `@synth`.

规避: 需要真实的文件与行号时用 `libcp_tokenize_file`.

### 11.5.5 文件大小上限

超过 `INT32_MAX` 字节的文件被拒绝. 没有分块处理.

### 11.5.6 stdin 只读一次

`libcp_tokenize_file(ctx, "-")` 第一次读 stdin, 内容缓存. 同一 reset 周期内第二次拿到同一份文本, 不是新的输入. reset 会清空缓存; reset 后再次读 stdin 得到空流, 因为 stdin 的 EOF 标志是粘滞的.

### 11.5.7 源文件含 NUL 的处理不一致

- `tokenize_file` 与 `tokenize_buffer_len`: 范围内出现 NUL 会报 `NUL byte in source file`, 返回 NULL.
- `tokenize_buffer`: 先用 `strlen` 求长度, 内嵌 NUL 之前的字节被当作完整输入, 后续字节静默丢弃, 不报错.

规避: 已知长度的内存输入用 `tokenize_buffer_len`; 不要让 NUL 出现在有效长度内.

### 11.5.8 原始 `\uXXXX` 的内存输入破坏 raw 坐标

`libcp_tokenize_buffer*` 不做扫描缓冲改写, 所以原始 `\u00e9` 被扫描成 `\` 加 `u00e9`. 但 `libcp_file_raw_end_of` 会把这个 `\` 当成 universal character name, 让 `\` token 的 `raw_len` 覆盖整个转义; 后一个 token 的 `trivia_len` 因此变成负数, `libcp_reconstruct` 输出错位. 实测 `"\\u00e9 x\n"` 的第二个 token `trivia_len = -5`.

规避: 先把这类文本转成 UTF-8, 或改用 `libcp_tokenize_file`. 建议修复方向: 让 `libcp_file_raw_end_of` 只在扫描缓冲形态下按 UCN 计算, 或统一走 `make_scan_buffer`.

### 11.5.9 `#include_next` 的续查记录按路径字符串键控

`#include_next` 的续查位置按文件记录: 解析命中时把路径表下标记在目标文件上, 续查从该文件自己的下标 + 1 开始. 主文件, 引号形式命中当前目录的文件, 绝对路径打开的文件没有下标, 从第一条路径开始.

限制:

- 记录键是打开文件时使用的路径字符串 (`LibcpFile.name`). 同一个文件用不同拼写 (例如 `./a.h` 与 `a.h`) 包含时, 会得到两条独立的记录, 与 include guard / `#pragma once` 的限制一致.
- 路径表在预处理开始后追加会移动已有下标, 因此会清空搜索缓存与续查记录. 应在处理翻译单元之前注册完 include 路径.
- 不追踪 `-iquote` 一类来源; 路径顺序仍是 `USER` -> `AFTER` -> `SYSTEM`.

## 11.6 语言覆盖

继承自上游 chibicc 的限制:

- **不支持复数** (`_Complex`, `_Imaginary`).
- **不支持 K&R 风格函数定义**.
- **不支持 `_Static_assert`**. 解析器会报 `expected ','` 一类错误.
- **不支持 digraph 和 trigraph**.
- **不支持 `#warning`**. 报 `invalid preprocessor directive`.
- **不支持带操作数约束的 GCC 内联汇编**. 但 `asm("...")` 语句会被解析并把字符串原样发射到汇编.
- **限定符被丢弃**. `const`, `volatile`, `restrict` 在解析时被消费, 不进入类型记录. 给 `const` 对象赋值不会报错.
- **`_Noreturn`** 被接受但不参与分析.
- **`_Atomic`** 有基本支持, 但不是完整的内存模型.
- **`long double`** 按 x86-64 的 80 位 x87 格式.
- **不保证其他 ABI**. 布局, 对齐, 位域规则按 x86-64 System V.

规避:

- 需要完整 C11 覆盖的工具不要用这个库.
- 需要 const / volatile 信息时, 从 token 或 CST 读, 不要指望类型记录.
- 不要用它编译依赖 `_Static_assert` 或复数的代码.

## 11.7 宏保真

### 11.7.1 没有宏调用节点

语法树上只有展开后的结构. 你无法从 AST 知道"这里原来是一个宏".

规避: 查 provenance.

### 11.7.2 展开流不能还原原文件

`libcp_preprocess` 之后:

- 宏调用的拼写和实参布局消失.
- 指令行消失.
- 未选中分支消失.

对预处理后的流调用 `libcp_reconstruct` 得到的是展开流的拼接, 不是原文件.

规避: 需要原文件就用第 1/2 层, 并且不要预处理.

### 11.7.3 零产出展开不可见

`#define E` 后面的 `E` 展开成空, 不产生 token, 因此没有 token 可以挂 provenance. 这类展开在展开流里完全不可见.

### 11.7.4 实参分隔符的 trivia 丢失

`M(a, b)` 会丢弃分隔逗号及其前置 trivia, 逗号左侧的空白和注释不进入展开流; 逗号右侧的 trivia 挂在下一实参 token 上, 随它保留. 例如 `M(1 /*c*/, /*d*/ 2)` 的 `2` 带 ` /*d*/ `, `/*c*/` 丢失. 产物的 trivia 仍指向宏体或实参内部.

### 11.7.5 合成位置

粘贴, 字符串化, 内建宏产生的 token 位置是合成的. dump 显示 `@synth`, 诊断可能指向宏定义或合成位置.

`@synth` 的判定随通道不同: `-dump-ast` 按 token 的 provenance 判断 (宏展开产物), `-dump-expansions` 按 `libcp_token_is_synthetic` 的 file 级判定 (文件缓冲区是否合成). 两者是两个不同的概念.

### 11.7.6 不能做宏内手术

不能改一个展开产物并期望调用点源码变化. 宏展开是只读的派生数据.

### 11.7.7 预定义宏假设 x86-64 Linux

`__linux__`, `__ELF__`, `_LP64`, `__x86_64__` 无条件定义, 即使库在 macOS 上构建. 做跨目标语义分析时, 这些宏会误导被分析的代码.

规避: `libcp_context_set_predefined_macros(ctx, false)` 后 reset, 自己定义需要的宏.

### 11.7.8 `-D` / `context_define` 的 provenance 宏名带 `=body`

观察: 通过 `libcp_context_define(ctx, "FOO", "42")` (或命令行 `-D`) 定义的对象宏, 展开后 `libcp_macro_expansion_macro` 返回 `FOO=42`, 不是 `FOO`; 源码里的 `#define FOO 42` 返回正常的 `FOO`.

原因: 配置串 `D:FOO=42` 被就地分割后传给 `add_macro`, 宏表保存的是指向该串的指针; 分割处的 `=` 随后被恢复, 名字就变回 `FOO=42`.

冲突契约: `docs/09-api-reference.md` 9.9.2 说 `macro` 是宏的拼写; `libcp_expansion_verify` 的名字一致性检查也会因此失败.

规避: 不要依赖 `-D` 宏的 `macro` 名; 需要宏名时用调用点 token (`libcp_macro_expansion_name`) 或 `#define` 源码. 建议修复方向: `add_macro` 复制 name, 或在 `define_macro` 入口先复制.

## 11.8 CST

### 11.8.1 结构覆盖不完整

截至当前基线: 48 个语料文件中 7 个含 `CST_UNPARSED`, 共 45 个 span (`test/cst-stats.golden`), 主要来源是:

- 宏形状残骸.
- 属性内嵌 struct.
- `_Atomic` 等尚未结构化的写法.

GNU 语句表达式 `({ ... })` 已由 `CST_STMT_EXPR` 结构化. 重建不受影响, 但依赖结构的工具会退化.

规避: 遍历时处理 `CST_UNPARSED`, 原样输出该跨度.

### 11.8.2 typedef oracle 是启发式

- 只认文件内的几种 typedef 写法.
- 名字在整个文件内可见, 不按声明位置.
- 局部 typedef 被当作全局.
- include 来的 typedef 未知, 可以用 `libcp_cst_seed_typedef` 预置 (该配置跨 reset 保留).

判断错误时树形可能错 (cast 当括号, 声明当表达式), 字节不丢.

### 11.8.3 CST 没有源码范围

CST 内部节点只有 `children`, 没有 `start` / `end`. 算范围要递归到首末叶子. 第 3 层 AST 另有 `libcp_node_source_range`, 但它不适用于 CST 节点.

### 11.8.4 指令在 `UNPARSED` 跨度内不独立成节点

重建不受影响, 结构查询会漏.

### 11.8.5 深度上限 512

更深的嵌套变成扁平 unparsed group. 每个 token 仍在, 嵌套结构丢失.

### 11.8.6 必须在预处理之前建树

预处理会破坏输入链.

## 11.9 AST 与 sema 的信息丢失

### 11.9.1 第 3 层没有类型计算和名字

- 大多数 `LibcpNode.ty` 为 NULL. 例外: 数值字面量带词法类型, `ND_TYPEDEF` 带声明类型.
- `ND_IDENT` 不携带绑定字段; 第 4 层把变量/函数引用改写成 `ND_VAR`, 绑定在 `decl.var`; 枚举常量改写成 `ND_NUM`, 值在 `value.val`.
- 常量未求值.

### 11.9.2 第 4 层原地改写

- `ND_IDENT` 变成 `ND_VAR` 或 `ND_NUM`.
- 源码表达式位置的 `ND_STRING` 变成 `ND_VAR`; 物化字符串时创建的 `ND_STRING` 节点保持原 kind.
- 隐式 cast 插入.

原始形态在 sema 后不再存在.

规避:

- 在 sema 前 dump 或处理.
- 对同一个文件重新跑一条管线.
- 库没有深拷贝 API.

### 11.9.3 `decl.decl_init` 在 sema 后为 NULL

`sema` 把忠实初始化器记录解析成 `decl.init_resolved` 后清空 `decl.decl_init`. 忠实记录只在 sema 前可读; 需要它时在 sema 前读取, 或直接消费 CST.

解析后的树 `LibcpInitTree` 是只读公共数据, 保留到 reset: 标量读 `expr`, 数组与 struct 遍历 `children[0..child_count)`, union 用 `mem` 指明成员, 柔性节点看 `is_flexible`. 全局数据字节仍从 `LibcpObj.init_data` 读取.

### 11.9.4 声明记录留在语句链上

`ND_DECL`, `ND_GVAR_DECL`, `ND_FUNCDEF`, `ND_TYPEDEF`, `ND_ENUM_CONST` 不会被 sema 摘除. 第 5 层才处理.

消费者必须显式处理这些种类, 否则会漏语句或重复处理.

### 11.9.5 `globals` 链包含匿名对象和声明

- 包含 `__func__` / `__FUNCTION__` 字符串全局.
- 包含 `extern` 声明.
- 不包含 `alloca` 内建.
- 顺序是创建顺序的逆序.

规避: 过滤 `is_definition`, 按名字或类型识别匿名对象.

### 11.9.6 没有跨 TU 信息

只有一个 TU 的 `globals`. 没有链接期符号表, 没有跨文件类型合并.

### 11.9.7 没有 `LibcpObj` 链的范围 API

第 3 层树可以用 `libcp_node_source_range` 取子树锚点范围; sema 返回的 `LibcpObj` 全局链没有等价接口, `LibcpObj` 本身仍只有代表 token.

### 11.9.8 限定符丢失

`const`, `volatile`, `restrict` 不进入类型. 依赖它们的分析要自己从 token / CST 读.

### 11.9.9 平台相关的布局

`long double`, 位域, 对齐按 x86-64 System V. 在其他目标上分析时, 布局结论可能不对.

## 11.10 诊断

### 11.10.1 宏内错误可能指向宏定义

有些宏展开产生的错误, 位置是宏体, 不是调用点. 例:

```c
#define BAD (1 +)
int x = BAD;
```

报错位置在 `#define` 那一行. 另一些情况 (例如宏体在表达式末尾) 会指向调用行. 行为依赖错误发生在哪个 token 上.

规避: 用 `LibcpDiagnostic.tok` / `.prov` 把 token 映射回调用点; 注册的回调直接收到锚点 token 与它的展开链, 默认处理器忽略这两个字段.

### 11.10.2 `#line` 改显示名, 诊断仍用物理路径

`#line` 设置 `file->display_name`; 预处理后的 token 的 `filename` 与 `__FILE__` 随之改变. `error_tok` 仍用 `tok->file->name` 作为诊断文件名, 行号则叠加 `#line` 偏移. 所以"显示名"和"诊断文件名"可能不同.

### 11.10.3 无位置错误的字段是 0 / NULL

例如打不开文件:

```text
filename = NULL, line = 0, column = 0
```

回调必须容忍.

### 11.10.4 默认处理器会打印

没有注册回调时, 库按驱动器旧格式打印到 stderr. 不想被打印就注册一个空回调.

### 11.10.5 `expansion_verify` 不调用回调

它直接向 stderr 打印一条消息并返回 false. 这是调试通道, 不是普通 API.

### 11.10.6 诊断文案是锁定文本

`test/diagnostic.sh` 逐字节锁定 131 例. 升级版本时文案可能变. 不要依赖文案做程序判断, 依赖返回值和 `failed`.

## 11.11 公共面与 ABI

### 11.11.1 结构体字段直接暴露

- 改字段就是换版本.
- 除 `LibcpContext` 与 `LibcpMacroProv` / `LibcpMacroExpansion` 等不透明类型外, 公共数据结构字段直接暴露; 这些不透明类型没有公开字段.
- 没有稳定 ABI.
- 不要依赖字段布局做序列化. 需要持久化时, 写自己的稳定格式.

### 11.11.2 `.a` 暴露内部符号

2026-10-25 起归档内全部外部符号统一 `libcp_` 前缀 (当前 158 个, 其中 68 个是公共函数), 与宿主符号碰撞的风险基本消除; 但内部符号仍然对该归档可见.

- 公共头不声明它们.
- 消费者不得调用.
- 与公共 API 同前缀, `nm` 不能再靠前缀区分内外 - 判据是"公共头是否声明".

规避: Linux 下优先用 `.so`, 它只导出 68 个 D7 函数. 或者把库放到独立命名空间 / 单独进程.

### 11.11.3 公共头没有 `extern "C"`, 字符串类参数不是 const

C++ 消费者要自己包:

```cpp
extern "C" {
#include <libcp/libcp.h>
}
```

此外, `libcp_tokenize_buffer` / `libcp_tokenize_file` / `libcp_context_add_include_path` / `_define` 等字符串或路径类入口的参数类型是 `char *`, 不是 `const char *`. C++ 里传字符串字面量需要显式转换. C 里不要求. 只读取的结构体参数仍有 const 形式, 例如 `libcp_node_source_range` 的 `const LibcpNode *`.

### 11.11.4 版本宏与 Makefile 必须同步

`LIBCP_VERSION` 和 `VERSION` 不一致会被 `test/install.sh` 抓到. 手改时要同时改.

### 11.11.5 `context.h` 的预定义宏生命周期注释与实现不一致

观察: `context.h` 在 `LibcpPredefinedMacro` 上说 `name` / `value` "归 context 所有, 并会被 `libcp_context_reset` 失效". 实现里静态表的 `name` 与固定 `value` 是字符串字面量, reset 不会让它们失效; 只有 `predefined` 数组本身与 per-TU 构造的 `value` 会失效.

冲突契约: `docs/09-api-reference.md` 9.3.14 与 9.12 已经按实现写明静态部分不失效.

规避: 不要 `free` 这些指针, 也不要依赖 reset 后继续可用; 需要长期保存就复制. 以 docs/09 9.3.14 与 9.12 为准. 建议修复方向: 改 `context.h` 注释, 或在 reset 时统一把静态项复制进 per-TU 分配.

## 11.12 性能

- 没有优化 pass. 代码生成质量不在库的范围内.
- 词法和语法是简单实现, 没有为速度做特殊优化.
- 哈希表, 链表, 字符串复制与存储都是"够用"级别.
- 大文件的内存峰值取决于分配器的 `realloc` 语义; 每个 per-TU 对象带一个两指针的登记链头部.
- 每次调用从头构建, 没有增量.

规避: 对性能敏感的场景先做基准, 不要假设它和 Clang 一样快.

## 11.13 L5 之后仍缺的能力

这些不是 bug, 是还没做:

- **没有随安装发布的 formatter 或 C 转 C 工具**. `tools/fmt.c` 与 `tools/c2c.c` 是仓库内的测试消费者, 分别由 `make fmt-tool` / `make c2c` 构建, 不进入 `all`, 不安装.
- **CST 没有节点范围字段**. CST 内部节点只有 children; 第 3 层 AST 的范围由 `libcp_node_source_range` 提供.
- **没有 `LibcpObj` 链的范围 API**. 全局对象链仍只有代表 token.
- **driver 没有 `-cst-stats` 选项**. `test/cst-stats.sh` 是测试工具, 用 `test/cst-stats.golden` 锁定覆盖率, 不是随库发布的统计工具.
- **没有公共 per-node user data 扩展点**. formatter 与 c2c 都只需要只读遍历, 该扩展点继续推迟.
- **没有第三方真实消费者验证**. 当前消费者都在仓库内.

如果你的工具依赖其中任何一项, 需要自己实现.

## 11.14 边界行为速查

| 情况 | 实际行为 |
|---|---|
| 空翻译单元 | `parse` / `sema` 返回 NULL, `failed` 为 false |
| 打不开文件 | 返回 NULL, 诊断 filename 为 NULL, line/column 为 0 |
| 预处理后 `reconstruct` | 输出展开流, 不是原文件 |
| 内存输入 provenance | 位置显示 `@synth`; `libcp_token_is_synthetic` 返回 true |
| 真实文件 token | `libcp_token_is_synthetic` 返回 false |
| 文件输入带 BOM | BOM 在第一个 token 的前置 trivia 里 |
| 内存输入带 BOM | BOM 留在第一个 token 的拼写里, 不跳过 |
| 内存输入带 BOM 后接 `int` | `int` 可能被读成标识符的一部分 |
| 内存输入带反斜杠续行 | `\` 成为独立标点, 两行不连接 |
| 内存输入带 `\u00e9` | 读成 `\` 加 `u00e9` |
| 内存输入带 `\u00e9` 的 raw 坐标 | `\` 的 `raw_len` 覆盖 UCN, 后一个 token 的 `trivia_len` 为负, 重建成错位 |
| 内存输入带孤立 CR | 行号不增加 |
| `#line` | 行号偏移, token 显示名与 `__FILE__` 改变; 诊断仍用物理路径 |
| 宏体语法错误 | 可能指向 `#define` 行 |
| 给 `const` 赋值 | 不报错 |
| `_Static_assert` | 报语法错误 |
| `#warning` | 报 `invalid preprocessor directive` |
| `asm("nop")` | 解析并把字符串原样发射 |
| `libcp_preprocess` 之后 | 输入链不再完整 |
| `libcp_context_failed` | 粘性, 直到 reset |
| `set_predefined_macros` | 下一次 reset 生效 |
| `tokenize_buffer` | 复制输入, 调用者可立即释放 |
| `tokenize_buffer` 内嵌 NUL | 用 `strlen` 截断, 不报错; `_len` 才报错 |
| `-D` / `context_define` 的 provenance 宏名 | `NAME=body`, 不是 `NAME` |
| `tokenize_file("-")` | stdin 只读一次, 之后用缓存 |
| reset 后读 stdin | 缓存已清, 读到空流 |
| `globals` | 逆序, 含匿名对象和 `extern` 声明 |
| `LibcpObj.params` / `locals` | 含隐藏 ABI 对象, 空名字 |
| CST 的 `UNPARSED` | 结构未知, 字节不丢 |
| `.a` 符号 | 内部符号可见(统一 `libcp_` 前缀) |
| `.so` 符号 | 只导出 D7 |

## 11.15 如何判断一个限制是不是缺陷

遇到不符合预期的行为, 按顺序检查:

1. 是不是第 1 章说的"不做"的事. 例如错误恢复, 跨 TU, 代码生成.
2. 是不是第 2 章的契约边界. 例如 CST 必须在预处理前, reset 后指针失效.
3. 是不是本节的已知限制.
4. 再去看测试: `test/diagnostic.sh`, `test/ast.sh`, `test/cst.sh` 的锁定行为可能已经把当前行为当作预期.
5. 最后才考虑是不是 bug. 如果是, 最小复现应该包含: 输入, 调用序列, 期望, 实际, 以及 `git rev-parse HEAD`.

库的测试很多是逐字节锁定. 修一个"看起来不对"的行为可能同时要改锁定文件, 这不是随意改的, 需要明确这是行为变更还是缺陷修复.
