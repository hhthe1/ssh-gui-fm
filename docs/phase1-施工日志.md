# Phase 1 施工日志

> 日期：2026-12-29 ｜ 状态：T1.1 签字；**T1.2 完成报验**（本地 Windows 构建 /W4 零新告警 + 单测 20/20 + 真实 sshd 集成三场景全过，见 §2）；验收口径见 §1.4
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

- libssh 真实会话路径（`adoptBlockingSession` 对活会话、connector 桥接）属 T1.2 集成测试范围（本骨架经 IEventLoopBackend 接缝在 Fake 上完成逻辑验证）。→ **已在 T1.2 闭环**（§2.4）。
- 下一步 **T1.2**：单跳连接（密码/公钥认证）+ known_hosts TOFU 弹窗接线（AuthDispatcher 的 Qt 侧编组实现落在 ui/ 层）。→ **已完成**（§2）。

---

## 2. T1.2 — 单跳连接 + known_hosts TOFU + Qt 认证弹窗桥（完成报验）

> 范围调整备注（2026-12-29 领导决定）：**项目已锁定 Windows 单平台**（不再维护 macOS/Linux，
> 验收 = 本地 Windows 构建 + 单测全过）；ci.yml 已改为仅 `workflow_dispatch` 手动触发。
> **Phase 3 凭据存储改用 Win32 原生 `wincred.h`（Windows Credential Manager），不再 vendoring qtkeychain**
> （规格书 §2 qtkeychain 行作废；qtkeychain 本就仅服务跨平台，Windows 锁定后无存在必要）。

### 2.1 交付物

| 文件 | 内容 |
|------|------|
| `src/core/ssh/ssh_handles.hpp` | SshSessionGuard/SshEventGuard RAII（ssh_free/ssh_event_free，可移动） |
| `src/core/ssh/session_opener.hpp/.cpp` | 阻塞态单跳连接全流程：选项应用 → ssh_connect → TOFU → 认证（私钥→auto→密码）；`evaluateHostKey`/`mapKnownHostsState`/`fingerprintSha256`/`base64EncodeNoPadding` 纯函数可单测 |
| `src/ui/dialogs/auth_dialog.hpp/.cpp` | 密码/口令/2FA 输入对话框（secretEcho 掩码） |
| `src/ui/dialogs/hostkey_dialog.hpp/.cpp` | TOFU 指纹确认对话框 + CHANGED/OTHER 红色高危阻断展示（仅展示，核心强制中止） |
| `src/ui/qt_auth_bridge.hpp/.cpp` | QtAuthBridge：AuthDispatcher 的 Qt 侧编组（QueuedConnection 切主线程弹模态、回填 AuthPromise）；`requestSync`（工作线程同步桥，主线程自动降级直弹）；`runConnectInBackground`（后台线程跑 connect） |
| `tests/core/test_session_opener.cpp` | 7 个新用例（base64/指纹已知向量、TOFU 判定矩阵、状态映射、选项离线读回、RAII 移动、connect 错误路径） |
| `tests/integration/test_sshd_connect.cpp` | 真实 sshd 全链路集成测试（`-DSSHFM_IT_TESTS=ON` 门控构建；缺环境 SKIP+exit 0） |
| `src/core/CMakeLists.txt` | libssh 依赖改 **PUBLIC**（core 公开头文件暴露 libssh 类型，ui/tests 需传递包含） |

### 2.2 本任务新勘误（libssh 0.12.2 实测/源码实证，均入代码注释）

1. **`SSH_OPTIONS_STRICTHOSTKEYCHECK` 是 int 选项（0/1），规格书「=ASK」写法不存在**：
   必须置 **1**——置 0（默认）时 `ssh_session_is_known_server` 对「所有文件均无匹配」
   谎报 `SSH_KNOWN_HOSTS_OK`，TOFU 被静默跳过（libssh-0.12.2 `knownhosts.c` L1228 实证；
   master 分支已改为 `SSH_STRICT_HOSTKEY_OFF/ACCEPT_NEW` 枚举，0.12.2 仍是 int）。
2. **`NOT_FOUND` 与 `UNKNOWN` 同路径处理**：known_hosts 文件不存在时 `is_known_server` 返回
   `NOT_FOUND(-1)`（非 UNKNOWN），官方示例 FALL_THROUGH 同处理；接受后
   `ssh_session_update_known_hosts` 自动创建文件（集成测试首跑实证）。
3. **0.12.2 无 `SSH_OPTIONS_SERVER_ALIVE_INTERVAL/COUNT_MAX`**（规格书 §5.2 保活条款失效，
   复审 P1-3 的「原生保活」结论对 0.12.2 不成立）：保活需应用层周期 `ssh_send_ignore`
   （头文件仅有 `SSH_GLOBAL_REQUEST_KEEPALIVE` 请求类型）。**留待 T1.3+ 在 SessionThread
   上以周期控制任务接线**，T1.2 不实现。
4. **认证结果码实测**：`SSH_AUTH_SUCCESS=0 / SSH_AUTH_DENIED / SSH_AUTH_PARTIAL /
   SSH_AUTH_INFO / SSH_AUTH_ERROR=-1`（`ssh_disconnect` 返回 **void**，非 int）。
5. **私钥口令缺失检测**：0.12.2 无「需要口令」专用错误码（SSH_ERR_* 族已移除）——
   无口令导入失败时经 UI 桥询问一次口令并重试（对损坏密钥最多多问一次，可接受，代码注释已说明）。
