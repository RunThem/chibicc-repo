#define _POSIX_C_SOURCE 200809L

#include "driver-util.h"
#include "driver.h"

#include <assert.h>
#include <errno.h>
#include <glob.h>
#include <libgen.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum {
  FILE_NONE,
  FILE_C,
  FILE_ASM,
  FILE_OBJ,
  FILE_AR,
  FILE_DSO,
} FileType;

// 只读通道的通道编号. 顺序值, 用作 channel_requested[] 的下标.
typedef enum {
  CHANNEL_DUMP_TOKENS,
  CHANNEL_RECONSTRUCT,
  CHANNEL_DUMP_CST,
  CHANNEL_RECONSTRUCT_CST,
  CHANNEL_VERIFY_CST,
  CHANNEL_DUMP_EXPANSIONS,
  CHANNEL_VERIFY_EXPANSIONS,
  CHANNEL_DUMP_AST,
  CHANNEL_COUNT,
} ChannelKind;

// 停止层按 "在哪里停" 把只读通道分三组: STOP_RAW 覆盖读预处理前原始
// 流的五个通道 (-dump-tokens, -reconstruct 与三个 CST 通道), 它们的
// 产物 (token 流与 CST) 都取自 tokenize 的直接输出. docs/02-architecture.md
// 2.9 的通道表按 "读哪个产物" 把这五个通道分在第 1 与第 2 层, 是同一批
// 选项的另一种视角: 停止层回答 "cc1 在哪里早退", docs 表格回答 "通道读
// 哪个中间表示", 两种分组不互相否定.
typedef enum {
  STOP_NONE,        // 未请求任何只读通道.
  STOP_RAW,         // 基文件预处理前的原始流.
  STOP_PROVENANCE,  // 预处理后的展开流.
  STOP_AST,         // sema 之前的忠实 AST.
} StopLayer;

// 只读通道表: 只读通道路由的单一事实来源. 每行把一个选项名登记到通道
// 与停止层; 加新通道只写表一行, 再在对应停止层内写一次发射, 漏写路由
// 在结构上不可能.
// 行下标与 ChannelKind 枚举值按构造恒等: channel 列恒等于行号; 改表
// (加行, 删行或调序) 时同步枚举, 保持该恒等.
static const struct {
  const char* option;
  ChannelKind channel;
  StopLayer layer;
} channel_table[] = {
    {"-dump-tokens",       CHANNEL_DUMP_TOKENS,       STOP_RAW       },
    {"-reconstruct",       CHANNEL_RECONSTRUCT,       STOP_RAW       },
    {"-dump-cst",          CHANNEL_DUMP_CST,          STOP_RAW       },
    {"-reconstruct-cst",   CHANNEL_RECONSTRUCT_CST,   STOP_RAW       },
    {"-verify-cst",        CHANNEL_VERIFY_CST,        STOP_RAW       },
    {"-dump-expansions",   CHANNEL_DUMP_EXPANSIONS,   STOP_PROVENANCE},
    {"-verify-expansions", CHANNEL_VERIFY_EXPANSIONS, STOP_PROVENANCE},
    {"-dump-ast",          CHANNEL_DUMP_AST,          STOP_AST       },
};

bool opt_fcommon = true;
bool opt_fpic;

static FileType opt_x;
static LibcpStringArray opt_include;
static bool opt_E;
static bool opt_P;
static bool opt_M;
static bool opt_MD;
static bool opt_MMD;
static bool opt_MP;
static bool opt_S;
static bool opt_c;
static bool opt_cc1;
static bool opt_hash_hash_hash;
// 只读通道路由状态: 表扫描按下标登记各通道的请求, 单独一个变量记录已
// 请求停止层.
static bool channel_requested[CHANNEL_COUNT];
static StopLayer opt_stop_layer;
static bool opt_static;
static bool opt_shared;
static char* opt_MF;
static char* opt_MT;
static char* opt_o;

static LibcpStringArray ld_extra_args;

char* base_file;
static char* output_file;
static LibcpContext* ctx;

static LibcpStringArray input_paths;
static LibcpStringArray tmpfiles;

// 驱动器本地工具 (issue #28): 公共面只暴露翻译单元需要的入口. printf
// 风格格式化, 字符串数组增长, 文件存在判定与致命诊断留在驱动器, 内存
// 随进程生命周期, 不进入库的 per-TU 登记链. 格式化与致命诊断在
// driver-util.h 里与 codegen.c 共用.
static void strarray_push(LibcpStringArray* arr, char* s) {
  if (!arr->data) {
    arr->data     = calloc(8, sizeof(char*));
    arr->capacity = 8;
  }

  if (arr->capacity == arr->len) {
    arr->capacity *= 2;
    arr->data = realloc(arr->data, sizeof(char*) * arr->capacity);
  }

  arr->data[arr->len++] = s;
}

static bool file_exists(char* path) {
  struct stat st;
  return !stat(path, &st);
}

static void usage(int status) {
  fprintf(stderr, "Usage: chibicc [options] file...\n");
  if (status != 0)
    fprintf(stderr, "Try 'chibicc --help' for more information.\n");
  exit(status);
}

