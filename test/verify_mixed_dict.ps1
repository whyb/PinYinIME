param(
    [Parameter(Mandatory = $true)][string]$DictDir,
    [Parameter(Mandatory = $true)][string]$TestPartial
)

$ErrorActionPreference = 'Stop'
$cases = @(
    @{ File = 'cn_en.bin'; Query = 'uujiasuqi'; Expected = 'UU加速器' },
    @{ File = 'cn_en.bin'; Query = 'xguang'; Expected = 'X光' },
    @{ File = 'cn_en_sogou.bin'; Query = 'uujwsuqi'; Expected = 'UU加速器' },
    @{ File = 'cn_en_flypy.bin'; Query = 'uujxsuqi'; Expected = 'UU加速器' },
    @{ File = 'en_dict.bin'; Query = 'buenosaires'; Expected = 'Buenos Aires' },
    @{ File = 'en_dict.bin'; Query = 'iphone'; Expected = 'iPhone' }
)

$failed = 0
foreach ($case in $cases) {
    $path = Join-Path $DictDir $case.File
    $log = Join-Path $env:TEMP ("pinyin_mixed_" + [Guid]::NewGuid().ToString('N') + '.log')
    $p = Start-Process -FilePath $TestPartial -ArgumentList @($path, $case.Query) `
        -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log
    $text = [IO.File]::ReadAllText($log, [Text.Encoding]::UTF8)
    Remove-Item -LiteralPath $log -Force
    $ok = $text.Contains($case.Expected)
    if (-not $ok) { $failed++ }
    Write-Output ("{0}: {1} {2} -> {3}" -f ($(if ($ok) {'PASS'} else {'FAIL'})), $case.File, $case.Query, $case.Expected)
    if (-not $ok) { Write-Output $text }
}
if ($failed -gt 0) { exit 1 }