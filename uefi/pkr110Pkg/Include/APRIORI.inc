APRIORI DXE {
  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf
  INF QcomPkg/Drivers/IortDtDxe/IortDtDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/EnvDxe/EnvDxeEnhanced.inf

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/MailboxDxe/MailboxDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/QcomScmiDxe/QcomScmiDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TzDxe/ScmDxeCompat.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/QupDxe/QupDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf

  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf

  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UFSDxe/UFSDxe.inf

  INF FatPkg/EnhancedFatDxe/Fat.inf

  INF Binaries/pkr110/QcomPkg/Drivers/TzDxe/TzDxeLA.inf

  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/OcdtDxe/OplusProject.inf
  INF Binaries/pkr110/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/GLinkDxe/GLinkDxe.inf

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf

  # BdsDxe 已挪到列表末尾（见文件最后）。它必须在所有控制台驱动
  # （SimpleFbDxe / SimpleTextInOutSerial / ConPlatform / ConSplitter /
  # GraphicsConsole）都产生过 ConsplitterHandle 之后才能启动，否则
  # 起来时一个控制台设备都没有，屏幕上看不到任何 BDS 输出。

  INF Binaries/pkr110/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/XhciDxe/XhciDxe.inf

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TsensDxe/TsensDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/pkr110/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

!if $(USE_CUSTOM_DRIVER) == 1
  INF Binaries/pkr110/QcomPkg/Drivers/CPRDxe/CPRDxe.inf
!endif
  # GpiDxe 会卡死触发重启（同机型 hummerPkg 与 K90 annibalePkg 均已禁用）
  #INF Binaries/pkr110/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UCDxe/UCDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/RNGDxe/RngDxe.inf

  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

  # 同机型 hummerPkg 不加载 RscDxe
  #INF Binaries/pkr110/QcomPkg/Drivers/RscDxe/RscDxe.inf

  # 必须最后：此时 SimpleFbDxe 已经建好 GOP，SimpleTextInOutSerial /
  # ConPlatform / ConSplitter / GraphicsConsole 已经建好 ConOut，BDS 才能
  # 在屏幕上画出菜单、并让 Boot Manager 找到启动项。
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf
}
