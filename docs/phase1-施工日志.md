# Phase 1 施工日志

> 日期：2026-12-29 ｜ 状态：T1.1 签字；T1.2 签字；T1.3 签字；**T1.4 完成报验**（本地 Windows 构建 /W4 零新告警 + 冒烟 exit 0 + core 单测 31/31 + Qt 模型测试 6/6，见 §4）；验收口径见 §1.4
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
- 保活（§2.2 勘误 3）T1.3+ 接线。→ **已在 T1.3 落地**（§3.1）。
- 下一步 **T1.3**：SFTP 基础操作（list/stat/mkdir/rename/delete/chmod，控制队列串行 +
  两参 `sftp_new_channel(session, channel)` 短事务创建，phase0 §7 勘误落地）。→ **已完成**（§3）。

---

## 3. T1.3 — SFTP 基础操作 + 空闲保活接线（完成报验）

### 3.1 交付物

| 文件 | 内容 |
|------|------|
| `src/core/sftp/sftp_handles.hpp` | SftpSessionGuard（sftp_free，**连带 channel**）/ SftpFileGuard（sftp_close）/ SftpDirGuard（sftp_closedir）/ SftpAttributesGuard（sftp_attributes_free）RAII，可移动 |
| `src/core/sftp/sftp_client.hpp/.cpp` | SftpClient：create（runBlocking 短事务内 channel → request_sftp → 两参 sftp_new_channel → sftp_init）+ listDir/stat/lstat/readlink/mkdir/mkdirAll/rename(overwrite)/removeFile/removeDir/removeRecursive/chmod(setstat)/symlink/writeFile；纯函数：toDisplayUtf8/joinRemotePath/parentPathOf/entryFromAttributes/renameTargetActionFor/sftpErrorText |
| `src/core/ssh/session_thread.hpp/.cpp` | **空闲保活接线**：KeepaliveTimer（惰性首锚、时钟可注入）+ SessionThread 循环每轮 maybeSendKeepalive（周期 ssh_send_ignore，默认 30s，0=关闭）；Options.keepaliveIntervalSec |
| `tests/core/test_sftp_client.cpp` | 11 个新用例（路径规范化、UTF-8 清洗含过long向量、条目映射/软链接判定、rename 预删除决策、保活触发时机、守卫 nullptr/移动语义） |
| `tests/integration/test_sftp_operations.cpp` | 真实 sshd SFTP 全链路 IT（-DSSHFM_IT_TESTS=ON 门控，缺环境 SKIP+exit 0） |
| `tests/harness/test_harness.hpp` | 逐用例 flush 的 [RUN]/[PASS] 输出（崩溃定位用，本次事故中证实关键） |

### 3.2 设计要点

1. **创建序列（两参勘误落地）**：`ssh_channel_new → ssh_channel_open_session → ssh_channel_request_sftp → sftp_new_channel(session, channel) → sftp_init`，全程在 `SessionContext::runBlocking()` 短事务内。**channel 所有权移交 sftp**（0.12.2 源码实证：sftp_free 内部 ssh_channel_free）——创建失败路径才自行 ssh_channel_free，杜绝双重释放。
2. **串行调度**：所有 SFTP 元数据操作 = 一个 `SessionThread::post(TaskPriority::Control, ...)` 任务，任务体内 `ctx.runBlocking([...]{ return client.op(...); })`（sftp_* 要求阻塞态 + Control 任务循环线程串行 → 跨任务共享 client 无需加锁）。
3. **条目模型**：RemoteFileEntry 同时保留 `rawName`（原始字节，所有 SFTP 请求只用它）与 `displayName`（UTF-8 有损清洗：非法/过long/代理区/截断 → U+FFFD，仅 UI 用）；size/mtime64(回退32位)/permissions(原始字 + permissionBits() 屏蔽 S_IF*)/uid/gid/owner/group/type。
4. **软链接安全红线**：readdir 的 type 即 lstat 语义；listDir 对 SYMLINK 条目尽力解析（readlink + stat 目标）→ linkTarget/linkDangling（NO_SUCH_FILE/NO_SUCH_PATH）/linkTargetIsDir，解析失败不使整次 listDir 失败；**removeRecursive 对软链接（含目录软链接）一律 sftp_unlink，严禁递归进入目标**；深度上限 64。
5. **rename overwrite**：SFTP v3 无协议级标志（LIBSFTP_VERSION=3）→ overwrite=true 时客户端 lstat 目标（不跟随软链接）：目录→rmdir、文件/软链接→unlink，再重试 rename。overwrite=false 且目标存在时的行为属服务器相关，不做断言。
6. **chmod**：sftp_setstat + SSH_FILEXFER_ATTR_PERMISSIONS（跟随软链接改目标，POSIX chmod 语义；lsetstat 暂不需要）。
7. **保活**：KeepaliveTimer 首调惰性锚定（防 steady_clock 大基数首轮即触发）；循环每轮检查，到期 ssh_send_ignore（SSH_AGAIN 不推进时钟下轮重试；OK/ERROR 推进防紧循环）。**勘误**：0.12.2 无流量计数器，「N 秒无包收发」退化为周期发送（目的不变：防网关空闲掐断）；markActivity 预留真实信号接入。

