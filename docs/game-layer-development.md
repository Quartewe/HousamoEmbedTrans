# 游戏层开发文档

本文面向维护游戏注入、剧情提取和翻译回写的开发者。整理日期为 2026-09-20，依据当前源码、`runtime.json` 及原有 `offset.md`。HET 服务、任务调度和持久化见 [HET 层开发文档](het-layer-development.md)。安装和使用流程不在本文范围内。

领域术语与行为契约见 [CONTEXT.md](CONTEXT.md)。本文提供代码导航和对象访问说明，不替代它们。

## 1. 进程边界与代码入口

游戏层包含注入游戏进程的 Java 和 Native；HET 层是运行翻译服务、管理任务与持久状态的应用进程。Java 不等于 HET，Native 也不承担提供商调用。

| 内容 | 当前入口 | 职责 |
| --- | --- | --- |
| 游戏 Java 启动 | [MainHook.java](../app/src/main/java/com/quarty/housamoembedtrans/MainHook.java) | `Application.attach`、配置读取、Native 初始化、游戏端口、JNI 转发 |
| 服务连接 | [TranslationServiceClient.java](../app/src/main/java/com/quarty/housamoembedtrans/bridge/TranslationServiceClient.java) | Binder 连接、请求提交、结果接收、终态租约与 ACK |
| 跨进程接口 | [AIDL 目录](../app/src/main/aidl/com/quarty/housamoembedtrans/translation/) | `ITranslationService`、`ITranslationCallback`、`IGameScenePort`、`IGameObbPort`、`IGameChoicePort`、`IStoryPositionListener` |
| Native 初始化与配置 | [init.cpp](../app/src/main/jni/init.cpp)、[init_config.cpp](../app/src/main/jni/init_config.cpp) | JNI、运行时配置、目标库初始化 |
| 结构与接口声明 | [housamo.hpp](../app/src/main/jni/housamo.hpp) | `RuntimeConfig`、`OrderKey`、Scene 和 Quest 回写结构 |
| Hook | [hook.cpp](../app/src/main/jni/runtime/hook.cpp) | 剧情捕获与当前显示对象观察 |
| 对象读取 | [ilcpp_reader.cpp](../app/src/main/jni/runtime/ilcpp_reader.cpp) | IL2CPP 指针、字符串等读取辅助函数 |
| 剧情解析 | [scenario_catcher.cpp](../app/src/main/jni/scene/scenario_catcher.cpp) | label 收集、页面命令解析、分支组织、回写目标登记 |
| Scene 构建 | [scene_builder.cpp](../app/src/main/jni/scene/scene_builder.cpp) | 从解析结果构建 Scene、补充翻译上下文 |
| 本地提交与派发 | [native_translation_pipeline.cpp](../app/src/main/jni/translation/pipeline/native_translation_pipeline.cpp) | 同一 Scene 派生磁盘 JSON 与请求，先保存再提交 |
| 请求跟踪 | [translation_dispatcher.cpp](../app/src/main/jni/translation/pipeline/translation_dispatcher.cpp) | 不可变请求、pending 请求及桥接派发 |
| 编解码与磁盘 | [codec](../app/src/main/jni/translation/codec/)、[scene_store.cpp](../app/src/main/jni/translation/store/scene_store.cpp) | Scene、请求、结果的不同格式及本地存储 |
| 结果 JNI 桥接 | [translation_callback_bridge.cpp](../app/src/main/jni/bridge/translation_callback_bridge.cpp) | 完整结果、失败与局部 patch 的 Native 入口 |
| 游戏内存回写 | [quest_writer.cpp](../app/src/main/jni/runtime/quest_writer.cpp) | 回写队列、Unity 线程消费、正文与 Selection 显示刷新 |
| 捕获门禁 | [scene_production_policy.cpp](../app/src/main/jni/scene/scene_production_policy.cpp) | Scene 生产租约和同步期间的捕获约束 |

## 2. 启动与 Hook

LSP 由 `XposedEntry` 在目标应用 `Application.attach` 后，以模块 APK 及其同目录的 `lib/arm64` 创建 `PathClassLoader`，使用系统 ClassLoader 作为父加载器，再交接该加载器中的 `MainHook`；Java 库加载及 ShadowHook 内部 `dlopen` 共用已解压库的搜索目录。随后注册进程寿命的在线信号接收器，首次 Activity resume 返回后执行一次 `initializeTarget`。沿既有顺序读取启动配置、绑定 HET、初始化 ShadowHook 并调用 `nativeStart`。HET 每次从后台进入前台时自行启动服务；服务成功接受 START 后向游戏包发送不含配置的在线信号。先开 HET 时，游戏仍走首次尝试，不需要等信号。

`UserSettings.InjectionMode` 选择 `lsp` / `root`，旧配置缺失时补为 `lsp`。入口位于主页状态卡片下方，点选后在配置锁内读取最新配置并仅修改该字段；保存失败恢复原选择。设置页不再提供此选项。HET 保存或导入配置时校验取值。游戏首次成功读取设置时选定本进程的入口，Provider 通信失败时等待恢复。`GameEntry` 在游戏进程内记录首选入口和共同运行时的 Class 身份。已有运行时取得初始化权时，两条线路共用该实例。后续在线信号仍由它处理，主页按实际端口显示连接状态。玩家切换设置后可以继续使用已连接的游戏。