// 帮助正文. 选项清单必须与 parse_args() 保持同步; test/driver.sh 会检查
// 每个受支持选项都出现在这里. 选项列的宽度固定为 26 个字符.
static const char help_text[] =
    "Usage: chibicc [options] file...\n"
    "       chibicc -h | --help\n"
    "\n"
    "输入文件: .c 为 C 源文件, .s 为汇编, .o 为目标文件, .a 为静态库,\n"
    ".so 为共享库; - 表示标准输入, 需要 -x 或 -E 指定语言. 默认动作是\n"
    "编译, 汇编并链接.\n"
    "\n"
    "输出与模式:\n"
    "  -c                        只编译并汇编, 不链接.\n"
    "  -S                        只编译, 输出汇编.\n"
    "  -E                        只预处理, 输出 C 源.\n"
    "  -P                        不输出 -E 的行标记.\n"
    "  -o <path>                 输出到 <path>; 也接受 -o<path>.\n"
    "                            默认: 链接为 a.out, -c 为 <文件>.o, -S 为 <文件>.s,\n"
    "                            -E 与只读通道为标准输出.\n"
    "                            多个输入时, -o 只用于链接.\n"
    "  -x <lang>                 把所有输入当作 <lang>: c, assembler 或 none.\n"
    "                            也接受 -x<lang>; none 恢复按扩展名判断;\n"
    "                            最后一个 -x 生效; -E 总是按 C.\n"
    "  -###                      向 stderr 打印每个子进程命令行.\n"
    "  -h, --help                打印本帮助并退出.\n"
    "\n"
    "预处理:\n"
    "  -I <dir>                  把 <dir> 加入 include 搜索路径; 也接受 -I<dir>.\n"
    "  -idirafter <dir>          在所有 -I 目录之后加入 <dir>; 内建系统路径排在它之后.\n"
    "  -D <name>[=<value>]       定义 <name> 为 <value>, 省略 =<value> 时为 1;\n"
    "                            也接受 -D<name>[=<value>].\n"
    "  -U <name>                 取消 <name> 的定义; 也接受 -U<name>.\n"
    "  -include <file>           在主源文件之前处理 <file>.\n"
    "\n"
    "依赖生成:\n"
    "  -M                        写出 make 依赖后停止; 输出到 -MF, 否则 -o, 否则标准输出.\n"
    "  -MD                       写出依赖并继续编译; 输出到 -MF, 否则 <输出名>.d.\n"
    "  -MMD                      同 -MD, 但省略系统目录中的头文件.\n"
    "  -MF <file>                依赖写入 <file>.\n"
    "  -MT <target>              设置规则目标为 <target>; 可重复.\n"
    "  -MQ <target>              同 -MT, 但转义 make 特殊字符.\n"
    "  -MP                       为每个被包含的头文件生成伪目标.\n"
    "\n"
    "链接:\n"
    "  -l<lib>                   链接库 <lib>.\n"
    "  -L <dir>                  把 <dir> 加入库搜索路径; 也接受 -L<dir>.\n"
    "  -Wl,<arg>[,<arg>]         把逗号分隔的参数传给链接器.\n"
    "  -Xlinker <arg>            把一个参数传给链接器.\n"
    "  -s                        去掉符号表.\n"
    "  -static                   生成静态链接的可执行文件.\n"
    "  -shared                   生成共享对象.\n"
    "\n"
    "代码生成:\n"
    "  -fcommon                  暂定定义放入 common (默认).\n"
    "  -fno-common               暂定定义生成为零初始化定义.\n"
    "  -fpic, -fPIC              生成位置无关代码.\n"
    "\n"
    "接受但忽略:\n"
    "  -O<n>, -W<name>, -g<n>, -std=<std>\n"
    "  -ffreestanding, -fno-builtin, -fno-omit-frame-pointer,\n"
    "  -fno-stack-protector, -fno-strict-aliasing\n"
    "  -m64, -mno-red-zone, -w\n"
    "                            这些选项为兼容性接受, 没有效果. -O, -W, -g 的任意后缀\n"
    "                            都被忽略; -Wl,... 是链接选项, 不属于被忽略的警告选项.\n"
    "\n"
    "只读通道:\n"
    "  -dump-tokens              预处理前打印 token 与 trivia.\n"
    "  -reconstruct              按 token 流重建原始字节.\n"
    "  -dump-cst                 打印 lossless CST.\n"
    "  -reconstruct-cst          按 CST 叶子重建原始字节.\n"
    "  -verify-cst               校验 CST 叶子与 token 流.\n"
    "  -dump-expansions          打印宏展开 provenance.\n"
    "  -verify-expansions        校验 provenance 不变量.\n"
    "  -dump-ast                 在 sema 之前打印忠实 AST.\n"
    "                            这些通道在汇编与链接之前停止; 输出到 -o 或标准输出.\n"
    "                            这些通道优先于 -E, -M, -S 与 -c; 同给时后者被忽略.\n"
    "\n"
    "内部选项:\n"
    "  -cc1                      在库前端中运行一个翻译单元.\n"
    "  -cc1-input <file>         设置 -cc1 的基文件.\n"
    "  -cc1-output <file>        设置 -cc1 的汇编输出.\n"
    "                            驱动器用它们重新调用自身; 不要直接使用.\n"
    "\n"
    "退出码: 成功为 0, 出错为 1.\n";

