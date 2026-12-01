# 08 第 5 层: x86-64 codegen 参考消费者

## 8.1 作用与位置

第 5 层是 `codegen.c`, 把第 4 层的标注树翻译成 x86-64 System V 汇编. 它**不属于库**:

- 不在 `libcp.a` / `libcp.so` 里.
- 不导出公共函数.
- 不承诺 API 稳定性.
- 只支持 x86-64 Linux (GAS 语法, ELF 目标).

它的价值有两个:

1. 它是 `chibicc` 二进制的后半段, 让仓库能自举.
2. 它是一个完整的"如何消费第 4 层"的参考实现.

如果你要写自己的后端, 第 5 层可以当范例读, 但不要依赖它的内部结构.

## 8.2 为什么代码生成不在库里

代码生成必然包含大量后端假设:

- 调用约定.
- 栈帧布局.
- 寄存器分配.
- 数据段与重定位格式.
- 标签命名.
- 指令选择.

这些假设对库的其他消费者没有意义. 更重要的是, 把它们放进库会反向污染第 4 层: 语义分析会开始"顺手"生成后端需要的形状, 例如指针缩放, 临时槽, 语句重排.

本库的分界是:

- 库层只做标注和语义结论.
- 后端需要的形状改写, 由后端自己做.

第 5 层的整形遍就是这个原则的体现: 它住在 `codegen.c`, 不在第 4 层的任何 sema TU.

## 8.3 输入与输出

输入:

- `LibcpObj *prog`: `libcp_sema` 返回的全局对象链.
- 每个函数的 `body`: 标注树.
- 每个全局变量的 `LibcpObj.init_data` / `LibcpObj.rel`: 已序列化的数据.

输出:

- GAS 语法的 x86-64 汇编文本, 写到 `FILE *out`.
- 包含 `.file`, `.data`, `.text`, `.globl`, 符号, 重定位.

入口:

```c
void codegen(LibcpContext *ctx, LibcpObj *prog, FILE *out);
```

`codegen` 不是公共 API. 它声明在驱动器内部头 `driver.h`, 只被 `main.c` 使用.

## 8.4 两阶段结构

`codegen` 分两步:

```c
void codegen(LibcpContext *ctx, LibcpObj *prog, FILE *out) {
  output_file = out;

  int file_count = libcp_context_input_file_count(ctx);
  for (int i = 0; i < file_count; i++) {
    LibcpFile *file = libcp_context_input_file_at(ctx, i);
    println("  .file %d \"%s\"", file->file_no, file->name);
  }

  shape(ctx, prog);

  verify_shaping(ctx, prog);

  assign_lvar_offsets(prog);
  emit_data(prog);
  emit_text(ctx, prog);
}
```

1. **整形遍**: `shape(prog)` 改写树, 分配标签, 建临时槽.
2. **不变量检查**: `verify_shaping(prog)` 在整形出口扫描六条不变量的终态, 违反即以 internal compiler error 终止.
3. **发射**: `assign_lvar_offsets`, `emit_data`, `emit_text`.

顺序不能换: 发射器读的标签字段和槽必须已经就位.

## 8.5 整形遍

### 8.5.1 六条不变量

整形遍按以下 6 条不变量运行 (编号与短名与 `codegen.c` 文件头共引):

1. **postorder** (后序): 子节点先整形, 再改写父节点. 外层改写可以依赖内层已完成.
2. **label-order** (前序取标签): `while` / `do` / `for` / `switch` 在进入子树之前先取得自己的标签, 因此整形中新建的循环也能拿到自己的标签.
3. **per-fn-slots** (每函数上下文): 改写创建的临时槽追加到当前函数的 locals, 并且都在 `assign_lvar_offsets` 之前存在.
4. **no-reentry** (不重入): 整形新建的子树在构造时即已是整形后的形态, 不再走一遍; 树里没有能把遍历引回去的别名.
5. **shape-once** (只访问一次): 嵌套函数的函数体只从程序列表整形恰好一次, 不从宿主函数体进入.
6. **init-explicit** (初始化器走显式路径): 解析后的初始化器树由 `shape_init_exprs` 显式遍历, 不靠节点字段递归.

