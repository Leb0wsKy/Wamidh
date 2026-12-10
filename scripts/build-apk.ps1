# Build the Wamidh Android app (.apk) from the web dashboard, with Capacitor (web/capacitor.config.ts).
# Usage (from the repo root):  powershell -ExecutionPolicy Bypass -File scripts\build-apk.ps1 [-Install]
#   -Install   also installs the app on the running Android emulator or USB phone (adb).
# Needs: Node.js, the Android SDK (%LOCALAPPDATA%\Android\Sdk) and a Java 21 JDK. Gradle 8.14 does
# not run on newer Java versions, so the script looks for a JDK 21 and uses it for this build only.

param([switch]$Install)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$web = Join-Path $repo "web"
$sdk = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA "Android\Sdk" }
if (-not (Test-Path $sdk)) { throw "Android SDK not found at $sdk (set ANDROID_HOME)." }

# A Java 21 JDK: JAVA21_HOME if set, else the portable Temurin in %LOCALAPPDATA%\Programs\temurin.
$jdk = $env:JAVA21_HOME
if (-not $jdk) {
    $jdk = Get-ChildItem (Join-Path $env:LOCALAPPDATA "Programs\temurin") -Directory -Filter "jdk-21*" -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $jdk -or -not (Test-Path (Join-Path $jdk "bin\java.exe"))) {
    throw "No Java 21 JDK found. Unzip Eclipse Temurin 21 into %LOCALAPPDATA%\Programs\temurin, or set JAVA21_HOME."
}
$env:JAVA_HOME = $jdk

Write-Host "1/3 building the dashboard (web/dist) ..."
Push-Location $web
try {
    npm run build
    if ($LASTEXITCODE -ne 0) { throw "Web build failed." }

    Write-Host "2/3 copying it into the Android project ..."
    npx cap sync android
    if ($LASTEXITCODE -ne 0) { throw "Capacitor sync failed." }
} finally { Pop-Location }

# Where the Android SDK is, for Gradle (machine-specific, git-ignored).
Set-Content -Path (Join-Path $web "android\local.properties") -Value ("sdk.dir=" + ($sdk -replace '\\', '/')) -Encoding ascii

Write-Host "3/3 building the APK with Java at $jdk ..."
Push-Location (Join-Path $web "android")
try {
    .\gradlew.bat assembleDebug --console=plain
    if ($LASTEXITCODE -ne 0) { throw "Gradle build failed." }
} finally { Pop-Location }

$apk = Join-Path $web "android\app\build\outputs\apk\debug\app-debug.apk"
Write-Host ""
Write-Host "APK: $apk"

if ($Install) {
    $adb = Join-Path $sdk "platform-tools\adb.exe"
    & $adb install -r $apk
    if ($LASTEXITCODE -ne 0) { throw "adb install failed: is the emulator running or a phone plugged in?" }
    & $adb shell am start -n tn.wamidh.app/.MainActivity | Out-Null
    Write-Host "Installed and started on the device."
}