### 3.3 本任务新勘误（libssh 0.12.2 / 环境实测）

1. **`ssh_disconnect` 释放 session 全部 channel（P0 级生命周期红线）**：源码实证 client.c——disconnect 循环 `ssh_channel_do_free` 所有 channel 并移出列表；此后 `sftp_free` 仍会对悬空 channel 执行 ssh_channel_send_eof/ssh_channel_free → **use-after-free（AV，本任务 IT 实测复现）**。正确顺序：**stop 事件循环 → sftp_free → ssh_disconnect → ssh_free**。已写入 SftpClient 头注释 + IT teardown（修复后复验通过）。
2. **Windows OpenSSH sftp 不支持 SSH_FXP_SYMLINK**：sftp_symlink 返回 "no such file" → IT 软链接场景自动 SKIP（1 skip，其余全过）。软链接红线逻辑由单测覆盖（removeRecursive 类型分支 + renameTargetActionFor(SYMLINK)→unlink）；活体验证留待 Linux 环境（如有）。
3. `ssh_channel_request_sftp` 在 0.12.2 存在（libssh.h 实测）；sftp_new_channel 文档要求 channel「subsystem already allocated」→ 创建序列必须先 request_sftp。

### 3.4 构建工程事故复盘（T1.3 开发期，0xC0000409 fastfail）

**现象**：T1.3 全量单测 exe 启动即崩（无任何输出），固定偏移 0x21301；最小化探针/IT exe 均正常；git stash 回退 T1.2 状态后同一套件 20/20 正常。
**定位**：WER 事件日志偏移 + .pdata 函数边界 + capstone 反汇编 → 0x21301 为 UCRT `__fastfail` 实现（IsProcessorFeaturePresent(**PF_FASTFAIL_AVAILABLE=23**) 分支 + `int 0x29`）→ 进程主动 fastfail（栈/堆破坏类）。
**根因**：**git stash/pop 往返后 ninja 增量依赖跟踪漏重建**——`test_sshd_connect.cpp.obj`（20:19:56）旧于 `session_thread.hpp`（20:20:10，pop 恢复的新 mtime），旧布局目标文件（SessionThread 无 keepalive_ 成员）与新 core 库链接 → 栈上构造尺寸/成员偏移错配 → 栈破坏 fastfail。
**处置**：wipe build 目录全量重建后稳定（31/31 × 3 轮）。**规则：stash/分支切换后必须清理受影响目标再构建**（CI 每次干净 checkout，不受影响）。教训：测试框架已加逐用例 flush，此类「无输出崩溃」可直接定位到用例。
**附带收获**：新单测当场捕获一个真 bug——toDisplayUtf8 的 validUtf8Sequence 误对前导字节低位做零检查（UTF-8 前导字节低位是数据位），合法 3 字节序列被判非法；已改为纯码点范围拒绝（过long/代理区/超范围），并补过long（C0 80/E0 80 80/F0 80 80 80）与合法 2 字节测试向量。

### 3.5 验证记录（2026-12-29 本地 Windows，验收口径见 §1.4）