### 8.5.2 整形遍做什么

| 项 | 处理 |
|---|---|
| `while` / `do` / `for` | 分配 break 和 continue 标签 |
| `switch` | 分配 break 标签, 收集 case 链 |
| `case` | 分配唯一标签, 挂进 `case_` 链 |
| `label` | 分配唯一标签, 收集到函数标签表 |
| `goto` / `ND_LABEL_VAL` | 留给 `resolve_label_refs`, 与 label 配对并写入 `unique_label` |
| `for` 的 init 链 | 多于一条语句时包成 `ND_BLOCK`, 适配发射器的单语句 init 槽 |
| 声明记录链 | `shape_chain` 摘除 `ND_TYPEDEF` / `ND_ENUM_CONST` / `ND_GVAR_DECL` / `ND_FUNCDEF`; `ND_DECL` 原位保留 |
| VLA 声明 | `expand_decl` 展开成尺寸计算, `alloca` 与初始化链 |
| 复合赋值 `assign.op != 0` | `to_assign` 改写成读改写, 处理成员和原子形式 |
| `ND_INCDEC` | 改写成复合赋值; 后缀形式再用 `new_add(..., -addend)` 反向加减并 cast |
| 结构体/联合返回值调用 | 建 `ret_buffer` 临时槽 |
| VLA 的 `sizeof` | 改写成计算并读取尺寸变量的逗号表达式 |
| 复合字面量 | 改写成初始化逗号加隐藏对象引用 |
| `_Generic` | 只整形被选中的关联表达式 |
| `ND_COND` | 只递归, 不改写. `ctrl.is_elvis` 由发射器无槽处理 |

### 8.5.3 整形遍不做什么

- 普通 `ND_ADD` / `ND_SUB` 与 `ND_SUBSCRIPT` 不在这里缩放. 发射器的 `new_add` / `new_sub` 在发射点缩放普通算术, `gen_addr` 在算 `p[i]` 地址时就地缩放.
- `op=` 与 `++` / `--` 的指针操作数在整形遍经 `new_add` / `new_sub` 缩放; 发射器对这些已整形的节点不再重复缩放.
- 不交换 `>` / `>=`. 发射器处理.
- 不把 `while` 改成 `for`. 发射器按 `ND_WHILE` 发射.
- 不展开普通声明初始化链. 发射器在 `gen_stmt(ND_DECL)` 就地摊开.
- 不处理 `break` / `continue` 的跳转. 发射器用环境标签栈.
- 不把 elvis 建成临时槽.

### 8.5.4 标签命名

标签名形如 `.L..N`. 编号来自 `LibcpContext` 里的 `unique_name_id` 计数器 (不是全局变量):

- 第 4 层物化匿名对象时用这个计数器, 例如字符串全局.
- `codegen` 的整形遍在分配每个标签时调用 `libcp_context_take_unique_name(ctx)`, 取到即消耗. 入口不预取号, 因此后端发出的号不会与库下一次会发出的号重叠; 整形与发射期间没有别的取号者, 标签编号就是计数器从当前位置开始的连续值.
- 发射器另有 `.L.begin` / `.L.else` / `.L.end` / `.L.false` / `.L.true` / `.L.return` 与 `count()` 产生的数字局部标签.

格式是 load-bearing 的: 快照闸门是逐字节 diff, 改前缀或编号规则会让所有相关快照非空.

### 8.5.5 私有状态

第 5 层需要 per-node / per-type / per-obj 的状态:

- 标签字段.
- `is_lowered` 标记.
- `pass_by_stack`.
- `ret_buffer`.
- case 链.
- `CgObj.offset`.
- `CgObj.stack_size`.
- `CgType.vla_size`.

这些字段不在公共 `LibcpNode` / `LibcpObj` / `LibcpType` 里, 而是保存在 `codegen.c` 的私有指针键哈希表中 (每个 4096 桶):

- `CgNode`: 按 `LibcpNode *` 查.
- `CgObj`: 按 `LibcpObj *` 查.
- `CgType`: 按 `LibcpType *` 查.

这是库化线 L1 的成果: 公共 IR 只保留源码和语义字段. 消费者不会看到后端状态.

