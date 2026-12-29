#include "core/deps_probe.hpp"

#include <boost/asio.hpp>
#include <boost/version.hpp>
#include <libssh/libssh.h>
#include <SQLiteCpp/Database.h>

#include <sstream>

#include "core/app_info.hpp"

namespace sshfm::core {

std::string depsProbeReport() {
    std::ostringstream os;
    os << kAppDisplayName << ' ' << kAppVersion << " core deps probe" << '\n';

    // libssh：运行期库版本（非编译期宏）
    os << "libssh runtime: " << ssh_version(0) << '\n';

    // Boost.Asio：构造一个 io_context（header-only 使用；Windows 运行期依赖 ws2_32）
    boost::asio::io_context ioctx;
    ioctx.stop();
    os << "boost.asio: BOOST_LIB_VERSION=" BOOST_LIB_VERSION " (io_context constructed OK)" << '\n';

    // SQLite：SQLiteCpp 的 VERSION 常量来自编译期 sqlite3.h 的 SQLITE_VERSION
    os << "sqlite: SQLite::VERSION=" << SQLite::VERSION << '\n';

    return os.str();
}

} // namespace sshfm::core
