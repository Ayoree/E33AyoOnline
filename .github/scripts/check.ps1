$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

$downloads = Join-Path $env:RUNNER_TEMP 'e33-downloads'
New-Item -ItemType Directory -Force -Path $downloads | Out-Null

function Get-VerifiedTool([string] $Url, [string] $Sha256) {
    $file = Join-Path $downloads ([IO.Path]::GetFileName($Url))
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) {
        curl.exe --fail --silent --show-error --location --retry 3 --output $file $Url
    }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $Sha256) {
        throw "Checksum mismatch for $file"
    }
    return $file
}

$cmake = Get-VerifiedTool 'https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-x86_64.zip' `
    'bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c'
$llvm = Get-VerifiedTool 'https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.8/LLVM-22.1.8-win64.exe' `
    '16e5709785fef73c854646241c4a92c5cd574318d1b33c63330dd7721903e55c'

$tools = Join-Path $env:RUNNER_TEMP 'e33-tools'
[IO.Compression.ZipFile]::ExtractToDirectory($cmake, $tools, $true)
7z x $llvm "-o$tools\llvm" -y -bso0 'bin\clang*.exe' 'bin\lld-link.exe' 'bin\llvm-lib.exe' `
    'bin\llvm-mt.exe' 'bin\llvm-ar.exe' 'bin\llvm-ranlib.exe' 'lib\clang\22\*'

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio C++ Build Tools for x64 were not found.' }
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'
$env:PATH = "$tools\cmake-4.5.1-windows-x86_64\bin;$tools\llvm\bin;$env:PATH"

Set-Location -LiteralPath "$PSScriptRoot/../../code"
cmake --version
clang-cl --version
cmake --workflow --preset check

$package = (Resolve-Path 'build/clang/Release').Path
$expected = @('version.dll', 'E33AyoOnline/E33AyoOnline.dll', 'E33AyoOnline/Config.toml',
    'E33AyoOnline/LICENSE', 'E33AyoOnline/THIRD_PARTY_NOTICES.txt')
$actual = Get-ChildItem -LiteralPath $package -File -Recurse -Force | ForEach-Object {
    if (!$_.Length) { throw "Empty package file: $($_.Name)" }
    [IO.Path]::GetRelativePath($package, $_.FullName).Replace('\', '/')
}
if (Compare-Object $expected $actual -CaseSensitive) {
    throw "Unexpected Release contents: $($actual -join ', ')"
}

$version = Select-String -Path 'build/clang/CMakeCache.txt' -Pattern '^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)$'
if (!$version) { throw 'Expected a major.minor.patch CMake project version.' }
"tag=v$($version.Matches[0].Groups[1].Value)" >> $env:GITHUB_OUTPUT