static void print_help(void) {
  printf("chibicc %s - C11 compiler driver (libcp)\n\n", LIBCP_VERSION);
  fputs(help_text, stdout);
  exit(0);
}

static bool take_arg(char* arg) {
  char* x[] = {
      "-o",
      "-I",
      "-idirafter",
      "-include",
      "-x",
      "-MF",
      "-MT",
      "-Xlinker",
  };

  for (int i = 0; i < sizeof(x) / sizeof(*x); i++)
    if (!strcmp(arg, x[i]))
      return true;
  return false;
}

static void add_default_include_paths(char* argv0) {
  // 假定 chibicc 专用的 include 文件安装在相对于 argv[0] 的 ./include 下.
  libcp_context_add_include_path_with_origin(ctx,
                                             driver_format("%s/include", dirname(strdup(argv0))),
                                             LIBCP_INCLUDE_SYSTEM);

  // 添加标准 include 路径. 它们与 chibicc 自带的 include 目录都属于
  // SYSTEM 桶, 排在 -I 与 -idirafter 之后.
  libcp_context_add_include_path_with_origin(ctx, "/usr/local/include", LIBCP_INCLUDE_SYSTEM);
  libcp_context_add_include_path_with_origin(ctx,
                                             "/usr/include/x86_64-linux-gnu",
                                             LIBCP_INCLUDE_SYSTEM);
  libcp_context_add_include_path_with_origin(ctx, "/usr/include", LIBCP_INCLUDE_SYSTEM);
}

static void define(char* str) {
  char* eq = strchr(str, '=');
  if (eq) {
    char* name = strndup(str, eq - str);
    libcp_context_define(ctx, name, eq + 1);
  } else {
    libcp_context_define(ctx, str, "1");
  }
}

static FileType parse_opt_x(char* s) {
  if (!strcmp(s, "c"))
    return FILE_C;
  if (!strcmp(s, "assembler"))
    return FILE_ASM;
  if (!strcmp(s, "none"))
    return FILE_NONE;
  driver_error(ctx, NULL, "<command line>: unknown argument for -x: %s", s);
}

// 只读通道表扫描: 命中表行时登记通道请求与已请求停止层并返回 true,
// 未命中返回 false, 交给通用 if 链. 跨层组合当场诊断: 已登记的请求都
// 停在同一停止层 (更早的跨层组合已在这里退出), 新表行的停止层与之不
// 同即是冲突; 对方取已请求的表序最早一行, 文案点名的两个选项按表序排
// 列且指针是表行自带的选项字符串, 因此与命令行上的出现顺序无关. 同层
// 组合不冲突, 仍共享该层的一次前端工作.
static bool register_channel(char* arg) {
  for (int i = 0; i < (int)(sizeof(channel_table) / sizeof(*channel_table)); i++) {
    if (strcmp(arg, channel_table[i].option))
      continue;
    if (opt_stop_layer != STOP_NONE && channel_table[i].layer != opt_stop_layer) {
      // opt_stop_layer 非 STOP_NONE 必然来自一次登记, 因此已请求集合非
      // 空, 扫描必然命中.
      int j = 0;
      while (!channel_requested[channel_table[j].channel])
        j++;
      const char* first  = j < i ? channel_table[j].option : channel_table[i].option;
      const char* second = j < i ? channel_table[i].option : channel_table[j].option;
      driver_error(ctx,
                   NULL,
                   "cannot combine %s and %s: they stop at different layers",
                   first,
                   second);
    }
    channel_requested[channel_table[i].channel] = true;
    if (opt_stop_layer == STOP_NONE)
      opt_stop_layer = channel_table[i].layer;
    return true;
  }
  return false;
}

static char* quote_makefile(char* s) {
  char* buf = calloc(1, strlen(s) * 2 + 1);

  for (int i = 0, j = 0; s[i]; i++) {
    switch (s[i]) {
      case '$':
        buf[j++] = '$';
        buf[j++] = '$';
        break;
      case '#':
        buf[j++] = '\\';
        buf[j++] = '#';
        break;
      case ' ':
      case '\t':
        for (int k = i - 1; k >= 0 && s[k] == '\\'; k--)
          buf[j++] = '\\';
        buf[j++] = '\\';
        buf[j++] = s[i];
        break;
      default: buf[j++] = s[i]; break;
    }
  }
  return buf;
}

