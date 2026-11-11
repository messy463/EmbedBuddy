# 示例 STM32F103 工程（用于「导入现有工程 → AI 修改」验收）

一个结构清晰的 STM32F103C8T6 工程，使用 STM32F1 HAL：

```
CMakeLists.txt              构建配置
STM32F103C8T6.ioc           CubeMX 工程配置
Core/Inc/main.h             主头文件
Core/Inc/led.h              LED 驱动接口
Core/Src/main.c             应用入口（LED 闪烁，500ms）
Core/Src/led.c              LED 驱动实现（PC13）
```

## 现有功能

- 系统时钟 72MHz（HSE 8MHz × 9）
- 板载 LED（PC13，低电平点亮）每 500ms 翻转一次

## 构建

工程由 MiniEmbedBuddy 的构建引擎（arm-none-eabi-gcc + STM32CubeF1）编译验证，
启动文件、链接脚本与 HAL 配置由构建系统按 MCU 自动补齐。
