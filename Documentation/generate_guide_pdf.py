#!/usr/bin/env python3
"""
generate_guide_pdf.py — 生成一加 Ace 5 Pro (pkr110) 移植 iOS 26.6.2
全中文深度图文操作指南与报错排查手册（PKR110-iOS26-Guide.pdf）。
"""
import argparse
import os
import shutil
import subprocess
from pathlib import Path

HTML_CONTENT = r"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8" />
<title>一加 Ace 5 Pro (pkr110) 移植 iOS 26.6.2 全流程指南与报错排查手册</title>
<style>
  @page { size: A4; margin: 12mm 12mm 14mm 12mm; }
  * { box-sizing: border-box; }
  body {
    font-family: "Microsoft YaHei", "Noto Sans SC", "Segoe UI", Arial, sans-serif;
    color: #182230; line-height: 1.48; font-size: 9pt;
    margin: 0; padding: 0; background: #ffffff;
  }
  .cover {
    background: linear-gradient(135deg, #0f172a 0%, #1e293b 55%, #0c4a6e 100%);
    color: #f8fafc; border-radius: 10px; padding: 24px 26px 20px 26px;
    margin-bottom: 12px; border: 1px solid #334155;
  }
  .badge-row { margin-bottom: 10px; }
  .badge {
    display: inline-block; font-size: 7.4pt; font-weight: 700;
    letter-spacing: 0.3px; padding: 3px 9px; border-radius: 999px;
    margin-right: 6px; background: #0ea5e9; color: #082f49;
  }
  .badge.warn { background: #f59e0b; color: #451a03; }
  .badge.dark {
    background: rgba(255,255,255,0.14); color: #e2e8f0;
    border: 1px solid rgba(255,255,255,0.22);
  }
  h1.title { font-size: 19pt; margin: 6px 0; line-height: 1.25; color: #fff; }
  p.subtitle { margin: 0 0 12px 0; font-size: 9.8pt; color: #cbd5e1; }
  .meta-grid {
    display: table; width: 100%; border-collapse: collapse;
    margin-top: 8px; border-top: 1px solid rgba(255,255,255,0.2);
  }
  .meta-cell {
    display: table-cell; width: 25%; padding-top: 8px;
    font-size: 7.9pt; color: #e2e8f0;
  }
  .meta-cell strong {
    display: block; color: #7dd3fc; font-size: 7.2pt; margin-bottom: 2px;
  }
  .alert {
    border-radius: 7px; padding: 9px 12px; margin: 8px 0 11px 0;
    font-size: 8.5pt; page-break-inside: avoid;
  }
  .alert-danger { background: #fef2f2; border: 1px solid #fecaca; border-left: 4px solid #dc2626; color: #7f1d1d; }
  .alert-info   { background: #eff6ff; border: 1px solid #bfdbfe; border-left: 4px solid #2563eb; color: #1e3a8a; }
  .alert-warn   { background: #fffbeb; border: 1px solid #fde68a; border-left: 4px solid #d97706; color: #78350f; }
  h2 {
    font-size: 12pt; color: #0f172a; margin: 13px 0 7px 0;
    padding-bottom: 4px; border-bottom: 2px solid #0ea5e9; page-break-after: avoid;
  }
  h2 .num {
    display: inline-block; background: #0f172a; color: #38bdf8;
    font-size: 8.5pt; font-weight: 700; padding: 1px 7px; border-radius: 4px;
    margin-right: 6px; vertical-align: 1px;
  }
  h3 { font-size: 9.6pt; color: #0c4a6e; margin: 9px 0 4px 0; page-break-after: avoid; }
  p { margin: 4px 0 6px 0; }
  code {
    font-family: Consolas, "Cascadia Mono", "Courier New", monospace;
    font-size: 7.8pt; background: #f1f5f9; color: #0f172a;
    padding: 0.5px 3.5px; border-radius: 3px; border: 1px solid #e2e8f0;
  }
  pre {
    background: #0f172a; color: #e2e8f0; padding: 7px 10px; border-radius: 6px;
    font-family: Consolas, "Cascadia Mono", "Courier New", monospace;
    font-size: 7.6pt; line-height: 1.42; margin: 4px 0 6px 0; page-break-inside: avoid;
    white-space: pre-wrap; word-break: break-all;
  }
  table {
    width: 100%; border-collapse: collapse; margin: 5px 0 9px 0;
    font-size: 7.9pt; page-break-inside: avoid;
  }
  th {
    background: #0f172a; color: #f8fafc; text-align: left;
    padding: 5px 6px; font-weight: 600; border: 1px solid #1e293b;
  }
  td { padding: 4.5px 6px; border: 1px solid #cbd5e1; vertical-align: top; }
  tr:nth-child(even) td { background: #f8fafc; }
  .svg-card {
    background: #f8fafc; border: 1px solid #cbd5e1; border-radius: 8px;
    padding: 9px 9px 5px 9px; margin: 7px 0 10px 0; text-align: center; page-break-inside: avoid;
  }
  .svg-cap { font-size: 7.7pt; color: #475569; margin-top: 4px; font-weight: 600; }
  .st-ok { color: #15803d; font-weight: 700; }
  .st-part { color: #b45309; font-weight: 700; }
  .st-no { color: #b91c1c; font-weight: 700; }
  .sev-crit { background: #fee2e2; color: #991b1b; font-weight: 700; }
  .sev-high { background: #ffedd5; color: #9a3412; font-weight: 700; }
  .sev-med { background: #fef9c3; color: #854d0e; font-weight: 700; }
  .nowrap { white-space: nowrap; }
  .page-break { page-break-before: always; }
  .stage {
    border: 1px solid #cbd5e1; border-left: 4px solid #0ea5e9;
    border-radius: 6px; padding: 7px 10px; margin: 6px 0 8px 0;
    background: #ffffff; page-break-inside: avoid;
  }
  .stage.danger { border-left-color: #dc2626; background: #fffafa; }
  .stage .sh { font-weight: 700; color: #0c4a6e; font-size: 9.2pt; margin-bottom: 3px; }
  .stage.danger .sh { color: #991b1b; }
  .stage ul { margin: 3px 0 3px 16px; padding: 0; font-size: 8.1pt; }
  .stage li { margin: 1.5px 0; }
  .toc-box {
    border: 1px solid #cbd5e1; border-radius: 8px; padding: 10px 14px;
    background: #f8fafc; margin-top: 10px;
  }
  .toc-box h3 { margin: 0 0 6px 0; color: #0f172a; font-size: 9.8pt; }
  .toc-grid { width: 100%; border-collapse: collapse; font-size: 8.2pt; margin: 0; }
  .toc-grid td { border: none; padding: 3px 6px; background: transparent !important; }
  .footer-note {
    margin-top: 10px; padding-top: 6px; border-top: 1px solid #cbd5e1;
    font-size: 7.4pt; color: #64748b; text-align: center;
  }
</style>
</head>
<body>

<div class="cover">
  <div class="badge-row">
    <span class="badge">STAGE 58i 最终归档版</span>
    <span class="badge dark">仅含开源源码</span>
    <span class="badge warn">高风险实验项目</span>
  </div>
  <h1 class="title">一加 Ace 5 Pro (pkr110) 移植 iOS 26.6.2<br/>全流程图文操作指南与报错排查手册</h1>
  <p class="subtitle">hakios-pkr110-ios26 · 单文件中文图形向导 PKR110-iOS26-Tool.exe（10步全流程）+ 独立 restore-stock.cmd</p>
  <div class="meta-grid">
    <div class="meta-cell"><strong>目标机型</strong>OnePlus Ace 5 Pro (pkr110)<br/>骁龙 8 Elite (SM8750)</div>
    <div class="meta-cell"><strong>移植版本</strong>iOS 26.6.2 (23G90)<br/>XNU 12377.121.6 ARM64</div>
    <div class="meta-cell"><strong>开源仓库</strong>github.com/Fcaing/<br/>hakios-pkr110-ios26</div>
    <div class="meta-cell"><strong>铁律原则</strong>永不动真实安卓槽位<br/>优先 RAM-boot 无损测试</div>
  </div>
</div>

<div class="alert alert-danger">
  <strong>风险提醒（务必先读）：</strong>正常流程下，<code>partition-ios.cmd</code> 通过 <strong>TWRP + <code>f2fs-shrink</code>（<code>F2FS_IOC_RESIZE_FS</code>）</strong> 在线无损缩容 <code>userdata</code>，<strong>保留安卓应用、照片与数据且无需格式化</strong>；<code>restore-stock.cmd</code> 还原原厂 GPT 同样保留安卓数据。但任何 GPT 写操作若中途断电、松线或跳过 F2FS 缩容仍可能损坏数据甚至变砖（需高通 EDL 9008 救砖），<strong>操作前仍强烈建议备份！</strong>详见第 6 章及 <code>DISCLAIMER.md</code>。
</div>
<div class="alert alert-info">
  <strong>纯源码开源声明：</strong>本仓库仅包含开源内核驱动、补丁、兼容层、全中文一键脚本与文档，<strong>不包含</strong>任何 Apple IPSW、iOS 镜像、dyld 缓存、高通/一加闭源固件二进制、设备序列号或私钥。
</div>
<div class="toc-box">
  <h3>全书目录导览</h3>
  <table class="toc-grid">
    <tr><td style="width:50%"><strong>第 1 章</strong>：双系统启动架构与 UFS 4.0 分区原理（图 1 / 图 2）</td><td><strong>第 4 章</strong>：完整报错排查手册（5 大类 28 项高频真实报错）</td></tr>
    <tr><td><strong>第 2 章</strong>：Windows 一键流程图与 9 个启动器全参数表（图 3）</td><td><strong>第 5 章</strong>：Stage 58i 硬件实测状态与已知遗留问题</td></tr>
    <tr><td><strong>第 3 章</strong>：保姆级 8 阶段详细步骤演示（含预期输出与止损）</td><td><strong>第 6 章</strong>：高危后果明细矩阵与正式法律免责声明（AS IS）</td></tr>
  </table>
</div>
<div class="alert alert-warn" style="margin-top:10px;">
  <strong>给首次操作的新手建议：</strong>如果你只想体验并验证编译与镜像流程，可以先只运行 <code>build.cmd -Target check</code>、<code>build.cmd -Target uefi</code>、<code>build.cmd -Target userland</code> 和 <code>ramboot.cmd -DryRun</code>，<strong>不会对手机产生任何写入</strong>。实机测试阶段始终优先使用 <code>ramboot.cmd</code>。
</div>

<div class="page-break"></div>
<h2><span class="num">01</span>双系统引导架构与 UFS 4.0 分区原理</h2>
<p>一加 Ace 5 Pro 利用 Android A/B 双槽位机制实现原厂 ColorOS 与实验性 iOS 26 安全共存：<code>boot_a</code> 永久保留原厂安卓内核且所有脚本均硬编码禁止修改；iOS 26 优先通过 <code>fastboot boot</code>（<code>ramboot.cmd</code>）加载到内存无损启动，实测稳定后再考虑写入 <code>boot_b</code>。</p>

<div class="svg-card">
  <svg width="100%" viewBox="0 0 760 212" xmlns="http://www.w3.org/2000/svg">
    <defs>
      <marker id="arr" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">
        <path d="M 0 1 L 10 5 L 0 9 z" fill="#334155"/>
      </marker>
    </defs>
    <rect x="14" y="18" width="128" height="54" rx="8" fill="#1e293b"/>
    <text x="78" y="40" text-anchor="middle" fill="#f8fafc" font-size="11" font-weight="bold">SM8750 ABL</text>
    <text x="78" y="56" text-anchor="middle" fill="#94a3b8" font-size="8.8">已解锁 Fastboot</text>
    <line x1="142" y1="36" x2="210" y2="36" stroke="#334155" stroke-width="2" marker-end="url(#arr)"/>
    <rect x="212" y="14" width="186" height="44" rx="7" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="305" y="32" text-anchor="middle" fill="#14532d" font-size="10.2" font-weight="bold">boot_&lt;安卓槽位&gt;（原厂保留）</text>
    <text x="305" y="48" text-anchor="middle" fill="#166534" font-size="8.5">ColorOS 安卓（a/b 自动识别，永不修改）</text>
    <path d="M 78 72 L 78 130 L 122 130" fill="none" stroke="#0284c7" stroke-width="2" marker-end="url(#arr)"/>
    <text x="12" y="106" fill="#0369a1" font-size="8.1" font-weight="bold">RAM-boot / 对侧槽位</text>
    <rect x="124" y="98" width="108" height="62" rx="7" fill="#e0f2fe" stroke="#0284c7" stroke-width="1.5"/>
    <text x="178" y="120" text-anchor="middle" fill="#0c4a6e" font-size="10" font-weight="bold">BootShim.bin</text>
    <text x="178" y="135" text-anchor="middle" fill="#0369a1" font-size="8">256 B · ARM64 头</text>
    <text x="178" y="148" text-anchor="middle" fill="#0369a1" font-size="7.8">FD=0xa7100000</text>
    <line x1="232" y1="129" x2="252" y2="129" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>
    <rect x="254" y="98" width="116" height="62" rx="7" fill="#e0f2fe" stroke="#0284c7" stroke-width="1.5"/>
    <text x="312" y="120" text-anchor="middle" fill="#0c4a6e" font-size="10" font-weight="bold">SILICIUM_UEFI</text>
    <text x="312" y="135" text-anchor="middle" fill="#0369a1" font-size="8">3 MiB uefi_fd.bin</text>
    <text x="312" y="148" text-anchor="middle" fill="#0369a1" font-size="7.8">pkr110Pkg + FDT</text>
    <line x1="370" y1="129" x2="390" y2="129" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>
    <rect x="392" y="98" width="118" height="62" rx="7" fill="#dbeafe" stroke="#2563eb" stroke-width="1.5"/>
    <text x="451" y="120" text-anchor="middle" fill="#1e3a8a" font-size="10" font-weight="bold">loader-phone.efi</text>
    <text x="451" y="135" text-anchor="middle" fill="#1d4ed8" font-size="8">XNUP @ 0xf0000000</text>
    <text x="451" y="148" text-anchor="middle" fill="#1d4ed8" font-size="7.8">装载内核/参数/内存盘</text>
    <line x1="510" y1="129" x2="530" y2="129" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>
    <rect x="532" y="98" width="106" height="62" rx="7" fill="#fef3c7" stroke="#d97706" stroke-width="1.5"/>
    <text x="585" y="120" text-anchor="middle" fill="#78350f" font-size="10" font-weight="bold">XNU 12377</text>
    <text x="585" y="135" text-anchor="middle" fill="#92400e" font-size="8">8核 + Adreno 830</text>
    <text x="585" y="148" text-anchor="middle" fill="#92400e" font-size="7.8">ath12k + MPSS/QMI</text>
    <line x1="638" y1="129" x2="658" y2="129" stroke="#334155" stroke-width="1.8" marker-end="url(#arr)"/>
    <rect x="660" y="98" width="88" height="62" rx="7" fill="#0f172a" stroke="#0ea5e9" stroke-width="1.8"/>
    <text x="704" y="120" text-anchor="middle" fill="#f8fafc" font-size="10.2" font-weight="bold">iOS 26.6.2</text>
    <text x="704" y="135" text-anchor="middle" fill="#38bdf8" font-size="8">23G90 用户态</text>
    <text x="704" y="148" text-anchor="middle" fill="#94a3b8" font-size="7.6">1290×2796 120Hz</text>
    <rect x="124" y="176" width="624" height="24" rx="5" fill="#f1f5f9" stroke="#94a3b8"/>
    <text x="436" y="192" text-anchor="middle" fill="#334155" font-size="8.4">USB Dual-CDC 调试通道：COM4 内核实时串口日志  ·  COM5 hotd RPC（hot.py / install-ipa.ps1）</text>
  </svg>
  <div class="svg-cap">图 1：一加 Ace 5 Pro (pkr110) 双系统安全启动链与 XNU 12377.121.6 架构示意</div>
</div>

<h3>1.2 UFS 4.0 分区表缩容与原厂还原原理</h3>
<p><code>scripts/wsl/pkr110_gpt_tool.py</code> 面向通用 <strong>4 KiB 扇区</strong> UFS <code>/dev/block/sda</code>（兼容 256 GB / 512 GB / 1 TB），执行以下四重硬性安全校验：</p>
<ul>
  <li><strong>1 MiB 边界对齐：</strong>所有新分区的起始与结束 LBA 均按 256 个 4 KiB 块（1 MiB）对齐，确保 UFS 4.0 与 APFS 读写最佳性能。</li>
  <li><strong>≥32 GiB 安卓空间保底：</strong>若 <code>-IosGib</code> 设定过大导致安卓剩余 <code>userdata</code> 低于 32 GiB，脚本直接报错拦截、绝不生成危险方案。</li>
  <li><strong>受保护分区字节级不变：</strong>缩容前后强制比对 <code>userdata</code> 之前的全部分区项（含 <code>persist</code>、<code>modemst1/2</code>、<code>fsg</code>、<code>fsc</code>、<code>boot_a</code> 等），任意 1 字节变化立即中止。</li>
  <li><strong>主/备 GPT CRC32 重算复验：</strong>同时更新主 GPT 与备 GPT 文件头和分区项表 CRC32，并重新从磁盘解析验证通过后才允许写入。</li>
</ul>

<div class="svg-card">
  <svg width="100%" viewBox="0 0 760 166" xmlns="http://www.w3.org/2000/svg">
    <text x="16" y="20" fill="#0f172a" font-size="9.8" font-weight="bold">缩容前（原厂 GPT · /dev/block/sda）</text>
    <rect x="16" y="28" width="166" height="40" rx="5" fill="#e2e8f0" stroke="#64748b"/>
    <text x="99" y="45" text-anchor="middle" fill="#1e293b" font-size="9" font-weight="bold">sda1 .. sda14（受保护）</text>
    <text x="99" y="59" text-anchor="middle" fill="#475569" font-size="7.6">persist / modemst / xbl / boot_a</text>
    <rect x="186" y="28" width="534" height="40" rx="5" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="453" y="45" text-anchor="middle" fill="#14532d" font-size="9.8" font-weight="bold">sda15: userdata（原厂安卓用户数据 · 占满全部剩余容量）</text>
    <text x="453" y="59" text-anchor="middle" fill="#166534" font-size="7.8">缩容前务必先执行 backup-gpt.cmd 保存主/备 GPT 与校准分区</text>
    <rect x="724" y="28" width="22" height="40" rx="3" fill="#475569"/>
    <text x="735" y="52" text-anchor="middle" fill="#f8fafc" font-size="6.8" transform="rotate(-90 735 52)">BAK</text>
    <text x="380" y="88" text-anchor="middle" fill="#0284c7" font-size="9" font-weight="bold">▼ 执行缩容：partition-ios.cmd (-IosGib N)   /   还原原厂：restore-stock.cmd ▲</text>
    <text x="16" y="106" fill="#0f172a" font-size="9.8" font-weight="bold">缩容后（双系统 GPT · 1 MiB 对齐 · CRC32 校验通过）</text>
    <rect x="16" y="114" width="166" height="40" rx="5" fill="#e2e8f0" stroke="#64748b"/>
    <text x="99" y="131" text-anchor="middle" fill="#1e293b" font-size="9" font-weight="bold">sda1 .. sda14（字节不变）</text>
    <text x="99" y="145" text-anchor="middle" fill="#475569" font-size="7.6">100% 原样保留并通过比对</text>
    <rect x="186" y="114" width="259" height="40" rx="5" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="315" y="131" text-anchor="middle" fill="#14532d" font-size="9.2" font-weight="bold">userdata（安卓 · ≥32 GiB）</text>
    <text x="315" y="145" text-anchor="middle" fill="#166534" font-size="7.2">TWRP F2FS 无损缩容 · 保留数据无需格式化</text>
    <rect x="449" y="114" width="95" height="40" rx="5" fill="#bae6fd" stroke="#0284c7" stroke-width="1.5"/>
    <text x="496" y="131" text-anchor="middle" fill="#0c4a6e" font-size="9" font-weight="bold">darwin</text>
    <text x="496" y="145" text-anchor="middle" fill="#0369a1" font-size="7.4">APFS · 16 GiB</text>
    <rect x="548" y="114" width="128" height="40" rx="5" fill="#dbeafe" stroke="#2563eb" stroke-width="1.5"/>
    <text x="612" y="131" text-anchor="middle" fill="#1e3a8a" font-size="9" font-weight="bold">darwin_var</text>
    <text x="612" y="145" text-anchor="middle" fill="#1d4ed8" font-size="7.4">APFS · /private/var</text>
    <rect x="680" y="114" width="40" height="40" rx="4" fill="#fef3c7" stroke="#d97706" stroke-width="1.5"/>
    <text x="700" y="131" text-anchor="middle" fill="#78350f" font-size="7.1" font-weight="bold">nvram</text>
    <text x="700" y="145" text-anchor="middle" fill="#92400e" font-size="6.7">32 MiB</text>
    <rect x="724" y="114" width="22" height="40" rx="3" fill="#475569"/>
    <text x="735" y="138" text-anchor="middle" fill="#f8fafc" font-size="6.8" transform="rotate(-90 735 138)">BAK</text>
  </svg>
  <div class="svg-cap">图 2：UFS 4.0 (4 KiB 扇区) 缩容与还原原厂前后对比示意图</div>
</div>

<div class="page-break"></div>
<h2><span class="num">02</span>单文件图形向导 PKR110-iOS26-Tool.exe 与全链路流程</h2>
<p>仓库根目录已精简为<strong>两个入口</strong>：<strong><code>PKR110-iOS26-Tool.exe</code></strong>（开源 C# 5 WinForms 10 步集成向导，源码见 <code>tools/launcher/</code>，每一步执行前都会弹窗说明操作内容与风险并取得用户同意）和独立脚本 <strong><code>restore-stock.cmd</code></strong>（彻底退出并恢复原厂 GPT）。所有底层 <code>.ps1</code> / <code>.sh</code> / <code>.py</code> 脚本完整保留在 <code>scripts/</code> 目录下。</p>

<div class="svg-card">
  <svg width="100%" viewBox="0 0 760 148" xmlns="http://www.w3.org/2000/svg">
    <defs>
      <marker id="arr2" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">
        <path d="M 0 1 L 10 5 L 0 9 z" fill="#0284c7"/>
      </marker>
    </defs>
    <rect x="10" y="14" width="130" height="48" rx="7" fill="#f0f9ff" stroke="#0284c7" stroke-width="1.4"/>
    <text x="75" y="34" text-anchor="middle" fill="#0c4a6e" font-size="9" font-weight="bold">1. pull-phone.cmd</text>
    <text x="75" y="49" text-anchor="middle" fill="#0369a1" font-size="7.6">只读拉取 FDT/固件/UEFI</text>
    <line x1="140" y1="38" x2="158" y2="38" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="160" y="14" width="130" height="48" rx="7" fill="#f0f9ff" stroke="#0284c7" stroke-width="1.4"/>
    <text x="225" y="34" text-anchor="middle" fill="#0c4a6e" font-size="9" font-weight="bold">2. backup-gpt.cmd</text>
    <text x="225" y="49" text-anchor="middle" fill="#0369a1" font-size="7.6">只读备份 GPT + 校准分区</text>
    <line x1="290" y1="38" x2="308" y2="38" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="310" y="14" width="138" height="48" rx="7" fill="#fff7ed" stroke="#ea580c" stroke-width="1.4"/>
    <text x="379" y="34" text-anchor="middle" fill="#9a3412" font-size="9" font-weight="bold">3. partition-ios.cmd</text>
    <text x="379" y="49" text-anchor="middle" fill="#c2410c" font-size="7.6">TWRP 无损缩容 F2FS</text>
    <line x1="448" y1="38" x2="466" y2="38" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="468" y="14" width="134" height="48" rx="7" fill="#f0f9ff" stroke="#0284c7" stroke-width="1.4"/>
    <text x="535" y="34" text-anchor="middle" fill="#0c4a6e" font-size="9" font-weight="bold">4. unpack-ipsw.cmd</text>
    <text x="535" y="49" text-anchor="middle" fill="#0369a1" font-size="7.6">AEA 解密 + 7z + mkapfs</text>
    <line x1="602" y1="38" x2="620" y2="38" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="622" y="14" width="128" height="48" rx="7" fill="#0f172a" stroke="#0ea5e9" stroke-width="1.6"/>
    <text x="686" y="34" text-anchor="middle" fill="#f8fafc" font-size="9" font-weight="bold">5. build.cmd</text>
    <text x="686" y="49" text-anchor="middle" fill="#7dd3fc" font-size="7.6">编内核/UEFI/96MiB镜像</text>
    <path d="M 686 62 L 686 76 L 106 76 L 106 88" fill="none" stroke="#0284c7" stroke-width="1.6" marker-end="url(#arr2)"/>
    <rect x="30" y="90" width="152" height="46" rx="7" fill="#dcfce7" stroke="#16a34a" stroke-width="1.5"/>
    <text x="106" y="109" text-anchor="middle" fill="#14532d" font-size="9" font-weight="bold">6. ramboot.cmd</text>
    <text x="106" y="124" text-anchor="middle" fill="#166534" font-size="7.6">内存无损启动测试（首选）</text>
    <line x1="182" y1="113" x2="210" y2="113" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="212" y="90" width="152" height="46" rx="7" fill="#fef3c7" stroke="#d97706" stroke-width="1.5"/>
    <text x="288" y="109" text-anchor="middle" fill="#78350f" font-size="9" font-weight="bold">7. flash-bootb.cmd</text>
    <text x="288" y="124" text-anchor="middle" fill="#92400e" font-size="7.4">仅刷对侧槽位（a↔b 自动）</text>
    <line x1="364" y1="113" x2="392" y2="113" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="394" y="90" width="156" height="46" rx="7" fill="#e0f2fe" stroke="#0284c7" stroke-width="1.4"/>
    <text x="472" y="109" text-anchor="middle" fill="#0c4a6e" font-size="9" font-weight="bold">switch-android.cmd</text>
    <text x="472" y="124" text-anchor="middle" fill="#0369a1" font-size="7.6">一键切回原厂安卓 Slot A</text>
    <line x1="550" y1="113" x2="578" y2="113" stroke="#0284c7" stroke-width="1.8" marker-end="url(#arr2)"/>
    <rect x="580" y="90" width="150" height="46" rx="7" fill="#fee2e2" stroke="#dc2626" stroke-width="1.4"/>
    <text x="655" y="109" text-anchor="middle" fill="#991b1b" font-size="9" font-weight="bold">restore-stock.cmd</text>
    <text x="655" y="124" text-anchor="middle" fill="#b91c1c" font-size="7.6">校验写回原厂 GPT 备份</text>
  </svg>
  <div class="svg-cap">图 3：从 GitHub 源码 ZIP 到实机启动、切换安卓与原厂还原的全链路流程</div>
</div>

<h3>2.1 根目录 9 个一键启动器完整参数与安全护栏速查表</h3>
<table>
  <thead>
    <tr>
      <th style="width:20%">启动器文件</th>
      <th style="width:12%">风险等级</th>
      <th style="width:14%">手机状态要求</th>
      <th style="width:28%">核心功能与输出位置</th>
      <th style="width:26%">常用参数 / 安全确认</th>
    </tr>
  </thead>
  <tbody>
    <tr><td class="nowrap"><code>build.cmd</code></td><td class="st-ok">无（离线）</td><td>无需连接</td><td>WSL2 自动编 <code>xnuloader</code>、<code>ath12k.o</code>、<code>usbcdc</code>、XNU 12377、<code>userland</code>、<code>BootShim</code> 及 96 MiB 镜像 → <code>out\</code></td><td><code>-Target all|check|deps|kernel|userland|uefi|ipsw|bootimg</code>、<code>-Jobs N</code>、<code>-NoApt</code></td></tr>
    <tr><td class="nowrap"><code>pull-phone.cmd</code></td><td class="st-ok">低（只读）</td><td>安卓 + Root ADB</td><td>只读导出 <code>/sys/firmware/fdt</code>、<code>boot/uefi/xbl</code> 与固件目录 → <code>inputs\</code></td><td><code>-DryRun</code>、<code>-SkipFirmware</code>、<code>-AutoDownloadPlatformTools</code></td></tr>
    <tr><td class="nowrap"><code>unpack-ipsw.cmd</code></td><td class="st-ok">无（离线）</td><td>无需连接</td><td>解析 <code>BuildManifest.plist</code>、解密 <code>.aea</code>、7z 解包、可选组装 <code>root-pkr110.apfs</code></td><td>支持拖放 <code>.ipsw</code>；<code>-MakeApfs</code>、<code>-OutDir</code>、<code>-DryRun</code></td></tr>
    <tr><td class="nowrap"><code>backup-gpt.cmd</code></td><td class="st-ok">低（只读）</td><td>安卓 + Root ADB</td><td>只读导出主/备 GPT 与 <code>persist/modemst1/2/fsg/fsc</code> + <code>SHA256SUMS.txt</code></td><td><code>-BackupDir</code>、<code>-DryRun</code>、<code>-AutoDownloadPlatformTools</code></td></tr>
    <tr><td class="nowrap"><code>partition-ios.cmd</code></td><td class="sev-high">中-高（无损）</td><td>TWRP 已解密 <code>/data</code></td><td>调用 <code>f2fs-shrink</code> 在线无损缩容 F2FS、卸载后改 GPT 建 <code>darwin*</code>（<strong>保留安卓数据</strong>）</td><td><code>-IosGib 64</code>、<code>-DryRun</code>；须输入 <code>I UNDERSTAND DATA LOSS RISK</code></td></tr>
    <tr><td class="nowrap"><code>ramboot.cmd</code></td><td class="st-ok">低（无损）</td><td>ABL Fastboot</td><td><code>fastboot boot</code> 内存启动（不动任何分区），28 秒后探测 <code>COM5</code></td><td>支持拖放 <code>.img</code>；<code>-FromAdb</code>、<code>-DryRun</code>；校验 96 MiB</td></tr>
    <tr><td class="nowrap"><code>flash-bootb.cmd</code></td><td class="st-part">中（改 boot_b）</td><td>ABL Fastboot</td><td>仅刷入 <code>boot_b</code> 并设活动槽位为 <code>b</code>（<strong>永不动 <code>boot_a</code></strong>）</td><td>支持拖放 <code>.img</code>；须输入 <code>YES</code>；强制校验 96 MiB</td></tr>
    <tr><td class="nowrap"><code>switch-android.cmd</code></td><td class="st-ok">低（切槽位）</td><td>ABL Fastboot</td><td>执行 <code>set_active a</code> 并重启回原厂 ColorOS 安卓</td><td><code>-Serial &lt;id&gt;</code>、<code>-DryRun</code></td></tr>
    <tr><td class="nowrap"><code>restore-stock.cmd</code></td><td class="sev-high">中-高（保留）</td><td>TWRP 或 Root 安卓</td><td>校验 <code>SHA256SUMS.txt</code> 与 CRC32 后写回原厂 GPT，仅移 <code>darwin*</code>（<strong>保留安卓数据</strong>）</td><td><code>-BackupDir &lt;目录&gt;</code>；须输入 <code>RESTORE STOCK</code></td></tr>
  </tbody>
</table>
<div class="alert alert-info">
  <strong>编码与输入法提醒：</strong>全部 <code>.cmd</code> 启动器均内置 <code>chcp 65001 &gt;nul</code>（UTF-8 无 BOM），全部 <code>.ps1</code> 后端脚本采用 UTF-8 带 BOM 并显式锁定 UTF-8 输出，中文显示清晰无乱码。输入 <code>YES</code>、<code>I UNDERSTAND DATA LOSS RISK</code>、<code>RESTORE STOCK</code> 前请务必先切换为<strong>英文输入法</strong>。
</div>

<div class="page-break"></div>
<h2><span class="num">03</span>保姆级 8 阶段详细分步演示</h2>
<p>每一步均严格拆分为<strong>前置条件 → 操作命令 → 预期正常输出 → 如何验收 → 失败止损动作</strong>五项。请务必按顺序推进，上一阶段未验收通过前切勿进入下一阶段！</p>

<div class="stage">
  <div class="sh">阶段 0：电脑与手机环境准备（必做，约 10 分钟）</div>
  <ul>
    <li><strong>前置条件：</strong>Windows 10/11（64 位）；预留至少 <strong>40 GB</strong> 可用磁盘空间；手机已解锁 Bootloader 并已 Root（Magisk / KernelSU / APatch）；电量 <strong>≥60%</strong>；已备份手机上所有微信记录/照片/联系人等个人资料；准备原厂 USB 数据线并<strong>直连电脑主板后置 USB 口</strong>（禁用拓展坞/延长线）。</li>
    <li><strong>操作命令（管理员 PowerShell）：</strong></li>
  </ul>
  <pre>wsl -l -v                                # 核查是否已安装 Ubuntu 且 VERSION 为 2
wsl --install -d Ubuntu-24.04            # 若未安装，执行此命令并重启电脑一次</pre>
  <ul>
    <li><strong>其他操作：</strong>将 GitHub 下载的 ZIP 解压到<strong>不含中文与空格</strong>的路径（如 <code>C:\pkr110-ios26\</code>）；手机开启「开发者选项 → USB 调试」并插线点击「一律允许」；打开 Root 管理器 → 超级用户 → 给 <strong><code>Shell</code>（<code>com.android.shell</code>）</strong> 授予 Root 权限。</li>
    <li><strong>验收标准：</strong><code>wsl -l -v</code> 显示 <code>Ubuntu-24.04  Running/Stopped  2</code>；<code>adb shell su -c "id -u"</code> 输出 <code>0</code>。</li>
    <li><strong>失败止损：</strong>若 <code>VERSION</code> 为 <code>1</code>，执行 <code>wsl --set-version Ubuntu-24.04 2</code>；若 <code>id -u</code> 不为 <code>0</code>，重新检查 Root 管理器中 Shell 权限开关（见第 4.2 节）。</li>
  </ul>
</div>

<div class="stage">
  <div class="sh">阶段 1：手机侧 100% 只读拉取设备树与固件（安全无写入）</div>
  <ul>
    <li><strong>前置条件：</strong>阶段 0 已验收通过；手机处于正常开机安卓桌面。</li>
    <li><strong>操作命令（在仓库根目录 PowerShell 执行，或直接双击 <code>pull-phone.cmd</code>）：</strong></li>
  </ul>
  <pre>.\pull-phone.cmd -DryRun                 # 第 1 次：仅预览命令，确认逻辑无误
.\pull-phone.cmd -AutoDownloadPlatformTools   # 第 2 次：正式只读拉取（缺 adb 时自动下载官方工具）</pre>
  <ul>
    <li><strong>预期正常输出：</strong>打印 <code>目标设备 : pkr110（当前活动槽位: _a）</code>，依次导出 <code>pkr110.fdt</code>、<code>boot_a.img</code>/<code>uefi_a.img</code>/<code>xbl_a.img</code> 及 firmware tar 包，最后显示 <code>[完成] 只读拉取结束</code>。</li>
    <li><strong>验收标准：</strong>检查 <code>inputs\pkr110.fdt</code> 文件存在且大于 0 字节；<code>inputs\phone-pull\SOURCE.txt</code> 存在且记录了设备名与槽位。</li>
    <li><strong>失败止损：</strong>若报错 <code>未检测到在线安卓设备</code> 或 <code>未获得 Root ADB 权限</code>，请勿强行重试后续步骤，先按第 4.2 节排查 USB 调试与 Root 授权。<strong>拉取的文件严禁上传或外传！</strong></li>
  </ul>
</div>

<div class="stage">
  <div class="sh">阶段 2：100% 只读备份原厂 GPT 分区表与校准分区（保命操作！）</div>
  <ul>
    <li><strong>前置条件：</strong>阶段 1 已通过；手机仍处于 Root 安卓桌面，USB 连接稳定。</li>
    <li><strong>操作命令（双击 <code>backup-gpt.cmd</code> 或 PowerShell 执行）：</strong></li>
  </ul>
  <pre>.\backup-gpt.cmd -DryRun                 # 预览确认只读步骤
.\backup-gpt.cmd                         # 正式只读导出并自动执行 CRC32 校验</pre>
  <ul>
    <li><strong>预期正常输出：</strong>生成 <code>backups\gpt-YYYYMMDD-HHMMSS\</code> 目录，内含 <code>gpt-primary.live</code>（24 KiB）、<code>gpt-backup.live</code>（20 KiB）、<code>sda-blocks-4k.txt</code>、<code>persist.img</code>、<code>modemst1.img</code>、<code>modemst2.img</code>、<code>fsg.img</code>、<code>fsc.img</code> 与 <code>SHA256SUMS.txt</code>，终端结尾必须显示：<code>OK: GPT 备份校验通过（共 ... 个 LBA，... 个分区）</code> 与 <code>[完成] 已校验的只读备份保存在: ...</code>。</li>
    <li><strong>验收标准：</strong>打开备份文件夹核对上述文件均非 0 字节；<strong>立刻将整个 <code>backups\gpt-*\</code> 文件夹额外复制到 U 盘或网盘做双份离线保存！</strong></li>
    <li><strong>失败止损：</strong>若提示 <code>GPT 备份校验失败</code> 或 <code>CRC32 校验不匹配</code>，说明 USB 传输有误，<strong>绝对禁止进入阶段 3</strong>，请更换主板 USB 口与数据线重新备份直到出现 <code>OK:</code>。</li>
  </ul>
</div>

<div class="page-break"></div>
<div class="stage">
  <div class="sh">阶段 3：在 TWRP 中在线无损缩容 userdata 创建 iOS 分区（保留安卓数据！）</div>
  <ul>
    <li><strong>前置条件：</strong>已进入兼容的 <strong>TWRP Recovery</strong>，输入锁屏密码<strong>解密并读写挂载 <code>/data</code></strong>，并在 TWRP 挂载菜单中<strong>关闭 MTP</strong>；阶段 2 备份已校验保存双份；电量 ≥60%，全程不断电/不碰线。</li>
    <li><strong>操作命令：</strong></li>
  </ul>
  <pre>.\partition-ios.cmd -IosGib 64 -DryRun   # 第 1 次：干跑预览 TWRP 无损缩容步骤
.\partition-ios.cmd -IosGib 64 -BackupDir backups\gpt-你的时间戳   # 第 2 次：自动编 f2fs-shrink → shrink → 卸载 → 写 GPT</pre>
  <ul>
    <li><strong>脚本自动执行的无损顺序：</strong>① 编译并推送静态 AArch64 <code>f2fs-shrink</code> 到 <code>/tmp</code>；② <code>probe</code> 读取当前 F2FS 块数；③ <code>carve</code> 规划 1 MiB 对齐方案（确认 <code>pre_userdata_byte_identical: true</code>）；④ 输入英文 <code>I UNDERSTAND DATA LOSS RISK</code> 后调用内核 <code>F2FS_IOC_RESIZE_FS</code> <strong>在线无损搬移尾部数据</strong>；⑤ 干净卸载 <code>/data</code>（绝不强制卸载）并通过 <code>offline</code> 校验双份超级块；⑥ <strong>立即写入新主/备 GPT（中间绝不重启！）</strong>。</li>
    <li><strong>验收标准：</strong>看到 <code>[完成] TWRP 无损缩容 F2FS 与新 GPT 写入全部完成！</code> 后，<strong>直接重启回原厂安卓</strong>，原有应用、照片与数据完好无损，无需格式化！</li>
    <li><strong>失败止损：</strong>若 <code>shrink</code> 或 <code>umount</code> 报错，<strong>原 GPT 尚未改动</strong>，直接查 TWRP <code>dmesg</code> 或关闭 MTP 后处理（见第 4.3 节）；若 GPT 写一半出错，保持 TWRP 勿重启并立刻写回原厂备份。</li>
  </ul>
</div>

<div class="stage">
  <div class="sh">阶段 4：离线解密 IPSW 刷机包与组装 APFS 根镜像</div>
  <ul>
    <li><strong>前置条件：</strong>已自行合法获取 <strong>iOS 26.6.2 (23G90)</strong> 的 <code>.ipsw</code> 文件并放入 <code>inputs\</code> 目录；WSL 中已安装 <code>unzip</code>、<code>7z</code>（<strong>必须 ≥23 版本</strong>）、<code>python3</code>；磁盘剩余空间 ≥35 GB；电脑能正常访问 <code>wkms-public.apple.com</code>。</li>
    <li><strong>操作命令（支持直接把 <code>.ipsw</code> 拖放到 <code>unpack-ipsw.cmd</code> 上）：</strong></li>
  </ul>
  <pre>.\unpack-ipsw.cmd -MakeApfs -DryRun      # 预览解包与 APFS 组装流程
.\unpack-ipsw.cmd -MakeApfs              # 自动解密 .aea、7z 解包并生成 root-pkr110.apfs</pre>
  <ul>
    <li><strong>预期正常输出：</strong>依次显示 <code>检测到固件版本: iOS 26.6.2 (23G90)</code>、<code>正在解密 AEA 载荷...</code>、<code>完成 rootfs</code> / <code>cryptex/os</code> / <code>cryptex/app</code>、<code>已提取 DeviceTree.bin</code>、<code>正在调用 mkapfs.py 组装 APFS 镜像</code>。</li>
    <li><strong>验收标准：</strong><code>out\ipsw-unpacked\</code> 下存在 <code>BuildManifest.plist</code>、<code>rootfs\.done</code>、<code>dyld</code> 与非空的 <code>root-pkr110.apfs</code>（文件偏移 32..35 字节魔数应为 <code>NXSB</code>）。若需打包启动镜像，请按 <code>inputs\README.md</code> 将所需的 APFS/UEFI 文件放到 <code>inputs\</code>。</li>
    <li><strong>失败止损：</strong>若 <code>7z</code> 报错不支持 APFS 或 <code>.aea</code> 解密失败，请立刻跳转第 4.4 节升级 7-Zip 或排查网络代理。</li>
  </ul>
</div>

<div class="stage">
  <div class="sh">阶段 5：Windows 一键编译内核、Userland、BootShim 与 96 MiB 镜像</div>
  <ul>
    <li><strong>前置条件：</strong>WSL2 正常运行；首次冷构建建议预留 15–30 分钟并保持 GitHub 网络畅通。</li>
    <li><strong>操作命令：</strong></li>
  </ul>
  <pre>.\build.cmd -Target check                # 1) 检查环境、依赖与工具链状态
.\build.cmd -Target uefi                 # 2) 生成 BootShim.bin（256 B）；有 DXE 驱动则同时编 uefi_fd.bin
.\build.cmd -Target userland             # 3) 编译 11 个核心 ARM64 iOS 工具与 libmetal_compat.dylib
.\build.cmd                              # 4) 全量编译 xnuloader + ath12k.o + usbcdc + XNU 12377 + 打包 bootimg</pre>
  <ul>
    <li><strong>预期正常输出：</strong><code>userland</code> 结尾打印 <code>成功 11 个，失败 0 个</code>；<code>uefi</code> 打印 <code>已生成 .../BootShim.bin（256 B...）</code>；全量构建若 <code>inputs\</code> 齐全会生成 <code>out\boot-ios-pkr110-stage58i.img</code> 与 <code>out\SHA256SUMS.txt</code>。</li>
    <li><strong>验收标准：</strong>检查 <code>out\mach.development.bcm2837</code> 存在（约 17 MB）；若已打包镜像，<strong><code>out\boot-ios-pkr110-stage58i.img</code> 文件大小必须精确为 <code>100,663,296</code> 字节（96 MiB）</strong>！</li>
    <li><strong>失败止损：</strong>若某一步提示下载超时或缺少工具，请查阅第 4.1 节；已拉取的依赖有缓存，修正问题后直接重跑对应命令即可断点继续。</li>
  </ul>
</div>

<div class="page-break"></div>
<div class="stage">
  <div class="sh">阶段 6：首次无损 RAM-boot 实机测试（强烈首选！不动任何分区！）</div>
  <ul>
    <li><strong>前置条件：</strong>已获得精确为 <code>100,663,296</code> 字节的 <code>out\boot-ios-pkr110-stage58i.img</code>；手机已同时按住 <strong>音量减 + 电源键</strong> 进入 <strong>ABL Fastboot</strong> 界面（黑底文字 Fastboot）。</li>
    <li><strong>操作命令（或直接双击 <code>ramboot.cmd</code>）：</strong></li>
  </ul>
  <pre>.\ramboot.cmd -DryRun                    # 干跑确认镜像大小与 SHA-256
.\ramboot.cmd                            # 正式内存启动（如处于 xnuloader fastboot 会自动切回 ABL）</pre>
  <ul>
    <li><strong>预期正常输出：</strong>打印 <code>镜像大小 : 100663296 字节</code> → <code>fastboot boot</code> 发送镜像成功 → <strong>自动等待 28 秒完成 XNU USB Dual-CDC 枚举</strong> → 被动探测 <code>COM5</code> 返回 <code>hotd</code> 在线响应，手机屏幕点亮进入 iOS 26 锁屏/桌面。</li>
    <li><strong>验收标准：</strong>打开 Windows「设备管理器 → 端口 (COM 和 LPT)」确认出现两个 USB 串行设备（<code>COM4</code> 内核日志、<code>COM5</code> <code>hotd</code> RPC）；执行 <code>python scripts\windows\hot.py --port COM5 ping</code> 正常返回。</li>
    <li><strong>失败止损：</strong>因为是纯内存启动，<strong>只要长按电源键 10 秒强制重启就会无损回到原厂安卓！</strong>若卡黑屏/苹果 Logo 超过 60 秒，请用串口工具抓 <code>COM4</code> 最后 100 行日志并对照第 4.5 节排查。</li>
  </ul>
</div>

<div class="stage">
  <div class="sh">阶段 7：可选刷入当前安卓对侧槽位实现双系统与一键切回安卓</div>
  <ul>
    <li><strong>前置条件：</strong>已在阶段 6 中通过 RAM-boot 实机确认触控、显示、Wi-Fi、蓝牙、蜂窝等基础功能正常。</li>
    <li><strong>操作方式：</strong>在 <code>PKR110-iOS26-Tool.exe</code> 第 10 步勾选「刷入当前安卓对侧槽位」，或在 PowerShell 运行：</li>
  </ul>
  <pre>powershell -ExecutionPolicy Bypass -File scripts\windows\flash-pkr110.ps1 -Mode flash-opposite
powershell -ExecutionPolicy Bypass -File scripts\windows\flash-pkr110.ps1 -Mode switch-android</pre>
  <ul>
    <li><strong>动态槽位保护：</strong>自动读取 <code>backups\android-slot.txt</code>（或经 ADB/Fastboot 实时检测），<strong>若安卓在 Slot a 则刷入 <code>boot_b</code>；若安卓在 Slot b 则刷入 <code>boot_a</code></strong>（不一定是 B 分区），并硬性拦截任何误覆盖原厂安卓槽位的指令。</li>
    <li><strong>失败止损：</strong>万一对侧槽位启动异常，同时按住音量减 + 电源键回 Fastboot，点击向导底部「切回原厂安卓」即可立刻恢复原厂安卓！</li>
  </ul>
</div>

<div class="stage">
  <div class="sh">阶段 8：彻底退出并恢复手机原厂 GPT（保留安卓数据！）</div>
  <ul>
    <li><strong>前置条件：</strong>已从 <code>backups\gpt-*\</code> 找到阶段 2 保存的原厂备份目录且 <code>SHA256SUMS.txt</code> 完整无篡改；处于 TWRP 或原厂安卓 Slot A（Root ADB）状态。</li>
    <li><strong>操作命令：</strong></li>
  </ul>
  <pre>.\restore-stock.cmd -BackupDir backups\gpt-你的时间戳 -DryRun   # 先干跑预览
.\restore-stock.cmd -BackupDir backups\gpt-你的时间戳           # 英文输入法逐字输入 RESTORE STOCK</pre>
  <ul>
    <li><strong>预期正常输出：</strong>先校验 <code>SHA256SUMS.txt</code> 与主/备 GPT CRC32 全部通过，写回 <code>gpt-primary.live</code> 与 <code>gpt-backup.live</code>，仅移除 <code>darwin</code> / <code>darwin_var</code> / <code>darwin_nvram</code> 分区并打印 <code>[完成] 原厂 GPT 已写回（安卓数据保留）</code>。</li>
    <li><strong>恢复后验收：</strong>切回 Slot A 重启进入安卓，<strong>原有数据完好保留无需格式化</strong>，安卓 <code>fs_mgr</code>（或 TWRP Resize File System）会自动将 <code>userdata</code> 扩回原始满容量；如需清理 <code>boot_b</code>，可刷回官方完整 ColorOS 包。</li>
    <li><strong>最高警告：</strong><strong>在确认原厂 GPT 与官方 <code>boot_a</code>/<code>boot_b</code> 均已完全恢复之前，绝对禁止重新上锁 Bootloader！</strong>否则设备会立即触发 AVB 校验失败变砖。</li>
  </ul>
</div>

<div class="page-break"></div>
<h2><span class="num">04</span>完整报错排查手册（5 大类 28 项高频真实报错）</h2>
<p>遇到报错时请先定位其所属阶段，再按下方表格逐项核查根因与修复命令。绝大部分问题都无需重头来过。</p>

<h3>4.1 Windows / WSL2 / 编译构建报错（7 项）</h3>
<table>
  <thead>
    <tr><th style="width:27%">报错信息 / 现象</th><th style="width:22%">常见原因</th><th style="width:51%">检查方法与修复步骤</th></tr>
  </thead>
  <tbody>
    <tr><td><code>未检测到 WSL2</code> / <code>无法启动 WSL</code></td><td>未安装 WSL2 或发行版版本仍为 WSL1</td><td>管理员 PowerShell 运行 <code>wsl -l -v</code>；若未安装执行 <code>wsl --install -d Ubuntu-24.04</code> 并重启；若 <code>VERSION=1</code> 执行 <code>wsl --set-version Ubuntu-24.04 2</code>。</td></tr>
    <tr><td><code>$'\r': command not found</code> 或补丁失败</td><td>GitHub ZIP 解压后脚本含 CRLF 换行</td><td>请始终通过根目录 <code>.\build.cmd</code> 运行（自动规范换行）；手动执行时先跑 <code>sed -i 's/\r$//' 脚本名.sh</code>。</td></tr>
    <tr><td>命令行中文显示问号 / 乱码</td><td>旧控制台代码页非 UTF-8 或脚本丢 BOM</td><td>直接双击 <code>.cmd</code>（已含 <code>chcp 65001 &gt;nul</code>）；或在 Windows Terminal / PowerShell 中先运行 <code>[Console]::OutputEncoding=[Text.Encoding]::UTF8</code>。</td></tr>
    <tr><td><code>无法拉取提交</code> / <code>下载超时</code></td><td>GitHub 网络波动或 API 限流</td><td>在 WSL 中配置代理 <code>export HTTPS_PROXY=http://主机:端口</code> 后重跑 <code>.\build.cmd -Target deps</code>；下载已缓存部分会自动跳过。</td></tr>
    <tr><td><code>缺少 clang-19</code> / <code>缺少 cctools</code></td><td>首次冷构建跳过依赖步骤</td><td>不要加 <code>-NoApt</code>，执行 <code>.\build.cmd -Target deps</code>；若手动装过 Theos，可在 <code>pkr110-build.conf</code> 中显式指定 <code>CCTOOLS=路径</code>。</td></tr>
    <tr><td><code>No space left on device</code></td><td>WSL 虚拟磁盘或 C 盘空间耗尽</td><td>预留至少 <strong>40 GB</strong> 可用空间；可通过 <code>.\build.cmd -WorkDir /mnt/d/pkr110-build</code> 或清理无用镜像释放空间。</td></tr>
    <tr><td><code>暂未打包启动镜像（缺少输入文件）</code></td><td><code>inputs\</code> 目录缺少设备专有文件</td><td>内核已编好（<code>out\mach.development.bcm2837</code>）；按 <code>inputs\README.md</code> 补齐 <code>pkr110.fdt</code>、<code>uefi_fd.bin</code>、<code>root-pkr110.apfs</code> 等后执行 <code>.\build.cmd -Target bootimg</code>。</td></tr>
  </tbody>
</table>

<h3>4.2 ADB / Fastboot / USB 驱动报错（5 项）</h3>
<table>
  <thead>
    <tr><th style="width:27%">报错信息 / 现象</th><th style="width:22%">常见原因</th><th style="width:51%">检查方法与修复步骤</th></tr>
  </thead>
  <tbody>
    <tr><td><code>未检测到在线安卓设备</code> / <code>unauthorized</code></td><td>未开启 USB 调试、线材仅充电或手机未授权</td><td>换原厂数据线插主板后置口；运行 <code>adb devices</code>；若是 <code>unauthorized</code> 解锁手机屏幕勾选「一律允许 USB 调试」后重插。</td></tr>
    <tr><td><code>ADB Shell 未取得 Root 权限</code></td><td>Root 管理器未放行 <code>Shell</code></td><td>打开 Magisk / KernelSU / APatch → 超级用户管理 → 搜索并开启 <strong><code>Shell</code>（<code>com.android.shell</code>）</strong> 的 Root 授权；再跑 <code>adb shell su -c "id -u"</code> 确认输出 <code>0</code>。</td></tr>
    <tr><td><code>未检测到任何 Fastboot 设备</code></td><td>未进入 Fastboot 或 Windows 缺驱动</td><td>关机后按住音量减 + 电源键进入 Fastboot；打开设备管理器看有无带黄色感叹号的 <code>Android</code> 设备，手动指定 Google USB Bootloader 驱动或运行 <code>scripts\windows\fix-fastboot-driver.sh</code>。</td></tr>
    <tr><td><code>fastboot devices</code> 显示 <code>xnuloader</code></td><td>停留在驻留引导器 fastboot，无法 <code>fastboot boot</code></td><td>运行 <code>fastboot -s xnuloader reboot-bootloader</code> 返回 ABL Fastboot（<code>ramboot.cmd</code> 与 <code>flash-bootb.cmd</code> 已自动检测并处理）。</td></tr>
    <tr><td><code>启动镜像必须严格为 96 MiB</code></td><td>拖放了错误的中间产物文件</td><td>仅可刷入或启动 <code>100,663,296</code> 字节的 AVB 镜像（如 <code>out\boot-ios-pkr110-stage58i.img</code>），<strong>切勿</strong>使用 <code>standalone-payload*.bin</code>。</td></tr>
  </tbody>
</table>

<div class="page-break"></div>
<h3>4.3 GPT 备份 / TWRP 无损缩容 / 还原原厂报错（7 项）</h3>
<table>
  <thead>
    <tr><th style="width:27%">报错信息 / 现象</th><th style="width:22%">常见原因</th><th style="width:51%">检查方法与修复步骤</th></tr>
  </thead>
  <tbody>
    <tr><td><code>GPT 头/分区项表 CRC32 校验不匹配</code></td><td>ADB 传输中途出错或备份文件截断损坏</td><td><strong>绝对不要继续缩容或写回！</strong>换主板后置 USB 口与原厂线，重新执行 <code>.\backup-gpt.cmd</code> 直至结尾出现 <code>OK: GPT 备份校验通过</code>。</td></tr>
    <tr><td><code>GPT 中已存在分区 'darwin'</code></td><td>设备之前已经被缩容分区过</td><td>运行 <code>python3 scripts/wsl/pkr110_gpt_tool.py inspect --primary gpt-primary.live --backup gpt-backup.live</code> 查看现状；如需重新调整大小，先用原厂备份执行 <code>restore-stock.cmd</code>。</td></tr>
    <tr><td><code>低于安全下限 (32 GiB)</code></td><td><code>-IosGib</code> 参数设定超过可用范围</td><td>调小 <code>-IosGib</code>（例如 256 GB 机型建议设 <code>64</code>，也可设为 <code>0</code> 由脚本自动按 45% 规划）。</td></tr>
    <tr><td>缩容后安卓卡开机或提示数据损坏</td><td>误跳过了 <code>f2fs-shrink</code> 在线缩容直接改了 GPT</td><td><strong>切勿直接 Format Data！</strong>先运行 <code>restore-stock.cmd</code> 还原原厂 GPT 进安卓确认数据完好，再按 TWRP 无损流程重做。</td></tr>
    <tr><td><code>ro.twrp.version</code> 为空 / <code>umount /data</code> 失败</td><td>未进入 TWRP、未解密或 MTP 仍占用 <code>/data</code></td><td>先进入兼容 TWRP 解密挂载 <code>/data</code> 并<strong>关闭 MTP</strong>；<strong>严禁使用 <code>umount -l/-f</code> 强制卸载</strong>，原 GPT 未受影响。</td></tr>
    <tr><td><code>F2FS_IOC_RESIZE_FS</code> 报 <code>ENOTTY</code> / <code>ENOSPC</code></td><td>TWRP 内核不支持在线缩容或剩余空间不足</td><td><code>ENOTTY</code> 须更换支持在线缩容的兼容 TWRP；<code>ENOSPC</code> 请清理安卓大文件缓存或调小 <code>-IosGib</code>（勿强改 GPT）。</td></tr>
    <tr><td><code>SHA-256 校验不匹配，已拒绝写回</code></td><td>备份文件被误改或磁盘静默损坏</td><td>脚本已自动拦截防止变砖！请改用之前离线复制到 U 盘/网盘的第二份原始备份目录重新执行 <code>restore-stock.cmd</code>。</td></tr>
  </tbody>
</table>

<h3>4.4 IPSW 解密与 APFS 构建报错（4 项）</h3>
<table>
  <thead>
    <tr><th style="width:27%">报错信息 / 现象</th><th style="width:22%">常见原因</th><th style="width:51%">检查方法与修复步骤</th></tr>
  </thead>
  <tbody>
    <tr><td><code>7z</code> 报错 <code>Unsupported Method</code> 或无法读取 APFS</td><td>WSL 自带的 <code>p7zip</code> 版本低于 23</td><td>检查 <code>7z | head -n 3</code>；Ubuntu 24.04 请执行 <code>sudo apt install 7zip</code> 升级至 ≥23 版本，再重跑 <code>unpack-ipsw.cmd</code>。</td></tr>
    <tr><td>下载 <code>blacktop/ipsw</code> 失败</td><td>GitHub Releases 下载受限或超时</td><td>设置代理后重试，或手动下载 <code>ipsw_3.1.594_linux_x86_64.tar.gz</code> 解压放到 WSL 的 <code>/usr/local/bin/ipsw</code> 并 <code>chmod +x</code>。</td></tr>
    <tr><td><code>AEA 解密失败</code></td><td>无法连通 Apple WKMS 公钥接口</td><td>在 WSL 中测试 <code>curl -I https://wkms-public.apple.com</code>；确保代理正常后重跑；也可用 <code>python3 scripts/wsl/aea-key.py 目标.aea</code> 单独核查密钥提取。</td></tr>
    <tr><td><code>mkapfs.py</code> 参数或空间报错</td><td>磁盘空间不足、手动参数错误或暂存区混入杂物</td><td>正确调用格式：<code>python3 scripts/wsl/mkapfs.py -o 输出.apfs iOS26Root=源目录</code>；打包前确保源目录内<strong>没有 <code>.bak*</code> 备份文件</strong>。</td></tr>
  </tbody>
</table>

<div class="alert alert-info">
  <strong>排查小技巧：</strong>遇到 <code>partition-ios.cmd</code> 或 <code>restore-stock.cmd</code> 确认短语总提示取消时，多半是因为中文输入法输出了全角空格或大小写错误。按 <code>Shift</code> 或 <code>Win+Space</code> 切回纯净英文输入法后逐字输入即可。
</div>

<div class="page-break"></div>
<h3>4.5 iOS 26 运行期与硬件诊断报错（5 项）</h3>
<table>
  <thead>
    <tr><th style="width:27%">异常现象 / 报错</th><th style="width:22%">常见原因</th><th style="width:51%">检查方法与修复步骤</th></tr>
  </thead>
  <tbody>
    <tr><td>黑屏 / 卡苹果 Logo 超过 60 秒</td><td>boot-args 错误、DTB 不匹配或内核早期崩溃</td><td>打开串口工具监听 <code>COM4</code>，记录启动最后 100 行内核日志；长按电源 10 秒重启回 Fastboot / 安卓；确认 <code>inputs\pkr110.fdt</code> 来自本机。</td></tr>
    <tr><td><code>hot.py --port COM5</code> 连接超时</td><td>开机未满 28 秒或调用过快阻塞 DWC3</td><td><code>fastboot boot</code> 后务必等满 <strong>28 秒</strong>；检查设备管理器是否存在 <code>COM5</code>；连续调用 <code>hot.py</code> 时每条命令之间<strong>至少间隔 600–800 ms</strong>。</td></tr>
    <tr><td>手机卡无信号 / 蜂窝无法上网</td><td>QMI 某项核心服务（如 DMS <code>0x02</code>）未注册</td><td>执行 <code>sysctl kern.annibale.modem_qmi_slots</code>，正常应含 <code>dms=1(0:111)</code> 共 10 项全为 <code>1</code>；若为 <code>dms=0(0:0)</code>，抓 <code>COM4</code> 查 <code>QRTR re-lookup</code> 与 <code>GLINK</code> 日志，并执行 <code>/annibale/bin/bb_ctl qrtr</code>。</td></tr>
    <tr><td>Wi-Fi 5G 160 MHz 断流 / 触发 RDDM</td><td>错误启用了会断电 <code>WCSS_DBG</code> 的 <code>sink:etb_np</code></td><td>确保使用仓库 Stage 58i 默认的 <code>sink:etb_lp,0x1,0x1000;</code> 与 <code>sw_pwr_mask:0x35;</code> 配置，不要切回 <code>etb_np</code>。</td></tr>
    <tr><td><code>cmdline too long</code> / 系统意外重启</td><td>自定义启动参数过长或内核触发 panic</td><td>内核启动参数必须严格 <strong>&lt; 934 字符</strong>（引导器会自动前置 89 字节）；用下方命令检查 <code>panic.log</code> 大小（正常应为 0 B 或不存在）。</td></tr>
  </tbody>
</table>

<h3>4.6 常用只读被动诊断命令速查（每次调用间隔 600–800 ms）</h3>
<pre>python scripts\windows\hot.py --port COM5 ping                                    # 检查连接与存活
python scripts\windows\hot.py --port COM5 sysctl kern.annibale.modem_qmi_slots    # 10 项 QMI 服务（dms=1）
python scripts\windows\hot.py --port COM5 run /sbin/ifconfig pdp_ip0              # 蜂窝双栈 IP 状态
python scripts\windows\hot.py --port COM5 sysctl kern.bootargs                    # 核查实际启动参数
python scripts\windows\hot.py --port COM5 sysctl kern.annibale.cpufreq_batt_therm_lvl  # 温控挡位
python scripts\windows\hot.py --port COM5 stat /private/var/db/panic.log          # 崩溃日志（正常 0 B）
python scripts\windows\hot.py --port COM5 stat /private/var/log/panic.log         # 备用崩溃日志路径
python scripts\windows\hot.py --port COM5 ps                                      # 核查核心守护进程</pre>
<p style="font-size:8pt;color:#475569;">正常蜂窝参考：<code>uim=1(0:90) dms=1(0:111) nas=1(0:82) wds=1(0:92) voice=1(0:80) wms=1(0:106) loc=1(0:122) wda=1(0:94) dpm=1(0:88) imss=1(0:136)</code></p>

<h2><span class="num">05</span>Stage 58i 硬件实测状态与已知遗留问题</h2>
<table>
  <thead>
    <tr><th style="width:23%">硬件 / 子系统</th><th style="width:13%">状态</th><th style="width:64%">实测表现与说明</th></tr>
  </thead>
  <tbody>
    <tr><td>CPU / 内存 / UFS 4.0</td><td class="st-ok">✅ 正常</td><td>8 核 SMP、SCMI 调频与温控；<code>10.355 GiB</code> 可用内存；UFS 4.0 原生读写与 auto-hibern8</td></tr>
    <tr><td>屏幕显示 / 触控</td><td class="st-ok">✅ 正常</td><td>逻辑 <code>1290×2796</code> @ 120 Hz 三槽零拷贝缩放；Goodix S3910 触控；底部 Home 条常显；<code>libEDR 1.0×</code></td></tr>
    <tr><td>Wi-Fi 7 (QCC2072)</td><td class="st-ok">✅ 正常</td><td>2.4 / 5 GHz 全频宽 <strong>20/40/80/160 MHz</strong>（HE160，<code>1.20 Gbps</code> 握手，TX 峰值 <code>824.4 Mbps</code>）</td></tr>
    <tr><td>蓝牙 (QCC2072)</td><td class="st-ok">✅ 正常</td><td><code>3.2 Mbaud</code> SE14 UART（<code>ovr=0</code>），A2DP 音频正常，AirPods 开盖弹窗含 3D 旋转动画与电量</td></tr>
    <tr><td>蜂窝网络 (5G/LTE)</td><td class="st-ok">✅ 正常</td><td>Stage 58i 修复 GLINK RX 丢包并新增 <code>QRTR_NEW_LOOKUP</code> 恢复（10/10 QMI 与双栈 IPv4/IPv6，<code>panic=0 B</code>）</td></tr>
    <tr><td>音频 / 相机 / 视频 / GPS</td><td class="st-ok">✅ 正常</td><td>双扬声器 + WCD9395 麦克风；前摄 IMX471；Iris H.264/HEVC 硬解硬编；GNSS/GPS</td></tr>
    <tr><td>GPU / Metal / 过渡动画</td><td class="st-part">⚠️ 部分正常</td><td><strong>98.6% GMEM</strong>（<code>mean=2.30 ms</code>）零崩溃；部分游戏（如 <code>czrxd</code>）仍有移动抖动，竖屏↔横屏打开游戏动画仍卡顿</td></tr>
    <tr><td>横屏控制中心</td><td class="st-part">⚠️ 部分正常</td><td>竖屏挖孔左右下拉正常；<strong>横屏毛玻璃背景存在 90° 转置采样异常（<code>L(v, 1-u)</code>）</strong></td></tr>
    <tr><td>Face ID / NFC / 双卡 / AI</td><td class="st-no">❌ 未支持</td><td>未实现；本仓库已作为 Stage 58i 最终归档停止维护</td></tr>
  </tbody>
</table>

<div class="page-break"></div>
<h2><span class="num">06</span>高危后果明细矩阵与正式法律免责声明</h2>
<div class="alert alert-warn">
  <strong>重要提醒：</strong>本指南及项目脚本仅面向具备 Android Fastboot / Root / Linux / 救砖知识的高级开发者与研究者。如果您不理解 <code>GPT</code>、<code>A/B 槽位</code>、<code>userdata 格式化</code> 或 <code>EDL 9008</code> 的含义，请<strong>立即停止操作</strong>。
</div>

<table>
  <thead>
    <tr><th style="width:23%">风险类别</th><th style="width:12%">等级</th><th style="width:65%">可能产生的不可逆后果</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>安卓用户数据损坏风险</strong></td><td class="sev-high">中-高</td><td>正常流程通过 <strong>TWRP + <code>f2fs-shrink</code>（<code>F2FS_IOC_RESIZE_FS</code>）</strong> 在线无损缩容，<strong>保留安卓数据无需格式化</strong>；还原原厂 GPT 同样保留数据。但若中途断电、松线或跳过 F2FS 缩容仍可能导致数据损坏，<strong>建议提前备份</strong>。</td></tr>
    <tr><td><strong>UFS / GPT 损坏变砖</strong></td><td class="sev-crit">极高</td><td>写 GPT 期间断电、数据线松动、选错设备或命令中断，可能导致手机无法进入 Android、Fastboot 或 Recovery，需高通 <strong>EDL 9008</strong> 授权救砖。</td></tr>
    <tr><td><strong>校准 / 基带 / DRM 丢失</strong></td><td class="sev-high">高危</td><td>误覆写 <code>persist</code>、<code>modemst1</code>、<code>modemst2</code>、<code>fsg</code>、<code>fsc</code> 或 RPMB 可能导致 IMEI 丢失、无信号、Widevine L1 永久降级或指纹/TEE 失效。</td></tr>
    <tr><td><strong>OTA 失效与回锁变砖</strong></td><td class="sev-high">高危</td><td>解锁 BL 并修改分区表后无法接收官方 OTA。<strong>切勿在存在 <code>darwin*</code> 分区或非原厂 <code>boot_b</code> 时强行回锁 Bootloader！</strong></td></tr>
    <tr><td><strong>官方保修失效</strong></td><td class="sev-high">高危</td><td>解锁 Bootloader、Root、更改 GPT 分区表及刷入第三方系统将导致官方保修与延保失效。</td></tr>
    <tr><td><strong>紧急呼叫与通信中断</strong></td><td class="sev-high">高危</td><td>实验系统未经任何电信安全认证，通话、VoLTE、短信与紧急呼叫（<strong>110 / 119 / 120 / 911 / 112</strong>）可能随时中断。<strong>严禁作为主力机或紧急通讯设备使用。</strong></td></tr>
    <tr><td><strong>电池、发热与硬件损耗</strong></td><td class="sev-med">中度</td><td>实验性调频、温控与充电驱动可能导致异常发热、意外关机或加速电池老化。</td></tr>
    <tr><td><strong>账户与隐私安全风险</strong></td><td class="sev-med">中度</td><td>缺少完整 Secure Enclave 与生产级沙盒保护，请勿登录主力银行、支付或高敏感个人账号。</td></tr>
  </tbody>
</table>

<h3>正式法律免责条款（AS IS）</h3>
<p><strong>1. 无担保条款：</strong>本仓库源码、补丁、脚本、文档及本 PDF 指南均按“原样”（AS IS）及“可用状态”（AS AVAILABLE）提供，不附带任何明示或默示保证，包括但不限于适销性、特定用途适用性、稳定性、安全性或无侵权保证。</p>
<p><strong>2. 责任限制：</strong>在适用法律允许的最大范围内，本项目作者、维护者及任何贡献者不对因下载、编译、修改、使用或无法使用本项目而导致的任何直接、间接、附带、特殊或后果性损失承担法律或经济责任，包括但不限于设备变砖、永久数据丢失、IMEI/校准损坏、紧急呼叫失败、通信资费、保修失效、硬件损毁或财产损失。</p>
<p><strong>3. 合规与专有软件声明：</strong>本仓库不包含任何 Apple IPSW、iOS 系统镜像、dyld 缓存、高通/一加专有固件或个人设备数据。使用者须自行合法获取相关固件并严格遵守当地法律法规与原始软件许可协议。严禁将本仓库中的工具用于任何未授权设备或非法用途。</p>
<p><strong>4. 商标与归属：</strong>Apple、iOS、macOS、XNU、APFS、AirPods、Metal 均为 Apple Inc. 注册商标；OnePlus、ColorOS 为一加科技商标；Qualcomm、Snapdragon、Adreno、QCC2072 为高通公司商标；Android 为 Google LLC 商标。本项目为独立开源研究项目，与上述任何公司不存在隶属、合作或背书关系。</p>

<div class="alert alert-info" style="margin-top:10px;">
  <strong>致谢：</strong>本项目基于 <strong>HakiOS</strong> / <strong>hackios-redmi-k90-annibale</strong>、<strong>ios-hyper</strong>、<strong>nx789j</strong>、<strong>Project-Silicium (Mu-Silicium)</strong>、<strong>Mesa Turnip</strong>、<strong>metal2vulkan</strong>、<strong>Linux ath12k</strong> 与 <strong>Apple XNU 12377</strong> 开源生态构建。完整致谢见根目录 <code>NOTICE.md</code>。
</div>
<div class="footer-note">hakios-pkr110-ios26 · Stage 58i 最终归档 · 全中文深度指南 · Documentation/PKR110-iOS26-Guide.pdf</div>
</body>
</html>
"""


def find_browser() -> str:
    for c in (
        "/mnt/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe",
        "/mnt/c/Program Files/Microsoft/Edge/Application/msedge.exe",
        "/mnt/c/Program Files/Google/Chrome/Application/chrome.exe",
        shutil.which("msedge") or "",
        shutil.which("google-chrome") or "",
        shutil.which("chromium") or "",
    ):
        if c and os.path.exists(c):
            return c
    raise FileNotFoundError("未找到 Microsoft Edge 或 Chromium，无法渲染 PDF。")


def to_win_path(p: Path) -> str:
    s = str(p.resolve())
    if s.startswith("/mnt/") and len(s) > 6 and s[6] == "/":
        return f"{s[5].upper()}:\\" + s[7:].replace("/", "\\")
    return subprocess.check_output(["wslpath", "-w", s], text=True).strip()


def main() -> int:
    ap = argparse.ArgumentParser(description="生成 PKR110 iOS 26 中文深度图文 PDF 指南")
    ap.add_argument("--out", default="", help="输出 PDF 路径")
    ap.add_argument("--keep-html", action="store_true", help="保留中间 HTML")
    args = ap.parse_args()

    doc_dir = Path(__file__).resolve().parent
    pdf_path = Path(args.out).resolve() if args.out else (doc_dir / "PKR110-iOS26-Guide.pdf")
    html_path = pdf_path.with_suffix(".html")
    pdf_path.parent.mkdir(parents=True, exist_ok=True)
    html_path.write_text(HTML_CONTENT, encoding="utf-8")

    browser = find_browser()
    if browser.lower().endswith(".exe"):
        tmp_dir = Path("/mnt/c/Windows/Temp")
        if not tmp_dir.exists():
            tmp_dir = Path("/mnt/c/Users/Public")
        t_html, t_pdf = tmp_dir / "pkr110_guide_zh.html", tmp_dir / "pkr110_guide_zh.pdf"
        t_html.write_text(HTML_CONTENT, encoding="utf-8")
        t_pdf.unlink(missing_ok=True)
        cmd = [browser, "--headless", "--disable-gpu", "--no-sandbox", "--no-pdf-header-footer",
               f"--print-to-pdf={to_win_path(t_pdf)}", "file:///" + to_win_path(t_html).replace("\\", "/")]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        shutil.copy2(t_pdf, pdf_path)
        t_html.unlink(missing_ok=True); t_pdf.unlink(missing_ok=True)
    else:
        subprocess.run([browser, "--headless", "--disable-gpu", "--no-sandbox", "--no-pdf-header-footer",
                        f"--print-to-pdf={pdf_path}", f"file://{html_path}"], check=True)
    if not args.keep_html:
        html_path.unlink(missing_ok=True)
    print(f"已生成 PDF: {pdf_path} ({pdf_path.stat().st_size} 字节)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
