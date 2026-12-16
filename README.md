# FamilyCore

设备族库包含 GMB 云台族、DAQ 采集卡族和 Oth 手动设备族。11-14 及更早的历史条目见[归档](docs/archive/README-2026-11-19.md)。

## HTTP 实例

任务页按任务 ID 存取参数草稿。多台转台时需明确选择，草稿中的旧设备消失后清空失效选择并提示重选。采集卡页通过宿主注入的 `body.dataset.instanceId` 区分浏览器保存库和导出文件名，未注入时沿用型号名称。设备命令的目标由宿主路由决定。

## 功率谱

Windows HTTP 扩展采集卡复用 `DAQDevice::startTest` 的单卡协程。可选的 `TestFrameSink` 在主线程同步读取本次完成的具体 Collector 和下单时的保存目录，帧引用只在回调期间有效。此时目录由协程保留，桌面写盘入口收到空目录，HTTP 宿主据此只保存原谱 BIN。没有提供接收者时沿用原桌面保存行为。

板端的保存目录和开关由每张卡自己的 `DAQFamily` 持有，关闭保存保留目录。单卡和任务逐帧调用 `paramsForCollector` 写入 Collector 运行参数，设备签发后不再读取开关，重试保留原值。原桌面 QML 入口继续支持其启动时传入的目录。下文 JSON 保存规则用于桌面，板端由谱流服务保存原始双精度二进制谱。

`PowerSpectrum<Range, Frequency, Wind>` 继承 Algorithm 的双精度 `Grid2D<Range, Frequency>`。风速映射和频率轴在编译期校验长度，谱层沿用同一块网格存储。径向风和 CNR 计算、绘图及保存共用原谱的行列轴。需要逐点指定风速时，可直接用 Algorithm 的 `TableMapping<Generator>` 按频点下标取值或插值。

保存时，线性轴写起点和步长，其余轴按 `at(i)` 写出逐点坐标。可在编译期默认构造的独立 `Mapping<Count>` 派生轴也可以使用逐点保存。

`DAQCollector::makeSmoothedRowFit()` 供型号选择两段拟合。输入是去本底的功率谱，先沿距离轴做三门均值，再从同一份均值谱沿频率轴做 Hann 7 点和高斯 3 点平滑。Hann 谱用现有估计器起步粗拟合，高斯谱直接用粗拟合参数起步，粗拟合迭代上限由型号传入。返回对象按行给出拟合结果，并通过 `spectra` 按均值、Hann、高斯顺序交付同一批只读谱份额，供型号显示。`RadialWindCalculation::Calc()` 负责用最终参数计算径向风和 CNR。

## 设备族的共同继承链

三个族共用 `FamilyDevice<H, C, F>`，由它直接继承 `Device<H, C>` 和族接口 F，借出设备自身的 `DeviceBase&`。DAQDevice 和 GMBDevice 各自实现验型、下单和撤单。主动关闭时先摘运行槽，有单就把该 Collector 的停机命令交给 Handle 发送，向原单回报空结果，然后归还设备锁。

DAQDevice 在自己的预析构覆写中用 ObjectPolicy 的 `LifecycleLayer<T, Member, HandleBase>` 检查钩子，先取消单卡测试，再接续直接父层。GMBDevice 和 OthDevice 沿用 Device 的实现。各族具体官邸在自己的覆写处直接使用 `FinalLifecycleLayer`，同时指定 `HandleBase` 和 `DeviceBase`。

云台面板的 `issueGoTo` 接收本型号 `paramsFor` 校验得到的 Collector，用 `buildStart()` 生成定位命令；`issueStop` 使用具体型号的静态 `buildStop()`。二者都把命令表和空令牌交给 `Device::send`，返回实际发送结果。手动定位只发本次指令，不创建运行单或看门狗；手动停止不撤单。协程仍通过 `begin` 下单、等待到位；任务撤单与活动运行单关闭时使用同一型号的停机命令。

设备和族的引用只提供操作与观察，GMB、DAQ、Oth 族接口及其中间设备模板的析构为 protected。`TaskBase` 是临时例外：生命周期用例仍用 `std::unique_ptr<TaskBase>` 销毁挂起的任务；它的公开虚析构和复制、移动禁令在本类单独断言。收口条件见主程序待办「TaskBase 的公开析构」。

## Oth 手动设备族

镭晟激光器和 TCM232 温控器的串口、UDP 后端均继承 `OthDevice<HandleT>`。OthDevice 通过 `FamilyDevice<HandleT, OthCollector, OthFamily>` 接入公共 Device 的收包、验锁和关闭链。它们可通过 `OthFamily::deviceView()` 访问本机身份和设备锁。型号继续处理各自的手动命令和回报；关闭连接时先释放设备锁，激光器随后尝试关光。

`OthFamily` 与 GMB、DAQ 共用 `FamilyBase` 模板。`OthCollector` 是两个型号共用的具体 final 类型。它没有数据成员，`onFeed()` 为空操作，`settled()` 恒为 true，启停命令表为空，时限为 `NoWatchdogMs`。任务接口 `begin()` 总是返回 `false`，不会触发完成回调；`stop(lock)` 对手动设备为空操作。设备实例含有公共运行槽和看门狗；族拒单时运行槽保持为空，手动收包照常由型号的 onStream 处理。独立设备后端通过 `Lidar::OthFamily` 使用这些头文件，只依赖 DeviceCore。

## 型号预参与逐束实参

任务启动时向各官邸调用 `paramsFor`。采集卡校验累积时间，云台逐束校验目标、驻留和速度。它们返回实际型号 Collector 的原型份额。型号持有只读预参，同型号设备可共用。接单时 `begin()` 将族原型的只读共享指针转为本型号的只读共享指针，`start()` 统一拒收空份额。多卡按顺序下单，后项拒收会撤回前面已启动的采集。

协程在主线程逐束更新 `DAQCollector::runtime`（实测朝向、可选保存根、会话目录、同步位）。设备下单时用 `makeSelf()` 创建独立尝试，看门狗从当前尝试重建，所以后续修改原型只影响后续下单。CDL5、HFNL、LidarQ 在首个合规分包到达后才申请整帧缓冲，仿真卡验证整帧后解析。完成后以只读份额进入绘图、保存和任务回调。

## 2026-11-27 任务和单卡协程即时启动（用户定）

