param([Parameter(Mandatory)][string]$Cli, [Parameter(Mandatory)][string]$Directory)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
# A command's argv: the base options, each replaced by the case's own value for it, then the case's stray words. A case is
# then refused for its own value, never for repeating an option the base already gives.
function Merge-Options([string]$Command, [System.Collections.IDictionary]$Base, [object[]]$Case) {
    $options = [ordered]@{}
    foreach ($key in $Base.Keys) { $options[$key] = $Base[$key] }
    $words = @()
    for ($i = 0; $i -lt $Case.Count; $i++) {
        if ([string]$Case[$i] -like '--*') { $options[[string]$Case[$i]] = $Case[$i + 1]; $i++ }
        else { $words += [string]$Case[$i] }
    }
    $argv = @($Command)
    foreach ($key in $options.Keys) {
        $argv += $key
        if ($null -ne $options[$key]) { $argv += [string]$options[$key] }
    }
    return @($argv + $words)
}
$root = Join-Path $Directory ([Guid]::NewGuid().ToString('N'))
$bars = Join-Path $root 'bars.bin'
& "$PSScriptRoot/fixture.ps1" -Output $bars
& "$PSScriptRoot/agents.ps1" -Cli $Cli -Root "$root/first" -Bars $bars
& "$PSScriptRoot/agents.ps1" -Cli $Cli -Root "$root/second" -Bars $bars
$first = Get-Content "$root/first/summary.json" -Raw | ConvertFrom-Json
$second = Get-Content "$root/second/summary.json" -Raw | ConvertFrom-Json
$checks = 0
foreach ($a in $first) {
    $b = $second | Where-Object agent -eq $a.agent
    $checks++
    if ($a.metrics -cne $b.metrics -or $a.equity -cne $b.equity -or $a.exit -ne $b.exit) {
        throw "$($a.agent) does not reproduce"
    }
}
if ($IsWindows) {
    # Keep exact v1 positions, gross, costs and equity while metrics, random evaluation and the fold layout follow the
    # current contract. A gap of 1100 and no validation trains and tests on the bars v1 did with --valid 500 --gap 300.
    $expected = @{
        flat='8B9DC0C888CB6C59C8138CEA115723FAC88909CC4D09E7483B4712C9E8E0A6C9'
        long='72112EF1F26F0D6113E9FF2C83EFE679E5FFC41720C8A93FB4F479A7BB2A8763'
        short='2ACB6B798C75905219F44DA33935DA72195A80F6E19625843BB235179263FB0B'
        crossover='57A2F8ECFFAD588CE7E8AC36AAD43A04BEDC6D1874EE83989ECB8B6356D4EF1C'
        breakout='2F33F3DAA020F7DC7B3637FB4F60ABE6DF15844FD31AAF639D6559263E040621'
        qtable='B513AD920D058218CDFC811CB7C77D30E99D06E79847FF65219A60BCBBB4F11F'
    }
    & "$PSScriptRoot/agents.ps1" -Cli $Cli -Root "$root/pinned" -Bars $bars -Agents @($expected.Keys) -Valid 0 -Gap 1100
    foreach ($a in Get-Content "$root/pinned/summary.json" -Raw | ConvertFrom-Json) {
        $checks++
        if ($a.equity -cne $expected[$a.agent]) { throw "$($a.agent) differs from the pre-fix v1 equity baseline" }
    }
}
# The v1 rotation once dropped the last record, its return, cost and exposure, from the rotated control.
foreach ($a in $first) {
    $metrics = Import-Csv "$root/first/$($a.agent)/$($a.run)/metrics.csv"
    $headline = $metrics | Where-Object { $_.variant -eq 'ensemble' -and $_.fold -eq '-1' -and $_.cost_bps -eq '5.00' }
    $rotated = $metrics | Where-Object { $_.variant -eq 'control:ensemble-rotated' -and $_.fold -eq '-1' }
    $checks++
    if (-not $headline -or -not $rotated -or $headline.bars -ne $rotated.bars -or $headline.cost_paid -ne $rotated.cost_paid -or
        $headline.turnover -ne $rotated.turnover -or $headline.time_long -ne $rotated.time_long -or
        $headline.time_short -ne $rotated.time_short) {
        throw "$($a.agent) rotation changed count, costs, turnover or exposure"
    }
}
$a = $first | Where-Object agent -eq 'dqn'
$b = $second | Where-Object agent -eq 'dqn'
foreach ($filename in @('weights.bin', 'learning.csv')) {
    $checks++
    if ((Get-FileHash "$root/first/dqn/$($a.run)/$filename").Hash -cne (Get-FileHash "$root/second/dqn/$($b.run)/$filename").Hash) {
        throw "DQN $filename does not reproduce"
    }
}
$manifest = "$root/first/dqn/$($a.run)/manifest.txt"
$learning = Import-Csv "$root/first/dqn/$($a.run)/learning.csv"
$checks++
if (-not @($learning | Where-Object { [double]$_.loss -gt 0 }).Count) { throw 'Real DQN never trained a batch' }
$text = Get-Content $manifest -Raw
$checks++
if ($text -notmatch 'dqn_numerics=cmlp-f32-scalar-he-splitmix64-v1') { throw 'DQN numerics metadata missing' }
# Seeds 7 and 7926 once printed as identical rows, and long keys and variants pushed their rows out of line.
$report = & $Cli report --run $a.run --root "$root/first/dqn" 2>&1 | Out-String
$reported = $LASTEXITCODE
$lines = $report -split '\r?\n'
$pooled = [array]::IndexOf($lines, 'pooled results (fold -1)')
$table = @($lines[($pooled + 1)..($lines.Count - 1)] | Where-Object { $_ })
$checks++
if ($reported -ne 0 -or $pooled -lt 4 -or $table[0] -notmatch '^\s+variant\s+seed\s+cost\s' -or
    $report -notmatch '(?m)^\s+dqn\s+7\s+5\.00\s' -or $report -notmatch '(?m)^\s+dqn\s+7926\s+5\.00\s') {
    throw "report does not say which seed each row came from:`n$report"
}
$checks++
if (@($table | ForEach-Object Length | Sort-Object -Unique).Count -ne 1 -or
    @($lines[2..($pooled - 2)] | ForEach-Object { ([regex]::Match($_, '^  \S+ +')).Length } | Sort-Object -Unique).Count -ne 1) {
    throw "report columns are out of line:`n$report"
}
# A share of a gross that is not positive once printed as 0%, which reads as trading for free.
$log = Get-Content "$root/first/crossover.log"
$crossover = ($first | Where-Object agent -eq 'crossover').run
foreach ($row in Import-Csv "$root/first/crossover/$crossover/metrics.csv" | Where-Object {
        $_.fold -eq '-1' -and $_.seed -eq '0' -and $_.cost_bps -eq '5.00' -and $_.variant -in @('flat', 'long', 'random', 'crossover', 'breakout') }) {
    $line = $log | Where-Object { $_ -match "^\s+$($row.variant)\s+-?\d" } | Select-Object -First 1
    $expected = if ([double]$row.gross_return -gt 0) { '\d%$' } else { '\s-$' }
    $checks++
    if ($line -notmatch $expected) { throw "cost% of $($row.variant) with gross $($row.gross_return): '$line'" }
    # Costs are linear in the units charged, so at 5 bps and no slippage break-even is 5 * gross / cost.
    $cell = ($line.Trim() -split '\s+')[-2]
    $checks++
    if ([double]$row.gross_return -gt 0 -and [double]$row.cost_paid -gt 0) {
        $breakeven = 5 * [double]$row.gross_return / [double]$row.cost_paid
        if ([Math]::Abs([double]$cell - $breakeven) -gt 0.051) { throw "break-even of $($row.variant) is $cell, expected $breakeven" }
    } elseif ($cell -ne '-') { throw "break-even of $($row.variant) with gross $($row.gross_return) is '$cell', not '-'" }
}
# The calendar breakdown has to partition the pooled headline exactly: every scored bar once, nets adding up.
$headline = Import-Csv "$root/first/crossover/$crossover/metrics.csv" | Where-Object {
    $_.variant -eq 'ensemble' -and $_.fold -eq '-1' -and $_.cost_bps -eq '5.00' }
