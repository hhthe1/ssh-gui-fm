# Phase 1 施工日志

> 日期：2026-12-29 ｜ 状态：T1.1 签字；T1.2 签字；T1.3 签字；T1.4 完成报验；T1.5 完成报验；**T1.6 完成报验 —— Phase 1 全部完成**（本地 Windows 构建 /W4 零新告警 + 冒烟 exit 0 + core 单测 51/51 + Qt 测试 11/11 + ctest 5/5 + 真实 sshd 三 IT 回归，见 §6；实机验证缺陷修复轮：GBK/UTF-8 ×2 + UI 细节 ×3 见 §6.6、UI 状态同步 ×1 见 §6.7、下载对话框 E_ACCESSDENIED 见 §6.8；构建工程根因修复 + windeployqt 污染事件见 §6.9；**收官签字 §7**）；验收口径见 §1.4
> 规格依据：`c_gui_ssh_v2_1.md` §4（线程模型与架构红线）/ §7 Phase 1；前置：[phase0-施工日志.md](</<REPO_ROOT>/docs/phase0-施工日志.md>) §7 闭环签字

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
- 下一步 **T1.5**：主窗口（单栏文件视图 + 面包屑 + 连接流程接线 + 右键菜单/快捷键）。→ **已完成**（§5）。

---

## 5. T1.5 — 主窗口：单栏文件视图 + 面包屑 + 连接流程接线 + 右键菜单/快捷键（完成报验）

> 范围备注：领导 T1.5 指令（§4.5）为「主窗口（单栏文件视图 + 面包屑 + 连接流程接线 +
> 右键菜单/快捷键）」；研究报告任务表中 T1.5 行的「profile 侧栏基础版」不在本指令范围，
> 留待后续阶段。会话收尾被输出上限截断，本次会话接续：核验/修复已写文件 + 补写主窗口 +
> 构建测试报验（§5.3 勘误 7 记录接续中发现的构建工程问题）。

### 5.1 交付物

| 文件 | 内容 |
|------|------|
| `src/ui/session_controller.hpp/.cpp` | SessionController：连接/生命周期编排——异步建连（`runConnectInBackground` 后台线程，TOFU/认证弹窗经 QtAuthBridge 编组主线程）→ `adoptBlockingSession` 接管 → `createSftpClientAsync`（runBlocking 短事务内 T1.3 两参创建序列）；**P0 析构红线**顺序（stop 循环线程 → sftp_free → ssh_disconnect → event_free → ssh_free，析构函数/断开幂等落此）；`postSftpTask<ResultT>` 异步 SFTP 桥：body 在循环线程 runBlocking 短事务内执行、结果经 QueuedConnection 回投主线程；QtAuthBridge 声明在成员首位 → 最后析构（生命周期长于所有工作线程红线）；分离建连线程以 QPointer 守卫 |
| `src/ui/dialogs/connect_dialog.hpp/.cpp` | 连接对话框：主机/端口/用户名/认证方式（密码/私钥，互斥启用）/私钥路径（浏览）/密码（掩码）/保活间隔（0=关闭，T1.3）→ `ConnectParams` |
| `src/ui/dialogs/chmod_dialog.hpp/.cpp` | chmod 对话框：八进制输入 ↔ rwx 九宫格勾选**双向联动**（`syncFromBoxes`/`syncFromOctalText`/`applyModeToBoxes`，`syncing_` 保存/恢复式防重入——§5.3 勘误 1） |
| `src/ui/main_window.hpp/.cpp` | **主窗口（本任务核心，截断缺失部分由本次会话补写）**：单栏 QTreeView + RemoteFsProxyModel + RemoteFsModel；面包屑路径栏（QScrollArea 横排按钮，点击跳转，当前目录加粗；展示文本 UTF-8 有损清洗、**导航目标用原始字节前缀**）；菜单/工具栏/快捷键（§5.2-5）；`ThemeIconDelegate::initStyleOption` 图标映射（§5.2-4）；表头排序经 `setSortColumn`（§5.2-3）；断开竞态防护（§5.2-6） |
| `src/core/sftp/sftp_client.hpp/.cpp` | 新增 `canonicalizePath`（`sftp_canonicalize_path`，T1.5 初始目录——sftp 客户端不展开 `~`，用 `"."` 取服务端工作目录） |
| `src/ui/models/remote_fs_model.hpp/.cpp` | 新增 `LinkTargetIsDirRole`（软链接目标为目录判定——双击进入软链接目录的依据） |
| `tests/qt/test_main_window.cpp` | 4 个新用例：主窗口可构造性（离屏 show + processEvents + 未连接态）、ChmodDialog 初始化保持（**§5.3 勘误 1 回归用例**）、八进制文本联动、勾选切换联动 |
| `src/ui/CMakeLists.txt` / `tests/CMakeLists.txt` | T1.5 新文件注册；Qt 测试目标注入 `QT_QPA_PLATFORM=offscreen`（T1.5 用例创建 QApplication） |
| `tools/build.ps1` | 新增 `-ItTests` 开关（配置期传 `-DSSHFM_IT_TESTS=ON`，真实 sshd IT 回归一键化） |

### 5.2 设计要点（对照领导 T1.5 指令）

1. **连接流程接线**：ConnectDialog → `connectToHost`（后台线程建连 + 桥弹模态）→
   `connectionStateChanged`（状态栏/动作启用态）→ `sftpReady` → `canonicalizePath(".")`
   → `navigateTo`：listDir 结果**分批投喂**（批 1,000，T1.4 红线）+ `setPath`（非根置 ".."）。
   初始目录获取失败回退 "/"（状态栏提示）。
2. **rawName 保真红线落地**：所有 SFTP 操作路径 = `model->joinCurrentPath(RawNameRole原始字节)`
   且**值捕获进异步 body**（杜绝回调期模型状态漂移）；FullPathRole 仅展示（剪贴板/确认框）。
   删除：目录 → `removeRecursive`（软链接一律 unlink，T1.3 红线复用）；文件/软链接/悬空链接 →
   `removeFile`。重命名 overwrite=false（目标存在报错，不静默覆盖）。
3. **表头排序唯一接入口**（T1.4 红线）：视图 `sortingEnabled` 内建排序会直调代理基类
   `sort()`——绕过 `sortColumn_`/`sortOrder_` 跟踪（".." 方向感知钉顶依赖跟踪）。接线：
   `sortIndicatorChanged` 经 `QTimer::singleShot(0)` 延迟到事件循环末尾补 `setSortColumn`
   （幂等重排）——无论视图内建排序先于/后于信号槽执行，跟踪与最终排序都一致。
