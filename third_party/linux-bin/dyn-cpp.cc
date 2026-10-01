// WP-201: dynamic C++ (libstdc++): iostream, std::thread, exception, string/map.
#include <iostream>
#include <thread>
#include <map>
#include <string>
#include <stdexcept>
int main()
{
    std::map<std::string, int> m;
    std::thread t([&] { for (int i = 0; i < 3; i++) m["k" + std::to_string(i)] = i * i; });
    t.join();
    try { throw std::runtime_error("boom"); }
    catch (const std::exception &e) { std::cout << "caught: " << e.what() << std::endl; }
    for (auto &kv : m) std::cout << kv.first << "=" << kv.second << " ";
    std::cout << "\ndyn-cpp ok" << std::endl;
    return 0;
}
