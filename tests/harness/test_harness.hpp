#pragma once

// ============================================================================
// 极简单元测试框架（零外部依赖；CTest 集成）。
// 选型理由：Phase 0 未引入任何测试依赖，保持 vcpkg.json 不变可避免 CI
// 二进制缓存全量失效；T1.1 骨架测试用本框架足够，后续如需可平滑迁移 Catch2。
//
// 用法：
//   TEST_CASE(my_test) { TH_CHECK(1 + 1 == 2); }
//   main 中调用 return testharness::runAll();
// ============================================================================

#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace testharness {

namespace detail {
template <typename T, typename = void>
struct IsStreamable : std::false_type {};
template <typename T>
struct IsStreamable<T, std::void_t<decltype(std::declval<std::ostringstream&>()
                                           << std::declval<const T&>())>> : std::true_type {};
} // namespace detail

struct Failure : std::exception {
    std::string message;
    explicit Failure(std::string msg) : message(std::move(msg)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(Case{name, std::move(fn)});
    }
};

inline int runAll() {
    int passed = 0;
    int failed = 0;
    for (const Case& c : registry()) {
        std::cout << "[RUN ] " << c.name << std::flush;  // 逐用例 flush：崩溃定位用
        try {
            c.fn();
            std::cout << "\r[PASS] " << c.name << '\n' << std::flush;
            ++passed;
        } catch (const Failure& f) {
            std::cout << "\r[FAIL] " << c.name << ": " << f.message << '\n' << std::flush;
            ++failed;
        } catch (const std::exception& e) {
            std::cout << "\r[FAIL] " << c.name << ": unexpected exception: " << e.what() << '\n'
                      << std::flush;
            ++failed;
        } catch (...) {
            std::cout << "\r[FAIL] " << c.name << ": unknown exception\n" << std::flush;
            ++failed;
        }
    }
    std::cout << "----\n" << passed << " passed, " << failed << " failed, "
              << (passed + failed) << " total\n";
    return failed == 0 ? 0 : 1;
}

} // namespace testharness

#define TEST_CASE(name)                                                                       \
    static void th_case_##name();                                                             \
    static const ::testharness::Registrar th_reg_##name(#name, th_case_##name);               \
    static void th_case_##name()

#define TH_CHECK(cond)                                                                        \
    do {                                                                                      \
        if (!(cond)) {                                                                       \
            throw ::testharness::Failure(std::string(__FILE__) + ":" +                        \
                                         std::to_string(__LINE__) + " CHECK(" #cond ")");     \
        }                                                                                     \
    } while (false)

#define TH_CHECK_EQ(a, b)                                                                     \
    do {                                                                                      \
        const auto& th_a = (a);                                                               \
        const auto& th_b = (b);                                                               \
        if (!(th_a == th_b)) {                                                                \
            std::ostringstream th_os;                                                         \
            th_os << __FILE__ << ":" << __LINE__ << " CHECK_EQ(" #a ", " #b ")";              \
            if constexpr (::testharness::detail::IsStreamable<decltype(th_a)>::value) {       \
                th_os << " | left=" << th_a;                                                  \
            }                                                                                \
            if constexpr (::testharness::detail::IsStreamable<decltype(th_b)>::value) {       \
                th_os << " | right=" << th_b;                                                 \
            }                                                                                \
            throw ::testharness::Failure(th_os.str());                                        \
        }                                                                                     \
    } while (false)

#define TH_REQUIRE(cond) TH_CHECK(cond)