# Windows PowerShell builder for spel2-recomp Android ARM64 APK.
# Runs lifting, shader precompilation, cross-compilation, and Gradle packaging
# inside Docker Desktop Linux containers. Compatible with Windows PowerShell 5.1
# and PowerShell 7+.

[CmdletBinding()]
param(
    [string]$GameDir = "",
    [string]$FmodSdk = "",
    [string]$Out = "build\spel2-android.apk",
    [switch]$BundleExe,
    [Alias("DebugLog")]
    [switch]$DebugBuild,
    [switch]$NoFmod,
    [switch]$SkipBuildImages,
    [switch]$AllowUnknownBuild,
    [switch]$Help
)

$ErrorActionPreference = "Stop"

function Show-Usage {
    @"
Usage: .\scripts\build-android.ps1 -GameDir <path> [-FmodSdk <path> | -NoFmod] [options]
       (or via CMD: scripts\build-android.cmd -GameDir <path> [-FmodSdk <path> | -NoFmod] [options])

Builds a signed local Android ARM64 APK inside Docker Desktop from a user-supplied
Steam copy of Spelunky 2 (Spel2.exe) and official FMOD Engine Android SDK.

Required:
  -GameDir <path>        Path to stock Steam Spelunky 2 directory (containing Spel2.exe)
  -FmodSdk <path>        Path to official FMOD Android SDK (.tar.gz archive or extracted dir)
                         (or pass -NoFmod for a silent-audio build)

Options:
  -Out <apk>             Output APK path (default: build\spel2-android.apk)
  -BundleExe             Embed Spel2.exe inside APK assets (large APK; skips manual import)
  -DebugBuild            Enable default debug logging/profile output on Android (off by default)
  -NoFmod                Build without FMOD audio libraries (silent fallback)
  -SkipBuildImages       Do not auto-build missing Docker images
  -AllowUnknownBuild     Proceed even if Spel2.exe SHA-256 is not in metadata/supported_builds.json
  -Help                  Show this help message
"@ | Write-Host
}

if ($Help) {
    Show-Usage
    exit 0
}

$ScriptDir = $PSScriptRoot
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$DkScript = Join-Path $ScriptDir "dk.ps1"

$SwarcCMake = Join-Path $RepoRoot "third_party\SwARc\CMakeLists.txt"
if (-not (Test-Path -LiteralPath $SwarcCMake -PathType Leaf)) {
    [Console]::Error.WriteLine("ERROR: third_party\SwARc is missing.")
    [Console]::Error.WriteLine("  Run: git submodule update --init --recursive")
    exit 1
}

if ([string]::IsNullOrWhiteSpace($GameDir)) {
    [Console]::Error.WriteLine("ERROR: -GameDir is required.")
    Show-Usage
    exit 2
}
if (-not (Test-Path -LiteralPath $GameDir -PathType Container)) {
    [Console]::Error.WriteLine("ERROR: -GameDir does not exist: $GameDir")
    exit 1
}
$GameDirAbs = (Resolve-Path -LiteralPath $GameDir).Path
$Spel2Exe = Join-Path $GameDirAbs "Spel2.exe"
if (-not (Test-Path -LiteralPath $Spel2Exe -PathType Leaf)) {
    [Console]::Error.WriteLine("ERROR: Spel2.exe not found in $GameDirAbs")
    exit 1
}

if ((-not $NoFmod) -and [string]::IsNullOrWhiteSpace($FmodSdk)) {
    [Console]::Error.WriteLine("ERROR: pass -FmodSdk <archive-or-dir> or -NoFmod.")
    Show-Usage
    exit 2
}

$FmodMountDir = ""
$FmodContainerEnvArgs = @()
if (-not $NoFmod) {
    if (Test-Path -LiteralPath $FmodSdk -PathType Leaf) {
        $FmodAbs = (Resolve-Path -LiteralPath $FmodSdk).Path
        $FmodMountDir = Split-Path -Parent $FmodAbs
        $FmodFileName = Split-Path -Leaf $FmodAbs
        $FmodContainerEnvArgs = @("env", "FMOD_ANDROID_ARCHIVE=/input/fmod/$FmodFileName")
    } elseif (Test-Path -LiteralPath $FmodSdk -PathType Container) {
        $FmodMountDir = (Resolve-Path -LiteralPath $FmodSdk).Path
        $FmodContainerEnvArgs = @("env", "FMOD_ANDROID_DIR=/input/fmod")
    } else {
        [Console]::Error.WriteLine("ERROR: -FmodSdk path not found: $FmodSdk")
        exit 1
    }
}