static void parse_args(int argc, char** argv) {
  // -h / --help 优先于其他参数, 且不依赖已解析的配置.
  for (int i = 1; i < argc; i++)
    if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
      print_help();

  // 确保所有带参数的命令行选项都有参数.
  for (int i = 1; i < argc; i++)
    if (take_arg(argv[i]))
      if (!argv[++i])
        usage(1);

  for (int i = 1; i < argc; i++) {
    // 通道表扫描在通用 if 链之前: 只读通道选项由表登记, 不再各占
    // 一个 if 块.
    if (register_channel(argv[i]))
      continue;

    if (!strcmp(argv[i], "-###")) {
      opt_hash_hash_hash = true;
      continue;
    }

    if (!strcmp(argv[i], "-cc1")) {
      opt_cc1 = true;
      continue;
    }

    if (!strcmp(argv[i], "-o")) {
      opt_o = argv[++i];
      continue;
    }

    if (!strncmp(argv[i], "-o", 2)) {
      opt_o = argv[i] + 2;
      continue;
    }

    if (!strcmp(argv[i], "-S")) {
      opt_S = true;
      continue;
    }

    if (!strcmp(argv[i], "-fcommon")) {
      opt_fcommon = true;
      continue;
    }

    if (!strcmp(argv[i], "-fno-common")) {
      opt_fcommon = false;
      continue;
    }

    if (!strcmp(argv[i], "-c")) {
      opt_c = true;
      continue;
    }

    if (!strcmp(argv[i], "-E")) {
      opt_E = true;
      continue;
    }

    if (!strcmp(argv[i], "-P")) {
      opt_P = true;
      continue;
    }

    if (!strcmp(argv[i], "-I")) {
      libcp_context_add_include_path(ctx, argv[++i]);
      continue;
    }

    if (!strncmp(argv[i], "-I", 2)) {
      libcp_context_add_include_path(ctx, argv[i] + 2);
      continue;
    }

    if (!strcmp(argv[i], "-D")) {
      define(argv[++i]);
      continue;
    }

    if (!strncmp(argv[i], "-D", 2)) {
      define(argv[i] + 2);
      continue;
    }

    if (!strcmp(argv[i], "-U")) {
      libcp_context_undef(ctx, argv[++i]);
      continue;
    }

    if (!strncmp(argv[i], "-U", 2)) {
      libcp_context_undef(ctx, argv[i] + 2);
      continue;
    }

    if (!strcmp(argv[i], "-include")) {
      strarray_push(&opt_include, argv[++i]);
      continue;
    }

    if (!strcmp(argv[i], "-x")) {
      opt_x = parse_opt_x(argv[++i]);
      continue;
    }

    if (!strncmp(argv[i], "-x", 2)) {
      opt_x = parse_opt_x(argv[i] + 2);
      continue;
    }

    if (!strncmp(argv[i], "-l", 2) || !strncmp(argv[i], "-Wl,", 4)) {
      strarray_push(&input_paths, argv[i]);
      continue;
    }

    if (!strcmp(argv[i], "-Xlinker")) {
      strarray_push(&ld_extra_args, argv[++i]);
      continue;
    }

    if (!strcmp(argv[i], "-s")) {
      strarray_push(&ld_extra_args, "-s");
      continue;
    }

    if (!strcmp(argv[i], "-M")) {
      opt_M = true;
      continue;
    }

    if (!strcmp(argv[i], "-MF")) {
      opt_MF = argv[++i];
      continue;
    }

    if (!strcmp(argv[i], "-MP")) {
      opt_MP = true;
      continue;
    }

    if (!strcmp(argv[i], "-MT")) {
      if (opt_MT == NULL)
        opt_MT = argv[++i];
      else
        opt_MT = driver_format("%s %s", opt_MT, argv[++i]);
      continue;
    }

    if (!strcmp(argv[i], "-MD")) {
      opt_MD = true;
      continue;
    }

    if (!strcmp(argv[i], "-MQ")) {
      if (opt_MT == NULL)
        opt_MT = quote_makefile(argv[++i]);
      else
        opt_MT = driver_format("%s %s", opt_MT, quote_makefile(argv[++i]));
      continue;
    }

    if (!strcmp(argv[i], "-MMD")) {
      opt_MD = opt_MMD = true;
      continue;
    }

    if (!strcmp(argv[i], "-fpic") || !strcmp(argv[i], "-fPIC")) {
      opt_fpic = true;
      continue;
    }

    if (!strcmp(argv[i], "-cc1-input")) {
      base_file = argv[++i];
      continue;
    }

    if (!strcmp(argv[i], "-cc1-output")) {
      output_file = argv[++i];
      continue;
    }

    if (!strcmp(argv[i], "-idirafter")) {
      // 路径表按 origin 分桶, 不需要再收集后置缓冲.
      libcp_context_add_include_path_with_origin(ctx, argv[++i], LIBCP_INCLUDE_AFTER);
      continue;
    }

    if (!strcmp(argv[i], "-static")) {
      opt_static = true;
      strarray_push(&ld_extra_args, "-static");
      continue;
    }

    if (!strcmp(argv[i], "-shared")) {
      opt_shared = true;
      strarray_push(&ld_extra_args, "-shared");
      continue;
    }

    if (!strcmp(argv[i], "-L")) {
      strarray_push(&ld_extra_args, "-L");
      strarray_push(&ld_extra_args, argv[++i]);
      continue;
    }

    if (!strncmp(argv[i], "-L", 2)) {
      strarray_push(&ld_extra_args, "-L");
      strarray_push(&ld_extra_args, argv[i] + 2);
      continue;
    }

    // 这些选项目前被忽略.
    if (!strncmp(argv[i], "-O", 2) || !strncmp(argv[i], "-W", 2) || !strncmp(argv[i], "-g", 2) ||
        !strncmp(argv[i], "-std=", 5) || !strcmp(argv[i], "-ffreestanding") ||
        !strcmp(argv[i], "-fno-builtin") || !strcmp(argv[i], "-fno-omit-frame-pointer") ||
        !strcmp(argv[i], "-fno-stack-protector") || !strcmp(argv[i], "-fno-strict-aliasing") ||
        !strcmp(argv[i], "-m64") || !strcmp(argv[i], "-mno-red-zone") || !strcmp(argv[i], "-w"))
      continue;

    if (argv[i][0] == '-' && argv[i][1] != '\0')
      driver_error(ctx, NULL, "unknown argument: %s", argv[i]);

    strarray_push(&input_paths, argv[i]);
  }

  if (input_paths.len == 0)
    driver_error(ctx, NULL, "no input files");

  // -E 意味着输入是 C 宏语言, 因此按 C 源文件处理.
  if (opt_E)
    opt_x = FILE_C;
}

