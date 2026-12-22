@echo off
chcp 65001 >nul
setlocal
set "CSC=C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if not exist "%CSC%" (
    echo [错误] 未找到 .NET Framework 4.x 编译器: %CSC%
    exit /b 1
)
set "SRC=%~dp0"
set "OUT=%~dp0..\..\PKR110-iOS26-Tool.exe"
echo 正在编译 PKR110-iOS26-Tool.exe ...
"%CSC%" /nologo /target:winexe /utf8output /optimize+ /out:"%OUT%" ^
    /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll ^
    "%SRC%NetHelper.cs" "%SRC%StepEngine.cs" "%SRC%UiControls.cs" "%SRC%MainForm.cs" "%SRC%Program.cs"
if errorlevel 1 (
    echo [失败] 编译出错，请查看上方 C# 错误提示。
    exit /b 1
)
echo [完成] 已生成: %OUT%
for %%I in ("%OUT%") do echo 文件大小: %%~zI 字节
exit /b 0