## 8.6 发射

### 8.6.1 数据

`emit_data` 遍历 `prog`:

- 跳过非定义和函数.
- 暂定定义在默认 `-fcommon` 下输出 `.comm`.
- 有初始化数据的定义输出 `.data` / `.tdata`, 对齐, 标签, 类型, 大小与字节.
- 没有初始化数据的定义输出 `.bss` / `.tbss`, 用 `.zero` 保留空间.
- 处理 `LibcpObj.init_data` 和 `LibcpObj.rel`.

### 8.6.2 文本

`emit_text` 遍历 `prog`:

- 跳过非函数和非定义.
- 跳过 `is_live == false` 的 `static inline` 函数, 它们没有调用者, 不发射代码.
- 对每个函数输出序言, 栈帧, 参数保存, 函数体, 尾声.
- 函数体由 `gen_stmt` / `gen_expr` 递归发射.

`gen_expr` 在入口把忠实的 `ND_ADD` / `ND_SUB` 替换成 `new_add` / `new_sub` 的产物. 两个工厂的职责不同:

- `new_add`: 给操作数定型; 数值相加直接建节点; 把 `num + ptr` 规范化为 `ptr + num`; 对 `ptr + num` 按元素大小缩放.
- `new_sub`: 给操作数定型; 数值相减直接建节点; `ptr - num` 按元素大小缩放 (VLA 基类型用声明期算好的运行时大小); `ptr - ptr` 先取字节差, 再按元素大小做有符号除法 (VLA 基类型同样用运行时大小).

两者都把产物记在私有 `CgNode.is_lowered`. invalid operands 检查不在这里: 操作数可接受性由第 4 层统一判定, 第 5 层可假定操作数已过检查 (`docs/02-architecture.md` 2.4.5), 两个工厂只做定类型与缩放整形. 发射器只整形没有标记的节点, 也就是第 3/4 层留下的忠实节点.

### 8.6.3 发射点就地处理