$at = [array]::IndexOf($log, ($log | Where-Object { $_ -like 'By calendar month*' } | Select-Object -First 1))
$periods = @()
for ($i = $at + 2; $at -ge 0 -and $i -lt $log.Count -and $log[$i] -match '^\s+\d{4}-\d{2}\s'; $i++) { $periods += , ($log[$i].Trim() -split '\s+') }
$checks++
if ($periods.Count -lt 2 -or ($periods | ForEach-Object { [long]$_[1] } | Measure-Object -Sum).Sum -ne [long]$headline.bars -or
    [Math]::Abs(($periods | ForEach-Object { [double]$_[3] } | Measure-Object -Sum).Sum - [double]$headline.net_return) -gt 0.001) {
    throw "calendar periods do not partition the headline:`n$($log -join "`n")"
}
$legacy = "$root/legacy/legacy-run"
$null = New-Item -ItemType Directory -Force $legacy
[IO.File]::WriteAllText("$legacy/manifest.txt", ($text -replace '(?m)^dqn_numerics=.*\r?\n',''))
$output = & $Cli verify --run legacy-run --root "$root/legacy" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'legacy runs require') { throw 'Legacy DQN verify was not explicitly rejected' }
# A learner recorded before its training reward charged the episode-end liquidation is refused, not re-run to other numbers.
[IO.File]::WriteAllText("$legacy/manifest.txt", ($text -replace '(?m)^reward_costs=.*\r?\n',''))
$output = & $Cli verify --run legacy-run --root "$root/legacy" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'reward contract mismatch') { throw "A learner recorded before its reward contract was not refused:`n$output" }
# A run whose folds could validate on earlier test bars is refused, not re-run over other windows.
[IO.File]::WriteAllText("$legacy/manifest.txt", ($text -replace '(?m)^evaluation_contract=.*$', 'evaluation_contract=fold-trades-matched-random-v2'))
$output = & $Cli verify --run legacy-run --root "$root/legacy" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'evaluation contract mismatch') { throw "A run under the v2 fold layout was not refused:`n$output" }
# The Huber threshold changes training, and verify has to bring it back or the re-run is another experiment.
$huber = "$root/huber"
$null = & $Cli walk --bars $bars --agent dqn --seeds 1 --train 5000 --valid 500 --gap 300 --test 2000 --episode 1000 --epochs 1 --hidden 8,8 --batch 8 --target-sync 50 --seed 7 --huber-delta 16 --out $huber 2>&1
$run = (Get-ChildItem $huber -Directory | Select-Object -First 1).Name
$output = & $Cli verify --run $run --root $huber 2>&1 | Out-String
$checks++
if ((Get-Content "$huber/$run/manifest.txt" -Raw) -notmatch '(?m)^huber_delta=16' -or $output -notmatch 'reproduced: \d+ recorded artifacts byte-identical') {
    throw "A run with --huber-delta 16 was not recorded and reproduced:`n$output"
}
[IO.File]::WriteAllText("$legacy/manifest.txt", ($text -replace '(?m)^libcmlp_revision=.*$', ('libcmlp_revision=' + ('0' * 40))))
$output = & $Cli verify --run legacy-run --root "$root/legacy" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'mlp library \(libnncpu\) revision mismatch') { throw 'Mismatched library revision was not explicitly rejected' }
# Each case replaces the base option it names, so it is refused for its own value and not for a repeated option.
$walkBase = [ordered]@{ '--bars' = $bars; '--agent' = 'dqn'; '--seeds' = '1'; '--train' = '5000'; '--gap' = '300';
    '--test' = '2000'; '--episode' = '1000'; '--epochs' = '1'; '--hidden' = '8,8'; '--out' = "$root/invalid" }
