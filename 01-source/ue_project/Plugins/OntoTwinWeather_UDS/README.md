# OntoTwinWeather_UDS（4.7 NEW-17 天气适配插件）

本插件是 OntoTwin 平台 `IOntoTwinWeatherProvider` 接口的**独立可选适配插件**，用于接入 **Ultra Dynamic Sky / Ultra Dynamic Weather 9.x（UE 5.6）**，实现晴、阴、雾、雨、雪 5 种天气与小、中、大 3 档强度。

## 设计原则

- **平台插件零耦合**：`OntoTwinSync` 不依赖本插件，也不依赖任何第三方天气素材包。
- **单一光照合成管线（PRD 2.2）**：本插件不生成 `Ultra_Dynamic_Sky` / `Ultra_Dynamic_Weather` 整体蓝图，**不触碰关卡原有的太阳、天光、天空大气、雾与后期曝光**。本插件仅直接驱动 UDS 9.x 的 Niagara 雨雪粒子与体积云材质/参数集，并向 `UOntoTwinEnvironmentComponent` 返回光影修正系数（阳光/天光衰减与附加雾浓度），确保切回「晴 + 关卡原样」与原关卡完全一致。
- **不做积水、积雪、雷电、风、声音（PRD E1）**：雨滴地面水渍贴花、雪花粘附贴花、雷电、风场与天气音效均保持关闭。
- **全镜头跟随**：每帧在 `TG_PostUpdateWork` 同步 `PlayerCameraManager` 当前镜头位置与朝向至 Niagara 自定义镜头参数，覆盖默认镜头、上帝视角、F7 漫游人物与 F10 编辑镜头。
- **室内自动遮挡**：默认使用 `SimpleCollision`（Visibility 通道简单碰撞射线，`CeilingCheckHeight = 8000 cm`），有屋顶/天花板碰撞体的室内空间天然不下雨雪，无需美术为每个房间手工摆放遮挡体积；同时兼容 Windows DX12 与 Linux Vulkan SM5。

## 启用规则（重要）

1. **只在已放入 Ultra Dynamic Sky 9.x 素材包的 UE 工程中启用本插件**：
   - 将 UDS 9.x（UE 5.6）素材包的 `UltraDynamicSky` 目录复制到目标 UE 工程的 `Content/UltraDynamicSky/` 下（确保包含 `Particles/Rain.uasset`、`Particles/Snow.uasset` 等文件）。
   - 将本插件目录复制到目标工程的 `Plugins/OntoTwinWeather_UDS/`，并在 `.uproject` 或编辑器「插件」面板中勾选启用 `OntoTwinWeather_UDS`（默认 `EnabledByDefault: false`，不会误启用）。
2. **未放入 UDS 素材包的工程请勿启用本插件**：
   - 即使误启用，本插件在启动与运行时也会通过资源存在性检查安全降级（`IsAvailable()` 返回 `false`，网页和 Tab 面板天气仍显示灰色「本工程未安装天气插件」，不会崩溃或阻断启动）。
3. **打包清单**：
   - 编辑器打包（Cook）阶段，本插件通过 `GetModifyCookDelegate` 自动登记运行时按路径加载的 UDS 9.x 雨雪 Niagara、粒子参数集、体积云材质及 3D 云贴图，无需额外手动配置打包目录，也不会把未使用的 UDS 演示地图/音效/星球资产打入成品包。

## 工程设置（Project Settings > Plugins > OntoTwin 天气 (UDS)）

可在 UE 工程设置中按项目调整（保存在 `Config/DefaultGame.ini`）：

- **UDS 素材根目录**：默认 `/Game/UltraDynamicSky`。
- **禁用天气的地图**：列出不允许开启天气的地图（例如完全封闭的展厅），进入这些地图时自动回报 `weather_available=false`。
- **启用 UDS 体积云**：默认开启；若关卡本身已放置体积云组件，本插件自动跳过创建重复体积云，避免引擎冲突。
- **粒子碰撞模式**：默认 `SimpleCollision`（简单碰撞射线，推荐）；可选 `DistanceFieldCollision`（GPU 全局距离场）或 `NoCollision`。
- **挑高遮挡检测高度**：默认 `8000 cm`（80 米），适配高挑厂房。