1. **构建**：`tools/build.ps1` 全量 **BUILD OK** + 离屏冒烟 **exit 0**，/W4 **零新告警**。
2. **单元测试**：**31/31 PASS × 3 轮稳定**（T1.1 13 + T1.2 7 + T1.3 11）；`ctest --test-dir build` **3/3**（IT 目标缺环境自跳过）。
3. **真实 sshd 集成**（本机回环，环境见 §2.5）：
   - `it-sshd-connect`：**PASS**（TOFU 首跑 → 写 known_hosts → 认证 → adoptBlockingSession → 事件环 → 活会话短阻塞事务开 channel → 干净断开）；
   - `it-sftp-operations`：**PASS（1 skip）**——mkdirAll 多级 + 逐级 lstat 校验；writeFile+stat/lstat（size/type/mtime）；listDir 条目属性；rename overwrite（目标存在 → lstat+预删除+rename 路径实测）；chmod 0600（setstat → stat 回读一致）；**removeRecursive 软链接安全**（树内目录软链接被 unlink、**树外目标目录及 marker 文件完好**）；**保活实发**（interval=1s，中段空转 >2s，ssh_send_ignore 触发 ≥2 次后连接仍存活）；teardown 按 §3.3 勘误 1 顺序（修复前 AV、修复后复验）；软链接创建场景 SKIP（Windows OpenSSH 不支持，§3.3 勘误 2）。

### 3.6 遗留与下一步

- 软链接活体验证留待 Linux 环境（Windows OpenSSH 不支持 symlink 请求）。
- `writeFile` 仅为测试/基础支持；传输流水线（aio 滑窗 + 动态块大小）属 T2.5，复用 `waitAioWithRetry`。
- 下一步 **T1.4**：RemoteFsModel（扁平 QAbstractItemModel + 分批插入 + raw_name 原始字节保留）。→ **已完成**（§4）。

---

## 4. T1.4 — RemoteFsModel 远程文件列表数据模型（完成报验）

### 4.1 交付物

| 文件 | 内容 |
|------|------|
| `src/ui/models/remote_fs_model.hpp/.cpp` | RemoteFsModel：扁平 QAbstractItemModel（**禁 QStandardItemModel**）；连续 `std::vector<RemoteFileEntry>` 存储；`appendEntries` 分批增量插入（beginInsertRows/endInsertRows 单包裹整批，建议批 1,000~2,000）；`setPath` 重置 + 可选 ".." 导航项（非根路径首行）；5 列（名称/大小/修改时间/权限/属主属组）+ 8 个自定义 Role + DecorationRole 主题图标名 + formatSize/formatPermissions 纯函数 + `joinCurrentPath`（操作路径拼接唯一合法入口） |
| `src/ui/models/remote_fs_proxy_model.hpp/.cpp` | RemoteFsProxyModel：目录优先；**".." 方向感知钉顶**（升降序均首行）；大小/时间/权限数值排序（非字符串）+ 名称原始字节字典序；数值相等名称 tie-break；`setFilterText` 即时名称过滤（".." 永保留）；`setSortColumn` 为视图层唯一排序接入口（跟踪列号与方向） |
| `tests/qt/test_remote_fs_model.cpp` | 6 个用例（纯 Qt6::Core 可运行，无 QApplication）：10 万条目分批压测、非法 UTF-8 rawName 往返保真、".."+目录优先+数值排序、软链接/悬空展示属性、属主回退/格式化/列头、名称过滤 |
| `tests/CMakeLists.txt` | 新目标 `sshfm-qt-model-tests`（经 ssh_gui_fm::ui 传递 Qt6::Core + core，**不污染纯 C++ sshfm-core-tests**）；测试属性 ENVIRONMENT 注入 Qt bin 到 PATH（configure 期 IMPORTED_LOCATION 解析，ctest 自包含） |
| `tests/harness/test_harness.hpp` | TH_CHECK_EQ 失败时打印可流化操作数值（`if constexpr` IsStreamable）——本任务排序疑云的定位利器 |

### 4.2 设计要点（对照领导指令）

