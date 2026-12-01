# 02 架构与分层

## 2.1 总流水线

库的流水线按中间表示划分. 第 1 层之后分成两条互不依赖的路径: 一条走 CST, 服务格式化和重构; 一条走预处理, 语法和语义, 服务编译型消费者. 第 5 层在库外.

```text
                源文件 / 内存缓冲
                       |
                       v
              +------------------+
              | tokenize         |  第 1 层
              | LibcpToken 链    |
              +------------------+
                 |            |
       CST 路径  |            |  编译路径
                 v            v
        +----------------+  +-------------------------+
        | cst_parse      |  | preprocess              |  横切: 宏展开,
        | 第 2 层        |  | 展开后的 token 链        |  条件编译, include
        +----------------+  +-------------------------+
                 |            |            |
                 |            |            +--> provenance 链
                 |            v
                 |     +------------------+
                 |     | parse            |  第 3 层
                 |     | 忠实语法 AST      |
                 |     +------------------+
                 |            |
                 |            v
                 |     +------------------+
                 |     | sema             |  第 4 层
                 |     | 标注树 + Obj 链   |
                 |     +------------------+
                 |            |
                 |            v
                 |     +------------------+
                 |     | codegen          |  第 5 层, 库外
                 |     | x86-64 汇编       |
                 |     +------------------+
                 v
        formatter / 重构 / 源级 lint
```

两条路径的输入都是 `tokenize_file()` 的输出. CST 路径必须在预处理之前取走 token 链, 或者对同一个文件做第二次 tokenize. 原因是 `libcp_preprocess` 会原地改写输入链的 `next` 指针, 把展开产物拼接进来.

## 2.2 五层定义

| 层 | 入口 | 输入 | 输出 | 是否在库内 |
|---|---|---|---|---|
| 第 1 层 | `libcp_tokenize_file` / `_buffer` / `_buffer_len` | 文件或内存字节 | `LibcpToken` 链, 带 trivia 与 raw 坐标 | 是 |
| 预处理 | `libcp_preprocess` | 第 1 层的 token 链 | 展开后的 token 链, 带 provenance | 是 |
| 第 2 层 | `libcp_cst_parse` | 第 1 层的 token 链, 预处理之前 | `LibcpCstNode` 树 | 是 |
| 第 3 层 | `libcp_parse` | 预处理后的 token 链 | `LibcpNode` 树 | 是 |
| 第 4 层 | `libcp_sema` | 第 3 层的树 | 原地标注与绑定改写的树 + `LibcpObj` 链 | 是 |
| 第 5 层 | `codegen()` | 第 4 层的树和 `LibcpObj` 链 | x86-64 GAS 汇编 | 否 |

每一层的"产物"不是抽象概念, 而是具体的内存结构: token 链, CST 树, AST 树, 标注树和全局对象链. 这些结构体在公共头里定义, 字段直接可读.

`<libcp/backend.h>` 不在这五层里, 它是给库外后端使用的支持面: 节点构造 (`libcp_node_new` / `_binary` / `_unary` / `_num` / `_long` / `_arith` / `_var` / `_vla_ptr` / `_alloca` / `_cast`), 内建类型查询 (`LibcpBuiltinType` 与 `libcp_type_builtin`), 类型标注 (`libcp_node_annotate_type`), 指针类型构造 (`libcp_type_pointer_to`), 标签引用 (`libcp_label_ref_count` / `libcp_label_ref_at`), 唯一名 (`libcp_context_take_unique_name`) 与返回式诊断 (`libcp_diagnostic_report`). 支持面只公开"读取第 4 层标注树并整形"所需的最小构造能力, 不拥有层间的数据契约: 构造出的节点与类型归 context 所有, 内建类型是跨 context 共享的只读单例, 标注仍走 sema 的规则. 标签引用与唯一名读的是 sema 到后端的交接数据; 诊断报告与库内部的 error / warn 走同一条格式化与回调路径, 区别只在它返回而不 longjmp.

驱动器 (`main.c`, `codegen.c`, `driver.h`, `driver-util.h`) 不是库的一部分, 它与树外消费者走同一个公共 seam: 只包含 `<libcp/libcp.h>`, 不包含内部伞头, 也不依赖任何 `libcp/src` 路径. 这条边界由构建标志与 `test/driver-seam.sh` 共同锁定, 见 2.10 与 10.8.

