param([string]$Port = 'COM10')

$serial = [System.IO.Ports.SerialPort]::new($Port, 115200)
$serial.ReadTimeout = 400
$serial.WriteTimeout = 1000

try {
    $serial.Open()
    Start-Sleep -Milliseconds 250
    $serial.WriteLine('')
    for ($attempt = 0; $attempt -lt 6; $attempt++) {
        $now = [DateTimeOffset]::Now
        $serial.WriteLine("TIME $($now.ToUnixTimeSeconds()) $([int]$now.Offset.TotalSeconds)")
        try {
            if ($serial.ReadLine().Trim() -eq 'OK') {
                Write-Output "Time synced on $Port."
                return
            }
        } catch [System.TimeoutException] {
            # The USB interface may need time to settle after opening.
        }
    }
    throw "The StickS3 clock firmware did not acknowledge the time on $Port."
} finally {
    $serial.Dispose()
}
