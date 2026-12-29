# Packages the clean-room, zero-dependency Windows x64 Portable Builder zip
# from android_common.tar.gz + native Windows host tools + trimmed Windows NDK r27
# + Windows zipalign/d8/apksigner + minimal jlink JRE + standalone Python 3.14.
#
# Compatible with Windows PowerShell 5.1 and 7+.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$AndroidCommonTar,
    [Parameter(Mandatory = $true)]
    [string]$HostBinDir,
    [string]$NdkHome = $env:ANDROID_NDK_HOME,
    [string]$AndroidSdkRoot = $env:ANDROID_SDK_ROOT,
    [string]$OutZip = "build\portable\spel2-builder-win64.zip"
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($NdkHome) -or -not (Test-Path -LiteralPath $NdkHome)) {
    throw "ANDROID_NDK_HOME / -NdkHome is required and must exist."
}
if ([string]::IsNullOrWhiteSpace($AndroidSdkRoot) -or -not (Test-Path -LiteralPath $AndroidSdkRoot)) {
    throw "ANDROID_SDK_ROOT / -AndroidSdkRoot is required and must exist."
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$PortableRoot = Join-Path $RepoRoot "build\portable"
$Stage = Join-Path $PortableRoot "spel2-builder-win64"
$DepsDir = Join-Path $PortableRoot "deps"
New-Item -ItemType Directory -Force -Path $DepsDir | Out-Null

$PyUrl = "https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.14.11%2B20261215-x86_64-pc-windows-msvc-install_only_stripped.tar.gz"
$PyArchive = Join-Path $DepsDir "python-3.14-win64.tar.gz"
if (-not (Test-Path -LiteralPath $PyArchive)) {
    Write-Host "Downloading standalone Python 3.14 (win64)..."
    Invoke-WebRequest -Uri $PyUrl -OutFile $PyArchive
}

if (Test-Path -LiteralPath $Stage) {
    Remove-Item -Recurse -Force $Stage
}
New-Item -ItemType Directory -Force -Path `
    (Join-Path $Stage "bin"), `
    (Join-Path $Stage "tools"), `
    (Join-Path $Stage "ndk\bin"), `
    (Join-Path $Stage "ndk\lib\clang\18\lib\linux\aarch64"), `
    (Join-Path $Stage "ndk\sysroot\usr\lib\aarch64-linux-android") | Out-Null

Write-Host "Extracting android_common.tar.gz..."
& tar -xzf $AndroidCommonTar -C $Stage
if ($LASTEXITCODE -ne 0) { throw "Failed to extract android_common.tar.gz" }

Write-Host "Extracting standalone Python 3.14..."
& tar -xzf $PyArchive -C $Stage
if ($LASTEXITCODE -ne 0) { throw "Failed to extract standalone Python" }

Copy-Item -LiteralPath (Join-Path $HostBinDir "recomp_lift.exe") -Destination (Join-Path $Stage "bin\recomp_lift.exe") -Force
Copy-Item -LiteralPath (Join-Path $HostBinDir "spel2_precompile_dxbc.exe") -Destination (Join-Path $Stage "bin\spel2_precompile_dxbc.exe") -Force
Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\portable_builder\build-apk.bat") -Destination (Join-Path $Stage "build-apk.bat") -Force

$Bt = Join-Path $AndroidSdkRoot "build-tools\35.0.0"
Copy-Item -LiteralPath (Join-Path $Bt "zipalign.exe") -Destination (Join-Path $Stage "bin\zipalign.exe") -Force
Get-ChildItem -LiteralPath $Bt -Filter "*.dll" -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $Stage "bin\$($_.Name)") -Force
}
Copy-Item -LiteralPath (Join-Path $Bt "lib\d8.jar") -Destination (Join-Path $Stage "tools\d8.jar") -Force
Copy-Item -LiteralPath (Join-Path $Bt "lib\apksigner.jar") -Destination (Join-Path $Stage "tools\apksigner.jar") -Force

Write-Host "Building minimal jlink JRE..."
& jlink --add-modules java.base,java.logging,jdk.crypto.ec,jdk.zipfs `
    --strip-debug --no-man-pages --no-header-files --compress=zip-6 `
    --output (Join-Path $Stage "jre")
if ($LASTEXITCODE -ne 0) { throw "jlink failed" }

$Llvm = Join-Path $NdkHome "toolchains\llvm\prebuilt\windows-x86_64"
if (Test-Path -LiteralPath (Join-Path $Llvm "bin\clang.exe")) {
    Copy-Item -LiteralPath (Join-Path $Llvm "bin\clang.exe") -Destination (Join-Path $Stage "ndk\bin\clang.exe") -Force
}
Copy-Item -LiteralPath (Join-Path $Llvm "bin\clang++.exe") -Destination (Join-Path $Stage "ndk\bin\clang++.exe") -Force
if (Test-Path -LiteralPath (Join-Path $Llvm "bin\lld.exe")) {
    Copy-Item -LiteralPath (Join-Path $Llvm "bin\lld.exe") -Destination (Join-Path $Stage "ndk\bin\lld.exe") -Force
}
Copy-Item -LiteralPath (Join-Path $Llvm "bin\ld.lld.exe") -Destination (Join-Path $Stage "ndk\bin\ld.lld.exe") -Force
Get-ChildItem -LiteralPath (Join-Path $Llvm "bin") -Filter "*.dll" | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $Stage "ndk\bin\$($_.Name)") -Force
}

Copy-Item -Recurse -Force (Join-Path $Llvm "lib\clang\18\include") (Join-Path $Stage "ndk\lib\clang\18\include")
Copy-Item -LiteralPath (Join-Path $Llvm "lib\clang\18\lib\linux\libclang_rt.builtins-aarch64-android.a") -Destination (Join-Path $Stage "ndk\lib\clang\18\lib\linux\") -Force
Copy-Item -LiteralPath (Join-Path $Llvm "lib\clang\18\lib\linux\aarch64\libunwind.a") -Destination (Join-Path $Stage "ndk\lib\clang\18\lib\linux\aarch64\") -Force
Copy-Item -LiteralPath (Join-Path $Llvm "lib\clang\18\lib\linux\aarch64\libatomic.a") -Destination (Join-Path $Stage "ndk\lib\clang\18\lib\linux\aarch64\") -Force

Copy-Item -Recurse -Force (Join-Path $Llvm "sysroot\usr\include") (Join-Path $Stage "ndk\sysroot\usr\include")
Copy-Item -Recurse -Force (Join-Path $Llvm "sysroot\usr\lib\aarch64-linux-android\29") (Join-Path $Stage "ndk\sysroot\usr\lib\aarch64-linux-android\29")
foreach ($f in @("libc++_shared.so", "libc++_static.a", "libc++abi.a", "libc.a", "libm.a", "libdl.a", "libcompiler_rt-extras.a")) {
    Copy-Item -LiteralPath (Join-Path $Llvm "sysroot\usr\lib\aarch64-linux-android\$f") -Destination (Join-Path $Stage "ndk\sysroot\usr\lib\aarch64-linux-android\") -Force
}

# Clean-room audit before zipping
$Forbidden = @("spel2.exe", "libspel2.so", "dxbc_cache.bin", "libfmod.so", "libfmodstudio.so", "fmod.jar", "classes2.dex", "spel2_icons")
$Bad = Get-ChildItem -Recurse -LiteralPath $Stage | Where-Object { $Forbidden -contains $_.Name.ToLowerInvariant() }
if ($Bad) {
    throw "CLEAN-ROOM AUDIT FAILED: $($Bad.FullName -join ', ')"
}

$OutZipAbs = if ([System.IO.Path]::IsPathRooted($OutZip)) { $OutZip } else { Join-Path $RepoRoot $OutZip }
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutZipAbs) | Out-Null
if (Test-Path -LiteralPath $OutZipAbs) { Remove-Item -Force $OutZipAbs }
Compress-Archive -Path $Stage -DestinationPath $OutZipAbs -CompressionLevel Optimal
Write-Host "Built: $OutZipAbs ($([Math]::Round((Get-Item -LiteralPath $OutZipAbs).Length / 1MB, 1)) MB)"
