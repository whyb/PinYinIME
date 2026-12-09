param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\build')
)

$ErrorActionPreference = 'Stop'
$build = (Resolve-Path $BuildDir).Path
$source = (Resolve-Path (Join-Path $PSScriptRoot '..\rime-ice\en_dicts')).Path
$out = Join-Path $build 'Release\mixed_dicts'
$compiler = Join-Path $build 'Release\dict_compiler.exe'
$partial = Join-Path $build 'Release\test\Release\test_partial.exe'
New-Item -ItemType Directory -Path $out -Force | Out-Null

& $compiler $source (Join-Path $out 'en_dict.bin') --schema en --outdir $out | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'en_dict.bin compile failed' }
& $compiler $source (Join-Path $out 'cn_en.bin') --schema mixed --outdir $out | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'cn_en.bin compile failed' }
& $compiler $source (Join-Path $out 'cn_en.bin') --schema mixed-csv --outdir $out | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'scheme mixed dictionaries compile failed' }

& (Join-Path $PSScriptRoot 'verify_mixed_dict.ps1') -DictDir $out -TestPartial $partial
exit $LASTEXITCODE