任务与单卡协程按值接收令牌，第一句检查经 promise 试锁确认的 `lock`，为空即返回。启动时从同一次选择构造持锁名单，云台在前，采集卡按选择顺序在后。promise 用此名单试锁、回滚和释锁。三个任务的协程业务直接接收 `GMBFamily&` 和按值传入的采集卡族引用列表。每束定位完成后，`acquireAt()` 把 Collector 的实测位形交给这台云台调用 `worldOf()`。任务和单卡测试在协程调用返回时检查 `done()`。同步结束就立即清槽，挂起等回报则保留。对本次启动的任务，`TaskBase::start()` 仅在返回时任务仍在运行才返回 true。启动入口不从同步结束推断设备占用或断开。

## 任务进度通知

三个任务和单卡测试都把锁和 `RunAwaiter<FamilyT>::Requests` 交给等待器。每项是 `SingleRequest<FamilyT>`，通过 `request.device` 借用设备，`request.begin(done, lock)` 将该项的原型交给设备。云台定位传一项。多卡任务持有各卡签发的可写原型，每束定位完成后填写实参，按选卡顺序生成本束的只读请求。单卡测试的保存设置在启动时已经确定，`startTest` 填好后把只读请求交给 `runTest`，各轮共用。设备下单时取得独立快照，等待器成功时返回 `Requests`。每项保留原设备引用和本轮完成帧，云台定位从首项的完成帧读取实测位形。

`TaskBase::runChanged(TaskRunState)` 按值交付当次状态。定位和采集在 `step()` 内直接提供阶段、当前束、总束数、已完成次数、设备范围和会话开始时间。QML 官邸保存最近收到的快照，运行按钮、罗盘和计划表共用它；首次通知前显示空闲。协程结束时仍排队刷新，回调执行时读取当前任务，因此立即重启后收到的是新一轮进度。同步接收槽需要发起启停时，应将操作排到当前调用返回之后。

## 2026-11-26：整组试锁后显式启动协程（用户定）

任务和单卡测试将协程装槽后立即调用 `DeviceCoro::start()`。整组试锁失败时，启动入口清槽并记录占用或未连接，业务体不会下发定位或采集请求。

## 2026-11-24：采集结果通知归官邸（用户定）

采集卡族约束收集器的族归属、进料和按参数构造。各型号自行定义通道元组及 Qt 结果信号。使用 AcqSaver 的收集器在保存入口额外提供只读的通道元组。

## 2026-11-23：安装标定失败日志改走 Device Handle 视图（用户定）

`GMBFamily::setMounting()` 的失败日志改为 `device().handle().logMessage()`，删除族层 `logMountingFailure()` 纯虚口和 `GMBDevice` 的同名覆写；`DeviceBase` 的 `HandleView` 由两个 `Device` 特化提供同对象视图并转发到具体 Handle 信号。

验证：DeviceCore CTest 6/6；FamilyCore CTest 16/16；SimCardDevice CTest 4/4；主程序 CTest 8/8；设备生命周期 8/8；simonly CTest 11/11。

## 2026-11-23：族基虚 device 与静态实现（用户定）

`FamilyBase` 重新提供纯虚 `device()`，`FamilyDevice` 以 `final` 覆写并直接返回 `*this`，不再做运行期交叉转换。`TaskBase`、三个任务、`SimCardDevice` 和 `GMBFamily::setMounting()` 恢复经 `device()` 访问 `DeviceBase` 机制面。

验证：DeviceCore CTest 6/6；FamilyCore CTest 16/16；SimCardDevice CTest 4/4；主程序 CTest 8/8；设备生命周期 8/8；simonly CTest 11/11。

## 2026-11-23：安装标定上移族基（用户定）

`GMBFamily` 直接持有 `WorldModel mounting_`，`mounting()` 按值返回，`setMounting()` 在族基完成验锁、写入和通知；`GMBDevice` 不再保存标定或覆写这两个接口。安装标定失败日志经族层 `logMountingFailure()` 转发到具体 Handle 的 `logMessage`，保持原失败提示行为。

验证：FamilyCore CTest 16/16；主程序 CTest 8/8、设备生命周期 8/8；simonly CTest 11/11。

## 2026-11-23：measured 按值返回（用户定）

`GMBCollector::measured()` 改为返回 `std::optional<PanTiltModel>` 值快照，删除 `const &` / `const &&` 重载，不再借用收集器内部观测槽。`TaskBase` 和 Collector 测试同步改为值语义；大数据共享仍使用现有 `shared_ptr`，不以小众引用限定接口替代。

验证：FamilyCore Release 构建通过，CTest 16/16；主程序 CTest 8/8、生命周期 8/8；simonly CTest 11/11。

## 2026-11-23：逐轴误差收回模型基类（用户定）

`GimbalModel::distance` 改为 `axisDistances`，返回 `std::array<double, N>`，只计算各轴圆周角差，不在基类内合并或判定容差。`GMBCollector` 直接消费逐轴误差并分别使用 `panTolerance_`、`tiltTolerance_`；测试与主程序探针同步迁移，需要统一标量阈值时由调用方自行取 `std::ranges::max`。

验证：FamilyCore Release 构建通过，CTest 16/16；主程序 CTest 8/8、生命周期 8/8；simonly CTest 11/11。

## 2026-11-23：FamilyBase 归入 DeviceCore（用户定）

`FamilyBase.h` 移至 DeviceCore，与 `DeviceCoro`、`RunAwaiter` 同属机制层。`AwaitableDevice` 结构约束已删除，`RunAwaiter` 直接要求 `FamilyLike`；FamilyCore 保留 GMB/DAQ 具体族、参数与算法，不再把族基接口伪装成无继承要求的结构能力。

验证：FamilyCore Release 构建通过，CTest 16/16；主程序设备生命周期 8/8。

## 2026-11-23：协程直接接收锁令牌（用户定）

`LockRequest` 和 `HeldLock` 已删除。`TaskBase::start` 与 `DAQDevice::startTest` 创建 `DeviceLock` 令牌并直接交给协程；`TaskBase::run`、`runTest` 及三个任务不再 `co_await HeldLock`，而是直接使用传入令牌。加锁、失败回滚和释放仍归 DeviceCore 的 `promise_type`。

验证：FamilyCore Release 构建通过，CTest 16/16；主程序设备生命周期 8/8。

## 2026-11-23：startTest 使用标准路径（用户定）

