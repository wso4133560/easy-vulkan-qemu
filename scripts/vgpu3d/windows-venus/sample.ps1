param([int]$RendererId, [string]$OutputPath, [ValidateRange(1,120)][int]$Samples=4)

$target = Get-Process -Id $RendererId -ErrorAction Stop
if ($target.ProcessName -notin 'evq-venus-renderer','evq-venus-qemu-test','evq-wddm-lab') { throw 'Unexpected test process' }
$rows = (Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples $Samples -ErrorAction SilentlyContinue).CounterSamples |
    Where-Object { $_.InstanceName -like "pid_$($RendererId)_*" } |
    Select-Object Timestamp,InstanceName,@{Name="Percent"; Expression={$_.CookedValue.ToString("R",[CultureInfo]::InvariantCulture)}}
if (-not $rows) { throw 'No per-process GPU Engine samples' }
$rows | Export-Csv -LiteralPath $OutputPath -NoTypeInformation -Encoding UTF8