## 2.3 两条路径为什么分开

CST 和语法 AST 看起来都在描述语法, 但它们的输入不同, 服务对象也不同.

**CST 路径**的输入是预处理之前的原始 token 流:

- 预处理指令本身是节点, 不是被消费掉的文本.
- `#if` 的每个分支都在树里, 即使条件为假.
- `#define` 的宏体保留原始 token 和布局.
- 每个标点是显式叶子, trivia 挂在 token 叶子上.
- 叶子的 `trivia` 加拼写可以逐字节重建输入文件.

它服务的是"要保留源码字节"的工具: 格式化, 注释迁移, 局部重构, 源码索引.

**编译路径**的输入是预处理之后的 token 流:

- 宏调用已经被展开, `#if` 未选中的分支已经消失.
- 语法树描述的是展开后的程序.
- 宏展开的来源由 provenance 提供, 不由语法树提供.

它服务的是"要理解程序"的工具: 类型检查, 语义分析, 代码生成, C 转 C.

一条重要的设计决定是: **不为宏调用建语法节点**. 语法层消费展开流, 宏的原始写法由第 2 层保留, 宏到产物的对应由 provenance 提供. 放弃的是"在宏展开内部做外科式编辑"的能力. 这个决定及理由记录在 `AGENTS.md` 的 `已定边界` 一节.

## 2.4 层间契约

每一层都有明确的不变量. 消费者可以依赖这些不变量, 也可以据此判断某个需求该不该由库承担.

### 2.4.1 第 1 层的契约

- 对 `libcp_tokenize_file()` 和 `libcp_tokenize_buffer_len()` 的直接输出, 每个 token 的 `trivia` 加 `raw_loc` 按序覆盖 raw 文本的每一个字节. 唯一的例外是 `make_scan_buffer` 为保证扫描缓冲以换行结束而合成的那个换行, 它不属于文件, 不出现在 raw 坐标里.
- 文件输入时, 第一个 token 的前置 trivia 包含 BOM, 如果文件有 BOM. `libcp_tokenize_buffer*` 不做改写, BOM 会留在第一个 token 的拼写里, 调用者应自己剥离.
- 最后一个 token 的尾部 trivia 挂在 `TK_EOF` 上.
- `tokenize_*` 直接输出中的 `line_no` 是物理行号; 只有 `libcp_preprocess` 返回的流会叠加 `#line` 偏移. `file->lines` 始终给出物理行号.
- 词法错误经诊断回调报告, 公共入口返回 NULL.

契约只覆盖 `tokenize` 的直接输出. 宏粘贴, 字符串化, 内建宏产生的 token 是合成 token, 它们的 `trivia` / `raw_loc` 指向派生来源或合成缓冲, 不参与逐字节重建.

### 2.4.2 预处理的契约

- 输入是一条 token 链, 输出是另一条 token 链.
- 输入链会被原地改写: `next` 指针被拼接, 展开产物插入其中. 需要原始流或 CST 的消费者必须先取走.
- 输出的每个宏展开产物 token 都带 `prov` 链; 直接来自源码的 token (包括非 EOF token) 的 `prov` 为 NULL.
- 宏展开遵循 hideset 规则, 保证递归宏一定停止.
- 条件编译的未选中分支被丢弃, 不进入输出.
- `#include` 通过文件系统读取; 搜索路径表由内部 include 模块独占, 按 `USER` -> `AFTER` -> `SYSTEM` 的顺序查找.
- 错误经回调报告, 入口返回 NULL.

### 2.4.3 第 2 层的契约

- 输入必须是第 1 层的直接输出, 不能是预处理后的流.
- 解析是全函数: 任何输入都返回一棵树, 不报诊断, 不退出.
- 树的叶子序列与输入 token 序列逐指针相等.
- 叶子的 trivia 与拼写按序重建输入文件, 见 `libcp_cst_reconstruct`.
- 文法覆盖不了的跨度成为 `CST_UNPARSED`, 其子节点仍是已经建好的叶子, 不复制 token.
- 条件指令不求值, 宏不展开, 名字不绑定, 类型不计算.

### 2.4.4 第 3 层的契约

