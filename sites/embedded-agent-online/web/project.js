// Online project export. Only application scaffolding; no vendor SDK or credentials.
const SPL_BASE = {
  "Core/Inc/board.h": "#ifndef MWB_BOARD_H\n#define MWB_BOARD_H\n\n#include \"mwb_config.h\"\n\nvoid Board_Init(void);\nuint32_t Board_GetMs(void);\nvoid Board_DelayMs(uint32_t milliseconds);\nvoid Board_DelayUs(uint32_t microseconds);\nvoid Error_Handler(void);\n\n#endif /* MWB_BOARD_H */\n",
  "Core/Inc/mwb_config.h": "#ifndef MWB_CONFIG_H\n#define MWB_CONFIG_H\n\n/* STM32F103C8T6 / ST Standard Peripheral Library V3.5.0.\n * Clock: external 8 MHz crystal, PLL x9 = 72 MHz.\n * Change pins and application settings here, not in driver source. */\n#include \"stm32f10x.h\"\n#include <stdint.h>\n\n#define MWB_PERIOD_MS 500U\n\n#endif /* MWB_CONFIG_H */\n",
  "Core/Src/board.c": "/* board.c - 72 MHz clock, 1 ms tick and bounded microsecond delays. */\n#include \"board.h\"\n\nstatic volatile uint32_t s_milliseconds;\n\nvoid Board_Init(void)\n{\n    uint32_t timeout;\n    RCC_DeInit();\n    RCC_HSEConfig(RCC_HSE_ON);\n    if (RCC_WaitForHSEStartUp() != SUCCESS) {\n        Error_Handler(); /* Check external 8 MHz crystal / HSE_VALUE. */\n    }\n    FLASH_PrefetchBufferCmd(FLASH_PrefetchBuffer_Enable);\n    FLASH_SetLatency(FLASH_Latency_2);\n    RCC_HCLKConfig(RCC_SYSCLK_Div1);\n    RCC_PCLK1Config(RCC_HCLK_Div2);\n    RCC_PCLK2Config(RCC_HCLK_Div1);\n    RCC_PLLConfig(RCC_PLLSource_HSE_Div1, RCC_PLLMul_9);\n    RCC_PLLCmd(ENABLE);\n    timeout = 1000000U;\n    while (RCC_GetFlagStatus(RCC_FLAG_PLLRDY) == RESET) {\n        if (--timeout == 0U) { Error_Handler(); }\n    }\n    RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);\n    timeout = 1000000U;\n    while (RCC_GetSYSCLKSource() != 0x08U) {\n        if (--timeout == 0U) { Error_Handler(); }\n    }\n    SystemCoreClockUpdate();\n    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);\n    if (SysTick_Config(SystemCoreClock / 1000U) != 0U) { Error_Handler(); }\n    NVIC_SetPriority(SysTick_IRQn, 0U);\n    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;\n    DWT->CYCCNT = 0U;\n    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;\n    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO, ENABLE);\n    GPIO_PinRemapConfig(GPIO_Remap_SWJ_JTAGDisable, ENABLE); /* Keep SWD. */\n}\n\nvoid SysTick_Handler(void)\n{\n    ++s_milliseconds;\n}\n\nuint32_t Board_GetMs(void)\n{\n    return s_milliseconds;\n}\n\nvoid Board_DelayMs(uint32_t milliseconds)\n{\n    const uint32_t start = Board_GetMs();\n    while ((uint32_t)(Board_GetMs() - start) < milliseconds) { }\n}\n\nvoid Board_DelayUs(uint32_t microseconds)\n{\n    const uint32_t start = DWT->CYCCNT;\n    const uint32_t cycles = microseconds * (SystemCoreClock / 1000000U);\n    while ((uint32_t)(DWT->CYCCNT - start) < cycles) { }\n}\n\nvoid Error_Handler(void)\n{\n    __disable_irq();\n    while (1) { } /* Place a debugger breakpoint here. */\n}\n",
  "Keil/stm32f103c8.sct": "; STM32F103C8T6: 64 KiB Flash, 20 KiB SRAM. ARM Compiler 5 scatter file.\nLR_IROM1 0x08000000 0x00010000 {\n  ER_IROM1 0x08000000 0x00010000 {\n    *.o (RESET, +First)\n    *(InRoot$$Sections)\n    .ANY (+RO)\n  }\n  RW_IRAM1 0x20000000 0x00005000 {\n    .ANY (+RW +ZI)\n  }\n}\n",
  "setup_keil.ps1": "param(\n    [Parameter(Mandatory=$true)][string]$SplRoot,\n    [string]$CmsisRoot = ''\n)\n$ErrorActionPreference = 'Stop'\n$source = Join-Path $SplRoot 'Libraries'\nif (!(Test-Path -LiteralPath $source)) { $source = $SplRoot }\n$header = Join-Path $source 'STM32F10x_StdPeriph_Driver\\inc\\stm32f10x_gpio.h'\n$cmsis = Join-Path $source 'CMSIS\\CM3\\DeviceSupport\\ST\\STM32F10x\\stm32f10x.h'\n$dest = Join-Path $PSScriptRoot 'Libraries'\nif (Test-Path -LiteralPath $dest) { throw 'Libraries already exists. Reuse it or choose a clean export folder.' }\nif ((Test-Path -LiteralPath $header) -and (Test-Path -LiteralPath $cmsis)) {\n    Copy-Item -LiteralPath $source -Destination $dest -Recurse\n} else {\n    # Keil STM32F1xx_DFP packs contain the same SPL under Device/StdPeriph_Driver.\n    $device = Join-Path $SplRoot 'Device'\n    if (!(Test-Path -LiteralPath $device)) { $device = $SplRoot }\n    $packHeader = Join-Path $device 'StdPeriph_Driver\\inc\\stm32f10x_gpio.h'\n    if (!(Test-Path -LiteralPath $packHeader)) {\n        throw 'Expected an ST SPL package, Libraries directory, or STM32F1xx_DFP pack root.'\n    }\n    if (!$CmsisRoot) {\n        $packRoot = Split-Path (Split-Path (Split-Path $device -Parent) -Parent) -Parent\n        $arm = Join-Path (Split-Path $packRoot -Parent) 'ARM\\CMSIS'\n        if (Test-Path -LiteralPath $arm) {\n            $versions = Get-ChildItem -LiteralPath $arm -Directory | Sort-Object { [version]$_.Name } -Descending\n            foreach ($version in $versions) {\n                $candidate = Join-Path $version.FullName 'CMSIS\\Core\\Include'\n                if (Test-Path -LiteralPath (Join-Path $candidate 'core_cm3.h')) { $CmsisRoot = $candidate; break }\n            }\n        }\n    }\n    if (!(Test-Path -LiteralPath (Join-Path $CmsisRoot 'core_cm3.h'))) {\n        throw 'Pass -CmsisRoot with the CMSIS/Core/Include directory containing core_cm3.h.'\n    }\n    $deviceDest = Join-Path $dest 'CMSIS\\CM3\\DeviceSupport\\ST\\STM32F10x'\n    $coreDest = Join-Path $dest 'CMSIS\\CM3\\CoreSupport'\n    New-Item -ItemType Directory -Path $deviceDest,$coreDest -Force | Out-Null\n    Copy-Item -LiteralPath (Join-Path $device 'StdPeriph_Driver') -Destination (Join-Path $dest 'STM32F10x_StdPeriph_Driver') -Recurse\n    Get-ChildItem -LiteralPath (Join-Path $device 'Include') -File | Copy-Item -Destination $deviceDest\n    Copy-Item -LiteralPath (Join-Path $device 'Source\\system_stm32f10x.c') -Destination $deviceDest\n    $startupDest = Join-Path $deviceDest 'startup\\arm'\n    New-Item -ItemType Directory -Path $startupDest -Force | Out-Null\n    Copy-Item -LiteralPath (Join-Path $device 'Source\\ARM\\startup_stm32f10x_md.s') -Destination $startupDest\n    Get-ChildItem -LiteralPath $CmsisRoot -File | Copy-Item -Destination $coreDest\n}\nWrite-Host 'ST SPL and CMSIS copied. Open Keil\\MiniEmbedBuddy.uvprojx, then Build (F7).'\n"
};
const KEIL_PREFIX = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Project xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xsi:noNamespaceSchemaLocation=\"project_projx.xsd\">\n  <SchemaVersion>2.1</SchemaVersion><Header>MiniEmbedBuddy STM32F103 SPL</Header>\n  <Targets><Target><TargetName>STM32F103C8T6_SPL</TargetName>\n    <ToolsetNumber>0x4</ToolsetNumber><ToolsetName>ARM-ADS</ToolsetName>\n    <TargetOption><TargetCommonOption>\n      <Device>STM32F103C8</Device><Vendor>STMicroelectronics</Vendor>\n      <Cpu>IRAM(0x20000000,0x5000) IROM(0x08000000,0x10000) CLOCK(8000000) CPUTYPE(\"Cortex-M3\")</Cpu>\n      <OutputDirectory>.\\Objects\\</OutputDirectory><OutputName>MiniEmbedBuddy</OutputName>\n      <CreateExecutable>1</CreateExecutable><CreateHexFile>1</CreateHexFile><DebugInformation>1</DebugInformation>\n      <ListingPath>.\\Listings\\</ListingPath>\n    </TargetCommonOption><TargetArmAds><ArmAdsMisc>\n      <AdsCpuType>\"Cortex-M3\"</AdsCpuType><mOS>0</mOS><uocRom>0</uocRom><uocRam>0</uocRam>\n      <hadIROM>1</hadIROM><hadIRAM>1</hadIRAM><hadXRAM>0</hadXRAM><uocXRam>0</uocXRam>\n      <hadIRAM2>0</hadIRAM2><hadIROM2>0</hadIROM2><StupSel>8</StupSel><useUlib>0</useUlib>\n      <EndSel>0</EndSel><RoSelD>3</RoSelD><RwSelD>3</RwSelD><CodeSel>0</CodeSel>\n      <Ir1Chk>1</Ir1Chk><Im1Chk>1</Im1Chk><OnChipMemories>\n      <IRAM><Type>0</Type><StartAddress>0x20000000</StartAddress><Size>0x5000</Size></IRAM>\n      <IROM><Type>1</Type><StartAddress>0x08000000</StartAddress><Size>0x10000</Size></IROM>\n    </OnChipMemories></ArmAdsMisc><Cads>\n      <interw>1</interw><Optim>1</Optim><oTime>0</oTime><SplitLS>0</SplitLS><OneElfS>1</OneElfS>\n      <Strict>0</Strict><EnumInt>0</EnumInt><PlainCh>0</PlainCh><Ropi>0</Ropi><Rwpi>0</Rwpi>\n      <wLevel>2</wLevel><uThumb>0</uThumb><uSurpInc>0</uSurpInc><uC99>1</uC99><uGnu>0</uGnu>\n      <useXO>0</useXO><v6Lang>0</v6Lang><v6LangP>0</v6LangP><vShortEn>0</vShortEn><vShortWch>0</vShortWch>\n      <v6Lto>0</v6Lto><v6WtE>0</v6WtE><v6Rtti>0</v6Rtti><VariousControls><MiscControls></MiscControls>\n      <Define>USE_STDPERIPH_DRIVER,STM32F10X_MD,HSE_VALUE=8000000</Define>\n      <Undefine></Undefine>\n      <IncludePath>..\\Core\\Inc;..\\Libraries\\CMSIS\\CM3\\CoreSupport;..\\Libraries\\CMSIS\\CM3\\DeviceSupport\\ST\\STM32F10x;..\\Libraries\\STM32F10x_StdPeriph_Driver\\inc</IncludePath>\n    </VariousControls></Cads><Aads>\n      <interw>1</interw><Ropi>0</Ropi><Rwpi>0</Rwpi><thumb>0</thumb><SplitLS>0</SplitLS><SwStkChk>0</SwStkChk>\n      <NoWarn>0</NoWarn><uSurpInc>0</uSurpInc><useXO>0</useXO><ClangAsOpt>1</ClangAsOpt>\n      <VariousControls><MiscControls></MiscControls><Define></Define><Undefine></Undefine><IncludePath></IncludePath></VariousControls>\n    </Aads><LDads><umfTarg>0</umfTarg><Ropi>0</Ropi><Rwpi>0</Rwpi><noStLib>0</noStLib><RepFail>1</RepFail><useFile>1</useFile>\n      <TextAddressRange>0x08000000</TextAddressRange><DataAddressRange>0x20000000</DataAddressRange><pXoBase></pXoBase>\n      <ScatterFile>.\\stm32f103c8.sct</ScatterFile><IncludeLibs></IncludeLibs><IncludeLibsPath></IncludeLibsPath>\n      <Misc></Misc><LinkerInputFile></LinkerInputFile><DisabledWarnings></DisabledWarnings>\n    </LDads></TargetArmAds></TargetOption>\n";