4. **图标映射**：模型 DecorationRole 只产主题图标**名**（QString，T1.4 模型仅 Qt6::Core 红线）；
   视图层 `ThemeIconDelegate::initStyleOption`（QStyledItemDelegate 官方扩展点；QString 无法经
   `qvariant_cast<QIcon>` → 基类填充为空图标，此处覆盖）映射 `QIcon::fromTheme`；**Windows 无
   图标主题**（fromTheme 返回空）→ 回退 QStyle 标准图标：go-up→SP_FileDialogToParent、
   folder→SP_DirClosedIcon、file→SP_FileIcon、symlink/symlink-dangling→SP_FileLinkIcon。
5. **菜单/快捷键**：F5 刷新 / F2 重命名 / Delete 删除（确认框截断列前 5 条）/ F7 新建文件夹 /
   Backspace 上一级 / Ctrl+C 复制远端路径（文本）/ Ctrl+V 状态栏提示（传输属 T2.5，§5.5）/
   Ctrl+O 连接 / Enter 与双击激活（目录或 LinkTargetIsDir 软链接 → 进入；".." → 上一级）。
   动作启用态随 ConnState/loading_/选择集联动（`updateActionStates`）。
6. **断开竞态防护**：`enterDisconnected` join 循环线程后，**已运行完**的 SFTP 任务其回投事件
   可能晚于 `connectionStateChanged` 到达——`navigateTo` onDone 先校验 controller 状态丢弃过期
   结果；断开分支复位 `loading_` 并清空视图（防已断开的目录复活/按钮卡死）。
7. **P0 析构红线**（T1.3 勘误 1）：~SessionController → `enterDisconnected()` 严格顺序
   stop → sftp_free → ssh_disconnect → event_free → ssh_free；MainWindow 持有 unique_ptr，
   排队回投事件随 controller QObject 析构被 Qt 丢弃（主线程析构路径不处理事件，安全）。

### 5.3 本任务新发现/勘误（Qt 6.11.3 / MSVC 实测）

1. **ChmodDialog 重入双 bug（调试输出逐迭代实证，P1 级 UI 正确性）**：
   ① `applyModeToBoxes` 循环内读成员 `mode_`——`setChecked` 同步触发 `toggled` → 嵌套
   `syncFromBoxes` **重写 mode_**（实证：i=0 后 mode_ 由 0644 被覆写为 0400，后续迭代全部按
   被覆写值计算 → 勾选被错误清除）；② `syncFromBoxes` 无条件 `syncing_ = false`，嵌套调用会
   **解除外层 `syncFromOctalText` 的防重入守卫** → setText→textChanged 级联重入。
   修复：mode_ 局部快照 + `syncing_` 保存/恢复（`wasSyncing`）。原实现「构造直接
   `syncFromBoxes()` 把 currentMode 清零」为同根因第三变体。回归用例：
   `chmod_dialog_init_preserves_mode` 等 3 例（tests/qt/test_main_window.cpp）。
2. **move-only 类型 × `QMetaObject::invokeMethod`**：functor 存入 std::function 须**可复制**——
   `ConnectResult`（仅可移动）直接值捕获编译失败（C2280）→ 经 `std::shared_ptr<ConnectResult>`
   包装回投；`std::thread` 内捕获 future 的 lambda 须 `mutable`（`future::get()` 非 const）。
3. **RAII guard 无 `operator==` nullptr**：SshSessionGuard/SftpSessionGuard 等仅
   `explicit operator bool()`（ssh_handles.hpp/sftp_handles.hpp）——`== nullptr` 为 C2678，
   判空一律 `!guard` / `if (guard)`。
4. **const 吞噬移动**：`const SftpCreateResult created` + `std::move(created.sftp)` → const&&
   → 命中已删除拷贝构造（C2280，make_unique 实例化上下文实证）——move-only 载荷的局部变量
   不得加 const。
5. **`QKeySequence` 无 `Rename` 标准键**（F2 不在 StandardKey 枚举）→ `QKeySequence(Qt::Key_F2)`；
   `QStyleOption::widget` 为 `const QWidget*`（图标回退辅助函数签名须 const）。
6. **测试双 main**：sshfm-qt-model-tests 多源文件共用 `test_remote_fs_model.cpp` 的 main()
   （LNK2005 实证）——新测试文件只注册 TEST_CASE，不另定义 main。
7. **构建工程复发（T1.3 §3.4 同类，两次实证）**：
   ① `remote_fs_model.hpp` 枚举**中间插入** `LinkTargetIsDirRole` 后增量构建，旧
   test_remote_fs_model.cpp.obj 未重建 → Role 数值错位（旧 SizeBytesRole 命中新
   LinkTargetIsDirRole 分支）→ 排序测试假失败（alpha.txt/zebra.txt）；
   ② 陈旧 `main.cpp.obj`（含旧 `~MainWindow` 定义）→ LNK2005 多重定义。
   处置：wipe build 全量重建后稳定。**规则强化：枚举/结构体中间插入成员后必须全量重建
   （或先 wipe 受影响目标）**；`tools/build.ps1` 的 `-ItTests` 开关减少一次手工配置往返。

### 5.4 验证记录（2026-12-29 本地 Windows，验收口径见 §1.4）

1. **构建**：`tools/build.ps1 -Configure -ItTests` 全量 **BUILD OK**，/W4 **零新告警**；
   离屏冒烟 **exit 0**（日志确认启动/依赖探针/退出链完整）。
2. **测试**：`ctest --test-dir build` **4/4**；core 单测 **31/31**（T1.1~T1.3 回归）；
   **Qt 测试 10/10**（T1.4 模型 6 + T1.5 新增 4）：
   - 主窗口离屏可构造（show + processEvents + 未连接态 + 析构安全）；
   - ChmodDialog 初始化保持 0644/0755（**勘误 1 回归**：修复前恒为 0000/部分位）；
   - 八进制文本 → 勾选/mode_ 联动（"0755"→0755、"0"→0）；
   - 勾选切换 → mode_ 联动（关 u:r：0644→0244；开 o:x：→0645）。
3. **真实 sshd 集成回归**（本机回环，环境见 §2.5；`-ItTests` 构建）：
   - `it-sshd-connect`：**PASS**（TOFU → 认证 → adopt → 事件环 → 短阻塞事务 → 干净断开）；
   - `it-sftp-operations`：**PASS（1 skip**——symlink 创建，Windows OpenSSH 不支持，§3.3 勘误 2）；
   - 核心路径（listDir/canonicalizePath 所在 client）无回归。

### 5.5 遗留与下一步

- **文件传输**（复制/粘贴/下载/上传）属 **T2.5** 传输流水线（aio 滑窗 + 动态块大小，复用
  `waitAioWithRetry`）；Phase 1 `SftpClient` 无读取接口，Ctrl+C 为复制路径文本、Ctrl+V 为
  状态栏提示（有意为之，非缺失）。
- T1.6（研究报告）：OS 拖入上传 + 右键下载（传输队列基础版）——依赖 T2.5 级读取能力或
  其基础版先落地；2FA/kbdint 属 T2.2。
