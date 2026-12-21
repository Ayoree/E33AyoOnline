# Starts two game instances side by side for local testing.
param(
	[string] $GameExe,
	[int] $Width = 1280,
	[int] $Height = 720,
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

$common = @('Sandfall', '-windowed', "-ResX=$Width", "-ResY=$Height", '-WinY=0')

# Without SteamAppId a directly started game crashes during startup
$previousAppId = $env:SteamAppId
$env:SteamAppId = $appId
try
{
	$a = Start-Process -FilePath $GameExe -ArgumentList ($common + @('-WinX=0') + $ExtraArgs) -PassThru
	$b = Start-Process -FilePath $GameExe -ArgumentList ($common + @("-WinX=$Width", '-saveddirsuffix=B') + $ExtraArgs) -PassThru
}
finally
{
	$env:SteamAppId = $previousAppId
}

Write-Output "A: PID $($a.Id), Saved"
Write-Output "B: PID $($b.Id), Saved_B"