$DockerCmd = Get-Command docker -ErrorAction SilentlyContinue
if ($null -eq $DockerCmd) {
    [Console]::Error.WriteLine("ERROR: docker is required (install Docker Desktop for Windows).")
    exit 1
}

$PrevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& docker info *> $null
$DockerInfoCode = $LASTEXITCODE
$ErrorActionPreference = $PrevEap
if ($DockerInfoCode -ne 0) {
    [Console]::Error.WriteLine("ERROR: Docker daemon is not reachable. Start Docker Desktop and wait until it is running.")
    exit 1
}

Write-Host "=== [1/5] Verify Spel2.exe SHA-256 ==="
$ActualSha = (Get-FileHash -LiteralPath $Spel2Exe -Algorithm SHA256).Hash.ToLowerInvariant()
$SupportedMetaPath = Join-Path $RepoRoot "metadata\supported_builds.json"
$SupportedMeta = Get-Content -LiteralPath $SupportedMetaPath -Raw | ConvertFrom-Json
$SupportedName = $null
if ($null -ne $SupportedMeta.builds) {
    foreach ($b in $SupportedMeta.builds) {
        if ($null -ne $b.sha256 -and $b.sha256.ToLowerInvariant() -eq $ActualSha) {
            if ([string]::IsNullOrWhiteSpace($b.name)) {
                $SupportedName = "supported"
            } else {
                $SupportedName = $b.name
            }
            break
        }
    }
}

if ($null -ne $SupportedName) {
    Write-Host "  OK: $SupportedName ($ActualSha)"
} elseif ($AllowUnknownBuild) {
    Write-Host "  WARNING: unknown SHA-256 ($ActualSha); continuing due to -AllowUnknownBuild"
} else {
    [Console]::Error.WriteLine("ERROR: unsupported Spel2.exe SHA-256: $ActualSha")
    [Console]::Error.WriteLine("  Expected a build listed in metadata/supported_builds.json.")
    [Console]::Error.WriteLine("  Pass -AllowUnknownBuild to force continuing anyway.")
    exit 1
}

if (-not $SkipBuildImages) {
    $MissingImages = @()
    $PrevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & docker image inspect spel2-recomp-dev:local *> $null
    if ($LASTEXITCODE -ne 0) { $MissingImages += "dev" }
    & docker image inspect spel2-recomp-android:local *> $null
    if ($LASTEXITCODE -ne 0) { $MissingImages += "android" }
    $ErrorActionPreference = $PrevEap

    if ($MissingImages.Count -gt 0) {
        Write-Host "=== [2/5] Build missing Docker image(s): $($MissingImages -join ' ') ==="
        & $DkScript build @MissingImages
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
    } else {
        Write-Host "=== [2/5] Docker images ready (dev, android) ==="
    }
} else {
    Write-Host "=== [2/5] Skipping Docker image check (-SkipBuildImages) ==="
}

$PrevSpelDir = $env:SPELUNKY2_DIR
$PrevFmodDir = $env:FMOD_SDK_DIR