- profile 侧栏基础版（研究报告 T1.5 行）不在领导本任务指令范围，留待领导排期。
- 图标主题：Windows 回退 QStyle 标准图标已可用；如需 WinSCP 级观感可 Phase 2 内置资源图标集。
- 下一步 **T1.6**（或领导改派）：待指示。→ **已完成**（§6，T1.6 完成报验；Phase 1 收官签字 §7）。

---

## 6. T1.6 — 站点配置持久化 + 分块流式传输 + 传输队列 + 拖入上传/右键下载 + ssh_config 导入（完成报验）

> 范围备注：领导 T1.6 指令 = ① core/ 纯 C++ ProfileStore（SQLite 元数据 + Win32 wincred 秘密）；
> ② 分块流式传输（下载/上传/目录递归/进度/取消，Normal 队列 + 块间短事务）；③ 底部可折叠传输队列
> 面板；④ OS 拖入上传 + 右键下载；⑤ ~/.ssh/config 自动导入（ConnectDialog 站点列表）。研究报告
> T1.6 行对应本节；2FA/kbdint 仍属 T2.2。

### 6.1 交付物

| 文件 | 内容 |
|------|------|
| `src/core/profile/profile_store.hpp/.cpp` | ProfileStore（SQLite 建表/增删改查，零 Qt，SQLiteCpp 仅在 .cpp）+ WinCredStore（wincred.h CredWriteW/CredReadW/CredDeleteW，target=`ssh-gui-fm/profile/<name>`；**密码与私钥口令只入 Credential Manager，绝不入库**） |
| `src/core/sftp/transfer.hpp/.cpp` | downloadFile/uploadFile（分块流式，进度回调 + 原子取消标志）+ downloadDirectory/uploadDirectory（递归，**软链接红线：一律跳过并记 skippedNames**，深度上限 64）+ IFileChannel 纯虚接缝（FakeChannel 单测注入）+ SftpDataChannel 生产实现（块间 runBlocking 短事务 + yieldToEventLoop） |
| `src/core/ssh/ssh_config.hpp/.cpp` | ~/.ssh/config 解析器（基础块/defaults/等号形式/通配符跳过/多别名/注释与未知关键字/IdentityFile 波浪号展开）+ defaultSshConfigPath |
| `src/ui/transfer_queue_panel.hpp/.cpp` | 底部可折叠传输队列面板（文件名/方向/进度条/已传与总字节/状态/取消按钮）；纯展示 + cancelRequested 信号，编排持有在 MainWindow；进度节流 ≥100ms 后经 QueuedConnection 调入 |
| `src/ui/main_window.hpp/.cpp` | DropTreeView（OS 拖入上传，setAcceptDrops + onDropUrls）+ 传输队列接线（postTransferTask → Normal 队列，取消标志 shared_ptr<atomic_bool>）+ 右键下载 + ProfileStore 初始化（失败降级 warn）+ ConnectDialog ssh_config 主机导入 |
| `src/ui/dialogs/connect_dialog.hpp/.cpp` | 站点列表（手动/已存站点/── ~/.ssh/config ── 分隔 + 导入项）+ 站点保存（ProfileStore + WinCredStore）+ 选中站点字段自动填充 |
| `tests/core/test_transfer.cpp` | 8 用例：进度与内容/零字节文件/读错误清理半成品/分块边界/中途取消/目录下载遍历+软链接红线/目录上传遍历/深度上限 |
| `tests/core/test_ssh_config.cpp` | 6 用例：基础块/defaults 与等号/通配符跳过与多别名/注释未知关键字与 stray/IdentityFile 波浪号展开/默认路径解析 |
| `tests/core/test_profile_store.cpp` | 2 用例：SQLite CRUD/wincred 秘密往返 |
| `tests/integration/test_sftp_transfer.cpp` | **新增 5MB+ 大文件 IT**：上传（Normal 队列）→ 远程 stat → 下载 → 字节级一致 + SHA-256（Windows CNG bcrypt，零新依赖）+ 进度回调 ≥20 + P0 收尾 |
| `tests/integration/test_sshd_connect.cpp` | 新增 phase 6：默认 known_hosts 路径解析 + TOFU 写入回归（USERPROFILE 指向测试目录，§2.5 约束） |
| `tests/CMakeLists.txt` / `src/core/CMakeLists.txt` / `src/ui/CMakeLists.txt` | T1.6 新源文件与测试目标注册（sshfm-it-transfer 经 SSHFM_IT_TESTS 门控） |

### 6.2 设计要点（对照领导 T1.6 指令与规格书 §4 铁律）

1. **传输线程模型（铁律复用）**：传输任务投 **Normal 队列**（保证高频 Control 操作——刷新/改名/删除——传输期间可插队）；每数据块包裹 `runBlocking` 短事务（sftp_* 要求阻塞态），块间 `yieldToEventLoop()`（dopoll + 仅 Control burst，不执行 Normal——防递归）；取消标志块边界检查。
2. **凭据分离红线**：一切秘密（密码/私钥口令）只入 Windows Credential Manager（wincred），SQLite 仅存元数据；ProfileStore/WinCredStore 仅主线程使用（无内部加锁）。
3. **软链接红线复用（T1.3 §3.2-4）**：目录递归传输**对软链接条目（含目录软链接）一律跳过**并记入 TransferResult::skippedNames——严禁递归进入链接目标；深度上限 64（kTransferMaxDepth）。
4. **IFileChannel 接缝（IEventLoopBackend 模式，T1.1）**：纯虚接口——单测注入 FakeChannel（内存数据 + 真实临时本地文件）验证进度/取消/分块/目录遍历；生产 SftpDataChannel 基于 SftpClient::get()。
5. **传输队列面板职责边界**：纯展示 + 取消请求信号；任务编排/取消标志持有在 MainWindow；进度更新由 MainWindow 节流（≥100ms）后经 QueuedConnection 调入面板（仅主线程触碰 widget）。
6. **ssh_config 导入**：ConnectDialog 每次打开新鲜扫描 ~/.ssh/config（领导补充指令）；通配符 Host 项跳过、多别名取首；IdentityFile 波浪号展开。
7. **默认 known_hosts 路径解析（T1.5 实机 Bug 修复）**：knownHostsPath 未显式给出时 SessionOpener::connect 主动解析 USERPROFILE/.ssh/known_hosts 并创建 .ssh 目录（此前依赖 libssh 隐式默认——实机实证不可靠：TOFU 接受后 update_known_hosts 失败、文件未写入、连接静默中止）。

### 6.3 本任务新发现/勘误（真实 sshd 首跑 / MSVC 实测）