static FILE* open_file(char* path) {
  if (!path || strcmp(path, "-") == 0)
    return stdout;

  FILE* out = fopen(path, "w");
  if (!out)
    driver_error(ctx, NULL, "cannot open output file: %s: %s", path, strerror(errno));
  return out;
}

static bool endswith(char* p, char* q) {
  int len1 = strlen(p);
  int len2 = strlen(q);
  return (len1 >= len2) && !strcmp(p + len1 - len2, q);
}

// 替换文件扩展名.
static char* replace_extn(char* tmpl, char* extn) {
  char* filename = basename(strdup(tmpl));
  char* dot      = strrchr(filename, '.');
  if (dot)
    *dot = '\0';
  return driver_format("%s%s", filename, extn);
}

static void cleanup(void) {
  for (int i = 0; i < tmpfiles.len; i++)
    unlink(tmpfiles.data[i]);
}

static char* create_tmpfile(void) {
  char* path = strdup("/tmp/chibicc-XXXXXX");
  int fd     = mkstemp(path);
  if (fd == -1)
    driver_error(ctx, NULL, "mkstemp failed: %s", strerror(errno));
  close(fd);

  strarray_push(&tmpfiles, path);
  return path;
}

static void run_subprocess(char** argv) {
  // 若给出 -###, 则打印子进程的命令行.
  if (opt_hash_hash_hash) {
    fprintf(stderr, "%s", argv[0]);
    for (int i = 1; argv[i]; i++)
      fprintf(stderr, " %s", argv[i]);
    fprintf(stderr, "\n");
  }

  pid_t pid = fork();
  if (pid < 0)
    driver_error(ctx, NULL, "fork failed: %s", strerror(errno));

  if (pid == 0) {
    // 子进程: 运行新命令.
    execvp(argv[0], argv);
    fprintf(stderr, "exec failed: %s: %s\n", argv[0], strerror(errno));
    _exit(1);
  }

  // 只等待这个子进程 - 宿主进程的其它子进程不能在这里被回收 - 并解码
  // 状态, 而不是把原始的 wait 状态字当作退出码 (C11). EINTR 会重试,
  // 不会被误认为等待结束.
  int status;
  while (waitpid(pid, &status, 0) == -1) {
    if (errno != EINTR)
      driver_error(ctx, NULL, "waitpid failed: %s", strerror(errno));
  }

  // 被信号终止和退出状态非零一样算失败.
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    exit(1);
}

static void run_cc1(int argc, char** argv, char* input, char* output) {
  char** args = calloc(argc + 10, sizeof(char*));
  memcpy(args, argv, argc * sizeof(char*));
  args[argc++] = "-cc1";

  if (input) {
    args[argc++] = "-cc1-input";
    args[argc++] = input;
  }

  if (output) {
    args[argc++] = "-cc1-output";
    args[argc++] = output;
  }

  run_subprocess(args);
}

// 输出一行 GCC 形式的行标记. 文件名按 GCC 的习惯转义引号与反斜杠.
static void print_linemarker(FILE* out, int line, char* filename) {
  fprintf(out, "# %d \"", line);
  for (char* p = filename; *p; p++) {
    if (*p == '"' || *p == '\\')
      fputc('\\', out);
    fputc(*p, out);
  }
  fprintf(out, "\"\n");
}

// 打印 token, 默认写到 stdout, 给出 -o 时写该文件. 供 -E 使用.
// 默认在起始, 文件切换与行号跳变处输出行标记; -P 关闭标记, 输出保持
// 加标记之前的逐字节形态. 行标记的坐标全部来自库的
// libcp_token_logical_coord (归属逻辑坐标的单点推导), 驱动器只决定发射
// 时机与形式, 不做任何坐标拼装.
static void print_tokens(LibcpToken* tok) {
  FILE* out  = open_file(opt_o ? opt_o : "-");
  char* base = base_file ? base_file : tok->file->display_name;

  if (!opt_P)
    print_linemarker(out, 1, base);

  // 上一条输出行的源坐标, 用于判断下一条输出行是否需要重同步标记.
  char* prev_file  = base;
  int prev_line    = 1;
  bool have_output = false;

  bool at_line_start = true;
  bool first         = true;
  bool wrote_token   = false;

  for (; tok->kind != TK_EOF; tok = tok->next) {
    if (!first && tok->at_bol) {
      fprintf(out, "\n");
      at_line_start = true;
    }
    first = false;

    if (at_line_start) {
      if (!opt_P) {
        char* file;
        int line;
        libcp_token_logical_coord(tok, &file, &line);
        int expected = have_output ? prev_line + 1 : prev_line;
        if (strcmp(file, prev_file) != 0 || line != expected)
          print_linemarker(out, line, file);
        prev_file   = file;
        prev_line   = line;
        have_output = true;
      }
      at_line_start = false;
    }

    if (tok->has_space && !tok->at_bol)
      fprintf(out, " ");
    fprintf(out, "%.*s", tok->len, tok->loc);
    wrote_token = true;
  }

  if (wrote_token || opt_P)
    fprintf(out, "\n");
}