export const LIMITS = Object.freeze({files:100, generated:24, file:128*1024, total:2*1024*1024, archive:4*1024*1024});
const encoder = new TextEncoder();
const utf8 = value => typeof value === 'string' ? encoder.encode(value) : value instanceof Uint8Array ? value : new Uint8Array(value);
const decoder = new TextDecoder('utf-8', {fatal:true});
const basicMain = '#include "board.h"\n\nint main(void)\n{\n    GPIO_InitTypeDef gpio;\n    Board_Init();\n    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOC, ENABLE);\n    GPIO_StructInit(&gpio);\n    gpio.GPIO_Pin = GPIO_Pin_13;\n    gpio.GPIO_Mode = GPIO_Mode_Out_PP;\n    gpio.GPIO_Speed = GPIO_Speed_2MHz;\n    GPIO_Init(GPIOC, &gpio);\n    while (1) {\n        GPIO_ResetBits(GPIOC, GPIO_Pin_13);\n        Board_DelayMs(500U);\n        GPIO_SetBits(GPIOC, GPIO_Pin_13);\n        Board_DelayMs(500U);\n    }\n}\n';
const arduinoMain = '// Arduino Uno: onboard LED.\nvoid setup() { pinMode(LED_BUILTIN, OUTPUT); }\nvoid loop() {\n    digitalWrite(LED_BUILTIN, HIGH);\n    delay(500);\n    digitalWrite(LED_BUILTIN, LOW);\n    delay(500);\n}\n';

