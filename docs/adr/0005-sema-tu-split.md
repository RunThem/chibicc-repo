# sema.c 按内部分区切成八个翻译单元并以允许矩阵锁住依赖

sema.c 是 11 个内部分区合租的单 TU (3130 行, 104 个函数): 构造与对象, 作用域与声明, 控制流检查, 全局扫描, 类型补全, 布局, 初始化器解析, 全局数据序列化, 标注 pass, 常量求值器, resolve pass 与入口同层混住, 定位一个函数靠对整个文件的记忆, 分区之间新增调用没有任何阻力, 文件头 22 条 static 前置声明是跨分区调用曲面的影子证据, 而公共面 (公共头, D7, libcp.so 导出面) 经过前几轮 spec 已完全收敛, 内部整块成为库化后剩下的最大一块可读性债. 决定: 按 internal boundary 把 11 个分区切进 8 个 TU, 全部平铺 libcp/src, 构建 wildcard 零改动; sema.c 保留名字, 承载入口与 resolve pass (作用域声明与全局扫描随住), 其余 7 个为 sema-objects (构造与对象), sema-type (类型补全与布局), sema-init (初始化器解析), sema-data (全局数据序列化), sema-annotate (标注 pass 与左值分类), sema-eval (常量求值器), sema-check (控制流检查), 文件名直接说出职责. 跨 TU 的 30 个函数统一加 libcp_sema_ 前缀转 extern, 已在公共面或伞头的名字 (backend.h 的 libcp_node_* 家族, 伞头的 libcp_const_expr, libcp_usual_arith_conv, libcp_get_common_type 与 label_gotos API) 不动, 类型补全与布局合并同 TU 后调用方尽在 TU 内的函数保持 static. 单一内部伞头 libcp.h 新设 sema 分区收 30 条声明, 求值器与序列化共用的 LibcpLabelRef 随迁, 另设 LIBCP_SEMA_IMPL 守卫宏区安置与公共头 ast.h 及 parse.c 撞名的 ctx 字段速记宏 (各 sema TU 在 include 前定义该宏启用), 不建第二个内部头. 依赖纪律固化为核心环加卫星允许矩阵: 核心环 {sema.c, sema-objects.c, sema-type.c, sema-annotate.c} 互调自由, 卫星出边矩阵为 check 无, data 到 eval, eval 到 annotate, init 到 annotate 与 eval, 卫星禁调 sema.c 的任何函数, 由新增静态边界锁脚本内置 owner 表与允许表机械锁进 make test. 搬移保持纯化: 不重排函数, 不改函数体, 零行为变化, 汇编等价性 diff 逐字节为零. 范围只 sema: cst.c 与 parse.c 不切, 需要时另立 spec, 命名与符号约定 (文件名即职责, libcp_<模块>_ 式统一前缀, 伞头分区加守卫宏区, 允许矩阵配机械锁) 留作可复用先例. 理由: 调用图实测层内是一个强连通分量 (5 组互递归函数对), 有向无环分层不成立, 允许矩阵因此替代分层成为纪律形态; 切 TU 把分区接缝从散落的 static 前置声明变成可 grep 枚举的 extern 声明与可机械审计的依赖边, 卫星回连 sema.c 的苗头当场红, 合租不在八个文件里重演.

## Considered Options

- 最小切 5 TU (只抽出最深两块, 其余留 sema.c): 被否: 最深分区之外仍有三大分区挤在 sema.c, 合租只是换到更小的房间.
- 全展开 11 TU (一分区一文件): 被否: 百行级分区不值独立 TU, 文件数翻倍而可读性无增量.
- 第二个内部头 (sema 专用头收分区声明): 被否: 违背单一伞头的已定边界, 守卫宏区已足以安置撞名宏.
- sema/ 子目录 (8 个 TU 收进 libcp/src/sema/): 被否: 构建 wildcard 只认平铺 *.c, 子目录要改 Makefile, 超出纯搬移.
- 语义前缀族 (按分区语义取 libcp_eval_ 等多个前缀): 被否: 前缀族随分区膨胀, public-api.sh 的 deny 锚定依赖单一 libcp_ 前缀, 每个新族都要扩 deny 模式.
- 只加横幅注释不切 (分区之间插注释横幅): 被否: 注释不改变定位函数靠整体记忆的事实, 深但难找原样保留, 也挡不住分区之间新增调用.

## Consequences

- libcp.a 的内部符号面 +30: 全部带 libcp_ 前缀但不是 API, 公共头不声明它们, test/public-api.sh 的 deny 锚定 (libcp_sema_ 命中既有 deny 模式, 与 test/outside.sh 共用) 挡住消费者调用.
- libcp.so 恰好导出 D7, 面不变; 安装布局与公共头零变化, 本决策对库的消费者完全无感.
- 发射字节与诊断零变化, 本线的汇编等价性闸门逐票必须逐字节为零.
- 逐票闸门节奏相对 AGENTS.md "每次改动全量含自举" 的放宽 (逐票 make test 加 asm-diff 加 check-context, 全量自举挪到收线票一次) 的细节与理由记录在 spec issue #67, 本 ADR 只留指针, 不复述流程.
- 失实句随票同步: sema.c 头部层地图, docs/02 2.10 目录地图, docs/06 与 docs/08 的措辞, test/diagnostic.sh 头注释点名 sema.c 的三处, libcp.h 的 sema 分区头; docs/12 历史章节原样不动.
- 30 这一接缝数字由静态边界锁的 owner 表机械持有, 增删 extern 符号必须同步 owner 表, 修订矩阵即破坏锁, 反向改动需走新一轮决策.
