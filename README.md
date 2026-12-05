# Live A Hero Embed Trans

这是从 HousamoEmbedTrans 分出的 Android 剧情翻译模块，目标游戏为 Live A Hero。两个项目共享 Git 历史。翻译服务、Scene 格式和管理界面沿用 HET，角色词典、游戏术语和内置剧情预设从空白开始。

| 适配项 | 当前值 |
| --- | --- |
| 游戏 | `jp.co.lifewonders.liveahero`，4.17.2（975），arm64-v8a |
| 模块 | `com.quarty.liveaheroembedtrans` |
| 975 归档 Build ID（取证用） | `0d28b22d6b945fb52304c9ad82a8b1fc300de140` |

游戏与模块的在线更新入口继续停用；游戏接口由启动期运行时解析快照提供。LAH 使用游戏原生的自动播放和回放入口，模块不再提供 AUTO 或从 Scene 详情打开回想。

主页状态卡片下方可选择 LSP 或 Root。LSP 沿用 LSPosed；Root 由翻译服务请求 su 授权并等待用户启动 LAH。切换接入方式后，已经启动的游戏可能需要重启。

公共接入代码同步自 HET `1fb7786`，包含独立 Java 引导、服务管理、双版本打包和主页单选修复。后续同步了 `cc5db50` 的官译覆盖判断、`3c32fa2` 的原文／译文切换和 `167ea78` 的社区译文导入代码。Root 的 Java 类仍位于 `com.quarty.housamoembedtrans` 命名空间，与 APK 的应用包名分别配置。

### 本次架构升级

游戏接口改为启动时从当前加载的 IL2CPP 镜像解析，不再下载或导入运行时地址资源。接口、布局或调用点无法确认时，本次业务初始化会停止并显示原因。

升级应用后，请完全退出并重启仍在运行的游戏，加载新版模块；旧游戏进程使用的 runtime Provider 路由已移除。新捕获的 Scene 和翻译请求省略 `game_version`，已有带版本字段的 Scene 保持原样。新版 Scene 分享给未升级的旧应用手动重译时，旧版仍会触发原有版本必填校验。

此架构的构建、归档静态核对和真实设备验证分别记录，旧接入路线的设备结果不代表本次快照启动已验收。

## 本地开发

在 Windows 上按运行环境选择构建参数。

```powershell
.\gradlew.bat :app:assembleDebug -PhetVariant=arm64-v8a
.\gradlew.bat :app:assembleDebug -PhetVariant=x86-houdini
```

每次构建生成 `app/build/outputs/apk/debug/app-debug.apk`。两个版本都包含 ARM64 业务库和 bootstrap；ARM64 版携带 ARM64 helper 与 ShadowHook 2.0.0，x86-houdini 版携带 x86_64 helper 与 ShadowHook 1.0.10。CMake 配置时获取 AndKittyInjector、KittyMemoryEx 的 main，源码保存在构建缓存，网络可访问 GitHub 是配置依赖。

## 当前验证与待适配内容

以下 MuMu 记录属于切换运行时快照前的版本；本次快照、门禁和回滚已有编译与归档静态核对，真实启动及显示行为仍待验收。

MuMu 的 x86-houdini 包已在 LAH 4.17.2 的《白羽の矢》中完成捕获、固定文本回写、恢复原文和选项回退，共捕获 287 条正文与 39 个选项。本轮整包安装后，导入并同步覆盖全部 326 项的手写中文 Scene，实机核对了正文、选项、显式换行与 ruby；全程逐页检查按用户要求停止。第3话实机确认官译覆盖为 1/453，仍完整捕获 386 条正文和 67 个选项，并进入待翻译队列。原文切换、实际模型翻译、完整续写播放、LSP 路线及 ARM64 真机未在本轮验收。

普通捕获按正文和选项逐条统计目标语言官译覆盖，只有全部覆盖且来源非空时才跳过。零星官方提示不会再挡住整段剧情。PageRec 完整导出仍保留。

批量获取按 LAH 当前剧情合集展开：进入其中一话后，获取同一资源中的其他话；不同活动、章节或单独打包的尾声需分别进入。MuMu 已验证只进入《白羽の矢》即可捕获 `event_battleship_1` 至 `_8`，合计 2854 条正文和选项，导出、游戏侧与模块侧数量均与资源一致；第 3 话的 1/453 官译覆盖未阻止捕获。

原文／译文切换的按钮和回写代码保留，本轮不验收切换功能；按钮仍需按 LAH 窗口结构适配。模块的 AUTO 按钮、速度设置和自动播放状态控制已移除，不改变游戏原生 AUTO。Scene 详情的回想入口已移除，直接使用游戏内回放。

社区译文入口显示“暂未启用”，资源仓库地址留空，不读取 Housamo 的社区剧情。本地文件导入可继续使用。角色资料、游戏术语、内置预设和品牌图标保持空白或中性默认值。

## 同步上游

先 fetch 并检查提交涉及的路径，再挑选公共代码。`res:` 开头的提交通常是 Housamo 数据更新，但前缀不能代替文件检查：本轮 `chore(runtime)` 同样只更新了 Housamo 5.21.3 的运行时身份，因此没有导入。LAH 保留自己的包名、精确游戏方法契约、词典、预设和更新器状态；普通 merge 不会自动排除这些路径。

本轮同步截止于 HET `14e0c35`，其中公共功能已纳入上述提交；`fdecf86` 的 Housamo 资源与 `14e0c35` 的运行时数据均未导入。

本地 `lah` 分支以 HET 的 `067170a3` 为起点。后续维护者可以通过共同历史对比两边的修改，再合并上游改动或挑选单个提交。[HET 上游项目](https://github.com/Quartewe/HousamoEmbedTrans)
