// cxxtest - checks the C++ runtime for POSIX programs: exceptions, RTTI, static
// constructors, threads, mutexes, atomics, thread_local, iostreams and <filesystem>.
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <map>
#include <memory>
#include <sstream>
#include <iostream>
#include <filesystem>
#include <functional>
#include <chrono>
#include <condition_variable>

struct Init { std::string s; Init() : s("static constructor ran") {} } init;
thread_local int tl = 5;
struct Base { virtual ~Base() {} }; struct Derived : Base { int x = 7; };
struct MyError : std::runtime_error { using runtime_error::runtime_error; };

static void thrower(int n) { if (n == 0) throw MyError("deep error"); thrower(n - 1); }

int main(int argc, char **argv)
{
    int ok = 0, total = 0;
    auto check = [&](bool c, const char *what) { total++; ok += c; std::printf("%s: %s\n", c ? "ok  " : "FAIL", what); };
    check(init.s == "static constructor ran", "static constructors");
    try { thrower(20); check(false, "exception"); } catch (const std::exception &e) { check(std::string(e.what()) == "deep error", "exception through 20 frames"); }
    try { std::vector<int> v; v.at(3); } catch (const std::out_of_range &) { check(true, "std::out_of_range"); }
    try { throw 42; } catch (int x) { check(x == 42, "throw int"); }
    std::unique_ptr<Base> b(new Derived);
    check(dynamic_cast<Derived *>(b.get()) && dynamic_cast<Derived *>(b.get())->x == 7, "dynamic_cast");
    check(typeid(*b) == typeid(Derived), "typeid");
    std::atomic<int> counter{0}; std::mutex m; long sum = 0;
    std::vector<std::thread> ts;
    for (int i = 0; i < 4; i++) ts.emplace_back([&, i] { tl = i; for (int j = 0; j < 10000; j++) { counter++; std::lock_guard<std::mutex> l(m); sum += j; } if (tl != i) counter = -100000; });
    for (auto &t : ts) t.join();
    check(counter == 40000 && sum == 4L * 49995000, "4 threads, atomics, mutex, thread_local");
    check(tl == 5, "thread_local on the main thread");
    std::condition_variable cv; bool ready = false;
    std::thread waiter([&] { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return ready; }); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    { std::lock_guard<std::mutex> l(m); ready = true; } cv.notify_one(); waiter.join();
    check(true, "condition_variable");
    std::ostringstream os; os << "pi=" << 3.14159 << " n=" << 12345;
    check(os.str() == "pi=3.14159 n=12345", "ostringstream");
    std::map<std::string, int> mp{{"a", 1}, {"b", 2}};
    check(mp["b"] == 2, "std::map");
    std::error_code ec;
    auto cwd = std::filesystem::current_path(ec);
    std::cout << "cwd: " << cwd << std::endl;
    int files = 0;
    for (auto &e : std::filesystem::directory_iterator("/c", ec)) files++;
    check(!ec && files > 0, "std::filesystem::directory_iterator");
    std::function<int(int)> f = [](int x) { return x * 2; };
    check(f(21) == 42, "std::function");
    std::printf("%d of %d passed\n", ok, total);
    return ok == total ? 0 : 1;
}