选择 Root 时，`TranslationService` 持有的 `RootLauncher` 先独立检查 HET 能否取得 Root 权限。检查只读取有效 UID，游戏和挂载组件都可以缺席。通过后才查询游戏和组件。授权检查结果只在本次服务、当次 Root 模式下复用。挂载失败后的重试沿用已有的检查结果。Root 管理器仍决定每次特权命令能否执行。HET 进入前台的 START 允许一次失败重试，其他 START 只更新设置。配置保存或恢复默认后通知当前服务。主页按实际游戏端口显示连接状态，不单独展示 Root 接入过程；游戏由用户正常启动。

helper 随服务等待目标主进程，以 PID 和 `/proc/<pid>/stat` 的启动时刻识别进程实例；游戏退出后等待新进程。挂载前检查实际 ELF 架构，只在挂载期间持有 ptrace，完成后恢复寄存器并解除附着。helper 启动后的就绪握手使用 `GO <模式切换的开机后毫秒数>`，切换前已启动的游戏等待重启；延迟授权期间已重启的游戏可以接入。游戏内的 `GameEntry` 继续固定已取得的线路和运行时所有权。

HET 前台进入时通过控制管道发送 `RETRY`，仅允许重试尚未进入加载阶段的附着、寄存器或架构失败；加载、引导和解除附着失败要求重启游戏。没有游戏是正常等待状态。控制管道保持打开，服务结束或 HET 进程退出使管道 EOF，helper 完成当前附着的收尾后退出；不设置 EXITKILL。Java 使用单个串行 worker 等待旧 helper 退出，再启动新服务实例的 helper，避免生命周期交接时重叠。

服务重新启动时，helper 先读取游戏中已加载 bootstrap 的状态；已有引导只等待结果，不再次加载或调用 JNI_OnLoad。业务重连仍由原在线信号与游戏端口完成。第三方核心由 CMake FetchContent 查询上游 main 并下载源码归档，缓存不含嵌套 Git 仓库。

模拟器首次加载 bootstrap 时，helper 在保存寄存器后通过 NativeBridge 建立 `het-bootstrap` 隔离命名空间，仅允许 HET 当前安装库目录，并从桥的 `default` 命名空间共享 bootstrap 的 `libc.so`、`libdl.so`、`libm.so`、`liblog.so` 依赖。`root/patches/andkitty-nativebridge-namespace.patch` 为上游配置增加目标进程 namespace 参数；helper 创建后将其交给 injector，避免上游再次选择默认 namespace。临时字符串映射在返回前释放，命名空间由游戏进程持有至退出；重连命中已加载的 bootstrap 时不再创建。创建或关联失败单独报告加载环境错误，当前进程不自动重试。补丁只作用于构建缓存，重复配置检查已应用状态；上游更新导致补丁不匹配时构建直接报错。

helper 装入独立 bootstrap 并交接 JavaVM 和实际安装资源位置。bootstrap 的 JNI_OnLoad 只启动引导线程，立即返回；helper 恢复游戏主线程后，引导线程取得 Application、建立 HET 的 PathClassLoader 及 Native 库搜索路径，再经 `RootEntry` 进入游戏主线程。Root 不等待已经发生过的首次 resume。MainHook、Layout、native 方法和业务 JNI 身份保持原样，Root 路径不装入 Xposed 兼容实现。

helper / bootstrap 随 APK 分发，Native 库使用提取式打包，helper 以可执行的 `libhet_injector.so` 条目安装到 Native 库目录；它是 su 执行的 PIE 文件，不由 System.loadLibrary 加载。helper 所需 C++20 / exceptions 与现有 C++17 业务库分开。游戏输出基目录、Provider / Binder 的游戏 UID、业务 AIDL 以及 Scene / 任务语义不因入口而改变。

`-PhetVariant=arm64-v8a` 构建 ARM64 helper 与 ShadowHook 2.0.0；`-PhetVariant=x86-houdini` 构建 x86_64 helper 与 ShadowHook 1.0.10。两包的 bootstrap 和业务库均为 ARM64，APK 仍使用 ARM64 库目录承载独立 helper，避免改变 ART 的业务库选择。模拟器 helper 由独立 CMake 子构建生成，经 NativeBridge 装入 ARM64 bootstrap；出现已加载的 ARM64 `libil2cpp.so` 前不附着，继续监听游戏和服务控制管道。RootLauncher 在授权后读取 `/proc/self/exe` 的 ELF 架构，包型不符时提示安装对应版本；helper 仍核对目标游戏的实际架构。Root 与 LSP 共用 MainHook 的 ShadowHook 12 / Houdini 版本提示。

