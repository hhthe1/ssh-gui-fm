# Phase 1 施工日志

> 日期：2026-12-29 ｜ 状态：T1.1 完成（本地 Windows 全链路 + 13 单测通过；验收口径见 §1.4）
> 规格依据：`c_gui_ssh_v2_1.md` §4（线程模型与架构红线）/ §7 Phase 1；前置：[phase0-施工日志.md](</C:/Users/Administrator/Desktop/sshManager/docs/phase0-施工日志.md>) §7 闭环签字

## 1. T1.1 — SessionThread 统一非阻塞事件循环核心骨架

### 1.1 交付物

| 文件 | 内容 |
|------|------|
| `src/core/ssh/session_thread.hpp/.cpp` | SessionThread + IEventLoopBackend 接缝 + LibsshEventLoop 生产实现 + SessionContext + AuthPromise 认证桥 + waitAioWithRetry 封装（零 Qt，libssh+STL） |
| `tests/harness/test_harness.hpp` | 极简零依赖单测框架（CHECK/TEST_CASE/CTest；不引入 vcpkg 测试依赖，避免 CI 二进制缓存整体失效） |
| `tests/core/test_session_thread.cpp` | 13 个用例（含慢速/高延迟链路模拟、SSH_AGAIN、句柄非空校验——规格书 §7 T1.1 强制项） |
| `CMakeLists.txt` / `src/core/CMakeLists.txt` / `tests/CMakeLists.txt` | core 新增源文件；`include(CTest)` + `-DBUILD_TESTING=OFF` 可关；测试目标 `sshfm-core-tests` 接入 CTest |
| `.github/workflows/ci.yml` | 共享步骤新增 `Unit tests (ctest)`（三平台按需/日常均跑） |

### 1.2 设计要点（对照规格书 §4 铁律）

1. **每会话独占一线程**：SessionThread 拥有唯一循环线程；所有 libssh 调用只发生在该线程（或 runBlocking 短事务内，此时 session 已摘出事件环）。
2. **统一非阻塞循环**：`while (!stop) { dopoll(≤20ms); runControlBurst(); ≤1 Normal; }`——dopoll 是唯一 I/O 驱动点；超时钳制 `[1, kMaxDopollMs=20]`（单测验证 500ms 配置实际只下发 20ms）。
3. **优先级插队**：双 FIFO 队列（Control/Normal），每轮排干全部 Control 再取至多 1 个 Normal，防批量任务饿死隧道泵送；`post()` 线程安全、返回 `std::future<TaskStatus>`。
4. **短阻塞事务（规则 3）**：`SessionContext::runBlocking()` RAII——`remove_session → set_blocking(1) → 执行 → set_blocking(0) → add_session`；嵌套拒绝；异常路径同样保证恢复（单测验证调用序列 begin/end 必达成对）。
5. **认证桥（promise/future）**：会话线程创建一次性 `AuthPromise` 交给 `AuthDispatcher`（UI 层 T1.2 经 QueuedConnection 编组弹模态），会话线程 `waitSettled` 挂起；支持超时/取消/无桥降级；重复 fulfill 原子保护。
6. **aio 让出与句柄安全（规则 2）**：`waitAioWithRetry(handle, waitFn, yieldFn)`——空句柄立即 Error 拒调（"may never return" 防护）；SSH_AGAIN → yieldFn 让出 dopoll → **同一句柄**重试（单测验证句柄一致性与重试次数）。`SessionContext::yieldToEventLoop()` 供长任务/未来 T2.5 sftp_pipeline 的 aio 泵使用（慢速链路单测验证控制指令可在传输中插队、循环容忍 SSH_AGAIN）。
7. **SFTP 追加路径（两参勘误落地）**：`adoptBlockingSession()` 接管阻塞态建连/认证/初始化完成的会话切入非阻塞循环；非阻塞态中途追加 SFTP 走 `runBlocking` 短事务 + 两参 `sftp_new_channel(session, channel)`（phase0 §7 勘误，T2.5 实现）。
8. **stop 语义**：已出队任务正常完成，排队任务 Cancelled 落定，join 不死锁；dopoll SSH_ERROR 视为致命 → 剩余任务 Error 落定并退出循环。

### 1.3 libssh 0.12.2 新勘误（本任务实测发现）

1. **`ssh_set_blocking` 返回 `void`**（非 int）：无失败码可查，调用处不得做 `!= SSH_OK` 判断（编码期踩中 C2186，已修正并加注释）。
2. **`SSH_ERR_*` 常量族已整体移除**：0.12.2 仅存 `SSH_OK=0 / SSH_ERROR=-1 / SSH_AGAIN=-2`（`libssh.h` enum `ssh_error_types_e` 只有 4 个值），详细错误为负 errno，文本经 `ssh_get_error()`。**后续所有阶段禁止引用 `SSH_ERR_*`**（测试已改用通用负值）。
3. `TaskStatus` 静态工厂不得与成员 `ok()` 同名（C2686 签名冲突）→ 命名 `success()`。

### 1.4 验证记录（2026-12-29 本地 Windows）

- ✅ `tools/build.ps1`：CMake 配置 + Ninja 构建 **BUILD OK**（/W4 无新告警）+ 离屏冒烟 **exit 0**
- ✅ `ctest --test-dir build`：**1/1 Passed**；逐用例 13/13 PASS（0.87s）：
  priority_control_jumps_queue / thread_safe_mass_post / blocking_transaction_sequence /
  auth_bridge_promise_future / auth_bridge_no_dispatcher_times_out /
  slow_link_yield_and_control_interleave / dopoll_timeout_clamped_to_20ms /
  stop_cancels_pending_tasks / dopoll_fatal_error_fails_pending /
  aio_retry_same_handle_on_again / aio_retry_null_handle_refused /
  aio_retry_error_propagates / lifecycle_guards
- **验收口径（2026-12-29 领导决定）：以本地 Windows 跑通为准，暂不要求 mac/Linux 云端绿灯。** 随 T1.1 推送的云端 run 52515086552 Linux/macOS 失败（未深究；此前 T1.1 之前的 run 52514388750 双绿，说明失败由 T1.1 变更引入，疑似新增 ctest 步骤或平台差异，后续需要云端绿灯时再排查）。ci.yml 共享步骤已含 `Unit tests (ctest)`，Windows 云端保持按需触发。

### 1.5 遗留与下一步

- libssh 真实会话路径（`adoptBlockingSession` 对活会话、connector 桥接）属 T1.2 集成测试范围（本骨架经 IEventLoopBackend 接缝在 Fake 上完成逻辑验证）。
- 下一步 **T1.2**：单跳连接（密码/公钥认证）+ known_hosts TOFU 弹窗接线（AuthDispatcher 的 Qt 侧编组实现落在 ui/ 层）。