- 输入是预处理后的 token 链.
- 表达式节点不做类型计算. 大多数 `LibcpNode.ty` 在第 3 层为 NULL. 两个例外: 数值字面量 `ND_NUM` 带词法阶段的类型, `ND_TYPEDEF` 记录带它声明的类型. `ND_CAST` 与声明记录 `ND_DECL` / `ND_GVAR_DECL` / `ND_FUNCDEF` / `ND_ENUM_CONST` 的目标类型在 `ty_op`. 其余类型由第 4 层填.
- 名字不绑定. 标识符是 `ND_IDENT`, `var` 为 NULL.
- 常量不求值. `sizeof`, `_Alignof` 的结论不填.
- 声明以记录节点交给 sema: `ND_DECL`, `ND_GVAR_DECL`, `ND_FUNCDEF`, `ND_TYPEDEF`, `ND_ENUM_CONST`.
- 数组维度, `typeof` 操作数, 对齐表达式, 位域宽度都以"待补全"的字段挂在类型或节点上.
- 解析器只保留文法必需的语义反馈: 标识符是不是 typedef 名, tag 指向哪个类型.
- 语法错误经诊断回调报告, 入口返回 NULL. 空翻译单元也返回 NULL, 但 `libcp_context_failed` 为 false.

### 2.4.5 第 4 层的契约

- 输入是第 3 层的树, 原地标注.
- 输出是全局对象链 `LibcpObj *`, 每个函数和全局变量一项, 包含 `extern` 声明与 `__func__` 一类匿名对象.
- 树上的每个表达式节点都有 `ty`.
- 指针加减的操作数可接受性在此层判定: 裸 `+`/`-` 与下标的标注, 复合赋值 `+=`/`-=` 与自增自减 `++`/`--` 的 sema 期检查, 常量求值器共用同一谓词; 指针侧要求对象指针与整数操作数 (函数指针, flonum 与 struct 拒绝). 第 5 层可假定操作数已过接受性检查, 只做定类型与缩放整形.
- `%`, `&`, `|`, `^`, `<<`, `>>` 的操作数可接受性也在此层判定: 两个操作数都必须通过 `libcp_is_integer` (bool, char, short, int, long 与 enum); struct, union, 指针, 数组, 函数指示符, void 与 flonum 在标注期以 `invalid operands` 拒绝, 锚点是运算符 token, 移位的右侧同样受约束. 检查在常规算术转换之前, 针对原始操作数类型. 第 5 层可假定这些操作数已过接受性检查, 只做定类型与整形.
- `&` 操作数的左值分类也在此层判定: 复用第 4 层的左值分类, 沿逗号右式与 `_Generic` 选择结果找到失败叶子, 锚点是叶子自身的 token; 左值与函数指示符接受. 返回 struct/union 的调用, struct/union 赋值与条件表达式这三个 rvalue 形态是零变化归位的过渡态例外, 由 #82 删除; 显式 cast 与语句表达式不是 C11 左值, 不接受. 第 5 层可假定该检查已完成, 只做地址物化.
- `ND_IDENT` 被绑定成 `ND_VAR` 或 `ND_NUM`. 源码表达式位置的 `ND_STRING` 被改写成指向匿名全局的 `ND_VAR`. 这是第 4 层仅有的节点种类改写. 形状变化还有另外两类: 访问匿名成员时, 被访问节点与具名成员之间插入 `ND_MEMBER` 链并改写该节点的 `lhs`; 隐式转换以 `ND_CAST` 节点插入, 带 `is_implicit`. 第 4 层物化字符串 (例如 `INIT_STR` 初始化器) 时仍会创建保持 `ND_STRING` 种类的节点, 两种节点的 `decl.var` 都指向匿名全局.
- 声明记录保留在语句链里, 供消费者决定怎么展开. sema 不把记录变成语句.
- 编译期结论记录在节点字段上: `ND_SIZEOF` / `ND_ALIGNOF` 的 `value.val`, `ND_GENERIC` 的 `ctrl.generic_sel`, 内建类型谓词的 `value.val`.
- 隐式 cast 由 sema 插入, 带 `value.is_implicit = true`.
- 初始化器记录被解析成 `LibcpInitTree`, 指针放在 `decl.init_resolved`, 只读并保留到 reset. `decl.decl_init` 是第 3 层的忠实记录, sema 建好树后置 NULL. 消费者按 `children[0..child_count)` 递归; union 用 `mem`, 柔性节点看 `is_flexible`.
- 不做指针缩放, 不做复合赋值展开, 不做控制流标签, 不做临时槽. 这些是第 5 层的.

### 2.4.6 第 5 层的契约

