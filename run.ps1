# GameNet 一键脚本：配置 -> 构建 -> 单元/集成测试 -> 导出配置表 -> 短压测。
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File .\run.ps1 [-SkipBench]
param([switch]$SkipBench)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

function Find-CMake {
    if (Get-Command cmake -ErrorAction SilentlyContinue) { return (Get-Command cmake).Source }
    foreach ($pattern in @(
            "$env:ProgramFiles\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe",
            "${env:ProgramFiles(x86)}\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe")) {
        $tool = Get-ChildItem $pattern -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($tool) { return $tool.FullName }
    }
    throw "Install CMake or add it to PATH"
}
$cmake = Find-CMake
if (-not (Get-Command python -ErrorAction SilentlyContinue)) { throw "python not found in PATH" }

Write-Host "== configure =="
& $cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE) { throw "Configure failed" }

Write-Host "== build =="
& $cmake --build build -j 4
if ($LASTEXITCODE) { throw "Build failed" }

Write-Host "== ctest (network, AOI, game rules, scene integration) =="
$ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
& $ctest --test-dir build --output-on-failure
if ($LASTEXITCODE) { throw "ctest failed" }

Write-Host "== export config tables =="
python scripts\export_tables.py
if ($LASTEXITCODE) { throw "export_tables failed" }

if (-not $SkipBench) {
    Write-Host "== short load test (20 clients, 3s) =="
    python tests\bot.py build\scene_server.exe --clients 20 --seconds 3
    if ($LASTEXITCODE) { throw "load test failed" }
}
Write-Host "ALL DONE"
