param([int]$ProcessIdToMeasure, [string]$OutputPath)

# Only sample the disposable child launched by run.py.
Start-Sleep -Seconds 3
$target = Get-Process -Id $ProcessIdToMeasure -ErrorAction Stop
if ($target.ProcessName -ne 'evq-bar-test-only') { throw 'Unexpected test process' }
$rows = (Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 4 -ErrorAction SilentlyContinue).CounterSamples |
    Where-Object { $_.InstanceName -like "pid_$($ProcessIdToMeasure)_*" } |
    Select-Object Timestamp,InstanceName,CookedValue
if (-not $rows) { throw 'No per-process GPU Engine samples' }
$rows | Export-Csv -LiteralPath $OutputPath -NoTypeInformation