`DAQDevice::startTest` 的保存目录参数改为 `std::filesystem::path`，族层不再包含 `QUrl` 或 `QDir`。官邸的 Qt 槽继续接收 QML 的 `QUrl`，只在边界用 `QDir::filesystemPath()` 完成转换；空路径仍拒绝启动，保存路径与会话快照行为不变。

验证：FamilyCore Release 构建通过，CTest 16/16；主程序设备生命周期 8/8。

## 2026-11-23：风廓线消费归官邸（用户定）

`DAQDevice` 删除 `profileTypes`、`onConsume` 和族级四束历史，只保留单卡测试、收包入口与 `channelsReady`。各官邸显式定义自己的 `Profiles`，直接完成通道通知、保存、四束历史和风廓线反演；不再需要变参通道模板或运行时通道匹配。

验证：FamilyCore Release 构建通过，CTest 16/16；主程序设备生命周期 8/8。

## 2026-11-22：DAQ 帧与算法合并入口（用户定）

`DAQFrames.h` 统一承载 `WindProfileFrame`、径向风/CNR 计算和多波束风廓线反演，删除 `RadialWind.h` 与 `WindProfile.h`。各官邸及测试只包含该入口，算法实现、数据布局和运行行为不变。

验证：FamilyCore Release 构建通过，CTest 16/16。

## 2026-11-22：通道结果归官邸（用户定）

删除 `DAQChannel`、`DAQChannelLike` 和 `TypedDAQCollector`。各官邸直接继承 `DAQCollector`，自有通道结果类型与 `Frame` 元组，并持有 `optional<Frame>`、`channels()`、`settled()` 和 `onFeed()`；径向风/CNR 由官邸调用共享算法生成。`DAQDevice` 仅要求通道提供 `RangeType`，保存层从帧内 `Grid2D` 推导轴，静态类型链不变。

迁移后未重新抽基：公共代码只剩少量帧状态和字段形状，没有值得恢复的统一通道包装。

验证：FamilyCore Release 构建通过，CTest 16/16。

## 2026-11-22：风场读取移出族层（用户定）

`WindProfile` 只保留多波束反演，不再提供 `windAt`/`hasValidGrid`。读取既有风场并插值是仿真官邸的消费者需求，已迁入 `LidarForward`；FamilyCore 的简单测试引用同步删除，cdl5 混合门测试使用局部插值辅助，不引入仿真依赖。

验证：FamilyCore Release 构建通过，CTest 16/16。

## 2026-11-22：风廓线查询使用逆映射（用户定）

`windAt` 通过 `Range::indexAt(heightM / frame.scale)` 取得分数下标，再插值风矢量，不再分别实现均匀/非均匀和递增/递减查找。`hasValidGrid` 只检查缩放有限且非零及端点有限，递减轴和负缩放均可查询；`TableMapping` 不参与反查。

验证：FamilyCore CTest 16/16；风廓线专项覆盖均匀、非均匀、递减、负缩放、域外端点和缺测，主程序及 simonly 回归通过。

## 2026-11-22：风速插值归 Mapping（用户定）

径向风计算直接调用 `Wind::interpolate(p.x0)`，删除 `windAtBin` 辅助函数。CDL5 验收点改为直接检查 `Cdl5Wind::interpolate`，分数峰位和分段换算结果不变。

验证：FamilyCore Release 构建通过，CTest 16/16；cdl5 CTest 4/4。

## 2026-11-22：谱类型携带风速映射（用户定）

DAQ 功率谱使用 `Grid2D<Range, Frequency, Wind>`，频率轴与风速换算在类型上绑定，防止将一张谱与另一套同点数标定错误组合。`RadialWindCalculation::Calc` 只接收谱并从其类型推导 `Wind`；`DAQChannel` 删除 `windMapping` 对象和对应构造重载，频率、风速数值及运行行为不变。

验证：FamilyCore Release 构建通过，CTest 16/16。

## 2026-11-22：世界指向历史移出模型层（用户定）

`WorldPoseHistory` 与 `WorldPoseHistoryPtr` 移至 ChartCore 的 `ChartTypes.h`，`GimbalModel.h` 只保留位形模型及正逆解。FamilyCore 不再为绘图/仿真采样历史保留别名或测试，也不因此引入 ChartCore 反向依赖。

验证：FamilyCore Release 构建通过，CTest 16/16。


## 云台逐轴到位容差

云台收集器允许型号分别指定水平和俯仰容差，两轴都达标才累计原有停稳时间。沿用单值的型号仍对两轴使用同一容差。

## 云台世界角回显

实时世界角和任务共用 `worldOf` 的安装换算与世界角反解。转台水平、俯仰两项直接显示实测关节角。

## 2026-11-21：容器迁入绘图库（用户定）

映射改名 `LinearMapping`（线性）与 `NonLinearMapping`（非线性；逐点表只要求有限且单调，允许相等）；非单调的逐点值（如分段风速）用 `TableMapping`，不做单调校验，轴仍用 `NonLinearMapping`。二维谱、一维数组与带时间的剖面帧改由绘图库提供：`Grid2D<RowAxis, ColumnAxis>`、`Array1D<Axis>`（径向风与 CNR 合并为同一容器）、`TimedArray1D<Axis, T>`（墙钟时间 + 运行时缩放；剖面缩放为 sin 仰角）。`DAQChannel<Range, Frequency, Wind>` 分持原谱 `spectrum`（落盘）与去噪谱 `denoised`（绘图与风速/CNR 拟合，`displaySpectrum()` 取用）；DAQ 侧别名 `WindProfileFrame<Range> = TimedArray1D<Range, std::optional<LinAlg::Vec3>>`。FamilyCore 的 DAQ 头包含 ChartCore 的 `AxisMapping.h`/`DataArrays.h`，ChartCore 不再包含 `DAQFamily/`；库目标不编译 DAQ 头，测试经 `Lidar::ChartData` 接口目标取头。

## 2026-11-20：帧直接携带映射，删除 DAQParams（用户定）

距离轴与频率轴都是映射类型，帧模板直接以它们作参数；`DAQParams` 与帧上的 `params` 已删除。