第 5 层不是库. 它消费第 4 层的树, 自己做整形和发射. 它的存在证明第 4 层的产物足够支撑一个真实后端, 但不构成公共 API 承诺. 详见第 8 章.

## 2.5 生命周期与内存所有权

### 2.5.1 三态

```c
LibcpContext *ctx = libcp_context_new();   /* 建 */
/* ... 一个 TU 的工作 ... */
libcp_context_reset(ctx);                    /* 复用, 保留配置 */
/* ... 下一个 TU ... */
libcp_context_free(ctx);                     /* 销毁 */
```

- `libcp_context_new` 创建一个空 context. 默认安装预定义宏集. **不安装任何 include 搜索路径**, 系统头路径由消费者自己加.
- `libcp_context_reset` 逐个归还全部 per-TU 分配, 清空文件表, 宏表, 条件栈, 作用域和语义状态, 重新安装预定义宏, 重新应用记录下来的 `-D` / `-U` 操作. 保留 include 路径, 诊断回调和"是否启用预定义宏"的设置.
- `libcp_context_free` 在 reset 的基础上释放配置数组和 context 本身.

### 2.5.2 指针失效规则

**reset 之后, 该 context 返回过的所有指针立即失效**, 包括 token, file, AST 节点, 类型, Obj, CST 节点, 诊断消息字符串, 以及 per-TU 分配的宏名字字符串. 例外是 `libcp_version` 的字符串字面量与预定义宏表中的静态 `name` / 固定 `value`, 它们不随 reset 失效.

库不做悬垂指针检测. 消费者要么在 reset 前用完, 要么自己复制需要保留的数据. 诊断回调收到的 `filename` 和 `message` 也只保证到下一次 reset.

### 2.5.3 per-TU 分配与释放

一个 context 的每个 per-TU 对象都是一次独立的分配, 直接来自 `<libcp/allocator.h>` 的 `LIBCP_*` 宏:

- token, file, 各种数组
- AST 节点, 类型, 成员, 对象
- CST 节点与 children 数组
- 初始化器记录与初始化树
- 宏展开记录与 provenance 节点
- 诊断消息, 中间字符串

分配与释放:

- 每个块前有一个只含 `next` / `prev` 的链头部, 把块挂进 context 的登记链. 这不是池化: 库不做块切分, 不批量预分配, 嵌入方的分配器 (包括 arena) 是唯一的分配策略层.
- 分配器负责对齐; 头部尺寸按 `_Alignof(max_align_t)` 取整, 因此返回给调用方的指针对任意类型都对得上. `LibcpToken` 与 `LibcpNode` 内含 `long double`, 在 x86-64 上需要 16 字节对齐.
- `libcp_tu_calloc` 返回零初始化内存; `libcp_tu_realloc` 使用 `LIBCP_REALLOC`, 保留旧字节并清零超过 `old_size` 的尾部.
- 库不显式调用 `LIBCP_FREE`; `libcp_tu_realloc` 使用 `LIBCP_REALLOC`, 可能搬移块或归还旧块. `libcp_context_reset` 与 `libcp_context_free` 沿登记链逐块 `LIBCP_FREE`, 因此一个 TU 的分配仍然"一起活, 一起死".
- 不提供逐对象 free 的公共 API. 不做 per-phase arena.

这条设计是刻意的: 库的调用者不需要追踪每个对象的生命周期, 只需要在 TU 边界 reset; 嵌入方也不必面对库内 arena 与其自有 arena 的嵌套.

## 2.6 错误模型

### 2.6.1 诊断回调

```c
typedef struct libcp_diagnostic {
  const char *filename;   /* 可能为 NULL */
  int line;               /* 可能为 0 */
  int column;             /* 可能为 0 */
  LibcpDiagnosticSeverity severity;
  const char *message;
  const struct libcp_token *tok;       /* 锚点 token; 无位置错误为 NULL */
  const struct libcp_macro_prov *prov; /* 该 token 的宏展开链; 源 token 为 NULL */
} LibcpDiagnostic;

typedef void (*LibcpDiagnosticFn)(void *user, const LibcpDiagnostic *);
```

`tok` / `prov` 只在 token 锚定的诊断上有意义; 默认处理器忽略它们, 打印结果不变.

注册方式:

```c
libcp_context_set_diagnostic(ctx, on_diagnostic, user);
```

