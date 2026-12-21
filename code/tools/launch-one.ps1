# Starts one game instance for local testing: the first (saves in Saved), or with -Second the second (saves in
# Saved_B, the window to the right of the first's).
param(
	[string] $GameExe,
	[int] $Width = 1280,
	[int] $Height = 720,
	[switch] $Fullscreen,
	[switch] $Second,
	[string[]] $ExtraArgs = @()
)

$ErrorActionPreference = 'Stop'
$appId = '1903340'

function Find-GameExe
{
	$steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam').SteamPath
	$vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
	$library = $null
	$current = $null
	foreach ($line in Get-Content $vdf)
	{
		if ($line -match '^\s*"path"\s*"(.+)"')
		{
			$current = $Matches[1] -replace '\\\\', '\'
		}
		elseif ($line -match "^\s*`"$appId`"\s")
		{
			$library = $current
			break
		}
	}
	if (-not $library)
	{
		throw "App $appId is not listed in $vdf"
	}
	return Join-Path $library 'steamapps\common\Expedition 33\Sandfall\Binaries\Win64\SandFall-Win64-Shipping.exe'
}

if (-not $GameExe)
{
	$GameExe = Find-GameExe
}
if (-not (Test-Path -LiteralPath $GameExe))
{
	throw "Game executable not found: $GameExe"
}

$common = @('Sandfall')
if (-not $Fullscreen)
{
	$x = if ($Second) { $Width } else { 0 }
	$common += @('-windowed', "-ResX=$Width", "-ResY=$Height", "-WinX=$x", '-WinY=0')
}
if ($Second)
{
	$common += '-saveddirsuffix=B'
}

# Without SteamAppId a directly started game crashes during startup
$previousAppId = $env:SteamAppId
$env:SteamAppId = $appId
try
{
	$game = Start-Process -FilePath $GameExe -ArgumentList ($common + $ExtraArgs) -PassThru
}
finally
{
	$env:SteamAppId = $previousAppId
}

Write-Output "PID $($game.Id), $(if ($Second) { 'Saved_B' } else { 'Saved' })"
