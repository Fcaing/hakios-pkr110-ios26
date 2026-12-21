#!/usr/bin/env python3
"""
generate_guide_pdf.py — Generate the illustrated bilingual/Chinese HTML & PDF guide
for hakios-pkr110-ios26 (OnePlus Ace 5 Pro / pkr110 / SM8750 iOS 26.6.2 Stage 58i).

Outputs:
  Documentation/PKR110-iOS26-Guide.html  (intermediate, removed unless --keep-html)
  Documentation/PKR110-iOS26-Guide.pdf   (rendered via Windows Edge headless or Chromium)

Usage:
  python3 Documentation/generate_guide_pdf.py [--out Documentation/PKR110-iOS26-Guide.pdf] [--keep-html]
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

HTML_CONTENT = r"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8" />
<title>一加 Ace 5 Pro (pkr110) 移植 iOS 26.6.2 完整指南与风险声明</title>
<style>
  @page {
    size: A4;
    margin: 13mm 13mm 15mm 13mm;
  }
  * { box-sizing: border-box; }
  body {
    font-family: "Microsoft YaHei", "Noto Sans SC", "Segoe UI", Arial, sans-serif;
    color: #182230;
    line-height: 1.52;
    font-size: 9.6pt;
    margin: 0;
    padding: 0;
    background: #ffffff;
  }
  .cover {
    background: linear-gradient(135deg, #0f172a 0%, #1e293b 55%, #0c4a6e 100%);
    color: #f8fafc;
    border-radius: 10px;
    padding: 26px 28px 22px 28px;
    margin-bottom: 14px;
    border: 1px solid #334155;
  }
  .badge-row {
    margin-bottom: 10px;
  }
  .badge {
    display: inline-block;
    font-size: 7.8pt;
    font-weight: 700;
    letter-spacing: 0.4px;
    padding: 3px 9px;
    border-radius: 999px;
    margin-right: 6px;
    background: #0ea5e9;
    color: #082f49;
  }
  .badge.warn {
    background: #f59e0b;
    color: #451a03;
  }
  .badge.dark {
    background: rgba(255,255,255,0.14);
    color: #e2e8f0;
    border: 1px solid rgba(255,255,255,0.22);
  }
  h1.title {
    font-size: 20pt;
    margin: 6px 0 6px 0;
    line-height: 1.24;
    color: #ffffff;
  }
  p.subtitle {
    margin: 0 0 14px 0;
    font-size: 10.5pt;
    color: #cbd5e1;
  }
  .meta-grid {
    display: table;
    width: 100%;
    border-collapse: collapse;
    margin-top: 8px;
    border-top: 1px solid rgba(255,255,255,0.18);
    padding-top: 10px;
  }
  .meta-cell {
    display: table-cell;
    width: 25%;
    padding-top: 8px;
    font-size: 8.2pt;
    color: #e2e8f0;
  }
  .meta-cell strong {
    display: block;
    color: #7dd3fc;
    font-size: 7.4pt;
    text-transform: uppercase;
    margin-bottom: 2px;
  }
  .alert {
    border-radius: 8px;
    padding: 10px 14px;
    margin: 10px 0 14px 0;
    font-size: 9pt;
    page-break-inside: avoid;
  }
  .alert-danger {
    background: #fef2f2;
    border: 1px solid #fecaca;
    border-left: 4px solid #dc2626;
    color: #7f1d1d;
  }
  .alert-info {
    background: #eff6ff;
    border: 1px solid #bfdbfe;
    border-left: 4px solid #2563eb;
    color: #1e3a8a;
  }
  .alert-warn {
    background: #fffbeb;
    border: 1px solid #fde68a;
    border-left: 4px solid #d97706;
    color: #78350f;
  }
  h2 {
    font-size: 12.6pt;
    color: #0f172a;
    margin: 16px 0 8px 0;
    padding-bottom: 4px;
    border-bottom: 2px solid #0ea5e9;
    page-break-after: avoid;
  }
  h2 .num {
    display: inline-block;
    background: #0f172a;
    color: #38bdf8;
    font-size: 9pt;
    font-weight: 700;
    padding: 1px 7px;
    border-radius: 4px;
    margin-right: 6px;
    vertical-align: 1px;
  }
  h3 {
    font-size: 10pt;
    color: #0c4a6e;
    margin: 10px 0 5px 0;
    page-break-after: avoid;
  }
  p { margin: 5px 0 7px 0; }
  code {
    font-family: Consolas, "Cascadia Mono", "Courier New", monospace;
    font-size: 8.3pt;
    background: #f1f5f9;
    color: #0f172a;
    padding: 1px 4px;
    border-radius: 3px;
    border: 1px solid #e2e8f0;
  }
  pre {
    background: #0f172a;
    color: #e2e8f0;
    padding: 8px 11px;
    border-radius: 6px;
    font-family: Consolas, "Cascadia Mono", "Courier New", monospace;
    font-size: 8pt;
    line-height: 1.45;
    overflow-x: hidden;
    margin: 6px 0 8px 0;
    page-break-inside: avoid;
  }
  table {
    width: 100%;
    border-collapse: collapse;
    margin: 6px 0 10px 0;
    font-size: 8.3pt;
    page-break-inside: avoid;
  }
  th {
    background: #0f172a;
    color: #f8fafc;
    text-align: left;
    padding: 5.5px 7px;
    font-weight: 600;
    border: 1px solid #1e293b;
  }
  td {
    padding: 5px 7px;
    border: 1px solid #cbd5e1;
    vertical-align: top;
  }
  tr:nth-child(even) td { background: #f8fafc; }
  .svg-card {
    background: #f8fafc;
    border: 1px solid #cbd5e1;
    border-radius: 8px;
    padding: 10px 10px 6px 10px;
    margin: 8px 0 12px 0;
    text-align: center;
    page-break-inside: avoid;
  }
  .svg-cap {
    font-size: 8pt;
    color: #475569;
    margin-top: 4px;
    font-weight: 600;
  }
  .st-ok { color: #15803d; font-weight: 700; }
  .st-part { color: #b45309; font-weight: 700; }
  .st-no { color: #b91c1c; font-weight: 700; }
  .sev-crit { background: #fee2e2; color: #991b1b; font-weight: 700; }
  .sev-high { background: #ffedd5; color: #9a3412; font-weight: 700; }
  .sev-med { background: #fef9c3; color: #854d0e; font-weight: 700; }
  .page-break { page-break-before: always; }
  .step-box {
    border: 1px solid #cbd5e1;
    border-left: 4px solid #0ea5e9;
    border-radius: 6px;
    padding: 7px 10px;
    margin: 6px 0;
    background: #ffffff;
    page-break-inside: avoid;
  }
  .step-box .sh {
    font-weight: 700;
    color: #0c4a6e;
    font-size: 9.2pt;
    margin-bottom: 2px;
  }
  .footer-note {
    margin-top: 14px;
    padding-top: 8px;
    border-top: 1px solid #cbd5e1;
    font-size: 7.8pt;
    color: #64748b;
    text-align: center;
  }
</style>
</head>
<body>

<div class="cover">
  <div class="badge-row">
    <span class="badge">STAGE 58i FINAL ARCHIVE</span>
    <span class="badge dark">SOURCE-ONLY REPO</span>
    <span class="badge warn">HIGH-RISK EXPERIMENTAL</span>
  </div>
  <h1 class="title">一加 Ace 5 Pro (pkr110) 移植 iOS 26.6.2<br/>完整操作演示指南与风险免责说明</h1>
  <p class="subtitle">hakios-pkr110-ios26 · Windows 一键构建 / GPT 备份与缩容 / IPSW 解密 / UEFI 构建 / RAM-boot 与原厂还原全流程</p>
  <div class="meta-grid">
    <div class="meta-cell"><strong>目标设备</strong>OnePlus Ace 5 Pro (pkr110)<br/>Snapdragon 8 Elite (SM8750)</div>
    <div class="meta-cell"><strong>移植系统</strong>iOS 26.6.2 (23G90)<br/>XNU 12377.121.6 ARM64</div>
    <div class="meta-cell"><strong>仓库地址</strong>github.com/Fcaing/<br/>hakios-pkr110-ios26</div>
    <div class="meta-cell"><strong>安全原则</strong>永不动 boot_a 原厂安卓<br/>优先 RAM-boot 无损测试</div>
  </div>
</div>

<div class="alert alert-danger">
  <strong>最高风险提示：</strong>在运行 <code>partition-ios.cmd</code>（缩容安卓 userdata）或 <code>restore-stock.cmd</code>（还原原厂 GPT）前，请务必备份手机上的全部重要资料！任何 GPT 写操作均会导致安卓 <strong>userdata 数据 100% 丢失</strong>，断电/断线可能导致 <strong>UFS 变砖（需 EDL 9008 救砖）</strong>。完整法律免责声明见本文末页及仓库根目录 <code>DISCLAIMER.md</code>。
</div>

<div class="alert alert-info">
  <strong>纯开源源码声明：</strong>本仓库仅发布开源内核驱动、补丁、兼容层、一键构建与分区工具脚本及说明文档。仓库中<strong>不包含</strong>任何 Apple IPSW、iOS 镜像、dyld 缓存、高通/一加闭源固件二进制、设备序列号或私钥。
</div>

<h2><span class="num">01</span>双系统引导架构与 XNU 启动链</h2>
<p>一加 Ace 5 Pro 通过 A/B 启动槽位实现原厂 Android 与 iOS 26 安全共存：<code>boot_a</code> 始终保留未经修改的原厂 Android 内核；iOS 26 优先通过 <code>fastboot boot</code>（<code>ramboot.cmd</code>）加载至内存无损测试，验证稳定后再刷入 <code>boot_b</code>。</p>

<div class="svg-card">
  <svg width="100%" viewBox="0 0 760 220" xmlns="http://www.w3.org/2000/svg">
    <defs>
      <marker id="arr" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">
        <path d="M 0 1 L 10 5 L 0 9 z" fill="#334155"/>
      </marker>
    </defs>
    <!-- Top Android branch -->
    <rect x="14" y="20" width="130" height="58" rx="8" fill="#1e293b"/>
    <text x="79" y="43" text-anchor="middle" fill="#f8fafc" font-size="11" font-weight="bold">SM8750 ABL</text>
    <text x="79" y="60" text-anchor="middle" fill="#94a3b8" font-size="9">Unlocked Fastboot</text>

    <line x1="144" y1="36" x2="210" y2="36" stroke="#334155" stroke-width="2" marker-end="url(#arr)"/>
    <rect x="212" y="14" width="170" height="44" rx="7" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="297" y="33" text-anchor="middle" fill="#14532d" font-size="10.5" font-weight="bold">boot_a (Slot A · 原厂保留)</text>
    <text x="297" y="49" text-anchor="middle" fill="#166534" font-size="8.8">Stock ColorOS Android (永不修改)</text>

    <!-- Bottom iOS branch -->
    <path d="M 79 78 L 79 138 L 122 138" fill="none" stroke="#0284c7" stroke-width="2" marker-end="url(#arr)"/>
    <text x="34" y="114" fill="#0369a1" font-size="8.5" font-weight="bold">RAM-boot / boot_b</text>

    <rect x="124" y="106" width="110" height="64" rx="7" fill="#e0f2fe" stroke="#0284c7" stroke-width="1.5"/>
    <text x="179" y="128" text-anchor="middle" fill="#0c4a6e" font-size="10" font-weight="bold">BootShim.bin</text>
    <text x="179" y="143" text-anchor="middle" fill="#0369a1" font-size="8.2">256 B · ARM64 hdr</text>
    <text x="179" y="156" text-anchor="middle" fill="#0369a1" font-size="8.0">FD=0xa7100000</text>

    <line x1="234" y1="138" x2="254" y2="138" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>

    <rect x="256" y="106" width="116" height="64" rx="7" fill="#e0f2fe" stroke="#0284c7" stroke-width="1.5"/>
    <text x="314" y="128" text-anchor="middle" fill="#0c4a6e" font-size="10" font-weight="bold">SILICIUM_UEFI</text>
    <text x="314" y="143" text-anchor="middle" fill="#0369a1" font-size="8.2">3 MiB uefi_fd.bin</text>
    <text x="314" y="156" text-anchor="middle" fill="#0369a1" font-size="8.0">pkr110Pkg + FDT</text>

    <line x1="372" y1="138" x2="392" y2="138" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>

    <rect x="394" y="106" width="116" height="64" rx="7" fill="#dbeafe" stroke="#2563eb" stroke-width="1.5"/>
    <text x="452" y="128" text-anchor="middle" fill="#1e3a8a" font-size="10" font-weight="bold">loader-phone.efi</text>
    <text x="452" y="143" text-anchor="middle" fill="#1d4ed8" font-size="8.2">XNUP @ 0xf0000000</text>
    <text x="452" y="156" text-anchor="middle" fill="#1d4ed8" font-size="8.0">DPU/RAMDisk/Args</text>

    <line x1="510" y1="138" x2="530" y2="138" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>

    <rect x="532" y="106" width="106" height="64" rx="7" fill="#fef3c7" stroke="#d97706" stroke-width="1.5"/>
    <text x="585" y="128" text-anchor="middle" fill="#78350f" font-size="10" font-weight="bold">XNU 12377</text>
    <text x="585" y="143" text-anchor="middle" fill="#92400e" font-size="8.2">8-Core + Adreno830</text>
    <text x="585" y="156" text-anchor="middle" fill="#92400e" font-size="8.0">ath12k + MPSS/QMI</text>

    <line x1="638" y1="138" x2="658" y2="138" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>

    <rect x="660" y="106" width="88" height="64" rx="7" fill="#0f172a" stroke="#0ea5e9" stroke-width="1.8"/>
    <text x="704" y="129" text-anchor="middle" fill="#f8fafc" font-size="10.5" font-weight="bold">iOS 26.6.2</text>
    <text x="704" y="144" text-anchor="middle" fill="#38bdf8" font-size="8.2">23G90 Userland</text>
    <text x="704" y="157" text-anchor="middle" fill="#94a3b8" font-size="7.8">1290x2796 120Hz</text>

    <!-- Bottom USB CDC bar -->
    <rect x="124" y="184" width="624" height="24" rx="5" fill="#f1f5f9" stroke="#94a3b8"/>
    <text x="436" y="200" text-anchor="middle" fill="#334155" font-size="8.6">调试与热更新通道：SM8750 DWC3 Dual-CDC  ·  COM4 内核串口日志  ·  COM5 hotd RPC (hot.py / install-ipa.ps1)</text>
  </svg>
  <div class="svg-cap">图 1：一加 Ace 5 Pro (pkr110) 双系统安全启动链与 XNU 12377.121.6 架构示意</div>
</div>

<div class="page-break"></div>

<h2><span class="num">02</span>UFS 4.0 分区缩容与原厂无损还原示意</h2>
<p><code>scripts/wsl/pkr110_gpt_tool.py</code> 面向通用 4 KiB 扇区 UFS <code>/dev/block/sda</code>（支持 256 GB / 512 GB / 1 TB），自动对齐 <strong>1 MiB 边界</strong>，强制保留至少 <strong>32 GiB</strong> 安卓 <code>userdata</code> 安全下限，并严格校验 <code>userdata</code> 之前的全部关键分区（含 <code>persist</code>、<code>modemst1/2</code>、<code>fsg</code>、<code>fsc</code>）字节级完全不变。</p>

<div class="svg-card">
  <svg width="100%" viewBox="0 0 760 175" xmlns="http://www.w3.org/2000/svg">
    <!-- Before -->
    <text x="16" y="22" fill="#0f172a" font-size="10" font-weight="bold">缩容前 (原厂 GPT · sda)</text>
    <rect x="16" y="30" width="160" height="40" rx="5" fill="#e2e8f0" stroke="#64748b"/>
    <text x="96" y="48" text-anchor="middle" fill="#1e293b" font-size="9.2" font-weight="bold">sda1 .. sda14 (受保护)</text>
    <text x="96" y="61" text-anchor="middle" fill="#475569" font-size="7.8">persist / modemst / xbl / boot_a ...</text>

    <rect x="180" y="30" width="540" height="40" rx="5" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="450" y="48" text-anchor="middle" fill="#14532d" font-size="10" font-weight="bold">sda15: userdata (Android 原厂用户数据 · 占满剩余全部容量)</text>
    <text x="450" y="62" text-anchor="middle" fill="#166534" font-size="8">F2FS / ext4（缩容前先运行 backup-gpt.cmd 保存原厂 GPT 与校准分区备份）</text>

    <rect x="724" y="30" width="22" height="40" rx="3" fill="#475569"/>
    <text x="735" y="54" text-anchor="middle" fill="#f8fafc" font-size="6.8" transform="rotate(-90 735 54)">BAK</text>

    <!-- Arrow -->
    <text x="380" y="92" text-anchor="middle" fill="#0284c7" font-size="9.2" font-weight="bold">▼  partition-ios.cmd (-IosGib N)  /  恢复原厂：restore-stock.cmd  ▲</text>

    <!-- After -->
    <text x="16" y="112" fill="#0f172a" font-size="10" font-weight="bold">缩容后 (双系统 GPT · 1 MiB 对齐 · CRC32 重算并复验)</text>
    <rect x="16" y="120" width="160" height="42" rx="5" fill="#e2e8f0" stroke="#64748b"/>
    <text x="96" y="138" text-anchor="middle" fill="#1e293b" font-size="9.2" font-weight="bold">sda1 .. sda14 (字节级不变)</text>
    <text x="96" y="152" text-anchor="middle" fill="#475569" font-size="7.8">100% 原样保留，校验通过</text>

    <rect x="180" y="120" width="265" height="42" rx="5" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="312" y="138" text-anchor="middle" fill="#14532d" font-size="9.6" font-weight="bold">userdata (Android · ≥32 GiB)</text>
    <text x="312" y="152" text-anchor="middle" fill="#166534" font-size="7.8">写入 GPT 后需 Recovery 格式化</text>

    <rect x="449" y="120" width="95" height="42" rx="5" fill="#bae6fd" stroke="#0284c7" stroke-width="1.5"/>
    <text x="496" y="138" text-anchor="middle" fill="#0c4a6e" font-size="9.2" font-weight="bold">darwin</text>
    <text x="496" y="152" text-anchor="middle" fill="#0369a1" font-size="7.6">APFS · 16 GiB</text>

    <rect x="548" y="120" width="128" height="42" rx="5" fill="#dbeafe" stroke="#2563eb" stroke-width="1.5"/>
    <text x="612" y="138" text-anchor="middle" fill="#1e3a8a" font-size="9.2" font-weight="bold">darwin_var</text>
    <text x="612" y="152" text-anchor="middle" fill="#1d4ed8" font-size="7.6">APFS · /private/var</text>

    <rect x="680" y="120" width="40" height="42" rx="4" fill="#fef3c7" stroke="#d97706" stroke-width="1.5"/>
    <text x="700" y="138" text-anchor="middle" fill="#78350f" font-size="7.2" font-weight="bold">nvram</text>
    <text x="700" y="152" text-anchor="middle" fill="#92400e" font-size="6.8">32 MiB</text>

    <rect x="724" y="120" width="22" height="42" rx="3" fill="#475569"/>
    <text x="735" y="145" text-anchor="middle" fill="#f8fafc" font-size="6.8" transform="rotate(-90 735 145)">BAK</text>
  </svg>
  <div class="svg-cap">图 2：UFS 4.0 (4 KiB 扇区) GPT 缩容与还原原厂前后对比（支持 256 GB / 512 GB / 1 TB）</div>
</div>

<h2><span class="num">03</span>Windows 一键全链路工具链流程图</h2>
<p>全新 Windows 电脑下载 GitHub ZIP 解压后，无需手动配置复杂环境，双击对应 <code>.cmd</code> 启动器即可通过 WSL2 完成编译、解包、备份、缩容、测试启动与原厂还原。</p>

<div class="svg-card">
  <svg width="100%" viewBox="0 0 760 150" xmlns="http://www.w3.org/2000/svg">
    <defs>
      <marker id="arr2" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">
        <path d="M 0 1 L 10 5 L 0 9 z" fill="#0284c7"/>
      </marker>
    </defs>
    <!-- Row 1: Prep -->
    <rect x="12" y="16" width="128" height="48" rx="7" fill="#f0f9ff" stroke="#0284c7" stroke-width="1.4"/>
    <text x="76" y="36" text-anchor="middle" fill="#0c4a6e" font-size="9.2" font-weight="bold">1. pull-phone.cmd</text>
    <text x="76" y="51" text-anchor="middle" fill="#0369a1" font-size="7.8">只读拉取 FDT/固件/UEFI</text>
    <line x1="140" y1="40" x2="158" y2="40" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="160" y="16" width="132" height="48" rx="7" fill="#f0f9ff" stroke="#0284c7" stroke-width="1.4"/>
    <text x="226" y="36" text-anchor="middle" fill="#0c4a6e" font-size="9.2" font-weight="bold">2. backup-gpt.cmd</text>
    <text x="226" y="51" text-anchor="middle" fill="#0369a1" font-size="7.8">只读备份 GPT + 校准分区</text>
    <line x1="292" y1="40" x2="310" y2="40" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="312" y="16" width="136" height="48" rx="7" fill="#fff7ed" stroke="#ea580c" stroke-width="1.4"/>
    <text x="380" y="36" text-anchor="middle" fill="#9a3412" font-size="9.2" font-weight="bold">3. partition-ios.cmd</text>
    <text x="380" y="51" text-anchor="middle" fill="#c2410c" font-size="7.8">缩容 userdata (高危确认)</text>
    <line x1="448" y1="40" x2="466" y2="40" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="468" y="16" width="134" height="48" rx="7" fill="#f0f9ff" stroke="#0284c7" stroke-width="1.4"/>
    <text x="535" y="36" text-anchor="middle" fill="#0c4a6e" font-size="9.2" font-weight="bold">4. unpack-ipsw.cmd</text>
    <text x="535" y="51" text-anchor="middle" fill="#0369a1" font-size="7.8">AEA解密 + 7z + mkapfs</text>
    <line x1="602" y1="40" x2="620" y2="40" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="622" y="16" width="126" height="48" rx="7" fill="#0f172a" stroke="#0ea5e9" stroke-width="1.6"/>
    <text x="685" y="36" text-anchor="middle" fill="#f8fafc" font-size="9.2" font-weight="bold">5. build.cmd</text>
    <text x="685" y="51" text-anchor="middle" fill="#7dd3fc" font-size="7.8">全量编内核+96MiB镜像</text>

    <!-- Connector down -->
    <path d="M 685 64 L 685 78 L 106 78 L 106 90" fill="none" stroke="#0284c7" stroke-width="1.6" marker-end="url(#arr2)"/>

    <!-- Row 2: Boot / Restore -->
    <rect x="34" y="92" width="144" height="46" rx="7" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="106" y="111" text-anchor="middle" fill="#14532d" font-size="9.2" font-weight="bold">6. ramboot.cmd</text>
    <text x="106" y="126" text-anchor="middle" fill="#166534" font-size="7.8">内存无损启动测试(推荐)</text>
    <line x1="178" y1="115" x2="210" y2="115" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="212" y="92" width="148" height="46" rx="7" fill="#fef3c7" stroke="#d97706" stroke-width="1.5"/>
    <text x="286" y="111" text-anchor="middle" fill="#78350f" font-size="9.2" font-weight="bold">7. flash-bootb.cmd</text>
    <text x="286" y="126" text-anchor="middle" fill="#92400e" font-size="7.8">仅刷 boot_b (不动 boot_a)</text>
    <line x1="360" y1="115" x2="392" y2="115" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="394" y="92" width="154" height="46" rx="7" fill="#e0f2fe" stroke="#0284c7" stroke-width="1.4"/>
    <text x="471" y="111" text-anchor="middle" fill="#0c4a6e" font-size="9.2" font-weight="bold">switch-android.cmd</text>
    <text x="471" y="126" text-anchor="middle" fill="#0369a1" font-size="7.8">一键切回原厂安卓 Slot A</text>
    <line x1="548" y1="115" x2="580" y2="115" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>

    <rect x="582" y="92" width="146" height="46" rx="7" fill="#fee2e2" stroke="#dc2626" stroke-width="1.4"/>
    <text x="655" y="111" text-anchor="middle" fill="#991b1b" font-size="9.2" font-weight="bold">restore-stock.cmd</text>
    <text x="655" y="126" text-anchor="middle" fill="#b91c1c" font-size="7.8">还原原厂 GPT 备份</text>
  </svg>
  <div class="svg-cap">图 3：从源码 ZIP 到手机实机启动、切换安卓及完整还原的一键工具链流程</div>
</div>

<div class="page-break"></div>

<h2><span class="num">04</span>根目录一键启动器总览</h2>
<table>
  <thead>
    <tr>
      <th style="width:24%">启动器文件</th>
      <th style="width:14%">风险等级</th>
      <th style="width:35%">核心功能说明</th>
      <th style="width:27%">常用参数 / 安全护栏</th>
    </tr>
  </thead>
  <tbody>
    <tr>
      <td style="white-space:nowrap"><code>build.cmd</code></td>
      <td class="st-ok">无风险（离线）</td>
      <td>自动调用 WSL2 编译 <code>xnuloader</code>、<code>ath12k.o</code>、<code>usbcdc</code>、XNU 12377、<code>userland</code>、<code>BootShim</code> 并打包 96 MiB AVB 镜像</td>
      <td><code>-Target all|kernel|userland|uefi|ipsw|bootimg|check</code></td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>pull-phone.cmd</code></td>
      <td class="st-ok">低（100%只读）</td>
      <td>通过 Root ADB 只读拉取 <code>/sys/firmware/fdt</code>、当前槽位 <code>boot/uefi/xbl</code> 及固件目录到 <code>inputs\</code></td>
      <td><code>-DryRun</code>、<code>-AutoDownloadPlatformTools</code></td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>unpack-ipsw.cmd</code></td>
      <td class="st-ok">无风险（离线）</td>
      <td>自动解析 <code>BuildManifest.plist</code>、解密 <code>.aea</code>（<code>ipsw</code> / <code>aea-key.py</code>）、7z 解包并可选用 <code>mkapfs.py</code> 组装 APFS</td>
      <td>支持拖放 <code>.ipsw</code>；<code>-MakeApfs</code>、<code>-DryRun</code></td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>backup-gpt.cmd</code></td>
      <td class="st-ok">低（100%只读）</td>
      <td>只读备份主/备 GPT 与 <code>persist</code>/<code>modemst1/2</code>/<code>fsg</code>/<code>fsc</code>，生成 <code>SHA256SUMS.txt</code> 并通过 CRC32 校验</td>
      <td>输出至 <code>backups\gpt-YYYYMMDD-HHMMSS\</code></td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>partition-ios.cmd</code></td>
      <td class="sev-crit">极高（抹除数据）</td>
      <td>缩容安卓 <code>userdata</code> 并划分 <code>darwin</code> / <code>darwin_var</code> / <code>darwin_nvram</code>，强保留 ≥32 GiB 安卓空间</td>
      <td>须手动输入 <code>I UNDERSTAND DATA LOSS RISK</code></td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>ramboot.cmd</code></td>
      <td class="st-ok">低（无损测试）</td>
      <td>通过 <code>fastboot boot</code> 将镜像仅加载至内存启动，不改任何分区，28 秒后探测 COM5 <code>hotd</code></td>
      <td>支持拖放 <code>.img</code>；强制校验 96 MiB 大小</td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>flash-bootb.cmd</code></td>
      <td class="st-part">中（仅改 boot_b）</td>
      <td>将验证后的镜像刷入 <code>boot_b</code> 并切换活动槽位至 <code>b</code>，<strong>永不修改原厂 <code>boot_a</code></strong></td>
      <td>须输入 <code>YES</code> 确认；强制校验 96 MiB</td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>switch-android.cmd</code></td>
      <td class="st-ok">低（切槽位）</td>
      <td>在 Fastboot 下一键执行 <code>set_active a</code> 并重启回原厂 ColorOS 安卓</td>
      <td><code>-DryRun</code>、<code>-Serial &lt;id&gt;</code></td>
    </tr>
    <tr>
      <td style="white-space:nowrap"><code>restore-stock.cmd</code></td>
      <td class="sev-crit">极高（抹除数据）</td>
      <td>校验 <code>SHA256SUMS.txt</code> 与 CRC32 后写回原厂主/备 GPT，移除 <code>darwin*</code> 分区</td>
      <td>须手动输入 <code>RESTORE STOCK</code>，随后 Recovery 格式化</td>
    </tr>
  </tbody>
</table>

<h2><span class="num">05</span>分步操作演示（推荐顺序）</h2>

<div class="step-box">
  <div class="sh">第一步：环境准备（Windows 10/11 + WSL2 Ubuntu 24.04）</div>
  以管理员身份打开 PowerShell，确保已安装 WSL2（若未安装执行 <code>wsl --install -d Ubuntu-24.04</code> 并重启）。解压 GitHub 源码 ZIP 到不含中文与空格的路径（如 <code>C:\pkr110-ios26\</code>）。建议预留至少 40 GB 可用磁盘空间。
</div>

<div class="step-box">
  <div class="sh">第二步：手机侧只读拉取与备份（Root 安卓 · USB 调试开启）</div>
  在 Magisk / KernelSU / APatch 中授予 <code>Shell</code> Root 权限后，依次双击运行：
  <pre>.\pull-phone.cmd -AutoDownloadPlatformTools     # 只读拉取 FDT 与固件到 inputs\（严禁外传）
.\backup-gpt.cmd                                # 只读备份原厂 GPT 与校准分区至 backups\</pre>
  请将生成的 <code>backups\gpt-*\</code> 文件夹额外复制一份保存到 U 盘或网盘离线保存！
</div>

<div class="step-box">
  <div class="sh">第三步：离线解密 IPSW 与一键构建（含 BootShim 与 Userland）</div>
  将合法获取的 iOS 26.6.2 (23G90) <code>.ipsw</code> 放入 <code>inputs\</code>，执行：
  <pre>.\unpack-ipsw.cmd -MakeApfs                     # 解密 .aea 并组装 root-pkr110.apfs
.\build.cmd -Target uefi                        # 生成 BootShim.bin (256B)，有 DXE 驱动则编 uefi_fd.bin
.\build.cmd -Target userland                    # 编译核心 ARM64 iOS 工具与 libmetal_compat.dylib
.\build.cmd                                     # 一键编译 xnuloader + ath12k + usbcdc + XNU + 96MiB 镜像</pre>
</div>

<div class="step-box">
  <div class="sh">第四步：缩容 userdata 创建 iOS 分区（仅首次需要，会清空安卓数据！）</div>
  提前备份手机全部个人数据。先用 <code>-DryRun</code> 预览命令，确认无误后再正式执行：
  <pre>.\partition-ios.cmd -IosGib 64 -DryRun          # 干跑检查，不碰手机
.\partition-ios.cmd -IosGib 64                  # 输入 I UNDERSTAND DATA LOSS RISK 执行</pre>
  完成后重启进入 Recovery 执行 Format Data（或 <code>fastboot -w</code>），使安卓识别缩容后的 <code>userdata</code>。
</div>

<div class="step-box">
  <div class="sh">第五步：无损 RAM-boot 实机测试 → 可选刷入 boot_b → 随时切回安卓 / 还原原厂</div>
  <pre>.\ramboot.cmd                                   # 推荐！仅内存启动，重启即回原厂安卓
.\flash-bootb.cmd                               # 实测稳定后刷入 boot_b（需输入 YES，不动 boot_a）
.\switch-android.cmd                            # 随时一键切回原厂安卓（Slot A）
.\restore-stock.cmd -BackupDir backups\gpt-XXXX # 彻底退出：还原原厂 GPT（输入 RESTORE STOCK）</pre>
</div>

<h2><span class="num">06</span>功能实测状态与遗留已知问题（Stage 58i 最终归档）</h2>
<table>
  <thead>
    <tr>
      <th style="width:24%">硬件 / 子系统</th>
      <th style="width:14%">状态</th>
      <th style="width:62%">实测表现与说明</th>
    </tr>
  </thead>
  <tbody>
    <tr><td>CPU / 内存 / 存储</td><td class="st-ok">✅ 正常</td><td>8 核 SMP、SCMI 调频与温控；10.355 GiB 可用内存；UFS 4.0 原生驱动支持读写</td></tr>
    <tr><td>屏幕显示 / 触控</td><td class="st-ok">✅ 正常</td><td>逻辑 <code>1290×2796</code> @ 120 Hz 三槽零拷贝缩放；Goodix S3910 多点触控；底部 Home 条常显</td></tr>
    <tr><td>Wi-Fi 7 (QCC2072)</td><td class="st-ok">✅ 正常</td><td>2.4 / 5 GHz，<strong>20/40/80/160 MHz</strong>（HE160，1.20 Gbps 握手，TX 峰值 824.4 Mbps）</td></tr>
    <tr><td>蓝牙 (QCC2072)</td><td class="st-ok">✅ 正常</td><td>3.2 Mbaud UART，A2DP 音频正常，AirPods 开盖弹窗含 3D 旋转动画与电量</td></tr>
    <tr><td>蜂窝网络 (5G/LTE)</td><td class="st-ok">✅ 正常</td><td>Stage 58i 修复 GLINK RX 丢包并加入 <code>QRTR_NEW_LOOKUP</code> 恢复（10/10 QMI 服务与双栈 IPv4/v6）</td></tr>
    <tr><td>音频 / 相机 / 视频 / GPS</td><td class="st-ok">✅ 正常</td><td>双扬声器 + WCD9395 麦克风；前摄 IMX471；Iris H.264/HEVC 硬解硬编；GNSS/GPS</td></tr>
    <tr><td>GPU / Metal / 过渡动画</td><td class="st-part">⚠️ 部分正常</td><td>98.6% GMEM 零崩溃；但部分游戏（如 <code>czrxd</code>）仍有移动抖动，竖屏↔横屏打开游戏动画仍卡顿</td></tr>
    <tr><td>横屏控制中心</td><td class="st-part">⚠️ 部分正常</td><td>竖屏挖孔左右下拉完全正常；<strong>横屏控制中心毛玻璃背景存在 90° 转置采样异常</strong></td></tr>
    <tr><td>Face ID / NFC / 双卡 / AI</td><td class="st-no">❌ 未支持</td><td>未实现；本仓库已归档，后续不再维护</td></tr>
  </tbody>
</table>

<div class="page-break"></div>

<h2><span class="num">07</span>高危后果明细与正式免责声明</h2>

<div class="alert alert-warn">
  <strong>重要提醒：</strong>本指南及项目中的所有脚本均面向具备 Android Fastboot / Root / Linux / 救砖知识的高级开发者与研究者。如果您不理解 <code>GPT</code>、<code>AB 槽位</code>、<code>userdata 格式化</code> 或 <code>EDL 9008</code> 的含义，请<strong>立即停止操作</strong>，不要对手机执行任何分区或刷写命令。
</div>

<table>
  <thead>
    <tr>
      <th style="width:23%">风险类别</th>
      <th style="width:12%">等级</th>
      <th style="width:65%">可能产生的不可逆后果</th>
    </tr>
  </thead>
  <tbody>
    <tr>
      <td><strong>安卓用户数据清空</strong></td>
      <td class="sev-crit">必然发生</td>
      <td><code>userdata</code> 缩容（<code>partition-ios.cmd</code>）或还原原厂 GPT（<code>restore-stock.cmd</code>）会破坏现有文件系统边界，必须执行 Format Data。照片、聊天记录、应用与文档将被<strong>100% 永久擦除</strong>。</td>
    </tr>
    <tr>
      <td><strong>UFS / GPT 损坏变砖</strong></td>
      <td class="sev-crit">极高</td>
      <td>写 GPT 期间断电、数据线接触不良、选错设备或进程中断，可能导致手机无法进入 Android、Fastboot 或 Recovery，需高通 <strong>EDL 9008</strong> 授权救砖。</td>
    </tr>
    <tr>
      <td><strong>校准 / 基带 / DRM 丢失</strong></td>
      <td class="sev-high">高危</td>
      <td>误覆写 <code>persist</code>、<code>modemst1</code>、<code>modemst2</code>、<code>fsg</code>、<code>fsc</code> 或 RPMB 可能导致 IMEI 丢失、无信号、Widevine L1 永久降级或指纹/TEE 失效。</td>
    </tr>
    <tr>
      <td><strong>OTA 失效与回锁变砖</strong></td>
      <td class="sev-high">高危</td>
      <td>解锁 BL 并修改分区表后无法接收官方 OTA。<strong>切勿在存在 <code>darwin*</code> 分区或非原厂 <code>boot_b</code> 时强行回锁 Bootloader！</strong></td>
    </tr>
    <tr>
      <td><strong>官方保修失效</strong></td>
      <td class="sev-high">高危</td>
      <td>解锁 Bootloader、Root、更改 GPT 分区表及刷入第三方系统将导致官方保修与延保失效。</td>
    </tr>
    <tr>
      <td><strong>紧急呼叫与通信中断</strong></td>
      <td class="sev-high">高危</td>
      <td>实验系统未经任何电信安全认证，通话、VoLTE、短信与紧急呼叫（<strong>110 / 119 / 120 / 911 / 112</strong>）可能随时中断。<strong>严禁作为主力机或紧急通讯设备使用。</strong></td>
    </tr>
    <tr>
      <td><strong>电池、发热与硬件损耗</strong></td>
      <td class="sev-med">中度</td>
      <td>实验性调频、温控与充电驱动可能导致异常发热、意外关机或加速电池老化。</td>
    </tr>
    <tr>
      <td><strong>账户与隐私安全风险</strong></td>
      <td class="sev-med">中度</td>
      <td>缺少完整 Secure Enclave 与生产级沙盒保护，请勿登录主力银行、支付或高敏感个人账号。</td>
    </tr>
  </tbody>
</table>

<h3>正式法律免责条款（AS IS）</h3>
<p><strong>1. 无担保条款：</strong>本仓库源码、补丁、脚本、文档及本 PDF 指南均按“原样”（AS IS）及“可用状态”（AS AVAILABLE）提供，不附带任何明示或默示保证，包括但不限于适销性、特定用途适用性、稳定性、安全性或无侵权保证。</p>
<p><strong>2. 责任限制：</strong>在适用法律允许的最大范围内，本项目作者、维护者及任何贡献者不对因下载、编译、修改、使用或无法使用本项目而导致的任何直接、间接、附带、特殊或后果性损失承担法律或经济责任，包括但不限于设备变砖、永久数据丢失、IMEI/校准损坏、紧急呼叫失败、通信资费、保修失效、硬件损毁或财产损失。</p>
<p><strong>3. 合规与专有软件声明：</strong>本仓库不包含任何 Apple IPSW、iOS 系统镜像、dyld 缓存、高通/一加专有固件或个人设备数据。使用者须自行合法获取相关固件并严格遵守当地法律法规与原始软件许可协议。严禁将本仓库中的工具用于任何未授权设备或非法用途。</p>
<p><strong>4. 商标与归属：</strong>Apple、iOS、macOS、XNU、APFS、AirPods、Metal 均为 Apple Inc. 注册商标；OnePlus、ColorOS 为一加科技商标；Qualcomm、Snapdragon、Adreno、QCC2072 为高通公司商标；Android 为 Google LLC 商标。本项目为独立开源研究项目，与上述任何公司不存在隶属、合作或背书关系。</p>

<div class="alert alert-info" style="margin-top: 12px;">
  <strong>致谢：</strong>本项目基于 <strong>HakiOS</strong> / <strong>hackios-redmi-k90-annibale</strong>、<strong>ios-hyper</strong>、<strong>nx789j</strong>、<strong>Project-Silicium (Mu-Silicium)</strong>、<strong>Mesa Turnip</strong>、<strong>metal2vulkan</strong>、<strong>Linux ath12k</strong> 与 <strong>Apple XNU 12377</strong> 开源生态构建。完整致谢列表见仓库根目录 <code>NOTICE.md</code>。
</div>

<div class="footer-note">
  hakios-pkr110-ios26 · Stage 58i Final Archive · Source-Only Repository · Documentation/PKR110-iOS26-Guide.pdf
</div>

</body>
</html>
"""