export function validPath(path) {
  return typeof path === 'string' && path.length > 0 && encoder.encode(path).length <= 240 &&
    !/[\\\u0000-\u001f\u007f:<>"|?*]/u.test(path) && !path.startsWith('/') &&
    path.split('/').every(part => part && part !== '.' && part !== '..' && !/[. ]$/.test(part) &&
      !/^(con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|$)/i.test(part) && !/^\.git(?:$|ignore$)/i.test(part));
}
function textFiles(files) {
  if (!files || typeof files !== 'object' || Array.isArray(files)) throw new Error('工程文件格式错误');
  const names = new Set();
  const result = Object.create(null);
  let total=0;
  const entries=Object.entries(files);
  if (entries.length > LIMITS.files) throw new Error('工程文件不能超过100个');
  for (const [path, content] of entries) {
    if (!validPath(path)) throw new Error('非法工程路径：'+path);
    const key=path.normalize('NFC').toLowerCase();
    if (names.has(key)) throw new Error('工程存在重复路径：'+path);
    names.add(key);
    if (typeof content !== 'string') throw new Error('工程只支持UTF-8源码和文本文件：'+path);
    const size=encoder.encode(content).length;
    if (size>LIMITS.file) throw new Error('单个文件不能超过128KB：'+path);
    total+=size;
    if (total>LIMITS.total) throw new Error('工程总大小不能超过2MB');
    result[path]=content;
  }
  return result;
}
function xml(value) { return value.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;').replace(/'/g,'&apos;'); }
function splDrivers(files) {
  const body=Object.entries(files).filter(([p])=>/\.(c|h)$/i.test(p)).map(([,s])=>s).join('\n');
  const names=new Set(['gpio','rcc','flash']);
  const prefixes={adc:'ADC_',bkp:'BKP_',can:'CAN_',cec:'CEC_',crc:'CRC_',dac:'DAC_',dbgmcu:'DBGMCU_',dma:'DMA_',exti:'EXTI_',fsmc:'FSMC_',i2c:'I2C_',iwdg:'IWDG_',pwr:'PWR_',rtc:'RTC_',sdio:'SDIO_',spi:'SPI_',tim:'TIM_',usart:'USART_',wwdg:'WWDG_'};
  for (const [name,prefix] of Object.entries(prefixes)) {
    if (body.includes('stm32f10x_'+name+'.h') || body.includes(prefix)) names.add(name);
  }
  return [...names].sort();
}
function confHeader(drivers) {
  return '#ifndef STM32F10X_CONF_H\n#define STM32F10X_CONF_H\n'+
    drivers.map(x=>'#include "stm32f10x_'+x+'.h"').join('\n')+'\n#include "misc.h"\n#define assert_param(expr) ((void)0)\n#endif\n';
}
function keilProject(files, drivers) {
  const app=Object.keys(files).filter(p=>/\.(c|cpp)$/i.test(p) && !p.startsWith('Libraries/')).sort();
  const inc=[...new Set(['Core/Inc',...Object.keys(files).filter(p=>/\.(h|hpp)$/i.test(p)).map(p=>p.includes('/') ? p.slice(0,p.lastIndexOf('/')) : '.')])];
  const include=inc.map(p=>p==='.' ? '..' : '..\\'+p.replaceAll('/','\\')).concat([
    '..\\Libraries\\CMSIS\\CM3\\CoreSupport','..\\Libraries\\CMSIS\\CM3\\DeviceSupport\\ST\\STM32F10x','..\\Libraries\\STM32F10x_StdPeriph_Driver\\inc']).join(';');
  const entry=(path,type=1)=>'<File><FileName>'+xml(path.split('/').pop())+'</FileName><FileType>'+type+'</FileType><FilePath>'+xml('..\\'+path.replaceAll('/','\\'))+'</FilePath></File>';
  const vendor=drivers.map(d=>'Libraries/STM32F10x_StdPeriph_Driver/src/stm32f10x_'+d+'.c').concat([
    'Libraries/STM32F10x_StdPeriph_Driver/src/misc.c',
    'Libraries/CMSIS/CM3/DeviceSupport/ST/STM32F10x/system_stm32f10x.c']);
  const startup='Libraries/CMSIS/CM3/DeviceSupport/ST/STM32F10x/startup/arm/startup_stm32f10x_md.s';
  const prefix=KEIL_PREFIX.replace(/<IncludePath>[^<]*<\/IncludePath>/,()=>'<IncludePath>'+xml(include)+'</IncludePath>');
  return prefix+'    <Groups><Group><GroupName>Application and BSP</GroupName><Files>\n'+app.map(p=>entry(p,/\.cpp$/i.test(p)?8:1)).join('\n')+
    '\n</Files></Group><Group><GroupName>ST SPL and CMSIS - run setup_keil.ps1</GroupName><Files>\n'+vendor.map(p=>entry(p)).join('\n')+'\n'+entry(startup,2)+
    '\n</Files></Group></Groups></Target></Targets></Project>\n';
}
function integrationReadme(platform,request) {
  const common='\n\n## 在线版交付说明\n\n原始需求：\n\n'+(request||'新建基础工程')+'\n\n在线版仅生成、编辑和导出源码，不执行目标编译、链接、烧录或真机测试。BUILD_STATUS.md记录本次验证范围。请检查模型输出、接线、电压、外设资源及异常路径。\n';
  if (platform==='arduino') return common+'\n### Arduino IDE\n\n打开 EmbeddedAgent/EmbeddedAgent.ino，安装代码引用的第三方库，选择 Arduino Uno 与实际端口，再执行验证和上传。新增驱动与草图放在同一目录；如需其他开发板，请按实际引脚和平台API调整。\n';
  return common+'\n### STM32F103C8T6 / Keil 标准库\n\n假设板型STM32F103C8T6，外部8MHz晶振，系统72MHz。board.c提供Board_Init、Board_GetMs、Board_DelayMs、Board_DelayUs、Error_Handler及SysTick_Handler，业务模块不要重复实现。\n\n1. 准备ST STM32F10x Standard Peripheral Library V3.5.0，或Keil STM32F1xx_DFP安装包及ARM CMSIS。此导出不包含厂商SDK。\n2. 在导出根目录运行PowerShell： ./setup_keil.ps1 -SplRoot "你的SPL解压目录"。如使用DFP包，另加 -CmsisRoot "CMSIS/Core/Include目录"。脚本会复制所需官方库，不会删除原始安装。\n3. 打开 Keil/MiniEmbedBuddy.uvprojx，选择ARM Compiler 5，按F7编译链接。配置Flash下载算法STM32F10x 64KB和实际SWD调试器。\n4. 工程含源文件分组、头文件搜索目录、标准库依赖、启动文件及64KB Flash/20KB RAM散装文件。新增或编辑源码后重新导出，以更新自动推导的驱动依赖。\n5. 在实际板上检查时钟、外设引脚、串口输出和错误处理，再烧录测试。\n';
}
function relocateArduino(files) {
  const result=Object.create(null), names=new Set();
  const sketches=Object.keys(files).filter(p=>/\.ino$/i.test(p));
  if (sketches.length>1) throw new Error('Arduino工程只支持一个主草图，请合并其余.ino内容');
  for (const path of Object.keys(files)) {
    const base=path.split('/').pop();
    const target=/\.ino$/i.test(path)?'EmbeddedAgent/EmbeddedAgent.ino':/\.(c|h|cpp|hpp)$/i.test(path)?'EmbeddedAgent/'+base:path;
    if (names.has(target.toLowerCase())) throw new Error('Arduino扁平化后文件重名：'+path);
    names.add(target.toLowerCase());
    if (Object.hasOwn(result,target)) throw new Error('Arduino文件重名：'+target);
    result[target]=files[path];
  }
  const codeNames=new Set(Object.keys(files).filter(p=>/\.(c|h|cpp|hpp)$/i.test(p)));
  for (const path of Object.keys(result)) {
    if (!/\.(ino|c|h|cpp|hpp)$/i.test(path)) continue;
    result[path]=result[path].replace(/(#\s*include\s*")([^"\n]+)(")/g,(all,start,include,end)=> {
      const base=include.replaceAll('\\','/').split('/').pop();
      const candidates=[...codeNames].filter(p=>p.split('/').pop()===base);
      return candidates.length===1 ? start+base+end : all;
    });
  }
  return result;
}