1. **rawName 保真红线**：RawNameRole 返回 `QByteArray(rawName.data(), size)` 字节级保真（非法 UTF-8 单测验证）；所有操作路径 = `model.joinCurrentPath(RawNameRole)`；**FullPathRole 仅展示**（QString 无法承载任意字节），不承担操作语义——头文件红线注释固化。
2. **展示列**：名称（displayName 清洗文本 + DecorationRole 图标名 go-up/folder/file/symlink/symlink-dangling——模型只产 Qt6::Core，QIcon::fromTheme 映射留 T1.5 视图层）；大小（formatSize 1024 进制 1 位小数，目录 "-"）；修改时间（yyyy-MM-dd hh:mm）；权限（drwxr-xr-x 式类型字符+rwx，PermissionsRole 返回 0o7777 数值）；属主/属组（**v3 空字符串回退 uid:gid**）。
3. **数值 Role 与列无关**：SizeBytesRole/MtimeRole/PermissionsRole 按条目返回（任意列索引可查）——代理模型以列 0 索引查询数值时不会落空。
4. **排序**：lessThan 升序语义（降序翻转由基类负责）；".."" 钉顶规则**方向感知**（见 §4.3-3）；数值键相等 → 名称字节序 tie-break（全序确定性）。

### 4.3 本任务新发现/勘误（Qt 6.11.3 实测）

1. **`beginInsertRows` 返回 void**（Qt5 的 bool 返回值已移除）——编译期 C2171 捕获，已按 Qt6 语义调用。
2. **`invalidateFilter()` 已弃用**（C4996）→ `beginFilterChange()/endFilterChange(Direction::Both)` 包裹过滤状态变更（Qt 6.11 头文件实证的替代 API）。
3. **QSortFilterProxyModel 降序机制 = 参数交换或结果取反**（两种机制推导一致）——".." 钉顶规则必须随跟踪的 `sortOrder_` 返回（升序 `lUp` / 降序 `rUp`）。**反例实证**：「一方为 up 恒 true」会同时使 lessThan(up,n) 与 lessThan(n,up) 为 true → 破坏严格弱序 → stable_sort 结果不定（调试输出实证 ".." 随机落位）。代理不公开当前排序列/方向 → `setSortColumn` 跟踪并作为视图层唯一接入口（T1.5 表头排序必须经此，直接调基类 sort() 会绕过跟踪）。
4. **数值排序 tie 必须名称 tie-break**：否则 stable_sort 保持源序，同秒 mtime/同大小条目顺序随服务端 readdir 漂移（单测捕获：mtime 场景文件组保持源序而非确定序）。
5. **QSortFilterProxyModel 在 Qt 6.11 归属 QtCore**（非 QtWidgets）——`<QSortFilterProxyModel>` 包含路径无碍，测试目标链接 Qt6::Core 即足。
6. **测试运行期 Qt DLL**：0xC0000135（DLL 缺失）→ ctest 测试属性 ENVIRONMENT 注入 Qt bin（vcpkg 侧 DLL 由 applocal-deps 自动复制 exe 同目录）。

### 4.4 验证记录（2026-12-29 本地 Windows，验收口径见 §1.4）

1. **构建**：`tools/build.ps1` 全量 **BUILD OK** + 离屏冒烟 **exit 0**，/W4 **零新告警**。
2. **测试**：`ctest --test-dir build` **4/4**；core 单测 **31/31**（T1.1~T1.3 回归）；**Qt 模型测试 6/6**：
   - 10 万条目分批插入（100 批 × 1,000）：**19 ms**，增量 rowsInserted 信号计数 = 100（非 reset），末条 RawNameRole 可达；
   - 非法 UTF-8 rawName（孤立续字节 0x80）：RawNameRole 字节级保真 + joinCurrentPath 原始字节拼接 + 展示名 U+FFFD 清洗；
   - ".." 升/降序钉顶 + 目录优先 + 大小数值序（2<10<100，字符串序会误排）+ 时间数值序 + tie-break；
   - 软链接/悬空链接展示属性（symlink/symlink-dangling/folder/file/go-up）；
   - 属主回退（"1000:100"）、formatSize/formatPermissions、5 列列头、名称过滤（大小写不敏感 + ".." 永保留）。
3. 真实 sshd 双 IT 回归通过（缺环境自跳过，ctest 4/4 含之）。

### 4.5 遗留与下一步

- 视图层接线属 **T1.5**：表头排序经 `setSortColumn`、DecorationRole → QIcon::fromTheme、导航驱动 `setPath`/`appendEntries`（SftpClient listDir → 分批投喂，批 1,000~2,000）、".." 激活走 `parentPathOf(currentPathRaw)`。
- 下一步 **T1.5**：主窗口（单栏文件视图 + 面包屑 + 连接流程接线 + 右键菜单/快捷键）。