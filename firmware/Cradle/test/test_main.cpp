#include "check.h"

int main() {
  int failed = 0;
  for (const TestCase &t : testRegistry()) {
    testFailed() = false;
    t.fn();
    std::printf("%s %s\n", testFailed() ? "FAIL" : "PASS", t.name);
    if (testFailed()) failed++;
  }
  std::printf("%d tests, %d failed\n", (int)testRegistry().size(), failed);
  return failed ? 1 : 0;
}
