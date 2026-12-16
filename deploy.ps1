param(
    [string]$Vm = '',
    [string]$Board = '',
    [switch]$BuildOnly,
    [switch]$Pack
)
$ErrorActionPreference = 'Stop'

# Load local (gitignored) deployment targets if not explicitly provided.
$targetsFile = Join-Path $PSScriptRoot 'build/local/deploy-targets.json'
if (Test-Path -LiteralPath $targetsFile) {
    $cfg = Get-Content -LiteralPath $targetsFile -Raw | ConvertFrom-Json
    if (-not $Vm -and $cfg.Vm) { $Vm = $cfg.Vm }
    if (-not $Board -and $cfg.Board) { $Board = $cfg.Board }
}
if (-not $Vm -and $env:MHF_RK_VM) { $Vm = $env:MHF_RK_VM }
if (-not $Board -and $env:MHF_RK_BOARD) { $Board = $env:MHF_RK_BOARD }

if (-not $Vm) { throw 'Provide -Vm user@host, set MHF_RK_VM, or configure build/local/deploy-targets.json' }
if (-not $BuildOnly -and -not $Board) { throw 'Provide -Board user@host, set MHF_RK_BOARD, or configure build/local/deploy-targets.json' }

$checkList = if ($BuildOnly) { @($Vm) } else { @($Vm, $Board) }
foreach ($target in $checkList) {
    if ($target -notmatch '^[a-z_][a-z0-9_-]*@[a-z0-9][a-z0-9.-]*$') { throw "Expected user@hostname, got: $target" }
}

if ($Pack) {
    python (Join-Path $PSScriptRoot 'ports/rk3588/pack-main.py')
    if ($LASTEXITCODE) { throw 'pack-main.py failed' }
}

$archive = Join-Path $PSScriptRoot 'build/rk-main/MHF_GimbalQt-rk3588.tar'
$manifestPath = Join-Path $PSScriptRoot 'build/rk-main/manifest.json'
if (!(Test-Path -LiteralPath $archive) -or !(Test-Path -LiteralPath $manifestPath)) {
    throw 'Run python ports/rk3588/pack-main.py first (or pass -Pack).'
}

# Verify the tar archive is up-to-date against all tracked source files.
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
if ($manifest.archive_sha256 -ne $hash) {
    throw 'Archive hash mismatch with manifest.json. Run: python ports/rk3588/pack-main.py (or pass -Pack).'
}
foreach ($prop in $manifest.sources.PSObject.Properties) {
    $srcPath = Join-Path $PSScriptRoot $prop.Name
    if (!(Test-Path -LiteralPath $srcPath)) {
        throw "Tracked source missing: $($prop.Name). Re-run pack-main.py."
    }
    $bytes = [System.IO.File]::ReadAllBytes($srcPath)
    if ($prop.Name.EndsWith('.sh') -or $prop.Name.EndsWith('.py')) {
        $text = [System.Text.Encoding]::UTF8.GetString($bytes).Replace("`r`n", "`n")
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($text)
    }
    $sha = [System.BitConverter]::ToString(([System.Security.Cryptography.SHA256]::Create()).ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
    if ($sha -ne $prop.Value) {
        throw "Source modified since last pack ($($prop.Name)). Run: python ports/rk3588/pack-main.py (or pass -Pack)."
    }
}

$id = [guid]::NewGuid().ToString('N').Substring(0,12)
$name = "MHF_GimbalQt_RK3588-$id"
scp $archive "${Vm}:$name.tar"
if ($LASTEXITCODE) { throw 'VM upload failed' }
$options = if ($BuildOnly) { '' } else { '--deploy' }
$boardEnv = if ($Board) { "BOARD=$Board " } else { '' }
$command = "set -eu; cd ~; echo '$hash  $name.tar' | sha256sum -c -; mkdir -p embedded/projects; mkdir embedded/projects/$name; tar -xmf $name.tar -C embedded/projects/$name; cd embedded/projects/$name; ${boardEnv}bash ports/rk3588/build-main.sh $options"
ssh -t $Vm $command
if ($LASTEXITCODE) { throw 'Build or deployment failed' }
