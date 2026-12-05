# 游戏层开发文档

本文面向维护游戏注入、剧情提取和翻译回写的开发者。启动解析与资源链章节于 2026-12-05 按本次实现更新；历史设备结果在各自段落单列。HET 服务、任务调度和持久化见 [HET 层开发文档](het-layer-development.md)。

领域术语与行为契约见 [CONTEXT.md](CONTEXT.md)。本文提供代码导航和对象访问说明，不替代它们。

## 1. 进程边界与代码入口

游戏层包含注入游戏进程的 Java 和 Native；HET 层是运行翻译服务、管理任务与持久状态的应用进程。Java 不等于 HET，Native 也不承担提供商调用。

| 内容 | 当前入口 | 职责 |
| --- | --- | --- |
| 游戏 Java 启动 | [MainHook.java](../app/src/main/java/com/quarty/housamoembedtrans/MainHook.java) | `Application.attach`、配置读取、Native 初始化、游戏端口、JNI 转发 |
| 服务连接 | [TranslationServiceClient.java](../app/src/main/java/com/quarty/housamoembedtrans/bridge/TranslationServiceClient.java) | Binder 连接、请求提交、结果接收、终态租约与 ACK |
| 跨进程接口 | [AIDL 目录](../app/src/main/aidl/com/quarty/housamoembedtrans/translation/) | `ITranslationService`、`ITranslationCallback`、`IGameScenePort`、`IGameObbPort`、`IGameChoicePort`、`IStoryPositionListener` |
| Native 初始化与配置 | [init.cpp](../app/src/main/jni/init.cpp)、[init_config.cpp](../app/src/main/jni/init_config.cpp) | JNI、用户设置与最终启动结果 |
| 结构与接口声明 | [housamo.hpp](../app/src/main/jni/housamo.hpp) | 用户设置、`OrderKey`、Scene 和 Quest 回写结构 |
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

LAH 分支的应用包名为 `com.quarty.liveaheroembedtrans`，目标游戏为 `jp.co.lifewonders.liveahero`。Java 命名空间与业务 JNI 类名沿用 HET，bootstrap 使用该命名空间下的 `RootEntry`。公共接入实现同步自 HET `1fb7786`。LAH 4.17.2 已在 MuMu 完成剧情捕获、固定测试文本回写、恢复与选项回退；本轮新增原文切换尚未进行设备验收，LSP 与 ARM64 真机也未验收。

LSP 由 `XposedEntry` 在目标应用 `Application.attach` 后交接 `MainHook`，注册进程寿命的在线信号接收器，首次 Activity resume 返回后执行一次 `initializeTarget`。沿既有顺序读取启动配置、绑定 HET、初始化 ShadowHook 并调用 `nativeStart`。HET 每次从后台进入前台时自行启动服务；服务成功接受 START 后向游戏包发送不含配置的在线信号。先开 HET 时，游戏仍走首次尝试，不需要等信号。

`UserSettings.InjectionMode` 选择 `lsp` / `root`，旧配置缺失时补为 `lsp`。入口位于主页状态卡片下方，点选后在配置锁内读取最新配置并仅修改该字段；保存失败恢复原选择。设置页不再提供此选项。HET 保存或导入配置时校验取值。游戏首次成功读取设置时选定本进程的入口，Provider 通信失败时等待恢复。`GameEntry` 在游戏进程内记录首选入口和共同运行时的 Class 身份。已有运行时取得初始化权时，两条线路共用该实例。后续在线信号仍由它处理，主页按实际端口显示连接状态。玩家切换设置后可以继续使用已连接的游戏。

选择 Root 时，`TranslationService` 持有的 `RootLauncher` 先独立检查 HET 能否取得 Root 权限。检查只读取有效 UID，游戏和挂载组件都可以缺席。通过后才查询游戏和组件。授权检查结果只在本次服务、当次 Root 模式下复用。挂载失败后的重试沿用已有的检查结果。Root 管理器仍决定每次特权命令能否执行。HET 进入前台的 START 允许一次失败重试，其他 START 只更新设置。配置保存或恢复默认后通知当前服务。主页按实际游戏端口显示连接状态，不单独展示 Root 接入过程；游戏由用户正常启动。

