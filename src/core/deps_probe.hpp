#pragma once

#include <string>

namespace sshfm::core {

// 核心依赖运行期自检（Phase 0 验收项①）：
// 真实调用 ssh_version(0)、构造 boost::asio::io_context、读取 SQLite::VERSION，
// 证明 libssh / Boost.Asio / SQLiteCpp 全链路（编译、链接、运行）无误。
std::string depsProbeReport();

} // namespace sshfm::core
