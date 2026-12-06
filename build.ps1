param(
    [Parameter(Mandatory)]
    [string] $Toolchain,
    [switch] $AppOnly
)

$ErrorActionPreference = 'Stop'
$explorerTap = Join-Path $PSScriptRoot 'ExplorerTAP-2026.4.dll'
$explorerTapHash = 'EE4051D9E1805DC9B940CAA77816423F9CBA31A9F9B5EA51DB840405D365D19C'
if ((Test-Path -LiteralPath $explorerTap) -and
    (Get-FileHash -LiteralPath $explorerTap -Algorithm SHA256).Hash -ne $explorerTapHash) {
    throw 'ExplorerTAP-2026.4.dll does not match the pinned 2026.4 release.'
}
$toolBin = Join-Path (Resolve-Path -LiteralPath $Toolchain).Path 'bin'
$compiler = Join-Path $toolBin 'x86_64-w64-mingw32-clang.exe'
$cppCompiler = Join-Path $toolBin 'x86_64-w64-mingw32-clang++.exe'
$resourceCompiler = Join-Path $toolBin 'x86_64-w64-mingw32-windres.exe'
$temporary = Join-Path ([IO.Path]::GetTempPath()) ("DexAura-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $temporary | Out-Null
Push-Location -LiteralPath $temporary

try {
    & (Join-Path $PSScriptRoot 'BuildBranding.ps1') -OutputDirectory $temporary

    Set-Content -LiteralPath 'DexAura.manifest' -Encoding ascii -Value @'
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="1.14.0.0" processorArchitecture="amd64" name="DexAura" type="win32"/>
  <dependency><dependentAssembly>
    <assemblyIdentity type="win32" name="Microsoft.Windows.Common-Controls" version="6.0.0.0" processorArchitecture="*" publicKeyToken="6595b64144ccf1df" language="*"/>
  </dependentAssembly></dependency>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security>
  </trustInfo>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application><supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/></application>
  </compatibility>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings><dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness></windowsSettings>
  </application>
</assembly>
'@
    Set-Content -LiteralPath 'DexAura.rc' -Encoding ascii -Value @'
#include <windows.h>
#include "SettingsResources.h"

1 ICON "DexAura.ico"
DEXAURA_WORDMARK RCDATA "DexAuraWordmark.a8"
1 24 "DexAura.manifest"
1 VERSIONINFO
FILEVERSION 1,14,0,0
PRODUCTVERSION 1,14,0,0
FILEOS 0x40004
FILETYPE 1
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "FileDescription", "DexAura"
            VALUE "FileVersion", "1.14.0"
            VALUE "OriginalFilename", "DexAura.exe"
            VALUE "ProductName", "DexAura"
            VALUE "ProductVersion", "1.14.0"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0409, 1200
    END
END

NETMETER_DAILY_DIALOG DIALOGEX 0, 0, 233, 102
STYLE DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Daily data limit"
FONT 9, "Segoe UI", 400, 0, 1
BEGIN
    LTEXT "Daily limit (GB)", -1, 12, 13, 100, 10
    EDITTEXT NETMETER_DAILY_VALUE, 12, 25, 97, 14, ES_AUTOHSCROLL | WS_TABSTOP
    LTEXT "DexAura uses 10 GB unless you set a different limit.", -1, 12, 49, 203, 16
    DEFPUSHBUTTON "Save", IDOK, 113, 79, 51, 14
    PUSHBUTTON "Cancel", IDCANCEL, 170, 79, 51, 14
END

NETMETER_APP_LIMIT_DIALOG DIALOGEX 0, 0, 245, 109
STYLE DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "App daily limit"
FONT 9, "Segoe UI", 400, 0, 1
BEGIN
    LTEXT "", NETMETER_APP_LIMIT_LABEL, 12, 10, 221, 12
    LTEXT "Daily limit (GB)", -1, 12, 25, 100, 10
    EDITTEXT NETMETER_DAILY_VALUE, 12, 38, 97, 14, ES_AUTOHSCROLL | WS_TABSTOP
    LTEXT "DexAura blocks this app at its limit until midnight. You can allow it again from the dashboard.", -1, 12, 58, 221, 20
    DEFPUSHBUTTON "Save", IDOK, 122, 85, 52, 14
    PUSHBUTTON "Cancel", IDCANCEL, 181, 85, 52, 14
END

NETMETER_RANGE_DIALOG DIALOGEX 0, 0, 211, 108
STYLE DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Date range"
FONT 9, "Segoe UI", 400, 0, 1
BEGIN
    LTEXT "&From", -1, 12, 14, 38, 10
    CONTROL "", NETMETER_RANGE_FROM, "SysDateTimePick32", WS_TABSTOP, 52, 11, 144, 14
    LTEXT "&Through", -1, 12, 36, 38, 10
    CONTROL "", NETMETER_RANGE_TO, "SysDateTimePick32", WS_TABSTOP, 52, 33, 144, 14
    LTEXT "", NETMETER_RANGE_STATUS, 12, 55, 185, 18
    DEFPUSHBUTTON "Show range", IDOK, 83, 81, 62, 15
    PUSHBUTTON "Cancel", IDCANCEL, 149, 81, 47, 15
END

NETMETER_SPEED_DIALOG DIALOGEX 0, 0, 248, 97
STYLE DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "Settings"
FONT 9, "Segoe UI", 400, 0, 1
BEGIN
    LTEXT "&Network speed units", -1, 12, 13, 95, 10
    COMBOBOX NETMETER_SPEED_UNIT, 12, 27, 158, 60, CBS_DROPDOWNLIST | WS_TABSTOP
    LTEXT "Applies to live speeds and recorded peaks. Transferred data is still measured in bytes.", -1, 12, 47, 222, 20
    DEFPUSHBUTTON "Save", IDOK, 122, 72, 54, 15
    PUSHBUTTON "Cancel", IDCANCEL, 182, 72, 54, 15
END
'@
    & $resourceCompiler "-I$PSScriptRoot" 'DexAura.rc' 'DexAura.res'
    if ($LASTEXITCODE) { throw 'Could not compile DexAura resources.' }

    $source = Join-Path $PSScriptRoot 'NetMeter.c'
    $output = Join-Path $PSScriptRoot 'DexAura.exe'
    & $compiler -std=c17 -Oz -Wall -Wextra -Werror -municode -c $source -o 'NetMeter.o'
    if ($LASTEXITCODE) { throw 'Could not compile the taskbar meter.' }
    $compilerArgs = @(
        '-std=c++17', '-Oz', '-Wall', '-Wextra', '-Werror', '-municode', '-mwindows', '-static',
        '-Wl,--strip-all,--no-insert-timestamp', 'NetMeter.o', 'DexAura.res',
        (Join-Path $PSScriptRoot 'UsageData.cpp'), (Join-Path $PSScriptRoot 'UsagePanel.cpp'),
        (Join-Path $PSScriptRoot 'LiveApps.cpp'), (Join-Path $PSScriptRoot 'WaterPanel.cpp'),
        (Join-Path $PSScriptRoot 'PanelText.cpp'), (Join-Path $PSScriptRoot 'Settings.cpp'),
        (Join-Path $PSScriptRoot 'Activity.cpp'), (Join-Path $PSScriptRoot 'DailyReport.cpp'),
        (Join-Path $PSScriptRoot 'PeakSpeed.cpp'), (Join-Path $PSScriptRoot 'AppGroups.cpp'),
        (Join-Path $PSScriptRoot 'ReportIcons.cpp'), (Join-Path $PSScriptRoot 'TaskbarSettings.cpp'),
        (Join-Path $PSScriptRoot 'Customization.cpp'), (Join-Path $PSScriptRoot 'CustomizationJson.cpp'),
        (Join-Path $PSScriptRoot 'TerminalCustomization.cpp'), (Join-Path $PSScriptRoot 'PointerCustomization.cpp'), (Join-Path $PSScriptRoot 'FontCustomization.cpp'),
        (Join-Path $PSScriptRoot 'LiquidGlass.cpp'), (Join-Path $PSScriptRoot 'ModernTaskbar.cpp'), (Join-Path $PSScriptRoot 'TaskbarLayout.cpp'), (Join-Path $PSScriptRoot 'DesktopGlass.cpp'), (Join-Path $PSScriptRoot 'TaskbarGlass.cpp'), '-o', $output,
        '-liphlpapi', '-ldwmapi', '-lgdi32', '-lgdiplus', '-ladvapi32', '-lshell32', '-luser32', '-lshcore',
        '-lruntimeobject', '-lole32', '-luuid', '-ld2d1', '-ldwrite', '-lwindowscodecs',
        '-lpropsys', '-lshlwapi', '-lcomctl32', '-lwtsapi32', '-luxtheme', '-lbcrypt', '-lcrypt32', '-loleaut32', '-luiautomationcore'
    )
    & $cppCompiler @compilerArgs
    if ($LASTEXITCODE) { throw 'Could not compile DexAura.' }

    if (!$AppOnly) {
        $collectorArgs = @(
            '-std=c++17', '-Oz', '-Wall', '-Wextra', '-Werror', '-municode', '-mwindows', '-static',
            '-Wl,--strip-all,--no-insert-timestamp', (Join-Path $PSScriptRoot 'LiveCollector.cpp'),
            (Join-Path $PSScriptRoot 'LiveApps.cpp'), (Join-Path $PSScriptRoot 'QuotaFirewall.cpp'),
            '-o', (Join-Path $PSScriptRoot 'NetMeterCollector.exe'),
            '-ladvapi32', '-lole32', '-loleaut32', '-lshell32', '-luuid'
        )
        & $cppCompiler @collectorArgs
        if ($LASTEXITCODE) { throw 'Could not compile the live network collector.' }
    }
} finally {
    Pop-Location
    foreach ($name in 'DexAura.ico', 'DexAuraWordmark.a8', 'DexAura.manifest', 'DexAura.rc', 'DexAura.res', 'NetMeter.o') {
        Remove-Item -LiteralPath (Join-Path $temporary $name) -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath $temporary
}