foreach ($case in @(@('--batch','0'), @('--target-sync','0'), @('--lr','NaN'), @('--lr-decay','0'),
    @('--seeds','0'), @('--train','-1'), @('--agent','bogus'), @('--agnet','breakout'), @('--hidden','abc'),
    @('--hidden','64,0'), @('--epsilon-decay','-5'), @('stray'))) {
    $null = & $Cli @(Merge-Options 'walk' $walkBase $case) 2>&1
    $checks++
    if ($LASTEXITCODE -ne 2) { throw "Invalid config was not rejected: $($case -join ' ')" }
}
$qtable = @('walk', '--bars', $bars, '--agent', 'qtable', '--seeds', '1', '--train', '5000', '--gap', '300',
    '--test', '2000', '--episode', '1000', '--epochs', '1')
foreach ($invalid in @(@('--q-lr','-1'), @('--q-lr','0'), @('--q-lr','1.5'), @('--gamma','1.5'), @('--gamma','-0.1'),
    @('--epsilon-decay','-5'))) {
    $output = & $Cli @qtable --out "$root/invalid" @invalid 2>&1 | Out-String
    $checks++
    if ($LASTEXITCODE -ne 2 -or $output -notmatch 'invalid Q-table configuration') { throw "Invalid qtable config was not rejected: $invalid" }
}
# The edges of each range still train; one step past them does not.
$null = & $Cli @qtable --out "$root/edges" --q-lr 1 --gamma 1 --epsilon-decay 0 2>&1
$edges = $LASTEXITCODE
$null = & $Cli @qtable --out "$root/invalid" --q-lr 1 --gamma 1 --epsilon-decay -1 2>&1
$checks++
if ($edges -notin @(0, 1) -or $LASTEXITCODE -ne 2) { throw "qtable range edges: $edges for the edges, $LASTEXITCODE one past them" }
$checks++
if (@(Get-ChildItem "$root/invalid" -Directory -ErrorAction SilentlyContinue).Count) {
    throw 'A rejected configuration left a run directory behind'
}
# Each refusal names the flag. These once trained anyway: --q-lr 0.5x as 0.5, --seeds 4294967297 as one
# seed, a bare --lr as 1, --cost-bps -5 as a rebate, and every DQN fault shared one vague message.
foreach ($case in @(@('--batch', '0', '--batch must be at least 1'), @('--target-sync', '0', '--target-sync must be at least 1'),
    @('--lr', '0', '--lr must be positive'), @('--lr-decay', '0', '--lr-decay must be positive'),
    @('--gamma', '2', '--gamma must be in \[0, 1\]'), @('--switch-margin', '-1', '--switch-margin must be at least 0'),
    @('--huber-delta', '0', '--huber-delta must be positive'),
    @('--batch', '4294967297', '--batch 4294967297 is out of range'), @('--seeds', '4294967297', '--seeds 4294967297 is out of range'),
    @('--q-lr', '0.5x', "bad finite number --q-lr '0\.5x'"), @('--gamma', '0.9.9', "bad finite number --gamma '0\.9\.9'"),
    @('--cost-bps', '-5', '--cost-bps must be at least 0'), @('--slippage-bps', '-1', '--slippage-bps must be at least 0'),
    @('--cost-activity', '-1', '--cost-activity must be at least 0'), @('--hold-penalty', '-1', '--hold-penalty must be at least 0'),
    @('--seed', '-1', '--seed must be at least 0'), @('--lr', $null, '--lr needs a value'),
    # A gap of 0 would score a window's last decision on the next window's first bar; a negative one overlaps them.
    @('--gap', '0', '--gap must be at least 1 bar'), @('--gap', '-5', '--gap must be at least 1 bar'))) {
    $output = & $Cli @(Merge-Options 'walk' $walkBase @($case[0], $case[1])) 2>&1 | Out-String
    $checks++
    if ($LASTEXITCODE -ne 2 -or $output -notmatch $case[2]) { throw "walk $($case[0]) $($case[1]) was not refused by name:`n$output" }
}
$checks++
if (@(Get-ChildItem "$root/invalid" -Directory -ErrorAction SilentlyContinue).Count) {
    throw 'A configuration refused by name left a run directory behind'
}
# A repeated option is refused by name, never run on whichever of its values came last.
$output = & $Cli walk --bars $bars --gap 300 --gap 500 --out "$root/invalid" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'duplicate option --gap') { throw "a repeated --gap was not refused:`n$output" }
$output = & $Cli bars --in $root --in $root --out "$root/duplicate.bin" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'duplicate option --in' -or (Test-Path "$root/duplicate.bin")) { throw "a repeated --in was not refused:`n$output" }
[IO.File]::WriteAllText("$root/occupied", 'a file, not a runs directory')
$output = & $Cli @(Merge-Options 'walk' $walkBase @('--out', "$root/occupied")) 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'cannot create .*occupied') { throw "walk --out <file> was not refused plainly:`n$output" }
$patternsBase = [ordered]@{ '--bars' = $bars; '--shuffles' = '20' }
foreach ($case in @(@('--width', '0.5x', "bad finite number --width '0\.5x'"), @('--shuffles', '4294967297', 'out of range'),
    @('--block', '-5', 'must be at least 0'), @('--cost-bps', '-5', 'must be at least 0'),
    # Against one shuffled draw, noise survives half the time; 20 is the fewest that can place a 95% threshold.
    @('--shuffles', '19', '--shuffles must be at least 20'))) {
    $output = & $Cli @(Merge-Options 'patterns' $patternsBase @($case[0], $case[1])) 2>&1 | Out-String
    $checks++
    if ($LASTEXITCODE -ne 2 -or $output -notmatch $case[2]) { throw "patterns $($case[0]) $($case[1]) was not refused:`n$output" }
}
# Whole-day blocks keep every bar's hour, so the hour-of-day null never moved and rounding decided its
# verdict (SURVIVES on real 5m bars); fewer than two blocks gave a threshold of 0, and all 20 tests survived.
$text = & $Cli patterns --bars $bars --shuffles 20 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 0 -or [regex]::Matches($text, 'UNTESTED').Count -ne 2 -or
    [regex]::Matches($text, 'against a shuffled 95% of').Count -ne 18) { throw "a null that cannot move was given a verdict:`n$text" }