- 注册回调后, 库不向 stderr 打印任何东西. 例外是 `libcp_expansion_verify` 的违规报告: 它直接写 stderr, 不受诊断回调和 `failed` 影响.
- 没有注册回调时, 默认处理器有两种输出: token 锚定的诊断 (`verror_at`) 打印 `file:line: 源码行` 与插入符; `libcp_error` 一类无位置的诊断只打印消息一行.
- `error()` 一类没有位置的错误, `filename` 为 NULL, `line` 和 `column` 为 0. 例如文件打不开.

### 2.6.2 返回与展开

每个会报告错误的公共入口都是一个错误边界:

- 错误经回调报告后, 库 longjmp 回消费者发起调用的那层公共入口; 嵌套的公共入口只弹掉自己的 frame, 不拦截错误.
- 入口返回自己的失败值: 指针函数返回 NULL, `bool` 函数返回 false, `void` 函数直接返回.
- context 的 `failed` 标志置位, 直到 reset.

例外是返回式入口 `libcp_diagnostic_report`: 它走同一条报告路径, 报告后返回调用者, 错误情形下自行把 `failed` 置位. 它用于库外后端已经能自行处理错误, 不需要 unwind 的路径.

`libcp_context_failed(ctx)` 是判断"上一次调用是成功还是出错"的可靠方式. 返回 NULL 本身不一定是错误: 空翻译单元的 `libcp_parse` 也返回 NULL, 但 `failed` 为 false.

一旦出错, context 处于不一致状态. 库不保证部分树可用. 复用前必须 reset.

### 2.6.3 警告

警告走同一个回调, `severity` 为 `LIBCP_DIAG_WARNING`. 警告不中断流程, 不设置 `failed`. 当前包括数组初始化器的 excess elements, 预处理指令行尾的多余 token, 以及被忽略的 `cleanup` 属性等.

## 2.7 线程模型

契约是三句话:

1. **一个 context 只能在一个线程里使用**, 不能两个线程同时调用同一个 context.
2. **不同 context 可以在不同线程并存**.
3. **同一线程可以嵌套调用公共入口**.

实现方式是显式传参: 每个直接或传递地触碰 per-TU 分配, 诊断, 格式化, 容器分配或 context 字段的内部函数都以 `LibcpContext *ctx` 作为首参, 由公共入口把自己的 context 传下去. 库层没有线程局部指针, 也没有 `libcp_ctx()` 访问器. `make check-context` (即 `test/context-audit.sh --strict`) 是这条契约的机械闸门, 但它只看隐式上下文可能出现的形态, 不审计函数签名: 它确认库源码与公共头里没有 accessor 名, 库内没有线程局部声明, `codegen.c` 与 `main.c` 不引用 accessor, `codegen.c` 没有 `cg_ctx` 也没有文件域 `LibcpContext *`, 且 `.a` 里没有 accessor 符号. 首参约定本身靠评审与实现惯例, 不由该脚本验证.

这意味着:

- 你不能在一个 context 上并发.
- 你可以在线程 A 创建 context, 在线程 B 使用它, 只要不同时用.
- 你可以在同一线程交替使用多个 context: 每次公共入口只认自己收到的那个指针.
- 诊断回调里创建, 配置, 使用并释放另一个 context 是安全的; 外层 `raise_error` 用的是外层 context 自己的 frame, 不依赖任何全局状态.

`libcp_context_new`, `reset` 和 `free` 只操作自己的 context, 不修改任何全局指针.

## 2.8 如何选择层

按需求从低到高选, 不要为了"以后可能用得上"直接上第 4 层. 越高层, 内存和输入约束越多.

```text
要保留注释/空白/宏/未选中分支?
  是 -> 第 1 层 + 第 2 层
  否 -> 要继续

要只做语法模式匹配, 不需要类型?
  是 -> 第 3 层
  否 -> 要继续

要类型, 名字绑定, 常量, 结构体布局?
  是 -> 第 4 层
  否 -> 回到上一层

要自己生成代码?
  是 -> 第 4 层 + 自己的后端
```

几个具体判断:

