#pragma once

// Semantics called by AOT-generated game code. Generated sources include this
// header; the definitions are grouped by topic under xenon/cpu/aot/.

#include <algorithm>
#include <bit>
#include <cfenv>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

#if defined(__AVX2__) || defined(__FMA__)
#include <immintrin.h>
#endif
#include "xenon/cpu/runtime.hpp"
#include "xenon/cpu/vector_semantic.hpp"

#include "xenon/cpu/aot/dispatch.hpp"
#include "xenon/cpu/aot/vector_ops.hpp"
#include "xenon/cpu/aot/integer.hpp"
#include "xenon/cpu/aot/fp_environment.hpp"
#include "xenon/cpu/aot/fp_arithmetic.hpp"
#include "xenon/cpu/aot/fp_status.hpp"
#include "xenon/cpu/aot/msr.hpp"
#include "xenon/cpu/aot/vector_memory.hpp"

#include "xenon/cpu/aot_vector_inline.hpp"