try {
    Write-Host "=== [3/5] Lift Spel2.exe & precompile DXBC shader cache (dev container) ==="
    $env:SPELUNKY2_DIR = $GameDirAbs
    $DevScript = @'
COREMATH_COMMIT="74fcd1094a316164c94481f40f5c9658439bee63"
COREMATH_DIR="build/deps/coremath"
if [[ ! -d "$COREMATH_DIR/.git" ]] || [[ "$(git -C "$COREMATH_DIR" rev-parse HEAD 2>/dev/null || true)" != "$COREMATH_COMMIT" ]]; then
  rm -rf "$COREMATH_DIR"
  mkdir -p "$(dirname "$COREMATH_DIR")"
  git init "$COREMATH_DIR"
  git -C "$COREMATH_DIR" remote add origin https://github.com/Cactus-proj/core-math.git
  git -C "$COREMATH_DIR" fetch --depth 1 origin "$COREMATH_COMMIT"
  git -C "$COREMATH_DIR" checkout --detach FETCH_HEAD
fi
python3 scripts/prepare_swarc.py
LLVM_ROOT="$(llvm-config --prefix)"
cmake -S . -B build/dev -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache \
  -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DRECOMP_LLVM_ROOT="$LLVM_ROOT" \
  -DFETCHCONTENT_SOURCE_DIR_COREMATH="/workspace/$COREMATH_DIR"
cmake --build build/dev --target recomp_lift spel2_precompile_dxbc -j "$(nproc)"
./scripts/lift.sh
python3 scripts/precompile_shaders.py --exe /input/spelunky2/Spel2.exe --tool build/dev/spel2_precompile_dxbc --out build/shaders/dxbc_cache.bin
python3 scripts/extract_touch_icons.py --exe /input/spelunky2/Spel2.exe --out build/android/touch_icons --launcher-icon-out build/android/launcher_icon/ic_launcher_fg.png
'@
    $DevScript = $DevScript -replace "`r`n", "`n"
    & $DkScript dev bash -euo pipefail -c $DevScript
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    Write-Host "=== [4/5] Cross-compile arm64-v8a & assemble APK (android container) ==="
    $ApkArgs = @()
    if ($BundleExe) {
        $ApkArgs += "--bundle-exe"
    }
    if ($DebugBuild) {
        $ApkArgs += "--debug"
    }

    $AndroidScript = @'
EXPECTED_DXVK_STAMP="$(cat patches/dxvk/*.patch | sha256sum | awk '{print $1}')"
CURRENT_DXVK_STAMP="$(cat build/android/src/dxvk-native/.spel2_patch_stamp 2>/dev/null || true)"
READELF="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
NEED_DEPS=0
if [[ ! -f build/android/sysroot/lib/libdxvk_d3d11.so ]] || [[ ! -f build/android/sysroot/lib/libSDL3.so ]] || [[ "$CURRENT_DXVK_STAMP" != "$EXPECTED_DXVK_STAMP" ]]; then
  NEED_DEPS=1
else
  for so in build/android/sysroot/lib/libSDL3.so build/android/sysroot/lib/libdxvk_d3d11.so build/android/sysroot/lib/libdxvk_dxgi.so; do
    if [[ -n "$("$READELF" -lW "$so" | awk '$1=="LOAD" && $NF!="0x4000" && $NF!="0x8000" && $NF!="0x10000" && $NF!="0x20000" {print $NF}')" ]]; then
      NEED_DEPS=1
      break
    fi
  done
fi
if [[ "$NEED_DEPS" -eq 1 ]]; then
  ./scripts/build_android_deps.sh
fi
./scripts/build_android_apk.sh "$@"
'@
    $AndroidScript = $AndroidScript -replace "`r`n", "`n"

    $AndroidCmdArgs = @("android")
    if (-not $NoFmod) {
        $env:FMOD_SDK_DIR = $FmodMountDir
        $AndroidCmdArgs += $FmodContainerEnvArgs
    } else {
        Remove-Item Env:\FMOD_SDK_DIR -ErrorAction SilentlyContinue
    }
    $AndroidCmdArgs += @("bash", "-euo", "pipefail", "-c", $AndroidScript, "_")
    $AndroidCmdArgs += $ApkArgs

    & $DkScript @AndroidCmdArgs
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
} finally {
    if ($null -eq $PrevSpelDir) {
        Remove-Item Env:\SPELUNKY2_DIR -ErrorAction SilentlyContinue
    } else {
        $env:SPELUNKY2_DIR = $PrevSpelDir
    }
    if ($null -eq $PrevFmodDir) {
        Remove-Item Env:\FMOD_SDK_DIR -ErrorAction SilentlyContinue
    } else {
        $env:FMOD_SDK_DIR = $PrevFmodDir
    }
}

Write-Host "=== [5/5] Copy output APK ==="
$BuiltApk = Join-Path $RepoRoot "build\android\spel2-android-built.apk"
if (-not (Test-Path -LiteralPath $BuiltApk -PathType Leaf)) {
    [Console]::Error.WriteLine("ERROR: expected APK not found at $BuiltApk")
    exit 1
}

if ([System.IO.Path]::IsPathRooted($Out)) {
    $OutApkAbs = $Out
} else {
    $OutApkAbs = Join-Path $RepoRoot $Out
}
$OutParent = Split-Path -Parent $OutApkAbs
if (-not [string]::IsNullOrEmpty($OutParent) -and -not (Test-Path -LiteralPath $OutParent -PathType Container)) {
    New-Item -ItemType Directory -Force -Path $OutParent | Out-Null
}
Copy-Item -LiteralPath $BuiltApk -Destination $OutApkAbs -Force
$SizeMB = [Math]::Round((Get-Item -LiteralPath $OutApkAbs).Length / 1MB, 1)
Write-Host "  Built: $OutApkAbs (${SizeMB} MB)"
Write-Host ""
Write-Host "Next steps:"
Write-Host "  adb install --user 0 -r `"$OutApkAbs`""
if (-not $BundleExe) {
    Write-Host "  # Then either import Spel2.exe inside the app UI, or push via ADB:"
    Write-Host "  adb shell mkdir -p /sdcard/Android/data/com.spel2recomp.app/files"
    Write-Host "  adb push `"$Spel2Exe`" /sdcard/Android/data/com.spel2recomp.app/files/Spel2.exe"
}
Write-Host "  adb shell am start -n com.spel2recomp.app/.LauncherActivity"
