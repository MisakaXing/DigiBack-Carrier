# HardwarePower / HardwareLink：独立原厂查询

2026-11-15。目标仅为本轮原厂`P1CaptureCoreNet32.dll`，SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。全新REA/Ghidra会话，只读二进制；未操作板端，未查询/写入任何猜测的CSR。

**结论：提供的四条文本确实存在，但没有恢复出引用它们的getter/setter。寄存器descriptor、门控、枚举及连接时是否设置，均仍未知。不能据这些字符串把一个猜测字段当作可只读验证供电/链路的真实状态，也不能据此要求先写字段才能打开CCD。**

## 精确定位与xref结果

| 文本 | file offset | 镜像VA | REA精确xref |
|---|---|---|---|
| Invalid hardware power returned from camera. | 0x3c63c8 | 0x103c75c8 | 空，证据02 |
| Hardware Power value is not supported. | 0x3c6428 | 0x103c7628 | 空，证据03 |
| Invalid hardware link returned from camera. | 0x3c6320 | 0x103c7520 | 空，证据04 |
| Hardware Link value is not supported. | 0x3c6378 | 0x103c7578 | 空，证据05 |

file offset→VA由当前PE section表计算，再由REA字符串inventory（证据06）确认一致。不能把file offset直接当分析地址。

另对整个原始DLL每个byte位置独立搜索这四个地址的LE DWORD：绝对VA、RVA、file offset三种编码均零命中。完整记录见`evidence/hardware-state/raw-pointer-scan.json`。这与REA空xref吻合，证明不是简单漏看一个普通PUSH地址引用；**不证明不存在任意计算/压缩/间接引用，更不证明这些文本一定属于可调用的当前功能**。

## 有界补查

- `search_procedures`正则Hardware/Power/Link无命名procedure命中（证据07）；原始native函数名大多缺失，所以不能当作功能不存在的证据。
- 字符串相邻的`LightPhaseData.cpp`（VA0x103c74e0）有多个真实xref（证据10）。最近的`0x1022e9d0`是版本字符串格式化函数（证据08），不是HardwareLink/Power getter；没有根据“相邻”给它绑定字段。
- 附近`0x1022ed10`（证据11）从已缓存相机对象读取一个DWORD并加锁，没有相机CSR读取；没有证据命名为HardwareLink/Power。
- 额外检索发现`Power source`、`kP1CameraProperty_PowerMode`、`External power supply`等其他literal。前两者也无xref；后两者的xref为0x1002293b/0x100228f7（证据12–15）。这些名称不能自动与HardwarePower等同，未用它们推导供电枚举或后背寄存器。

## 请求问题逐项结果

| 问题 | 本次证据状态 |
|---|---|
| 实际HardwarePower getter/setter及地址 | 未恢复；四条指定文本无调用入口 |
| HardwareLink getter/setter及地址 | 未恢复 |
| CSR group/offset、宽度、mask、descriptor | 未知；没有给出猜值 |
| capability门控/支持条件 | 未知；unsupported错误文本不等于门控逻辑 |
| 返回值枚举（例如供电不足/外部/1394，或连接类型） | 未知；没有根据英文名称造枚举 |
| 普通连接/采集时是否必设字段 | 未证实；不能证明必须设置，也不能证明通用write没有触及同一未知字段 |
| 能否现在只读判断后背供电/连接类型正确 | 不能从这批证据形成可执行、已验证的CSR读法 |
| 原厂打开CCD是否必须设置它 | 没有支持此结论的代码链 |

本轮已恢复的open/PNP/接收链可证明若干总线与相机初始化操作，但字段没有与具体descriptor关联时，不应用那些通用调用链给它补身份。下一条可信证据应是实际代码引用、支持属性表到getter映射，或相同版本的符号/明确寄存器定义；继续按陌生地址试读/试写不属于本次结论。

## 证据索引

全部新证据只写在`evidence/hardware-state`，包含完整REA结果与原始指针扫描。`xref=[]`是对该地址在Ghidra分析数据库中的有界观察，不是全程序功能不存在的证明。

- `02-power-invalid-xrefs.json` — `ev_254e1543299e6c10f5660a48e6d91d3f319ef3acf31ddab47ba7865d503515ec` — `{'address': '0x103c75c8'}`
- `03-power-unsupported-xrefs.json` — `ev_f193f54d23b99329d3b597a23acabec3d2e5a36895b4a86ea35a2f352dd7da7a` — `{'address': '0x103c7628'}`
- `04-link-invalid-xrefs.json` — `ev_51476284b5b8c03a209e39f348e74ef178cf05fd0d0361f0c4d69328db38c5f5` — `{'address': '0x103c7520'}`
- `05-link-unsupported-xrefs.json` — `ev_e6fea7c2bc5b274c3b85a5a5567a3396f7d8ae79ae14209846b5e7e9cd9a7dab` — `{'address': '0x103c7578'}`
- `06-hardware-strings.json` — `ev_824d0214520a602a87f4cb272db3a4d9a2d60befe08bb074668bee65d175b829` — `{'pattern': 'Hardware', 'mode': 'literal', 'case_sensitive': False}`
- `07-hardware-procedures.json` — `ev_ab9b84700bb59df7ac753f4b9a8d3106a3748102efdbf496c85cc827bd916457` — `{'pattern': 'Hardware|Power|Link', 'mode': 'regex', 'case_sensitive': False}`
- `08-adjacent-data-function.json` — `ev_dff7a9bc036b4c958847950defe8e07bdce7239eade2501dae0491463a8cd72f` — `{'procedure': '0x1022e9d0'}`
- `09-power-link-strings.json` — `ev_c8c3360e2c25a9d89e06797265669ae1dba60f46e3f74167c1c2446f2f325586` — `{'pattern': '[Pp]ower|[Ll]ink', 'mode': 'regex', 'case_sensitive': False}`
- `10-adjacent-source-path-xrefs.json` — `ev_f92a32d7ed622b217e81a4d4acb789791e2907fb721fdfa97cdcdf7a1f0ecf67` — `{'address': '0x103c74e0'}`
- `11-nearby-data-function.json` — `ev_c09e5fa6b71224527d48fdacc1c3672b6ea8d7660fbea33739a5e9ea123d2447` — `{'procedure': '0x1022ed20'}`
- `12-power-source-label-xrefs.json` — `ev_c0111cd39b1a2e4cc182c41653e642ed6c123f66f37aee33b1ef48caaafc12ce` — `{'address': '0x103a1948'}`
- `13-powermode-label-xrefs.json` — `ev_a85301feac301a430c262fe0aa37bd2e8c170001a7c1c4659e0814d094f0b668` — `{'address': '0x10396a58'}`
- `14-external-power-label-xrefs.json` — `ev_1ce21024188da5159e366f063a28131a218fdad30e4cdf591bbc60fb98457faa` — `{'address': '0x103c32b4'}`
- `15-external-power-short-label-xrefs.json` — `ev_93d361d9e7cc2b7dee55bc52680bc84d38489bfaece58dc02dcca9f2a9203bfc` — `{'address': '0x103c32e0'}`

清理记录：另一个`External power supply`标签xref落在很大的初始化代码区域，反编译未能在本次合理范围完成；只停止本次会话已核实的原生decompile子进程，保留失败记录`16-external-power-label-user.json`。未把它当作HardwarePower getter证据。随后`close_binary`成功（`17-close.json`），REA会话正常退出。四个指定literal的空xref及独立字节扫描结果均已在此次额外查询前完成，不受影响。
