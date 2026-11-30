#pragma once

// 阻止函数体并入调用点。线程局部 Workspace 或 Pool 的 getter 借此集中寻址和初始化检查。
#if defined(_MSC_VER)
#define MSS_NOINLINE __declspec(noinline)
#else
#define MSS_NOINLINE __attribute__((noinline))
#endif

#if defined(__MINGW32__) && defined(__x86_64__)
#include <float.h>
#endif

namespace mss {

struct FloatingPoint {
    // MinGW 的 Win32 工作线程以 53 位 x87 有效精度启动。主线程由 CRT 初始化为 64 位。
    // 在工作线程首次浮点运算前调用。_fpreset 恢复 x87 默认控制字 0x037f，并清空异常状态和寄存器栈。
    void initializeThread() {
#if defined(__MINGW32__) && defined(__x86_64__)
        _fpreset();
#endif
    }
};

} // 命名空间 mss
