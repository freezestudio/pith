#pragma once

// C++ 标准库特性探测。
//
// pith 默认 C++26，同时保留 C++23 构建。新代码在使用 C++23/26 特性前
// 先检查这里的宏，避免在旧标准下直接编译失败。
//
// 注意：std::execution（P2300）在 libstdc++ 仍未实现，继续使用 stdexec；
// 不要用 __cpp_lib_execution 判断，它是并行算法（201902）。

#include <version>

// C++23：GCC 13+ / Clang 17+
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202211L
#define PITH_HAS_EXPECTED 1
#else
#define PITH_HAS_EXPECTED 0
#endif

#if defined(__cpp_lib_format) && __cpp_lib_format >= 202110L
#define PITH_HAS_FORMAT 1
#else
#define PITH_HAS_FORMAT 0
#endif

#if defined(__cpp_lib_print) && __cpp_lib_print >= 202207L
#define PITH_HAS_PRINT 1
#else
#define PITH_HAS_PRINT 0
#endif

#if defined(__cpp_lib_span) && __cpp_lib_span >= 202002L
#define PITH_HAS_SPAN 1
#else
#define PITH_HAS_SPAN 0
#endif

#if defined(__cpp_lib_ranges) && __cpp_lib_ranges >= 202110L
#define PITH_HAS_RANGES 1
#else
#define PITH_HAS_RANGES 0
#endif

#if defined(__cpp_lib_jthread) && __cpp_lib_jthread >= 201911L
#define PITH_HAS_JTHREAD 1
#else
#define PITH_HAS_JTHREAD 0
#endif

#if defined(__cpp_lib_generator) && __cpp_lib_generator >= 202207L
#define PITH_HAS_GENERATOR 1
#else
#define PITH_HAS_GENERATOR 0
#endif

#if defined(__cpp_lib_move_only_function) && __cpp_lib_move_only_function >= 202110L
#define PITH_HAS_MOVE_ONLY_FUNCTION 1
#else
#define PITH_HAS_MOVE_ONLY_FUNCTION 0
#endif

#if defined(__cpp_lib_flat_map) && __cpp_lib_flat_map >= 202207L
#define PITH_HAS_FLAT_MAP 1
#else
#define PITH_HAS_FLAT_MAP 0
#endif

#if defined(__cpp_lib_source_location) && __cpp_lib_source_location >= 201907L
#define PITH_HAS_SOURCE_LOCATION 1
#else
#define PITH_HAS_SOURCE_LOCATION 0
#endif

#if defined(__cpp_lib_stacktrace) && __cpp_lib_stacktrace >= 202011L
#define PITH_HAS_STACKTRACE 1
#else
#define PITH_HAS_STACKTRACE 0
#endif

// C++26 专用：只在明确要求且编译器支持时启用。
#if defined(__cpp_lib_inplace_vector) && __cpp_lib_inplace_vector >= 202406L
#define PITH_HAS_INPLACE_VECTOR 1
#else
#define PITH_HAS_INPLACE_VECTOR 0
#endif

#if defined(__cpp_contracts) && __cpp_contracts >= 202502L
#define PITH_HAS_CONTRACTS 1
#else
#define PITH_HAS_CONTRACTS 0
#endif

// P2300 senders；当前 libstdc++ 未实现，stdexec 仍是唯一选择。
#if defined(__cpp_lib_senders) && __cpp_lib_senders >= 202406L
#define PITH_HAS_STD_EXECUTION 1
#else
#define PITH_HAS_STD_EXECUTION 0
#endif
