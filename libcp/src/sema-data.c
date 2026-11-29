// 全局对象初始数据的序列化 - 把初始化树写成数据缓冲与重定位记录.
// resolve 与标注两个 pass 经这里的两个入口把全局变量与块作用域
// static 的数据镜像物化到 .data; 两 pass 设计的单一事实来源是
// docs/07-layer4-sema.md.

// 启用伞头的 sema 守卫宏区 (ctx 字段速记宏); 见 libcp.h 的
// LIBCP_SEMA_IMPL 分区说明.
#define LIBCP_SEMA_IMPL 1

#include "libcp.h"

static uint64_t read_buf(LibcpContext* ctx, char* buf, int sz) {
  // 从 .data 镜像按元素宽度读出一个无符号值 (位域读改写使用).
  if (sz == 1)
    return *buf;
  if (sz == 2)
    return *(uint16_t*)buf;
  if (sz == 4)
    return *(uint32_t*)buf;
  if (sz == 8)
    return *(uint64_t*)buf;
  unreachable();
}

static void write_buf(LibcpContext* ctx, char* buf, uint64_t val, int sz) {
  // 按元素宽度把一个无符号值写回 .data 镜像.
  if (sz == 1)
    *buf = val;
  else if (sz == 2)
    *(uint16_t*)buf = val;
  else if (sz == 4)
    *(uint32_t*)buf = val;
  else if (sz == 8)
    *(uint64_t*)buf = val;
  else
    unreachable();
}

static LibcpRelocation* write_gvar_data(LibcpContext* ctx,
                                        LibcpRelocation* cur,
                                        LibcpInitTree* init,
                                        LibcpType* ty,
                                        char* buf,
                                        int offset) {
  // 递归地把已解析的初始化器树写入 .data 缓冲区: 数组与聚合逐成员
  // 展开, 位域做读改写, 符号地址记入重定位链.
  if (ty->kind == TY_ARRAY) {
    int sz = ty->base->size;
    for (int i = 0; i < ty->array_len; i++)
      cur = write_gvar_data(ctx, cur, init->children[i], ty->base, buf, offset + sz * i);
    return cur;
  }

  if (ty->kind == TY_STRUCT) {
    for (LibcpMember* mem = ty->members; mem; mem = mem->next) {
      if (mem->is_bitfield) {
        LibcpNode* expr = init->children[mem->idx]->expr;
        if (!expr)
          break;

        char* loc         = buf + offset + mem->offset;
        uint64_t oldval   = read_buf(ctx, loc, mem->ty->size);
        uint64_t newval   = libcp_sema_eval(ctx, expr);
        uint64_t mask     = mem->bit_width == 64 ? ~0ULL : (1ULL << mem->bit_width) - 1;
        uint64_t combined = oldval | ((newval & mask) << mem->bit_offset);
        write_buf(ctx, loc, combined, mem->ty->size);
      } else {
        cur =
            write_gvar_data(ctx, cur, init->children[mem->idx], mem->ty, buf, offset + mem->offset);
      }
    }
    return cur;
  }

  if (ty->kind == TY_UNION) {
    if (!init->mem)
      return cur;
    return write_gvar_data(ctx, cur, init->children[init->mem->idx], init->mem->ty, buf, offset);
  }

  if (!init->expr)
    return cur;

  if (ty->kind == TY_FLOAT) {
    *(float*)(buf + offset) = libcp_sema_eval_double(ctx, init->expr);
    return cur;
  }

  if (ty->kind == TY_DOUBLE) {
    *(double*)(buf + offset) = libcp_sema_eval_double(ctx, init->expr);
    return cur;
  }

  LibcpLabelRef label = {};
  uint64_t val        = libcp_sema_eval2(ctx, init->expr, &label);

  if (!label.name && !label.node) {
    write_buf(ctx, buf + offset, val, ty->size);
    return cur;
  }

  LibcpRelocation* rel = libcp_tu_calloc(ctx, 1, sizeof(LibcpRelocation));
  rel->offset          = offset;
  rel->label           = label.name;
  rel->label_node      = label.node;
  rel->addend          = val;
  cur->next            = rel;
  return cur->next;
}

// 把已解析的初始化器树序列化为全局变量的 .data 数据镜像.
void libcp_sema_gvar_init_data(LibcpContext* ctx, LibcpObj* var, LibcpInitTree* init) {
  LibcpRelocation head = {};
  char* buf            = libcp_tu_calloc(ctx, 1, var->ty->size);
  write_gvar_data(ctx, &head, init, var->ty, buf, 0);
  var->init_data = buf;
  var->rel       = head.next;
}

// 解析全局变量的已解析初始化器树, 并序列化到该变量的 .data 镜像.
// 全局变量的初始化器在编译期求值; 若初始化器列表包含非常量表达式,
// 则是编译错误. init_resolved 保留到 reset, 消费者仍可读取它.
void libcp_sema_serialize_gvar(LibcpContext* ctx, LibcpNode* node) {
  if (!node->decl.init_resolved)
    return;

  libcp_sema_gvar_init_data(ctx, node->decl.var, node->decl.init_resolved);
}
