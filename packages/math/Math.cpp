#include "nvc/runtime/ABI.h"
#include <cmath>
#include <cstdint>
#include <limits>
#if !defined(__GNUC__) && !defined(__clang__)
#error "The current Nova math object package requires the GNU ELF toolchain profile"
#endif
namespace {
std::int32_t checkedAbs(std::int32_t value) {
  if(value==std::numeric_limits<std::int32_t>::min()) {
    const nova::runtime::v1::String file{"<math::abs>",11};
    const char message[]="integer absolute value overflow";
    __nova_trap(2002,&file,0,{message,sizeof(message)-1});
  }
  return value<0?-value:value;
}
}
#define NOVA_MATH_INT1(name, bridge, symbol, implementation) \
  extern "C" std::int32_t bridge(std::int32_t) __asm__(symbol); \
  extern "C" std::int32_t bridge(std::int32_t x) { return implementation(x); }
#define NOVA_MATH_FLOAT1(name, bridge, symbol, implementation) \
  extern "C" double bridge(double) __asm__(symbol); \
  extern "C" double bridge(double x) { return implementation(x); }
#define NOVA_MATH_FLOAT2(name, bridge, symbol, implementation) \
  extern "C" double bridge(double,double) __asm__(symbol); \
  extern "C" double bridge(double x,double y) { return implementation(x,y); }
#define NOVA_MATH_CONSTANT(name, bridge, symbol, value) \
  extern "C" const double bridge __asm__(symbol); \
  extern "C" const double bridge=value;
#include "nova/Std/Math.def"
#undef NOVA_MATH_INT1
#undef NOVA_MATH_FLOAT1
#undef NOVA_MATH_FLOAT2
#undef NOVA_MATH_CONSTANT
