// 头文件定义宏场景 (issue #49): 宏定义在本头文件, 调用点在 include 它的
// line.c; __LINE__ 与 __FILE__ 的归属取调用点坐标, 不取定义处.
#define HDR_LINE __LINE__
#define HDR_FILE __FILE__

// 两层嵌套: 最外层调用点要穿过中间宏继续回溯.
#define HDR_NESTED_LINE HDR_LINE