export function packageProject({platform='stm32',mcu,files={},request=''}={}) {
  if (!['stm32','arduino'].includes(platform)) throw new Error('在线版支持STM32标准库和Arduino Uno');
  if (mcu && !['STM32F103C8T6','STM32F103C8','ATmega328P','Arduino Uno'].includes(mcu)) throw new Error('此在线脚手架仅支持STM32F103C8T6或Arduino Uno');
  let out=textFiles(files);
  const code=Object.entries(out).filter(([p])=>/\.(c|h|cpp|hpp|ino)$/i.test(p)).map(([,s])=>s).join('\n');
  if (platform==='stm32') {
    // Missing entry points remain missing; application requirements never become an LED template here.
    for (const [path,content] of Object.entries(SPL_BASE)) if (!Object.hasOwn(out,path)) out[path]=content;
    const drivers=splDrivers(out);
    out['Core/Inc/stm32f10x_conf.h']=confHeader(drivers);
    out['Keil/MiniEmbedBuddy.uvprojx']=keilProject(out,drivers);
  } else {
    if (/\bint\s+main\s*\(/.test(code)) throw new Error('Arduino草图请使用setup/loop，不要定义main');
    out=relocateArduino(out);
  }
  out['README.md']=(out['README.md']||'# 嵌入式单片机工程辅助Agent\n').split('\n\n## 在线版交付说明\n')[0]+integrationReadme(platform,request);
  out['BUILD_STATUS.md']='# 验证状态\n\n- 源码路径、文件大小和框架：由网页静态检查。\n- 目标编译、链接与HEX：未执行。\n- 烧录、传感器和硬件验证：未执行。\n- 请按README在Keil或Arduino IDE完成验证后使用。\n';
  out['project_manifest.json']=JSON.stringify({product:'嵌入式单片机工程辅助Agent',edition:'online',platform,mcu:platform==='stm32'?'STM32F103C8T6':'ATmega328P',framework:platform==='stm32'?'spl':'arduino',verification:'source-only',files:[...new Set([...Object.keys(out),'project_manifest.json'])].sort()},null,2)+'\n';
  for (const p of Object.keys(out)) if (!out[p].endsWith('\n')) out[p]+='\n';
  return textFiles(out);
}
export function scaffold(platform='stm32') {
  return packageProject({platform,files:platform==='arduino'?{'EmbeddedAgent/EmbeddedAgent.ino':arduinoMain}:{'Core/Src/main.c':basicMain},request:'新建基础LED闪烁工程，可编辑后重新导出。'});
}
export function validateProject(files,platform='stm32') {
  const errors=[]; let checked;
  try { checked=textFiles(files); } catch(error) { return [error.message]; }
  const bodies=Object.entries(checked).filter(([p])=>/\.(c|h|cpp|hpp|ino)$/i.test(p));
  const code=bodies.map(([,s])=>s.replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g,'')).join('\n');
  if (!Object.keys(checked).some(p=>/^README\.md$/i.test(p))) errors.push('缺少README.md说明文件');
  if (platform==='stm32') {
    if (!bodies.some(([p,s])=>/\.(c|cpp)$/i.test(p) && /\bint\s+main\s*\([^)]*\)\s*\{/.test(s))) errors.push('缺少STM32主程序main实现');
    if (/\bHAL_[A-Za-z0-9_]+|stm32f\dxx_hal/i.test(code)) errors.push('STM32要求SPL标准库，不能混入HAL');
    for (const fn of ['main','Board_Init','Error_Handler','SysTick_Handler','SystemClock_Config']) {
      const re=new RegExp('\\b'+fn+'\\s*\\([^)]*\\)\\s*\\{','g');
      if ([...code.matchAll(re)].length>1) errors.push(fn+'存在重复定义');
    }
  } else if (platform==='arduino') {
    const ino=bodies.filter(([p])=>/\.ino$/i.test(p));
    if (ino.length!==1 || !/\bvoid\s+setup\s*\([^)]*\)\s*\{/.test(ino[0]?.[1]||'') || !/\bvoid\s+loop\s*\([^)]*\)\s*\{/.test(ino[0]?.[1]||'')) errors.push('Arduino需要一个含setup和loop实现的.ino草图');
    if (ino.length===1) {const path=ino[0][0],parts=path.split('/'); if(parts.length<2 || parts.at(-1)!==parts.at(-2)+'.ino') errors.push('Arduino草图目录名必须与.ino文件同名');}
  } else errors.push('不支持的平台');
  return errors;
}