def find_browser() -> str:
    candidates = [
        "/mnt/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe",
        "/mnt/c/Program Files/Microsoft/Edge/Application/msedge.exe",
        "/mnt/c/Program Files/Google/Chrome/Application/chrome.exe",
        shutil.which("msedge") or "",
        shutil.which("google-chrome") or "",
        shutil.which("chromium") or "",
        shutil.which("chromium-browser") or "",
    ]
    for c in candidates:
        if c and os.path.exists(c):
            return c
    raise FileNotFoundError("No Microsoft Edge or Chromium binary found to render PDF.")


def to_windows_path(p: Path) -> str:
    s = str(p.resolve())
    if s.startswith("/mnt/") and len(s) > 6 and s[6] == "/":
        drive = s[5].upper()
        rest = s[7:].replace("/", "\\")
        return f"{drive}:\\{rest}"
    if shutil.which("wslpath"):
        return subprocess.check_output(["wslpath", "-w", s], text=True).strip()
    return s


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate illustrated PKR110 iOS 26 PDF guide")
    ap.add_argument("--out", default="", help="Output PDF path (default: Documentation/PKR110-iOS26-Guide.pdf)")
    ap.add_argument("--keep-html", action="store_true", help="Keep intermediate HTML file")
    args = ap.parse_args()

    doc_dir = Path(__file__).resolve().parent
    pdf_path = Path(args.out).resolve() if args.out else (doc_dir / "PKR110-iOS26-Guide.pdf")
    html_path = pdf_path.with_suffix(".html")

    pdf_path.parent.mkdir(parents=True, exist_ok=True)
    html_path.write_text(HTML_CONTENT, encoding="utf-8")

    browser = find_browser()
    is_win_exe = browser.lower().endswith(".exe")

    if is_win_exe:
        # Windows Edge cannot always read \\wsl$ paths reliably; stage HTML/PDF in Windows temp dir.
        win_tmp_wsl = Path("/mnt/c/Windows/Temp")
        if not win_tmp_wsl.exists():
            win_tmp_wsl = Path("/mnt/c/Users/Public")
        tmp_html = win_tmp_wsl / "pkr110_guide_tmp.html"
        tmp_pdf = win_tmp_wsl / "pkr110_guide_tmp.pdf"
        tmp_html.write_text(HTML_CONTENT, encoding="utf-8")
        if tmp_pdf.exists():
            tmp_pdf.unlink()
        win_html_uri = "file:///" + to_windows_path(tmp_html).replace("\\", "/")
        win_pdf_arg = to_windows_path(tmp_pdf)
        cmd = [
            browser,
            "--headless",
            "--disable-gpu",
            "--no-sandbox",
            "--no-pdf-header-footer",
            f"--print-to-pdf={win_pdf_arg}",
            win_html_uri,
        ]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not tmp_pdf.exists() or tmp_pdf.stat().st_size == 0:
            raise RuntimeError("Edge headless exited 0 but produced no PDF.")
        shutil.copy2(tmp_pdf, pdf_path)
        tmp_html.unlink(missing_ok=True)
        tmp_pdf.unlink(missing_ok=True)
    else:
        cmd = [
            browser,
            "--headless",
            "--disable-gpu",
            "--no-sandbox",
            "--no-pdf-header-footer",
            f"--print-to-pdf={pdf_path}",
            f"file://{html_path}",
        ]
        subprocess.run(cmd, check=True)

    if not args.keep_html and html_path.exists():
        html_path.unlink()

    print(f"Generated PDF: {pdf_path} ({pdf_path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