helper 随服务等待目标主进程，以 PID 和 `/proc/<pid>/stat` 的启动时刻识别进程实例；游戏退出后等待新进程。挂载前检查实际 ELF 架构，只在挂载期间持有 ptrace，完成后恢复寄存器并解除附着。helper 启动后的就绪握手使用 `GO <模式切换的开机后毫秒数>`，切换前已启动的游戏等待重启；延迟授权期间已重启的游戏可以接入。游戏内的 `GameEntry` 继续固定已取得的线路和运行时所有权。

HET 前台进入时通过控制管道发送 `RETRY`，仅允许重试尚未进入加载阶段的附着、寄存器或架构失败；加载、引导和解除附着失败要求重启游戏。没有游戏是正常等待状态。控制管道保持打开，服务结束或 HET 进程退出使管道 EOF，helper 完成当前附着的收尾后退出；不设置 EXITKILL。Java 使用单个串行 worker 等待旧 helper 退出，再启动新服务实例的 helper，避免生命周期交接时重叠。

服务重新启动时，helper 先读取游戏中已加载 bootstrap 的状态；已有引导只等待结果，不再次加载或调用 JNI_OnLoad。业务重连仍由原在线信号与游戏端口完成。第三方核心由 CMake FetchContent 查询上游 main 并下载源码归档，缓存不含嵌套 Git 仓库。

模拟器首次加载 bootstrap 时，helper 在保存寄存器后通过 NativeBridge 建立 `het-bootstrap` 隔离命名空间，仅允许 HET 当前安装库目录，并从桥的 `default` 命名空间共享 bootstrap 的 `libc.so`、`libdl.so`、`libm.so`、`liblog.so` 依赖。`root/patches/andkitty-nativebridge-namespace.patch` 为上游配置增加目标进程 namespace 参数；helper 创建后将其交给 injector，避免上游再次选择默认 namespace。临时字符串映射在返回前释放，命名空间由游戏进程持有至退出；重连命中已加载的 bootstrap 时不再创建。创建或关联失败单独报告加载环境错误，当前进程不自动重试。补丁只作用于构建缓存，重复配置检查已应用状态；上游更新导致补丁不匹配时构建直接报错。

helper 装入独立 bootstrap 并交接 JavaVM 和实际安装资源位置。bootstrap 的 JNI_OnLoad 只启动引导线程，立即返回；helper 恢复游戏主线程后，引导线程取得 Application、建立 HET 的 PathClassLoader 及 Native 库搜索路径，再经 `RootEntry` 进入游戏主线程。Root 不等待已经发生过的首次 resume。MainHook、native 方法和业务 JNI 的类身份保持原样，Root 路径不装入 Xposed 兼容实现。

helper / bootstrap 随 APK 分发，Native 库使用提取式打包，helper 以可执行的 `libhet_injector.so` 条目安装到 Native 库目录；它是 su 执行的 PIE 文件，不由 System.loadLibrary 加载。helper 所需 C++20 / exceptions 与现有 C++17 业务库分开。游戏输出基目录、Provider / Binder 的游戏 UID、业务 AIDL 以及 Scene / 任务语义不因入口而改变。

`-PhetVariant=arm64-v8a` 构建 ARM64 helper 与 ShadowHook 2.0.0；`-PhetVariant=x86-houdini` 构建 x86_64 helper 与 ShadowHook 1.0.10。两包的 bootstrap 和业务库均为 ARM64，APK 仍使用 ARM64 库目录承载独立 helper，避免改变 ART 的业务库选择。模拟器 helper 由独立 CMake 子构建生成，经 NativeBridge 装入 ARM64 bootstrap；出现已加载的 ARM64 `libil2cpp.so` 前不附着，继续监听游戏和服务控制管道。RootLauncher 在授权后读取 `/proc/self/exe` 的 ELF 架构，包型不符时提示安装对应版本；helper 仍核对目标游戏的实际架构。Root 与 LSP 共用 MainHook 的 ShadowHook 12 / Houdini 版本提示。