// 给出 -M 或 -MD 时, 编译器按 make 能读的格式输出输入文件列表, 用于自动
// 管理文件依赖. 输出位置按 -MF, -MD 时的 .d 文件, -o, stdout 的顺序选择.
static void print_dependencies(void) {
  char* path;
  if (opt_MF)
    path = opt_MF;
  else if (opt_MD)
    path = replace_extn(opt_o ? opt_o : base_file, ".d");
  else if (opt_o)
    path = opt_o;
  else
    path = "-";

  FILE* out = open_file(path);
  if (opt_MT)
    fprintf(out, "%s:", opt_MT);
  else
    fprintf(out, "%s:", quote_makefile(replace_extn(base_file, ".o")));

  int count = libcp_context_input_file_count(ctx);

  for (int i = 0; i < count; i++) {
    LibcpFile* file = libcp_context_input_file_at(ctx, i);
    if (opt_MMD && libcp_context_include_is_system(ctx, file->name))
      continue;
    fprintf(out, " \\\n  %s", file->name);
  }

  fprintf(out, "\n\n");

  if (opt_MP) {
    for (int i = 1; i < count; i++) {
      LibcpFile* file = libcp_context_input_file_at(ctx, i);
      if (opt_MMD && libcp_context_include_is_system(ctx, file->name))
        continue;
      fprintf(out, "%s:\n\n", quote_makefile(file->name));
    }
  }
}

static LibcpToken* append_tokens(LibcpToken* tok1, LibcpToken* tok2) {
  if (!tok1 || tok1->kind == TK_EOF)
    return tok2;

  LibcpToken* t = tok1;
  while (t->next->kind != TK_EOF)
    t = t->next;
  t->next = tok2;
  return tok1;
}

static int cc1(void) {
  // 只读通道按已请求停止层分派: 分派只回答 "在哪里停", 层内保留手写
  // if 发射, 因为各通道调用的库入口不同, verify 通道还有返回值短路.
  // 未请求任何通道 (STOP_NONE) 时落到正常编译路径.
  if (opt_stop_layer == STOP_RAW) {
    // raw 层读基文件的原始流: trivia 契约以及建在它上面的 CST 都作用
    // 于 tokenize 的直接输出, 即预处理之前的内容, 因此在 -include 处理
    // 之前早退.
    LibcpToken* tok = libcp_tokenize_file(ctx, base_file);
    if (!tok)
      return 1;
    if (channel_requested[CHANNEL_DUMP_TOKENS])
      libcp_token_dump(ctx, tok, open_file(opt_o ? opt_o : "-"));
    if (channel_requested[CHANNEL_RECONSTRUCT])
      libcp_reconstruct(ctx, tok, open_file(opt_o ? opt_o : "-"));
    if (channel_requested[CHANNEL_DUMP_CST] || channel_requested[CHANNEL_RECONSTRUCT_CST] ||
        channel_requested[CHANNEL_VERIFY_CST]) {
      LibcpCstNode* root = libcp_cst_parse(ctx, tok);
      if (!root)
        return 1;
      if (channel_requested[CHANNEL_DUMP_CST])
        libcp_cst_dump(ctx, root, open_file(opt_o ? opt_o : "-"));
      if (channel_requested[CHANNEL_RECONSTRUCT_CST])
        libcp_cst_reconstruct(ctx, root, open_file(opt_o ? opt_o : "-"));
      if (channel_requested[CHANNEL_VERIFY_CST] && !libcp_cst_verify(ctx, root, tok))
        return 1;
    }
    return 0;
  }

  LibcpToken* tok = NULL;

  // 处理 -include 选项.
  for (int i = 0; i < opt_include.len; i++) {
    char* incl = opt_include.data[i];

    // -include 走公共的 include 解析: 先按原样查文件, 再按 origin 顺序
    // 查路径表; 搜索细节归库内 include 模块.
    char* path = libcp_context_resolve_include(ctx, incl);
    if (!path)
      driver_error(ctx, NULL, "-include: %s: %s", incl, strerror(errno));

    LibcpToken* tok2 = libcp_tokenize_file(ctx, path);
    if (!tok2)
      return 1;
    tok = append_tokens(tok, tok2);
  }

  // 词法分析并预处理.
  LibcpToken* tok2 = libcp_tokenize_file(ctx, base_file);
  if (!tok2)
    return 1;
  tok = append_tokens(tok, tok2);
  tok = libcp_preprocess(ctx, tok);
  if (libcp_context_failed(ctx))
    return 1;

  // provenance 层读预处理后的流并在此停止: 依赖输出与 -E 输出都在它
  // 之后, 不生成目标文件, 不调用汇编器, 不调用链接器.
  if (opt_stop_layer == STOP_PROVENANCE) {
    if (channel_requested[CHANNEL_DUMP_EXPANSIONS])
      libcp_expansion_dump(ctx, tok, open_file(opt_o ? opt_o : "-"));
    if (channel_requested[CHANNEL_VERIFY_EXPANSIONS] && !libcp_expansion_verify(ctx, tok))
      return 1;
    return 0;
  }

  // AST 层停在第 3 层与第 4 层之间, 与 provenance 层一样早退在依赖输出
  // 与 -E 之前: 分派自带 parse, 不做 sema, 不生成目标文件, 不调用汇
  // 编器.
  if (opt_stop_layer == STOP_AST) {
    LibcpNode* ast = libcp_parse(ctx, tok);
    if (libcp_context_failed(ctx))
      return 1;
    libcp_ast_dump(ctx, ast, open_file(opt_o ? opt_o : "-"));
    return 0;
  }

  // 给出 -M 或 -MD 时, 打印文件依赖.
  if (opt_M || opt_MD) {
    print_dependencies();
    if (opt_M)
      return 0;
  }

  // 给出 -E 时, 输出预处理后的 C 代码作为结果.
  if (opt_E) {
    print_tokens(tok);
    return 0;
  }

  LibcpNode* ast = libcp_parse(ctx, tok);
  if (libcp_context_failed(ctx))
    return 1;

  LibcpObj* prog = libcp_sema(ctx, ast);
  if (libcp_context_failed(ctx))
    return 1;

  // 打开临时输出缓冲区.
  char* buf;
  size_t buflen;
  FILE* output_buf = open_memstream(&buf, &buflen);

  // 遍历 AST, 发射汇编.
  codegen(ctx, prog, output_buf);
  fclose(output_buf);
  // 标注边界把库层错误转为 failed 返回; 诊断已经打印, 这里不写出可能
  // 残缺的汇编, 与旧的进程内退出行为保持一致.
  if (libcp_context_failed(ctx))
    exit(1);

  // 把汇编文本写入文件.
  FILE* out = open_file(output_file);
  fwrite(buf, buflen, 1, out);
  fclose(out);
  return 0;
}

