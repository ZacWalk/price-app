param([Parameter(Mandatory)][string]$App, [Parameter(Mandatory)][string]$Cli, [Parameter(Mandatory)][string]$Directory)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$root = Join-Path $Directory ([Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Force $root
$script:checks = 0
function Check([bool]$condition, [string]$message) {
    $script:checks++
    if (-not $condition) { throw $message }
}
# Offscreen only: the viewer paints off the desktop, prints one line and exits.
function Invoke-Viewer([string[]]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new($App)
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.WorkingDirectory = $root
    foreach ($argument in @('--offscreen') + $Arguments) { $info.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        if (-not $process.WaitForExit(20000)) {
            $process.Kill($true)
            $process.WaitForExit()
            throw "viewer did not finish within 20 s: $($Arguments -join ' ')"
        }
        return @{ code = $process.ExitCode; output = $stdout.GetAwaiter().GetResult() }
    } finally { $process.Dispose() }
}
function Write-Run([string]$Name, [int]$Rows) {
    $run = Join-Path $root $Name
    $null = New-Item -ItemType Directory -Force $run
    $lines = @('time,price,position,gross,cost,equity')
    for ($i = 0; $i -lt $Rows; $i++) {
        $lines += '{0},1000.0,{1},0.0001,0.0,{2}' -f (1577836800000L + (2000 + $i) * 900000L), (($i % 3) - 1), (-0.05 - $i * 0.0001)
    }
    [IO.File]::WriteAllLines((Join-Path $run 'equity.csv'), $lines)
    [IO.File]::WriteAllText((Join-Path $run 'manifest.txt'), "data_hash=$script:dataHash`n")
    return $run
}

$result = Invoke-Viewer @()
Check ($result.code -eq 0 -and $result.output -match 'Load a saved model, then load CSV data') "viewer without data: $($result.code) $($result.output)"

$bars = Join-Path $root 'bars.bin'
& "$PSScriptRoot/fixture.ps1" -Output $bars
$script:dataHash = (& $App --bars $bars -tool:chart_series | ConvertFrom-Json).data_hash
Check ($LASTEXITCODE -eq 0 -and $script:dataHash -match '^[0-9a-f]{16}$') 'viewer did not expose bar identity'
$run = Write-Run 'run' 4000
$result = Invoke-Viewer @('--bars', $bars, '--run', $run)
Check ($result.code -eq 0 -and $result.output -match 'ETHUSDT  16000 bars') "viewer with bars and run: $($result.code) $($result.output)"

$result = Invoke-Viewer @('--bars', $bars, '--run', (Join-Path $root 'absent'))
Check ($result.code -eq 0 -and $result.output -match 'cannot open .*manifest.txt') "viewer with a missing run: $($result.code) $($result.output)"

# A typo once made its value the bar file, and a bare --run swallowed the next option as its directory.
$result = Invoke-Viewer @('--bars', $bars, '--rn', $run)
Check ($result.code -eq 0 -and $result.output -match 'unknown option --rn  -  the viewer takes') "viewer with an unknown option: $($result.code) $($result.output)"
$result = Invoke-Viewer @('--bars', $bars, '--run')
Check ($result.code -eq 0 -and $result.output -match '--run needs a value') "viewer with a bare --run: $($result.code) $($result.output)"

# A valid header with no records, opened with a run, once read bars.front() of an empty series.
$empty = Join-Path $root 'empty.bin'
& "$PSScriptRoot/fixture.ps1" -Output $empty -Count 0
$result = Invoke-Viewer @('--bars', $empty, '--run', $run)
Check ($result.code -eq 0 -and $result.output -match 'ETHUSDT  0 bars') "viewer with empty bars and a run: $($result.code) $($result.output)"

# Non-finite prices once mapped to y = INT_MIN and walked ~2^31 pixels per column; the reader now refuses them.
$bytes = [IO.File]::ReadAllBytes($bars)
$nan = [BitConverter]::GetBytes([double]::NaN)
$infinity = [BitConverter]::GetBytes([double]::PositiveInfinity)
foreach ($start in @(4000, 8000, 12000)) {
    for ($i = $start; $i -lt $start + 40; $i++) {
        foreach ($field in 1..4) {
            $value = if ($i % 2) { $nan } else { $infinity }
            [Array]::Copy($value, 0, $bytes, 35 + $i * 72 + $field * 8, 8)
        }
    }
}
$nonfinite = Join-Path $root 'nonfinite.bin'
[IO.File]::WriteAllBytes($nonfinite, $bytes)
$watch = [Diagnostics.Stopwatch]::StartNew()
$result = Invoke-Viewer @('--bars', $nonfinite)
Check ($result.code -eq 0 -and $result.output -match 'bar 4001: expected finite positive OHLC prices') "viewer with non-finite prices: $($result.code) $($result.output)"
Check ($watch.ElapsedMilliseconds -lt 10000) "viewer with non-finite prices took $($watch.ElapsedMilliseconds) ms"

$genericCsv = Join-Path $root 'generic.csv'
$genericBars = Join-Path $root 'generic.bin'
[IO.File]::WriteAllLines($genericCsv, @('time,open,high,low,close,session',
    '1709933400000,0.00000001,0.00000002,0.000000005,0.000000015,1',
    '1710181800000,0.000000015,0.000000025,0.00000001,0.00000002,2'))
$output = & $Cli bars --format ohlcv --in $genericCsv --out $genericBars --symbol TEST --interval 15m `
    --calendar fixture-sessions --currency USD 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0) "generic viewer input import: $output"
$genericHash = (& $App --bars $genericBars -tool:chart_series | ConvertFrom-Json).data_hash
$genericRun = Join-Path $root 'generic-run'
$null = New-Item -ItemType Directory $genericRun
[IO.File]::WriteAllLines((Join-Path $genericRun 'equity.csv'), @('time,price,position,gross,cost,equity',
    '1710181800000,0.00000002,1,0.001,0.0005,0.0005'))
[IO.File]::WriteAllText((Join-Path $genericRun 'manifest.txt'), "data_hash=$genericHash`n")
$result = Invoke-Viewer @('--bars', $genericBars, '--run', $genericRun)
Check ($result.code -eq 0 -and $result.output -match 'TEST  2 bars' -and
    $result.output -notmatch 'mismatch|does not match|invalid|cannot open') "viewer session-gap timestamp alignment: $($result.output)"
$result = Invoke-Viewer @('--bars', $genericBars, '--run', $run)
Check ($result.output -match 'data hash does not match') 'viewer accepted a run for unrelated bars'
[IO.File]::WriteAllLines((Join-Path $genericRun 'equity.csv'), @('time,price,position,gross,cost,equity',
    '1710181800000junk,0.00000002,256,0,0,nonsense'))
$result = Invoke-Viewer @('--bars', $genericBars, '--run', $genericRun)
Check ($result.output -match 'invalid equity.csv row') 'viewer silently repaired corrupt equity'

$trainCsv = Join-Path $root 'learn.csv'
$otherCsv = Join-Path $root 'other.csv'
$model = Join-Path $root 'test.alpha'
$secondModel = Join-Path $root 'second.alpha'
$n = 3600
$stamp = 1704067200000L
$rows = [Collections.Generic.List[string]]::new()
$other = [Collections.Generic.List[string]]::new()
$rows.Add('time,open,high,low,close')
$other.Add($rows[0])
for ($i = 0; $i -lt $n; $i++) {
    $price = 100 + ($i % 43)
    $time = $stamp + $i * 60000L
    $rows.Add("$time,$price,$($price+2),$($price-1),$($price+1)")
    if ($i -ge 2880) { $price += 50 }
    $other.Add("$time,$price,$($price+2),$($price-1),$($price+1)")
}
[IO.File]::WriteAllLines($trainCsv, $rows)
[IO.File]::WriteAllLines($otherCsv, $other)
$fit = @('--symbol', 'TEST', '--interval', '1m', '--calendar', 'utc', '--currency', 'USD', '--seed', '7', '--hidden', '4')
$output = & $Cli fit --in $trainCsv --out $model @fit 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0 -and $output -match 'Reserved: 720 bars') "fit did not reserve its suffix: $output"
$output = & $Cli fit --in $otherCsv --out $secondModel @fit 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0 -and (Get-FileHash $model).Hash -eq (Get-FileHash $secondModel).Hash) `
    "held-out prices changed the trained model: $output"
$output = & $Cli simulate --model $model --data $otherCsv 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0 -and $output -match 'After training cutoff: 2024-01-03 00:01:00.*718 decisions' -and
    $output -match 'next-open fills') `
    "saved model did not replay another CSV after the cutoff: $output"
