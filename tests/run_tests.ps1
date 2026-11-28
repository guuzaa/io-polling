# Starts iocp.exe and runs concurrent TCP clients against it.
# Usage: pwsh -File tests/run_tests.ps1 [BUILD_DIR]   (default: build)
param([string]$BuildDir = 'build')

$ErrorActionPreference = 'Stop'
$port = 9301
$concurrency = 10

# Multi-config generators (Visual Studio) put binaries in build/Debug,
# single-config generators (Ninja) put them directly in build/.
$exe = @(
    (Join-Path $BuildDir 'iocp.exe'),
    (Join-Path $BuildDir 'Debug/iocp.exe'),
    (Join-Path $BuildDir 'Release/iocp.exe')
) | Where-Object { Test-Path $_ } | Select-Object -First 1

if (-not $exe) {
    Write-Host "FAIL: iocp.exe not found in $BuildDir"
    exit 1
}

$outLog = Join-Path ([IO.Path]::GetTempPath()) 'iocp.server.log'
$errLog = Join-Path ([IO.Path]::GetTempPath()) 'iocp.server.err.log'

$server = Start-Process -FilePath $exe -ArgumentList $port -PassThru -NoNewWindow `
    -RedirectStandardOutput $outLog -RedirectStandardError $errLog

try {
    # Wait until the server accepts connections (the probe connect/close is
    # harmless: the server sees EOF and drops that connection).
    $ready = $false
    for ($i = 0; $i -lt 50 -and -not $ready; $i++) {
        try {
            $probe = [System.Net.Sockets.TcpClient]::new()
            $probe.Connect('127.0.0.1', $port)
            $probe.Close()
            $ready = $true
        } catch {
            Start-Sleep -Milliseconds 100
        }
    }
    if (-not $ready) {
        Write-Host 'FAIL: server did not become ready'
        Get-Content $outLog, $errLog -ErrorAction SilentlyContinue
        exit 1
    }

    $results = 1..$concurrency | ForEach-Object -Parallel {
        try {
            $client = [System.Net.Sockets.TcpClient]::new()
            $client.Connect('127.0.0.1', $using:port)
            $stream = $client.GetStream()

            $message = [Text.Encoding]::UTF8.GetBytes("ping from client $_`n")
            $stream.Write($message, 0, $message.Length)
            $stream.Flush()

            $buffer = New-Object byte[] 1024
            $reply = ''
            while (-not $reply.Contains("`n") -and $reply.Length -lt $buffer.Length) {
                $read = $stream.Read($buffer, 0, $buffer.Length)
                if ($read -le 0) { break }
                $reply += [Text.Encoding]::UTF8.GetString($buffer, 0, $read)
            }
            $client.Close()

            if (-not $reply.StartsWith('Hello stranger!')) {
                return "FAIL: unexpected reply: $reply"
            }
            return 'PASS'
        } catch {
            return "FAIL: $_"
        }
    } -ThrottleLimit $concurrency

    $failed = @($results | Where-Object { $_ -ne 'PASS' })
    $results | ForEach-Object { Write-Host $_ }

    if ($failed.Count -gt 0) {
        Write-Host '--- server log ---'
        Get-Content $outLog, $errLog -ErrorAction SilentlyContinue
        Write-Host "$($failed.Count)/$concurrency requests failed"
        exit 1
    }
    Write-Host "$concurrency/$concurrency requests succeeded"
    exit 0
} finally {
    Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
}