- **只想拿 token**: 第 1 层. 不要预处理, 否则宏会消失.
- **想重排空白但保留注释**: 第 2 层. 不要用第 3 层, 第 3 层没有注释.
- **想改写某个函数体但保留其他字节**: 第 2 层定位 span, 再手工替换. 第 3 层可以用 `libcp_node_source_range` 取子树锚点 token 的起止, 但 CST 节点本身仍没有 `start` / `end` 字段.
- **想知道一个表达式的类型**: 第 4 层. 但注意第 4 层会改写源码表达式位置的 `ND_IDENT` / `ND_STRING`, 并在匿名成员访问处插入 `ND_MEMBER` 链; 需要原始形状就先复制或先 dump.
- **想追踪宏**: 预处理 + provenance. 不要指望语法树上有宏调用节点.

## 2.9 参考消费者

仓库里的编译器由两个文件组成, 不是库的一部分:

- `main.c` 是驱动器: 命令行解析, 文件调度, `-E` / `-S` / `-c` 模式, 链接器调用, 以及若干只读调试通道.
- `codegen.c` 是 x86-64 代码生成器: 整形遍加发射器, 直接消费第 4 层的树.

驱动器的 `cc1()` 展示了库的标准用法:

```c
LibcpToken *tok = libcp_tokenize_file(ctx, path);
tok = libcp_preprocess(ctx, tok);
LibcpNode *ast = libcp_parse(ctx, tok);
LibcpObj *prog = libcp_sema(ctx, ast);
codegen(ctx, prog, out);
```

其中 `codegen()` 是驱动器自己的函数(声明在 `driver.h`), 不属于库 - 库的产物到第 4 层为止.

只读通道在 `cc1()` 里早退, 不写目标文件, 不调用汇编器:

| 通道 | 层 | 作用 |
|---|---|---|
| `-dump-tokens` | 第 1 层 | 打印原始 token 与 trivia |
| `-reconstruct` | 第 1 层 | 按 token 流重建原始字节 |
| `-dump-cst` | 第 2 层 | 打印 CST 树 |
| `-reconstruct-cst` | 第 2 层 | 按 CST 叶子重建原始字节 |
| `-verify-cst` | 第 2 层 | 校验叶子与 token 流逐指针相等 |
| `-dump-expansions` | provenance | 打印每个产物 token 的展开链 |
| `-verify-expansions` | provenance | 校验展开链的不变量 |
| `-dump-ast` | 第 3 层 | 打印忠实语法树, 在 sema 之前早退 |

这些通道是理解库行为的最好工具. dump 的实现属于库 (`libcp/src/dump.c`): 驱动只做选项解析, 阶段选择与 `-o` / stdout 选择, 并通过 `libcp_token_dump` / `libcp_ast_dump` 调用; 四种 dump 的文本格式都是公共契约, 分别由 `test/trivia.sh`, `test/ast.sh`, `test/cst.sh` 与 `test/expand.sh` 逐字节锁定. 只读通道路由的单一事实来源是驱动器里的一张通道表 (每行含选项名, 通道与停止层): `parse_args()` 扫表登记, `cc1()` 按停止层分派早退, `main()` 的路由条件由停止层派生.

驱动器还提供 `-h` / `--help`, 打印按类别分组的全部选项 (模式, 预处理, 依赖, 链接, 代码生成, 兼容性, 只读通道与内部选项). 该输出是选项清单的权威位置; 选项的解析与行为由 `main.c` 与 `test/driver.sh` 锁定.

依赖文本 (`-M` / `-MD` / `-MMD` / `-MF` / `-MT` / `-MQ` / `-MP`) 由驱动器生成, 不属于库. `-MMD` 省略 `SYSTEM` 与 `AFTER` 目录中的头文件, `USER` (`-I`) 目录中的头文件仍然列出; 分类只查公共的 `libcp_context_include_is_system`, 驱动器不保存系统目录快照.

树外消费者 `test/outside/consumer.c` 不是参考消费者的一部分: 它是公共 seam 的验收闸门, 只包含公共头并链接 `libcp.a`, 完成一次真实整形与 x86-64 发射, 并走通诊断回调. 它不进入 `all`, 不安装, 不链接 `codegen.c`; `test/outside.sh` 把公共头复制到临时目录作为唯一 include path, 由 `make test` 与 `make test-stage2` 用默认或 stage2 归档各跑一遍, 并与 `test/public-api.sh` 共用 `test/public-api.deny`. 见 10.8 与 10.9.

## 2.10 目录与文件地图

