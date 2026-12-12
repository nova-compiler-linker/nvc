#include <cmath>
#include <cstdint>
#include <cstring>

extern "C" {
extern unsigned char arena[33554432];
extern void *slot;
extern const std::uint64_t rozero;
extern const char bytes[5];
extern void *relative;
extern double minus;
extern int *const imported;
int external_value = 4;
int exercise(bool);
void *read_global();
int inspect(void *p) { return p == arena + 32 ? 17 : -1; }
}

int main() {
  if (reinterpret_cast<std::uintptr_t>(arena) % 4096 || slot || rozero)
    return 1;
  if (arena[0] || arena[sizeof(arena) - 1] || read_global() != arena)
    return 2;
  if (reinterpret_cast<std::uintptr_t>(relative) + 1 !=
      reinterpret_cast<std::uintptr_t>(arena))
    return 3;
  if (!std::signbit(minus) || imported != &external_value ||
      std::memcmp(bytes, "A\0BCD", 5))
    return 4;
  arena[0] = 7;
  arena[sizeof(arena) - 1] = 8;
  if (exercise(false) != 0 || exercise(true) != 17 ||
      arena[0] + arena[sizeof(arena) - 1] != 15)
    return 5;
  return 0;
}