static void assemble(char* input, char* output) {
  char* cmd[] = {"as", "-c", input, "-o", output, NULL};
  run_subprocess(cmd);
}

static char* find_file(char* pattern) {
  char* path = NULL;
  glob_t buf = {};
  glob(pattern, 0, NULL, &buf);
  if (buf.gl_pathc > 0)
    path = strdup(buf.gl_pathv[buf.gl_pathc - 1]);
  globfree(&buf);
  return path;
}

static char* find_libpath(void) {
  if (file_exists("/usr/lib/x86_64-linux-gnu/crti.o"))
    return "/usr/lib/x86_64-linux-gnu";
  if (file_exists("/usr/lib64/crti.o"))
    return "/usr/lib64";
  driver_error(ctx, NULL, "library path is not found");
}

static char* find_gcc_libpath(void) {
  char* paths[] = {
      "/usr/lib/gcc/x86_64-linux-gnu/*/crtbegin.o",
      "/usr/lib/gcc/x86_64-pc-linux-gnu/*/crtbegin.o",  // 用于 Gentoo.
      "/usr/lib/gcc/x86_64-redhat-linux/*/crtbegin.o",  // 用于 Fedora.
  };

  for (int i = 0; i < sizeof(paths) / sizeof(*paths); i++) {
    char* path = find_file(paths[i]);
    if (path)
      return dirname(path);
  }

  driver_error(ctx, NULL, "gcc library path is not found");
}