- 均匀：`UniformMapping<Start, Step, Count>`，步长是权威值，覆盖终点 = Start + Step × Count。
- 非均匀：`NonUniformMapping<Edges>` 的模板实参是一个 constexpr 函数，表由它生成、映射内部静态持有 `std::array<double, N>`；类型名只带函数符号，421 点表也不会撑爆 QML 元类型签名（按值把 421 个边界写进类型曾触发 C2131）。
- 频率轴只要求是映射（均匀或非均匀）；风速换算由官邸交入的「下标 → 风速」映射承担，`RadialWindCalculation::Calc(spectrum, wind)` 按分数下标在相邻点间插值——族基不认识波长与零风速参考。
- `MappingLike` 直接按公共接口识别映射（`uniform`/`count`/`stop`/`at`，非均匀另带 `edges`），不设封闭名单、不前置声明；帧与算法直接写 `template<MappingLike Range, ...>`。轴的有效性（点数正、坐标有限且严格单调，递增或递减）由映射自己 `static_assert`；绘图等按下标递增定位的消费者另行要求递增。
- 帧：`Spectrum<Range, Frequency>`（两映射）、`RadialWind<Range>`、`CNR<Range>`、`VerticalWindProfileUnit<Range>`、`DAQChannel<Range, Frequency>`；数组尺寸与循环上界取自映射的 `count`。

风廓线高度 = 距离点坐标 × sin(运行时仰角)，按实际相邻层插值。

均匀通道的 JSON 字段保持。非均匀采集数据使用 `rangeM` 和 `rangeStopM`，非均匀风廓线使用 `heightM` 和 `heightStopM`。各坐标表分别对应当前文件的每个距离门或高度层，覆盖终点单独保存。Windows Release：FamilyCore CTest 16/16、ChartCore 4/4、四个采集卡官邸 CTest 通过，主程序整编零警告、8 秒离屏冒烟与基线一致。

## 2026-11-20：本机俯仰保留两个命令端点（用户定）

`PanTiltModel` 保留 −90° 和 270° 两个本机俯仰输入值，角距离仍按整圈计算。定位表单允许型号给出起步草稿，其他型号仍使用各自的下限。世界坐标的反解分支保持。

## 2026-11-20：采集保存根目录使用标准路径（用户定）

单卡测试与任务在界面入口把本地目录转换为 `std::filesystem::path`。采集请求的 `saveRoot` 使用 `std::optional<std::filesystem::path>`，`std::nullopt` 表示不落盘。保存层在拼接功率谱和风廓线文件路径时转换为 Qt 路径。

Windows Release CTest 16/16。落盘测试核对带中文、空格及特殊字符的根目录和会话目录，并读回功率谱及风廓线 JSON。

## 2026-11-20：采集会话目录使用标准字符串（用户定）

任务及单卡测试按原日期格式和设备标签生成 UTF-8 的 `std::string`。采集参数按值携带 `sessionDir`，保存时用同一个 Qt 字符串写文件路径和 JSON 的 `frame.session`。

## 2026-11-20：DAQ 收包链统一只读 span（用户定）

`DAQCollector::Feed` 为 `std::span<const unsigned char>`。DAQ 的 `onStream` 原样交给 `feed` 和型号 `assemble`，输入只在收包线程的同步调用中有效。CDL5、HFNL 和国耀把需跨包保留的字节复制进各自的收帧缓冲，仿真卡直接解析整帧。完成后上报的是解码后的结果份额。

## 2026-11-20：采集通道规格按值进入模板

官邸定义映射类型与帧别名，功率谱、径向风、CNR 和风廓线以映射类型实例化。网格约束仍在编译期检查，运行帧不重复保存轴配置。通道名由官邸提供，属于采集结果的元数据。风廓线保存按原通道下标取名称，跳过缺测通道时仍保留其余通道的正确名称。

## 2026-11-20：测试移除 LinearArray 依赖

family_algorithms 删除一维等间隔轴的行为测试；spectrum 删除对 `LinearArray2D` 的反例断言。Algorithm 的 `LinearArray.h` 已整体删除，功率谱轴配置由 ChartCore 的 `SurfaceGrid` 承担。

验证：FamilyCore build-family Release 零警告，CTest 16/16。

## 2026-11-19：GMB 解码链统一只读字节视图（用户定）

GMBDevice::onStream 不再构造 QByteArray，decodeStream 及铭辰上行、Pelco 成帧校验和仿真协议解码统一接收 std::span<const unsigned char>。Pelco 接收缓存改用 unsigned char 数组；视图仅在同步解码期间借用，排队到主线程的仍只有解析后的位形与 RxTime。发送侧协议词汇、DAQ 的 assemble 字节接口及 HandleCore、DeviceCore 不在本轮改动范围。

验证：FamilyCore CTest 16/16；主程序 CTest 8/8；simonly Release 构建零警告、CTest 11/11、QML lint 返回 0。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：官邸直接实现收集器命令虚函数（用户定）

GMBCollector 改为 protected 继承 GMBParameters，官邸直接读取目标、停稳等待和两轴速度并实现 buildStart/buildStop/timeoutMs；族层删除 start_/stop_/timeoutMs_ 缓存及默认实现，只保留公共到位/驻留逻辑。GMBParameters 不再声明 final，以允许该受保护继承，但其受保护构造、只读字段和 paramsFor 唯一入口保持，仍不作为自由派生的多态参数类型。铭辰、亚安、仿真官邸和测试收集器同步直接实现三个虚函数。

验证：build-family Release 零警告，CTest 16/16；主程序原 build Release 零警告，CTest 8/8；simonly Release 构建零警告，CTest 11/11，QML lint 返回 0。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：云台请求强制携带两轴速度（用户定）

删除 GMBParameters::Speeds 及 optional 速度状态，GMBParameters 直接以 const double 保存 panSpeed 和 tiltSpeed，构造时必须成组提供。GMBFamily::paramsFor 与三个任务协程同步改为分别接收两轴速度；铭辰、亚安和仿真官邸按新字段组包或保留快照，亚安协议不编码速度但请求仍携带速度。删除“速度可缺席”的测试分支，非有限速度仍按型号规则拒绝。

验证：build-family Release 零警告，CTest 16/16；主程序原 build Release 零警告，CTest 8/8，8 秒离屏冒烟与基线一致。simonly 使用相邻源码重新配置，Release 零警告，CTest 11/11，QML lint 返回 0；simonly 三个任务入口使用型号默认两轴速度，零速度不再作为“无速度”占位。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：具体云台收集器归官邸（用户定）

