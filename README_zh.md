# 小米 10S（`thyme`）— Linux 7.3.9 内核源码

[English](README.md) | [中文说明](README_zh.md)

本仓库为 **小米 10S（`thyme` / `M2102J2SC` / SM8250）** 的 **Linux 7.3.9** 主线适配内核最终源码方案（取自最新的 `android18/kernel` 目录，并附带 `out-73-ram` 配置至 `arch/arm64/configs/thyme_7.3.9_defconfig`）。

## 说明
- 已剔除编译产物（`out-*`、`*.o`、`*.ko`、`*.img`）及本地私有文件，保留纯净源码。
- 适合用于研究、复现与二次开发。

## 许可证
Linux 内核源码遵循 **GPL-2.0** 协议。