6. **指纹生成弃用 `ssh_get_fingerprint_hash`**（其返回缓冲释放语义头文件无文档，free/ssh_free 存疑）：
   改为自研零依赖 base64（无填充，OpenSSH 惯例）拼 `SHA256:` 前缀；
   以 SHA256("abc") 已知向量单测 + **ssh-keygen -lf -E sha256 交叉验证**（集成测试实测一致：
   `SHA256:LKNCFLIndLhjXNA+dO8VmzZ0nWD5wLjTk+6foihP+hA`）。摘要释放走官方
   `ssh_clean_pubkey_hash(&hash)`（examples/knownhosts.c 同构）。

### 2.3 设计要点

- **core 零 Qt 护栏不变**：连接流程只认 `SecretProvider`/`HostKeyDecider` 两个 std::function；
  Qt 编组全部在 ui/ 层 QtAuthBridge（QueuedConnection → 主线程模态 → AuthPromise 回填）。
  生命周期契约：bridge 须存活于所有使用它的线程之后（先 stop/join 再销毁）。
- **TOFU 分支**（与官方 examples/knownhosts.c 逐一同构）：OK→放行；UNKNOWN/NOT_FOUND→指纹
  弹窗→接受→`ssh_session_update_known_hosts`；**CHANGED/OTHER→红色高危展示后核心无条件中止**
  （decider 返回值被忽略——防 MITM 硬阻断，单测矩阵 + 活体篡改实验双证，§2.4）。
- **认证顺序**：显式私钥（含口令重试）→ `ssh_userauth_publickey_auto`（默认密钥/Agent，
  Windows Agent 属 Phase 2 Spike 范围，失败静默落密码路径）→ 密码。kbdint(2FA) 留 T2.2。
- **移交路径**：`connect()` 返回「已认证、仍阻塞态」的 session + 空事件环 →
  `SessionThread::adoptBlockingSession(session, event)` 切入非阻塞循环（T1.1 组件零改动复用）。

### 2.4 验证记录（2026-12-29 本地 Windows，验收口径见 §1.4）

1. **构建**：`tools/build.ps1` 全量配置 + 构建 **BUILD OK**，/W4 **零新告警**（含 ui 新源文件 AUTOMOC）。
2. **单元测试**：**20/20 PASS**（T1.1 的 13 + T1.2 的 7；ctest 2/2，it-sshd-connect 缺环境时 SKIP+exit 0）。
3. **真实 sshd 集成测试**（本机回环，环境搭建见 §2.5）——三场景全过：
   - **首跑 TOFU**：UNKNOWN → 自动接受 → known_hosts 写入 → ed25519 公钥认证 →
     `adoptBlockingSession` 接管 → 事件环 1.5s 空转泵送后任务准时落定 →
     **活会话短阻塞事务**（runBlocking 内 `ssh_channel_open_session` 成功——非阻塞态直接
     open 会返回 SSH_AGAIN，证明事务切换真实生效）→ 事务后循环仍健康 → stop → `ssh_disconnect` 干净收尾；
   - **次跑已知主机**：known_hosts 命中（state=OK）直连，全链路同上；
   - **MITM 负测试**：手工篡改 known_hosts 中密钥 → `is_known_server` 返回 CHANGED →
     **decider 应答 true 仍被核心强制阻断**（"host key CHANGED - possible MITM, connection blocked"，exit 1）。
4. **指纹交叉验证**：集成测试内 `ssh-keygen -lf <known_hosts> -E sha256` 输出与自研指纹逐字一致。

### 2.5 本机 sshd 集成测试环境（已部署，可回滚）

- `Add-WindowsCapability -Online -Name OpenSSH.Server~~~~0.0.1.0`（无重启）；sshd 服务 Running/Automatic，22 端口回环可达。
- 测试密钥 `C:\ProgramData\ssh\sshfm_it_key`（ed25519 免口令）；公钥写入
  `C:\ProgramData\ssh\administrators_authorized_keys`（`icacls /inheritance:r` 仅 SYSTEM+Administrators）。
- 运行：`set SSH_GUI_FM_IT_HOST=127.0.0.1 & set SSH_GUI_FM_IT_USER=Administrator & set SSH_GUI_FM_IT_KEY=C:\ProgramData\ssh\sshfm_it_key & set SSH_GUI_FM_IT_KNOWN_HOSTS=<可写路径>\kh & build\tests\sshfm-it-connect.exe`
- **环境陷阱**：DSH 受限 harness 下子进程写 `%TEMP%` 被拒（known_hosts 与 ssh-keygen 输出重定向均失败）——
  `SSH_GUI_FM_IT_KNOWN_HOSTS` 必须指向工作区内路径（默认 TEMP 仅在普通终端可用）。
- 回滚：`Remove-WindowsCapability -Online -Name OpenSSH.Server~~~~0.0.1.0`；删除 sshd 服务与上述两个文件。
  保留 sshd 便于后续 T1.x 集成回归（如领导要求可回滚）。

### 2.6 遗留与下一步

- Windows SSH Agent（Pageant/命名管道）实测属 Phase 2 Spike（R3）；当前 auto 路径对其失败静默降级。
- 保活（§2.2 勘误 3）T1.3+ 接线。
- 下一步 **T1.3**：SFTP 基础操作（list/stat/mkdir/rename/delete/chmod，控制队列串行 +
  两参 `sftp_new_channel(session, channel)` 短事务创建，phase0 §7 勘误落地）。