删除 TypedGMBCollector 模板适配层，铭辰、亚安和仿真云台官邸直接定义各自的 final Collector 子类，按已校验的 GMBParameters 构造并交给 Device。FamilyCore 只保留 GMBCollector 的公共到位/驻留逻辑和 GMBCollectorLike 参数构造约束，测试收集器同步改为具体子类；启动/停止命令、容差、超时及到位判定行为不变。

验证：build-family Release 零警告，CTest 16/16；主程序原 build Release 零警告，CTest 8/8，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：无 run 停机命令归具体官邸（用户定）

GMBFamily 不增加停机接口，GMBDevice 不再经 CollectorT::stopOf() 代实现 stopCommands。铭辰、亚安和仿真云台官邸直接实现 DeviceCore 的 stopCommands；TypedGMBCollector 删除静态 stopOf，GMBCollectorLike 同步收紧为只要求参数构造。若有当前 run，停机仍使用该 Collector 实例的 buildStop；无 run 时由官邸提供本型号停机命令。

验证：build-family Release 零警告，CTest 16/16；主程序原 build Release 零警告，8 秒离屏冒烟与基线一致。主程序测试补齐 Qt、libserialport 和 Npcap 路径后全部通过。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：GMB 请求值类型禁止派生（用户定）

GMBParameters 显式声明 final，明确它是协程与族层之间按值传递的最终请求类型，型号知识不通过参数派生类扩散。Collector<PanTiltModel, GMBParameters> 继续用于 DeviceCore 的 Feed/Params 契约，运行、验锁和收集行为不变。

验证：build-family Release 零警告，CTest 16/16；主程序原 build Release 零警告，覆盖实际云台消费链，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：静态轴向配置与作动值数组（用户定）

删除 Joint 类型及元组关节存储，GimbalModel 直接以私有 std::array<double, N> 保存运行时作动值；固定轴向由 std::array<double, 3> 值模板参数提供，不随模型实例复制。WorldModel 和 PanTiltModel 的高频复制仅携带 3 个或 2 个 double，角度窗口、正反解和类型约束保持。

`distance` 直接接收当前 `GimbalModel<Axes...>` 特化，参数类型固定轴数、轴序和轴向；距离计算不要求反解能力。派生模型通过固定长度的 `std::span<const double, N>` 只读访问作动值，不复制数组，也不开放分量写入口。

验证：build-family Release 零警告，CTest 16/16；build-models CTest 1/1；主程序原 build Release 零警告，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：关节存储改为定长数组（用户定）

GimbalModel 按轴数模板化为 GimbalModel<N>，私有存储由 std::vector<Joint> 改为 std::array<Joint, N>；WorldModel 固定 3 轴，PanTiltModel 固定 2 轴。GimbalModelBase 仅作无数据类型标记，保留 GimbalModelLike 约束；轴向、角度窗口、正反解和私有只读轴访问不变。复制/移动按元素完成，不再使用 vector 的存储地址转移语义。

验证：build-family Release 零警告，CTest 16/16；build-models CTest 1/1；主程序原 build Release 零警告，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：高度与俯仰采用连续越顶窗口（用户定）

WorldModel 的 elevation 与 PanTiltModel 的 tilt 统一以 Wrap270 归一化到 [-90°, 270°)，保留水平以下及越过天顶的连续表示；roll 继续以 Wrap180 归一化到 [-180°, 180°)。正逆解公式、轴向配置与代表解策略不变，190° 保留原值，270° 折回 −90°。

验证：build-family Release 零警告，CTest 16/16；build-models CTest 1/1；主程序原 build Release 零警告，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：Joint 与模型角度窗口分离（用户定）

Joint 不再接收或保存 offset，只描述轴向与当前作动值；WorldModel 以 Wrap360 归一化方位、以 Wrap180 归一化高度和翻滚，PanTiltModel 同样自行归一化两轴。正解直接使用周期角，反解继续通过 jointBasis 处理既有轴向，不增加机械零偏。两种模型的零位正解均为单位朝向，即零俯仰、零翻滚对应水平。

验证：build-family Release 零警告，CTest 16/16；build-models CTest 1/1；主程序原 build Release 零警告，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-19：FamilyBase 移除 Qt 宏依赖（用户定）

FamilyBase 删除未使用的 QString 包含，复制与移动禁用改用 Algorithm/ObjectPolicy.h 的 DISABLE_COPY_MOVE，语义与 Q_DISABLE_COPY_MOVE 一致；族接口、begin/stop 和运行行为不变。验证：build-family Release 零警告，CTest 16/16；主程序原 build Release 零警告，8 秒离屏冒烟与基线一致。仅本地提交，不推送，不更新远端固定版本。

## 2026-11-17：标准字符串锁请求（用户定）

DAQ 测试采集直接以 UTF-8 名称构造 LockRequest，TaskBase 在创建请求时将现有任务显示名转换为 std::string；设备返回 optional<std::string> 占用者名称，Qt 属性适配仍由既有 qmlHolder 负责。任务名称接口、锁身份与取消链保持。验证见主程序维护操作；仅本地，不推送。

## 2026-11-17：onStream 接收只读字节视图（用户定）

Device::onStream 的输入统一为 std::span<const unsigned char>，与 onData 一致；onData 直接转交原视图，删除 Device 层的 QByteArray 适配及包含。返回类型仍为 optional<CollectorT::Feed>，判空、同步进料、完成 CAS 和主线程消费顺序保持。

DAQ 的 Collector 进料与 GMB 的 decodeStream 尚使用 Qt 字节接口，仅在对应族入口以 fromRawData 同步借用，不复制字节、不延长输入寿命；型号跨包留存仍须写入自有收集区，GMB 排队只携带解析后的位形和时刻。本轮不迁移 Collector::Feed、assemble 或 decodeStream 的签名，不新增缓存或转发。验证见主程序 docs/maintenance/validation.md；仅本地修改，不推送。

## 2026-11-17：GMB 命令集合接入 vector（用户定）

GMBCollector 的构造参数、原有 start_/stop_ 缓存和 buildStart/buildStop、型号 startOf/stopOf 统一为 std::vector<std::vector<unsigned char>>；GMBDevice::stopCommands 与 Collector 类型约束同步适配。缓存保持不可变，构造时移动接收，值返回复制缓存；调用方修改返回集合不会影响后续启动、重试或撤单。未增加状态，也未改变运动判齐、驻留、重试或取消。

验证见主程序 docs/maintenance/validation.md；本轮使用相邻源码覆盖，不改远端依赖锁，不推送。

## 2026-11-17：网口表单校验范围（用户定）

