#include <climits>
#include <cstdio>
#include <string_view>

int main(int argc, char** argv) {
  const std::string_view kind = argc > 1 ? argv[1] : "";
  if (kind == "address") {
    int* freed = new int[2];
    delete[] freed;
    std::printf("%d\n", freed[argc - 1]);
  }
  if (kind == "undefined") {
    int largest = INT_MAX;
    largest += argc;
    std::printf("%d\n", largest);
  }
  return 0;
}
