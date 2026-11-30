[CmdletBinding()]
param([switch]$Installer)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root 'build'
$stage = Join-Path $root 'dist\Vasya'
$setup = Join-Path $root 'dist\Vasya-Setup-x64.exe'
New-Item -ItemType Directory -Force (Join-Path $stage 'models'), (Join-Path $stage 'licenses'), $build | Out-Null

function Get-Asset($Url, $Destination, $Hash) {
    if (!(Test-Path $Destination) -or (Get-FileHash $Destination).Hash -ne $Hash) {
        Invoke-WebRequest -Uri $Url -OutFile $Destination
    }
    if ((Get-FileHash $Destination).Hash -ne $Hash) {
        throw "Asset SHA-256 mismatch: $Destination"
    }
}

$archive = Join-Path $build 'whisper.cpp-1.8.2.zip'
Get-Asset 'https://codeload.github.com/ggml-org/whisper.cpp/zip/refs/tags/v1.8.2' $archive '9877f0a41a6277adc2f44f896d99be9c102578423048064002ee5b18bf8e5ce7'
$source = Join-Path $build 'whisper.cpp-1.8.2'
Expand-Archive $archive -DestinationPath $build -Force
Get-Asset 'https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base-q5_1.bin' (Join-Path $stage 'models\whisper.bin') '422f1ae452ade6f30a004d7e5c6a43195e4433bc370bf23fac9cc591f01a8898'

& cmake -S $root -B $build -A x64 "-DWHISPER_SOURCE_DIR=$source"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
& cmake --build $build --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw 'Windows build failed' }
& ctest --test-dir $build -C Release --output-on-failure
if ($LASTEXITCODE -ne 0) { throw 'Core tests failed' }

Copy-Item (Join-Path $build 'Release\Vasya.exe') (Join-Path $stage 'Vasya.exe')
Copy-Item (Join-Path $root 'licenses\*') (Join-Path $stage 'licenses') -Force
Copy-Item (Join-Path $root 'README.md') (Join-Path $stage 'README.md') -Force
$selfTest = Start-Process (Join-Path $stage 'Vasya.exe') -ArgumentList '--check-model' -Wait -PassThru
if ($selfTest.ExitCode -ne 0) { throw 'The packaged Whisper model did not load and decode' }

if ($Installer) {
    $nsis = Get-Command 'makensis.exe' -ErrorAction SilentlyContinue
    $compiler = if ($nsis) { $nsis.Source } else {
        Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'NSIS\makensis.exe'
    }
    if (!(Test-Path $compiler)) { throw 'Install NSIS on the build machine or omit -Installer' }
    & $compiler "/DSTAGE=$stage" "/DSETUP=$setup" (Join-Path $PSScriptRoot 'installer.nsi')
    if ($LASTEXITCODE -ne 0 -or !(Test-Path $setup)) { throw 'Installer build failed' }
}