PcapForm 仅检查网卡下标、地址文本和端口，本层解析失败不会触碰当前连接或重连种子。读取超时和内核缓冲大小由 PcapHandle::connOpen 在打开资源前统一校验，表单不重复检查；后续异步打开失败不属于本层解析失败。本轮只纠正注释，构参与业务行为保持；验证见主程序维护操作，暂不推送。

## 2026-11-17：网口连接参数收紧（用户定）

PcapForm 从同一枚举项提取 pcapDeviceName 与 hostMAC 构造 PcapParams，不再传入整个 NetworkInterfaceInfo。名称/描述继续供 QML 选项使用，枚举缓存、下标/地址/端口校验、型号读取策略和先验参后连接保持。验证见主程序维护操作；相邻源码覆盖，远端锁定版本不变，不推送。

## 2026-11-17：onTX 接入 vector 只读引用（用户定）

处理测试的 onTX 输入改为 const std::vector<unsigned char>&。仅适配 DAQ 处理测试的传输替身；生产族接口、算法和共享份额传输不变。 不新增成员状态；使用相邻本地 HandleCore 源码覆盖，远端锁定版本暂不变，不推送。Windows build-family Release 与 CTest 16/16 通过，包含实际 DAQ 处理链。 证据见主程序 docs/maintenance/validation.md 本轮记录。

## 2026-11-17：网口表单接入标准地址值（用户定）

PcapForm 改用 PacketProtocol 的 MAC/IPv4 地址和 optional 解析结果，QString 只在表单边界转为 std::string。网卡快照、下标/端口校验、先验参后连接保持；不再接受 IPv4 前导零/空白或混用 MAC 分隔符等旧宽松写法。未新增设置副本或日志转发。

主程序实际消费者的 Release 构建及 8 秒离屏冒烟通过，仍使用本地源码覆盖，未变更远端锁定提交、不推送。证据见主程序 docs/maintenance/validation.md 本轮记录。

## 2026-11-15：网卡列表接入 vector（用户定）

PcapForm 的枚举缓存改为 const std::vector<NetworkInterfaceInfo>，空列表仍给 QML 默认下标 -1；先拒绝负下标，再按 size_t 比较和索引。UI 选项仍只在边界转换，保持首次枚举、下标与线路参数校验。

验证：PcapForm 的实际消费方随主程序 Release 增量构建通过，8 秒离屏冒烟与既有 stderr 基线一致。证据见主程序 build/pcap-vector-LiDAR_DataACQ-build.log、pcap-vector-smoke.json；不推送。


## 2026-11-15：网卡表单字符串边界（用户定）

PcapForm 消费 NetworkInterfaceInfo 的 std::string 名称与描述，只在构造 QML 选项时转为 QString。网卡标识与连接参数快照保留标准字符串；一次枚举、下标校验和线路参数校验保持。

验证：共享 PcapForm 的实际消费方随主程序 Release 增量构建通过；主程序及激光、温控三个配置的 qmllint 目标返回 0，8 秒离屏冒烟与原 stderr 基线一致。本轮未重跑与表单无关的族算法专项。证据见主程序 build/pcap-string-*。


---

## 边界与依赖

