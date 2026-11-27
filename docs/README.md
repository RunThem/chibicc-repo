# libcp 文档

`libcp` 是 chibicc 的 C 前端库. 本文档面向要在自己的软件里嵌入 C 词法, 预处理, 语法树或语义分析能力的第三方开发者, 说明这个库的设计, 分层, 每一层的产物与用法, 以及当前版本的真实缺陷.

本文档不是公共头的替代品. 公共头是最终事实来源, 位于 `libcp/include/libcp/`, 入口是 `<libcp/libcp.h>`. 当文档与头文件冲突时, 以头文件为准, 并应该把文档当作缺陷修掉.

## 版本与状态

- 库版本: `0.3.0` (`LIBCP_VERSION`, `libcp_version()`).
- 文档对应的代码基线: `integ/spec31` 集成线 2026-11-26 的提交 `8c3c895`.
- 2026-10-23 库从 `libchibicc` 改名为 `libcp`: 包名, 头路径 (`<libcp/...>`) 与符号前缀 (`libcp_` / `Libcp` / `LIBCP_`) 一起改; 二进制仍叫 `chibicc`, `__chibicc__` 预定义宏不变, 行为零变化. 记录见 Git 历史.
- 路线图阶段 5, 即库边界固化, 已完成: 公共头拆分, 不透明 context, per-TU 分配生命周期, 诊断回调, `libcp.a`, Linux 下的 `libcp.so`, install 与 pkg-config, 以及公共函数白名单, 都有测试闸门. 白名单在阶段 5 是 32 个函数, L5 后 38 个, 0.2.0 起 39 个, 后端支持面 (`backend.h`) 追加 17 个, 源坐标追加 4 个, 子节点枚举追加 2 个, include 搜索追加 3 个, dump 追加 2 个, 归属逻辑坐标追加 1 个, 当前 68 个.
- 阶段 6, 即 L5 产品化验证, 已于 2026-10-25 完成: `tools/fmt.c` 是库的第一个真实消费者 (宿主二进制由 `make fmt-tool` 构建, 自举测试另建 `stage2/fmt`; 两者都不进 `all` / `install`), AST 源码范围由 `libcp_node_source_range` 提供, `LibcpDiagnostic` 带 `tok` / `prov` 诊断展开点. 第 11 章列出仍然存在的边界, 例如 CST 内部节点没有 `start` / `end`, 以及没有随安装发布的 formatter 或 C 转 C 工具.
- 阶段 7, 即公共 seam 对树外消费者可用, 已于 2026-11-25 完成: 后端支持面, 子节点枚举, include 搜索 owner, token / AST dump, 源坐标与 typed 初始化器都进入公共头; 仓库自带的驱动器 (参考消费者) 与树外验收都只包含公共头, 构建标志与 `test/driver-seam.sh` 锁住这条边界.
- 只承诺源码兼容, 不承诺 ABI. 公共结构体字段直接暴露, 换字段就是换版本.
- 演进约定: 文档与代码同一个提交更新 - 改到公共 API, 安装布局或可观察行为时, 同一提交改对应章节; `LIBCP_VERSION` 提升时做一次全量校对并刷新上面的基线行. 基线行记录的是最后一次校对的提交, 不是文档的唯一适用版本.

## 建议阅读路径

第一次接触这个库:

1. 读 [01 库概览](01-overview.md), 弄清它是什么, 不是什么.
2. 读 [02 架构与分层](02-architecture.md), 建立五层模型.
3. 读 [09 API 参考与用法](09-api-reference.md), 把最小管线跑通.

要写一个具体工具:

- 格式化, 重构, 保留注释: [03 Token 层](03-layer1-token.md) 与 [05 CST 层](05-layer2-cst.md).
- C 转 C, 语法级 lint: [06 语法层](06-layer3-parse.md).
- 类型相关分析, 符号表, 数据布局: [07 语义层](07-layer4-sema.md).
- 宏展开追踪: [04 预处理与 provenance](04-preprocess.md).

