param(
    [Parameter(Mandatory)]
    [string] $SleepStudy,
    [string] $BatteryReport
)

$ErrorActionPreference = 'Stop'
$culture = [Globalization.CultureInfo]::InvariantCulture
$zone = [TimeZoneInfo]::Local

function Get-Timestamp([string] $Value) {
    [DateTimeOffset]::Parse($Value, $culture).UtcDateTime
}

function Get-Intervals($Entries, [bool] $IsSleepStudy, [datetime] $Start, [datetime] $End) {
    foreach ($entry in $Entries) {
        $type = if ($IsSleepStudy) { $entry.GetAttribute('Type') } else { $entry.GetAttribute('EntryType') }
        if ($IsSleepStudy -and $entry.LocalName -notin 'OsStateInstance', 'RecentUsageInstance') { continue }
        if ($type -in 'Report Generated', 'ReportGenerated') { continue }
        $timestamp = $entry.GetAttribute('EntryTimestamp')
        if (!$timestamp) { $timestamp = $entry.GetAttribute('Timestamp') }
        if (!$timestamp) { continue }
        $duration = [long]0
        if (![long]::TryParse($entry.GetAttribute('Duration'), [ref]$duration) -or $duration -le 0 -or
            $duration -gt [TimeSpan]::TicksPerDay * 60) { continue }
        $from = Get-Timestamp $timestamp
        $to = $from.AddTicks($duration)
        if ($from -lt $Start) { $from = $Start }
        if ($to -gt $End) { $to = $End }
        if ($from -lt $to) {
            [pscustomobject]@{ From = $from; To = $to; Active = ($type -eq 'Active') }
        }
    }
}

$study = [xml](Get-Content -LiteralPath $SleepStudy -Raw)
if (!$study.SleepStudy.ScenarioInstances) { throw 'The SleepStudy XML contains no activity records.' }
$cutoff = Get-Timestamp $study.SleepStudy.ReportInformation.ScanTime
$start = Get-Timestamp $study.SleepStudy.ReportInformation.ReportStartTime
$intervals = @(Get-Intervals $study.SleepStudy.ScenarioInstances.ChildNodes $true $start $cutoff)
if ($BatteryReport) {
    $battery = [xml](Get-Content -LiteralPath $BatteryReport -Raw)
    $records = $battery.BatteryReport.RecentUsage.ChildNodes
    $last = $records | Where-Object EntryType -eq 'ReportGenerated' | Select-Object -Last 1
    if ($last) {
        $end = Get-Timestamp $last.Timestamp
        $intervals += @(Get-Intervals $records $false $cutoff $end)
    }
}
if (!$intervals.Count) { throw 'No usable Windows activity intervals were found.' }

$hoursByDay = @{}
$activeThrough = [datetime]::MinValue
foreach ($interval in ($intervals | Sort-Object From, To)) {
    $cursor = $interval.From
    while ($cursor -lt $interval.To) {
        $local = [TimeZoneInfo]::ConvertTimeFromUtc($cursor, $zone)
        $day = $local.ToString('yyyyMMdd', $culture)
        if (!$hoursByDay.ContainsKey($day)) { $hoursByDay[$day] = [long[]]::new(24) }
        $until = $cursor.AddTicks([TimeSpan]::TicksPerHour - ($local.Ticks % [TimeSpan]::TicksPerHour))
        if ($until -gt $interval.To) { $until = $interval.To }
        if ($interval.Active -and $until -gt $activeThrough) {
            $from = if ($cursor -gt $activeThrough) { $cursor } else { $activeThrough }
            $hoursByDay[$day][$local.Hour] += ($until - $from).Ticks
            $activeThrough = $until
        }
        $cursor = $until
    }
}

$key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Software\NetMeter\WindowsScreenHistory')
$tracking = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\NetMeter\ActivityDays')
try {
    foreach ($day in ($hoursByDay.Keys | Sort-Object)) {
        # Keep the initial estimate and skip days that already contain measured hourly samples.
        if ($null -ne $key.GetValue($day)) { continue }
        [byte[]] $measured = if ($tracking) { $tracking.GetValue($day) }
        if ($measured -and $measured.Length -ge 24 * 8 + 20) {
            $measuredHours = [long[]]::new(24)
            [Buffer]::BlockCopy($measured, $measured.Length - 24 * 8, $measuredHours, 0, 24 * 8)
            if (($measuredHours | Measure-Object -Sum).Sum -gt 0) { continue }
        }
        $bytes = [byte[]]::new(24 * 8)
        [Buffer]::BlockCopy($hoursByDay[$day], 0, $bytes, 0, $bytes.Length)
        $key.SetValue($day, $bytes, [Microsoft.Win32.RegistryValueKind]::Binary)
    }
} finally {
    $key.Dispose()
    if ($tracking) { $tracking.Dispose() }
}
$today = [DateTime]::Now.ToString('yyyyMMdd', $culture)
$ticks = if ($hoursByDay.ContainsKey($today)) { ($hoursByDay[$today] | Measure-Object -Sum).Sum } else { 0 }
[pscustomobject]@{
    FirstDay = $hoursByDay.Keys | Sort-Object | Select-Object -First 1
    LastDay = $hoursByDay.Keys | Sort-Object | Select-Object -Last 1
    Days = $hoursByDay.Count
    TodayActiveEstimate = [TimeSpan]::FromTicks([long]$ticks).ToString('hh\:mm\:ss')
}