- Qt ≥ 6.8.3；Qt 由使用环境提供，不在仓库中打包。
- 上游：[Algorithm](https://github.com/Lateef-ZHOU/Algorithm), [DeviceCore](https://github.com/Lateef-ZHOU/DeviceCore)。已有同名 CMake 目标时复用；否则 FetchContent 拉取固定完整提交。
- 本仓库不依赖 LiDAR_DataACQ 源码、应用目录或设备型号；不包含第三方二进制。
- 核心提供设备族标准能力、通道处理及 AcqSaver 统一保存；协程由 DeviceCore 提供；任务共用业务与族专用界面作为可选参考目标。三种具体编排、具体页面及协议凑帧由官邸实现。安装姿态等状态归设备实例。
- 默认仅 Qt Core/OpenMP；保留主线程取消、收包完成消费和 Handle 同步关闭契约，不提供退出保存排空。

## 可选模块

| 开关（默认 OFF） | 目标 | 内容 |
|---|---|---|
| FAMILYCORE_WITH_TASK_SUPPORT | Lidar::TaskSupport | TaskBase，登记族对象、启动校验、状态和取消，无 QML |
| FAMILYCORE_WITH_QML | Lidar::TaskUI / Lidar.TaskUI | 可选族控件和任务参考页面；带 TaskSupport、UICore、ChartCore，要求 Qt 6.11.2 |

消费者必须在 FetchContent_MakeAvailable 前选择开关。核心目标不反向链接附加模块。界面消费者链接 LidarTaskUIplugin 并显式 `Q_IMPORT_QML_PLUGIN(LidarTaskUIPlugin)`（动态 Qt 下的静态模块也需要）；同时导入 UICore/ChartCore 插件。各模块输出目录的两级父目录用于 QML 工具 IMPORT_PATH。

TaskModule 接收两个 `list<QtObject>`（云台与采集卡设备本身），不认识具体设备页面。任务自己的速度、时间及保存设置在启动时形成快照；TaskBase 在启动预检中经官邸 paramsFor 逐束构造完整 GMBParameters 集合，任一失败即不启动。三个任务协程只接收该参数集合，不再接受原始目标或重复构造。QML 预览也直接调用同一 paramsFor，withinTravel 已删除。任一参与设备被外部促停，整项协程通过锁/完成链取消；TaskBase 的 QObject 销毁通知同样取消任务并移除登记，排队收尾保留。

这些目标均是可选实现，不要求任务官邸继承 TaskBase 或 TaskModule。三个具体计划和协程不在本库，官邸可以只使用核心能力自行编排。核心中的保存继续使用独立线程，不反向访问日志对象，不增加退出排空。

### 采集卡数据的保存

`AcqSaver::WindChannel<Range, Frequency, Wind>` 持有通道名、原谱、径向风与 CNR 的只读份额。CDL5、HFNL 和 LidarQ 在此基础上持有绘图用的去本底谱，仿真卡直接使用公共类型。保存线程只取得公共字段。

`AcqSaver::ProfileChannel<Range>` 持有通道名和 `std::shared_ptr<const WindProfileFrame<Range>>`。帧的时间基类记录测量时刻，`saveProfile` 显式接收的同步时刻用于文件名和 JSON 的 `frameTime`。官邸用同一组结果通知绘图并提交保存。保存按传入顺序跳过空风廓线，名称随各自的结果写出。

两个保存入口在独立线程中逐段写 JSON。`saveWind` 每帧写 `<保存根>/<设备_会话时间>/wind_<帧时间>.json`，`saveProfile` 在同步点写 `profile_<同步时间>.json`。每通道写名称、`startRange`/`rangeStep`、`startFreq`/`freqStep`、`startWind`/`windStep`（非线性映射改写 `ranges`/`freqs`/`winds` 逐点数组）、功率谱（行 = 门）、径向风与 CNR；风廓线写 `startHeight`/`heightStep`（非线性写 `heights`）与逐层水平风向、水平风速、垂直风速。非有限值写 `null`。

任务会话与采集帧分别记录自己的系统墙钟时间点（`RxTime`）。任务与设备页测试均调用 `AcqSaver::sessionDir(deviceName, sessionTime)` 取得完整目录名，例如 `Cdl510K_20261126_092000`。目录名写入 `frame.session`。文件名取本地帧时间，精确到毫秒，例如 `wind_20261126_092005_007.json` 和 `profile_20261126_092005_007.json`。JSON 的 `frame.frameTime` 为 `2026-11-26 09:20:05.007`。跨午夜仍沿用本轮的会话目录。

保存端的 [JsonDocument.h](include/DAQFamily/JsonDocument.h) 用抽象基类 `JsonValue` 约定纯虚 `bool write(Writer&) const`。对象和数组遇到首个写出失败的子节点就返回 `false`，后续兄弟节点不再写入。字符串、空值、布尔值、浮点数、整数、对象和数组都公开继承它。浮点节点 `JsonDouble<Precision>` 按指定有效位数写数，正负零写作 `0`，非有限值写作 `null`。`JsonDocument<N>` 继承根 `JsonObject<N>`，构造时只接收成员。`save(path)` 在函数内创建 `std::ofstream`，以二进制覆盖方式写入最终文件。`save` 返回 `bool`。打开失败、节点写出失败或关闭后流状态出错均返回 `false`，成功返回 `true`。每次调用 `save` 都就地构造局部 Writer。它借用本次输出流，在关闭文件前析构。写出中断时，该路径可保留不完整的 JSON。各节点仅在同步写出期间借用 Writer。

`JsonObject<N>` 以 `std::array<JsonMember, N>` 按值持有成员，按数组顺序写出。`JsonMember` 满足 `ValueObject`。复制或赋值时，字段名按值复制，节点通过 `std::shared_ptr<const JsonValue>` 共享。给副本换一个字段后，原成员仍写出原来的键和值。值指针为空时省略整个字段，显式的 `JsonNull` 写为 `null`。两种文件均在 `frame.card` 写入调用方提供的设备名。朝向未知的帧将 `azimuthDeg` 和 `elevationDeg` 写为 `null`。`JsonArray<N>` 的空槽占一项并写为 `null`。

通道 JSON 对象的成员数由映射类型在编译期推导。均匀轴贡献起点和步长两个成员，非均匀轴贡献一个坐标数组成员。采集通道合计 7～10 个成员，风廓线通道合计 5 或 6 个。

采集帧 JSON 的 `channels` 数组按传入顺序写入，每个通道占一项。`AcqSaver` 的私有节点 `JsonNumber` 接受 `std::shared_ptr<const std::array<double, N>>`，用于径向风与 CNR。节点与原结果共享同一块存储，空份额写为 `[]`。帧元信息和均匀轴参数按标量写出；谱行、逐点坐标及风层按需遍历。风廓线文件仅列出实际存在的通道。

保存接口使用 UTF-8 的 `std::string`，目录和文件名用 `std::filesystem::path` 拼接。RapidJSON Writer 通过 `OStreamWrapper` 向 `std::ofstream` 逐行输出功率谱，负责对象、数组和字符串转义。功率谱、径向风和风廓线的三个测量数组（水平风向、水平风速、垂直风速）每个元素占 12 个 ASCII 字节，逗号另计。非零有限值按标准库规则舍入到六位有效数字，写成六位整数尾数、大写 `E`、指数符号和三位指数。正数前留一个空格，负数写负号。正负零统一写 `0`，缺测或非有限值写 `null`，两者都用前导空格右对齐。例如下面四项依次表示 5、−0.5、零和缺测，可直接用标准 JSON 解析器读取。

```json
[ 500000E-005,-500000E-006,           0,        null]
```

CNR 与常规数值元数据沿用六位有效数字的通用格式，非均匀轴的逐点坐标保留 17 位有效数字。

`AcqSaver` 创建会话目录，把最终文件名交给文档。后台写入期间，读取方可能看到部分内容；进程退出时也可能留下空文件或半份 JSON。后台线程通过 `std::osyncstream(std::cerr)` 报告失败。建目录失败时记录目录、目标文件和系统原因；文档保存返回 `false` 时记录目标文件路径。

两个保存入口均逐路传参，分别以 `const WindChannel<Range, Frequency, Wind>&` 和 `const ProfileChannel<Range>&` 接收各路通道。型号元组按原顺序展开传入，派生通道直接绑定公共基类引用。调用方另传帧时间、设备名和 `DAQParameters`。保存根为空时立即返回；全部风廓线缺失时也不启动任务。启用保存后，后台任务按值持有上下文、通道名和只读结果份额，通过各通道的 `makeJsonObject() const` 取得 `AcqJson::JsonObject<N>`。映射类型在编译期确定字段数。风通道须有功率谱，风廓线通道须有风廓线帧；返回对象持有写出所需的只读份额，原通道销毁后仍可逐段写出。

验证：`saving_contract` 在编译期核对不同规格通道逐路传参，并验证两个入口均拒绝整组数组，在运行时核对缺少原谱时的失败日志，并检查帧 JSON 与风廓线 JSON 的字段、通道顺序、null 缺测和风向换算；`processing_contract` 检查收包线程完成标准处理、主线程按通道发信号与四束反演。

## 继承、请求与线程契约

GMBFamily、DAQFamily 与 OthFamily 都继承 `FamilyBase<CollectorBase>`。FamilyDevice 实现 `deviceView()`，DAQDevice 和 GMBDevice 各自实现 `begin()` 和 `stop()`。任务从非 const 左值族对象借用 `DeviceBase&` 管理设备锁。安装标定经 `deviceView().handleView()` 借用 `const HandleBase&` 发出日志。GMBDevice / DAQDevice 实现各族业务，具体官邸为 final Qt 末端。唯一 QObject 来自 Handle，不再另持 Core，也没有 onStream/onConsume 回调成员。

官邸 paramsFor 校验并返回不可变的 GMBParameters / DAQParameters；协程按设备保存请求，经 begin 交 Device::start。Device 首次启动与看门狗重试都通过 const Params& 构造本型号 Collector，不保留轻量原型或 makeSelf 路径。完成结果以只读族基份额交等待器，具体消费仍保留型号类型。

RunAwaiter 成功汇总时，将设备引用、按值请求参数和只读 Collector 份额复制到结果槽，再移动交给协程；不复制 Collector 内的采集数组。DAQDevice 显式包含族接口与共同实现所在的 FamilyBase.h，不借用等待器的间接包含。

DAQCollector 只提供参数、帧时刻及收集契约。官邸按保存通道类型组装自己的 Frame 元组，收包线程凑齐字节后直接生成结果并判齐，再由 CAS 摘槽；径向风/CNR 由官邸调用共享算法生成。主线程 onConsume 按通道发信号、提交 detached 保存、维护最近四束环，并在同步点按通道 RangeType 反演风廓线。

末端析构首句执行 PreDestruction。DAQ 先取消本层单卡协程，再限定调用直接父类 FamilyDevice 的预析构。继承的 Device 实现先收尾运行槽和设备锁，再接续具体 Handle 同步关闭。中间层析构不重复调用预析构。处理期间占住收包循环，耗时计入看门狗等待，关闭也要等当前处理结束；大帧、多卡场景的耗时余量尚需实测。

TaskBase 登记族身份，任务结束依靠完成回调与锁取消链，QObject::destroyed 还会取消整项任务并移除登记；不在设备退出后切换到另一设备继续编排。QML 借用末端设备本身的身份、日志和状态；任务状态仍在协程结束后的排队收尾中回读。普通取消保留已完成帧，退出不新增保存排空。

单卡 startTest 在 paramsFor 拒绝无效输入后，向私有 runTest 协程按值交入 DAQParameters；协程内不再保存必定有效的 optional。GMBCollector 的目标直接读取 parameters.target，measured() 只返回实测位形。连续驻留的首末时刻用一个 optional<pair> 成组保存：未进圈或出圈即为空，进圈同时创建首末时刻，后续圈内样本推进末时刻；停止回报不会自行完成，重试按参数新建实例。

GMBCollector 的容差、启动命令、停止命令和看门狗时限均为 private const 配置，型号只在构造时交入，不直接访问成员。驻留时长直接读取 parameters.hold，settled 以 max(parameters.hold, kMinHold) 保留最小驻留约束，不另存 hold_。公共收集接口和到位、驻留、重试语义保持；`gmb_collector_contract` 验证这些行为。

`measured()` 仅允许普通或 const 左值调用，返回 `const std::optional<PanTiltModel>&`；两种右值调用均拒绝。借用不保活 Collector，调用方须在整个读取期间保有对象或其共享份额；收集期间不得与 feed 并发读取，完成交付后结果冻结。任务在结果份额保活范围内以 const 引用立即换算世界朝向，不复制关节数组。测试检查返回类型、左右值调用约束、原观察槽借用及完成后的冻结行为。

## 独立构建和验证

安装对应 Qt 开发包，然后执行（将路径替换为本机 Qt 前缀）：

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/platform -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
```

Windows 在安装 MSVC 的环境运行以上命令，Qt 选择对应 MSVC 构建；Linux 使用 GCC 与 OpenMP 开发环境。
测试逐个独立编译公开头、拒绝意外加载 GUI/QML，并运行契约检查。processing_contract 通过实际 Handle/Device 交付四个方位的四帧，检查收包线程处理、主线程发信号、同步反演及单卡参数拒绝/连续采集/取消。gmb_collector_contract 使用当前参数构造接口与真实单调钟（约 4.2 秒），覆盖新重试、出圈再入圈、停止回报、驻留下限和完成冻结；从主程序旧 Collector 测试迁入，不保留原型工厂接口。GitHub Actions 在 Windows/Linux 使用 Qt 6.11.2，分别验证核心、无界面任务业务及可选 QML 组件；最低版本声明与最新验证版本是不同概念。

## 接入应用

```cmake
include(FetchContent)
FetchContent_Declare(lidar_familycore
    GIT_REPOSITORY https://github.com/Lateef-ZHOU/TaskCore.git
    GIT_TAG <经过验证的完整提交号>)
FetchContent_MakeAvailable(lidar_familycore)
target_link_libraries(my_app PRIVATE Lidar::FamilyCore)
```

从仓库提交列表选择固定版本；示例占位值必须替换，不使用浮动分支保证可复现。多个模块共用已有上游目标，应用若需覆盖上游版本应先统一声明并创建它们。标准 `FETCHCONTENT_SOURCE_DIR_LIDAR_模块名`（模块名大写无分隔）可用于本地开发，发布验证应取消覆盖并实际拉取远端。

## 来源与许可

从 [LiDAR_DataACQ](https://github.com/Lateef-ZHOU/LiDAR_DataACQ) 的模块分离提交 `94ad6f8` 提取；初始分仓保持运行逻辑，独立整理构建、验证与发布入口。可选保存、任务业务和界面从应用 `f20e890` 的对应实现迁入；具体任务编排由各自独立官邸仓库提供。

自有代码采用 [MIT](LICENSE)，Copyright (c) 2026 周涛 (ZHOU TAO)。第三方依赖不随本仓库改为 MIT，参见 [依赖说明](THIRD_PARTY_NOTICES.md)。


### Headless task support

Set `-DFAMILYCORE_WITH_TASK_SUPPORT=ON -DFAMILYCORE_WITH_QML=OFF` to build
`Lidar::TaskSupport` with Qt Core only. FamilyCore uses an existing
`Lidar::ChartData` target if available; otherwise it reads the data headers
from a separate ChartCore source-only pin without configuring ChartCore or
UICore. In a coordinated local build, use
`FETCHCONTENT_SOURCE_DIR_LIDAR_FAMILY_CHARTDATA` for the matching ChartCore
checkout (the existing `FETCHCONTENT_SOURCE_DIR_LIDAR_CHARTCORE` override is
also recognized when the data-specific override is not set). The QML path
and its dependency pins are unchanged.