const CRC_TABLE=Uint32Array.from({length:256},(_,n)=>{let c=n;for(let k=0;k<8;k++)c=c&1?0xedb88320^(c>>>1):c>>>1;return c>>>0;});
export function crc32(bytes) { let crc=0xffffffff; for(const byte of bytes)crc=CRC_TABLE[(crc^byte)&255]^(crc>>>8);return (crc^0xffffffff)>>>0; }
function joinBytes(parts) { const out=new Uint8Array(parts.reduce((n,p)=>n+p.length,0)); let at=0;for(const p of parts){out.set(p,at);at+=p.length;}return out; }
function header(size,values) {const bytes=new Uint8Array(size),view=new DataView(bytes.buffer);for(const [off,value,width] of values)width===4?view.setUint32(off,value,true):view.setUint16(off,value,true);return bytes;}
export function makeZip(files) {
  const input=textFiles(files),local=[],central=[];let offset=0;
  for(const [path,content] of Object.entries(input)){
    const name=utf8(path),data=utf8(content),crc=crc32(data);
    const head=header(30,[[0,0x04034b50,4],[4,20,2],[6,0x800,2],[14,crc,4],[18,data.length,4],[22,data.length,4],[26,name.length,2]]);
    const record=header(46,[[0,0x02014b50,4],[4,20,2],[6,20,2],[8,0x800,2],[16,crc,4],[20,data.length,4],[24,data.length,4],[28,name.length,2],[42,offset,4]]);
    local.push(head,name,data);central.push(record,name);offset+=head.length+name.length+data.length;
  }
  const directory=joinBytes(central),count=Object.keys(input).length;
  return joinBytes([...local,directory,header(22,[[0,0x06054b50,4],[8,count,2],[10,count,2],[12,directory.length,4],[16,offset,4]])]);
}
async function inflateLimited(bytes,expected) {
  if (typeof DecompressionStream==='undefined') throw new Error('此浏览器不支持压缩ZIP，请解压后导入文件夹或使用Chrome/Edge');
  let stream;
  try { stream=new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate-raw')); }
  catch { throw new Error('此浏览器不支持Deflate ZIP，请解压后导入文件夹'); }
  const reader=stream.getReader(),parts=[];let total=0;
  try {
    while(true){const {done,value}=await reader.read();if(done)break;total+=value.length;if(total>expected || total>LIMITS.file){await reader.cancel();throw new Error('ZIP解压大小超过声明或128KB限制');}parts.push(value);}
  } finally {reader.releaseLock();}
  if(total!==expected)throw new Error('ZIP解压大小与目录记录不一致');
  return joinBytes(parts);
}
export async function readZip(buffer) {
  const bytes=utf8(buffer);
  if(bytes.byteLength>LIMITS.archive)throw new Error('ZIP文件不能超过4MB');
  const v=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
  const has=(off,n)=>Number.isInteger(off)&&off>=0&&off+n<=bytes.length;
  let end=-1;
  for(let p=bytes.length-22;p>=Math.max(0,bytes.length-65557);p--)if(v.getUint32(p,true)===0x06054b50&&has(p,22)&&p+22+v.getUint16(p+20,true)===bytes.length){end=p;break;}
  if(end<0)throw new Error('无效ZIP：找不到结束目录');
  if(v.getUint16(end+4,true)!==0||v.getUint16(end+6,true)!==0)throw new Error('不支持分卷ZIP');
  const count=v.getUint16(end+10,true),diskCount=v.getUint16(end+8,true),dirSize=v.getUint32(end+12,true);let at=v.getUint32(end+16,true);
  if(count!==diskCount||count>LIMITS.files||!has(at,dirSize)||at+dirSize!==end)throw new Error('ZIP目录数量或大小错误，最多100项');
  const dirStart=at,result=Object.create(null),names=new Set(),ranges=[];let total=0;
  for(let i=0;i<count;i++){
    if(!has(at,46)||v.getUint32(at,true)!==0x02014b50)throw new Error('ZIP中央目录损坏');
    const flag=v.getUint16(at+8,true),method=v.getUint16(at+10,true),crc=v.getUint32(at+16,true),packed=v.getUint32(at+20,true),size=v.getUint32(at+24,true);
    const nameLen=v.getUint16(at+28,true),extra=v.getUint16(at+30,true),comment=v.getUint16(at+32,true),disk=v.getUint16(at+34,true),attrs=v.getUint32(at+38,true),local=v.getUint32(at+42,true);
    if(!has(at+46,nameLen+extra+comment))throw new Error('ZIP文件名损坏');
    let path;try{path=decoder.decode(bytes.subarray(at+46,at+46+nameLen));}catch{throw new Error('ZIP路径必须是UTF-8');}
    at+=46+nameLen+extra+comment;
    if(flag&1 || disk || ![0,8].includes(method) || ((attrs>>>16)&0xf000)===0xa000)throw new Error('不支持加密、链接或特殊压缩ZIP');
    const directory=path.endsWith('/'),safe=directory?path.slice(0,-1):path;
    if(!validPath(safe))throw new Error('ZIP包含非法路径：'+path);
    const key=safe.normalize('NFC').toLowerCase();if(names.has(key))throw new Error('ZIP包含重复路径：'+path);names.add(key);
    if(size>LIMITS.file||packed>LIMITS.archive||(total+=size)>LIMITS.total)throw new Error('ZIP解压内容超过文件或总大小限制');
    if(!has(local,30)||v.getUint32(local,true)!==0x04034b50)throw new Error('ZIP本地文件头损坏');
    const localFlag=v.getUint16(local+6,true),localMethod=v.getUint16(local+8,true),localName=v.getUint16(local+26,true),localExtra=v.getUint16(local+28,true),start=local+30+localName+localExtra;
    if(localFlag!==flag||localMethod!==method||!has(local+30,localName+localExtra)||decoder.decode(bytes.subarray(local+30,local+30+localName))!==path||!has(start,packed)||start+packed>dirStart)throw new Error('ZIP本地文件头与目录不一致');
    if(ranges.some(([a,b])=>local<b&&start+packed>a))throw new Error('ZIP文件范围重叠');ranges.push([local,start+packed]);
    if(directory){if(size||packed)throw new Error('ZIP目录不应含文件正文');continue;}
    if(method===0&&packed!==size)throw new Error('ZIP存储大小不一致');
    const data=method===0?bytes.slice(start,start+packed):await inflateLimited(bytes.subarray(start,start+packed),size);
    if(crc32(data)!==crc)throw new Error('ZIP校验失败：'+path);
    try{result[path]=decoder.decode(data);}catch{throw new Error('ZIP仅支持UTF-8源码和文本，请移除二进制文件：'+path);}
  }
  if(at!==dirStart+dirSize)throw new Error('ZIP目录长度不一致');
  return textFiles(result);
}
