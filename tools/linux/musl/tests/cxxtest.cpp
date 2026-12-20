// C++ runtime smoke test: exceptions (unwinding through destructors, catch by type), the standard library.
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

struct G {
    const char *n;
    ~G() { printf("dtor %s\n", n); }
};

static int thrower(int x)
{
    G g{"inner"};
    if (x > 1)
        throw std::runtime_error("boom " + std::to_string(x));
    return x;
}

int main()
{
    try {
        G g{"outer"};
        thrower(5);
        printf("not reached\n");
    } catch (const std::exception &e) {
        printf("caught: %s\n", e.what());
    }
    try {
        throw 42;
    } catch (int v) {
        printf("int %d\n", v);
    }
    std::map<std::string, std::vector<int>> m;
    m["a"].push_back(1);
    m["a"].push_back(2);
    printf("map ok %zu %zu\n", m.size(), m["a"].size());
    try {
        std::vector<int> v;
        v.at(3);
    } catch (const std::out_of_range &) {
        printf("out_of_range ok\n");
    }
    printf("cxxtest: ok\n");
    return 0;
}