```text
libcp/
  include/libcp/
    libcp.h        伞头, 唯一需要 include 的文件
    allocator.h     构建期可替换的分配器宏: LIBCP_DEFAULT_ALLOCATOR 或全部四个 LIBCP_* 宏, 只在重编库时生效
    context.h        context, 诊断回调, 配置, base file, 预定义宏
    diagnostic.h     LibcpDiagnostic 与 severity
    token.h          LibcpToken, LibcpFile, 第 1 层入口, token dump, input file 枚举与 synthetic 判定
    preprocess.h     libcp_preprocess
    provenance.h     宏展开访问器与两个只读通道
    cst.h            第 2 层: LibcpCstKind, LibcpCstNode
    ast.h            第 3/4 层: LibcpNode 与 LibcpNodeFamily, LibcpType, LibcpObj, 初始化器, 类型种类, AST dump
    backend.h        后端支持面: 节点构造, LibcpBuiltinType, 类型标注, 标签引用, 唯一名与诊断
    sema.h           libcp_sema
  src/
    tokenize.c       词法, trivia, 诊断格式化
    source.c         源坐标: LibcpFile 构造, 扫描缓冲, raw / 扫描偏移 / 物理行换算, synthetic 判定, input file 表
    include.c        include 搜索: 路径表 (path + origin), 搜索顺序与缓存, 系统目录判定, per-file 续查, reset / free 语义
    preprocess.c     指令, 宏展开, provenance 记录; include 只提交解析请求
    provenance.c     展开链的 dump / verify
    cst.c            lossless CST 的建树, dump, verify
    dump.c           第 1 层 token 与第 3 层 AST 的只读 dump (公共入口)
    parse.c          递归下降解析器
    sema.c           名字解析 (resolve pass), 作用域与声明, 全局扫描
    sema-eval.c      常量求值器 (resolve 与标注 pass 及 `#if` 共用)
    sema-objects.c   对象创建, 绑定与节点构造的公共实现
    sema-type.c      类型补全与聚合布局
    sema-init.c      初始化器解析
    sema-data.c      全局数据序列化
    sema-annotate.c  标注 pass: 节点定型, 隐式转换, 接受性与左值检查, 成员解析与泛型选择
    sema-check.c     独立一趟的控制流检查 (游离的跳转与未声明的标签)
    range.c          libcp_node_source_range: AST 子树锚点 token 范围
    type.c           类型构造器与谓词
    lib.c            facade, context, per-TU 分配, 诊断边界
    hashmap.c        开放寻址的字节串键哈希表 (宏表 / pragma once / include guard)
    strings.c        字符串辅助
    unicode.c        UTF 编码
    libcp.h        内部伞头, 不对外
main.c               驱动器, 参考消费者
codegen.c            x86-64 代码生成器, 参考消费者
driver.h             驱动器内部头
driver-util.h        驱动器共用工具 (格式化与致命诊断)
tools/fmt.c          CST formatter MVP (make fmt-tool, 不安装)
tools/c2c.c          C 转 C 打印器 (make c2c, 仅测试回归闸门)
tools/asm-diff.sh    汇编等价性闸门 (make asm-diff BASE=<ref>)
bench/               前端分阶段 benchmark (make bench-tool / make bench)
docs/                库文档, 入口 docs/README.md
test/                测试, 见第 10 章
include/             chibicc 自举头文件, 通过 -Iinclude 使用
Makefile             构建, 测试与安装入口
README.md            上游风格的项目说明
AGENTS.md            仓库规范与执行流程
Dockerfile           amd64 测试环境
libcp.pc.in          pkg-config 模板
LICENSE              许可证
```

公共头只包含标准头和彼此, 不包含 `libcp/src/libcp.h`, 不声明内部函数, 不定义 `_POSIX_C_SOURCE`, 不包含 `glob.h` 或 `sys/wait.h`. 每个公共头都能单独用 `cc -std=c11 -fsyntax-only -Wall -Wextra` 编译. 这条卫生规则由 `test/public-api.sh` 锁定.

驱动器一侧的边界更具体: `main.c`, `codegen.c`, `driver.h` 与 `driver-util.h` 只包含 `<libcp/libcp.h>`. Makefile 的 `LIB_CFLAGS` 为库对象提供公共与内部 include, `DRIVER_CFLAGS` 只为驱动器对象提供公共 include; `test/driver-seam.sh` 检查四个文件不含内部 include, 并用只含公共头的临时目录重编驱动器对象. 内部伞头因此只服务库实现, 不是消费者 seam.