ARM64 helper 在远程调用前保存 GPR、FP/SIMD 和内核提供的完整普通 SVE regset，并在解除附着前恢复。当前处于 Streaming SVE / 活跃 ZA 的线程不进入远程调用，返回寄存器状态不支持；这条入口使用普通 AArch64 调用约定。寄存器访问与布局依据 [Linux SVE](https://docs.kernel.org/arch/arm64/sve.html) 和 [SME](https://docs.kernel.org/arch/arm64/sme.html) 的 ptrace 契约。x86_64 helper 保存 GPR 和完整 XSAVE regset；CPU / 系统未启用 XSAVE 时保存 FP/SSE regset。两者均在解除附着前恢复寄存器。helper 忽略 SIGPIPE，HET 的输出管道关闭后仍完成收尾。游戏文件日志只在取得共同运行时所有权后初始化，未选中的入口撤销在线监听。

游戏不调用服务 START，绑定不使用 `BIND_AUTO_CREATE`。Provider 通信失败、绑定被拒绝或连接等待超时时，游戏显示打开 HET 的提示；不通过定时器、再次 resume 或任务提交发起连接重试。普通断连保留已有的被动绑定；绑定失效或返回空 Binder 时解除绑定。在线信号到达后，未开始 Native 初始化的游戏重新读取启动资源；已经开始初始化的游戏只恢复通信。资源更新成功后，HET 通过正在运行的服务再次发送相同信号，供等待资源版本匹配的游戏继续。

绑定回调、在线接收器和启动入口在游戏主线程串行处理。每次绑定持有独立的 `ServiceConnection`，旧回调不能操作新绑定；绑定进行中收到的信号合并保存一次，当前尝试失败或等待超时后可以消费它再尝试一次。没有新信号时，超时只提示，不重绑。启动资源仍沿用同步读取，主线程读取期间收到的广播排在其后处理；没有新增后台读取队列。

开始 ShadowHook 初始化前设置进程内闩锁，后续信号不能再次调用 `nativeStart`；初始化本身失败需要重启游戏。Scene 适配器先准备，Native 策略及镜像目录就绪后再注册 Scene、翻译结果和 choice 端口。资源版本不匹配时只注册诊断端口，避免旧结果提前进入 JNI。普通断连不关闭整个客户端，也不清空 Native 持有的 choice 历史；连接恢复后只重新注册端口。连接服务、Native 初始化派发与 Unity Hook 安装成功仍是不同阶段。

`runtime.json` 提供目标游戏版本、函数 RVA 和对象布局。任何由游戏包体构建生成且被 HET 使用的地址、偏移或标识都应按实际目标库配置，即使版本号相同，重新构建后也要重新核验。用户配置提供功能开关。配置解析入口在 `init_config.cpp`，业务读取使用 `g_runtime_config`。

`RuntimeConfigs.ChoiceBack` 提供回退及播放位置跟踪所需的 arm64 GNU build ID、11 个 hook RVA、页首存档调用返回地址和四个实际使用的页状态值。HET 的 `ConfigStore` 在发布资源前校验该对象，游戏 Java 解析为 `ChoiceBackConfig` 后经 JNI 传入 native；初始化线程复制它，再安装 Unity 主线程 pump，进程运行期间不修改这份配置。`Install` 必须先匹配实际已加载库的 build ID，再使用该组地址安装 hook；不匹配时维持不可用状态。这里的身份匹配是目标二进制绑定，不是重复校验配置格式。

续写和回退共用上述 ELF 身份检查。续写从 `ChoiceBack.ContinuationRVA` 读取十个专用入口，并复用 `RVA_ShowSelection`。旧覆盖配置缺少续写块时，游戏仅从 Build ID 匹配的随包数据补齐该块，保留覆盖配置的其余参数。没有匹配数据时只停用续写，并记录原因。

旧 runtime 缺少 `ChoiceBack` 时沿现有无效覆盖配置流程回到随包资源，并由资源更新流程替换为匹配游戏的完整配置；不拼接旧版地址。已有字段不改名或移除。首次接入需要升级 HET；之后仅地址、库身份或状态值变化可以更新 runtime，已初始化的游戏需重启。函数签名、存档复制或加载时序变化仍需修改 native 实现。更新步骤见 [RVA 配置生成](../tools/rva/README.md)。

| Hook / 入口 | 当前用途 |
| --- | --- |
| `AdvDataManager.FindScenarioData` | 先调用原函数，再用返回的 `AdvScenarioData*` 和传入的 `entry_label` 进入 `CatchScenario` |
| `PageTextChange` | 原函数返回后记录 `AdvPage*`，供当前页刷新使用 |
| `AdvUguiSelection.Init` | 原函数返回后登记当前选择按钮及其数据/文本组件 |
| `AdvUguiSelection.ClearAll` | 原函数执行前清空已登记按钮映射 |
| `InitBase` / `InitText` | 仅 `EnablePageRecDebug` 开启时安装，记录已初始化 label，供 PageRec 按 Scene 导出 |
| `il2cpp_runtime_invoke` | QuestWriter 识别 `UnityEngine.UnitySynchronizationContext.ExecuteTasks` 返回时机并消费回写队列 |

`AddSelection`、`ShowSelection` 出现在配置中不代表当前 Hook 安装了它们。当前选项刷新也不靠重新调用这两个方法。

### 2.1 通知栏的剧情位置

通知栏的位置来自 [choice_back.cpp](../app/src/main/jni/runtime/choice_back.cpp) 持有的当前剧情。实际进入页面后，用该页的 label 查询所属 `AdvScenarioData.Name`，得到当前 Scene。查询调用 `FindScenarioData` 的原函数，绕过捕获 Hook；预加载、后台解析及其他 Scene 的翻译任务不会更新当前 Scene。

最近 choice 对应 tracker 栈顶。`SavePage` 生成页首快照候选；选项实际进入等待输入并成功入栈时，才发布该快照页面的 label 和 `PageNo`。普通对白页保留这一节点。回退成功并截断栈后发布目标节点；剧情结束、销毁或开始另一段剧情时，沿用 tracker 生命周期清空旧位置。页号使用游戏原有值，不另行编号。快照、历史和 managed 对象引用始终留在游戏进程。

Native 在 Unity 线程完成状态变更并复制字符串，经 `MainHook.reportStoryPosition` 投递到游戏 Android 主线程。`GameChoicePort` 在该线程串行处理新位置和订阅时的初始值，通过 `IStoryPositionListener` 一次发送 `scene`、`choiceLabel`、`choicePage`。发送端完成身份读取和校验；HET 接收端只检查订阅是否仍属于当前端口，然后替换整个显示值。空 Scene 表示剧情已退出，空 choice 与 `-1` 表示尚无记录；`null` 表示该身份尚未取得，通知显示等待或未知状态。

断连时 HET 清除该连接的位置，游戏端保留最新值和 tracker 历史；重连注册 choice 端口时重新订阅并立即补发最新值。旧端口回调不能覆盖新订阅。该通道不持久化位置、不轮询，也不改变服务启动和重连策略。

通知采用回退优先布局，折叠时保留回退和渲染暂停/恢复入口。渲染按钮与主页共用既有 `setCapturePaused` 接口和 `capture_paused` 设置。顶部显示 Scene，正文显示最近 choice；当前 Scene 尚无目标语言译文且已有运行中的翻译任务时，正文显示“正在翻译”，展开后仍显示最近 choice。任务需要用户处理时显示对应提示。剧情退出后 Scene 和 choice 一起清空，后台翻译继续沿既有任务流程运行。

### 2.2 从 Scene 详情打开回想

Scene 根节点可选保存 `quest_label`，紧接 `scene`，内容是完整的 `Master_Quest.label`。普通捕获与 PageRec 都调用 `ReadScenarioQuestLabel`：读取本表的正式 label 声明，表名空块则沿 `Next` 取声明；通过 `AdvScenarioData.DataGrid` 与已导入 chapter 中的 sheet 对象身份确认所属 chapter。战后表只关联主数据中具有战后位的基础入口。不能确定归属或入口有歧义时省略字段并记录原因，不用当前播放 Quest 替代预加载表的身份。

字段只进入本地 Scene，不进入翻译请求。重采集通过生产租约和暂停代次门禁补齐旧文件的缺省字段；补填与译文结果保存共用存储读改写锁，保留其他成员。已有不同值按既有 `overwrite_existing` 设置处理：关闭时保留旧值并记录差异，继续原有翻译和回写；开启时只替换入口元数据并记录。之后的两端差异沿完整文件同步和既有冲突策略处理。正文结构哈希排除 `quest_label`，完整文件同步仍比较它。

详情概览页底栏通过 `TranslationService.requestOpenStoryFromScene`，沿已有 `IGameChoicePort.requestOpenStory` 发送一个完整入口字符串，结果复用一次性回调。HET 校验发送字符串；游戏在 Unity `ExecuteTasks` 调度点查询当前主数据。候选先保留 `storyFlag & 3` 非零项，没有时使用其余精确匹配项；前后段位不一致返回入口无法确定，一致时按 questId 升序择一。

当前版本仅在已加载玩家数据的 Home 空闲阶段受理，包括其中的回忆列表。使用真实 Quest，停止 BGM、开启回想、重置战后标志后调用游戏 `SceneLoader.NextScene("Adv")`；选项、前后段和结束返回由游戏继续执行。HET 在递交后立即切回已连接的游戏，让 Unity 恢复处理。“已开始加载”只表示切场调用完成，不代表剧情首屏或资源下载完成。

打开与 choice 回退共用一个 native 请求槽。游戏端 `Completion.tryStart` 是执行边界：断连先清除 Java 待处理项，再按同一个 completion 取消尚在槽中的打开请求；Unity 未取得执行权时不改游戏状态。执行边界之后断连返回结果未知，不撤回已经开始的切场。重连不重投请求；新剧情通过现有生命周期建立 choice 历史并发布实际位置。版本门禁沿用 `choice_back` 的 arm64 库身份检查。

规格及验收记录位于 `.scratch/scene-quest-entry-field-20261026/`。构建通过与底栏实际播放验收分别记录。

## 3. RVA、字段偏移与对象关系

### 3.1 如何读偏移

函数 RVA 相对于加载后的 `libil2cpp.so` 基址；字段 offset 相对于某个对象。数组下标、列号、结构步长和函数地址属于不同概念。

```text
函数地址 = il2cpp_base + RVA
object + field -> 读取该字段中的指针，再进入目标对象
object + field => 直接读取该字段的值
```

`Il2CppString.Chars` 是对象内部 UTF-16 数据的起始地址，不再解引用指针；字符串 Length 是 UTF-16 code unit 数量，不是 UTF-8 字节数。

```cpp
// 示意：调用前仍需满足对象生命周期、索引及长度约束。
const auto& layout = g_runtime_config.layout;
void* row = read_ptr(cmd, layout.adv_command.row_data);
void* strings = read_ptr(row, layout.string_grid_row.strings);
void* raw = read_ptr(strings, layout.il2cpp_array.first_element
    + layout.text_columns.raw * layout.il2cpp_array.pointer_size);
std::string text = read_il2cpp_string(raw);
```

不能把 `row + strings字段 + 数组头 + 列偏移` 一次相加：`strings` 字段存的是另一个对象的指针。`List<T>` 的 `Items` 也指向数组对象；遍历数量取 `Size`，数组容量用于边界核对，不当作有效元素数量。

### 3.2 剧情对象图

```text
FindScenarioData(entry_label)
  -> AdvScenarioData
       Name -> Scene 名
       ScenarioLabels -> Dictionary<string, AdvScenarioLabelData>
         Entries -> entry 数组（按 DictionaryEntry.Size 取结构）
           Key -> label 名
           Value -> AdvScenarioLabelData
             Next -> 同 bucket 内的后续 label
             PageDataList -> List<AdvScenarioPageData>
               CommandList -> List<AdvCommand>
                 Type -> 命令类型字符串
                 RowData -> StringGridRow
                   RowIndex => 原始行号
                   Strings -> Il2CppString[]（原文、官方译文、条件等列）
               ScenarioLabelData -> 页面所属 label
               PageNo => label 内页号
       JumpDataList -> scenario 级跳转资料
```

`ScenarioLabels` 决定当前可访问的 bucket；字典枚举顺序不是叙事顺序。`Next` 用于组织同 bucket 内 label 的顺序，但本身不定义 bucket 边界。`afterBattle` 等命名也不是结束标记。

`AdvScenarioLabelData.CommandList` 是 label 的完整命令列表；当前逐页解析以 `PageDataList -> CommandList` 为主。`ScenarioLabelCommand`、`MessageWindowName`、`TextDataList` 可辅助定位，不应只因字段存在就作为新的捕获入口。

### 3.3 命令字段

| 命令 | 数据路径与用途 |
| --- | --- |
| `Text` | `RowData.Strings[TextColumns.Raw]` 取原文；官方译文从当前行所属表的表头按语言名称即时查找列号 |
| `Character` | `CharacterInfo -> NameText` 取显示说话人，不从素材/立绘列猜名字 |
| `CharacterOff` | 清空当前说话人；空说话人表示旁白 |
| `Selection` | RowData 取选项文本，`JumpLabel` 关联后续 label |
| `Jump` | `JumpLabel` 取目标，RowData 的 `ConditionColumn` 取条件；非空条件参与 If 结构 |

当前解析器也识别 `JumpRandom`、`JumpSubroutine` 类型并尝试读取跳转信息。这只是现有解析分支，不证明它能预测随机目标、恢复完整子程序调用图或访问当前 scenario 之外的指针集。

说话人随页内命令顺序更新，不能只检查首条命令。`AdvCommandText.IndexPageData` 不是 `CommandList` 下标；调试 Hook 需要比较命令对象与 `self` 找到实际位置。

### 3.4 当前配置快照

下表保留 `GameVersion=5.19.0` 时的配置快照；最新数值以 [runtime.json](../app/src/main/assets/runtime.json) 为准。[构建配置](../app/build.gradle.kts) 当前仅包含 `arm64-v8a`。这些表不是本次设备验证结果。`ChoiceBack.BuildId` 只绑定该组件使用的目标库，不能仅凭版本字符串确认其他 RVA 或 Layout 适用于另一个二进制或 ABI。

| RVA 配置项 | 值 |
| --- | --- |
| `RVA_FindScenarioData` | `0x2191D7C` |
| `RVA_InitBase` | `0x217E574` |
| `RVA_InitText` | `0x2187428` |
| `RVA_PageTextChange` | `0x21CB71C` |
| `RVA_AddSelection` | `0x21CE054` |
| `RVA_ShowSelection` | `0x21CE47C` |
| `RVA_RemakeText` | `0x21C85A4` |
| `RVA_UguiSelectionInit` | `0x21E703C` |
| `RVA_UguiSelectionClearAll` | `0x21E7484` |
| `RVA_UiTextSetText` | `0x47D1B60` |

除特别说明外，字段值均为对象内字节偏移。`TextColumns` 与 `ConditionColumn` 是列号；`PointerSize` 和 `DictionaryEntry.Size` 是步长。`AdvCommandCharacter.NameText` 相对于 CharacterInfo 对象。

| Layout 分组 | 字段和值 |
| --- | --- |
| `Il2CppString` | `Length=0x10`；`Chars=0x14` |
| `Il2CppArray` | `Length=0x18`；`FirstElement=0x20`；`PointerSize=8` |
| `Il2CppList` | `Items=0x10`；`Size=0x18` |
| `AdvPage` | `CurrentData=0x88`；`Engine=0xD0` |
| `AdvEngine` | `SelectionManager=0x48` |
| `AdvSelectionManager` | `Selections=0x28`；`IsShowing=0x38` |
| `AdvSelection` | `Text=0x18`；`RowData=0x58` |
| `AdvUguiSelection` | `Text=0x20`；`Data=0x28` |
| `AdvScenarioPageData` | `CommandList=0x10`；`TextDataList=0x18`；`ScenarioLabelData=0x20`；`PageNo=0x38`；`MessageWindowName=0x40` |
| `ScenarioLabelData` | `PageDataList=0x10`；`ScenarioLabel=0x18`；`Next=0x20`；`CommandList=0x28`；`ScenarioLabelCommand=0x30` |
| `AdvScenarioData` | `Name=0x10`；`JumpDataList=0x28`；`ScenarioLabels=0x30` |
| `Il2CppDictionary` | `Entries=0x18`；`Count=0x20` |
| `DictionaryEntry` | `HashCode=0x00`；`Key=0x08`；`Value=0x10`；`Size=0x18` |
| `AdvCommand` | `RowData=0x10`；`Type=0x20` |
| `StringGridRow` | `RowIndex=0x18`；`Strings=0x20` |
| `AdvCommandCharacter` | `CharacterInfo=0x38`；`NameText=0x18` |
| `AdvCommandSelection` | `JumpLabel=0x38` |
| `AdvCommandJump` | `JumpLabel=0x38`；`ExpressionParser=0x40`；`ConditionColumn=2` |
| `TextColumns` | 仅保留 `Raw=8`，用于原文提取和回写；官方语言列按当前表头名称即时查找 |

## 4. 从捕获到翻译请求

```text
FindScenarioData 返回
  -> 捕获暂停代次 / Scene 生产租约
  -> CatchScenario：收集 label、建立顺序、解析页面与分支
  -> ScenarioParseResult + QuestTargetSet
  -> 根据现有磁盘 Scene 状态分流
     complete  -> SubmitSceneToWriter（读取已有译文）
     pending   -> SubmitExistingScene（复用磁盘 Scene 构造请求）
     not_found -> scene_builder -> shared_ptr<const Scene>
                  -> NativeTranslationPipeline
                  -> 编码 Scene JSON 与 TranslationRequest
                  -> SceneStore 提交
                  -> TranslationDispatcher -> 游戏 Java -> HET
```

解析先区分成功、官方译文跳过与失败，再提交回写目标集。按现有规则，只要任意被解析文本命中目标语言官方译文，就跳过该剧情。`CatchScenario` 还维护当前进程的 `caught_scenarios` 捕获记录；磁盘状态分流不意味着完全没有内存去重。

官方译文的列号从当前命令的 `RowData -> grid -> rows[headerRow].strings` 即读即取：`en` 对应 `English`，`zh-tw` 对应 `ChineseTraditional`，`zh-cn` 对应 `ChineseSimplified`。不缓存表头或列号，也不保留额外的游戏对象指针；缺列或该行单元格为空时，不因官方译文排除 Scene。表头不可读取时走解析失败，不能将读取失败当作语言缺失。Text 与 Selection 均遵守此规则。PageRec 复用相同的即时列名读取，保持简中、繁中、日文的逐条回退顺序。

PageRec 解析时同时记录是否存在目标语言官方译文，但仍完成整份导出。开启 PageRec 且未开启“仅解析诊断”时，只要任一 Text 或 Selection 命中目标语言官方译文，就在正常 Scene 保存与任务入口前跳过；已有待翻译 Scene 也不补投。这个标记仅在本次解析和提交间传递，不写入 Scene JSON，也不将官方正文伪装成 HET 已完成译文。此前已生成的任务不自动取消。

普通捕获和 PageRec（含纯导出）共用 `CatchTextLabel`，将完整富文本标签保存为 `protect[].origin`，正文使用对应占位符。`UserSettings.EnableRubyTranslation` 默认关闭；开启后，`<ruby=…>`、`<ruby>` 与 `</ruby>` 原样留在正文，不写入 `protect`，其注释文本可交给模型翻译；Ruby 包裹的正文在两种模式下都正常翻译。`<em=・>`、`<size=…>`、`<param=…>` 等其他标签仍完整保护。配置在游戏启动时传入 Native，修改后需重启游戏，仅影响新捕获内容；已有 Scene、任务及译文不自动改写，旧任务重跑仍沿用原映射。

游戏 Java 从 `EnablePageRecDebug && !EnableParseOnlyDebug` 派生 native 的 `enable_page_rec_tasks`，启用现有 QuestWriter 及正文、选项显示观察 hook；它不再是独立的持久化设置。PageRec 在同一次解析中收集原有 `OrderKey` 到页面的候选目标，官方译文过滤及生产门禁放行后登记；仅解析时的纯导出不登记。目标无法唯一登记时仍保留完整导出，但不接纳该次任务或回写。解析产物和 API 数据结构不变，托管对象不进入 Scene worker；目标集仍由 QuestWriter 保存非拥有引用，实际使用沿用其游戏线程和生命周期约束。

每次捕获先刷新目标集，再判断任务去重。已有完整译文从正常 Scene 文件入队回写，不重复请求模型；新成功结果提交到游戏 Scene 后，也从该文件入队完整回写，不依赖内存 pending request 或流式 patch 是否到达。显示入队失败不撤销已保存结果或 ACK，之后重新进入剧情可再尝试。流式块复用原有路径；纯导出仍不启用任何画面回写。

### 顺序与分支

`OrderKey = {label_index, page_no, cmd_index, sub_index}` 是本地对象定位与顺序键。`page_no` 来自游戏页对象，局部解析用的 `page_index` 不能替代它；不同 label 的页号相同不等于 OrderKey 重复。当前方案不重新编号游戏页号。

相同跳转目标的多个选项放在一个 `ChoiceBranch.options` 中，共用正文。条件分支通过现有合流逻辑组织。展开时 `active` 阻止递归回到当前链中的 label，`root_visited` 避免同一根下重复展开已归属正文；后续路径保留跳转信息，不再复制正文。

这是一份供翻译使用的结构，不是游戏脚本解释器。不能承诺模拟任意条件、循环次数或随机执行结果。旧 `offset.md` 中 `id=scene:pageNo:ordinal:...` 和单选项 `following_text` 示例属于早期构想；当前格式以 `housamo.hpp` 与 `codec` 实现为准。

### 发布和暂停

解析结果的所有权保持在局部，Scene 构建完成后以 `shared_ptr<const Scene>` 发布；磁盘 JSON 和请求从同一份数据派生。`ProcessCaptured` 在本地提交成功后才派发；若文件已存在，重新从磁盘构造请求。仅解析调试模式在保存后停止派发。

捕获暂停代次贯穿 Hook、构建和提交，提交与暂停转换共享同步边界。`stop_catch` 是暂停语义，不是让 worker 永久退出的信号。修改这里时需同时检查排队任务、在途任务以及恢复路径。

任务页通过独立的 `setTaskProductionPaused` 控制新任务生成，设置保存为 `task_production_paused`，连接时重放。Native dispatcher 在 `capture_transition_mutex` 内切换该状态并执行最终 Java admission，使暂停与任务创建有明确先后顺序；暂停后尚未提交的请求留在原队列，已取出的请求在最终提交前重新检查，必要时放回原位，恢复后继续。此开关不清队列、不改变捕获暂停代次，也不停止已创建任务或译文回写。任务页的控制唤醒只重放该开关，避免再次触发原暂停逻辑；主页和通知栏继续调用原暂停接口，其实现保持不变。

运行期 Scene 导出使用 `BeginSyncDrain`：先拒绝新批次，等待已接纳的捕获和 Scene worker 排空，才建立完整 hold 并读取快照。PageRec 每轮持有生产租约，确保第一条任务触发同步后，其余候选仍可逐项进入同一条 Scene 队列；排队项各自持有租约直到落盘并生成、派发 request。队列暂时为空或 worker 已取走最后一项都不是提前同步的依据。已有冲突名单仍逐项生效；失败返回、暂停清队列会释放对应租约，断连重置会取消尚未生效的 hold，旧批次不能借新连接的策略继续放行。启动及显式强制 hold 仍立即生效。这一边界不等待 Binder 重试或模型完成。

## 5. HET 通信、保存与 ACK

大 JSON 经 `ParcelFileDescriptor` 传输；Binder 负责控制信息和文件描述符。`ITranslationCallback` 区分 `onQuestPatch`、`onSceneCompleted`、`onTranslationFailed`，三者不能混为一条显示完成链。

| 路径 | 主要行为 | 确认含义 |
| --- | --- | --- |
| 局部 patch | Java 接收后调用 `nativeApplyQuestPatch`，按 pending 请求的 `seq_to_order[seq - 1]` 转成有值所有权的回写块 | best-effort 游戏内存更新，不是可靠终态 ACK |
| 完整成功结果 | 默认先保存 HET Scene，再向在线游戏投递；游戏 `nativeApplySceneResult` 接受后通过终态租约 ACK | 游戏已保存结果，不代表当前屏幕刷新 |
| 翻译失败 | 走失败回调与对应终态确认 | 失败通知已处理，不是成功同步 |

`MainHook.handleSceneResult` 持有 `leaseToken` 和连接代次，Native 接受结果后才调用 `acknowledgeTerminal`，成功后再通知 Native 完成确认。不能用“已发送”推导“已显示”。

保存策略还包括已批准的 Scene 缺失回退：只有确认 HET 原始 Scene 及备份均不存在，才转由游戏保存；冲突、损坏、删除意图和 I/O 错误不能当作缺失。详细状态语义见 `CONTEXT.md` 的“Scene 保存回退”。游戏离线时保留结果等待连接，不因此重新请求模型。

Scene 同步门禁与运行期 API 调度不同：启动先完成规定门禁；运行中同步不应让已接纳请求的模型执行等待。同步成功也不代表 Unity 正在消费画面回写队列。

## 6. QuestWriter 与显示刷新

### 6.1 线程和生命周期

Binder/JNI 收到 patch 后只提交回写事件。当前生产实现通过 `il2cpp_runtime_invoke` 的方法元数据识别 `UnitySynchronizationContext.ExecuteTasks`，在原调用成功返回后每次最多消费一个块；不在游戏循环中等待网络。不要将 Android 主线程等同于 Unity 游戏线程。

`QuestTargetSet` 保存 scenario 和页面等候选对象引用，**不拥有或保活这些托管对象**。当前消费代码会检查 scenario 名并在写入时解析对应页面、命令和字符串槽位，但指针非空或大于阈值不能证明对象生命周期有效。互斥锁保护 C++ 容器，不自动保证其中的 Unity 对象存活。

进入后台时，服务仍可进行翻译；游戏 Unity 回调停止执行时，画面回写事件只能等待后续执行时机。后台翻译与后台持续刷新游戏画面是两项不同能力。

### 6.2 源文本与当前显示

```text
QuestWriteBlock（Scene、目标语言、OrderKey 与替换文本）
  -> 查 QuestTargetSet
  -> 定位 page -> CommandList[cmd_index] -> RowData.Strings[Raw]
  -> il2cpp_string_new 创建托管字符串
  -> GC write barrier 替换 raw 引用
  -> 如果影响当前 Text 页：RemakeText
  -> 如果影响当前已显示选项：更新 AdvSelection.Text 与 UI.Text
```

当前实现先收集该块的写入位置和新字符串，再执行 write barrier；不能据此把历史探针的“回读失败整块回滚”描述成当前生产保证。

修改正文 raw 会影响后续建页；当前正文缓存还需要通过 `RemakeText` 刷新。已显示选项有独立的对象链：

```text
AdvPage.Engine -> AdvEngine.SelectionManager
  -> IsShowing（单字节布尔）
  -> Selections: List<AdvSelection>
       RowData -> 与本块命中的 RowData 对应
       Text -> 托管选项文本

AdvUguiSelection.Data -> AdvSelection
AdvUguiSelection.Text -> UnityEngine.UI.Text
```

通过 `RowData` 匹配当前选项，更新 `AdvSelection.Text` 并调用已有 `UI.Text.set_text`。不要为刷新文字重跑 `Init`、`Show`、`AddSelection` 或重建按钮监听。`ClearAll` 清掉观察表；取出的裸指针快照不会因此获得保活。

raw 写入后若 Selection 刷新不完整，当前代码记录警告，不把它当作 raw 提交失败。诊断“已保存但没显示”时应分别检查磁盘结果、回写队列消费、当前页和按钮刷新。

## 7. 配套资源入口

游戏私有输出、HET 对应文件、PageRec 按 Scene 导出及游戏原生缓存的区别见 [HET 与游戏层文件结构](file-layout.md)。

运行时资源检查见 [RuntimeResourceUpdater.java](../app/src/main/java/com/quarty/housamoembedtrans/storage/config/RuntimeResourceUpdater.java)。HET 应用开启及手动点击资源版本时，读取主仓库 `runtime.json`，先要求远端 `GameVersion` 匹配已安装游戏，再在配置锁内比较当前本地与远端规范化 JSON 的 SHA-256；hash 不同或本地覆盖无效时原子更新。对象键递归排序，数组保持原序，格式空白不参与 hash。版本一致只是配置准入条件，不代替对新二进制的 RVA 验证。

OBB 走独立的 [GameObbPort.java](../app/src/main/java/com/quarty/housamoembedtrans/bridge/GameObbPort.java) 与 `IGameObbPort`。游戏端负责自己的 OBB 目录操作，HET 负责版本匹配和下载。首页游戏更新允许 HET 固定目标 Release，在旧游戏中预写目标 OBB，再走系统确认覆盖 APK；发送端核验目标资产、当前安装身份及同名资源兼容性，接收端协议不变。APK 更新成功后 HET 才提交匹配的 runtime，旧游戏端口不跨安装复用。OBB 资源就绪、Native Hook 安装成功、Scene 捕获成功要分别判断，不能以“服务已连接”证明游戏已完成加载。

## 8. 调试与版本维护

Native 日志 tag 为 `HousamoTrans`，游戏 Java 也使用对应前缀。Application attach 初始化日志后，Java 日志和 Native `LOGD/LOGI/LOGW/LOGE` 通过同一条 `logging.Log` 队列按日保存到游戏私有目录 `files/housamo_embed_trans/logs/`，并保留 logcat 输出。Native 通过 JNI 传递完整 UTF-8 文本，Scene 表头也进入文件。日志写入不依赖 HET 在线；HET 导出时通过独立的 `IGameLogPort` 获取最近 14 天的文件快照，不经过 Scene 同步或翻译队列。按 `scene`、`requestId` 和时间关联两进程记录。

| 观察目标 | 优先查找的日志或入口 |
| --- | --- |
| 是否注入并初始化 | `MainHook.initializeTarget`、ShadowHook 安装结果 |
| 是否捕获剧情 | `[FindScenarioData]`、`[ScenarioCatcher]`，关注 entry、Scene、解析状态和门禁原因 |
| 是否保存及派发 | `[NativeTranslationPipeline]` 的 commit / encode / dispatcher 日志 |
| Unity 是否消费 | `[QuestWriterMainThread] Unity ExecuteTasks observed` 与 `applying` |
| 是否实际改写 | `WriteQuestBlock succeeded`、`RemakeSelection` 警告，结合当前页信息 |
| 完整结果是否确认 | `Applied Scene result`、ACK/lease 失败日志；这不是画面证据 |

排查闪退还需同时保存 Android crash buffer、native tombstone 和时间点；只过滤模块 tag 会漏掉系统崩溃信息。提供商输出、HET 保存、游戏保存和画面刷新分别取证。

升级游戏版本时：

1. 记录版本名、版本码、ABI、实际 `libil2cpp.so` 哈希或 build ID，以及入口定位依据。
2. 核对函数签名、RVA 和对象字段类型；尤其不要把单字节布尔按 int 读取。
3. 在 `runtime.json` 更新配置；新增字段同时核对 Java 配置检查、Native 解析与使用方。
4. 分别验证捕获、分支顺序、已译文复用、局部回写、当前 Text/Selection 刷新和重进剧情。
5. 将编译结果与设备运行记录分开保存。其他 ABI、进后台、场景重载后的对象生命周期需要各自证据。

## 9. 原 offset.md 的历史验证边界

原文记录了 `diag_scenario_bucket.js` 的 `quest_chara_moritaka01` 样本：44 个 label、234 页、190 个文本项；另有 Shino 的 alt/after label 样本。这些是历史样本计数，不是所有剧情的结构约束。

原文还记录 Housamo 5.19.0 的 Frida probe：一次写入 38 项（35 Text、3 Selection），当前页调用一次 `RemakeText`；已显示的三个选项需要额外更新 `AdvSelection.text` 和三个 `UI.Text.set_text`。这些记录支持区分源文本、正文缓存和选项显示缓存；本次整理未重跑探针，也未独立复核原始输出。

历史脚本使用 `AdvPage.LateUpdate` 消费待执行操作，当前生产实现使用 `UnitySynchronizationContext.ExecuteTasks`。历史探针中的预检、回读、回滚与跨版本 fixture 保护不应直接视为现有 QuestWriter 的全部行为。原文没有记录 restore 成功事件，不能把恢复流程列为已经运行验证。

原文提到的 `AdvPage +0x90 TextData`、`+0x98 CurrentCommand`、`+0xA8 CharacterInfo` 作为历史线索保留；它们不在当前 `Layout.AdvPage` 配置中，未经目标版本核验不得据此新增生产读取。

整理本文时只做了文档与当前源码、配置的静态核对，没有执行构建、API 调用或设备测试。
