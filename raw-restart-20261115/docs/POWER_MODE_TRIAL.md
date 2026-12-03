# 原厂电源模式单变量对照

本轮Normal基线capture-02完整收包但全零，源代码、ELF及构建manifest已经冻结在artifacts/normal-baseline。新候选仅新增显式PowerMode选择及拍后恢复；默认仍保留机内当前模式，不为每张自动改4。

依据CAPTURE_CONTROL_FOLLOWUP及其新REA证据：PowerMode属性掩码0x6，枚举0=Normal、2=Low、4=Ultra Low；ShutterLatency属于独立0x8位。当前H25 cap1=1b82b6ff/cap2=1，只支持Normal0/Ultra Low4。原厂用户属性选择通过new=(old&~6)|selected保留其它mode位，未采集时直接写IS208；采集中则延迟到正确的传输关闭边界。没有额外首次黑参考或未知初始化写入。

试验只在未armed且TS8=0时选择4并确认读回，然后按同一ISO50、几何、速度、包头与单张流程接收。结束先正常TS8=0/100ms、TS0/4中性、主机STOP与资源释放，再在相同有效代际恢复原先读出的mode0并读回。代际失效时禁止旧地址恢复；结果明确记录acquisition mode和after-cleanup mode及恢复错误，不会把试验4与恢复0混作同一个采集设置。

目的：检验被原厂明确支持的电源模式是否改变本机外部唤醒/采集结果。固件内部改变何种CCD状态、能否修复全零尚未知；不是已证根因或修复。不会为本试验改内核、ISO驱动、解码或软件触发。

新增H25合法0/4与拒绝2、保留镜升/延迟位、未知模式/无能力拒绝测试通过；本轮独立审阅未发现新增逻辑阻断问题。正式ARM测试仍须核对实际ELF、写入/读回、接收内容及退出恢复。

## 实拍结果与恢复

UltraLow候选SHA0c4c7091…实际PID6852，写4与读回4通过，ISO50待拍。用户按唤醒/快门后报告长鸣；接收0包，完整46469120字节STOP后DMA仍全部A5。控制实例因bus identity检查失效而关闭，TS关闭及mode0恢复被失效保护阻止，cleanup_ok=false，不能声称自动恢复成功。错误字符串省略了被检查的local_node_id，所以expected/got card/node/generation相同；依据该条件实现只能确认local_node_id不符，实际新编号未被输出，不把9→9写成generation递增证据。随后新probe确认/dev/fw1消失。

故障档案199881字节SHA256 `0dcc7d0581cbe0196ce5b0631e1135c574a5e016519f104a7b2a690ea7d21a2d` 已下载本地，DMA全A5再次复核。保存现场后按既有授权C7关闭10秒重新上电；新probe重新识别同GUID、generation12，实际IS208读回Normal0，旧service inactive，接收未自动恢复。用户随后确认声音/功耗“正常”。

此次对照失败，不能用它解释或修复Normal模式的全零帧。保留原Normal后端，下一步只做断电恢复后的Normal冷启动单张，区分初始状态与程序控制。
