#include "nvc/runtime/ABI.h"
#include <cmath>
#include <cstdlib>
#include <limits>
#define NOVA_MATH_INT1(name, bridge, symbol, implementation) extern "C" std::int32_t bridge(std::int32_t) __asm__(symbol);
#define NOVA_MATH_FLOAT1(name, bridge, symbol, implementation) extern "C" double bridge(double) __asm__(symbol);
#define NOVA_MATH_FLOAT2(name, bridge, symbol, implementation) extern "C" double bridge(double,double) __asm__(symbol);
#define NOVA_MATH_CONSTANT(name, bridge, symbol, value) extern "C" const double bridge __asm__(symbol);
#include "nova/Std/Math.def"
#undef NOVA_MATH_INT1
#undef NOVA_MATH_FLOAT1
#undef NOVA_MATH_FLOAT2
#undef NOVA_MATH_CONSTANT
// Trap substitute only for checking the wrapper's overflow branch.
extern "C" [[noreturn]] void __nova_trap(std::int32_t code,const nova::runtime::v1::String*,std::int32_t,nova::runtime::v1::String) {
  std::_Exit(code==2002?134:135);
}
int main(int argc,char**) {
  if(argc>1){(void)abs_int(std::numeric_limits<std::int32_t>::min());return 1;}
  if(abs_int(-42)!=42||abs_int(std::numeric_limits<std::int32_t>::max())!=std::numeric_limits<std::int32_t>::max())return 2;
  if(abs_float(-1.5)!=1.5||fabs_float(-1.5)!=1.5||sin_float(0)!=0||cos_float(0)!=1||sqrt_float(4)!=2)return 3;
  if(floor_float(1.9)!=1||ceil_float(1.1)!=2||pow_float(2,3)!=8)return 4;
  if(pi_float!=3.141592653589793||e_float!=2.718281828459045)return 5;
  if(!std::isnan(sqrt_float(-1))||!std::isinf(pow_float(0,-1))||!std::signbit(sin_float(-0.0)))return 6;
  return 0;
}