ARM64 helper 在远程调用前保存 GPR、FP/SIMD 和内核提供的完整普通 SVE regset，并在解除附着前恢复。当前处于 Streaming SVE / 活跃 ZA 的线程不进入远程调用，返回寄存器状态不支持；这条入口使用普通 AArch64 调用约定。寄存器访问与布局依据 [Linux SVE](https://docs.kernel.org/arch/arm64/sve.html) 和 [SME](https://docs.kernel.org/arch/arm64/sme.html) 的 ptrace 契约。x86_64 helper 保存 GPR 和完整 XSAVE regset；CPU / 系统未启用 XSAVE 时保存 FP/SSE regset。两者均在解除附着前恢复寄存器。helper 忽略 SIGPIPE，HET 的输出管道关闭后仍完成收尾。游戏文件日志只在取得共同运行时所有权后初始化，未选中的入口撤销在线监听。

游戏不调用服务 START，绑定不使用 `BIND_AUTO_CREATE`。Provider 通信失败、绑定被拒绝或连接等待超时时，游戏显示打开 HET 的提示；不通过定时器、再次 resume 或任务提交发起连接重试。普通断连保留已有的被动绑定；绑定失效或返回空 Binder 时解除绑定。在线信号到达后，未开始 Native 初始化的游戏重新读取启动资源；已经开始初始化的游戏只恢复通信。前台服务成功接受 START 后发送在线信号，恢复已有配置读取或连接。

绑定回调、在线接收器和启动入口在游戏主线程串行处理。每次绑定持有独立的 `ServiceConnection`，旧回调不能操作新绑定；绑定进行中收到的信号合并保存一次，当前尝试失败或等待超时后可以消费它再尝试一次。没有新信号时，超时只提示，不重绑。启动资源仍沿用同步读取，主线程读取期间收到的广播排在其后处理；没有新增后台读取队列。

开始 ShadowHook 初始化前设置进程内闩锁，后续在线信号只恢复通信，不再次调用 `nativeStart`。主 Looper 先持有预备 Scene 端口；日志与 OBB 端口可先连接。收到 native 的最终成功结果后，主 Looper 才置就绪、清除启动错误并发布 Scene、译文与 choice 端口。失败时释放预备端口，沿既有启动失败通道保存原因并在重连时重报。普通断连保留 native 的 choice 历史；初始化失败后的新尝试需要重启游戏。

`init_config.cpp` 只读取用户设置。游戏包体相关的入口、字段、容器布局和枚举由进程内一次性构建的**运行时解析快照**提供，不持久化、不跨端回传，也不从离线资产或版本字符串取得。实现入口见 [runtime_startup.cpp](../app/src/main/jni/runtime/runtime_startup.cpp)、[runtime_snapshot.cpp](../app/src/main/jni/runtime/runtime_snapshot.cpp) 与 [runtime_abi.cpp](../app/src/main/jni/runtime/runtime_abi.cpp)。

初始化线程通过 `dl_iterate_phdr` 取得实际加载的唯一 `libil2cpp.so` 及其段边界，在引导 hook 覆盖指令前完成必要的 ABI 只读推导。随后仅安装导出的 `il2cpp_runtime_invoke` 观察器。原 `UnityEngine.UnitySynchronizationContext.ExecuteTasks()` 无 managed exception 返回后，沿既有 Unity pump 一次性解析全部方法、声明类、字段、闭合容器及 PageStatus。PageRec 开关只决定是否挂钩，相应必需方法仍参加完整校验。运行时快照发布后只读，所有消费者直接使用其中的绝对地址与布局。

页首存档调用点由 [save_page_caller_scanner.cpp](../app/src/main/jni/runtime/save_page_caller_scanner.cpp) 在可信 FDE 限定的 `CoStartPage.MoveNext` 内解析；控制流、辅助方法、SaveManager 接收者及虚表项共同确认唯一调用，保存精确的绝对返回地址。回退 hook 继续作精确返回地址相等比较，不使用时间窗口。未知指令或不能确认的候选使本次启动失败。

全部业务 hook 通过 [hook_batch.cpp](../app/src/main/jni/runtime/hook_batch.cpp) 统一安装，包括 ChoiceBack 和 Continuation。唯一业务门禁初始关闭，闭门回调只调用原函数；整批成功后才以 release/acquire 发布。任一解析或挂载失败，门禁保持关闭并逆序撤回已经安装的业务 hook；撤回失败继续处理其他项并报告。LSPosed 冷启动与 Root 晚接入共用此过程。架构取舍见 [ADR 0001](adr/0001-runtime-il2cpp-snapshot.md)。

| Hook / 入口 | 当前用途 |
| --- | --- |
| `AdvDataManager.FindScenarioData` | 先调用原函数，再用返回的 `AdvScenarioData*` 和传入的 `entry_label` 进入 `CatchScenario` |
| `PageTextChange` | 原函数返回后记录 `AdvPage*`，供当前页刷新使用 |
| `AdvUguiSelection.Init` | 原函数返回后登记当前选择按钮及其数据/文本组件 |
| `AdvUguiSelection.ClearAll` | 原函数执行前清空已登记按钮映射 |
| `InitBase` / `InitText` | 仅 `EnablePageRecDebug` 开启时安装，记录已初始化 label，供 PageRec 按 Scene 导出 |
| `UnityEngine.UI.Text.set_font` | 与整批 hook 同时安装；运行期继续查找已加载中文字体 |
| `AdvChapterData.AddScenario` | LAH 批量模式下，将本次选中的 `AdvImportBook` 中其他 sheet 交回原方法加入临时表，随后由原 `BootInitChapter` 统一初始化 |
| `il2cpp_runtime_invoke` | 原 ExecuteTasks 正常返回后执行一次启动事务，开门后继续消费原回写队列 |

`ShowSelection` 由续写路径共用。当前选项文字刷新直接更新已登记的显示对象，不重跑选项构建流程。

### 2.1 通知栏的剧情位置

通知栏的位置来自 [choice_back.cpp](../app/src/main/jni/runtime/choice_back.cpp) 持有的当前剧情。实际进入页面后，用该页的 label 查询所属 `AdvScenarioData.Name`，得到当前 Scene。查询调用 `FindScenarioData` 的原函数，绕过捕获 Hook；预加载、后台解析及其他 Scene 的翻译任务不会更新当前 Scene。

最近 choice 对应 tracker 栈顶。`SavePage` 生成页首快照候选；选项实际进入等待输入并成功入栈时，才发布该快照页面的 label 和 `PageNo`。普通对白页保留这一节点。回退成功并截断栈后发布目标节点；剧情结束、销毁或开始另一段剧情时，沿用 tracker 生命周期清空旧位置。页号使用游戏原有值，不另行编号。快照、历史和 managed 对象引用始终留在游戏进程。

Native 在 Unity 线程完成状态变更并复制字符串，经 `MainHook.reportStoryPosition` 投递到游戏 Android 主线程。`GameChoicePort` 在该线程串行处理新位置和订阅时的初始值，通过 `IStoryPositionListener` 一次发送 `scene`、`choiceLabel`、`choicePage`。发送端完成身份读取和校验；HET 接收端只检查订阅是否仍属于当前端口，然后替换整个显示值。空 Scene 表示剧情已退出，空 choice 与 `-1` 表示尚无记录；`null` 表示该身份尚未取得，通知显示等待或未知状态。

断连时 HET 清除该连接的位置，游戏端保留最新值和 tracker 历史；重连注册 choice 端口时重新订阅并立即补发最新值。旧端口回调不能覆盖新订阅。该通道不持久化位置、不轮询，也不改变服务启动和重连策略。

通知采用回退优先布局，折叠时保留回退和渲染暂停/恢复入口。渲染按钮与主页共用既有 `setCapturePaused` 接口和 `capture_paused` 设置。顶部显示 Scene，正文显示最近 choice；当前 Scene 尚无目标语言译文且已有运行中的翻译任务时，正文显示“正在翻译”，展开后仍显示最近 choice。任务需要用户处理时显示对应提示。剧情退出后 Scene 和 choice 一起清空，后台翻译继续沿既有任务流程运行。

### 2.2 回想入口与剧情控件

LAH 的 `ReadScenarioQuestLabel` 当前返回空值，`ProcessOpenStory` 返回不可用。Scene 格式仍保留可选 `quest_label`，但不会沿用 Housamo 的 `Master_Quest` 或 `SceneLoader` 打开剧情。Scene 详情已移除打开回想的按钮、回调和连接监听，用户直接使用 LAH 自带的回放入口；协议保留不可用返回。

`story_controls.cpp` 仅承接原文／译文按钮。原文切换在 Unity 线程调用 `SetQuestOriginalText`，复用已保存的原始行和译文快照，并刷新当前正文与选项；失败时尝试恢复此前显示模式。切换状态不改变磁盘 Scene。LAH 已移除模块 AUTO 按钮、速度设置及 JNI 参数，不再读取或写入游戏的自动播放状态，也不再查找 Housamo 的 `MessageWindow_theater`。原文／译文按钮保留普通窗口查找路径，LAH 窗口适配及切换验收另行处理。

按钮目前仍通过 HET 的 `MessageWindow` / `MessageWindow_theater` 路径寻找模板；LAH 的控件和 Echo 窗口适配尚未完成。这部分仅完成公共代码合并和编译，不作为已可用功能宣告。

## 3. 运行时布局与对象关系

### 3.1 如何读偏移

快照中的方法入口已经是当前进程的绝对地址；字段 offset 相对于所属对象，值类型字段使用核验后的去装箱偏移。数组下标、表列名、结构步长和函数地址分别解释。

```text
函数地址 = 运行时快照中的绝对入口
object + field -> 读取该字段中的指针，再进入目标对象
object + field => 直接读取该字段的值
```

字符串长度与字符地址通过 IL2CPP 导出读取；长度仍以 UTF-16 code unit 计，不是 UTF-8 字节数。数组长度同样来自导出，首元素位置与元素步长来自运行时核验。

```cpp
// 示意：对象生命周期与索引边界仍由当前调用路径保证。
const auto& layout = het::runtime::Snapshot().layout;
void* row = read_ptr(cmd, layout.adv_command.row_data);
const int column = FindStoryTextColumn(cmd);
if (column < 0) return;
void* strings = read_ptr(row, layout.string_grid_row.strings);
void* raw = read_ptr(strings, layout.il2cpp_array.first_element
    + column * layout.il2cpp_array.pointer_size);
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
| `Text` | 从当前行所属表即时查找 `Text` 列；官方译文按同一表头的语言名称查列 |
| `Character` | `CharacterInfo -> NameText` 取显示说话人，不从素材/立绘列猜名字 |
| `CharacterOff` | 清空当前说话人；空说话人表示旁白 |
| `Selection` | RowData 取选项文本，`JumpLabel` 关联后续 label |
| `Jump` | `JumpLabel` 取目标，当前表的 `Arg2` 取条件；缺 `Arg2` 表示无条件，表头不可读则失败 |

当前解析器也识别 `JumpRandom`、`JumpSubroutine` 类型并尝试读取跳转信息。这只是现有解析分支，不证明它能预测随机目标、恢复完整子程序调用图或访问当前 scenario 之外的指针集。

每条命令都按当前表查列，不跨命令复用列位；表头不可读或缺 `Text` 会放弃整次解析。说话人随页内命令顺序更新，不能只检查首条命令。`AdvCommandText.IndexPageData` 不是 `CommandList` 下标；调试 Hook 需要比较命令对象与 `self` 找到实际位置。

### 3.4 快照与归档证据

LAH 4.17.2（975）的 ARM64 归档用于静态对照；归档 Build ID 和偏移只标识证据，不是生产启动门禁。 当前方法、字段、枚举和容器值来自实际加载镜像，启动日志用于关联解析结果与目标包体；构建通过、归档对照和真实运行分别记录。

## 4. 从捕获到翻译请求

新 Scene 与翻译请求省略 `game_version`；带该字段的历史 Scene 原样读取、同步和导入，不为移除版本字段批量改写文件或语言待处理结构哈希。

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

解析先区分成功、官方译文跳过与失败，再提交回写目标集。每条非空 Text／Selection 来源只统计同一行的目标语言文本，所有页解析成功后汇总。来源条数大于零且全部有对应官译时才跳过；部分覆盖继续捕获，额外译文行不能补足缺译。`CatchScenario` 还维护当前进程的 `caught_scenarios` 捕获记录；磁盘状态分流不意味着完全没有内存去重。

官方译文的列号从当前命令的 `RowData -> grid -> rows[headerRow].strings` 即读即取：`en` 对应 `English`，`zh-tw` 对应 `ChineseTraditional`，`zh-cn` 对应 `ChineseSimplified`。不缓存表头或列号，也不保留额外的游戏对象指针；缺列或该行单元格为空时，不因官方译文排除 Scene。表头不可读取时走解析失败，不能将读取失败当作语言缺失。Text 与 Selection 均遵守此规则。PageRec 复用相同的即时列名读取，保持简中、繁中、日文的逐条回退顺序。

LAH 按 `AdvLabelInfo` 只加载指定话，单靠 `InitBase` / `InitText` 无法发现同一本中的其他话。批量模式额外 hook `AdvChapterData.AddScenario`，保留原入口信息，仅将 `SheetName` 依次替换为当前 `BookName` 对应资源中的其他 sheet，调用原方法完成去重、`InitLink` 和对象构建。之后仍由游戏的 `BootInitChapter` 注册和初始化，PageRec 沿原标签队列导出。启动时按名称解析 `AdvLabelInfo` 的四个字符串字段和布尔字段，核验大小、对齐及 ARM64 大聚合间接传参形态；hook 在首次原调用前复制值，并在后续调用期间保活字符串引用。975 归档中的 40 字节仅是对照值。范围限于本次选中的剧情资源，不同活动、章节或单独打包的尾声需分别进入。关闭批量模式时不安装此 hook。

PageRec 完成整份导出，同时按其本地化来源统计完整官译覆盖，包含续写还原的原始行。开启 PageRec 且未开启“仅解析诊断”时，只有完整覆盖才跳过翻译任务；部分覆盖沿正常任务链处理。这个标记仅在本次解析和提交间传递，不写入 Scene JSON，也不将官方正文伪装成 HET 已完成译文。此前已生成的任务不自动取消。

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
  -> 定位 page -> CommandList[cmd_index] -> 当前表的 Text 列 -> RowData.Strings[column]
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

离线运行时资源更新链已删除。应用前台 START 由 Application 持有的生命周期回调触发，主页直接显示 PackageManager 的游戏版本。ConfigStore 初始化清理旧 runtime.json、.new、.bak；离线诊断准备工具要求显式输入历史资源，不从已删除的资产取默认值。

OBB 走独立的 [GameObbPort.java](../app/src/main/java/com/quarty/housamoembedtrans/bridge/GameObbPort.java) 与 `IGameObbPort`。游戏端负责自己的 OBB 目录操作，HET 负责版本匹配和下载。首页游戏更新允许 HET 固定目标 Release，在旧游戏中预写目标 OBB，再走系统确认覆盖 APK；发送端核验目标资产、当前安装身份及同名资源兼容性，接收端协议不变。APK 更新成功后仍核验实际安装身份和 OBB 就绪状态，随后完成更新；旧游戏端口不跨安装复用。旧 RUNTIME 计划通过同样条件后清理持久化记录，LAH 的更新界面和安装回调入口继续禁用。OBB 资源就绪、Native Hook 安装成功、Scene 捕获成功要分别判断，不能以“服务已连接”证明游戏已完成加载。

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
2. 对照快照核对精确方法签名、对象字段类型、闭合容器与枚举；尤其不要把单字节布尔按 int 读取。
3. 若声明或指令形态改变，在运行时解析器及其直接消费者中更新对应契约，保留未知形态拒绝和全批门禁；不添加包体地址兜底。
4. 分别验证捕获、分支顺序、已译文复用、局部回写、当前 Text/Selection 刷新和重进剧情。
5. 将编译结果与设备运行记录分开保存。其他 ABI、进后台、场景重载后的对象生命周期需要各自证据。

## 9. 原 offset.md 的历史验证边界

原文记录了 `diag_scenario_bucket.js` 的 `quest_chara_moritaka01` 样本：44 个 label、234 页、190 个文本项；另有 Shino 的 alt/after label 样本。这些是历史样本计数，不是所有剧情的结构约束。

原文还记录 Housamo 5.19.0 的 Frida probe：一次写入 38 项（35 Text、3 Selection），当前页调用一次 `RemakeText`；已显示的三个选项需要额外更新 `AdvSelection.text` 和三个 `UI.Text.set_text`。这些记录支持区分源文本、正文缓存和选项显示缓存；本次整理未重跑探针，也未独立复核原始输出。

历史脚本使用 `AdvPage.LateUpdate` 消费待执行操作，当前生产实现使用 `UnitySynchronizationContext.ExecuteTasks`。历史探针中的预检、回读、回滚与跨版本 fixture 保护不应直接视为现有 QuestWriter 的全部行为。原文没有记录 restore 成功事件，不能把恢复流程列为已经运行验证。

原文提到的 `AdvPage +0x90 TextData`、`+0x98 CurrentCommand`、`+0xA8 CharacterInfo` 作为历史线索保留；它们不在当前快照的 AdvPage 字段集合中，未经目标版本核验不得据此新增生产读取。

整理本文时只做了文档与当前源码、配置的静态核对，没有执行构建、API 调用或设备测试。