$result = Invoke-Viewer @('--model', $model, '--data', $otherCsv, '--simulate')
Check ($result.code -eq 0 -and $result.output -match 'After training cutoff.*718 decisions') `
    "View did not show the fresh simulation: $($result.output)"
$fills = (& $App --model $model --data $otherCsv --simulate -tool:chart_bars start=2880 count=2 | ConvertFrom-Json).bars
Check ($LASTEXITCODE -eq 0 -and $fills.Count -eq 2 -and -not $fills[0].in_run -and $fills[1].in_run) `
    'View placed the next-open fill on the signal bar'
Check ($null -eq $fills[0].equity -and $null -ne $fills[1].equity) `
    'View placed the first next-open equity one bar after its fill'
$output = & $Cli simulate --model $model --data $otherCsv --baseline long --controls 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0 -and
    $output -match '(?s)Net ([+-]?\d+\.\d+)%.*Timing controls, median net: rotated ([+-]\d+\.\d+)% \| duration-matched shuffle ([+-]\d+\.\d+)%' -and
    [double]$Matches[1] -eq [double]$Matches[2] -and [double]$Matches[1] -eq [double]$Matches[3]) `
    "matched timing controls changed a constant position's return: $output"
$result = Invoke-Viewer @('--model', $model, '--data', $trainCsv, '--simulate', '--all')
Check ($result.code -eq 0 -and $result.output -match 'All dates \(may overlap training\)') `
    "all-dates replay was not labelled: $($result.output)"
$oldModel = Join-Path $root 'same-close.alpha'
$output = & $Cli fit --in $trainCsv --out $oldModel --fill same-close @fit 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0) "legacy fill training failed: $output"
$output = & $Cli simulate --model $oldModel --data $otherCsv --baseline long 2>&1 | Out-String
Check ($LASTEXITCODE -eq 0 -and $output -match '2024-01-03 00:00:00.*718 decisions' -and
    $output -match 'Policy: long.*same-close \(optimistic\)') "legacy fill replay changed or baseline failed: $output"
$output = & $Cli simulate --model $bars --data $trainCsv 2>&1 | Out-String
Check ($LASTEXITCODE -ne 0 -and $output -match 'supported contract') "invalid model was accepted: $output"
Write-Output "$checks viewer offscreen checks passed"