static void run_linker(LibcpStringArray* inputs, char* output) {
  LibcpStringArray arr = {};

  strarray_push(&arr, "ld");
  strarray_push(&arr, "-o");
  strarray_push(&arr, output);
  strarray_push(&arr, "-m");
  strarray_push(&arr, "elf_x86_64");

  char* libpath     = find_libpath();
  char* gcc_libpath = find_gcc_libpath();

  if (opt_shared) {
    strarray_push(&arr, driver_format("%s/crti.o", libpath));
    strarray_push(&arr, driver_format("%s/crtbeginS.o", gcc_libpath));
  } else {
    strarray_push(&arr, driver_format("%s/crt1.o", libpath));
    strarray_push(&arr, driver_format("%s/crti.o", libpath));
    strarray_push(&arr, driver_format("%s/crtbegin.o", gcc_libpath));
  }

  strarray_push(&arr, driver_format("-L%s", gcc_libpath));
  strarray_push(&arr, "-L/usr/lib/x86_64-linux-gnu");
  strarray_push(&arr, "-L/usr/lib64");
  strarray_push(&arr, "-L/lib64");
  strarray_push(&arr, "-L/usr/lib/x86_64-linux-gnu");
  strarray_push(&arr, "-L/usr/lib/x86_64-pc-linux-gnu");
  strarray_push(&arr, "-L/usr/lib/x86_64-redhat-linux");
  strarray_push(&arr, "-L/usr/lib");
  strarray_push(&arr, "-L/lib");

  if (!opt_static) {
    strarray_push(&arr, "-dynamic-linker");
    strarray_push(&arr, "/lib64/ld-linux-x86-64.so.2");
  }

  for (int i = 0; i < ld_extra_args.len; i++)
    strarray_push(&arr, ld_extra_args.data[i]);

  for (int i = 0; i < inputs->len; i++)
    strarray_push(&arr, inputs->data[i]);

  if (opt_static) {
    strarray_push(&arr, "--start-group");
    strarray_push(&arr, "-lgcc");
    strarray_push(&arr, "-lgcc_eh");
    strarray_push(&arr, "-lc");
    strarray_push(&arr, "--end-group");
  } else {
    strarray_push(&arr, "-lc");
    strarray_push(&arr, "-lgcc");
    strarray_push(&arr, "--as-needed");
    strarray_push(&arr, "-lgcc_s");
    strarray_push(&arr, "--no-as-needed");
  }

  if (opt_shared)
    strarray_push(&arr, driver_format("%s/crtendS.o", gcc_libpath));
  else
    strarray_push(&arr, driver_format("%s/crtend.o", gcc_libpath));

  strarray_push(&arr, driver_format("%s/crtn.o", libpath));
  strarray_push(&arr, NULL);

  run_subprocess(arr.data);
}

static FileType get_file_type(char* filename) {
  if (opt_x != FILE_NONE)
    return opt_x;

  if (endswith(filename, ".a"))
    return FILE_AR;
  if (endswith(filename, ".so"))
    return FILE_DSO;
  if (endswith(filename, ".o"))
    return FILE_OBJ;
  if (endswith(filename, ".c"))
    return FILE_C;
  if (endswith(filename, ".s"))
    return FILE_ASM;

  driver_error(ctx, NULL, "<command line>: unknown file extension: %s", filename);
}

int main(int argc, char** argv) {
  atexit(cleanup);
  ctx = libcp_context_new();
  parse_args(argc, argv);
  // -D 宏体格式错误时不再由库内退出; 诊断已经打印, 因此像以前一样
  // 在这里停止.
  if (libcp_context_failed(ctx))
    exit(1);
  if (base_file)
    libcp_context_set_base_file(ctx, base_file);

  if (opt_cc1) {
    add_default_include_paths(argv[0]);
    return cc1();
  }

  // -o 加多输入时, -c/-S/-E 与只读通道 (停止层非空) 每个输入各写一次 -o,
  // 截断式互写使只有最后一个输入的输出存活, 因此拒绝. 通道成分用停止层
  // 派生谓词判定, 不逐个点名通道选项.
  if (input_paths.len > 1 && opt_o && (opt_c || opt_S || opt_E || opt_stop_layer != STOP_NONE))
    driver_error(ctx,
                 NULL,
                 "cannot specify '-o' with '-c,' '-S,' '-E' or a read-only channel"
                 " with multiple files");

  LibcpStringArray ld_args = {};

  for (int i = 0; i < input_paths.len; i++) {
    char* input = input_paths.data[i];

    if (!strncmp(input, "-l", 2)) {
      strarray_push(&ld_args, input);
      continue;
    }

    if (!strncmp(input, "-Wl,", 4)) {
      char* s   = strdup(input + 4);
      char* arg = strtok(s, ",");
      while (arg) {
        strarray_push(&ld_args, arg);
        arg = strtok(NULL, ",");
      }
      continue;
    }

    char* output;
    if (opt_o)
      output = opt_o;
    else if (opt_S)
      output = replace_extn(input, ".s");
    else
      output = replace_extn(input, ".o");

    FileType type = get_file_type(input);

    // 处理 .o, .a 或 .so.
    if (type == FILE_OBJ || type == FILE_AR || type == FILE_DSO) {
      strarray_push(&ld_args, input);
      continue;
    }

    // 处理 .s.
    if (type == FILE_ASM) {
      if (!opt_S)
        assemble(input, output);
      continue;
    }

    assert(type == FILE_C);

    // 只读通道 (已请求停止层非空), -E 与 -M 只运行前端, 不走汇编与链
    // 接; 路由条件的通道成分由通道表登记的停止层派生, 这里不再逐个点名.
    if (opt_E || opt_M || opt_stop_layer != STOP_NONE) {
      run_cc1(argc, argv, input, NULL);
      continue;
    }

    // 编译.
    if (opt_S) {
      run_cc1(argc, argv, input, output);
      continue;
    }

    // 编译并汇编.
    if (opt_c) {
      char* tmp = create_tmpfile();
      run_cc1(argc, argv, input, tmp);
      assemble(tmp, output);
      continue;
    }

    // 编译, 汇编并链接.
    char* tmp1 = create_tmpfile();
    char* tmp2 = create_tmpfile();
    run_cc1(argc, argv, input, tmp1);
    assemble(tmp1, tmp2);
    strarray_push(&ld_args, tmp2);
    continue;
  }

  if (ld_args.len > 0)
    run_linker(&ld_args, opt_o ? opt_o : "a.out");
  return 0;
}