要修改库本身:

- 先读 [02 架构与分层](02-architecture.md) 与 [11 缺陷与边界](11-limitations.md), 再读 [12 工程阶段史](12-project-stages.md).
- 历史计划与执行记录已随 `plans/` 于 2026-11-24 删除, 只保留在 Git 历史中; 当时的记录不代表当前 API.

## 目录

| 编号 | 文件 | 内容 |
|---|---|---|
| 00 | [README.md](README.md) | 索引, 阅读路径, 约定 |
| 01 | [01-overview.md](01-overview.md) | 库的定位, 目标, 设计原则, 适用与不适用场景, 术语 |
| 02 | [02-architecture.md](02-architecture.md) | 五层架构, 横切的预处理, 生命周期, 错误模型, 线程模型 |
| 03 | [03-layer1-token.md](03-layer1-token.md) | 第 1 层: token 流与 trivia, 逐字节重建 |
| 04 | [04-preprocess.md](04-preprocess.md) | 预处理与宏展开 provenance |
| 05 | [05-layer2-cst.md](05-layer2-cst.md) | 第 2 层: lossless CST |
| 06 | [06-layer3-parse.md](06-layer3-parse.md) | 第 3 层: 忠实语法 AST |
| 07 | [07-layer4-sema.md](07-layer4-sema.md) | 第 4 层: sema 标注树 |
| 08 | [08-codegen.md](08-codegen.md) | 第 5 层: x86-64 codegen 参考消费者 |
| 09 | [09-api-reference.md](09-api-reference.md) | 公共 API 逐项说明, 完整示例, 常见配方 |
| 10 | [10-build-install.md](10-build-install.md) | 构建, 安装, 链接, 测试闸门 |
| 11 | [11-limitations.md](11-limitations.md) | 缺陷, 限制, 坑, 规避方式 |
| 12 | [12-project-stages.md](12-project-stages.md) | 工程阶段史与每个阶段的产物 |

## 五分钟跑通

下面的程序验证过可以编译并运行. 输入是内存里的字符串, 不需要文件.

```c
#include <libcp/libcp.h>
#include <stdio.h>

static void on_diagnostic(void *user, const LibcpDiagnostic *d) {
  (void)user;
  fprintf(stderr, "%s:%d:%d: %s\n",
          d->filename ? d->filename : "<input>", d->line, d->column,
          d->message);
}

int main(void) {
  LibcpContext *ctx = libcp_context_new();
  libcp_context_set_diagnostic(ctx, on_diagnostic, NULL);

  char *src = "int square(int x) { return x * x; }\n";

  LibcpToken *tok = libcp_tokenize_buffer(ctx, "<demo>", src);
  tok = libcp_preprocess(ctx, tok);
  LibcpNode *ast = libcp_parse(ctx, tok);
  LibcpObj *prog = libcp_sema(ctx, ast);

  for (LibcpObj *o = prog; o; o = o->next)
    if (o->is_function)
      printf("global: %s, function=%d\n", o->name, o->is_function);

  libcp_context_free(ctx);
  return 0;
}
```

在仓库根目录构建并运行:

```sh
make libcp.a
cc -std=c11 -Ilibcp/include demo.c libcp.a -o demo
./demo
```

预期输出:

```text
global: square, function=1
```

## 约定

- 本文里的"层"指中间表示层, 即第 1 到第 5 层; "阶段"指工程实施阶段, 即路线图里的阶段 0 到 6 以及若干附加线. 两者不是同一个概念.
- 代码路径一律相对于仓库根目录.
- `ctx` 指 `LibcpContext *`.
- "TU" 指一个翻译单元. 一个 context 服务一个 TU.
- 文中所有 API 名称与 C 标识符保留英文原文.
- 文档里的示例最小化到能独立编译, 省略的错误处理会在正文说明.
