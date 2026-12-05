  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

  INF Binaries/pkr110/QcomPkg/Drivers/EnvDxe/EnvDxeEnhanced.inf

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TzDxe/ScmDxeCompat.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TzDxe/TzDxeLA.inf

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/QupDxe/QupDxe.inf

  INF Binaries/pkr110/MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF Binaries/pkr110/MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF Binaries/pkr110/MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/MailboxDxe/MailboxDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/QcomScmiDxe/QcomScmiDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
  #
  # PmicDxe 必须保留：实测摘掉它会直接复位（PMIC 电源管理不可缺）。
  # 它的崩溃来自 DTB 里多出的 slave 2 节点——PKR110 的 SPMI 总线上
  # 只有 00/01/03/04/05/06/07/08/09/0a/0c/0d（安卓侧 /sys/bus/spmi
  # 实测），没有 02。DTB 是从红米 K90 抄的，多带了 pm8550vs@2。
  # 已在 DTB 里把该节点的 compatible 改掉，让 PmicDxe 认不出来。
  #
  INF Binaries/pkr110/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SmemDxe/SmemDxe.inf

  #INF Binaries/pkr110/QcomPkg/Drivers/RscDxe/RscDxe.inf

  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/pkr110/QcomPkg/Drivers/CPRDxe/CPRDxe.inf
!endif
  #INF Binaries/pkr110/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/pkr110/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  INF Binaries/pkr110/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/GLinkDxe/GLinkDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/OcdtDxe/OplusProject.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/TsensDxe/TsensDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/XhciDxe/XhciDxe.inf

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  INF Binaries/pkr110/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/UCDxe/UCDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/RNGDxe/RngDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/pkr110/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf

  # BdsDxe 必须排在最后：它对 gEfiGraphicsOutputProtocolGuid /
  # gEfiSimpleTextInputProtocolGuid / gEfiSimpleTextOutputProtocolGuid 有依赖，
  # 而 SimpleFbDxe（GOP）、SimpleTextInOutSerial（serial+ConOut）、
  # ConPlatformDxe / ConSplitterDxe / GraphicsConsoleDxe 都在上面这一段里。
  # 排在前面时 BDS 起来时一个 Console 都没有，屏幕上永远看不到 BDS 的输出。
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf
