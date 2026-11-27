#include "test.h"
#include "lineinc.h"

// 嵌套对象式宏: 归属取最外层调用点, 不取宏体定义处 (issue #49).
#define NESTED_LINE __LINE__
#define NESTED_FILE __FILE__

// 可变参数实参: __LINE__ 按实参所在行求值, 多行调用不取宏名行.
#define VA(...) __VA_ARGS__
int va_line = VA(
__LINE__);

int main() {
#line 500 "foo"
  ASSERT(501, __LINE__);
  ASSERT(0, strcmp(__FILE__, "foo"));

#line 800 "bar"
  ASSERT(801, __LINE__);
  ASSERT(0, strcmp(__FILE__, "bar"));

#line 1
  ASSERT(2, __LINE__);

# 200 "xyz" 2 3
  ASSERT(201, __LINE__);
  ASSERT(0, strcmp(__FILE__, "xyz"));

  // 嵌套对象式宏与头文件定义宏: 调用点在本文件, 表观名随 #line.
  ASSERT(205, NESTED_LINE);
  ASSERT(0, strcmp(NESTED_FILE, "xyz"));
  ASSERT(207, HDR_LINE);
  ASSERT(0, strcmp(HDR_FILE, "xyz"));
  ASSERT(209, HDR_NESTED_LINE);

#line 900 "nest.c"
  // #line 调整后: 嵌套与头文件宏吃新的行号与表观名.
  ASSERT(902, NESTED_LINE);
  ASSERT(0, strcmp(NESTED_FILE, "nest.c"));
  ASSERT(904, HDR_LINE);
  ASSERT(0, strcmp(HDR_FILE, "nest.c"));
  ASSERT(906, HDR_NESTED_LINE);

  // 可变参数实参的 __LINE__: 实参自己的行 (11), 与调用形态无关.
  ASSERT(11, va_line);

  printf("OK\n");
  return 0;
}
