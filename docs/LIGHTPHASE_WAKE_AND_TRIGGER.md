# LightPhase BB010542：唤醒与机械快门同步

2026-10-27。针对本项目LightPhase BB01及外部机械镜头，不将后期IQ/P系列菜单或时间窗口直接套用到BB01。此次核对原厂指南与既有Capture One 9 REA证据，未向后背发送新命令，未改变ARM采集程序。

## 结论

只用镜头闪光同步口至后背的兼容同步线，可以省掉独立唤醒按钮，但原厂LightPhase指南规定座机镜头使用Two Shot Mode：先释放一次快门唤醒，重新上弦，再释放一次快门正式曝光。这不等于睡眠状态下仅释放一次普通快门就能得到完整照片。本台此前测试提示用户采用按钮唤醒后机械曝光；2026-10-27用户补充，实际连续拍摄中间没有按唤醒按钮。因此这些照片不能再被记录为“每张都物理按过按钮”。纯同步线首次上电、闲置后第一张及两次快门流程仍需分别实测。

若要求一次操作得到一张照片，必须在实际曝光前完成唤醒：兼容的预唤醒/快门联动释放器、能提供提前信号的机身/快门，或经验证的软件唤醒。单纯省去按钮、保留只在曝光时动作的一次普通同步触点，不会凭空产生提前唤醒事件。

## 原厂说明

Phase One《LightPhase User Guide》印刷页11.7，Other Photo Equipment：座机镜头释放两次，第一次唤醒、第二次曝光；也可先点预览窗口Capture按钮唤醒，再释放一次机械快门。原文在该软件唤醒说明中给出保持约20秒或直到下一次拍摄。不能将其扩展为持续常醒，或保证未经测量的BB01物理按钮精确窗口。

原厂文件的公开镜像：
https://electronicsandbooks.com/edt/manual/Hardware/P/Phase%20One%20DK%20phaseone.com/lightphase%20user%20guide%20EN.pdf

相同原厂手册文字镜像：
https://manualzz.com/doc/24277543/phase-one-h-20-digital-back--lightphase-user-guide

后期机型的联动线和按钮线是不同工作流程，Phase One自己的技术相机支持页有明确区分，但该页的P/P+/IQ延迟设置不能当成本台BB01的固件选项：
https://support.phaseone.com/knowledgebase/article/KA-01186/en-us

注意：FlexAdaptor资料里的one/two/three-capture stitching模式指拼接位置数，不是这里的唤醒两次快门，不能混用。

## 与既有Capture One逆向的对应

1. 主机首先配置完整接收缓冲、等时通道和包大小，再TSCSR+8=1，进入等待首帧。这个ready只说明接收准备，不证明CCD已醒。
2. `FUN_1024f880`中另一个软件remote-request事件会导致ISCSR+0x1fc低16位写4。静态存在此分支不能证明它就是旧软件Capture按钮在本台BB01上的完整唤醒命令，更不能证明会驱动机械镜头。
3. Legacy `EnableShutter`仅保存agent软件标志，不能按名字推导额外的硬件唤醒CSR。
4. 本台没有HostCapture能力位；这限制该特定采集模式，不足以否定原厂手册所述的其他软件唤醒流程。
5. 当前Rust程序明确未发送软件wake/shutter命令，因此其无限armed等待不等于传感器常醒。

既有REA：`docs/REA_BACK_SUPPORT.md`、`legacy-external-trigger-init-review.md`（原xian-2分析目录）。关键Evidence：首帧等待 `ev_c2c4ed6c9fd3ff17ac13d2be166b27d62cf2680161d80987b03e2a6844880b9e`；主机准备 `ev_c4e19ad43bc985f6f9e679cad60c9eeba207ec585d4d149ef55d831ad6dc1415`；Legacy EnableShutter `ev_980b7279fb98d0442a84260f118f8b285dbc8c88a6a3a3fcdc45869c3d3b5c9b`。本轮复读既有证据，没有伪称新增原生反编译。

## 本机可复现的操作

现有按钮流程：ARM显示持续接收就绪→确认镜头已结束取景并设好曝光/上弦→按线上的唤醒按钮→释放机械快门→等待完整RAW与JPEG→ARM自动为下一张重新准备，下一张须有正确机械同步；是否需要再次独立唤醒，不能由UI提示或软件未发送wake命令推定，应依据实际后背状态和实拍。

不用按钮的原厂双次快门流程：主机接收就绪→镜头第一次上弦/释放，作为唤醒→重新上弦→第二次释放，作为目标曝光→核对新照片、计数和曝光时间。不能按每个快门动作都应有一张照片来判错。

一次操作方案需先明确镜头/快门型号、是否提供提前触点，以及线缆是否只是PC同步或带联动机构。未确认本台Zero Latency设置或安全的自动常醒命令；也未验证普通同步线本机两次快门的成功率。若继续做软件唤醒，应沿原厂Capture按钮事件追到具体寄存器与读回，再实机验证，不通过频繁重置传输或试写邻近地址代替。

## 2026-10-27：H25与当前自动重置的区别

用户报告：当前Rust连续拍摄时，中间未按唤醒按钮。这是用户直接提供的物理操作证据，应保留；现有日志没有监测线缆触点，不能自行补写“每张都按过按钮”。

Rust `listen` 循环调用 `capture_wait(...,wait_indefinitely=true)`；每张先建立主机ISO接收、配置TSCSR+0/+4，写TSCSR+8=1；收满6277包后检查照片计数变化，保存RAW、关闭TSCSR+8并清理/恢复，再自动为下一张重做握手。Qt的显影为独立QProcess，下一张armed不等待JPEG。没有写ISCSR+0x1fc=4/5，也没有已识别的sleep/wake写入。配置ISCSR+0x104=1、窗口和增益的行为仍属于已验证采集初始化，不能额外赋予未经证实的电源语义。

这证明主机自动重新准备，以及用户所述操作确实不需逐张独立按钮；它不足以区分后背保持可拍、重启传输间接维持固件状态、机身或快门动作产生额外触点等机制。也不证明冷启动/闲置任意时长后的一次快门同样成功。原厂软件手册工作流不能推翻已经观察到的设备行为，但设备现象也不能自动推广到其他型号。

H25原厂Getting Started：
- PDF页13/印刷11页：Hasselblad501CM/503CW无马达支持single shot，通常Camera power mode=Normal。https://www.manualslib.com/manual/1017680/Phaseone-H-25.html?page=13
- PDF页7/印刷5页：large format photography第一次快门激活CCD，第二次拍照；两次须在4秒内。https://www.manualslib.com/manual/1017680/Phaseone-H-25.html?page=7
- PDF页6/印刷4页：省电设置与机身电子接口有关，非电子联动机身应等ready beep。https://www.manualslib.com/manual/1017680/Phaseone-H-25.html?page=6

因此H25有原厂单次拍摄组合，但“独立镜头+普通PC同步线、从休眠直接一按一张”不能按该机身组合推定，也不能把P/IQ的ZeroLatency菜单移植给H25。当前Rust的采集支持门槛仍限定3120×2060的LightPhase；H25在静态型号表可识别为0x50，但尚未实现/验证其实际传感器几何、帧长和采集模式。