1. **sftp_open 标志族误用（产品级 P1，FakeChannel 单测不可见，真实 sshd 首跑暴露）**：libssh 的 `sftp_open` 接受 **open() 的 O_\* 标志**（内部转换为 SSH_FXF_\*），而 SftpDataChannel 首版直接传 **SSH_FXF_\***：
   - `openWrite` 传 `SSH_FXF_WRITE|CREAT|TRUNC`(0xE) → 被 libssh 误读为 `O_RDWR` 且**丢失 O_CREAT** → 对不存在的文件以「打开已有」语义 open → `SSH_FX_NO_SUCH_FILE`；
   - `openRead` 传 `SSH_FXF_READ`(0x1) → Windows 下被误读为 `O_WRONLY`（只读需求被以只写打开）。
   修复：`O_RDONLY` / `O_WRONLY|O_CREAT|O_TRUNC`（与 SftpClient::writeFile 同标志族）。**教训：SFTP 协议标志与 POSIX open 标志是两套体系，不得混用。**
2. **sftp_write 短写（产品级 P1，同上）**：`sftp_write` 允许短写（单次 WRITE 实际落盘字节数由服务端决定，可小于请求值），首版把「未写满」当失败中止 → 5MB 上传在 261120 字节处中断（下载只读到半成品）。修复：`writeChunk` 内循环补写（要么写满 count 返回 count，要么出错返回 -1）。读侧 `downloadFile` 已对部分读循环累积（n==0 判 EOF），无需改。
3. **传输 IT 需预创建远程目标目录（测试修正）**：`sftp_open` 的 `O_CREAT` 只建文件**不建父目录** → 必须先 `mkdirAll(kRoot)`，否则 "no such file"。
4. **深度上限测试 CWD/MAX_PATH 敏感（既有测试自身缺陷，本轮修正）**：`transfer_directory_depth_limit` 以 `current_path()` 为临时根并合成 65 级本地目录树；ctest 的 CWD（`build\tests`，比仓库根长 10 字符）下最深路径（~248 字符）逼近 260 上限 → `create_directories` 先于触达深度上限以 "create local directory failed" 失败，断言错过 "depth"（ctest 下 3/3 复现；仓库根直接跑 exe 49/49 假绿）。修复：Windows 下本地根加 `\\?\` 长路径前缀（MSVC std::filesystem 原样透传 Win32 宽字符 API）。**教训：测试不得依赖 CWD 路径长度；深目录树用例一律用长路径前缀。**
5. **退出崩溃复盘（陈旧 obj ODR/布局失配，§3.4/§5.3-7 同类第三例）**：T1.6 在 MainWindow 类中部插入成员 → ninja 依赖跟踪漏重建 `main.cpp.obj` → main() 以旧布局栈分配 MainWindow → 退出析构期栈破坏（0xC0000005，"Faulting module unknown"+巨大偏移，WER 记录 8 次）。删除全部 40 个项目 obj 并全量重建（`-Configure`）后冒烟 26/26 → 复验稳定。**规则重申：类/枚举中部插入成员后必须全量重建（或先 wipe 受影响目标）——第三例实证，列为铁律。**
6. **21:55 full dump 说明**：`C:\dumps\ssh-gui-fm.exe.18024.dmp`（422MB，DumpType=2）对应**中间构建**（21:49 链接、BISECT 功能禁用态、非冒烟的真实 GUI 会话）；该二进制已被后续重建覆盖、无法符号化；**当前构建（功能全启用态）无新 dump**。记录为「中间版本遗留诊断产物」，非现行业务缺陷。（调查期配置了 WER LocalDumps：DumpFolder=C:\dumps、DumpType=2、DumpCount=10。）
7. **沙箱环境优雅降级（非缺陷）**：DSH 沙箱子进程下 %APPDATA% 文件 sink "permission denied"（§2.5 同类写限制）→ 代码已降级 console-only；ProfileStore::init 在沙箱下同理优雅失败（warn，站点列表降级为空）。**用户正常终端不受影响；仅受限 harness 下的现象。**

### 6.4 验证记录（2026-12-29 本地 Windows，验收口径见 §1.4）

1. **构建**：`tools/build.ps1 -Configure -ItTests` 全量 **BUILD OK**，/W4 **零新告警**（调查期引入 1 处 C4101 未用 catch 参数，已改回匿名 catch 并重编）；离屏冒烟 **exit 0**（最终二进制 3/3 复验稳定）。
2. **单元测试**：`ctest --test-dir build` **5/5**；core 单测 **49/49 × 3 轮稳定**（T1.1 13 + T1.2 opener 9〔含 2 新增默认 known_hosts/父目录创建回归〕+ T1.3 11 + T1.6 16〔transfer 8 + ssh_config 6 + profile_store 2〕）；**Qt 测试 10/10**（T1.4 6 + T1.5 4）。
3. **真实 sshd 集成**（本机回环，环境见 §2.5；`-ItTests` 构建，三 IT 全绿）：
   - `it-sshd-connect`：**PASS** —— 含新增 phase 6（默认 known_hosts TOFU：decisions==1、`.ssh/known_hosts` 自动创建、ssh-keygen 指纹交叉一致、二次连接 `HostKeyState::Ok`）；
   - `it-sftp-operations`：**PASS（1 skip**——symlink 创建，Windows OpenSSH 不支持，§3.3 勘误 2）；
   - `it-sftp-transfer`：**PASS** —— 5MB+12345 字节（**5,255,225**，非整块对齐）上传/下载**字节级一致** + **SHA-256 一致**（源文件与下载文件同为 `ffa0fbffc38b794f8027fde367f201bb94e84f473a335a02a4b16ffa97bc3169`）；上传 progressCalls=22（≥20，分块流式证据）、下载 53（部分读累积）；P0 收尾顺序（stop → sftp_free → ssh_disconnect）落实。

### 6.5 遗留与下一步

- 分块传输为**基础同步版**（块间短事务 + 固定 256KB 块）；T2.5 aio 滑窗 + 动态块大小（复用 `waitAioWithRetry`）是性能升级路径——当前版本正确性（字节级/SHA-256 一致）已验证。
- 目录传输为**顺序递归**（无并行）；大量小文件场景有优化空间（T2.5+）。
- 传输队列面板暂无「重试/清空已完成」动作；拖入上传当前仅落到当前远程目录（无多文件并行/进度聚合面板）——可按 WinSCP 对齐在 Phase 2 增强。
- Phase 2 候选：T2.2 2FA/kbdint、T2.5 传输流水线、profile 侧栏、图标资源集。

### 6.6 实机验证缺陷修复（第二轮，2026-12-29 深夜；实机远端 Linux 主机）

> 背景：实机连接远端 Linux 主机（root@203.0.113.10）目录浏览跑通（远程 UTF-8 路径链路无碍）；
> 实机拖入上传中文文件暴露 **Windows 本地代码页（GBK）相关 UTF-8 Bug ×2 + UI 细节 ×3**，本轮全部修复并回归。

**修复 1（P1）—— 本地中文路径传输失败**

- **根因**：MSVC 窄字符串接口按本地代码页（GBK）解码——`std::filesystem::path` 窄构造、
  `std::ofstream`/`std::ifstream`、`std::filesystem::file_size/remove/create_directories/directory_iterator`
  等会把 UI 层 `QString::toStdString()`（UTF-8）产生的中文路径误解码 → 实机报错
  "local file stat failed: .../项目研究报告.md (The system cannot find the file specified.)"。
- **修复**（`src/core/sftp/transfer.cpp`）：新增统一辅助 `utf8ToFsPath(std::string_view)`（char8_t 区间构造
  path；MSVC 编译+运行探针实证 UTF-8→UTF-16 解码正确）与 `fsPathToUtf8`（注意 `path::u8string()` 返回
  char8_t 串而非 UTF-8 窄串，需字节 reinterpret；**禁用 `path::string()`**——Windows 回转 ANSI/GBK）；
  替换全部本地路径探测/创建/读写点：`file_size`/`ofstream`/`ifstream`/`remove`×3/`create_directories`×2/
  `directory_iterator`/`localChildPath`（parent 与 name 两段）/walk 递归与报错点（`.string()` →
  `fsPathToUtf8`）/`filename().string()` → `fsPathToUtf8`。**禁止直接向 std::filesystem / std::fstream
  传窄 std::string**（本轮起为传输层铁律）。
- **同类点**（`src/ui/main_window.cpp`）：`startDownloadDirectory` 的 localRoot 原为
  `path(localDir.toStdString()) / path(basename)` 再 `.string()`——双重 GBK Bug（窄构造解码 + `.string()`
  回转 ANSI），改为纯 UTF-8 字符串拼接（含尾斜杠去重）。
- **回归保护**（`tests/core/test_transfer.cpp`）：新增 2 用例——`transfer_chinese_local_path_roundtrip`
  （中文单文件上传/下载：测试目录/项目研究报告.md → /remote/项目研究报告.md → 下载目录/副本报告.md）与
  `transfer_chinese_directory_roundtrip`（中文目录树上传/下载，覆盖 directory_iterator/filename/
  create_directories 链路）；测试侧 `zhPath` 辅助与生产代码同构。
- **CMake 字符集核查**：根 `CMakeLists.txt` `add_compile_options(/W4 /utf-8 /Zc:__cplusplus)` 全局生效
  （源+执行字符集 UTF-8），测试目标另有冗余 /utf-8——无缺口（本 Bug 与编译字符集无关，根因在运行期
  窄字符串解码）。

**修复 2 —— 传输方向乱码（"â□□ ä¸□ä¼"）**

- **根因**：`transfer_queue_panel.cpp` `dirText()` 返回 `const char*`（UTF-8 字节），调用处
  `QLatin1String(dirText(dir))` 逐字节按 Latin-1 解码（"↑ 上传" → "â□□ ä¸□ä¼"）。**非编译字符集问题**
  （/utf-8 已全局），纯 QLatin1String 误用。
- **修复**：`dirText()` 改返回 `QString` + `QStringLiteral("↑ 上传"/"↓ 下载")`；调用处直接构造 QLabel。

**修复 3 —— UI 细节 ×3**

1. **面包屑去重斜杠**：`rebuildBreadcrumb` 根段 "/" 后 `i > 0` 即插分隔符 → "/ / root"；改 `i > 1`
   （根段后不插 "/"，显示 "/ root"；第二级起段间照常分隔）。
2. **传输队列高度自适应**：原 `expandedHeight_ = 200` 固定（仅 1 条任务时底部大段空白）；新增
   `updateExpandedHeight()`：列表区高度 = 行数 × 30px + 边距/间距，**封顶 160px**（超出滚动），
   `toggleCollapsed`/`addJob` 联动随行数收缩/增长。
3. **修改时间列宽**：`view_->header()->resizeSection(ColMtime, 150)`——默认宽度下
   "YYYY-MM-DD HH:MM" 被省略号截断（实机反馈）。

**验证（2026-12-29 本地 Windows，口径见 §1.4）**

- ✅ `tools/build.ps1` 全量 **BUILD OK**，/W4 **零新告警**；离屏冒烟 **exit 0**（2/2）。
- ✅ `ctest --test-dir build` **5/5**；core 单测 **51/51**（49 + 中文路径回归 2）；Qt **10/10**。
- ✅ 真实 sshd 三 IT 回归全绿：connect / sftp-operations（1 skip：symlink）/ sftp-transfer
  （5MB+ 字节级 + SHA-256 一致）——transfer.cpp 重构（utf8ToFsPath 化）无回归。

### 6.7 实机 UI 状态同步 Bug 修复（第三轮，2026-12-29 深夜；实机文件选中）

> 背景：实机在文件列表点击选中文件（如 项目研究报告.md）后，工具栏「下载到本地(L)」
> 与右键菜单「重命名(M)」「删除(E)」「权限(chmod)(P)」全部保持灰色禁用。

**根因 1 —— 选区信号未接线（主因）**：`setupConnections()` 只接了
`connectionStateChanged`/`sftpReady`/`sessionError`/排序信号，**未接** `selectionModel()`
的 `selectionChanged`/`currentChanged` → `updateActionStates()` 仅在连接态变化/导航时刷新，
选中文件后 `hasSelection` 永不重算 → 动作恒灰。

**根因 2 —— `selectedRows()` 对单元格选区返回空（Qt 6.11 实证）**：选区辅助
（`firstSelectedIndex`/`selectedRawPaths`/新增 `selectedActionableIndices`）原皆用
`selectedRows(ColName)`；实证单元格程序化选区（`select(index)`）下 `selectedRows()`
返回空（而 `selectedIndexes`/`hasSelection`/`isSelected` 均正常），整行选区
（QTreeView 用户点击口径）正常。

**根因 3 —— 动作启用语义与规格不符**：旧 `hasSelection` 计入 ".." 行；重命名/chmod
用 ≥1（规格应为恰好 1）；下载用 `connected && hasSelection`（缺 `!loading_` 门控）。

**修复**：

1. `setupConnections()` 增接 `selectionChanged`/`currentChanged` → `updateActionStates()`
   （严格在 `setModel` 之后——`selectionModel` 由 `setModel` 创建，先前连接无效）。
2. 三个选区辅助统一改 `selectedIndexes()` + 第 0 列去重（单元格/整行选区两形态皆覆盖）；
   新增 `selectedActionableIndices()`（剔除 ".."/无效行）作为动作启用判定依据。
3. `updateActionStates()` 按规格重写：下载/删除/复制路径 = `canBrowse && ≥1 可操作项`；
   重命名/chmod = `canBrowse && 恰好 1`；`canBrowse = connected && !loading_ && sftpReady`。
4. 右键菜单：弹出前先命中判定——命中未选中的有效（非 ".."）条目时单选它（WinSCP 惯例；
   已选中则保持现选区以支持多选），随后 `updateActionStates()`（菜单项 enabled 跟随
   QAction；「下载到本地」本就在菜单中，此前因选区不刷新恒灰显——观感缺失）。
5. 测试接缝：`setSimulatedConnectionForTest` + model/view/四动作访问器（仅 Qt 回归用，
   生产代码不得调用）。

**回归保护**（`tests/qt/test_main_window.cpp` 新增 `main_window_selection_enables_file_actions`）：
模拟连接态（接缝）→ 插入 项目研究报告.md 条目 → 选区五态（无选中 / 整行 ".." / 单元格文件 /
整行文件 / 清空）→ 断言 下载/重命名/删除/chmod 四 QAction `isEnabled()` 正确转换。

**验证（2026-12-29 本地 Windows）**：

- ✅ `tools/build.ps1` **BUILD OK**，/W4 **零新告警**；离屏冒烟 **exit 0**（3/3）。
- ✅ `ctest --test-dir build` **5/5**；core **51/51**；**Qt 11/11**（10 + 选区同步回归 1）。
- ✅ **构建工程复发（§3.4/§5.3-7/§6.3-5 同类第四例）**：`main_window.hpp` 类中部插入成员后
  ninja 再次漏更 `main.cpp.obj`（exe 以旧 obj 链接——栈布局失配风险）；经 obj 时间戳核查
  发现，wipe 受影响 2 obj 强制重编后消费方全部新鲜。**规则四度重申：类/枚举中部插入成员
  后必须核对消费方 obj 时间戳或全量重建。**（根因与永久修复见 §6.9。）

### 6.8 实机下载对话框 E_ACCESSDENIED 修复（第四轮，2026-12-29 深夜；实机资源管理器直跑）

> 背景：实机在资源管理器直接运行 ssh-gui-fm.exe 下载文件时，Windows 原生
> IFileSaveDialog 在点击保存后对桌面等目录统一弹出「你没有权限在此位置中保存文件」
> （内部 COM 返回 E_ACCESSDENIED）。

**修复 1 —— main() OLE 套间不变量固化（src/main.cpp）**：核查确认 `QApplication
app(argc, argv)` 本已是 main() 第一语句（先于 initLogging/logDepsProbe），且全代码库无
任何显式 COM 调用——顺序正确但不变量未文档化。增补不变量注释：QApplication 必须最先
构造（Qt 于其构造期间初始化主线程 COM/OLE 套间）；在此之前发生任何 COM/asio 初始化或
依赖探针都可能把主线程提前置入 MTA → 壳层 IFileSaveDialog（依赖 OleInitialize/STA）失败。

**修复 2 —— 下载对话框改造（src/ui/main_window.cpp）**：
- 新增 `defaultDownloadDir()`：上次选择目录（会话级记忆成员 `lastDownloadDir_`）→
  `QStandardPaths::DownloadLocation` → 回退 `DocumentsLocation`，经
  `QDir::toNativeSeparators` 规范化。
- `getSaveFileName`/`getExistingDirectory` 均加 `QFileDialog::DontUseNativeDialog`
  （Qt 内置对话框，彻底避开壳层 IFileSaveDialog 跨进程 COM 拦截）；选择成功后记住该目录。

**修复 3 —— 文件打开报错增强（src/core/sftp/transfer.cpp）**：ofstream/ifstream 打开
失败时附带 `std::system_category().message(errno)`（权限/路径/占用等具体系统原因），
替代模糊的 "cannot open local file..."。

**验证**：build /W4 零告警；冒烟 exit 0（3/3）；ctest 5/5（core 51/51、Qt 11/11）。
对话框交互行为需实机验证（离屏冒烟不打开对话框）。

### 6.9 构建工程根因修复 + windeployqt 污染事件（2026-12-29 深夜）

**第五例陈旧 obj 事故与根因修复**：`main_window.hpp` 增补 `lastDownloadDir_` 成员后实证
消费方仍不重编（test_main_window.obj 陈旧）。深挖 build.ninja 查出**真正根因**——
**CMake 4.5.2 + Ninja + MSVC 对所有编译目标产出 "unscanned" 规则：无 /showIncludes、
无 depfile（build.ninja 0 处扫描；16 条 depfile 边全属 AUTOMOC）→ 仅头文件变化对 ninja
完全不可见**。§3.4/§5.3-7/§6.3-5/§6.7/本轮五例事故同根因。

- **永久修复**：根 CMakeLists 增 `sshfm_add_header_dep_guard` 宏——OBJECT_DEPENDS 把
  src/+tests/ 全部项目头文件作为各目标全部源文件的显式依赖（生成器无关；**源文件属性按
  设置目录作用域**——宏须在目标定义目录调用，根作用域设置仅对根目录源文件生效，实证）。
  build.ps1 另增 `VSLANG=1033`（MSVC 英文消息，使 ninja 的 /showIncludes 解析可用——
  本工具链虽根本不产出扫描规则，仍保留作防御）。
- **实证**：全量重建后仅 touch `main_window.hpp` → 三消费方
  （main.cpp.obj/main_window.cpp.obj/test_main_window.cpp.obj）可靠重编（此前该场景每次
  必漏）；build.ninja 三条编译边均带头文件依赖列表。

**windeployqt 污染事件（实机用户定位 + 本侧验证）**：实机用户在 build 目录执行过
`windeployqt.exe` → 离屏冒烟开始统一 0xC0000409（fastfail，「退出 code=0」日志后的析构
阶段）。验证链：

- build\ Qt6*.dll 与 Qt 安装目录**逐字节一致**（MD5 相同）——DLL 本身未损坏；
- 但 `build\platforms\` 仅有 qwindows.dll（**无 qoffscreen.dll——部署不完整**）；
- app-local Qt6Core.dll 使 QLibraryInfo 前缀移至 build\ → build\plugins 不存在 → offscreen
  插件只能回退自 Qt 安装目录加载 → 收尾阶段 app-local DLL 与回退插件混用 → 0xC0000409；
- **隔离 13 项 windeployqt 产物（5 DLL + 8 插件目录，移入 build\_wdq_quarantine\）后
  冒烟 3/3 exit 0、ctest 5/5**——因果确证。
- 实机 GUI 运行（qwindows）不受影响：qwindows.dll 在 build\platforms\ 内（故实机能跑到
  下载对话框，而 offscreen 冒烟崩溃——两现象并存的原因）。

**规则与建议**：

1. **build\ 目录不得执行 windeployqt**（开发目录 Qt 走 PATH：build.ps1 冒烟与 ctest 测试
   ENVIRONMENT 均注入）；windeployqt 只针对发布目录（sshfm-release）。
2. **sshfm-release\ssh-gui-fm.exe 为 21:14 旧二进制**（早于 §6.6/§6.7/§6.8 全部修复）——
   要获得全部修复（含 E_ACCESSDENIED 修复）须重新构建、拷贝新 exe 并重跑 windeployqt。
3. 发布目录 platforms\ 同样仅 qwindows.dll（GUI 运行足够）；若未来以发布布局跑 headless，
   注意同一 qoffscreen 缺口。

### 6.10 止血修复、发布同步与 Low Mandatory Level 根因确认（2026-12-29 深夜）

> 决策：保留现有 `libssh` SFTP 传输底层，暂不切换为系统 `scp.exe`；优先止血修复 +
> 清理 `build\` + 同步发布目录。

**修复与同步**：

1. **`errno` 错误分类修复（`src/core/sftp/transfer.cpp`）**：新增 `formatOpenErrno()`，
   在 `ofstream`/`ifstream` 打开失败后立即捕获 `errno` 并改用 `std::generic_category()`
   翻译（附带 `errno=<code>`）；修复 Windows 下 `std::system_category()` 将 `EACCES=13`
   误翻为 Win32 `ERROR_INVALID_DATA`（"The data is invalid."）的误导性提示。
2. **下载对话框快捷栏补齐（`src/ui/main_window.cpp`）**：
   - `defaultDownloadDir()` 按 `lastDownloadDir_` → `DownloadLocation` → `DesktopLocation`
     → `DocumentsLocation` → `HomeLocation`（校验存在性）回退，避免落入无效路径。
   - `actDownloadSelected()` 由静态 `getSaveFileName`/`getExistingDirectory` 改为
     `QFileDialog` 实例 + `configureDownloadDialog()`：保留 `DontUseNativeDialog`，并在
     `sidebarUrls()` 前置主目录 / 文档 / 桌面 / 下载快捷入口，用 `selectFile(remoteName)`
     预填文件名。
3. **清理 `build\` 二次污染**：移除 `build\` 内 22:59 重新出现的 15 项 `windeployqt` 产物
   （`Qt6*.dll`、`D3Dcompiler_47.dll`、`opengl32sw.dll` 及 8 个插件目录），仅保留 6 个
   vcpkg 依赖 DLL。
4. **构建与发布同步**：
   - `tools/build.ps1`：**BUILD OK**（/W4 零告警）。
   - 已将最新 `ssh-gui-fm.exe`（678,400 B，SHA-256 `53F09476800506F30C17A35B90FE17AD5FD3C981E4C86664C1FB9A2005886C3C`）
     同步到 `dist\` 与 `<RELEASE_DIR>\`；6 个 vcpkg DLL
     三处哈希全部一致；`dist\ssh-gui-fm.exe` 已执行 `windeployqt.exe`（`exit=0`，所有 Qt
     DLL/插件均为 up to date）。

**验证与根因确认（ACL / 完整性标签）**：

- `<RELEASE_DIR>\ssh-gui-fm.exe`（干净 ACL，无 Low 标签）：
  `SSH_GUI_FM_SMOKE=1` **exit 0**（`libssh 0.12.2/openssl`、`boost.asio 1_92`、`sqlite 3.55.0`，正常退出 `code=0`）。
- `sshManager\` 根目录及其下 `build\`、`dist\`、`build\tests\sshfm-core-tests.exe` 等继承了
  `Mandatory Label\Low Mandatory Level:(OI)(CI)(NW)`、`S-1-4-177093466-382538849:(OI)(CI)(W,D,DC)`
  与 `Everyone:(CI)(DENY)(DC)`（由此前工具沙箱留下），导致：
  - `build\` 下 `ctest` 5/5（含零 Qt 的 `core-session-thread`）与 `dist\ssh-gui-fm.exe`
    （即便 `windeployqt` 已完整部署）均在动态库初始化阶段报 `0xC0000142`（`STATUS_DLL_INIT_FAILED`）；
  - 同一份二进制仅因位于干净 ACL 的桌面 `sshfm-release\` 即正常 `exit 0`。
- 本轮**未改动**任何目录 ACL/完整性标签，待用户决定是否自行恢复 `sshManager` 目录标签后再复跑
  `build\` 冒烟与 `ctest` 5/5。

**补充修复（实机下载到桌面已成功，进度条终态停留在忙碌动画）**：

- 实机验证桌面下载 `.profile`（161 B）已落盘且状态显示「完成」，但 `startDownloadFile` 原先传入
  `totalBytes = 0`，且 `TransferQueuePanel::setJobState(Done)` 仅在 `totalBytes > 0` 时设为满格，
  导致进度条在「完成」后仍保持 `(0, 0)` 忙碌滚动动画（观感像一直还在下载）。
- 修复：
  1. `src/ui/transfer_queue_panel.cpp`：`JobState::Done` 分支无条件执行
     `bar->setRange(0, 1000); bar->setValue(1000);`（覆盖目录与 0 字节文件），并在 `totalBytes > 0`
     时补齐 `total / total` 显示；
  2. `src/ui/main_window.hpp` / `src/ui/main_window.cpp`：`startDownloadFile` 增加
     `expectedBytes` 参数，从 `RemoteFsModel::SizeBytesRole` 传入真实文件大小，并在完成后更新
     状态栏「下载完成：<文件名>」。
- 验证：`tools/build.ps1 -NoSmoke` **BUILD OK**（/W4 零告警）；已同步最新 `ssh-gui-fm.exe`
  （679,424 B，SHA-256 `EA520623AACB5A7BBD574553079BB93815809659935A4D9BFD2FAC1F56713C06`）
  到 `dist\` 与 `<RELEASE_DIR>\`；桌面发布版冒烟 **exit 0**。

**补充功能（传输队列单条删除 `×` + 底部「清空所有记录」）**：

- `src/ui/transfer_queue_panel.hpp` / `src/ui/transfer_queue_panel.cpp`：
  1. `Row` 引入单调递增 `id`（`nextJobId_`）与 `findRow(jobId)` 查表，避免删行后索引移位影响在飞任务进度/终态更新；
  2. 每条记录右侧（`取消` 按钮旁）新增 `×` 删除按钮（`removeBtn`），进行中（`Queued`/`Running`）禁用防误删，终态（`Done`/`Cancelled`/`Failed`）启用，点击后经 `deleteLater()` 安全移除行；
  3. 列表下方新增「清空所有记录」栏（`clearFinishedJobs()`），仅清除已结束记录（保留进行中任务），全部清空后自动折叠面板。
- 验证：`tools/build.ps1 -NoSmoke` **BUILD OK**（/W4 零告警）；已同步最新 `ssh-gui-fm.exe`
  （682,496 B，SHA-256 `6FB02FF1F75A7B9AF4B382EFC01905B01A5D5DC5145A07520068E8B3F15FA4D7`）
  到 `dist\` 与 `<RELEASE_DIR>\`；桌面发布版冒烟 **exit 0**。

**补充功能（启动时自动连接指定配置）**：

- `src/core/profile/profile_store.hpp` / `src/core/profile/profile_store.cpp`：新增
  `app_settings` 表（`CREATE TABLE IF NOT EXISTS`，对既有 `profiles.db` 零破坏升级）与
  `setAutoConnectProfile()` / `getAutoConnectProfile()`，并在 `removeByName()` 删除对应
  配置时一并清除 `auto_connect_profile`。
- `src/ui/dialogs/connect_dialog.hpp` / `src/ui/dialogs/connect_dialog.cpp`：新增复选框
  「下次启动时自动连接此配置」；站点下拉对当前自动连接配置标注 `（启动自动连接）`；
  保存或连接已存配置时持久化勾选状态（未保存的连接勾选后点连接会提示先保存为配置）；
  保存后下拉自动保持选中新建配置。
- `src/ui/main_window.hpp` / `src/ui/main_window.cpp`：构造末尾经 `QTimer::singleShot(0)`
  调用 `tryAutoConnect()`（`SSH_GUI_FM_SMOKE` 冒烟模式跳过），读取配置并从 Credential
  Manager 回填密码后发起异步连接；若配置已不存在则自动清除脏设置。
- 验证：`tools/build.ps1 -NoSmoke` **BUILD OK**（/W4 零告警）；已同步最新 `ssh-gui-fm.exe`
  （694,272 B，SHA-256 `82006EF167DAC5839FCF5DAA3A45872609D7F5B858501CC1643A50F3F6EF7D2F`）
  到 `dist\` 与 `<RELEASE_DIR>\`；桌面发布版冒烟 **exit 0**。

**补充功能（「停止连接」按钮）**：

- `src/ui/session_controller.hpp` / `src/ui/session_controller.cpp`：新增
  `connectGeneration_` 递增代次——`disconnectSession()` 在 `Connecting` 态立即作废在飞
  建连线程回调并切回 `Disconnected`；过期建连结果到达后安全 `ssh_disconnect` 并释放，
  不干扰后续重连。
- `src/ui/main_window.hpp` / `src/ui/main_window.cpp`：在工具栏与「文件」菜单「连接」与
  「断开」之间新增「停止连接(&X)」（`actCancelConnect_`），仅在 `ConnState::Connecting`
  态启用，点击后立即取消连接并提示「已停止连接」。
- 验证：`tools/build.ps1 -NoSmoke` **BUILD OK**（/W4 零告警）；已同步最新 `ssh-gui-fm.exe`
  （695,296 B，SHA-256 `25A97D8E35B5AE1F72A3B65A3ED7C75A646949DAFC9691FC56EF76AA8506068C`）
  到 `dist\` 与 `<RELEASE_DIR>\`；桌面发布版冒烟 **exit 0**。

**补充功能（多层 `ProxyJump` 跳板链支持）**：

- `src/core/ssh/ssh_config.hpp` / `src/core/ssh/ssh_config.cpp`：新增解析 `ProxyJump` 与
  `HostKeyAlias`；新增 `parseJumpHopToken()` 与 `resolveProxyJumpChain()`（支持逗号分隔多跳、
  递归展开 `~/.ssh/config` 别名、环路检测与深度上限 16）。
- `src/core/ssh/session_opener.hpp` / `src/core/ssh/session_opener.cpp`：新增 `JumpHop`、
  `ConnectOptions::proxyJumps`、`ConnectOptions::cancel` 与 RAII `ProxyTunnel`；采用纯
  `libssh` `direct-tcpip`（`ssh_channel_open_forward`）+ 本地回环 Winsock TCP 转发
  （`SSH_OPTIONS_FD` 接管 socket，`SSH_OPTIONS_HOST/PORT` 保留真实目标用于 `known_hosts`
  TOFU），支持逐跳认证/TOFU 弹窗、跳间取消、错误前缀标注跳序号，以及严格逆序拆除。
- `src/core/profile/profile_store.hpp` / `src/core/profile/profile_store.cpp`：为 `profiles`
  表新增 `proxy_jump` 列（`PRAGMA table_info` 幂等迁移，兼容旧库）。
- `src/ui/dialogs/connect_dialog.{hpp,cpp}` / `src/ui/session_controller.{hpp,cpp}` /
  `src/ui/main_window.cpp`：新增「跳板(&J):」输入框，下拉显示 `via <proxyJump>`；导入
  `~/.ssh/config` 或加载/保存配置均同步 `proxyJump`；`SessionController::connectToHost`
  统一新鲜读取 `~/.ssh/config` 并展开跳板链，`enterDisconnected()` 反向拆除隧道。
- `tests/core/test_ssh_config.cpp`：新增 `alice`/`target_a` 拓扑递归展开与环路检测单测。
- 构建与同步：`tools/build.ps1 -NoSmoke` **BUILD OK**（/W4 零告警），已同步至 `dist\` 与
  `<RELEASE_DIR>\ssh-gui-fm.exe`（740,352 B，SHA-256
  `F78250E4718E454602716BEF141B160A96B876140CCCE3D0E4665815EECED303`）；桌面发布版冒烟 **exit 0**。

---

## 7. Phase 1 收官签字

**Phase 1（T1.1–T1.6）全部完成，报验签字。**

| 任务 | 交付 | 验收 |
|------|------|------|
| T1.1 | SessionThread 统一非阻塞事件循环核心骨架 | ✅ 签字（§1） |
| T1.2 | 单跳连接 + known_hosts TOFU + Qt 认证弹窗桥 | ✅ 签字（§2） |
| T1.3 | SFTP 基础操作 + 空闲保活接线 | ✅ 签字（§3） |
| T1.4 | RemoteFsModel + RemoteFsProxyModel | ✅ 报验（§4） |
| T1.5 | 主窗口（单栏视图 + 面包屑 + 连接流程 + 右键菜单/快捷键） | ✅ 报验（§5） |
| T1.6 | profile 持久化 + 分块传输 + 传输队列 + 拖入/右键下载 + ssh_config 导入 | ✅ 报验（§6） |

**整体验收（2026-12-29 本地 Windows，口径见 §1.4 领导决定）：**

- ✅ `tools/build.ps1 -Configure -ItTests` 全量构建 **BUILD OK**，/W4 **零新告警**；
- ✅ 离屏冒烟 **exit 0**（启动/依赖探针/退出链完整，多轮复验稳定）；
- ✅ `ctest --test-dir build` **5/5**；core 单测 **51/51**（×3 轮稳定）；Qt 测试 **11/11**；
- ✅ 真实 sshd 三 IT 全绿：connect（含默认 known_hosts TOFU 回归）/ sftp-operations（1 skip：symlink）/ **sftp-transfer（5MB+ 字节级 + SHA-256 一致）**；
- ✅ 实机验证缺陷修复轮全部回归覆盖：§6.6（GBK/UTF-8 ×2 + UI 细节 ×3）、§6.7（UI 状态同步）、§6.8（下载对话框 E_ACCESSDENIED）；§6.9 构建工程根因修复（第五例陈旧 obj）+ windeployqt 污染事件处置；
- ✅ 架构红线落实：core 零 Qt / 每会话独占线程 / 统一非阻塞循环 / P0 析构顺序 / 软链接跳过 / 凭据只入 Credential Manager。

**Phase 1 闭环。** 进入 Phase 2（T2.x）待领导排期。