| 源码形态 | 发射处理 |
|---|---|
| `p[i]` | `gen_addr` 按指针加下标算地址, 缩放就地做 |
| `p->x` | 带 `access.arrow_tok` 时 `gen_expr` 取指针值, 再加成员偏移; `.` 形式走 `gen_addr` 取操作数地址 |
| `a > b` / `a >= b` | 二元尾部换序, 用小于/小于等于指令 |
| `a ?: b` | 无临时槽, 测试值留在寄存器 |
| `while` | `gen_stmt` 按循环发射 |
| `break` / `continue` | 发射侧环境标签栈 |
| `int x = e;` | `gen_stmt(ND_DECL)` 就地摊成初始化链 |
| `((struct S)s).x` | 同型 struct/union 显式 cast 在 `gen_addr` 里是空操作, 直接取操作数留在 `%rax` 的地址; 跨类型 cast 不是无操作, 报 `not an lvalue` (ticket #85; 转换本身的检查归 #91) |
| `({ s; }).x` | 语句表达式的最后一条表达式语句已把 struct/union 值的地址留在 `%rax`, `gen_addr` 直接取用; `&` 不接受语句表达式, 它不是 C11 左值 (归 #82) |
| `p + 1` | `gen_expr` 顶部 `new_add` 缩放 |

### 8.6.4 目标平台假设

- x86-64 System V ABI.
- GAS 语法.
- ELF 目标.
- Linux 路径: 驱动器硬编码 `/usr/lib/x86_64-linux-gnu`, `/usr/include/x86_64-linux-gnu` 等.
- 调用 PATH 中的 `as` 和 `ld`; crt / libgcc 位置与 `-L` 搜索路径由驱动器硬编码.
- 不支持 `-g` 一类的调试选项: `-g` / `-O*` / `-W*` 被接受但忽略, 不生成调试信息. 仍总会发射 `.file` / `.loc` 行号信息, 因此汇编与目标文件带行号节.
- 不做优化.

在非 x86-64 Linux 宿主 (例如 macOS) 上可以构建 `chibicc`, 也能输出汇编文本 (`-S`), 但生成的汇编不能在本机汇编或运行. 完整测试在 Linux 容器里跑.

## 8.7 阶段产物与用途

### 8.7.1 产物

- **汇编文本**: GAS 语法的 x86-64 汇编, 包含 `.file`, `.data`, `.text`, 符号与重定位.
- **整形后的内存树**: 标签, 临时槽, 展开后的复合赋值和自增自减. 它只存在于本次发射过程, 不写回文件, 也不是公共产物.
- **可执行文件**: 驱动器调用 `as` 和 `ld` 后才产生, 不是 `codegen` 的直接输出.

### 8.7.2 可以做什么

- **参考后端**: 证明第 4 层的树足够支撑一个真实代码生成器.
- **自举**: `make test-stage2` 用 chibicc 编译自己.
- **汇编检查**: `-S` 输出汇编文本, 用于人工检查或快照比较.

### 8.7.3 不能做什么

- 不能作为公共 API 被第三方链接.
- 不能生成非 x86-64 目标.
- 不能提供优化选项或完整的调试信息 (只发射 `.file` / `.loc` 行号信息), 也不保证稳定输出.
- 不能保证汇编形状在版本间不变.

## 8.8 对第三方开发者的含义

### 8.8.1 写自己的后端

如果你要用第 4 层做自己的代码生成器, 需要处理:

- `LibcpObj` 链, 过滤 `is_definition`.
- `LibcpNode` 的公共头与十个字段族; 用 `libcp_node_family` 判断该下降哪些子节点, 不要读取非活动族.
- 声明记录 `ND_DECL` / `ND_GVAR_DECL` / `ND_FUNCDEF` / `ND_TYPEDEF` / `ND_ENUM_CONST` 仍在语句链上.
- 忠实节点: `ND_SUBSCRIPT`, `ND_WHILE`, `ND_GT`, `ND_GE`, `ND_INCDEC`, 带 `assign.op` 的 `ND_ASSIGN`, `ND_COMPOUND_LITERAL` 带隐藏对象, `ND_LABEL_VAL` 带标签引用. 字符串必须同时处理源码表达式改写后的 `ND_VAR` 与物化时保留的 `ND_STRING`, 两者的 `decl.var` 都指向匿名全局对象.
- 需要自己决定: 指针缩放, 复合赋值展开, 自增自减, 控制流标签, 临时槽, 初始化器展开.
- 初始化数据: `LibcpObj.init_data` / `LibcpObj.rel`.
- 函数体: `LibcpObj.body`.
- 局部对象: `LibcpObj.locals`.

仓库的 `codegen.c` 是一个完整例子, 但它不是 API. 读它可以, 链接它不行.

### 8.8.2 不要依赖的字段

- `LibcpNode` / `LibcpObj` / `LibcpType` 上的后端字段已经移走. 不要试图在公共结构里找 `offset`, `stack_size`, `brk_label`, `unique_label`, `vla_size`.
- 不要依赖 `.L..N` 的编号.
- 不要依赖汇编的具体形状. 快照测试锁定的是仓库自己的行为, 不是库的承诺.

### 8.8.3 只想检查汇编

如果只需要看编译器生成的汇编文本:

```sh
./chibicc -S input.c -o input.s
```

`-S` 只做前端加代码生成, 不调用 `as` / `ld`, 在非 x86-64 Linux 宿主上也能跑 (前提是预处理能找到所需头文件). 生成的汇编不能在该宿主上汇编.

## 8.9 边界与已知限制

- **不是库的一部分**. 不导出, 不稳定, 不支持非 x86-64.
- **没有优化**. 生成的代码比 GCC 慢, 这是设计选择.
- **没有 `-g` 调试选项**. 仍会发射 `.file` / `.loc` 行号信息, 但不是完整的调试信息.
- **只支持 x86-64 Linux**. 其他目标要自己写后端.
- **依赖驱动器路径**. `as` / `ld` 按 PATH 解析, 不写死; crt, libgcc 位置和 `-L` 搜索路径硬编码.
- **快照测试锁定内部形状**. 修改发射顺序会破坏快照, 这是有意的回归保护.
- **整形遍有 6 条不变量**. 修改时必须遵守, 否则树会进入不一致状态.
