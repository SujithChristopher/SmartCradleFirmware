// Minimal host test harness for the hardware-free Cradle logic (no framework needed).
//   TEST(name) { CHECK(cond); CHECK_EQ(a, b); }
#pragma once
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

struct TestCase {
  const char *name;
  void (*fn)();
};

inline std::vector<TestCase> &testRegistry() {
  static std::vector<TestCase> r;
  return r;
}
inline bool &testFailed() {
  static bool f = false;
  return f;
}

struct TestRegistrar {
  TestRegistrar(const char *name, void (*fn)()) { testRegistry().push_back({name, fn}); }
};

#define TEST(name)                                         \
  static void name();                                      \
  static TestRegistrar registrar_##name(#name, name);      \
  static void name()

template <typename T>
std::string toStr(const T &v) {
  std::ostringstream o;
  if constexpr (std::is_enum_v<T>) o << static_cast<long long>(v);
  else if constexpr (std::is_same_v<T, unsigned char> || std::is_same_v<T, signed char>) o << int(v);
  else o << v;
  return o.str();
}

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::printf("  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
      testFailed() = true;                                                 \
    }                                                                      \
  } while (0)

#define CHECK_EQ(a, b)                                                                    \
  do {                                                                                    \
    auto va_ = (a);                                                                       \
    auto vb_ = (b);                                                                       \
    if (!(va_ == vb_)) {                                                                  \
      std::printf("  %s:%d: CHECK_EQ(%s, %s) failed: %s != %s\n", __FILE__, __LINE__, #a, #b, \
                  toStr(va_).c_str(), toStr(vb_).c_str());                                 \
      testFailed() = true;                                                                \
    }                                                                                     \
  } while (0)