$text = & $Cli patterns --bars $bars --shuffles 20 --block 50 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 0 -or $text -match 'UNTESTED' -or [regex]::Matches($text, 'against a shuffled 95% of').Count -ne 20) {
    throw "part-day blocks must test every grouping:`n$text"
}
$text = & $Cli patterns --bars $bars --shuffles 20 --block 100000 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 0 -or [regex]::Matches($text, 'UNTESTED').Count -ne 20 -or
    $text -match 'SURVIVES the permutation test' -or $text -match '(?m)  PAYS\r?$') {
    throw "fewer than two blocks must not survive anything:`n$text"
}
# A run without results once reported its manifest alone and exited 0.
$null = New-Item -ItemType Directory -Force "$root/broken/no-metrics"
Copy-Item $manifest "$root/broken/no-metrics"
$output = & $Cli report --run no-metrics --root "$root/broken" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'no metrics\.csv') { throw "report of a run without metrics.csv did not fail:`n$output" }
# A run whose manifest was never published is not complete, however many results it holds: a walk writes its manifest
# last, so a walk that failed leaves exactly this. list omits it, and report and verify refuse it.
$null = New-Item -ItemType Directory -Force "$root/unpublished/no-manifest"
[IO.File]::WriteAllText("$root/unpublished/no-manifest/metrics.csv", "variant,seed`nlong,1`n")
$listed = & $Cli list --root "$root/unpublished" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 0 -or $listed -match 'no-manifest' -or $listed -notmatch 'no runs under') { throw "list showed a run without its manifest:`n$listed" }
$output = & $Cli report --run no-manifest --root "$root/unpublished" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'cannot open') { throw "report took a run without its manifest as complete:`n$output" }
$output = & $Cli verify --run no-manifest --root "$root/unpublished" 2>&1 | Out-String
$checks++
if ($LASTEXITCODE -ne 2 -or $output -notmatch 'cannot open') { throw "verify took a run without its manifest as complete:`n$output" }
foreach ($case in @(@{ arguments = @(); code = 2 }, @{ arguments = @('help'); code = 0 },
    @{ arguments = @('--help'); code = 0 }, @{ arguments = @('bogus'); code = 2 },
    @{ arguments = @('report'); code = 2 }, @{ arguments = @('verify', '--root', "$root/legacy"); code = 2 },
    @{ arguments = @('list', '--rot', "$root/legacy"); code = 2 },
    @{ arguments = @('audit', '--bars', $bars, 'extra'); code = 2 })) {
    $null = & $Cli @($case.arguments) 2>&1
    $checks++
    if ($LASTEXITCODE -ne $case.code) { throw "cli $($case.arguments -join ' ') exited $LASTEXITCODE, expected $($case.code)" }
}
Write-Output "$checks end-to-end checks passed; 17 complete agent runs, both audits passed"
